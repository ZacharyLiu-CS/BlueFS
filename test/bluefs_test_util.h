//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).
//
// What the BlueFS tests share: a temporary directory, a file that stands in
// for a block device, and a byte pattern that depends on the position.

#pragma once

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
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "bluefs/BlueFS.h"
#include "gtest/gtest.h"

// The byte of the test pattern at `pos`. The pattern depends only on the
// position, and repeats only after 512 bytes, so that misplaced reads are
// detected.
inline char PatternByte(uint64_t pos) {
  return static_cast<char>((pos * 7 + (pos >> 8) * 13) & 0xff);
}

// Fills `buf` with the pattern for the range that starts at `offset`.
inline void FillPattern(char* buf, size_t len, uint64_t offset) {
  for (size_t i = 0; i < len; i++) {
    buf[i] = PatternByte(offset + i);
  }
}

inline bool MatchesPattern(const char* buf, size_t len, uint64_t offset) {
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

  ~TempDir() { Remove(); }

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
inline void WritePatternFile(BlueFS& fs, const std::string& dir,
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
inline void AssertPatternFile(BlueFS& fs, const std::string& dir,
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

// Reads a whole file of the host file system into `content`. Returns false
// if the file cannot be read.
inline bool ReadWholeFile(const std::string& path, std::string* content) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  *content = ss.str();
  return true;
}

// Writes `content` to a file of the host file system, replacing it.
// Returns false if the file cannot be written.
inline bool WriteWholeFile(const std::string& path, const std::string& content) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  return out.good();
}
