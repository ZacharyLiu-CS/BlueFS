//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Ported from Ceph's src/test/objectstore/test_bluestore_vselector.cc (commit
// ada9ec24e70). The test is Ceph's; what it needs from Ceph itself is
// replaced: the test has a CephContext of its own in place of the
// process-wide g_ceph_context, and the selector is told that the policy is
// "use_some_extra" where Ceph reads bluestore_volume_selection_policy.

#include <iostream>
#include <sstream>
#include <gtest/gtest.h>

#include "bluefs/BlueFS.h"
#include "bluefs/bluefs_types.h"
#include "bluefs/compat/common/ceph_context.h"

using namespace std;

TEST(rocksdb_bluefs_vselector, basic) {

  uint64_t db_size = 168ull << 30;
  uint64_t level_base = 1ull << 30;
  size_t level_multi = 8;

  CephContext cct;
  RocksDBBlueFSVolumeSelector selector(
    10ull << 30,
    db_size,
    1000ull << 30,
    1ull << 30,
    level_base,
    level_multi,
    true /* bluestore_volume_selection_policy is "use_some_extra" */);
  selector.update_from_config(&cct);

  // taken from RocksDBBlueFSVolumeSelector::
  size_t log_bdev = 1; // LEVEL_LOG
  size_t wal_bdev = 2; // LEVEL_WAL
  size_t db_bdev = 3;  // LEVEL_DB
  size_t slow_bdev = 4;// LEVEL_SLOW
  bluefs_extent_t e;

  ASSERT_EQ(4, selector.get_extra_level());
  ASSERT_EQ(30ull << 30, selector.get_max_extra()); // 168GB - 1GB (L0) - 1GB (L1) - 8GB (L2) - 2*64GB (L3)
  ASSERT_EQ(30ull << 30, selector.get_effective_extra()); // no history so we get max extra

  ASSERT_EQ(0, selector.select_prefer_bdev((void*)log_bdev));
  ASSERT_EQ(0, selector.select_prefer_bdev((void*)wal_bdev));
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)db_bdev));
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));
  // 'Use' 138GB DB level data at DB vol
  for (size_t i = 0; i < 138; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    selector.add_usage((void*)db_bdev, e);
  }

  ASSERT_EQ(30ull << 30, selector.get_effective_extra()); // still 30GB is available

  ASSERT_EQ(0, selector.select_prefer_bdev((void*)log_bdev));
  ASSERT_EQ(0, selector.select_prefer_bdev((void*)wal_bdev));
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)db_bdev));
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));

  // 'Use' 20GB Slow level data at DB vol
  for (size_t i = 0; i < 20; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));
    selector.add_usage((void*)slow_bdev, e);
  }
  ASSERT_EQ(0, selector.select_prefer_bdev((void*)log_bdev));
  ASSERT_EQ(0, selector.select_prefer_bdev((void*)wal_bdev));
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)db_bdev));
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));

  // 'Use' 10GB more Slow level data at DB vol
  for (size_t i = 0; i < 10; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));
    selector.add_usage((void*)slow_bdev, e);
  }
  // now slow data to be targeted to slow dev
  ASSERT_EQ(0, selector.select_prefer_bdev((void*)log_bdev));
  ASSERT_EQ(0, selector.select_prefer_bdev((void*)wal_bdev));
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)db_bdev));
  ASSERT_EQ(2, selector.select_prefer_bdev((void*)slow_bdev));

  // 'Unuse' 10GB DB level data at DB vol, slow data still wouldn't fit
  // as it's exceeds the threshold
  for (size_t i = 0; i < 10; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    selector.sub_usage((void*)db_bdev, e);
  }
  ASSERT_EQ(2, selector.select_prefer_bdev((void*)slow_bdev));

  // 'Unuse' 10GB Slow level data at DB vol, slow data fits now
  for (size_t i = 0; i < 10; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    selector.sub_usage((void*)slow_bdev, e);
  }
  ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));

  // 'Unuse' remaining 20GB Slow level data at DB vol, slow data fits now
  for (size_t i = 0; i < 20; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    selector.sub_usage((void*)slow_bdev, e);
  }
  // 'Use' 30GB DB level data at DB vol to raise historic maximum, 10GB slow data fits only since now
  for (size_t i = 0; i < 30; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));
    selector.add_usage((void*)db_bdev, e);
  }
  ASSERT_EQ(10ull << 30, selector.get_effective_extra()); // reduced extra due to historic usage

  // 'Use' 10GB more slw level data at DB vol
  for (size_t i = 0; i < 10; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));
    selector.add_usage((void*)slow_bdev, e);
  }
  ASSERT_EQ(2, selector.select_prefer_bdev((void*)slow_bdev));
  ASSERT_EQ(10ull << 30, selector.get_effective_extra()); // reduced extra due to historic usage

  // 'Unuse' remaining 10GB Slow level data at DB vol
  for (size_t i = 0; i < 10; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    selector.sub_usage((void*)slow_bdev, e);
  }
  // 'Use' additional 10GB DB level data at DB vol to raise historic maximum, 10GB slow data wouldn't fit since now
  for (size_t i = 0; i < 10; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    ASSERT_EQ(1, selector.select_prefer_bdev((void*)slow_bdev));
    selector.add_usage((void*)db_bdev, e);
  }
  ASSERT_EQ(2, selector.select_prefer_bdev((void*)slow_bdev));
  ASSERT_EQ(0, selector.get_effective_extra()); // historic usage results in no extra

  // 'Unuse' 50GB DB level data, thi s wouldn't let slow data use DB volume anyway
  // due to updated historic maximum
  for (size_t i = 0; i < 50; i++) {
    e.bdev = 1; // DB dev
    e.length = 1ull * (1 << 30);
    selector.sub_usage((void*)db_bdev, e);
  }
  ASSERT_EQ(2, selector.select_prefer_bdev((void*)slow_bdev));
  ASSERT_EQ(0, selector.get_effective_extra()); // historic usage results in no extra

  {
    std::stringstream ss;
    selector.dump(ss);
    std::cout << ss.str() << std::endl;
  }
  {
    std::stringstream ss;
    ASSERT_NE(0, selector.get_max_db_total());
    selector.reset_history(ss);
    ASSERT_EQ(0, selector.get_max_db_total());
    selector.dump(ss);
    std::cout << ss.str() << std::endl;
    ASSERT_EQ(30ull << 30, selector.get_effective_extra()); // no history any more
  }

}
