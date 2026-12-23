//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// BlockDevice and IOContext plumbing for the BlueFS port: the methods of the
// vendored blk/BlockDevice.h that Ceph defines in blk/Device.cc. Every block
// device the port creates is a PosixBlockDevice.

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

#include <cerrno>

#include "BlockDevice.h"
#include "PosixBlockDevice.h"

BlockDevice* BlockDevice::create(CephContext* cct, const std::string& path, aio_callback_t cb,
                                 void* cbpriv, aio_callback_t d_cb, void* d_cbpriv,
                                 const char* dev_name) {
  return new PosixBlockDevice(cct, cb, cbpriv, d_cb, d_cbpriv, dev_name, path);
}

void BlockDevice::collect_alerts(osd_alert_list_t& alerts, const std::string& device_name) {}

bool BlockDevice::is_valid_io(uint64_t off, uint64_t len) const {
  // off + len overflow check
  if (off + len < off) {
    return false;
  }
  if (off + len > size) {
    return false;
  }
  return true;
}

uint64_t IOContext::get_num_ios() const {
  return num_pending.load() + num_running.load();
}

void IOContext::release_running_aios() {
  std::lock_guard l(lock);
  // drop references; the aios are already complete
  running_aios.clear();
}

void IOContext::aio_wait() {
  std::unique_lock l(lock);
  while (num_running.load() > 0) {
    cond.wait(l);
  }
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
