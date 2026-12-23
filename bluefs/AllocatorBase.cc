//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Ported from Ceph's os/bluestore/AllocatorBase.cc. See bluefs/README.md for the changes
// made for the port.
//
// -*- mode:C++; tab-width:8; c-basic-offset:2; indent-tabs-mode:nil -*-
// vim: ts=8 sw=2 sts=2 expandtab

// Ceph's code, changed only as bluefs/README.md describes. The pragmas keep it warning-free under RocksDB's warning flags:
// -Wshadow for constructor parameters named like the members they initialise,
// -Wdeprecated-copy for a Ceph type with a copy constructor but no copy
// assignment, -Wunused-parameter for the parameters an interface defines
// that are not used here, and -Wimplicit-fallthrough for switch statements
// that deliberately fall through.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wdeprecated-copy"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif

#include "Allocator.h"
#include <bit>
#include "StupidAllocator.h"
#include "compat/common/debug.h"
#include "AllocatorBase.h"

#define dout_subsys ceph_subsys_bluestore

using std::string;
using std::to_string;

using ceph::bufferlist;
using ceph::Formatter;

AllocatorBase::AllocatorBase(std::string_view name,
                     int64_t _capacity,
                     int64_t _block_size)
  : Allocator(name, _capacity, _block_size)
{
  AllocatorBase::name = name;
}

AllocatorBase::~AllocatorBase() = default;

const string& AllocatorBase::get_name() const {
  return name;
}

/*************
* AllocatorBase::FreeStateHistogram
*************/
using std::function;

void AllocatorBase::FreeStateHistogram::record_extent(uint64_t alloc_unit,
                                                  uint64_t off,
                                                  uint64_t len)
{
  size_t idx = myTraits._get_bucket(len);
  ceph_assert(idx < buckets.size());
  ++buckets[idx].total;

  // now calculate the bucket for the chunk after alignment,
  // resulting chunks shorter than alloc_unit are discarded
  auto delta = p2roundup(off, alloc_unit) - off;
  if (len >= delta + alloc_unit) {
    len -= delta;
    idx = myTraits._get_bucket(len);
    ceph_assert(idx < buckets.size());
    ++buckets[idx].aligned;
    buckets[idx].alloc_units += len / alloc_unit;
  }
}
void AllocatorBase::FreeStateHistogram::foreach(
  function<void(uint64_t max_len,
                uint64_t total,
                uint64_t aligned,
                uint64_t unit)> cb)
{
  size_t i = 0;
  for (const auto& b : buckets) {
    cb(myTraits._get_bucket_max(i),
      b.total, b.aligned, b.alloc_units);
    ++i;
  }
}
void AllocatorPerf::_init_logger(std::string_view name) {
  PerfCountersBuilder b(cct,
                        "bluestore-alloc-" + std::string(name),
                        l_bluestore_allocator_first,
                        l_bluestore_allocator_last);

  b.add_time_avg(l_bluestore_allocator_alloc_process_lat,
    "alloc_process_lat",
    "Allocator processing latency while holding lock",
    "apl",
    PerfCountersBuilder::PRIO_USEFUL);
  b.add_time_avg(l_bluestore_allocator_lock_wait_lat,
    "lock_wait_lat",
    "Allocator lock wait latency",
    "lwl",
    PerfCountersBuilder::PRIO_USEFUL);
  b.add_time_avg(l_bluestore_allocator_nolock_process_lat,
    "nolock_process_lat",
    "Allocator lockless fast-path allocation latency",
    "fpl",
    PerfCountersBuilder::PRIO_USEFUL);

  logger = b.create_perf_counters();

  cct->get_perfcounters_collection()->add(logger);
}
void AllocatorPerf::_shutdown_logger() {
  if (logger) {
    cct->get_perfcounters_collection()->remove(logger);
    delete logger;
    logger = nullptr;
  }
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
