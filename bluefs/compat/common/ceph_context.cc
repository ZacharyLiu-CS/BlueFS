//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// CephContext for the BlueFS port.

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

#include "ceph_context.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <stdexcept>
#include <thread>

#include "perf_counters.h"
#include "subsys.h"

namespace {

template <typename T>
[[noreturn]] void unknown_option(const std::string& name) {
  throw std::invalid_argument("md_config_t::get_val: unknown option '" + name + "'");
}

}  // namespace

int md_config_t::get_subsys_conf(int subsys) const {
  switch (subsys) {
    case ceph_subsys_bluestore:
      return debug_bluestore;
    case ceph_subsys_bluefs:
      return debug_bluefs;
    case ceph_subsys_bdev:
      return debug_bdev;
    case ceph_subsys_allocator:
      return debug_allocator;
    default:
      return 0;
  }
}

template <>
bool md_config_t::get_val<bool>(const std::string& name) const {
  if (name == "bluefs_wal_envelope_mode") {
    return bluefs_wal_envelope_mode;
  }
  unknown_option<bool>(name);
}

template <>
uint64_t md_config_t::get_val<uint64_t>(const std::string& name) const {
  if (name == "bluestore_hybrid_alloc_mem_cap") {
    // Ceph's default for this option.
    return 1024ull * 1024 * 1024;
  }
  if (name == "bluestore_volume_selection_reserved") {
    return bluestore_volume_selection_reserved;
  }
  unknown_option<uint64_t>(name);
}

template <>
double md_config_t::get_val<double>(const std::string& name) const {
  if (name == "bluestore_btree2_alloc_weight_factor") {
    // Ceph's default for this option.
    return 1.0;
  }
  unknown_option<double>(name);
}

template <>
int md_config_t::get_val<int>(const std::string& name) const {
  unknown_option<int>(name);
}

template <>
unsigned md_config_t::get_val<unsigned>(const std::string& name) const {
  unknown_option<unsigned>(name);
}

template <>
std::string md_config_t::get_val<std::string>(const std::string& name) const {
  if (name == "bluefs_allocator") {
    return bluefs_allocator;
  }
  unknown_option<std::string>(name);
}

CephContext::CephContext()
    : perfcounters_collection_(new PerfCountersCollection()) {}

CephContext::~CephContext() = default;

void CephContext::set_log_function(LogFunction fn) {
  std::lock_guard l(log_lock_);
  log_function_ = std::move(fn);
}

void CephContext::log_line(std::string_view line) {
  std::lock_guard l(log_lock_);
  if (log_function_) {
    log_function_(line);
  } else {
    std::fwrite(line.data(), 1, line.size(), stderr);
  }
}

namespace ceph {

std::string format_log_line(int level) {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const auto secs = time_point_cast<seconds>(now);
  const auto ms = duration_cast<milliseconds>(now - secs).count();
  std::time_t t = system_clock::to_time_t(secs);
  std::tm tm;
  gmtime_r(&t, &tm);
  char stamp[32];
  std::strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tm);
  const auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
  char prefix[96];
  std::snprintf(prefix, sizeof(prefix), "%s.%03d+0000 %08x %d ", stamp,
                static_cast<int>(ms), static_cast<unsigned int>(tid), level);
  return prefix;
}

}  // namespace ceph

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
