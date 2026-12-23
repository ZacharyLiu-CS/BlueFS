// Kept as upstream Ceph has it. The pragmas keep it warning-free under RocksDB's warning flags:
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

#ifndef CEPH_PAGE_H
#define CEPH_PAGE_H

namespace ceph {
  // these are in common/page.cc
  extern unsigned _page_size;
  extern unsigned long _page_mask;
  extern unsigned _page_shift;
}

#endif


#define CEPH_PAGE_SIZE ceph::_page_size
#define CEPH_PAGE_MASK ceph::_page_mask
#define CEPH_PAGE_SHIFT ceph::_page_shift

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
