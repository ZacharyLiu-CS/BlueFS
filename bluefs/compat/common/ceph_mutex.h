//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Minimal stand-in for Ceph's common/ceph_mutex.h: the same type names and
// factories, backed by the standard mutexes. The debug-only lock tracking of
// the original is not carried over.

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

#include <condition_variable>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>

namespace ceph {

using mutex = std::mutex;
using condition_variable = std::condition_variable;
using shared_mutex = std::shared_mutex;

template <class... A>
inline mutex make_mutex(const char*, A&&...) {
  return mutex();
}

template <class... A>
inline shared_mutex make_shared_mutex(const std::string&, A&&...) {
  return shared_mutex();
}

}  // namespace ceph

// Ceph's helper reports whether the calling thread holds the lock. A
// std::mutex cannot be queried, so this only yields to the mutex.
#define ceph_mutex_is_locked(m) (((void)(m)), true)

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
