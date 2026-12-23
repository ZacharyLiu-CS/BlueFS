//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// Stand-in for the slice of Ceph's common/perf_counters_obj.h that the port
// uses: the allocator counters. BlueFS's own counters are enumerated in
// bluefs/BlueFS.h.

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

enum {
  l_bluestore_allocator_first = 730300,
  l_bluestore_allocator_alloc_process_lat,
  l_bluestore_allocator_lock_wait_lat,
  l_bluestore_allocator_nolock_process_lat,
  l_bluestore_allocator_last,
};

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
