//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// Performance counters for the BlueFS port.

// The pragmas keep it warning-free under RocksDB's warning flags:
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

#include "perf_counters.h"

#include <mutex>
#include <stdexcept>

#include "../include/ceph_assert.h"
#include "Formatter.h"

PerfCountersBuilder::PerfCountersBuilder(CephContext* cct, const std::string& name,
                                         int first, int last)
    : counters_(new PerfCounters(name, first, last)) {}

PerfCountersBuilder::~PerfCountersBuilder() = default;

void PerfCountersBuilder::add_u64(int key, const char* name, const char* description,
                                  const char* unit, int prio, unit_t u) {
  ceph_assert(key >= counters_->first_ &&
              key < counters_->first_ + static_cast<int>(counters_->counters_.size()));
  ceph_assert(counters_->counters_[key - counters_->first_].name.empty());
  PerfCounters::counter_t& c = counters_->counters_[key - counters_->first_];
  c.name = name;
  c.description = description ? description : "";
  c.unit = unit ? unit : "";
  c.prio = prio;
}

void PerfCountersBuilder::add_u64_counter(int key, const char* name, const char* description,
                                           const char* unit, int prio, unit_t u) {
  add_u64(key, name, description, unit, prio, u);
}

void PerfCountersBuilder::add_time(int key, const char* name, const char* description,
                                   const char* unit, int prio) {
  add_u64(key, name, description, unit, prio, UNIT_NONE);
  counters_->counters_[key - counters_->first_].is_time = true;
}

void PerfCountersBuilder::add_time_avg(int key, const char* name, const char* description,
                                       const char* unit, int prio) {
  add_time(key, name, description, unit, prio);
}

PerfCounters* PerfCountersBuilder::create_perf_counters() {
  ceph_assert(!created_);
  created_ = true;
  return counters_.release();
}

PerfCounters::PerfCounters(const std::string& name, int first, int last)
    : name_(name), first_(first), counters_(last > first ? last - first : 0) {}

PerfCounters::~PerfCounters() = default;

PerfCounters::counter_t& PerfCounters::at(int idx) {
  ceph_assert(idx >= first_ && idx < first_ + static_cast<int>(counters_.size()));
  return counters_[idx - first_];
}

const PerfCounters::counter_t& PerfCounters::at(int idx) const {
  ceph_assert(idx >= first_ && idx < first_ + static_cast<int>(counters_.size()));
  return counters_[idx - first_];
}

void PerfCounters::inc(int idx, uint64_t v) {
  PerfCounters::PerfCounters::counter_t& c = at(idx);
  if (c.is_time) {
    tinc(idx, utime_t(v / 1000000000ull, v % 1000000000ull));
  } else {
    c.value.fetch_add(v, std::memory_order_relaxed);
  }
}

void PerfCounters::dec(int idx, uint64_t v) { at(idx).value.fetch_sub(v, std::memory_order_relaxed); }

void PerfCounters::set(int idx, uint64_t v) { at(idx).value.store(v, std::memory_order_relaxed); }

uint64_t PerfCounters::get(int idx) const { return at(idx).value.load(std::memory_order_relaxed); }

void PerfCounters::tinc(int idx, const utime_t& v) {
  PerfCounters::PerfCounters::counter_t& c = at(idx);
  ceph_assert(c.is_time);
  std::lock_guard l(lock_);
  ++c.avgcount;
  c.sum = utime_t(c.sum.sec() + v.sec(), c.sum.nsec() + v.nsec());
}

void PerfCounters::tset(int idx, const utime_t& v) {
  PerfCounters::PerfCounters::counter_t& c = at(idx);
  ceph_assert(c.is_time);
  std::lock_guard l(lock_);
  c.avgcount = 1;
  c.sum = v;
}

utime_t PerfCounters::tget(int idx) const {
  const PerfCounters::PerfCounters::counter_t& c = at(idx);
  std::lock_guard l(lock_);
  return c.sum;
}

uint64_t PerfCounters::get_tavg_us(int idx) const {
  const PerfCounters::PerfCounters::counter_t& c = at(idx);
  std::lock_guard l(lock_);
  if (c.avgcount == 0) {
    return 0;
  }
  return c.sum.to_nsec() / 1000ull / c.avgcount;
}

void PerfCounters::dump_formatted(ceph::Formatter* f, bool schema,
                                    select_labeled_t label) const {
  for (const auto& c : counters_) {
    if (c.name.empty()) {
      continue;
    }
    if (c.is_time) {
      // Time counters report the sample count and the accumulated time in
      // seconds, as Ceph's dumps do.
      std::lock_guard l(lock_);
      const uint64_t avgcount = c.avgcount;
      const double sum = static_cast<double>(c.sum.to_nsec()) / 1000000000.0;
      f->open_object_section(c.name);
      f->dump_int("avgcount", avgcount);
      f->dump_float("sum", sum);
      f->close_section();
    } else {
      f->dump_int(c.name, c.value.load(std::memory_order_relaxed));
    }
  }
}

void PerfCountersCollection::add(PerfCounters* counters) {
  std::lock_guard l(lock_);
  counters_.push_back(counters);
}

void PerfCountersCollection::remove(PerfCounters* counters) {
  std::lock_guard l(lock_);
  for (auto it = counters_.begin(); it != counters_.end(); ++it) {
    if (*it == counters) {
      counters_.erase(it);
      break;
    }
  }
}


#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
