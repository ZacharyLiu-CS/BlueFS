//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Performance counters for the BlueFS port: the part of Ceph's
// common/perf_counters.h that BlueFS and the allocator use. As in Ceph, the
// counter classes are in the global namespace. Counters are plain values;
// time counters also keep a sum and a sample count so that an average can be
// reported.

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

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../include/utime.h"

#include "Formatter.h"

class CephContext;
class PerfCounters;

namespace ceph {
class Formatter;
}  // namespace ceph

enum unit_t : uint8_t {
  UNIT_NONE = 0,
  UNIT_BYTES,
  UNIT_KILOBYTES,
  UNIT_MEGABYTES,
  UNIT_GIGABYTES,
  UNIT_TERABYTES,
  UNIT_PETABYTES,
  UNIT_EXABYTES,
  UNIT_MILLISECONDS,
  UNIT_SECONDS,
};

// Which counters of a PerfCounters object a dump includes.
enum class select_labeled_t : int {
  unlabeled = 0,
  labeled = 1,
  combined = 2,
};

class PerfCountersBuilder {
 public:
  // How important a counter is; mirrors Ceph's priorities.
  enum {
    PRIO_CRITICAL = 0,
    PRIO_USEFUL = 1,
    PRIO_INTERESTING = 2,
    PRIO_VERBOSE = 3,
  };

  PerfCountersBuilder(CephContext* cct, const std::string& name, int first, int last);
  ~PerfCountersBuilder();

  PerfCountersBuilder(const PerfCountersBuilder&) = delete;
  PerfCountersBuilder& operator=(const PerfCountersBuilder&) = delete;

  void add_u64(int key, const char* name, const char* description = nullptr,
               const char* unit = nullptr, int prio = PRIO_USEFUL,
               unit_t u = UNIT_NONE);
  void add_u64_counter(int key, const char* name, const char* description = nullptr,
                       const char* unit = nullptr, int prio = PRIO_USEFUL,
                       unit_t u = UNIT_NONE);
  void add_time(int key, const char* name, const char* description = nullptr,
                const char* unit = nullptr, int prio = PRIO_USEFUL);
  void add_time_avg(int key, const char* name, const char* description = nullptr,
                    const char* unit = nullptr, int prio = PRIO_USEFUL);

  // Releases the counters to the caller; the builder must not be used again.
  PerfCounters* create_perf_counters();

 private:
  std::unique_ptr<PerfCounters> counters_;
  bool created_ = false;
};

class PerfCounters {
 public:
  ~PerfCounters();

  PerfCounters(const PerfCounters&) = delete;
  PerfCounters& operator=(const PerfCounters&) = delete;

  void inc(int idx, uint64_t v = 1);
  void dec(int idx, uint64_t v = 1);
  void set(int idx, uint64_t v);
  uint64_t get(int idx) const;

  // Time counters: accumulate a duration into the average.
  void tinc(int idx, const utime_t& v);
  void tset(int idx, const utime_t& v);
  utime_t tget(int idx) const;
  void tinc_with_max(int idx, const utime_t& v) { tinc(idx, v); }
  void tinc(int idx, const ceph::signedspan& v) { tinc(idx, utime_t(v)); }
  void tinc_with_max(int idx, const ceph::signedspan& v) { tinc(idx, utime_t(v)); }
  uint64_t get_tavg_us(int idx) const;

  void dump_formatted(ceph::Formatter* f, bool schema = false,
                      select_labeled_t label = select_labeled_t::unlabeled) const;

 private:
  friend class PerfCountersBuilder;
  PerfCounters(const std::string& name, int first, int last);

  struct counter_t {
    std::string name;
    std::string description;
    std::string unit;
    int prio = PerfCountersBuilder::PRIO_USEFUL;
    bool is_time = false;
    std::atomic<uint64_t> value{0};
    // time counters only; guarded by the PerfCounters' lock
    uint64_t avgcount = 0;
    utime_t sum;
  };

  const std::string name_;
  const int first_;
  std::vector<counter_t> counters_;
  mutable std::mutex lock_;

  counter_t& at(int idx);
  const counter_t& at(int idx) const;
};

// The set of counters registered with a context.
class PerfCountersCollection {
 public:
  void add(PerfCounters* counters);
  void remove(PerfCounters* counters);

 private:
  std::mutex lock_;
  std::vector<PerfCounters*> counters_;
};

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
