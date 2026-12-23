//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// The clock conversions that Ceph declares in common/ceph_time.h and
// defines in common/ceph_time.cc.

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

#include "ceph_time.h"

#include <iomanip>
#include <sstream>

#include "../include/rados.h"

namespace ceph {

void real_clock::to_ceph_timespec(const time_point& t, struct ceph_timespec& ts) {
  ts.tv_sec = to_time_t(t);
  ts.tv_nsec = (t.time_since_epoch() % std::chrono::seconds(1)).count();
}

struct ceph_timespec real_clock::to_ceph_timespec(const time_point& t) {
  struct ceph_timespec ts;
  to_ceph_timespec(t, ts);
  return ts;
}

real_clock::time_point real_clock::from_ceph_timespec(const struct ceph_timespec& ts) {
  return time_point(std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec));
}

void coarse_real_clock::to_ceph_timespec(const time_point& t, struct ceph_timespec& ts) {
  ts.tv_sec = to_time_t(t);
  ts.tv_nsec = (t.time_since_epoch() % std::chrono::seconds(1)).count();
}

struct ceph_timespec coarse_real_clock::to_ceph_timespec(const time_point& t) {
  struct ceph_timespec ts;
  to_ceph_timespec(t, ts);
  return ts;
}

coarse_real_clock::time_point coarse_real_clock::from_ceph_timespec(
    const struct ceph_timespec& ts) {
  return time_point(std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec));
}

namespace {
template <typename Clock>
std::ostream& print_time_point(std::ostream& m, const std::chrono::time_point<Clock>& t) {
  if constexpr (Clock::is_steady) {
    return m << std::fixed
             << std::chrono::duration<double>(t.time_since_epoch()).count() << 's';
  } else {
    m.setf(std::ios::right);
    const char oldfill = m.fill();
    m.fill('0');
    struct tm bdt;
    time_t tt = Clock::to_time_t(t);
    gmtime_r(&tt, &bdt);
    m << std::setw(4) << (bdt.tm_year + 1900) << '-' << std::setw(2) << (bdt.tm_mon + 1) << '-'
      << std::setw(2) << bdt.tm_mday;
    if (bdt.tm_hour || bdt.tm_min || bdt.tm_sec) {
      m << ' ' << std::setw(2) << bdt.tm_hour << ':' << std::setw(2) << bdt.tm_min << ':'
        << std::setw(2) << bdt.tm_sec;
    }
    m.fill(oldfill);
    return m;
  }
}
}  // namespace

template <typename Rep, typename Period>
std::ostream& operator<<(std::ostream& m, const std::chrono::duration<Rep, Period>& t) {
  std::ostringstream ss;
  ss << std::chrono::duration<double>(t).count() << "s";
  return m << ss.str();
}

std::ostream& operator<<(std::ostream& m, const ceph::real_time& t) {
  return print_time_point(m, t);
}
std::ostream& operator<<(std::ostream& m, const ceph::coarse_real_time& t) {
  return print_time_point(m, t);
}
std::ostream& operator<<(std::ostream& m, const ceph::mono_time& t) {
  return print_time_point(m, t);
}
std::ostream& operator<<(std::ostream& m, const ceph::coarse_mono_time& t) {
  return print_time_point(m, t);
}

}  // namespace ceph

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
