//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Minimal stand-in for Ceph's include/mempool.h. BlueFS tags its objects with
// the mempool helpers; here they are plain containers and plain new/delete,
// with the pool names kept so that the BlueFS sources stay unchanged.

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

#include <cstdlib>
#include <list>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "ceph_assert.h"

namespace mempool {

enum pool_index_t {
  mempool_anon,
  mempool_bluefs_file_reader,
  mempool_bluefs_file_writer,
};

namespace bluestore_alloc {

// Ceph's allocators take their map's allocator as a template parameter.
template <class T>
using pool_allocator = std::allocator<T>;

}  // namespace bluestore_alloc

namespace bluefs {

template <class K, class V, class C = std::less<K>>
using map = std::map<K, V, C>;

template <class K, class V, class H = std::hash<K>>
using unordered_map = std::unordered_map<K, V, H>;

template <class T>
using vector = std::vector<T>;

template <class T>
using list = std::list<T>;

}  // namespace bluefs

}  // namespace mempool

#define MEMPOOL_CLASS_HELPERS()                                         \
  void* operator new(size_t size);                                      \
  void* operator new[](size_t size) noexcept {                          \
    ceph_abort_msg("no array new");                                     \
    return nullptr;                                                     \
  }                                                                     \
  void operator delete(void*);                                          \
  void operator delete[](void*) { ceph_abort_msg("no array delete"); }

#define MEMPOOL_DEFINE_OBJECT_FACTORY(obj, factoryname, pool)           \
  void* obj::operator new(size_t size) { return ::malloc(size); }       \
  void obj::operator delete(void* p) { ::free(p); }

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
