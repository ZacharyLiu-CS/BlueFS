//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Stream output for the standard containers, as in Ceph's
// include/container_ios.h: a sequence prints as "[a,b]", a mapping as
// "[k,v,k,v]". Only the containers the ported sources print are provided.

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

#pragma once

#include <cstddef>
#include <list>
#include <map>
#include <optional>
#include <ostream>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

template <class A, class B>
inline std::ostream& operator<<(std::ostream& out, const std::pair<A, B>& v);

template <class A, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::vector<A, Alloc>& v);
template <class A, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::list<A, Alloc>& ilist);
template <class A, class Comp, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::set<A, Comp, Alloc>& iset);
template <class A, class B, class Comp, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::map<A, B, Comp, Alloc>& m);
template <typename... Ts>
inline std::ostream& operator<<(std::ostream& out, const std::tuple<Ts...>& t);
template <typename T>
inline std::ostream& operator<<(std::ostream& out, const std::optional<T>& t);

template <class A, class B>
inline std::ostream& operator<<(std::ostream& out, const std::pair<A, B>& v) {
  return out << v.first << "," << v.second;
}

template <class A, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::vector<A, Alloc>& v) {
  bool first = true;
  out << "[";
  for (const auto& p : v) {
    if (!first) out << ",";
    out << p;
    first = false;
  }
  out << "]";
  return out;
}

template <class A, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::list<A, Alloc>& ilist) {
  bool first = true;
  out << "[";
  for (const auto& p : ilist) {
    if (!first) out << ",";
    out << p;
    first = false;
  }
  out << "]";
  return out;
}

template <class A, class Comp, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::set<A, Comp, Alloc>& iset) {
  bool first = true;
  out << "[";
  for (const auto& p : iset) {
    if (!first) out << ",";
    out << p;
    first = false;
  }
  out << "]";
  return out;
}

template <class A, class B, class Comp, class Alloc>
inline std::ostream& operator<<(std::ostream& out, const std::map<A, B, Comp, Alloc>& m) {
  bool first = true;
  out << "[";
  for (const auto& p : m) {
    if (!first) out << ",";
    out << p.first << "," << p.second;
    first = false;
  }
  out << "]";
  return out;
}

template <typename... Ts>
inline std::ostream& operator<<(std::ostream& out, const std::tuple<Ts...>& t) {
  bool first = true;
  out << "(";
  std::apply(
      [&out, &first](const auto&... e) {
        ((out << (first ? "" : ",") << e, first = false), ...);
      },
      t);
  out << ")";
  return out;
}

template <typename T>
inline std::ostream& operator<<(std::ostream& out, const std::optional<T>& t) {
  if (t) {
    return out << "opt(" << *t << ")";
  }
  return out << "opt(null)";
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
