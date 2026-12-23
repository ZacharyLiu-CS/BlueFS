//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// An intrusive doubly-linked list with the subset of the Boost.Intrusive
// interface that BlueFS uses for its list of dirty files: elements are
// linked through a hook they carry as a member, so a list holds no
// allocation of its own and never copies an element.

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

namespace ceph_compat {

class list_member_hook {
  // Links to the neighbours in the list; null at the ends. A hook that is
  // not in a list has no links and is not linked.
  list_member_hook* next_ = nullptr;
  list_member_hook* prev_ = nullptr;
  bool linked_ = false;

  template <class T, list_member_hook T::* Hook>
  friend class list;
};

template <class T, list_member_hook T::* Hook>
class list {
  // The hook that `t` carries, and the element that carries a hook.
  static list_member_hook* hook_of(T& t) { return &(t.*Hook); }
  static const list_member_hook* hook_of(const T& t) { return &(t.*Hook); }
  static T& element(list_member_hook* hook) {
    const uintptr_t offset =
        reinterpret_cast<uintptr_t>(&(static_cast<T*>(nullptr)->*Hook));
    return *reinterpret_cast<T*>(reinterpret_cast<uintptr_t>(hook) - offset);
  }
  static bool is_linked(const T& t) { return hook_of(t)->linked_; }

 public:
  class iterator {
   public:
    T& operator*() const { return element(hook_); }
    T* operator->() const { return &element(hook_); }
    iterator& operator++() {
      hook_ = hook_->next_;
      return *this;
    }
    iterator operator++(int) {
      iterator tmp = *this;
      ++*this;
      return tmp;
    }
    bool operator!=(const iterator& o) const { return hook_ != o.hook_; }
    bool operator==(const iterator& o) const { return hook_ == o.hook_; }

   private:
    friend class list;
    explicit iterator(list_member_hook* hook) : hook_(hook) {}
    list_member_hook* hook_;
  };

  list() = default;
  list(const list&) = delete;
  list& operator=(const list&) = delete;
  ~list() { clear(); }

  bool empty() const { return size_ == 0; }
  size_t size() const { return size_; }

  iterator begin() { return iterator(first_); }
  iterator end() { return iterator(nullptr); }

  void push_back(T& t) {
    list_member_hook* hook = hook_of(t);
    assert(!is_linked(t));
    hook->next_ = nullptr;
    hook->prev_ = last_;
    if (last_ != nullptr) {
      last_->next_ = hook;
    } else {
      first_ = hook;
    }
    last_ = hook;
    hook->linked_ = true;
    ++size_;
  }

  // The position of `t` in this list. `t` must be an element of the list.
  iterator iterator_to(T& t) {
    assert(is_linked(t));
    return iterator(hook_of(t));
  }

  // Removes the element at `it` and returns the position of the element
  // after it.
  iterator erase(iterator it) {
    list_member_hook* hook = it.hook_;
    assert(hook != nullptr && is_linked(element(hook)));
    list_member_hook* next = hook->next_;
    if (hook->prev_ != nullptr) {
      hook->prev_->next_ = next;
    } else {
      first_ = next;
    }
    if (next != nullptr) {
      next->prev_ = hook->prev_;
    } else {
      last_ = hook->prev_;
    }
    hook->next_ = nullptr;
    hook->prev_ = nullptr;
    hook->linked_ = false;
    --size_;
    return iterator(next);
  }

  void clear() {
    while (first_ != nullptr) {
      erase(begin());
    }
  }

 private:
  list_member_hook* first_ = nullptr;
  list_member_hook* last_ = nullptr;
  size_t size_ = 0;
};

}  // namespace ceph_compat

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
