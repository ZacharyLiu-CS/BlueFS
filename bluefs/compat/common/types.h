//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).//
// Byte counts with a binary unit prefix, as Ceph's include/types.h prints
// them in log messages ("1 MiB", "64 KiB").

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

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <ostream>

struct byte_u_t {
  uint64_t v;
  explicit byte_u_t(uint64_t value) : v(value) {}
};

inline std::ostream& operator<<(std::ostream& out, const byte_u_t& b) {
  uint64_t n = b.v;
  int index = 0;
  static const char* units[] = {" B", " KiB", " MiB", " GiB", " TiB", " PiB", " EiB"};
  while (n >= 1024 && index < 6) {
    n /= 1024;
    index++;
  }
  const uint64_t mult = 1ull << (10 * index);
  char buffer[32];
  if (index == 0 || (b.v % mult) == 0) {
    // An even multiple of the unit is shown without a fraction.
    std::snprintf(buffer, sizeof(buffer), "%" PRIu64 "%s", n, units[index]);
  } else {
    // Pick the most precision that fits in 5 characters.
    int i;
    for (i = 2; i >= 0; i--) {
      if (std::snprintf(buffer, sizeof(buffer), "%.*f%s", i,
                        static_cast<double>(b.v) / mult, units[index]) <= 7) {
        break;
      }
    }
  }
  return out << buffer;
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
