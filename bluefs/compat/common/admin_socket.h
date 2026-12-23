//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// Stand-in for Ceph's common/admin_socket.h. The port has no admin socket:
// CephContext::get_admin_socket() returns null, so the hooks that BlueFS and
// the allocator register are never created.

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

#include <cerrno>
#include <map>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>

#include "../include/buffer_fwd.h"

namespace ceph {
class Formatter;
}

typedef std::map<std::string, std::string, std::less<>> cmdmap_t;

class AdminSocketHook {
 public:
  virtual ~AdminSocketHook() {}
  virtual int call(std::string_view command, const cmdmap_t& cmdmap,
                   const ceph::bufferlist& inbl, ceph::Formatter* f, std::ostream& errss,
                   ceph::bufferlist& outbl) = 0;
};

class AdminSocket {
 public:
  AdminSocket() = default;
  virtual ~AdminSocket() {}

  int register_command(std::string_view command, AdminSocketHook* hook,
                       std::string_view desc) {
    (void)command;
    (void)hook;
    (void)desc;
    return -ENOTSUP;
  }
  void unregister_commands(AdminSocketHook* hook) { (void)hook; }
};

namespace global {
namespace common {

// Ceph's command-line argument lookup, for the hooks that the port compiles
// but never runs.
template <typename T>
bool cmd_getval(const cmdmap_t& cmdmap, const std::string& key, T& val) {
  auto i = cmdmap.find(key);
  if (i == cmdmap.end()) {
    return false;
  }
  std::istringstream iss(i->second);
  iss >> val;
  return !iss.fail();
}

}  // namespace common
}  // namespace global

#define TOPNSPC global

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
