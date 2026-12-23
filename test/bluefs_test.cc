//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).
//
// Tests for the BlueFS module: the buffer list and encoding that it
// reproduces from Ceph, and BlueFS itself on a file-backed device. The
// BlueFS cases follow those of Ceph's test/objectstore/test_bluefs.cc.

#include "bluefs/BlueFS.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "bluefs/bluefs_types.h"
#include "bluefs/compat/include/crc32c.h"
#include "bluefs/compat/include/denc.h"
#include "bluefs/compat/include/intarith.h"
#include "gtest/gtest.h"

// Ceph's encoding functions are called unqualified in its sources.
using ceph::decode;
using ceph::encode;

namespace {

// The byte of the test pattern at `pos`. The pattern depends only on the
// position, and repeats only after 512 bytes, so that misplaced reads are
// detected.
char PatternByte(uint64_t pos) {
  return static_cast<char>((pos * 7 + (pos >> 8) * 13) & 0xff);
}

// Fills `buf` with the pattern for the range that starts at `offset`.
void FillPattern(char* buf, size_t len, uint64_t offset) {
  for (size_t i = 0; i < len; i++) {
    buf[i] = PatternByte(offset + i);
  }
}

bool MatchesPattern(const char* buf, size_t len, uint64_t offset) {
  std::string expected(len, '\0');
  FillPattern(expected.data(), len, offset);
  return std::memcmp(buf, expected.data(), len) == 0;
}

// A directory for one test: tmp-bluefs-test-<name>-<pid>-<n> in the
// directory the test binary was started in, or below BLUEFS_TEST_TMPDIR
// when that is set. It is removed with everything in it when the test ends.
class TempDir {
 public:
  explicit TempDir(const std::string& name) {
    static std::atomic<int> counter{0};
    const char* base = std::getenv("BLUEFS_TEST_TMPDIR");
    std::string prefix;
    if (base != nullptr && *base != '\0') {
      prefix = std::string(base) + "/";
      for (size_t pos = 0; pos != std::string::npos; pos = prefix.find('/', pos + 1)) {
        const std::string partial = prefix.substr(0, pos);
        if (!partial.empty() && ::mkdir(partial.c_str(), 0755) != 0 && errno != EEXIST) {
          return;
        }
      }
    }
    path_ = prefix + "tmp-bluefs-test-" + name + "-" + std::to_string(::getpid()) + "-" +
            std::to_string(++counter);
    if (::mkdir(path_.c_str(), 0755) != 0) {
      return;
    }
    ok_ = true;
  }

  // The directory is removed on destruction, so it cannot be copied.
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  bool ok() const { return ok_; }
  const std::string& path() const { return path_; }

  // Removes the directory and everything in it.
  void Remove() {
    RemoveTree(path_);
    ok_ = false;
  }

 private:
  static void RemoveTree(const std::string& path) {
    DIR* dir = ::opendir(path.c_str());
    if (dir == nullptr) {
      return;
    }
    while (struct dirent* entry = ::readdir(dir)) {
      const std::string name = entry->d_name;
      if (name == "." || name == "..") {
        continue;
      }
      const std::string child = path + "/" + name;
      struct stat st;
      if (::lstat(child.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        RemoveTree(child);
      } else {
        ::unlink(child.c_str());
      }
    }
    ::closedir(dir);
    ::rmdir(path.c_str());
  }

  std::string path_;
  bool ok_ = false;
};

// A regular file that stands in for a block device.
class TempBlockDevice {
 public:
  TempBlockDevice(const std::string& dir, uint64_t size) : path_(dir + "/dev") {
    const int fd =
        ::open(path_.c_str(), O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
      return;
    }
    ok_ = ::ftruncate(fd, static_cast<off_t>(size)) == 0;
    ::close(fd);
  }

  ~TempBlockDevice() { ::unlink(path_.c_str()); }

  // The file is removed on destruction, so the device cannot be copied.
  TempBlockDevice(const TempBlockDevice&) = delete;
  TempBlockDevice& operator=(const TempBlockDevice&) = delete;

  bool ok() const { return ok_; }
  const std::string& path() const { return path_; }

 private:
  const std::string path_;
  bool ok_ = false;
};

// Writes `len` bytes of the pattern to a new file, in appends of up to
// 64 KiB.
void WritePatternFile(BlueFS& fs, const std::string& dir,
                      const std::string& name, uint64_t len) {
  BlueFS::FileWriter* writer = nullptr;
  ASSERT_EQ(0, fs.open_for_write(dir, name, &writer, false));
  std::string chunk(64 << 10, '\0');
  for (uint64_t offset = 0; offset < len; offset += chunk.size()) {
    const size_t n = std::min<uint64_t>(chunk.size(), len - offset);
    FillPattern(chunk.data(), n, offset);
    fs.append_try_flush(writer, chunk.data(), n);
  }
  ASSERT_EQ(0, fs.fsync(writer));
  fs.close_writer(writer);
}

// Checks that `dir/name` holds `len` bytes of the pattern, reading it
// sequentially and at random offsets.
void AssertPatternFile(BlueFS& fs, const std::string& dir,
                       const std::string& name, uint64_t len) {
  uint64_t size = 0;
  ASSERT_EQ(0, fs.stat(dir, name, &size, nullptr));
  ASSERT_EQ(len, size);

  BlueFS::FileReader* reader = nullptr;
  ASSERT_EQ(0, fs.open_for_read(dir, name, &reader, true));
  std::string buf(1 << 20, '\0');
  for (uint64_t offset = 0; offset < len; offset += buf.size()) {
    const size_t n = std::min<uint64_t>(buf.size(), len - offset);
    const int64_t got = fs.read(reader, offset, n, nullptr, buf.data());
    ASSERT_EQ(static_cast<int64_t>(n), got);
    ASSERT_TRUE(MatchesPattern(buf.data(), n, offset))
        << "at offset " << offset;
  }
  // Random reads at offsets that cross the boundaries between segments
  // of the file, and one that reaches the end of the file.
  std::vector<uint64_t> offsets{1, 4095, 65535, 65536};
  if (len > 123457) {
    offsets.push_back(len - 123457);
  }
  offsets.erase(
      std::remove_if(offsets.begin(), offsets.end(),
                     [len](uint64_t offset) { return offset >= len; }),
      offsets.end());
  for (uint64_t offset : offsets) {
    const uint64_t n = std::min<uint64_t>(123457, len - offset);
    const int64_t got = fs.read_random(reader, offset, n, buf.data());
    ASSERT_EQ(static_cast<int64_t>(n), got);
    ASSERT_TRUE(MatchesPattern(buf.data(), n, offset))
        << "at offset " << offset;
  }
  // Reading past the end returns nothing.
  ASSERT_EQ(0, fs.read(reader, len, 16, nullptr, buf.data()));
  delete reader;
}

}  // namespace

// Tests of the buffer list, whose behaviour the encoding and BlueFS rely on.
class BlueFSBufferTest : public testing::Test {};

TEST_F(BlueFSBufferTest, SmallAppendsShareOneSegment) {
  ceph::bufferlist bl;
  std::string expected;
  for (int i = 0; i < 1000; i++) {
    bl.append("abc", 3);
    expected += "abc";
  }
  ASSERT_EQ(3000u, bl.length());
  ASSERT_EQ(1u, bl.get_num_buffers());
  // Small appends go into the reserved tail of the last segment, which is
  // why the thousand appends did not add segments.
  ASSERT_GT(bl.get_append_buffer_unused_tail_length(), 0u);
  ASSERT_EQ(expected, bl.to_str());
}

TEST_F(BlueFSBufferTest, AppendLargerThanTailAddsSegment) {
  ceph::bufferlist bl;
  bl.append("abc", 3);
  const std::string big(1 << 20, 'x');
  bl.append(big);
  ASSERT_EQ((1u << 20) + 3, bl.length());
  ASSERT_EQ(2u, bl.get_num_buffers());
  ASSERT_EQ("abc", bl.to_str().substr(0, 3));
  ASSERT_EQ(big, bl.to_str().substr(3));
}

TEST_F(BlueFSBufferTest, PageAlignedAppenderKeepsSegmentsAligned) {
  ceph::bufferlist bl;
  auto appender = bl.get_page_aligned_appender(1);
  std::string expected;
  std::string chunk(1000, '\0');
  // Well past the appender's minimum allocation, so that it allocates again.
  for (int i = 0; i < 300; i++) {
    FillPattern(chunk.data(), chunk.size(), i);
    appender.append(chunk.data(), chunk.size());
    expected += chunk;
  }
  ASSERT_EQ(expected, bl.to_str());
  ASSERT_GT(bl.get_num_buffers(), 1u);
  for (const auto& ptr : bl.buffers()) {
    ASSERT_TRUE(ptr.is_page_aligned())
        << "a segment of " << ptr.length() << " bytes does not start on a page";
  }
  ASSERT_TRUE(bl.is_page_aligned());
}

TEST_F(BlueFSBufferTest, HoleStartsOnPageAndIsWritable) {
  // The way BlueFS reserves room for an envelope header: after a refill the
  // hole starts on a page boundary, so that direct I/O can write it, and
  // the filler hands out the hole's memory for the header to be written
  // into.
  ceph::bufferlist bl;
  auto appender = bl.get_page_aligned_appender(1);
  appender.append("0123456789", 10);
  appender.refill();
  auto hole = bl.append_hole(4096);
  ASSERT_EQ(4106u, bl.length());
  ASSERT_EQ(0u, reinterpret_cast<uintptr_t>(hole.c_str()) % CEPH_PAGE_SIZE);
  std::string header(4096, '\0');
  FillPattern(header.data(), header.size(), 1);
  hole.copy_in(header.size(), header.data());
  const std::string contents = bl.to_str();
  ASSERT_EQ("0123456789", contents.substr(0, 10));
  ASSERT_EQ(header, contents.substr(10));
}

TEST_F(BlueFSBufferTest, IteratorCopiesAcrossSegments) {
  // 25600 bytes in two appends. The first one fills a whole segment except
  // for its reserved tail, which the second one uses before it adds a
  // segment of its own, so the boundary between the segments is where the
  // first segment ends.
  std::string expected;
  for (int i = 0; i < 1600; i++) {
    expected.append("0123456789abcdef");
  }
  ceph::bufferlist bl;
  bl.append(expected.data(), 12800);
  bl.append(expected.data() + 12800, 12800);
  ASSERT_EQ(2u, bl.get_num_buffers());
  const size_t boundary = bl.front().length();
  ASSERT_LT(boundary, expected.size());

  auto it = bl.begin();
  std::string got(boundary, '\0');
  it.copy(boundary - 10, got.data());
  ASSERT_EQ(expected.substr(0, boundary - 10), got.substr(0, boundary - 10));
  ASSERT_EQ(boundary - 10u, it.get_off());
  // A copy that crosses the boundary between the segments.
  it.copy(20, got.data());
  ASSERT_EQ(expected.substr(boundary - 10, 20), got.substr(0, 20));
  ASSERT_EQ(boundary + 10u, it.get_off());

  // The last byte of the list.
  it += expected.size() - boundary - 11;
  ASSERT_EQ(expected.size() - 1, it.get_off());
  got.assign(1, '\0');
  it.copy(1, got.data());
  ASSERT_EQ("f", got);
  ASSERT_TRUE(it.end());
  // A copy that runs past the end of the list fails.
  it.seek(expected.size() - 1);
  ASSERT_THROW(it.copy(2, got.data()), ceph::buffer::end_of_buffer);

  ceph::bufferlist sub;
  sub.substr_of(bl, boundary - 10, 20);
  ASSERT_EQ(expected.substr(boundary - 10, 20), sub.to_str());
}

TEST_F(BlueFSBufferTest, AppendZeroAndClaimAppend) {
  ceph::bufferlist bl;
  bl.append("xy", 2);
  bl.append_zero(100);
  std::string expected(102, '\0');
  expected[0] = 'x';
  expected[1] = 'y';
  ASSERT_EQ(expected, bl.to_str());

  ceph::bufferlist other;
  other.append("tail", 4);
  bl.claim_append(other);
  ASSERT_EQ(0u, other.length());
  ASSERT_EQ("tail", bl.to_str().substr(102));
  // Appending after a claim goes on after the claimed data.
  bl.append("!", 1);
  ASSERT_EQ("tail!", bl.to_str().substr(102));
}

TEST_F(BlueFSBufferTest, RebuildAlignsList) {
  ceph::bufferlist bl;
  bl.append("abc", 3);
  bl.append(std::string(100, 'k'));
  bl.append("def", 3);
  const std::string contents = bl.to_str();
  bl.rebuild_page_aligned();
  ASSERT_EQ(1u, bl.get_num_buffers());
  ASSERT_TRUE(bl.is_page_aligned());
  ASSERT_EQ(contents, bl.to_str());
}

TEST_F(BlueFSBufferTest, Crc32cMatchesStandardValue) {
  // The CRC-32C check value of "123456789". ceph_crc32c is the running
  // crc without the inversion of the standard, which its callers apply.
  const uint32_t raw = ceph_crc32c(
      0xffffffffu, reinterpret_cast<const unsigned char*>("123456789"), 9);
  ASSERT_EQ(0xe3069283u, raw ^ 0xffffffffu);
  // The same value from a list of two segments.
  ceph::bufferlist bl;
  ceph::bufferptr first(5), second(4);
  std::memcpy(first.c_str(), "12345", 5);
  std::memcpy(second.c_str(), "6789", 4);
  bl.push_back(first);
  bl.push_back(second);
  ASSERT_EQ(2u, bl.get_num_buffers());
  ASSERT_EQ(raw, bl.crc32c(0xffffffffu));
}

TEST_F(BlueFSBufferTest, VarintEncoding) {
  // Ceph's varint: 7 bits per byte, the high bit set on all but the last
  // byte.
  ceph::bufferlist bl;
  {
    auto appender = bl.get_contiguous_appender(16);
    denc_varint(uint64_t(0), appender);
    denc_varint(uint64_t(127), appender);
    denc_varint(uint64_t(128), appender);
    denc_varint(uint64_t(300), appender);
  }
  const std::string expected("\x00\x7f\x80\x01\xac\x02", 6);
  ASSERT_EQ(expected, bl.to_str());

  ceph::buffer::ptr::const_iterator p = bl.front().begin();
  uint64_t v = 0;
  denc_varint(v, p);
  ASSERT_EQ(0u, v);
  denc_varint(v, p);
  ASSERT_EQ(127u, v);
  denc_varint(v, p);
  ASSERT_EQ(128u, v);
  denc_varint(v, p);
  ASSERT_EQ(300u, v);
  ASSERT_TRUE(p.end());
}

// The structures BlueFS keeps in its metadata log.
class BlueFSTypesTest : public testing::Test {};

TEST_F(BlueFSTypesTest, FileNodeRoundTrip) {
  bluefs_fnode_t fnode(42, 12345, utime_t(1700000000, 0));
  fnode.append_extent(bluefs_extent_t(1, 4096, 8192));
  fnode.append_extent(bluefs_extent_t(0, 12000, 0x10000));
  fnode.recalc_allocated();

  ceph::bufferlist bl;
  encode(fnode, bl);
  bluefs_fnode_t back;
  ceph::bufferlist::const_iterator p = bl.begin();
  decode(back, p);

  ASSERT_EQ(fnode.ino, back.ino);
  ASSERT_EQ(fnode.size, back.size);
  ASSERT_EQ(fnode.mtime.sec(), back.mtime.sec());
  ASSERT_EQ(fnode.mtime.nsec(), back.mtime.nsec());
  ASSERT_EQ(fnode.get_allocated(), back.get_allocated());
  ASSERT_EQ(2u, back.extents.size());
  ASSERT_EQ(12000u, back.extents[1].offset);
  ASSERT_EQ(0x10000u, back.extents[1].length);
}

TEST_F(BlueFSTypesTest, TransactionRoundTripAndChecksum) {
  bluefs_transaction_t t(uuid_d(), 7);
  t.op_init();
  t.op_dir_create("db");
  t.op_dir_link("db", "file", 99);

  ceph::bufferlist bl;
  encode(t, bl);
  bluefs_transaction_t back;
  {
    ceph::bufferlist::const_iterator p = bl.begin();
    decode(back, p);
  }
  ASSERT_EQ(7u, back.seq);
  ASSERT_EQ(t.op_bl.length(), back.op_bl.length());

  // The record carries a checksum of its operations: a corrupted record is
  // rejected instead of being replayed.
  ceph::bufferlist damaged;
  damaged.substr_of(bl, 0, bl.length());
  damaged.rebuild();
  damaged.c_str()[bl.length() / 2] ^= 0x01;
  ceph::bufferlist::const_iterator p = damaged.begin();
  ASSERT_THROW(decode(back, p), ceph::buffer::malformed_input);
}

// BlueFS on a temporary file-backed device.
class BlueFSTest : public testing::Test {
 public:
  BlueFSTest() : dir_("bluefs") {}

  void SetUp() override {
    ASSERT_TRUE(dir_.ok());
    bdev_ = std::make_unique<TempBlockDevice>(dir_.path(), kDeviceSize);
    ASSERT_TRUE(bdev_->ok());
  }

  void TearDown() override {
    if (mounted_) {
      Umount();
    }
    bdev_.reset();
    dir_.Remove();
  }

  void Umount() {
    fs_.umount();
    mounted_ = false;
  }

  // Creates a file system on the device, mounts it, and adds the directory
  // the tests keep their files in.
  void MkfsAndMount() {
    uuid_d fsid;
    fsid.generate_random();
    ASSERT_EQ(0, fs_.add_block_device(BlueFS::BDEV_DB, bdev_->path(), false));
    ASSERT_EQ(0, fs_.mkfs(fsid, {BlueFS::BDEV_DB, false, false}));
    Mount();
    ASSERT_EQ(0, fs_.mkdir("dir"));
  }

  void Mount() {
    ASSERT_EQ(0, fs_.mount());
    ASSERT_EQ(0, fs_.maybe_verify_layout({BlueFS::BDEV_DB, false, false}));
    mounted_ = true;
  }

 protected:
  // The context comes before the file system: the file system uses it until
  // it is destroyed.
  TempDir dir_;
  std::unique_ptr<TempBlockDevice> bdev_;
  CephContext cct_;
  BlueFS fs_{&cct_};
  bool mounted_ = false;

  static constexpr uint64_t kDeviceSize = 128ull << 20;
};

TEST_F(BlueFSTest, MkfsMount) {
  MkfsAndMount();
  ASSERT_EQ(kDeviceSize, fs_.get_block_device_size(BlueFS::BDEV_DB));
  // The log and the superblock take some of the device.
  ASSERT_LT(fs_.get_free(BlueFS::BDEV_DB), kDeviceSize);
  ASSERT_GT(fs_.get_free(BlueFS::BDEV_DB), 0u);
  // The log takes space on the device.
  ASSERT_GT(fs_.get_used(BlueFS::BDEV_DB), 0u);
  Umount();
}

TEST_F(BlueFSTest, DeviceInUseCannotBeOpened) {
  MkfsAndMount();
  // A device stays locked while a BlueFS has it open, so a second BlueFS
  // cannot open it. This is what keeps an offline tool from touching a
  // device that is in use.
  BlueFS other(&cct_);
  ASSERT_EQ(-EWOULDBLOCK,
            other.add_block_device(BlueFS::BDEV_DB, bdev_->path(), false));
}

TEST_F(BlueFSTest, WriteReadUnlink) {
  MkfsAndMount();

  // 12 MiB: several writer buffers' worth, plus a tail that is not a
  // multiple of the block size.
  const uint64_t len = (12ull << 20) + 12345;
  WritePatternFile(fs_, "dir", "file", len);
  AssertPatternFile(fs_, "dir", "file", len);

  // The directory holds the file and the entries for itself and its
  // parent.
  std::vector<std::string> entries;
  ASSERT_EQ(0, fs_.readdir("dir", &entries));
  std::sort(entries.begin(), entries.end());
  ASSERT_EQ(std::vector<std::string>({".", "..", "file"}), entries);

  ASSERT_EQ(0, fs_.unlink("dir", "file"));
  uint64_t size = 0;
  ASSERT_EQ(-ENOENT, fs_.stat("dir", "file", &size, nullptr));
}

TEST_F(BlueFSTest, SmallAppends) {
  MkfsAndMount();
  BlueFS::FileWriter* writer = nullptr;
  ASSERT_EQ(0, fs_.open_for_write("dir", "file", &writer, false));
  std::string expected;
  std::string piece(17, '\0');
  for (int i = 0; i < 20000; i++) {
    FillPattern(piece.data(), piece.size(), i);
    fs_.append_try_flush(writer, piece.data(), piece.size());
    expected += piece;
  }
  ASSERT_EQ(0, fs_.fsync(writer));
  // close_writer() destroys the writer.
  fs_.close_writer(writer);
  BlueFS::FileReader* reader = nullptr;
  ASSERT_EQ(0, fs_.open_for_read("dir", "file", &reader, false));
  std::string got(expected.size(), '\0');
  int64_t n = 0;
  for (size_t offset = 0; offset < expected.size(); offset += 5011) {
    const size_t want = std::min<size_t>(5011, expected.size() - offset);
    n += fs_.read(reader, offset, want, nullptr, got.data() + offset);
  }
  ASSERT_EQ(static_cast<int64_t>(expected.size()), n);
  ASSERT_EQ(expected, got);
  delete reader;
}

TEST_F(BlueFSTest, RenameAndStat) {
  MkfsAndMount();
  WritePatternFile(fs_, "dir", "before", 4096);
  ASSERT_EQ(0, fs_.rename("dir", "before", "dir", "after"));
  uint64_t size = 0;
  ASSERT_EQ(-ENOENT, fs_.stat("dir", "before", &size, nullptr));
  ASSERT_EQ(0, fs_.stat("dir", "after", &size, nullptr));
  ASSERT_EQ(4096u, size);
  utime_t mtime;
  ASSERT_EQ(0, fs_.stat("dir", "after", nullptr, &mtime));
  ASSERT_GT(mtime.sec(), 0u);
  AssertPatternFile(fs_, "dir", "after", 4096);
}

TEST_F(BlueFSTest, LockFile) {
  MkfsAndMount();
  BlueFS::FileLock* first = nullptr;
  BlueFS::FileLock* second = nullptr;
  ASSERT_EQ(0, fs_.lock_file("dir", "LOCK", &first));
  // A locked file cannot be locked again.
  ASSERT_LT(fs_.lock_file("dir", "LOCK", &second), 0);
  // unlock_file() destroys the lock.
  ASSERT_EQ(0, fs_.unlock_file(first));
  ASSERT_EQ(0, fs_.lock_file("dir", "LOCK", &second));
  ASSERT_EQ(0, fs_.unlock_file(second));
}

TEST_F(BlueFSTest, UmountAndMountKeepsFiles) {
  MkfsAndMount();
  WritePatternFile(fs_, "dir", "file", 1 << 20);
  fs_.sync_metadata(false);
  Umount();
  Mount();
  AssertPatternFile(fs_, "dir", "file", 1 << 20);
  ASSERT_EQ(0, fs_.fsck());
}

TEST_F(BlueFSTest, MountReplaysLogAfterCrash) {
  uuid_d fsid;
  fsid.generate_random();
  {
    // This instance "crashes": it is destroyed without unmounting, so
    // nothing that it had not flushed reaches the device.
    BlueFS victim(&cct_);
    ASSERT_EQ(0,
              victim.add_block_device(BlueFS::BDEV_DB, bdev_->path(), false));
    ASSERT_EQ(0, victim.mkfs(fsid, {BlueFS::BDEV_DB, false, false}));
    ASSERT_EQ(0, victim.mount());
    ASSERT_EQ(0, victim.mkdir("dir"));
    WritePatternFile(victim, "dir", "kept", 1 << 20);
    victim.sync_metadata(false);
    WritePatternFile(victim, "dir", "late", 1 << 20);
  }
  // What the crashed instance flushed is back after the replay.
  ASSERT_EQ(0, fs_.add_block_device(BlueFS::BDEV_DB, bdev_->path(), false));
  Mount();
  AssertPatternFile(fs_, "dir", "kept", 1 << 20);
  ASSERT_EQ(0, fs_.fsck());
}

TEST_F(BlueFSTest, LogCompactionKeepsFileSystemConsistent) {
  // Compact as soon as the log is larger than the file nodes it describes.
  cct_._conf.bluefs_log_compact_min_ratio = 1.0;
  cct_._conf.bluefs_log_compact_min_size = 8192;
  MkfsAndMount();
  const int kFiles = 200;
  for (int i = 0; i < kFiles; i++) {
    WritePatternFile(fs_, "dir", "file" + std::to_string(i), 4096 + i);
    fs_.sync_metadata(false);
  }
  ASSERT_GT(fs_.get_perf_counters()->get(l_bluefs_log_compactions), 0u);

  Umount();
  Mount();
  ASSERT_EQ(0, fs_.fsck());
  std::vector<std::string> entries;
  ASSERT_EQ(0, fs_.readdir("dir", &entries));
  // The file names and the entries for the directory and its parent.
  ASSERT_EQ(static_cast<size_t>(kFiles) + 2, entries.size());
  for (int i = 0; i < kFiles; i++) {
    AssertPatternFile(fs_, "dir", "file" + std::to_string(i), 4096 + i);
  }
}

TEST_F(BlueFSTest, UnbufferedIo) {
  // Reads and writes bypass the page cache: every write to the device is
  // block aligned, and reads come back from the offsets they were written
  // to.
  cct_._conf.bluefs_buffered_io = false;
  MkfsAndMount();
  const uint64_t len = (3ull << 20) + 4093;
  WritePatternFile(fs_, "dir", "file", len);
  AssertPatternFile(fs_, "dir", "file", len);
}
