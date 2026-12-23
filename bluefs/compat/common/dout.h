//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Logging for the BlueFS port, with the macros and conventions of Ceph's
// common/dout.h: a source file defines dout_context (its CephContext) and
// optionally dout_prefix, then writes
//
//   dout(10) << __func__ << " something " << some_value << dendl;
//
// A line is emitted when its level is within both limits described in
// md_config_t. derr logs unconditionally. The line is formatted only when
// it will be emitted.

#pragma once

#include <memory>
#include <sstream>
#include <ostream>
#include <string_view>
#include <utility>

#include "../common/subsys.h"
#include "../include/container_ios.h"
#include "ceph_context.h"

// Ends a log line and hands it to the destination. Log statements name it
// unqualified, so it lives in the global namespace.
struct dendl_t {
  constexpr explicit dendl_t() = default;
};

namespace ceph_compat {
// Writes `t` to `os`. Looking the stream operator up from this namespace
// finds the operators of the port's helper headers, which those declared
// inside namespace ceph would hide.
template <class T>
void write(std::ostream& os, const T& t) {
  os << t;
}
}  // namespace ceph_compat

namespace ceph {

// Whether a line of this level is logged for the context.
inline bool log_wanted(const CephContext* cct, int subsys, int level) {
  return cct && level <= cct->_conf.debug_logger && level <= cct->_conf.get_subsys_conf(subsys);
}

// Output stream for one log line. Copies share the line: the stream that
// hands the copy on and the copy itself write to the same buffer, and the
// line is emitted exactly once.
class DoutStreamProxy {
 public:
  // Creates the stream for a line of the given level. A disabled level
  // produces a stream that discards everything at no formatting cost.
  DoutStreamProxy(CephContext* cct, int subsys, int level, const char* file, int line)
      : impl_(log_wanted(cct, subsys, level) ? std::make_shared<Impl>(cct, level)
                                             : nullptr) {
    (void)file;
    (void)line;
  }
  DoutStreamProxy(const DoutStreamProxy&) = default;
  DoutStreamProxy(DoutStreamProxy&&) = default;
  DoutStreamProxy& operator=(const DoutStreamProxy&) = default;
  DoutStreamProxy& operator=(DoutStreamProxy&&) = default;
  ~DoutStreamProxy() = default;

  const DoutStreamProxy& operator<<(const dendl_t&) const {
    if (impl_) {
      impl_->finish();
    }
    return *this;
  }
  template <typename T>
  const DoutStreamProxy& operator<<(const T& t) const {
    if (impl_) {
      ceph_compat::write(impl_->os, t);
    }
    return *this;
  }

  // Ceph's dout_prefix is written as "*_dout << ...".
  DoutStreamProxy operator*() const { return *this; }

  // For functions that take a std::ostream&, for example buffer::list::hexdump.
  operator std::ostream&() const {
    if (impl_) {
      return impl_->os;
    }
    static std::ostream* const null_stream = [] {
      // A stream without a buffer rejects everything cheaply.
      auto* os = new std::ostream(nullptr);
      os->setstate(std::ios::badbit);
      return os;
    }();
    return *null_stream;
  }

 private:
  struct Impl {
    Impl(CephContext* context, int msg_level) : cct(context), level(msg_level) {
      os << format_log_line(level);
    }
    ~Impl() {
      if (!finished) {
        finish();
      }
    }
    void finish() {
      if (finished) {
        return;
      }
      finished = true;
      cct->log_line(os.str() + "\n");
    }
    CephContext* cct;
    int level;
    std::ostringstream os;
    bool finished = false;
  };

  std::shared_ptr<Impl> impl_;
};

}  // namespace ceph

// Ceph's `dout_prefix` yields the text that starts every line of the file.
// A file may #undef and redefine it.
#ifndef dout_prefix
#define dout_prefix *_dout
#endif

// A log statement opens a block and `dendl` closes it:
//
//   dout(10) << "value " << x << dendl;
//
// expands to
//
//   do {
//     if (level 10 is logged) {
//       ::ceph::DoutStreamProxy _dout(...);
//       *_dout << "value " << x << ::ceph::dendl_t{};
//     }
//   } while (0);
//
// As in Ceph, a statement that does not end with dendl leaves the block
// open, so that the lines after it can write to the same log entry:
//
//   dout(30) << "dump:\n";
//   bl.hexdump(*_dout);
//   *_dout << dendl;
#define dout_impl(cct, sub, v)                                                 \
  do {                                                                         \
    if (::ceph::log_wanted((cct), (sub), (v))) {                               \
      ::ceph::DoutStreamProxy _dout((cct), (sub), (v), __FILE__, __LINE__);

#define dout(v) dout_impl((dout_context), (dout_subsys), (v)) dout_prefix

#define ldout(cct, v) dout_impl((cct), (dout_subsys), (v)) dout_prefix

// Unconditional error logging.
#define derr dout_impl((dout_context), (dout_subsys), -1) dout_prefix

#define lderr(cct) dout_impl((cct), (dout_subsys), -1) dout_prefix

// The forms below take the subsystem by its short name, as in dout_subsys.
#define lsubdout(cct, sub, v) dout_impl((cct), ceph_subsys_##sub, (v)) dout_prefix
#define lgeneric_subdout(cct, sub, v) dout_impl((cct), ceph_subsys_##sub, (v)) *_dout
#define lgeneric_dout(cct, v) dout_impl((cct), (dout_subsys), (v)) *_dout
#define lgeneric_derr(cct) dout_impl((cct), (dout_subsys), -1) *_dout

#define generic_subdout(sub, v) lgeneric_subdout((dout_context), sub, (v))
#define generic_dout(v) lgeneric_dout((dout_context), (v))
#define generic_derr lgeneric_derr((dout_context))

// Ends a log statement and closes the block that dout_impl opened.
#define dendl ::dendl_t{}; \
  }                               \
  } while (0)
