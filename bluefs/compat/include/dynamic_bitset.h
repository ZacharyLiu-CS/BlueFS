//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

//
// A bitset of arbitrary size with the operations BlueFS uses when it checks
// its allocation records. It replaces the Boost dynamic_bitset of the Ceph
// sources.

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

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ceph_compat {

template <typename Block>
class dynamic_bitset {
 public:
  // Sets the size to num_bits; new bits are zero and old bits are kept.
  void resize(size_t num_bits) {
    bits_ = num_bits;
    blocks_.assign((num_bits + kBlockBits - 1) / kBlockBits, 0);
  }
  size_t size() const { return bits_; }
  bool test(size_t pos) const {
    assert(pos < bits_);
    return (blocks_[pos / kBlockBits] >> (pos % kBlockBits)) & 1;
  }
  void flip(size_t pos) {
    assert(pos < bits_);
    blocks_[pos / kBlockBits] ^= Block(1) << (pos % kBlockBits);
  }

 private:
  static constexpr size_t kBlockBits = sizeof(Block) * 8;
  size_t bits_ = 0;
  std::vector<Block> blocks_;
};

}  // namespace ceph_compat

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
