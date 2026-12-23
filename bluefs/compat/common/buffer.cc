//  Copyright (c) 2004-2010 by Sage Weil <sage@newdream.net> and Ceph contributors
//  This file is part of the BlueFS port from Ceph (see bluefs/README.md) and is
//  licensed under the GNU Lesser General Public License version 2.1 or, at your
//  option, version 3 (bluefs/COPYING-LGPL2.1, bluefs/COPYING-LGPL3).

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

#include "../include/buffer.h"

#include <algorithm>
#include <cerrno>
#include <iomanip>
#include <ostream>
#include <unistd.h>

#include "../include/crc32c.h"

namespace ceph {
namespace buffer {

// The unit in which append space grows, as in Ceph.
constexpr unsigned CEPH_BUFFER_ALLOC_UNIT = 4096u;
constexpr std::size_t CEPH_BUFFER_ALLOC_UNIT_MAX = std::size_t{256 * 1024};

namespace {

// Ceph rounds allocation sizes up with these helpers (include/intarith.h).
constexpr unsigned round_up_to(unsigned x, unsigned granule) {
  return granule * ((x + granule - 1) / granule);
}

void* aligned_alloc(unsigned len, unsigned align) {
  ceph_assert((align & (align - 1)) == 0);
  void* p = nullptr;
  if (posix_memalign(&p, align, std::max(len, 1u)) != 0) {
    throw bad_alloc();
  }
  return p;
}

}  // namespace

raw_malloc::raw_malloc(unsigned l) {
  len = round_up_to(l, sizeof(size_t));
  data = static_cast<char*>(malloc(len));
  if (!data) {
    throw bad_alloc();
  }
}

raw_malloc::~raw_malloc() { free(data); }

raw_posix_aligned::raw_posix_aligned(unsigned l, unsigned align)
    : raw() {
  len = l;
  data = static_cast<char*>(aligned_alloc(l, align));
}

raw_posix_aligned::~raw_posix_aligned() { free(data); }

raw_page_aligned::raw_page_aligned(unsigned l) {
  len = l;
  data = static_cast<char*>(aligned_alloc(l, CEPH_PAGE_SIZE));
}

raw_page_aligned::~raw_page_aligned() { free(data); }

raw_combined::raw_combined(unsigned l) {
  len = l;
  data = static_cast<char*>(aligned_alloc(l, 64));
}

raw_combined::~raw_combined() { free(data); }

raw_static::raw_static(const char* d, unsigned l) {
  data = const_cast<char*>(d);
  len = l;
}

raw_static::~raw_static() = default;

ceph::unique_leakable_ptr<raw> create_aligned(unsigned len, unsigned align) {
  return ceph::unique_leakable_ptr<raw>(new raw_posix_aligned(len, align));
}

ceph::unique_leakable_ptr<raw> create(unsigned len) {
  return ceph::unique_leakable_ptr<raw>(new raw_malloc(len));
}

ceph::unique_leakable_ptr<raw> create(unsigned len, unsigned align) {
  return align ? create_aligned(len, align) : create(len);
}

ceph::unique_leakable_ptr<raw> create_page_aligned(unsigned len) {
  return ceph::unique_leakable_ptr<raw>(new raw_page_aligned(len));
}

ceph::unique_leakable_ptr<raw> create_small_page_aligned(unsigned len) {
  return create_page_aligned(len);
}

ceph::unique_leakable_ptr<raw> copy(const char* c, unsigned len) {
  ceph::unique_leakable_ptr<raw> r = create(len);
  memcpy(r->get_data(), c, len);
  return r;
}

ptr copy(const std::string& s) {
  ceph::unique_leakable_ptr<raw> r = create(s.length());
  memcpy(r->get_data(), s.data(), s.length());
  return ptr(std::move(r));
}

ptr::ptr(ceph::unique_leakable_ptr<raw> r)
    : _raw(r.release()), _off(0), _len(_raw->get_len()) {
  _raw->nref.store(1, std::memory_order_release);
}

ptr::ptr(unsigned l) : _off(0), _len(l) {
  _raw = create(l).release();
  _raw->nref.store(1, std::memory_order_release);
}

ptr::ptr(const char* d, unsigned l) : _off(0), _len(l) {
  _raw = copy(d, l).release();
  _raw->nref.store(1, std::memory_order_release);
}

ptr::ptr(const ptr& p) : _raw(p._raw), _off(p._off), _len(p._len) {
  if (_raw) {
    _raw->nref.fetch_add(1, std::memory_order_relaxed);
  }
}

ptr::ptr(ptr&& p) noexcept : _raw(p._raw), _off(p._off), _len(p._len) {
  p._raw = nullptr;
  p._off = p._len = 0;
}

ptr::ptr(const ptr& p, unsigned o, unsigned l) : _raw(p._raw), _off(p._off + o), _len(l) {
  ceph_assert(o + l <= p._len);
  ceph_assert(_raw);
  _raw->nref.fetch_add(1, std::memory_order_relaxed);
}

ptr& ptr::operator=(const ptr& p) {
  if (this != &p) {
    release();
    _raw = p._raw;
    _off = p._off;
    _len = p._len;
    if (_raw) {
      _raw->nref.fetch_add(1, std::memory_order_relaxed);
    }
  }
  return *this;
}

ptr& ptr::operator=(ptr&& p) noexcept {
  if (this != &p) {
    release();
    _raw = p._raw;
    _off = p._off;
    _len = p._len;
    p._raw = nullptr;
    p._off = p._len = 0;
  }
  return *this;
}

void ptr::release() {
  if (_raw && _raw->nref.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    delete _raw;
  }
  _raw = nullptr;
  _off = _len = 0;
}

void ptr::swap(ptr& other) noexcept {
  std::swap(_raw, other._raw);
  std::swap(_off, other._off);
  std::swap(_len, other._len);
}

const char* ptr::c_str() const {
  ceph_assert(_raw);
  return _raw->get_data() + _off;
}

char* ptr::c_str() {
  ceph_assert(_raw);
  return _raw->get_data() + _off;
}

const char* ptr::end_c_str() const {
  ceph_assert(_raw);
  return _raw->get_data() + _off + _len;
}

char* ptr::end_c_str() {
  ceph_assert(_raw);
  return _raw->get_data() + _off + _len;
}

unsigned ptr::unused_tail_length() const {
  return _raw ? _raw->get_len() - (_off + _len) : 0;
}

const char& ptr::operator[](unsigned n) const {
  ceph_assert(_raw);
  ceph_assert(n < _len);
  return _raw->get_data()[_off + n];
}

char& ptr::operator[](unsigned n) {
  ceph_assert(_raw);
  ceph_assert(n < _len);
  return _raw->get_data()[_off + n];
}

void ptr::copy_out(unsigned o, unsigned l, char* dest) const {
  ceph_assert(o + l <= _len);
  memcpy(dest, c_str() + o, l);
}

int ptr::cmp(const ptr& o) const {
  if (length() < o.length()) {
    return -1;
  } else if (length() > o.length()) {
    return 1;
  }
  return memcmp(c_str(), o.c_str(), length());
}

bool ptr::is_zero() const {
  const char* d = c_str();
  for (unsigned n = 0; n < _len; n++) {
    if (d[n] != 0) {
      return false;
    }
  }
  return true;
}

unsigned ptr::append(char c) {
  ceph_assert(_raw);
  ceph_assert(1 <= unused_tail_length());
  char* p = _raw->get_data() + _off + _len;
  *p = c;
  _len++;
  return _len + _off;
}

unsigned ptr::append(const char* p, unsigned l) {
  ceph_assert(_raw);
  ceph_assert(l <= unused_tail_length());
  char* c = _raw->get_data() + _off + _len;
  memcpy(c, p, l);
  _len += l;
  return _len + _off;
}

unsigned ptr::append_zeros(unsigned l) {
  ceph_assert(_raw);
  ceph_assert(l <= unused_tail_length());
  char* c = _raw->get_data() + _off + _len;
  // FIPS zeroization audit 20191115: this memset is not security related.
  memset(c, 0, l);
  _len += l;
  return _len + _off;
}

void ptr::copy_in(unsigned o, unsigned l, const char* src, bool crc_reset) {
  ceph_assert(o + l <= _len);
  char* dest = _raw->get_data() + _off + o;
  memcpy(dest, src, l);
}

void ptr::copy_in(unsigned o, unsigned l, const ptr& src, bool crc_reset) {
  copy_in(o, l, src.c_str(), crc_reset);
}

void ptr::zero() {
  if (_len > 0) {
    // FIPS zeroization audit 20191115: this memset is not security related.
    memset(c_str(), 0, _len);
  }
}

void ptr::zero(unsigned o, unsigned l) {
  ceph_assert(o + l <= _len);
  // FIPS zeroization audit 20191115: this memset is not security related.
  memset(c_str() + o, 0, l);
}

void list::copy(unsigned off, unsigned len, char* dest) const {
  const_iterator it = begin(off);
  while (len > 0) {
    const ptr p = it.get_current_ptr();
    const unsigned n = std::min<unsigned>(len, p.length());
    memcpy(dest, p.c_str(), n);
    dest += n;
    len -= n;
    it += n;
  }
}

list::list(const list& other)
    : _buffers(other._buffers), _carriage(kNoCarriage), _len(other._len), _num(other._num) {}

list::list(list&& other) noexcept
    : _buffers(std::move(other._buffers)),
      _carriage(other._carriage),
      _len(other._len),
      _num(other._num) {
  other.clear();
}

list& list::operator=(const list& other) {
  if (this != &other) {
    _buffers = other._buffers;
    _carriage = kNoCarriage;
    _len = other._len;
    _num = other._num;
  }
  return *this;
}

list& list::operator=(list&& other) noexcept {
  if (this != &other) {
    _buffers = std::move(other._buffers);
    _carriage = other._carriage;
    _len = other._len;
    _num = other._num;
    other.clear();
  }
  return *this;
}

void list::swap(list& other) noexcept {
  std::swap(_buffers, other._buffers);
  std::swap(_carriage, other._carriage);
  std::swap(_len, other._len);
  std::swap(_num, other._num);
}

bool list::contents_equal(const buffer::list& other) const {
  return *this == other;
}

bool list::is_aligned(unsigned align) const {
  for (const auto& node : _buffers) {
    if (!node.is_aligned(align)) {
      return false;
    }
  }
  return true;
}

bool list::is_page_aligned() const { return is_aligned(CEPH_PAGE_SIZE); }

bool list::is_n_align_sized(unsigned align) const { return _len % align == 0; }

bool list::is_n_page_sized() const { return is_n_align_sized(CEPH_PAGE_SIZE); }

bool list::is_aligned_size_and_memory(unsigned align_size, unsigned align_memory) const {
  if (_len % align_size) {
    return false;
  }
  return is_aligned(align_memory);
}

bool list::is_zero() const {
  for (const auto& node : _buffers) {
    if (!node.is_zero()) {
      return false;
    }
  }
  return true;
}

void list::push_back(const ptr& bp) {
  if (bp.length() == 0) return;
  _buffers.push_back(bp);
  _len += bp.length();
  _num += 1;
}

void list::push_back(ptr&& bp) {
  if (bp.length() == 0) return;
  _buffers.push_back(std::move(bp));
  _carriage = kNoCarriage;
  _len += _buffers.back().length();
  _num += 1;
}

void list::push_back(ceph::unique_leakable_ptr<raw> r) {
  const unsigned l = r->get_len();
  _buffers.push_back(ptr(std::move(r)));
  _carriage = static_cast<int>(_buffers.size()) - 1;
  _len += l;
  _num += 1;
}

void list::zero() {
  for (auto& node : _buffers) {
    node.zero();
  }
}

void list::zero(unsigned o, unsigned l) {
  ceph_assert(o + l <= _len);
  unsigned p_off = o;
  for (auto& node : _buffers) {
    if (p_off >= node.length()) {
      p_off -= node.length();
      continue;
    }
    const unsigned n = std::min(l, node.length() - p_off);
    node.zero(p_off, n);
    p_off = 0;
    l -= n;
    if (l == 0) {
      break;
    }
  }
}

ptr& list::refill_append_space(const unsigned len) {
  // Make a new append buffer and fill out a complete allocation unit,
  // growing geometrically when we are already appending to the back.
  size_t alen = round_up_to(len, CEPH_BUFFER_ALLOC_UNIT);
  if (_carriage >= 0 && _carriage == static_cast<int>(_buffers.size()) - 1) {
    size_t nlen = round_up_to(_buffers[_carriage].raw_length(), CEPH_BUFFER_ALLOC_UNIT) * 2;
    nlen = std::min(nlen, CEPH_BUFFER_ALLOC_UNIT_MAX);
    alen = std::max(alen, nlen);
  }
  ptr nb(ceph::unique_leakable_ptr<raw>(new raw_combined(static_cast<unsigned>(alen))));
  nb.set_length(0);  // unused, so far.
  _buffers.push_back(std::move(nb));
  _carriage = static_cast<int>(_buffers.size()) - 1;
  _num += 1;
  return _buffers.back();
}

ptr list::always_zeroed_bptr() {
  static ptr always_zeroed_bptr = [] {
    ptr p(ceph::unique_leakable_ptr<raw>(new raw_page_aligned(CEPH_PAGE_SIZE)));
    p.zero();
    return p;
  }();
  return always_zeroed_bptr;
}

void list::append(const char* data, unsigned len) {
  _len += len;

  const unsigned free_in_last = get_append_buffer_unused_tail_length();
  const unsigned first_round = std::min(len, free_in_last);
  if (first_round) {
    if (_carriage != static_cast<int>(_buffers.size()) - 1) {
      // The append space is not the back segment any more (another segment
      // was appended after it): continue it in a new back segment.
      const ptr& c = _buffers[_carriage];
      ptr bptr(c, c.length(), 0);
      _buffers.push_back(std::move(bptr));
      _carriage = static_cast<int>(_buffers.size()) - 1;
      _num += 1;
    }
    ptr& c = _buffers[_carriage];
    memcpy(c._raw->get_data() + c._off + c._len, data, first_round);
    c._len += first_round;
  }

  const unsigned second_round = len - first_round;
  if (second_round) {
    auto& new_back = refill_append_space(second_round);
    new_back.append(data + first_round, second_round);
  }
}

list::reserve_t list::obtain_contiguous_space(const unsigned len) {
  if (get_append_buffer_unused_tail_length() < len) {
    // Allocate only what we need and conserve memory.
    ceph::unique_leakable_ptr<raw> r = create(len);
    r->nref.store(1, std::memory_order_release);
    _buffers.push_back(ptr(std::move(r)));
    _num += 1;
    _carriage = static_cast<int>(_buffers.size()) - 1;
    ptr& nb = _buffers.back();
    nb.set_length(0);
    return {nb.c_str(), &nb._len, &_len};
  }
  ceph_assert(!_buffers.empty());
  if (_carriage != static_cast<int>(_buffers.size()) - 1) {
    const ptr& c = _buffers[_carriage];
    ptr bptr(c, c.length(), 0);
    _buffers.push_back(std::move(bptr));
    _carriage = static_cast<int>(_buffers.size()) - 1;
    _num += 1;
  }
  ptr& c = _buffers[_carriage];
  return {c.end_c_str(), &c._len, &_len};
}

void list::append(const ptr& bp) { push_back(bp); }

void list::append(ptr&& bp) { push_back(std::move(bp)); }

void list::append(const ptr& bp, unsigned off, unsigned len) {
  ceph_assert(len + off <= bp.length());
  if (!_buffers.empty()) {
    ptr& l = _buffers.back();
    if (l._raw == bp._raw && l.end() == bp.start() + off) {
      // yay contiguous with tail bp!
      l.set_length(l.length() + len);
      _len += len;
      return;
    }
  }
  // add new item to list
  _buffers.push_back(ptr(bp, off, len));
  _len += len;
  _num += 1;
}

void list::append(const list& bl) {
  _len += bl._len;
  _num += bl._num;
  for (const auto& node : bl._buffers) {
    _buffers.push_back(node);
  }
}

void list::append(std::istream& in) {
  while (!in.eof()) {
    std::string s;
    std::getline(in, s);
    append(s.data(), static_cast<unsigned>(s.length()));
    if (s.length()) {
      append("\n", 1);
    }
  }
}

list::contiguous_filler list::append_hole(const unsigned len) {
  _len += len;

  if (get_append_buffer_unused_tail_length() < len) {
    // make a new append_buffer.
    auto& new_back = refill_append_space(len);
    new_back.set_length(len);
    return contiguous_filler(new_back.c_str());
  } else if (_carriage != static_cast<int>(_buffers.size()) - 1) {
    const ptr& c = _buffers[_carriage];
    ptr bptr(c, c.length(), 0);
    _buffers.push_back(std::move(bptr));
    _carriage = static_cast<int>(_buffers.size()) - 1;
    _num += 1;
  }
  ptr& c = _buffers[_carriage];
  c.set_length(c.length() + len);
  return contiguous_filler(c.end_c_str() - len);
}

void list::prepend_zero(unsigned len) {
  ptr bp = ptr(len);
  bp.zero();
  _len += len;
  _num += 1;
  _buffers.insert(_buffers.begin(), std::move(bp));
  _carriage = kNoCarriage;
}

void list::append_zero2(unsigned len) {
  _len += len;
  while (len > 0) {
    const auto round_size = std::min<unsigned>(len, always_zeroed_bptr().length());
    _buffers.push_back(ptr(always_zeroed_bptr(), 0, round_size));
    _num += 1;
    len -= round_size;
  }
  _carriage = kNoCarriage;
}

void list::append_zero(unsigned len) {
  _len += len;

  const unsigned free_in_last = get_append_buffer_unused_tail_length();
  const unsigned first_round = std::min(len, free_in_last);
  if (first_round) {
    if (_carriage != static_cast<int>(_buffers.size()) - 1) {
      const ptr& c = _buffers[_carriage];
      ptr bptr(c, c.length(), 0);
      _buffers.push_back(std::move(bptr));
      _carriage = static_cast<int>(_buffers.size()) - 1;
      _num += 1;
    }
    _buffers[_carriage].append_zeros(first_round);
  }

  const unsigned second_round = len - first_round;
  if (second_round) {
    auto& new_back = refill_append_space(second_round);
    new_back.set_length(second_round);
    new_back.zero();
  }
}

/*
 * get a char
 */
const char& list::operator[](unsigned n) const {
  if (n >= _len) throw end_of_buffer();

  for (const auto& node : _buffers) {
    if (n >= node.length()) {
      n -= node.length();
      continue;
    }
    return node[n];
  }
  ceph_abort();
}

/*
 * return a contiguous ptr to whole bufferlist contents.
 */
char* list::c_str() {
  if (!_len) {
    return nullptr;
  }
  rebuild();
  return _buffers.front().c_str();
}

const char* list::c_str() const {
  if (!_len) {
    return nullptr;
  }
  ceph_assert(is_contiguous());
  return _buffers.front().c_str();
}

std::string list::to_str() const {
  std::string s(_len, 0);
  if (_len) {
    copy(0, _len, s.data());
  }
  return s;
}

void list::substr_of(const list& other, unsigned off, unsigned len) {
  if (off + len > other.length()) throw end_of_buffer();

  clear();

  for (const auto& node : other._buffers) {
    if (len == 0) {
      break;
    }
    if (off >= node.length()) {
      // skip this buffer
      off -= node.length();
      continue;
    }
    ceph_assert(len == 0 || node.length() > 0);
    // through end?
    const unsigned howmuch = std::min(node.length() - off, len);
    _buffers.push_back(ptr(node, off, howmuch));
    _len += howmuch;
    _num += 1;
    len -= howmuch;
    off = 0;
  }
}

void list::splice(unsigned off, unsigned len, list* claim_by /*, bufferlist& replace_with */) {
  if (len == 0) return;

  if (off >= length()) throw end_of_buffer();

  // skip off
  size_t curbuf = 0;
  while (off > 0) {
    ceph_assert(curbuf != _buffers.size());
    if (off >= _buffers[curbuf].length()) {
      // skip this buffer
      off -= _buffers[curbuf].length();
      curbuf++;
    } else {
      // somewhere in this buffer!
      break;
    }
  }

  if (off) {
    // add a reference to the front bit, insert it before curbuf (which
    // we'll lose).
    _buffers.insert(_buffers.begin() + curbuf, ptr(_buffers[curbuf], 0, off));
    _len += off;
    _num += 1;
    ++curbuf;
  }

  while (len > 0) {
    // partial or the last (appendable) one?
    if (const auto to_drop = off + len; to_drop < _buffers[curbuf].length()) {
      if (claim_by) {
        claim_by->append(_buffers[curbuf], off, len);
      }
      _buffers[curbuf].set_offset(to_drop + _buffers[curbuf].offset());  // ignore beginning big
      _buffers[curbuf].set_length(_buffers[curbuf].length() - to_drop);
      _len -= to_drop;
      break;
    }

    // hose though the end
    unsigned howmuch = _buffers[curbuf].length() - off;
    if (claim_by) {
      claim_by->append(_buffers[curbuf], off, howmuch);
    }
    _len -= _buffers[curbuf].length();
    if (static_cast<int>(curbuf) == _carriage) {
      // no need to reallocate, shrinking and relinking is enough: keep the
      // node (its unused tail is still append space), but move it to the
      // back with an empty view.
      ptr& c = _buffers[curbuf];
      c.set_offset(c.offset() + c.length());
      c.set_length(0);
      ptr moved = std::move(c);
      _buffers.erase(_buffers.begin() + curbuf);
      _buffers.push_back(std::move(moved));
      _carriage = static_cast<int>(_buffers.size()) - 1;
    } else {
      _buffers.erase(_buffers.begin() + curbuf);
      _num -= 1;
    }
    len -= howmuch;
    off = 0;
  }

  // splice in *replace (implement me later?)
}

void list::write(int off, int len, std::ostream& out) const {
  ceph_assert(len >= 0);
  unsigned l = len;
  for (const auto& node : _buffers) {
    if (off >= (int)node.length()) {
      off -= node.length();
      continue;
    }
    const unsigned howmuch = std::min(l, node.length() - off);
    out.write(node.c_str() + off, howmuch);
    off = 0;
    l -= howmuch;
    if (l == 0) {
      break;
    }
  }
}

void list::write_stream(std::ostream& out) const {
  for (const auto& node : _buffers) {
    if (node.length()) {
      out.write(node.c_str(), node.length());
    }
  }
}

void list::hexdump(std::ostream& out, bool trailing_newline) const {
  if (!trailing_newline) {
    return;
  }
  std::ios_base::fmtflags fl = out.flags();
  out.setf(std::ios::right);
  out.fill('0');

  out << std::hex;
  for (unsigned i = 0; i < _len; i += 16) {
    out << std::setw(6) << i << " ";

    char rest[17] = {0};
    for (unsigned j = 0; j < 16 && i + j < _len; j++) {
      const char c = (*this)[i + j];
      out << std::setw(2) << (static_cast<unsigned>(c) & 0xff) << " ";
      rest[j] = (c >= ' ' && c <= '~') ? c : '.';
    }
    out << " |" << rest << "|" << std::endl;
  }
  out.flags(fl);
}

ssize_t list::read_fd(int fd, size_t len) {
  ptr bp = ptr(static_cast<unsigned>(len));
  char* buf = bp.c_str();
  ssize_t ret = 0;
  while (len > 0) {
    ssize_t r = ::read(fd, buf, len);
    if (r < 0) {
      return -errno;
    }
    if (r == 0) {
      break;
    }
    buf += r;
    len -= r;
    ret += r;
  }
  if (ret < static_cast<ssize_t>(bp.length())) {
    bp.set_length(static_cast<unsigned>(ret));
  }
  append(std::move(bp));
  return ret;
}

ssize_t list::write_fd(int fd) const {
  ssize_t ret = 0;
  for (const auto& node : _buffers) {
    ssize_t r = ::write(fd, node.c_str(), node.length());
    if (r < 0) {
      return -errno;
    }
    ret += r;
  }
  return ret;
}

uint32_t list::crc32c(uint32_t crc) const {
  for (const auto& node : _buffers) {
    crc = ceph_crc32c(crc, reinterpret_cast<const unsigned char*>(node.c_str()), node.length());
  }
  return crc;
}

void list::claim_append(list& bl) {
  // check overflow
  ceph_assert(_len + bl._len >= _len);
  // steal the other guy's buffers
  _len += bl._len;
  _num += bl._num;
  for (auto& node : bl._buffers) {
    _buffers.push_back(std::move(node));
  }
  bl.clear();
}

void list::share(const list& bl) {
  if (this != &bl) {
    clear();
    for (const auto& bp : bl._buffers) {
      _buffers.push_back(bp);
    }
    _len = bl._len;
    _num = bl._num;
  }
}

void list::append(char c) {
  // put what we can into the existing append_buffer.
  if (!get_append_buffer_unused_tail_length()) {
    refill_append_space(1);
  } else if (_carriage != static_cast<int>(_buffers.size()) - 1) {
    const ptr& c0 = _buffers[_carriage];
    ptr bptr(c0, c0.length(), 0);
    _buffers.push_back(std::move(bptr));
    _carriage = static_cast<int>(_buffers.size()) - 1;
    _num += 1;
  }
  _buffers[_carriage].append(c);
  _len++;
}

void list::reserve(size_t prealloc) {
  if (get_append_buffer_unused_tail_length() < prealloc) {
    ceph::unique_leakable_ptr<raw> r = create_page_aligned(static_cast<unsigned>(prealloc));
    r->nref.store(1, std::memory_order_release);
    ptr ptr_(std::move(r));
    ptr_.set_length(0);  // unused, so far.
    _carriage = static_cast<int>(_buffers.size());
    _buffers.push_back(std::move(ptr_));
    _num += 1;
  }
}

void list::rebuild(ptr&& nb) {
  // NOTE: Ceph's rebuild(nb) re-adds the old append buffer as the tail when
  // it still has unused space, so that an encode in progress can go on
  // appending. The buffer lists BlueFS builds encode in order and never
  // rebuild mid-encode, so the new segment simply becomes the list.
  const unsigned l = nb.length();
  _buffers.clear();
  _carriage = kNoCarriage;
  _len = l;
  _num = 0;
  if (nb.have_raw()) {
    _buffers.push_back(std::move(nb));
    _num = 1;
  }
}

void list::rebuild() {
  if (is_contiguous()) {
    return;
  }
  ptr nb = ptr(_len);
  copy(0, _len, nb.c_str());
  rebuild(std::move(nb));
}

bool list::rebuild_aligned(unsigned align) {
  if (is_aligned(align) && is_n_align_sized(align)) {
    return false;
  }
  // we rebuild only if we're not page aligned
  ceph_assert(_len == 0 || !is_aligned(align) || !is_n_align_sized(align));
  ptr nb(ceph::unique_leakable_ptr<raw>(create_aligned(_len, align)));
  copy(0, _len, nb.c_str());
  rebuild(std::move(nb));
  return true;
}

bool list::rebuild_aligned_size_and_memory(unsigned align_size, unsigned align_memory,
                                           unsigned max_buffers) {
  if ((is_aligned(align_memory) && is_n_align_sized(align_size)) &&
      (max_buffers == 0 || _num <= max_buffers)) {
    return false;
  }
  ptr nb(ceph::unique_leakable_ptr<raw>(create_aligned(_len, align_memory)));
  copy(0, _len, nb.c_str());
  rebuild(std::move(nb));
  return true;
}

bool list::rebuild_page_aligned() { return rebuild_aligned(CEPH_PAGE_SIZE); }

template <bool is_const>
void list::iterator_impl<is_const>::seek(unsigned o) {
  idx = 0;
  p_off = 0;
  off = 0;
  *this += o;
}

template <bool is_const>
char list::iterator_impl<is_const>::operator*() const {
  if (idx >= ls->size()) {
    throw end_of_buffer();
  }
  while (p_off >= (*ls)[idx].length()) {
    ++idx;
    p_off = 0;
    if (idx >= ls->size()) {
      throw end_of_buffer();
    }
  }
  return (*ls)[idx][p_off];
}

template <bool is_const>
typename list::iterator_impl<is_const>& list::iterator_impl<is_const>::operator+=(unsigned o) {
  if (off + o > bl->_len) {
    throw end_of_buffer();
  }
  if (o == 0) {
    return *this;
  }
  off += o;
  if (off == bl->_len) {
    // at end!
    idx = ls->size();
    p_off = 0;
    return *this;
  }

  // Advance over `o` bytes, segment by segment. The check above
  // guarantees that the iterator does not run past the last segment.
  unsigned left = o;
  while (left > 0) {
    const unsigned in_segment = (*ls)[idx].length() - p_off;
    if (in_segment > left) {
      p_off += left;
      break;
    }
    left -= in_segment;
    ++idx;
    p_off = 0;
  }
  return *this;
}

template <bool is_const>
typename list::iterator_impl<is_const>& list::iterator_impl<is_const>::operator++() {
  return *this += 1;
}

template <bool is_const>
ptr list::iterator_impl<is_const>::get_current_ptr() const {
  if (idx >= ls->size()) {
    throw end_of_buffer();
  }
  while (p_off >= (*ls)[idx].length()) {
    ++idx;
    p_off = 0;
    if (idx >= ls->size()) {
      throw end_of_buffer();
    }
  }
  return ptr((*ls)[idx], p_off, (*ls)[idx].length() - p_off);
}

template <bool is_const>
bool list::iterator_impl<is_const>::is_pointing_same_raw(const ptr& other) const {
  return idx < ls->size() && (*ls)[idx].have_raw() && other.have_raw() &&
         (*ls)[idx].raw_c_str() == other.raw_c_str();
}

template <bool is_const>
void list::iterator_impl<is_const>::copy(unsigned len, char* dest) {
  if (idx >= ls->size()) {
    throw end_of_buffer();
  }

  while (len > 0) {
    if (p_off >= (*ls)[idx].length()) {
      ceph_assert(p_off == (*ls)[idx].length());
      ++idx;
      p_off = 0;
      if (idx >= ls->size()) {
        throw end_of_buffer();
      }
      continue;
    }

    const unsigned n = std::min<unsigned>(len, (*ls)[idx].length() - p_off);
    memcpy(dest, (*ls)[idx].c_str() + p_off, n);
    dest += n;

    len -= n;
    p_off += n;
    off += n;

    if (p_off == (*ls)[idx].length()) {
      ++idx;
      p_off = 0;
    }
    if (len == 0) break;
  }
}

template <bool is_const>
void list::iterator_impl<is_const>::copy_deep(unsigned len, ptr& dest) {
  // duplicative with the other copy()s, but we don't have to worry about
  // efficiency as much here.
  ptr np = ptr(len);
  copy(len, np.c_str());
  dest.swap(np);
}

template <bool is_const>
void list::iterator_impl<is_const>::copy_shallow(unsigned len, ptr& dest) {
  if (len == 0) {
    return;
  }
  if (idx >= ls->size()) {
    throw end_of_buffer();
  }
  const unsigned in_segment = (*ls)[idx].length() - p_off;
  if (in_segment < len) {
    // The range spans segments: there is no single buffer to refer to,
    // so copy it.
    dest = ptr(len);
    copy(len, dest.c_str());
  } else {
    dest = ptr((*ls)[idx], p_off, len);
    *this += len;
  }
}

template <bool is_const>
void list::iterator_impl<is_const>::copy(unsigned len, list& dest) {
  if (idx >= ls->size()) {
    throw end_of_buffer();
  }
  while (len > 0) {
    if (p_off >= (*ls)[idx].length()) {
      ceph_assert(p_off == (*ls)[idx].length());
      ++idx;
      p_off = 0;
      if (idx >= ls->size()) {
        throw end_of_buffer();
      }
      continue;
    }

    const unsigned n = std::min<unsigned>(len, (*ls)[idx].length() - p_off);
    dest.append((*ls)[idx], p_off, n);

    len -= n;
    p_off += n;
    off += n;

    if (p_off == (*ls)[idx].length()) {
      ++idx;
      p_off = 0;
    }
    if (len == 0) break;
  }
}

template <bool is_const>
void list::iterator_impl<is_const>::copy(unsigned len, std::string& dest) {
  const size_t at = dest.size();
  dest.resize(at + len);
  copy(len, dest.data() + at);
}

template <bool is_const>
void list::iterator_impl<is_const>::copy_all(list& dest) {
  while (!end()) {
    const ptr p = get_current_ptr();
    dest.append(p);
    *this += p.length();
  }
}

template <bool is_const>
size_t list::iterator_impl<is_const>::get_ptr_and_advance(size_t want, const char** p) {
  *p = get_current_ptr().c_str();
  unsigned got = (*ls)[idx].length() - p_off;
  // advance
  off += got;
  p_off += got;
  if (p_off == (*ls)[idx].length()) {
    ++idx;
    p_off = 0;
  }
  if (want < got) {
    off -= (got - want);
    got = want;
  }
  return got;
}

void list::iterator::copy_in(unsigned len, const char* src, bool crc_reset) {
  if (len > get_remaining()) {
    throw end_of_buffer();
  }
  while (len > 0) {
    if (p_off >= (*ls)[idx].length()) {
      ceph_assert(p_off == (*ls)[idx].length());
      ++idx;
      p_off = 0;
      continue;
    }
    const unsigned l = std::min<unsigned>((*ls)[idx].length() - p_off, len);
    (*ls)[idx].copy_in(p_off, l, src, crc_reset);
    src += l;
    len -= l;
    p_off += l;
    off += l;
    if (p_off == (*ls)[idx].length()) {
      ++idx;
      p_off = 0;
    }
  }
}

void list::iterator::copy_in(unsigned len, const list& otherl) {
  if (len > get_remaining()) {
    throw end_of_buffer();
  }
  list::const_iterator src = otherl.begin();
  while (len > 0) {
    if (p_off >= (*ls)[idx].length()) {
      ceph_assert(p_off == (*ls)[idx].length());
      ++idx;
      p_off = 0;
      continue;
    }
    const ptr op = src.get_current_ptr();
    const unsigned l = std::min({(*ls)[idx].length() - p_off, op.length(), len});
    (*ls)[idx].copy_in(p_off, l, op.c_str(), true);
    src += l;
    len -= l;
    p_off += l;
    off += l;
    if (p_off == (*ls)[idx].length()) {
      ++idx;
      p_off = 0;
    }
  }
}

void list::contiguous_appender::append(const bufferptr& p) {
  const auto plen = p.length();
  if (!plen) {
    return;
  }
  if (deep) {
    append(p.c_str(), plen);
  } else {
    flush_and_continue();
    bl.append(p);
    space = bl.obtain_contiguous_space(0);
    out_of_band_offset += plen;
  }
}

void list::contiguous_appender::append(const bufferlist& l) {
  if (deep) {
    for (const auto& p : l.buffers()) {
      append(p.c_str(), p.length());
    }
  } else {
    flush_and_continue();
    bl.append(l);
    space = bl.obtain_contiguous_space(0);
    out_of_band_offset += l.length();
  }
}

void list::page_aligned_appender::_refill(size_t len) {
  const unsigned alloc =
      std::max(min_alloc, round_up_to(static_cast<unsigned>(len), CEPH_PAGE_SIZE));
  ceph::unique_leakable_ptr<raw> r = create_page_aligned(alloc);
  r->nref.store(1, std::memory_order_release);
  ptr new_back(std::move(r));
  new_back.set_length(0);  // unused, so far.
  bl._carriage = static_cast<int>(bl._buffers.size());
  bl._buffers.push_back(std::move(new_back));
  bl._num += 1;
}

void list::page_aligned_appender::append(const bufferlist& l) {
  bl.append(l);
  bl.obtain_contiguous_space(0);
}

void list::page_aligned_appender::append(const char* buf, size_t entire_len) {
  _append_common(entire_len, [buf, this](const size_t chunk_len) mutable {
    bl.append(buf, chunk_len);
    buf += chunk_len;
  });
}

void list::page_aligned_appender::append_zero(size_t entire_len) {
  _append_common(entire_len, [this](const size_t chunk_len) {
    bl.append_zero(chunk_len);
  });
}

void list::page_aligned_appender::substr_of(const list& l, unsigned off, unsigned len) {
  for (const auto& bptr : l.buffers()) {
    if (off >= bptr.length()) {
      off -= bptr.length();
      continue;
    }
    const auto round_size = std::min(bptr.length() - off, len);
    append(bptr.c_str() + off, round_size);
    len -= round_size;
    off = 0;
  }
}

std::ostream& operator<<(std::ostream& out, const buffer::raw& r) {
  return out << "buffer::raw(len=" << r.get_len() << ")";
}

std::ostream& operator<<(std::ostream& out, const buffer::ptr& bp) {
  if (bp.have_raw()) {
    return out << "buffer::ptr(len=" << bp.length() << " off=" << bp.offset()
               << " raw=" << bp.raw_c_str() << ")";
  } else {
    return out << "buffer::ptr(len=0 no-raw)";
  }
}

std::ostream& operator<<(std::ostream& out, const buffer::list& bl) {
  return out << "buffer::list(len=" << bl.length() << ")";
}

// The list iterator's members are defined in this file. Instantiating both
// iterator types here makes them available to every translation unit that
// uses the header.
template class list::iterator_impl<true>;
template class list::iterator_impl<false>;

}  // namespace buffer
}  // namespace ceph

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
