//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).
//
// Buffer lists for the BlueFS port. This reproduces the part of Ceph's
// include/buffer.h that BlueFS and the Ceph encoding headers rely on, with
// the same semantics: a list of reference-counted segments, a reserved tail
// ("append space") that small appends are copied into, and the appenders
// that keep written data aligned for direct I/O.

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
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iosfwd>
#include <istream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/uio.h>
#include <utility>
#include <vector>

#include "ceph_assert.h"
#include "inline_memory.h"
#include "page.h"

#define CEPH_BUFFER_API

namespace ceph {

// Ceph's deleter for raw buffers that lets the last reference "leak" the
// object to its owner; a plain unique_ptr gives the port the same interface.
template <class T>
using unique_leakable_ptr = std::unique_ptr<T>;

namespace buffer {

class raw;
class ptr;
class list;
class hash;

}  // namespace buffer

// The names Ceph code uses for these types.
using bufferptr = buffer::ptr;
using bufferlist = buffer::list;
using bufferhash = buffer::hash;

namespace buffer {

using ceph::bufferlist;
using ceph::bufferptr;

ceph::unique_leakable_ptr<raw> create(unsigned len);
// Like create(len), aligned to `align` when it is not zero.
ceph::unique_leakable_ptr<raw> create(unsigned len, unsigned align);
ceph::unique_leakable_ptr<raw> create_aligned(unsigned len, unsigned align);
ceph::unique_leakable_ptr<raw> create_page_aligned(unsigned len);
ceph::unique_leakable_ptr<raw> create_small_page_aligned(unsigned len);
ceph::unique_leakable_ptr<raw> copy(const char* c, unsigned len);
ptr copy(const std::string& s);

struct error : public std::exception {
  explicit error(const char* what) : w(what) {}
  explicit error(std::string what) : w(std::move(what)) {}
  const char* what() const noexcept override { return w.c_str(); }

 private:
  std::string w;
};

struct bad_alloc : public error {
  bad_alloc() : error("buffer::bad_alloc") {}
};

struct end_of_buffer : public error {
  end_of_buffer() : error("buffer::end_of_buffer") {}
};

struct malformed_input : public error {
  malformed_input() : error("buffer::malformed_input") {}
  malformed_input(const char* what) : error(what) {}
  malformed_input(const std::string& what) : error(what) {}
};

// A reference-counted block of memory. The count starts at zero; a ptr that
// takes ownership of a raw sets it to one.
class raw {
 public:
 protected:
  raw() = default;
 public:
  raw(const raw& other) = delete;
  raw& operator=(const raw& other) = delete;
  virtual ~raw() = default;

  char* get_data() { return data; }
  const char* get_data() const { return data; }
  unsigned get_len() const { return len; }

  std::atomic<unsigned> nref{0};

 protected:
  char* data = nullptr;
  unsigned len = 0;
};

// Memory obtained from malloc, rounded up to a multiple of sizeof(size_t).
class raw_malloc : public raw {
 public:
  explicit raw_malloc(unsigned l);
  ~raw_malloc() override;
};

// Memory aligned to `align`, which must be a power of two.
class raw_posix_aligned : public raw {
 public:
  raw_posix_aligned(unsigned l, unsigned align);
  ~raw_posix_aligned() override;
};

// Memory aligned to CEPH_PAGE_SIZE.
class raw_page_aligned : public raw {
 public:
  explicit raw_page_aligned(unsigned l);
  ~raw_page_aligned() override;
};

// The reserved tail that a buffer::list copies small appends into.
class raw_combined : public raw {
 public:
  explicit raw_combined(unsigned l);
  ~raw_combined() override;
};

// Memory owned by the caller; the raw does not free it.
class raw_static : public raw {
 public:
  raw_static(const char* d, unsigned l);
  ~raw_static() override;
};

// A buffer pointer: references a (subsequence of a) raw buffer.
class CEPH_BUFFER_API ptr {
  friend class list;

 protected:
  raw* _raw;
  unsigned _off, _len;

 private:
  void release();

  template <bool is_const>
  class iterator_impl {
    const ptr* bp;         // parent ptr
    const char* start;     // starting pointer into bp->c_str()
    const char* pos;       // pointer into bp->c_str()
    const char* end_ptr;   // pointer to bp->end_c_str()
    const bool deep;       // if true, do not allow shallow ptr copies

    iterator_impl(typename std::conditional<is_const, const ptr*, ptr*>::type p,
                  size_t offset, bool d)
        : bp(p),
          start(p->c_str() + offset),
          pos(start),
          end_ptr(p->end_c_str()),
          deep(d) {}

    friend class ptr;

   public:
    using pointer = typename std::conditional<is_const, const char*, char*>::type;
    pointer get_pos_add(size_t n) {
      auto r = pos;
      *this += n;
      return r;
    }
    ptr get_ptr(size_t len) {
      if (deep) {
        return buffer::copy(get_pos_add(len), len);
      } else {
        size_t off = pos - bp->c_str();
        *this += len;
        return ptr(*bp, off, len);
      }
    }
    iterator_impl& operator+=(size_t len) {
      pos += len;
      if (pos > end_ptr) {
        pos -= len;
        throw end_of_buffer();
      }
      return *this;
    }
    const char* get_pos() { return pos; }
    const char* get_end() { return end_ptr; }
    size_t get_offset() { return pos - start; }
    bool end() const { return pos == end_ptr; }
  };

 public:
  using const_iterator = iterator_impl<true>;
  using iterator = iterator_impl<false>;

  ptr() : _raw(nullptr), _off(0), _len(0) {}
  ptr(ceph::unique_leakable_ptr<raw> r);
  // cppcheck-suppress noExplicitConstructor
  ptr(unsigned l);
  ptr(const char* d, unsigned l);
  ptr(const ptr& p);
  ptr(ptr&& p) noexcept;
  ptr(const ptr& p, unsigned o, unsigned l);
  ptr& operator=(const ptr& p);
  ptr& operator=(ptr&& p) noexcept;
  ~ptr() { release(); }

  bool have_raw() const { return _raw ? true : false; }

  void swap(ptr& other) noexcept;

  iterator begin(size_t offset = 0) { return iterator(this, offset, false); }
  const_iterator begin(size_t offset = 0) const {
    return const_iterator(this, offset, false);
  }
  const_iterator cbegin() const { return begin(); }
  const_iterator begin_deep(size_t offset = 0) const {
    return const_iterator(this, offset, true);
  }

  // misc
  bool is_aligned(unsigned align) const {
    return ((uintptr_t)c_str() & (align - 1)) == 0;
  }
  bool is_page_aligned() const { return is_aligned(CEPH_PAGE_SIZE); }
  bool is_n_align_sized(unsigned align) const { return (length() % align) == 0; }
  bool is_n_page_sized() const { return is_n_align_sized(CEPH_PAGE_SIZE); }
  bool is_partial() const {
    return have_raw() && (start() > 0 || end() < raw_length());
  }

  // accessors
  const char* c_str() const;
  char* c_str();
  const char* end_c_str() const;
  char* end_c_str();
  unsigned length() const { return _len; }
  unsigned size() const { return length(); }
  unsigned offset() const { return _off; }
  unsigned start() const { return _off; }
  unsigned end() const { return _off + _len; }
  unsigned unused_tail_length() const;
  const char& operator[](unsigned n) const;
  char& operator[](unsigned n);

  const char* raw_c_str() const { return _raw->get_data(); }
  unsigned raw_length() const { return _raw->get_len(); }
  int raw_nref() const { return _raw->nref.load(); }

  void copy_out(unsigned o, unsigned l, char* dest) const;

  int cmp(const ptr& o) const;
  bool is_zero() const;

  // modifiers
  void set_offset(unsigned o) {
    ceph_assert(raw_length() >= o);
    _off = o;
  }
  void set_length(unsigned l) {
    ceph_assert(raw_length() >= l);
    _len = l;
  }

  unsigned append(char c);
  unsigned append(const char* p, unsigned l);
  unsigned append_zeros(unsigned l);

  void copy_in(unsigned o, unsigned l, const char* src, bool crc_reset = true);
  void copy_in(unsigned o, unsigned l, const ptr& src, bool crc_reset = true);

  void zero();
  void zero(unsigned o, unsigned l);

 private:
  int get_mempool() const { return 0; }
};

// A list of ptr segments. New segments are added with the append*() methods;
// small appends go into the reserved tail of the last segment (the
// "carriage") so that a sequence of appends stays contiguous.
class CEPH_BUFFER_API list {
  using buffers_t = std::vector<ptr>;

  template <bool is_const>
  class iterator_impl {
   protected:
    using bl_t = typename std::conditional<is_const, const list, list>::type;
    using list_t = typename std::conditional<is_const, const buffers_t, buffers_t>::type;

    bl_t* bl;
    list_t* ls;
    // Position is (index of the segment in *ls, offset within that segment);
    // an index is used so that growing *ls does not invalidate the iterator.
    mutable size_t idx;
    unsigned off;    // in bl
    mutable unsigned p_off;  // in segment idx

    friend class iterator_impl<true>;

   public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = typename std::conditional<is_const, const char, char>::type;
    using difference_type = std::ptrdiff_t;
    using pointer = typename std::add_pointer<value_type>::type;
    using reference = typename std::add_lvalue_reference<value_type>::type;

    iterator_impl() : bl(nullptr), ls(nullptr), idx(0), off(0), p_off(0) {}
    // A const iterator from a mutable one.
    iterator_impl(const iterator_impl<false>& o)
        : bl(o.bl), ls(o.ls), idx(o.idx), off(o.off), p_off(o.p_off) {}
    iterator_impl(bl_t* l, unsigned o = 0) : bl(l), ls(&bl->_buffers), idx(0), off(0), p_off(0) {
      seek(o);
    }
    // Construct an iterator at an explicit position. `at_end` selects the
    // past-the-end position.
    iterator_impl(bl_t* l, unsigned o, bool at_end)
        : bl(l), ls(&bl->_buffers), idx(at_end ? ls->size() : 0), off(o), p_off(0) {
      if (!at_end) {
        seek(o);
      }
    }

    bl_t& get_bl() const { return *bl; }

    /// get current iterator offset in buffer::list
    unsigned get_off() const { return off; }

    /// get number of bytes remaining from iterator position to the end of the buffer::list
    unsigned get_remaining() const { return bl->length() - off; }

    /// true if iterator is at the end of the buffer::list
    bool end() const { return idx >= ls->size(); }

    void seek(unsigned o);
    char operator*() const;
    iterator_impl& operator+=(unsigned o);
    iterator_impl& operator++();
    ptr get_current_ptr() const;
    bool is_pointing_same_raw(const ptr& other) const;

    // copy data out.
    // note that these all _append_ to dest!
    void copy(unsigned len, char* dest);
    void copy_deep(unsigned len, ptr& dest);
    void copy_shallow(unsigned len, ptr& dest);
    void copy(unsigned len, list& dest);
    void copy(unsigned len, std::string& dest);
    template <typename A>
    void copy(unsigned len, std::vector<uint8_t, A>& u8v) {
      u8v.resize(len);
      copy(len, (char*)u8v.data());
    }
    void copy_all(list& dest);

    // get a pointer to the current iterator position, return the
    // number of bytes we can read from that position (up to want),
    // and advance the iterator by that amount.
    size_t get_ptr_and_advance(size_t want, const char** p);

    friend bool operator==(const iterator_impl& lhs, const iterator_impl& rhs) {
      return lhs.bl == rhs.bl && lhs.get_off() == rhs.get_off();
    }
    friend bool operator!=(const iterator_impl& lhs, const iterator_impl& rhs) {
      return lhs.bl != rhs.bl || lhs.get_off() != rhs.get_off();
    }
  };

 public:
  using const_iterator = iterator_impl<true>;

  class CEPH_BUFFER_API iterator : public iterator_impl<false> {
   public:
    iterator() = default;
    iterator(list* l, unsigned o = 0) : iterator_impl<false>(l, o) {}
    iterator(list* l, unsigned o, bool at_end) : iterator_impl<false>(l, o, at_end) {}
    // copy data in
    void copy_in(unsigned len, const char* src, bool crc_reset = true);
    void copy_in(unsigned len, const list& otherl);
  };

  struct reserve_t {
    char* bp_data;
    unsigned* bp_len;
    unsigned* bl_len;
  };

  class contiguous_appender {
    ceph::bufferlist& bl;
    ceph::bufferlist::reserve_t space;
    char* pos;
    bool deep;

    /// running count of bytes appended that are not reflected by @pos
    size_t out_of_band_offset = 0;

    contiguous_appender(bufferlist& bl, size_t len, bool d)
        : bl(bl), space(bl.obtain_contiguous_space(len)), pos(space.bp_data), deep(d) {}

    void flush_and_continue() {
      const size_t l = pos - space.bp_data;
      *space.bp_len += l;
      *space.bl_len += l;
      space.bp_data = pos;
    }

    friend class list;

   public:
    ~contiguous_appender() { flush_and_continue(); }

    contiguous_appender(const contiguous_appender&) = delete;
    contiguous_appender& operator=(const contiguous_appender&) = delete;

    size_t get_out_of_band_offset() const { return out_of_band_offset; }
    void append(const char* __restrict__ p, size_t l) {
      memcpy(pos, p, l);
      pos += l;
    }
    char* get_pos_add(size_t len) {
      char* r = pos;
      pos += len;
      return r;
    }
    char* get_pos() const { return pos; }

    void append(const bufferptr& p);
    void append(const bufferlist& l);

    size_t get_logical_offset() const {
      return out_of_band_offset + (pos - space.bp_data);
    }
  };

  contiguous_appender get_contiguous_appender(size_t len, bool deep = false) {
    return contiguous_appender(*this, len, deep);
  }

  class contiguous_filler {
    friend buffer::list;
    char* pos;

    explicit contiguous_filler(char* const pos) : pos(pos) {}

   public:
    contiguous_filler() : pos(nullptr) {}
    void advance(const unsigned len) { pos += len; }
    void copy_in(const unsigned len, const char* const src) {
      memcpy(pos, src, len);
      advance(len);
    }
    char* c_str() { return pos; }
  };
  // The contiguous_filler is supposed to be not costlier than a single
  // pointer. Keep it dumb, please.
  static_assert(sizeof(contiguous_filler) == sizeof(char*),
                "contiguous_filler should be no costlier than pointer");

  // Appends into fresh page-aligned segments, so that everything appended
  // through it starts at a page boundary.
  class page_aligned_appender {
    bufferlist& bl;
    unsigned min_alloc;

    page_aligned_appender(list* l, unsigned min_pages)
        : bl(*l), min_alloc(min_pages * CEPH_PAGE_SIZE) {}

    void _refill(size_t len);

    template <class Func>
    void _append_common(size_t len, Func&& impl_f) {
      const auto free_in_last = bl.get_append_buffer_unused_tail_length();
      const auto first_round = std::min(len, free_in_last);
      if (first_round) {
        impl_f(first_round);
      }
      const auto second_round = len - first_round;
      if (second_round) {
        _refill(second_round);
        impl_f(second_round);
      }
    }

    friend class list;

   public:
    void append(const bufferlist& l);

    void refill() { _refill(min_alloc); }

    void append(const char* buf, size_t entire_len);

    void append_zero(size_t entire_len);

    void substr_of(const list& bl, unsigned off, unsigned len);
  };

  page_aligned_appender get_page_aligned_appender(unsigned min_pages = 1) {
    return page_aligned_appender(this, min_pages);
  }

 private:
  // The index of the segment that owns the append space, or -1. Only
  // segments created by this list as append space are ever the carriage,
  // so a view into somebody else's raw buffer is never written through.
  static constexpr int kNoCarriage = -1;

  ptr& refill_append_space(const unsigned len);

  ptr always_zeroed_bptr();

 public:
  list() = default;
  // cppcheck-suppress noExplicitConstructor
  explicit list(unsigned prealloc) { reserve(prealloc); }

  list(const list& other);
  list(list&& other) noexcept;
  ~list() = default;

  list& operator=(const list& other);
  list& operator=(list&& other) noexcept;

  unsigned get_num_buffers() const { return _num; }
  const ptr& front() const { return _buffers.front(); }
  const ptr& back() const { return _buffers.back(); }

  size_t get_append_buffer_unused_tail_length() const {
    return _carriage == kNoCarriage ? 0 : _buffers[_carriage].unused_tail_length();
  }

  const buffers_t& buffers() const { return _buffers; }
  void swap(list& other) noexcept;

  unsigned length() const { return _len; }
  unsigned size() const { return length(); }

  bool contents_equal(const buffer::list& other) const;

  bool is_aligned(unsigned align) const;
  bool is_page_aligned() const;
  bool is_n_align_sized(unsigned align) const;
  bool is_n_page_sized() const;
  bool is_aligned_size_and_memory(unsigned align_size, unsigned align_memory) const;

  bool is_zero() const;

  // The running CRC-32C of the list's contents, continued from `crc`.
  uint32_t crc32c(uint32_t crc) const;

  // copy a range of the list out to a plain buffer
  void copy(unsigned off, unsigned len, char* dest) const;

  // modifiers
  void clear() noexcept {
    _buffers.clear();
    _carriage = kNoCarriage;
    _len = 0;
    _num = 0;
  }
  void push_back(const ptr& bp);
  void push_back(ptr&& bp);
  void push_back(ceph::unique_leakable_ptr<raw> r);

  void zero();
  void zero(unsigned o, unsigned l);

  bool is_contiguous() const { return _num <= 1; }
  void rebuild();
  // Collapse the list into the single (already populated) segment `nb`.
  void rebuild(ptr&& nb);
  bool rebuild_aligned(unsigned align);
  // max_buffers = 0 mean don't care _buffers.size(), other
  // must make _buffers.size() <= max_buffers after rebuilding.
  bool rebuild_aligned_size_and_memory(unsigned align_size, unsigned align_memory,
                                       unsigned max_buffers = 0);
  bool rebuild_page_aligned();

  void reserve(size_t prealloc);

  // Ceph tags buffers with a memory pool; the port has none.
  void reassign_to_mempool(int) {}
  void try_assign_to_mempool(int) {}

  [[deprecated("in favor of operator=(list&&)")]] void claim(list& bl) {
    *this = std::move(bl);
  }
  void claim_append(list& bl);

  // copy with explicit volatile-sharing semantics
  void share(const list& bl);

  iterator begin(size_t offset = 0) { return iterator(this, offset); }
  iterator end() { return iterator(this, _len, true); }

  const_iterator begin(size_t offset = 0) const { return const_iterator(this, offset); }
  const_iterator cbegin(size_t offset = 0) const { return begin(offset); }
  const_iterator end() const { return const_iterator(this, _len, true); }

  void append(char c);
  void append(const char* data, unsigned len);
  void append(std::string s) { append(s.data(), s.length()); }
  // To forcibly disambiguate between string and string_view in the
  // case of arrays
  template <std::size_t N>
  void append(const char (&s)[N]) {
    append(s, N);
  }
  void append(const char* s) { append(s, strlen(s)); }
  void append(std::string_view s) { append(s.data(), s.length()); }
  template <typename A>
  void append(const std::vector<uint8_t, A>& u8v) {
    append((const char*)u8v.data(), u8v.size());
  }
  void append(const ptr& bp);
  void append(ptr&& bp);
  void append(const ptr& bp, unsigned off, unsigned len);
  void append(const list& bl);
  void append(ceph::unique_leakable_ptr<raw> r) { push_back(std::move(r)); }
  /// append each non-empty line from the stream and add '\n',
  /// so a '\n' will be added even the stream does not end with EOL.
  ///
  /// For example, if the stream contains "ABC\n\nDEF", "ABC\nDEF\n" is
  /// actually appended.
  void append(std::istream& in);
  contiguous_filler append_hole(unsigned len);
  void append_zero(unsigned len);
  void append_zero2(unsigned len);
  void prepend_zero(unsigned len);

  reserve_t obtain_contiguous_space(const unsigned len);

  /*
   * get a char
   */
  const char& operator[](unsigned n) const;
  char* c_str();
  const char* c_str() const;
  std::string to_str() const;

  void substr_of(const list& other, unsigned off, unsigned len);

  // funky modifer
  void splice(unsigned off, unsigned len, list* claim_by = 0 /*, bufferlist& replace_with */);
  void write(int off, int len, std::ostream& out) const;

  void write_stream(std::ostream& out) const;
  void hexdump(std::ostream& out, bool trailing_newline = true) const;

  // Reads `len` bytes from the file descriptor at its current offset and
  // appends them.
  ssize_t read_fd(int fd, size_t len);
  // Writes the whole list to the file descriptor at its current offset.
  ssize_t write_fd(int fd) const;

  // Fills `piov` with one segment per buffer of the list. Ceph's fills a
  // fixed array of IOV_MAX segments and asserts that the list has no more;
  // this one takes any number, and a caller that passes the segments to a
  // single system call has to split them itself.
  template <typename VectorT>
  void prepare_iov(VectorT* piov) const {
    piov->resize(_num);
    unsigned n = 0;
    for (auto& p : _buffers) {
      (*piov)[n].iov_base = (void*)p.c_str();
      (*piov)[n].iov_len = p.length();
      ++n;
    }
  }

  struct iovec_t {
    uint64_t offset;
    uint64_t length;
    std::vector<iovec> iov;
  };
  using iov_vec_t = std::vector<iovec_t>;

 private:
  buffers_t _buffers;
  int _carriage = kNoCarriage;
  unsigned _len = 0;
  unsigned _num = 0;
};

// The operators of the list are in its namespace, where argument-dependent
// lookup finds them: from a template that was defined before this header was
// included, as the assertions of Google Test are, and from a translation unit
// that has only this header for the stream operators, which buffer.cc defines.

inline bool operator==(const ceph::bufferlist& lhs, const ceph::bufferlist& rhs) {
  if (lhs.length() != rhs.length()) return false;
  return std::equal(lhs.begin(), lhs.end(), rhs.begin());
}

inline bool operator<(const ceph::bufferlist& lhs, const ceph::bufferlist& rhs) {
  auto l = lhs.begin(), r = rhs.begin();
  for (; l != lhs.end() && r != rhs.end(); ++l, ++r) {
    if (*l < *r) return true;
    if (*l > *r) return false;
  }
  return (l == lhs.end()) && (r != rhs.end());  // lhs.length() < rhs.length()
}

inline bool operator<=(const ceph::bufferlist& lhs, const ceph::bufferlist& rhs) {
  auto l = lhs.begin(), r = rhs.begin();
  for (; l != lhs.end() && r != rhs.end(); ++l, ++r) {
    if (*l < *r) return true;
    if (*l > *r) return false;
  }
  return l == lhs.end();  // lhs.length() <= rhs.length()
}

inline bool operator!=(const ceph::bufferlist& l, const ceph::bufferlist& r) { return !(l == r); }
inline bool operator>(const ceph::bufferlist& lhs, const ceph::bufferlist& rhs) { return rhs < lhs; }
inline bool operator>=(const ceph::bufferlist& lhs, const ceph::bufferlist& rhs) { return rhs <= lhs; }

std::ostream& operator<<(std::ostream& out, const ceph::buffer::ptr& bp);
std::ostream& operator<<(std::ostream& out, const ceph::buffer::raw& r);
std::ostream& operator<<(std::ostream& out, const ceph::buffer::list& bl);

}  // namespace buffer

}  // namespace ceph

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
