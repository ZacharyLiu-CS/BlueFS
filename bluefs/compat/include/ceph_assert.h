//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Stand-in for Ceph's include/ceph_assert.h. As in Ceph, ceph_assert checks
// in every build: it does not depend on NDEBUG.

#pragma once

#include <cstdio>
#include <cstdlib>

namespace ceph_compat {

// Reports a failed assertion and ends the process.
[[noreturn]] inline void assertion_failed(const char* expression, const char* file,
                                           int line, const char* function) {
  std::fprintf(stderr, "bluefs: %s:%d: %s: assertion failed: %s\n", file, line, function,
               expression);
  std::fflush(stderr);
  std::abort();
}

}  // namespace ceph_compat

#define ceph_assert(expr)                                                   \
  do {                                                                      \
    if (!(expr)) {                                                          \
      ::ceph_compat::assertion_failed(#expr, __FILE__, __LINE__, __func__); \
    }                                                                       \
  } while (false)

#define ceph_assertalways(expr) ceph_assert(expr)
#define ceph_assert_always(expr) ceph_assert(expr)

#define ceph_abort() ::abort()

#define ceph_abort_msg(msg)                            \
  do {                                                 \
    std::fprintf(stderr, "bluefs: abort: %s\n", (msg)); \
    std::abort();                                      \
  } while (false)

// A check that a constant expression holds, evaluated while the program is
// compiled where the language allows it.
#define consteval_assert(expr, msg) \
  do {                              \
    if (!(expr)) {                  \
      throw (msg);                  \
    }                               \
  } while (false)
