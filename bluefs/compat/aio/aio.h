//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).//
// Stand-in for Ceph's aio/aio.h: the in-flight I/O record that BlueFS keeps
// in an IOContext. The port's block device carries the record's write out
// when the context is submitted, so the record holds the data, where it
// goes and how, and the result.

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

#include "../include/buffer.h"

struct aio_t {
  ceph::bufferlist bl;  // the data; keeps it alive until the I/O is retired
  uint64_t offset = 0;
  bool buffered = true;
  int write_hint = 0;
  int rval = 0;  // bytes written, or a negative errno
};

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
