//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).
//
// Tests for bluefs-tool: every command on a volume with a known content,
// and the device commands on volumes that gain or lose a device.

#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "bluefs/BlueFS.h"
#include "bluefs/bluefs_types.h"
#include "bluefs/compat/include/buffer.h"
#include "bluefs/compat/include/intarith.h"
#include "bluefs_test_util.h"
#include "gtest/gtest.h"
#include "tools/bluefs_tool.h"

namespace {

using ceph::decode;
using ceph::encode;

// One bluefs-tool command line and what it produced.
struct Result {
  int status;
  std::string out;
  std::string err;
};

Result RunTool(const std::vector<std::string>& args) {
  std::vector<const char*> argv{"bluefs-tool"};
  for (const std::string& arg : args) {
    argv.push_back(arg.c_str());
  }
  std::ostringstream out;
  std::ostringstream err;
  // bluefs-super-dump and bluefs-log-dump print to std::cout, and BlueFS
  // logs to stderr.
  std::streambuf* const cout_buffer = std::cout.rdbuf(out.rdbuf());
  testing::internal::CaptureStderr();
  const int status =
      bluefs_tool::run(static_cast<int>(argv.size()), argv.data(), out, err);
  const std::string logs = testing::internal::GetCapturedStderr();
  std::cout.rdbuf(cout_buffer);
  return {status, out.str(), err.str() + logs};
}

bool Contains(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

// The devices of a volume, as bluefs-tool names them.
struct Layout {
  std::string main;  // --dev
  std::string db;    // --db-dev, empty when the volume has none
  std::string wal;   // --wal-dev, empty when the volume has none
};

// The BlueFS id of each device of a layout.
using Devices = std::vector<std::pair<unsigned, std::string>>;

Devices DevicesOf(const Layout& layout) {
  Devices devices;
  // The main device is the slow device when the volume has a dedicated DB
  // device, and the DB device otherwise.
  devices.emplace_back(layout.db.empty() ? BlueFS::BDEV_DB : BlueFS::BDEV_SLOW,
                       layout.main);
  if (!layout.db.empty()) {
    devices.emplace_back(BlueFS::BDEV_DB, layout.db);
  }
  if (!layout.wal.empty()) {
    devices.emplace_back(BlueFS::BDEV_WAL, layout.wal);
  }
  return devices;
}

class BlueFSToolTest : public testing::Test {
 public:
  BlueFSToolTest() : dir_("tool") {}

  void SetUp() override { ASSERT_TRUE(dir_.ok()); }

 protected:
  // Creates a device file of `size` bytes and returns its path.
  std::string MakeDevice(const std::string& name, uint64_t size) {
    const std::string path = dir_.path() + "/" + name;
    const int fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0 || ::ftruncate(fd, static_cast<off_t>(size)) != 0) {
      ADD_FAILURE() << "cannot create " << path;
    }
    if (fd >= 0) {
      ::close(fd);
    }
    return path;
  }

  // Creates a volume on the devices and writes three files into it:
  // db/a, db/b and db.wal/000004.log, the last one in envelope format.
  void CreateVolume(const Layout& layout) {
    CephContext cct;
    BlueFS fs(&cct);
    uuid_d fsid;
    fsid.generate_random();
    for (const auto& [id, path] : DevicesOf(layout)) {
      ASSERT_EQ(0, fs.add_block_device(id, path, false));
    }
    bluefs_layout_t recorded;
    recorded.shared_bdev = layout.db.empty() ? BlueFS::BDEV_DB : BlueFS::BDEV_SLOW;
    recorded.dedicated_db = !layout.db.empty();
    recorded.dedicated_wal = !layout.wal.empty();
    ASSERT_EQ(0, fs.mkfs(fsid, recorded));
    ASSERT_EQ(0, fs.mount());
    ASSERT_EQ(0, fs.mkdir("db"));
    ASSERT_EQ(0, fs.mkdir("db.wal"));
    WritePatternFile(fs, "db", "a", 5000);
    WritePatternFile(fs, "db", "b", 70000);
    WritePatternFile(fs, "db.wal", "000004.log", 1234);
    fs.sync_metadata(false);
    fs.umount();
  }

  // The arguments for a command on these devices, followed by `more`.
  static std::vector<std::string> Args(const Layout& layout,
                                       const std::vector<std::string>& more) {
    std::vector<std::string> args{"--dev", layout.main};
    if (!layout.db.empty()) {
      args.push_back("--db-dev");
      args.push_back(layout.db);
    }
    if (!layout.wal.empty()) {
      args.push_back("--wal-dev");
      args.push_back(layout.wal);
    }
    args.insert(args.end(), more.begin(), more.end());
    return args;
  }

  // The content of a file of the volume.
  static std::string ReadFile(const Layout& layout, const std::string& dir,
                              const std::string& name) {
    CephContext cct;
    BlueFS fs(&cct);
    for (const auto& [id, path] : DevicesOf(layout)) {
      EXPECT_EQ(0, fs.add_block_device(id, path, false));
    }
    EXPECT_EQ(0, fs.mount());
    BlueFS::FileReader* reader = nullptr;
    EXPECT_EQ(0, fs.open_for_read(dir, name, &reader, true));
    std::string content;
    if (reader != nullptr) {
      uint64_t size = 0;
      EXPECT_EQ(0, fs.stat(dir, name, &size, nullptr));
      content.resize(size);
      const int64_t got = fs.read(reader, 0, size, nullptr, content.data());
      EXPECT_EQ(static_cast<int64_t>(size), got);
      delete reader;
    }
    fs.umount(true);
    return content;
  }

  // The pattern the file of the given length holds.
  static std::string Pattern(uint64_t length) {
    std::string pattern(length, '\0');
    FillPattern(pattern.data(), pattern.size(), 0);
    return pattern;
  }

  // Checks that the three files of CreateVolume() are intact.
  void ExpectFilesIntact(const Layout& layout) {
    EXPECT_EQ(Pattern(5000), ReadFile(layout, "db", "a"));
    EXPECT_EQ(Pattern(70000), ReadFile(layout, "db", "b"));
    EXPECT_EQ(Pattern(1234), ReadFile(layout, "db.wal", "000004.log"));
  }

  // A volume whose journal is on a device that was added after it was
  // created cannot be opened without that device.
  void ExpectRefusedWithoutDevice(const Layout& without) {
    const Result r = RunTool(Args(without, {"fsck"}));
    EXPECT_EQ(1, r.status) << r.out;
    EXPECT_TRUE(Contains(r.err, "No such device")) << r.err;
  }

  TempDir dir_;
};

// ---------------------------------------------------------------------------
// The journal of a volume, for the tests that damage it

// The DB device of a layout.
std::string DbDevice(const Layout& layout) {
  return layout.db.empty() ? layout.main : layout.db;
}

// The superblock of a volume, read from its DB device.
bluefs_super_t ReadSuper(const Layout& layout) {
  std::ifstream in(DbDevice(layout), std::ios::binary);
  in.seekg(4096);
  std::string raw(4096, '\0');
  in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
  ceph::bufferlist bl;
  bl.append(raw.data(), static_cast<unsigned>(raw.size()));
  auto p = bl.cbegin();
  bluefs_super_t super;
  decode(super, p);
  return super;
}

// One transaction of the journal: where it starts on the DB device and what
// it holds.
struct JournalRecord {
  uint64_t offset;
  bluefs_transaction_t t;
};

// The transactions of the journal. The volumes of these tests keep the
// journal in one extent, and the walk stops at the first block that is not a
// transaction.
std::vector<JournalRecord> ReadJournal(const Layout& layout) {
  const bluefs_super_t super = ReadSuper(layout);
  EXPECT_EQ(1u, super.log_fnode.extents.size());
  const uint64_t start = super.log_fnode.extents[0].offset;
  const uint64_t block_size = super.block_size;
  std::ifstream in(DbDevice(layout), std::ios::binary);
  std::vector<JournalRecord> records;
  uint64_t pos = 0;
  while (true) {
    std::string raw(block_size, '\0');
    in.seekg(static_cast<std::streamoff>(start + pos));
    in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    if (static_cast<uint64_t>(in.gcount()) != block_size) {
      break;
    }
    ceph::bufferlist bl;
    bl.append(raw.data(), static_cast<unsigned>(raw.size()));
    __u8 version = 0;
    __u8 compat = 0;
    __u32 len = 0;
    try {
      auto p = bl.cbegin();
      decode(version, p);
      decode(compat, p);
      decode(len, p);
    } catch (const ceph::buffer::error&) {
      break;
    }
    if (len < 32) {
      break;
    }
    raw.resize(6 + len);
    in.seekg(static_cast<std::streamoff>(start + pos));
    in.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    bl.clear();
    bl.append(raw.data(), static_cast<unsigned>(raw.size()));
    bluefs_transaction_t t;
    try {
      auto p = bl.cbegin();
      decode(t, p);
    } catch (const ceph::buffer::error&) {
      break;
    }
    records.push_back({start + pos, std::move(t)});
    pos = p2roundup(pos + 6 + len, block_size);
  }
  return records;
}

// One operation of a transaction, in a form that can be encoded again.
struct Op {
  __u8 op = 0;
  std::string dir;
  std::string name;
  uint64_t ino = 0;
  bluefs_fnode_t fnode;
  bluefs_fnode_delta_t delta;
};

std::vector<Op> ReadOps(const bluefs_transaction_t& t) {
  std::vector<Op> ops;
  auto p = t.op_bl.cbegin();
  while (!p.end()) {
    Op op;
    decode(op.op, p);
    switch (op.op) {
      case bluefs_transaction_t::OP_INIT:
        break;
      case bluefs_transaction_t::OP_JUMP:
      case bluefs_transaction_t::OP_JUMP_SEQ:
        decode(op.ino, p);  // the sequence number
        if (op.op == bluefs_transaction_t::OP_JUMP) {
          decode(op.fnode.allocated, p);  // the offset
        }
        break;
      case bluefs_transaction_t::OP_ALLOC_ADD:
      case bluefs_transaction_t::OP_ALLOC_RM:
        decode(op.ino, p);                   // the device
        decode(op.fnode.allocated, p);       // the offset
        decode(op.fnode.content_size, p);    // the length
        break;
      case bluefs_transaction_t::OP_DIR_CREATE:
      case bluefs_transaction_t::OP_DIR_REMOVE:
        decode(op.dir, p);
        break;
      case bluefs_transaction_t::OP_DIR_LINK:
        decode(op.dir, p);
        decode(op.name, p);
        decode(op.ino, p);
        break;
      case bluefs_transaction_t::OP_DIR_UNLINK:
        decode(op.dir, p);
        decode(op.name, p);
        break;
      case bluefs_transaction_t::OP_FILE_UPDATE:
        decode(op.fnode, p);
        break;
      case bluefs_transaction_t::OP_FILE_UPDATE_INC:
        decode(op.delta, p);
        break;
      case bluefs_transaction_t::OP_FILE_REMOVE:
        decode(op.ino, p);
        break;
      default:
        ADD_FAILURE() << "unexpected operation " << static_cast<int>(op.op);
        return ops;
    }
    ops.push_back(op);
  }
  return ops;
}

void WriteOps(const std::vector<Op>& ops, bluefs_transaction_t* t) {
  t->op_bl.clear();
  for (const Op& op : ops) {
    encode(op.op, t->op_bl);
    switch (op.op) {
      case bluefs_transaction_t::OP_INIT:
        break;
      case bluefs_transaction_t::OP_JUMP:
      case bluefs_transaction_t::OP_JUMP_SEQ:
        encode(op.ino, t->op_bl);
        if (op.op == bluefs_transaction_t::OP_JUMP) {
          encode(op.fnode.allocated, t->op_bl);
        }
        break;
      case bluefs_transaction_t::OP_ALLOC_ADD:
      case bluefs_transaction_t::OP_ALLOC_RM:
        encode(op.ino, t->op_bl);
        encode(op.fnode.allocated, t->op_bl);
        encode(op.fnode.content_size, t->op_bl);
        break;
      case bluefs_transaction_t::OP_DIR_CREATE:
      case bluefs_transaction_t::OP_DIR_REMOVE:
        encode(op.dir, t->op_bl);
        break;
      case bluefs_transaction_t::OP_DIR_LINK:
        encode(op.dir, t->op_bl);
        encode(op.name, t->op_bl);
        encode(op.ino, t->op_bl);
        break;
      case bluefs_transaction_t::OP_DIR_UNLINK:
        encode(op.dir, t->op_bl);
        encode(op.name, t->op_bl);
        break;
      case bluefs_transaction_t::OP_FILE_UPDATE:
        encode(op.fnode, t->op_bl);
        break;
      case bluefs_transaction_t::OP_FILE_UPDATE_INC:
        encode(op.delta, t->op_bl);
        break;
      case bluefs_transaction_t::OP_FILE_REMOVE:
        encode(op.ino, t->op_bl);
        break;
      default:
        ADD_FAILURE() << "unexpected operation " << static_cast<int>(op.op);
        return;
    }
  }
}

// Writes a transaction back to the journal where it was read from. Its
// length has to stay within the blocks it took, which WriteOps() cannot
// change by more than a few bytes.
void WriteTransaction(const Layout& layout, const JournalRecord& record) {
  ceph::bufferlist bl;
  encode(record.t, bl);
  const int fd = ::open(DbDevice(layout).c_str(), O_WRONLY);
  ASSERT_GE(fd, 0);
  ASSERT_EQ(static_cast<ssize_t>(bl.length()),
            ::pwrite(fd, bl.c_str(), bl.length(), static_cast<off_t>(record.offset)));
  ::close(fd);
}

// Flips the bits of the byte at `offset` of a device file.
void FlipByte(const std::string& path, uint64_t offset) {
  const int fd = ::open(path.c_str(), O_RDWR);
  ASSERT_GE(fd, 0);
  unsigned char byte = 0;
  ASSERT_EQ(1, ::pread(fd, &byte, 1, static_cast<off_t>(offset)));
  byte ^= 0xff;
  ASSERT_EQ(1, ::pwrite(fd, &byte, 1, static_cast<off_t>(offset)));
  ::close(fd);
}

// The offset of the operations of a transaction on its device.
uint64_t OpsOffset(const JournalRecord& record) {
  return record.offset + 6 + 16 + 8 + 4;
}

TEST_F(BlueFSToolTest, ReadCommands) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);

  Result r = RunTool(Args(layout, {"bluefs-super-dump"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "\"superblock\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"uuid\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"log_fnode\"")) << r.out;

  r = RunTool(Args(layout, {"bluefs-log-dump"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "op_init")) << r.out;
  EXPECT_TRUE(Contains(r.out, "op_dir_create")) << r.out;
  EXPECT_TRUE(Contains(r.out, "op_file_update")) << r.out;

  r = RunTool(Args(layout, {"bluefs-files"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "\"name\":\"db/a\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"name\":\"db/b\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"name\":\"db.wal/000004.log\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"size\":70000")) << r.out;
  // The entries a directory keeps for itself are not files.
  EXPECT_FALSE(Contains(r.out, "\"name\":\"db/.\"")) << r.out;

  r = RunTool(Args(layout, {"bluefs-stats"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_FALSE(r.out.empty());

  r = RunTool(Args(layout, {"bluefs-stats-reset"}));
  EXPECT_EQ(0, r.status) << r.err;

  r = RunTool(Args(layout, {"bluefs-device-info"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "\"device\":\"db\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"total\":67108864")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"bluefs_used\":")) << r.out;

  r = RunTool(Args(layout, {"bluefs-spillover-cleaner-stats"}));
  EXPECT_EQ(0, r.status) << r.err;

  r = RunTool(Args(layout, {"bluefs-bdev-sizes"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_FALSE(r.out.empty());

  r = RunTool(Args(layout, {"free-dump"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "bluefs-db:")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"allocator_dump\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"capacity\":67108864")) << r.out;

  r = RunTool(Args(layout, {"free-dump", "--allocator", "bluefs-db"}));
  EXPECT_EQ(0, r.status) << r.err;
  // The volume has no WAL device, so it has no bluefs-wal allocator.
  r = RunTool(Args(layout, {"free-dump", "--allocator", "bluefs-wal"}));
  EXPECT_EQ(1, r.status) << r.out;

  for (const char* command :
       {"free-score", "free-fragmentation", "free-fragmentation-histogram"}) {
    r = RunTool(Args(layout, {command}));
    EXPECT_EQ(0, r.status) << command << ": " << r.err;
    EXPECT_FALSE(r.out.empty()) << command;
  }

  r = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "fsck success")) << r.out;

  // The settings of the journal rescue in Ceph's documentation.
  r = RunTool(Args(layout, {"fsck", "--bluefs_replay_recovery=true",
                            "--bluefs_replay_recovery_disable_compact=true"}));
  EXPECT_EQ(0, r.status) << r.err;
}

TEST_F(BlueFSToolTest, ExportAndImport) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);

  const std::string out_dir = dir_.path() + "/exported";
  Result r = RunTool(Args(layout, {"bluefs-export", "--out-dir", out_dir}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "db/a")) << r.out;
  std::string content;
  ASSERT_TRUE(ReadWholeFile(out_dir + "/db/a", &content));
  EXPECT_EQ(Pattern(5000), content);
  ASSERT_TRUE(ReadWholeFile(out_dir + "/db/b", &content));
  EXPECT_EQ(Pattern(70000), content);
  ASSERT_TRUE(ReadWholeFile(out_dir + "/db.wal/000004.log", &content));
  EXPECT_EQ(Pattern(1234), content);

  // A file the volume does not have yet.
  const std::string input = dir_.path() + "/imported";
  const std::string imported(30000, 'z');
  ASSERT_TRUE(WriteWholeFile(input, imported));
  r = RunTool(Args(layout, {"bluefs-import", "--input-file", input, "--dest-file", "db/c"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_EQ(imported, ReadFile(layout, "db", "c"));
  ExpectFilesIntact(layout);

  // Importing over a file that exists replaces it.
  const std::string replacement(100, 'y');
  ASSERT_TRUE(WriteWholeFile(input, replacement));
  r = RunTool(Args(layout, {"bluefs-import", "--input-file", input, "--dest-file", "db/a"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_EQ(replacement, ReadFile(layout, "db", "a"));
  EXPECT_EQ(imported, ReadFile(layout, "db", "c"));
  EXPECT_EQ(Pattern(70000), ReadFile(layout, "db", "b"));

  // The destination is <dir>/<name> inside the volume.
  r = RunTool(Args(layout, {"bluefs-import", "--input-file", input, "--dest-file", "c"}));
  EXPECT_EQ(2, r.status) << r.out;
}

TEST_F(BlueFSToolTest, DeviceInUseIsRefused) {
  const std::string main = MakeDevice("main", 64 << 20);
  const Layout layout{main, "", ""};
  CreateVolume(layout);

  CephContext cct;
  BlueFS fs(&cct);
  ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, main, false));
  ASSERT_EQ(0, fs.mount());
  const Result r = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(1, r.status);
  EXPECT_TRUE(Contains(r.err, "fsck failed")) << r.err;
  fs.umount(true);
}

TEST_F(BlueFSToolTest, UsageErrors) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);

  EXPECT_EQ(2, RunTool({}).status);
  EXPECT_EQ(2, RunTool({"--dev", layout.main}).status);
  EXPECT_EQ(2, RunTool(Args(layout, {"no-such-command"})).status);
  EXPECT_EQ(2, RunTool(Args(layout, {"fsck", "--no-such-option", "1"})).status);
  EXPECT_EQ(2, RunTool(Args(layout, {"fsck", "--bluefs_replay_recovery=maybe"})).status);
  EXPECT_EQ(2, RunTool({"fsck"}).status);
  EXPECT_EQ(2, RunTool(Args(layout, {"bluefs-export"})).status);
  EXPECT_EQ(2, RunTool(Args(layout, {"bluefs-bdev-new-wal", "--dev-target",
                                    dir_.path() + "/wal", "--size", "16X"}))
                       .status);
  EXPECT_EQ(0, RunTool({"--help"}).status);
}

TEST_F(BlueFSToolTest, Expand) {
  const std::string main = MakeDevice("main", 64 << 20);
  const Layout layout{main, "", ""};
  CreateVolume(layout);

  Result r = RunTool(Args(layout, {"bluefs-bdev-expand"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "1 : size 0x4000000 (64 MiB), nothing to do")) << r.out;

  // The device grows by 32 MiB.
  ASSERT_EQ(0, ::truncate(main.c_str(), (96 << 20)));
  r = RunTool(Args(layout, {"bluefs-bdev-expand"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "1 : size 0x6000000 (96 MiB), nothing to do")) << r.out;

  // The volume uses the new space.
  {
    CephContext cct;
    BlueFS fs(&cct);
    ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, main, false));
    ASSERT_EQ(0, fs.mount());
    EXPECT_EQ(96ull << 20, fs.get_block_device_size(BlueFS::BDEV_DB));
    EXPECT_GT(fs.get_free(BlueFS::BDEV_DB), (90ull << 20));
    fs.umount(true);
  }
  ExpectFilesIntact(layout);
}

TEST_F(BlueFSToolTest, NewWalDevice) {
  const std::string main = MakeDevice("main", 64 << 20);
  const std::string wal = dir_.path() + "/wal";
  const Layout before{main, "", ""};
  CreateVolume(before);

  Result r = RunTool(Args(before, {"bluefs-bdev-new-wal", "--dev-target", wal, "--size",
                                   "16M"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "WAL device added")) << r.out;

  // The volume now has a WAL device, and remembers that it has one.
  const Layout after{main, "", wal};
  r = RunTool(Args(after, {"fsck"}));
  EXPECT_EQ(0, r.status) << r.err;
  ExpectRefusedWithoutDevice(before);
  ExpectFilesIntact(after);

  // A new WAL file goes to the WAL device.
  {
    CephContext cct;
    BlueFS fs(&cct);
    for (const auto& [id, path] : DevicesOf(after)) {
      ASSERT_EQ(0, fs.add_block_device(id, path, false));
    }
    ASSERT_EQ(0, fs.mount());
    WritePatternFile(fs, "db.wal", "000008.log", 4096);
    fs.sync_metadata(false);
    fs.umount();
  }
  EXPECT_EQ(Pattern(4096), ReadFile(after, "db.wal", "000008.log"));
  r = RunTool(Args(after, {"bluefs-files"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "\"name\":\"db.wal/000008.log\",\"wal\":")) << r.out;

  // A second WAL device is refused.
  r = RunTool(Args(after, {"bluefs-bdev-new-wal", "--dev-target", dir_.path() + "/wal2",
                           "--size", std::to_string(16 << 20)}));
  EXPECT_EQ(2, r.status) << r.out;
}

TEST_F(BlueFSToolTest, NewDbDevice) {
  const std::string main = MakeDevice("main", 64 << 20);
  const std::string db = dir_.path() + "/db";
  const Layout before{main, "", ""};
  CreateVolume(before);

  Result r = RunTool(Args(before, {"bluefs-bdev-new-db", "--dev-target", db, "--size",
                                   std::to_string(32 << 20)}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "DB device added")) << r.out;

  // The main device is the slow device now.
  const Layout after{main, db, ""};
  r = RunTool(Args(after, {"fsck"}));
  EXPECT_EQ(0, r.status) << r.err;
  ExpectFilesIntact(after);
  r = RunTool(Args(after, {"bluefs-device-info"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "\"device\":\"slow\"")) << r.out;
  EXPECT_TRUE(Contains(r.out, "\"device\":\"db\"")) << r.out;

  // The device to add must exist, or its size must be given.
  r = RunTool(Args(after, {"bluefs-bdev-new-wal", "--dev-target", dir_.path() + "/wal"}));
  EXPECT_EQ(2, r.status) << r.out;
}

TEST_F(BlueFSToolTest, MigrateToExistingDevice) {
  const std::string main = MakeDevice("main", 64 << 20);
  const std::string wal = MakeDevice("wal", 16 << 20);
  const Layout before{main, "", wal};
  CreateVolume(before);

  // Moving the WAL to the main device leaves a volume without a WAL device.
  Result r = RunTool(Args(before, {"bluefs-bdev-migrate", "--devs-source", wal,
                                   "--dev-target", main}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "device removed:0 " + wal)) << r.out;

  // The volume remembers that it has no WAL device: attaching one is a
  // layout it does not have.
  const Layout after{main, "", ""};
  r = RunTool(Args(after, {"fsck"}));
  EXPECT_EQ(0, r.status) << r.err;
  r = RunTool(Args(before, {"fsck"}));
  EXPECT_EQ(1, r.status) << r.out;
  ExpectFilesIntact(after);

  // The WAL device cannot be a migration target.
  r = RunTool(Args(before, {"bluefs-bdev-migrate", "--devs-source", main, "--dev-target",
                            wal}));
  EXPECT_EQ(2, r.status) << r.out;
}

TEST_F(BlueFSToolTest, MigrateToNewDevice) {
  const std::string main = MakeDevice("main", 64 << 20);
  const std::string wal = MakeDevice("wal", 16 << 20);
  const std::string new_wal = dir_.path() + "/new-wal";
  const Layout before{main, "", wal};
  CreateVolume(before);

  Result r = RunTool(Args(before, {"bluefs-bdev-migrate", "--devs-source", wal,
                                   "--dev-target", new_wal, "--size",
                                   std::to_string(16 << 20)}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "device added: 0 " + new_wal)) << r.out;

  const Layout after{main, "", new_wal};
  r = RunTool(Args(after, {"fsck"}));
  EXPECT_EQ(0, r.status) << r.err;
  ExpectFilesIntact(after);

  // The main device of a volume without a dedicated DB device is the DB
  // device, and it can move to a new DB device.
  const std::string new_db = dir_.path() + "/new-db";
  r = RunTool(Args(after, {"bluefs-bdev-migrate", "--devs-source", main, "--dev-target",
                           new_db, "--size", std::to_string(32 << 20)}));
  EXPECT_EQ(0, r.status) << r.err;
  const Layout moved{main, new_db, new_wal};
  r = RunTool(Args(moved, {"fsck"}));
  EXPECT_EQ(0, r.status) << r.err;
  ExpectFilesIntact(moved);

  // The slow device of a volume with a dedicated DB device cannot.
  const std::string slow = MakeDevice("slow", 64 << 20);
  const std::string fast = MakeDevice("fast", 32 << 20);
  const Layout split{slow, fast, ""};
  CreateVolume(split);
  r = RunTool(Args(split, {"bluefs-bdev-migrate", "--devs-source", slow, "--dev-target",
                           dir_.path() + "/other", "--size", std::to_string(32 << 20)}));
  EXPECT_EQ(2, r.status) << r.out;
}

TEST_F(BlueFSToolTest, RevertWalToPlain) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);

  // CreateVolume() writes db.wal/000004.log in envelope format.
  {
    CephContext cct;
    BlueFS fs(&cct);
    ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, layout.main, false));
    ASSERT_EQ(0, fs.mount());
    BlueFS::FileReader* reader = nullptr;
    ASSERT_EQ(0, fs.open_for_read("db.wal", "000004.log", &reader, true));
    EXPECT_EQ(ENVELOPE_FIN, reader->file->fnode.encoding);
    delete reader;
    fs.umount(true);
  }

  const Result r = RunTool(Args(layout, {"revert-wal-to-plain"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "revert-wal-to-plain success")) << r.out;

  {
    CephContext cct;
    BlueFS fs(&cct);
    ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, layout.main, false));
    ASSERT_EQ(0, fs.mount());
    BlueFS::FileReader* reader = nullptr;
    ASSERT_EQ(0, fs.open_for_read("db.wal", "000004.log", &reader, true));
    EXPECT_EQ(PLAIN, reader->file->fnode.encoding);
    delete reader;
    fs.umount(true);
  }
  ExpectFilesIntact(layout);
}

TEST_F(BlueFSToolTest, Mkfs) {
  const std::string main = dir_.path() + "/main";
  const Layout layout{main, "", ""};

  // The device does not exist: its size has to be given.
  EXPECT_EQ(2, RunTool({"--dev", main, "mkfs"}).status);
  Result r = RunTool({"--dev", main, "--size", "64M", "mkfs"});
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "created volume")) << r.out;

  // The new volume is empty and consistent.
  r = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(0, r.status) << r.out << r.err;
  EXPECT_TRUE(Contains(r.out, "fsck success")) << r.out;
  r = RunTool(Args(layout, {"ls"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "0 files")) << r.out;

  // It takes files.
  {
    CephContext cct;
    BlueFS fs(&cct);
    ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, main, false));
    ASSERT_EQ(0, fs.mount());
    ASSERT_EQ(0, fs.mkdir("db"));
    WritePatternFile(fs, "db", "a", 5000);
    fs.sync_metadata(false);
    fs.umount();
  }
  r = RunTool(Args(layout, {"ls"}));
  EXPECT_TRUE(Contains(r.out, "db/a\t5000\t")) << r.out;

  // Formatting it again is refused, and --force replaces the volume.
  r = RunTool(Args(layout, {"mkfs"}));
  EXPECT_EQ(2, r.status) << r.out;
  EXPECT_TRUE(Contains(r.err, "--force")) << r.err;
  r = RunTool(Args(layout, {"mkfs", "--force"}));
  EXPECT_EQ(0, r.status) << r.err;
  r = RunTool(Args(layout, {"ls"}));
  EXPECT_TRUE(Contains(r.out, "0 files")) << r.out;

  // The journal does not fit into a device of 1 MiB.
  EXPECT_EQ(1, RunTool({"--dev", dir_.path() + "/small", "--size", "1M", "mkfs"}).status);
}

TEST_F(BlueFSToolTest, MkfsWithDbAndWalDevices) {
  const std::string main = dir_.path() + "/main";
  const std::string db = dir_.path() + "/db";
  const std::string wal = dir_.path() + "/wal";
  const Result r =
      RunTool({"--dev", main, "--db-dev", db, "--wal-dev", wal, "--size", "64M", "mkfs"});
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "db " + db)) << r.out;
  EXPECT_TRUE(Contains(r.out, "wal " + wal)) << r.out;

  const Layout layout{main, db, wal};
  Result check = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(0, check.status) << check.out << check.err;
  check = RunTool(Args(layout, {"stat"}));
  EXPECT_EQ(0, check.status) << check.err;
  EXPECT_TRUE(Contains(check.out, "slow: size ")) << check.out;
  EXPECT_TRUE(Contains(check.out, "db: size ")) << check.out;
  EXPECT_TRUE(Contains(check.out, "wal: size ")) << check.out;

  // The volume has all three devices, and needs them: without the WAL
  // device it cannot be checked, and without the DB device there is no
  // superblock on the device that takes its place.
  ExpectRefusedWithoutDevice({main, db, ""});
  // So does the journal dump, which reads the journal without mounting it.
  check = RunTool(Args({main, db, ""}, {"bluefs-log-dump"}));
  EXPECT_EQ(1, check.status) << check.out;
  EXPECT_TRUE(Contains(check.err, "No such device")) << check.err;
  check = RunTool(Args({main, "", wal}, {"fsck"}));
  EXPECT_EQ(1, check.status) << check.out;
  EXPECT_TRUE(Contains(check.out, "no BlueFS superblock")) << check.out;
}

TEST_F(BlueFSToolTest, LsAndStat) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);

  Result r = RunTool(Args(layout, {"ls"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "db/a\t5000\t")) << r.out;
  EXPECT_TRUE(Contains(r.out, "db/b\t70000\t")) << r.out;
  // The WAL file is in envelope format: on disk it is its 1234 bytes and
  // the headers of the envelopes.
  EXPECT_TRUE(Contains(r.out, "db.wal/000004.log\t1250\t")) << r.out;
  EXPECT_TRUE(Contains(r.out, "3 files, 76250 bytes")) << r.out;

  r = RunTool(Args(layout, {"ls", "db"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "2 files, 75000 bytes")) << r.out;
  EXPECT_FALSE(Contains(r.out, "db.wal/")) << r.out;
  EXPECT_EQ(1, RunTool(Args(layout, {"ls", "nope"})).status);

  r = RunTool(Args(layout, {"stat"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "db: size 67108864, used ")) << r.out;
  EXPECT_TRUE(Contains(r.out, "journal: ")) << r.out;
  EXPECT_TRUE(Contains(r.out, "files: 3, 76250 bytes")) << r.out;

  r = RunTool(Args(layout, {"stat", "db/b"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "db/b: ino ")) << r.out;
  EXPECT_TRUE(Contains(r.out, "size 70000")) << r.out;
  EXPECT_TRUE(Contains(r.out, "encoding plain")) << r.out;
  EXPECT_TRUE(Contains(r.out, "  db:0x")) << r.out;

  r = RunTool(Args(layout, {"stat", "db.wal/000004.log"}));
  EXPECT_EQ(0, r.status) << r.err;
  EXPECT_TRUE(Contains(r.out, "envelope")) << r.out;
  EXPECT_TRUE(Contains(r.out, "size 1250, mtime ")) << r.out;
  EXPECT_TRUE(Contains(r.out, "content 1234 bytes")) << r.out;

  EXPECT_EQ(1, RunTool(Args(layout, {"stat", "db/nope"})).status);
  EXPECT_EQ(2, RunTool(Args(layout, {"stat", "b"})).status);
}

TEST_F(BlueFSToolTest, ExportByName) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);
  const std::string out_dir = dir_.path() + "/exported";

  // <dir>/<name> and a bare <name>, and only the files named.
  Result r = RunTool(Args(layout, {"bluefs-export", "--out-dir", out_dir, "db/b", "000004.log"}));
  EXPECT_EQ(0, r.status) << r.err;
  std::string content;
  ASSERT_TRUE(ReadWholeFile(out_dir + "/db/b", &content));
  EXPECT_EQ(Pattern(70000), content);
  ASSERT_TRUE(ReadWholeFile(out_dir + "/db.wal/000004.log", &content));
  EXPECT_EQ(Pattern(1234), content);
  EXPECT_FALSE(ReadWholeFile(out_dir + "/db/a", &content));

  // A file the volume does not have.
  EXPECT_EQ(1, RunTool(Args(layout, {"bluefs-export", "--out-dir", out_dir, "db/nope"})).status);
  EXPECT_EQ(1, RunTool(Args(layout, {"bluefs-export", "--out-dir", out_dir, "nope"})).status);

  // A bare name that is in two directories has to be qualified.
  const std::string input = dir_.path() + "/imported";
  ASSERT_TRUE(WriteWholeFile(input, "x"));
  r = RunTool(Args(layout, {"bluefs-import", "--input-file", input, "--dest-file", "db.wal/a"}));
  ASSERT_EQ(0, r.status) << r.err;
  r = RunTool(Args(layout, {"bluefs-export", "--out-dir", out_dir, "a"}));
  EXPECT_EQ(2, r.status) << r.out;
  EXPECT_TRUE(Contains(r.err, "db/a, db.wal/a")) << r.err;
}

TEST_F(BlueFSToolTest, FsckFindsBadCrc) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);
  const std::vector<JournalRecord> journal = ReadJournal(layout);
  ASSERT_FALSE(journal.empty());
  // A byte of the operations of the first transaction.
  FlipByte(layout.main, OpsOffset(journal[0]) + 1);

  const Result r = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(1, r.status) << r.out;
  EXPECT_TRUE(Contains(r.out, "bad CRC")) << r.out;
  // The volume does not mount any more.
  EXPECT_EQ(1, RunTool(Args(layout, {"ls"})).status);
}

TEST_F(BlueFSToolTest, FsckFindsBadCrcThatMountTolerates) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);
  // A directory with a long name makes a transaction of more than one block.
  {
    CephContext cct;
    BlueFS fs(&cct);
    ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, layout.main, false));
    ASSERT_EQ(0, fs.mount());
    ASSERT_EQ(0, fs.mkdir(std::string(5000, 'x')));
    fs.sync_metadata(false);
    fs.umount();
  }
  const std::vector<JournalRecord> journal = ReadJournal(layout);
  const JournalRecord* damaged = nullptr;
  for (const JournalRecord& record : journal) {
    for (const Op& op : ReadOps(record.t)) {
      if (op.op == bluefs_transaction_t::OP_DIR_CREATE && op.dir.size() == 5000) {
        damaged = &record;
      }
    }
  }
  ASSERT_NE(nullptr, damaged);
  FlipByte(layout.main, OpsOffset(*damaged) + 1);

  // A mount stops at a transaction of more than one block that it cannot
  // decode, and succeeds.
  EXPECT_EQ(0, RunTool(Args(layout, {"ls"})).status);
  // fsck reports it.
  const Result r = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(1, r.status) << r.out;
  EXPECT_TRUE(Contains(r.out, "bad CRC")) << r.out;
}

TEST_F(BlueFSToolTest, FsckFindsOverlappingExtents) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);

  // Where db/a lies, and which ino db/b has.
  uint64_t offset_a = 0;
  uint64_t ino_b = 0;
  {
    CephContext cct;
    BlueFS fs(&cct);
    ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, layout.main, false));
    ASSERT_EQ(0, fs.mount());
    BlueFS::FileReader* reader = nullptr;
    ASSERT_EQ(0, fs.open_for_read("db", "a", &reader, true));
    offset_a = reader->file->fnode.extents[0].offset;
    delete reader;
    ASSERT_EQ(0, fs.open_for_read("db", "b", &reader, true));
    ino_b = reader->file->fnode.ino;
    delete reader;
    fs.umount(true);
  }

  // The first extent the journal gives db/b: move it onto db/a.
  std::vector<JournalRecord> journal = ReadJournal(layout);
  bool patched = false;
  for (JournalRecord& record : journal) {
    std::vector<Op> ops = ReadOps(record.t);
    for (Op& op : ops) {
      std::vector<bluefs_extent_t>* extents = nullptr;
      if (op.op == bluefs_transaction_t::OP_FILE_UPDATE && op.fnode.ino == ino_b) {
        extents = &op.fnode.extents;
      } else if (op.op == bluefs_transaction_t::OP_FILE_UPDATE_INC && op.delta.ino == ino_b) {
        extents = &op.delta.extents;
      }
      if (extents == nullptr || extents->empty()) {
        continue;
      }
      (*extents)[0].offset = offset_a;
      WriteOps(ops, &record.t);
      WriteTransaction(layout, record);
      patched = true;
      break;
    }
    if (patched) {
      break;
    }
  }
  ASSERT_TRUE(patched);

  const Result r = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(1, r.status) << r.out;
  EXPECT_TRUE(Contains(r.out, "overlaps ino ")) << r.out;
  // A mount refuses the volume.
  EXPECT_EQ(1, RunTool(Args(layout, {"ls"})).status);
}

TEST_F(BlueFSToolTest, FsckFindsOrphanFile) {
  const Layout layout{MakeDevice("main", 64 << 20), "", ""};
  CreateVolume(layout);

  // Take the link to db/b out of the journal: the file keeps its blocks,
  // and nothing refers to it any more.
  std::vector<JournalRecord> journal = ReadJournal(layout);
  bool patched = false;
  for (JournalRecord& record : journal) {
    std::vector<Op> ops = ReadOps(record.t);
    const size_t before = ops.size();
    ops.erase(std::remove_if(ops.begin(), ops.end(),
                             [](const Op& op) {
                               return op.op == bluefs_transaction_t::OP_DIR_LINK &&
                                      op.dir == "db" && op.name == "b";
                             }),
              ops.end());
    if (ops.size() != before) {
      WriteOps(ops, &record.t);
      WriteTransaction(layout, record);
      patched = true;
    }
  }
  ASSERT_TRUE(patched);

  const Result r = RunTool(Args(layout, {"fsck"}));
  EXPECT_EQ(1, r.status) << r.out;
  EXPECT_TRUE(Contains(r.out, "no directory links to it")) << r.out;
  // A mount refuses the volume.
  EXPECT_EQ(1, RunTool(Args(layout, {"ls"})).status);
}

}  // namespace
