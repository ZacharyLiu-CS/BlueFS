//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// Stand-in for Ceph's os/bluestore/bluestore_types.h. BlueFS and the
// allocator use only the extent types from it.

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
#include <vector>

// The ported headers that include this file also rely on the headers that
// Ceph's bluestore_types.h pulls in.
#include "../../include/intarith.h"
#include "../../include/container_ios.h"
#include "../../include/interval_set.h"
#include "../../include/common_fwd.h"
#include "../../include/mempool.h"
#include "../../include/uuid.h"

template <class T, class F>
struct bluestore_interval_t {
  T offset = 0;  //<! offset
  F length = 0;  //<! length
  bluestore_interval_t() {}
  bluestore_interval_t(T o, F l) : offset(o), length(l) {}
  T end() const { return offset + length; }
};

using bluestore_pextent_t = bluestore_interval_t<uint64_t, uint32_t>;

using PExtentVector = std::vector<bluestore_pextent_t>;

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
