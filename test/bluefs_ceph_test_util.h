//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// What the tests ported from Ceph share: a buffer of random bytes and a file
// that stands in for a block device, both as Ceph's test_bluefs.cc and
// test_bluefs_ex.cc define them.
//
// The ported tests differ from Ceph's in what they need from Ceph itself:
// each test has a CephContext of its own (`CephContext cct;` at the top of
// the test, or a member of the fixture) in place of the process-wide
// g_ceph_context, sets the fields of `cct._conf` in place of calling
// set_val() on the configuration, and creates its files in a temporary
// directory.

#pragma once

#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdint>
#include <memory>
#include <random>
#include <string>

#include "bluefs/compat/include/ceph_assert.h"
#include "bluefs_test_util.h"

// `size` random bytes. As in Ceph's tests the generator is seeded the same
// way for every call.
inline std::unique_ptr<char[]> gen_buffer(uint64_t size) {
  std::unique_ptr<char[]> buffer = std::make_unique<char[]>(size);
  std::independent_bits_engine<std::default_random_engine, CHAR_BIT, unsigned char> e;
  std::generate(buffer.get(), buffer.get() + size, std::ref(e));
  return buffer;
}

// A file that stands in for a block device, as the TempBdev of Ceph's
// test_bluefs.cc: `path` is the file, and it is removed when the object goes
// away. The file lies in a temporary directory of its own, so that a test
// can have several devices.
class TempBdev {
 public:
  explicit TempBdev(uint64_t size) { Init(size); }
  TempBdev() = default;

  // Creates the file of `size` bytes.
  void Init(uint64_t size) {
    ceph_assert(dir_.ok());
    dev_ = std::make_unique<TempBlockDevice>(dir_.path(), size);
    ceph_assert(dev_->ok());
    path = dev_->path();
  }

  std::string path;

 private:
  TempDir dir_{"ceph"};
  std::unique_ptr<TempBlockDevice> dev_;
};
