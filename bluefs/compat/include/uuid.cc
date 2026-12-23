//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// UUIDs for the BlueFS port.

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

#include "uuid.h"

#include <cstdio>
#include <random>

#include "../common/Formatter.h"

void uuid_d::generate_random() {
  // 128 bits from a generator seeded by the system's random device.
  std::random_device rd;
  std::mt19937_64 gen((static_cast<uint64_t>(rd()) << 32) ^ rd());
  for (auto& byte : uuid.data) {
    byte = static_cast<unsigned char>(gen() & 0xff);
  }
}

bool uuid_d::parse(const char* s) {
  // Accepts exactly the canonical 8-4-4-4-12 hexadecimal form.
  const size_t len = std::strlen(s);
  if (len != 36 || s[8] != '-' || s[13] != '-' || s[18] != '-' || s[23] != '-') {
    return false;
  }
  int nibbles = 0;
  for (size_t i = 0; i < len; i++) {
    const char c = s[i];
    int v;
    if (c >= '0' && c <= '9') {
      v = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      v = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
      v = c - 'A' + 10;
    } else {
      return false;
    }
    if (nibbles & 1) {
      uuid.data[nibbles / 2] |= static_cast<unsigned char>(v);
    } else {
      uuid.data[nibbles / 2] = static_cast<unsigned char>(v << 4);
    }
    ++nibbles;
  }
  return true;
}

void uuid_d::print(char* s) const {
  snprintf(s, 37,
           "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           uuid.data[0], uuid.data[1], uuid.data[2], uuid.data[3], uuid.data[4],
           uuid.data[5], uuid.data[6], uuid.data[7], uuid.data[8], uuid.data[9],
           uuid.data[10], uuid.data[11], uuid.data[12], uuid.data[13],
           uuid.data[14], uuid.data[15]);
}

std::string uuid_d::to_string() const {
  char b[37];
  print(b);
  return std::string(b);
}

void uuid_d::dump(ceph::Formatter* f) const { f->dump_stream("uuid") << to_string(); }

std::list<uuid_d> uuid_d::generate_test_instances() {
  std::list<uuid_d> o;
  o.push_back(uuid_d());
  o.back().parse("{01234567-89ab-cdef-0123-456789abcdef}");
  o.push_back(uuid_d());
  o.back().parse("0123456789abcdef0123456789abcdef");
  return o;
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
