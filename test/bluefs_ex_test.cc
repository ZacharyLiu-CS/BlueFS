//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Ported from Ceph's src/test/objectstore/test_bluefs_ex.cc (commit
// ada9ec24e70). The test is Ceph's; what it needs from Ceph itself is
// replaced: every process of the test has a CephContext of its own in place
// of the process-wide g_ceph_context, sets the fields of its configuration
// in place of calling set_val(), and creates its device in a temporary
// directory.

#include <sys/wait.h>
#include <stdio.h>
#include <string.h>
#include <iostream>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <thread>
#include <gtest/gtest.h>

#include "bluefs/BlueFS.h"
#include "bluefs/compat/common/ceph_context.h"
#include "bluefs/compat/include/ceph_assert.h"
#include "bluefs/compat/include/uuid.h"
#include "bluefs_test_util.h"

using namespace std;

// As the TempBdev of Ceph's test_bluefs_ex.cc: the device is named, created
// and removed in separate steps. Here it lies in a temporary directory of
// the object, which is made when the object is.
class TempBdev {
public:
  TempBdev() {}
  ~TempBdev() {}
  void choose_name() {}
  void create_bdev(uint64_t size) {
    dev = std::make_unique<TempBlockDevice>(dir.path(), size);
    ceph_assert(dir.ok() && dev->ok());
    path = dev->path();
  }
  void rm_bdev() {
    ceph_assert(!path.empty());
    dev.reset();
    path.clear();
  }
  std::string path;
private:
  TempDir dir{"ceph-ex"};
  std::unique_ptr<TempBlockDevice> dev;
};


class BlueFS_ex : virtual public ::testing::Test {

public:
  explicit BlueFS_ex()
  {
  }
  // The port has no process-wide context: every process of the test, which
  // is a fork of the one running the test, makes its own.
  CephContext* init_ceph()
  {
    return new CephContext();
  }

  void SetUp() override
  {
  }
  void TearDown() override
  {
  }

  void grow_log_interrupt_on_compact(pid_t parent_pid, uint32_t stop_point)
  {
    auto cct = init_ceph();
    cct->_conf.bluefs_alloc_size = 4096;
    cct->_conf.bluefs_shared_alloc_size = 4096;
    cct->_conf.bluefs_compact_log_sync = false;
    cct->_conf.bluefs_log_compact_min_size = 1048576;

    auto stop_at_fixed_point = [&](uint32_t i) -> void {
      if (i == stop_point) _exit(107);
    };
    BlueFS fs(cct);
    fs.tracepoint_async_compact = stop_at_fixed_point;
    ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, bdev.path, false));
    uuid_d fsid;
    ASSERT_EQ(0, fs.mkfs(fsid, {BlueFS::BDEV_DB, false, false}));
    ASSERT_EQ(0, fs.mount());
    ASSERT_EQ(0, fs.maybe_verify_layout({BlueFS::BDEV_DB, false, false}));
    ASSERT_EQ(0, fs.mkdir("dir"));

    auto fill = [&](uint32_t filenum) {
      char data[2000] = {'x'};
      BlueFS::FileWriter *h;
      ASSERT_EQ(0, fs.open_for_write("dir", "file"+to_string(filenum), &h, false));
      for (size_t i = 0; i < 10000; i++) {
        h->append(data, 2000);
        fs.fsync(h);
      }
      fs.close_writer(h);
    };
    std::thread thr[10];
    for (int i=0; i< 10;i++) {
      thr[i] = std::thread(fill, i);
    }
    for (int i=0; i< 10;i++) {
      thr[i].join();
    }
    EXPECT_TRUE(false && "reaching this point means test was not executed");
    exit(111);
  }

  TempBdev bdev;
};

TEST_F(BlueFS_ex, test_interrupted_compaction)
{
  for (uint32_t stop_point = 1; stop_point <= 6; stop_point++)
  {
    pid_t fork_for_test = fork();
    if (fork_for_test != 0) {
      int stat;
      waitpid(fork_for_test, &stat, 0);
      ASSERT_TRUE(WIFEXITED(stat));
      ASSERT_TRUE(WEXITSTATUS(stat) == 0);
      continue;
    }
    pid_t parent_pid = getpid();
    uint64_t size = 1048576LL * (2 * 1024 + 128);
    bdev.choose_name();
    bdev.create_bdev(size);
    pid_t fork_pid = fork();
    if (fork_pid == 0) {
      std::cout << "growing BlueFS log for async compact, stop at #" << (int)stop_point << std::endl;
      grow_log_interrupt_on_compact(parent_pid, stop_point);
    } else {
      int stat;
      std::cout << "waiting for compaction to terminate" << std::endl;
      waitpid(fork_pid, &stat, 0);
      std::cout << "done code=" << WEXITSTATUS(stat) << std::endl;
      if(!WIFEXITED(stat) || WEXITSTATUS(stat) != 107) exit(107);
      auto cct = init_ceph();
      cct->_conf.bluefs_alloc_size = 4096;
      cct->_conf.bluefs_shared_alloc_size = 4096;
      cct->_conf.bluefs_compact_log_sync = false;
      cct->_conf.bluefs_log_compact_min_size = 1048576;

      BlueFS fs(cct);
      ASSERT_EQ(0, fs.add_block_device(BlueFS::BDEV_DB, bdev.path, false));
      // fs.log_dump();
      ASSERT_EQ(0, fs.mount());
      fs.umount();
    }
    bdev.rm_bdev();
    exit(0); //this terminates one loop of 'fork_for_test'
  }

}
