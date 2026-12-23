//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Little-endian helpers with the same interface as Ceph's
// include/byteorder.h, without the Boost dependency.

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
#include <cstring>

#include "int_types.h"

template <typename T>
inline T swab(T val) {
  if constexpr (sizeof(T) == 1) {
    return val;
  } else if constexpr (sizeof(T) == 2) {
    uint16_t v;
    std::memcpy(&v, &val, sizeof(v));
    v = __builtin_bswap16(v);
    T r;
    std::memcpy(&r, &v, sizeof(r));
    return r;
  } else if constexpr (sizeof(T) == 4) {
    uint32_t v;
    std::memcpy(&v, &val, sizeof(v));
    v = __builtin_bswap32(v);
    T r;
    std::memcpy(&r, &v, sizeof(r));
    return r;
  } else {
    static_assert(sizeof(T) == 8);
    uint64_t v;
    std::memcpy(&v, &val, sizeof(v));
    v = __builtin_bswap64(v);
    T r;
    std::memcpy(&r, &v, sizeof(r));
    return r;
  }
}

template <typename T>
struct ceph_le {
 private:
  T v;

 public:
  ceph_le() = default;
  explicit ceph_le(T nv) { v = to_storage(nv); }
  ceph_le<T>& operator=(T nv) {
    v = to_storage(nv);
    return *this;
  }
  constexpr operator T() const { return from_storage(v); }
  friend inline bool operator==(ceph_le a, ceph_le b) { return a.v == b.v; }

 private:
  static constexpr T to_storage(T x) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return x;
#else
    return swab(x);
#endif
  }
  static constexpr T from_storage(T x) {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return x;
#else
    return swab(x);
#endif
  }
} __attribute__((packed));

using ceph_le64 = ceph_le<__u64>;
using ceph_le32 = ceph_le<__u32>;
using ceph_le16 = ceph_le<__u16>;

using ceph_les64 = ceph_le<__s64>;
using ceph_les32 = ceph_le<__s32>;
using ceph_les16 = ceph_le<__s16>;

inline ceph_les64 init_les64(__s64 x) {
  ceph_les64 v;
  v = x;
  return v;
}
inline ceph_les32 init_les32(__s32 x) {
  ceph_les32 v;
  v = x;
  return v;
}
inline ceph_les16 init_les16(__s16 x) {
  ceph_les16 v;
  v = x;
  return v;
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
