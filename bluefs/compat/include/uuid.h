//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// UUIDs, with the same interface as Ceph's include/uuid.h but without
// Boost: the 128 bits are a plain byte array.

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

#include <cstring>
#include <list>
#include <ostream>
#include <string>

#include "encoding.h"

namespace ceph {
class Formatter;
}

struct uuid_t {
  using value_type = unsigned char;
  using iterator = value_type*;
  using const_iterator = const value_type*;

  value_type data[16];

  static constexpr size_t static_size() { return 16; }
  iterator begin() { return data; }
  iterator end() { return data + 16; }
  const_iterator begin() const { return data; }
  const_iterator end() const { return data + 16; }
  constexpr size_t size() const { return 16; }
  bool is_nil() const {
    for (auto c : data) {
      if (c != 0) {
        return false;
      }
    }
    return true;
  }
};

inline bool operator==(const uuid_t& a, const uuid_t& b) {
  return std::memcmp(a.data, b.data, 16) == 0;
}
inline bool operator!=(const uuid_t& a, const uuid_t& b) { return !(a == b); }
inline bool operator<(const uuid_t& a, const uuid_t& b) {
  return std::memcmp(a.data, b.data, 16) < 0;
}
inline bool operator>(const uuid_t& a, const uuid_t& b) {
  return std::memcmp(a.data, b.data, 16) > 0;
}

struct uuid_d {
  uuid_t uuid;

  uuid_d() {
    std::memset(uuid.data, 0, sizeof(uuid.data));
  }

  bool is_zero() const { return uuid.is_nil(); }

  void generate_random();

  bool parse(const char* s);
  void print(char* s) const;

  std::string to_string() const;

  const char* bytes() const { return (const char*)uuid.data; }

  void encode(::ceph::buffer::list::contiguous_appender& p) const {
    p.append(reinterpret_cast<const char*>(&uuid), sizeof(uuid));
  }

  void bound_encode(size_t& p) const { p += sizeof(uuid); }

  void decode(::ceph::buffer::ptr::const_iterator& p) {
    assert((p.get_end() - p.get_pos()) >= (int)sizeof(*this));
    memcpy((char*)this, p.get_pos_add(sizeof(*this)), sizeof(*this));
  }

  void dump(ceph::Formatter* f) const;
  static std::list<uuid_d> generate_test_instances();
};
WRITE_CLASS_DENC_BOUNDED(uuid_d)

inline std::ostream& operator<<(std::ostream& out, const uuid_d& u) {
  char b[37];
  u.print(b);
  return out << b;
}

inline bool operator==(const uuid_d& l, const uuid_d& r) { return l.uuid == r.uuid; }
inline bool operator!=(const uuid_d& l, const uuid_d& r) { return l.uuid != r.uuid; }
inline bool operator<(const uuid_d& l, const uuid_d& r) { return l.uuid < r.uuid; }
inline bool operator>(const uuid_d& l, const uuid_d& r) { return l.uuid > r.uuid; }

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
