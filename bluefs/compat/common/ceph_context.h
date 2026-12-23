//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Stand-in for Ceph's common/ceph_context.h. CephContext carries what the
// ported sources get from it: the configuration values they read, the
// registry of performance counters and the destination of their log lines.
// As in Ceph, CephContext and md_config_t are in the global namespace.

#pragma once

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

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "Thread.h"
#include "perf_counters.h"
#include "../include/buffer_fwd.h"

class AdminSocket;
class PerfCounters;
class PerfCountersCollection;

// The configuration BlueFS reads. Field names and defaults are those of the
// corresponding Ceph options; see bluefs/README.md for the differences.
class md_config_t {
 public:
  // debug levels: a log line is emitted when its level is at most
  // debug_logger and at most the level of its subsystem
  int debug_logger = 1;
  int debug_bluestore = 1;
  int debug_bluefs = 1;
  int debug_bdev = 1;
  int debug_allocator = 1;

  // bluefs_* options
  // Ceph's default is "hybrid"; the port provides the "stupid" allocator.
  std::string bluefs_allocator = "stupid";
  uint64_t bluefs_alloc_size = 1024 * 1024;
  bool bluefs_buffered_io = true;
  bool bluefs_check_for_zeros = false;
  bool bluefs_check_volume_selector_often = false;
  bool bluefs_check_volume_selector_on_mount = false;
  bool bluefs_compact_log_sync = false;
  bool bluefs_debug_force_slow = false;
  double bluefs_failed_shared_alloc_cooldown = 600;
  double bluefs_log_compact_min_ratio = 5;
  uint64_t bluefs_log_compact_min_size = 16 * 1024 * 1024;
  bool bluefs_log_replay_check_allocations = true;
  uint64_t bluefs_max_log_runway = 4 * 1024 * 1024;
  uint64_t bluefs_max_prefetch = 1024 * 1024;
  uint64_t bluefs_min_flush_size = 512 * 1024;
  uint64_t bluefs_min_log_runway = 1024 * 1024;
  bool bluefs_replay_recovery = false;
  bool bluefs_replay_recovery_disable_compact = false;
  uint64_t bluefs_shared_alloc_size = 64 * 1024;
  bool bluefs_spillover_cleaner = false;
  double bluefs_spillover_cleaner_work_ratio = 0.1;
  unsigned bluefs_spillover_idle_time = 1200;
  bool bluefs_sync_write = false;
  bool bluefs_wal_envelope_mode = true;

  // bluestore_* options that BlueFS and the allocator read
  int bluestore_debug_small_allocations = 0;
  uint64_t bluestore_volume_selection_reserved = 0;
  double bluestore_volume_selection_reserved_factor = 2;

  // Ceph code reaches the fields through cct->_conf->name.
  md_config_t* operator->() { return this; }
  const md_config_t* operator->() const { return this; }

  int get_subsys_conf(int subsys) const;

  // Lookups by option name, as Ceph code does for a few options. Throws
  // std::invalid_argument for a name the port does not know.
  template <typename T>
  T get_val(const std::string& name) const;
};

class CephContext {
 public:
  CephContext();
  ~CephContext();

  CephContext(const CephContext&) = delete;
  CephContext& operator=(const CephContext&) = delete;

  md_config_t _conf;

  PerfCountersCollection* get_perfcounters_collection() {
    return perfcounters_collection_.get();
  }

  // The port has no admin socket.
  AdminSocket* get_admin_socket() { return nullptr; }

  // Where log lines go. By default they are written to stderr. Install a
  // function to send them elsewhere, for example to a RocksDB logger.
  using LogFunction = std::function<void(std::string_view line)>;
  void set_log_function(LogFunction fn);

  // Writes one finished log line to the destination. Called by the logging
  // macros in common/dout.h.
  void log_line(std::string_view line);

 private:
  std::unique_ptr<PerfCountersCollection> perfcounters_collection_;
  std::mutex log_lock_;
  LogFunction log_function_;
};

namespace ceph {

// A log line's prefix: time, thread and level. Ceph's log lines start
// with it.
std::string format_log_line(int level);

}  // namespace ceph

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
