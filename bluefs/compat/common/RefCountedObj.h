//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Minimal stand-in for Ceph's common/RefCountedObj.h and common/ref.h.
// The reference counting rules are the ones BlueFS relies on: an object
// starts with one reference, ceph::make_ref() hands that reference to the
// first ref_t, and the object is deleted when the last reference goes away.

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

#include <atomic>
#include <utility>

class CephContext;

#include "ref.h"

namespace ceph {

class RefCountedObject {
 public:
  RefCountedObject() = default;
  RefCountedObject(const RefCountedObject& o) : cct(o.cct) {}
  RefCountedObject(RefCountedObject&&) = delete;
  RefCountedObject& operator=(const RefCountedObject&) = delete;
  RefCountedObject& operator=(RefCountedObject&&) = delete;
  explicit RefCountedObject(CephContext* c) : cct(c) {}
  virtual ~RefCountedObject() = default;

  uint64_t get_nref() const { return nref; }

  void get() const {
    ceph_assert(nref.load(std::memory_order_relaxed) > 0);
    nref.fetch_add(1, std::memory_order_relaxed);
  }

  void put() const {
    ceph_assert(nref.load(std::memory_order_relaxed) > 0);
    if (nref.fetch_sub(1, std::memory_order_release) == 1) {
      delete this;
    }
  }

  void set_cct(CephContext* c) { cct = c; }
  CephContext* get_cct() const { return cct; }

 protected:
  mutable std::atomic<uint64_t> nref{1};

 private:
  CephContext* cct = nullptr;
};


}  // namespace ceph

inline void intrusive_ptr_add_ref(const ceph::RefCountedObject* r) { r->get(); }
inline void intrusive_ptr_release(const ceph::RefCountedObject* r) { r->put(); }

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

// Ceph code names the class unqualified.
using ceph::RefCountedObject;
