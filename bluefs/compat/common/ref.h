//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Minimal stand-in for Ceph's common/ref.h, which wraps
// boost::intrusive_ptr. The same construction rules apply: a ref_t built
// from a pointer adds a reference unless told not to.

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

#include <iosfwd>
#include <utility>

namespace ceph {
class RefCountedObject;
}

// The hooks a ref_t calls on the object it points to; defined in
// common/RefCountedObj.h.
void intrusive_ptr_add_ref(const ceph::RefCountedObject* r);
void intrusive_ptr_release(const ceph::RefCountedObject* r);

namespace ceph {

template <typename T>
class ref_t {
 public:
  ref_t() = default;

  ref_t(T* p, bool add_ref = true) : p_(p) {
    if (p_ && add_ref) {
      intrusive_ptr_add_ref(p_);
    }
  }

  ref_t(const ref_t& o) : p_(o.p_) {
    if (p_) {
      intrusive_ptr_add_ref(p_);
    }
  }

  ref_t(ref_t&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }

  ~ref_t() {
    if (p_) {
      intrusive_ptr_release(p_);
    }
  }

  ref_t& operator=(ref_t o) noexcept {
    std::swap(p_, o.p_);
    return *this;
  }

  T& operator*() const { return *p_; }
  T* operator->() const { return p_; }
  T* get() const { return p_; }
  operator T*() const { return p_; }

  void reset() { ref_t().swap(*this); }
  void swap(ref_t& o) noexcept { std::swap(p_, o.p_); }

 private:
  T* p_ = nullptr;
};

template <typename T>
using cref_t = ref_t<const T>;

template <class T, typename... Args>
ref_t<T> make_ref(Args&&... args) {
  return {new T(std::forward<Args>(args)...), false};
}

// Stream output prints the pointee's address, as Boost.Intrusive does.
template <class T>
std::ostream& operator<<(std::ostream& out, const ref_t<T>& p) {
  return out << p.get();
}

}  // namespace ceph

// Friends cannot be partial specializations:
// https://en.cppreference.com/w/cpp/language/friend
#define FRIEND_MAKE_REF(C)                                             \
  template <class T, typename... Args>                                 \
  friend ceph::ref_t<T> ceph::make_ref(Args&&... args)

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
