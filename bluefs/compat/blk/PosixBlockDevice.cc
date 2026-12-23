//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).
//
// The block device the BlueFS port runs on. See PosixBlockDevice.h.

#include "PosixBlockDevice.h"

#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <fstream>
#include <list>
#include <optional>
#include <string>
#include <vector>

#include "../common/dout.h"
#include "../common/errno.h"
#include "../common/types.h"
#include "../include/intarith.h"
#include "../include/stringify.h"

#define dout_context cct
#define dout_subsys ceph_subsys_bdev
#undef dout_prefix
#define dout_prefix *_dout << "bdev(" << path << ") "

namespace {

// Reads up to len bytes at off, stopping early only at end of file.
// Returns the number of bytes read or a negative errno.
ssize_t read_some(int fd, uint64_t off, uint64_t len, char* buf) {
  uint64_t done = 0;
  while (done < len) {
    const ssize_t r =
        ::pread(fd, buf + done, len - done, static_cast<off_t>(off + done));
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -errno;
    }
    if (r == 0) {
      break;
    }
    done += static_cast<uint64_t>(r);
  }
  return static_cast<ssize_t>(done);
}

// Linux's RWF_WRITE_LIFE_* flags carry the write life-time hint of a write
// (uapi/linux/fs.h). Older headers define only some of the names, so the
// values are repeated here.
#ifndef RWF_WRITE_LIFE_NONE
#define RWF_WRITE_LIFE_NONE (1 << 4)
#endif
#ifndef RWF_WRITE_LIFE_SHORT
#define RWF_WRITE_LIFE_SHORT (2 << 4)
#endif
#ifndef RWF_WRITE_LIFE_MEDIUM
#define RWF_WRITE_LIFE_MEDIUM (3 << 4)
#endif
#ifndef RWF_WRITE_LIFE_LONG
#define RWF_WRITE_LIFE_LONG (4 << 4)
#endif
#ifndef RWF_WRITE_LIFE_EXTREME
#define RWF_WRITE_LIFE_EXTREME (5 << 4)
#endif

// Issues one vectored write; retrying and resuming are in write_all().
ssize_t write_once(int fd, const struct iovec* iov, int iovcnt, uint64_t off,
                   int rwf_flags) {
#ifdef RWF_WRITE_LIFE_NOT_SET
  return ::pwritev2(fd, iov, iovcnt, static_cast<off_t>(off), rwf_flags);
#else
  (void)rwf_flags;
  return ::pwritev(fd, iov, iovcnt, static_cast<off_t>(off));
#endif
}

// Writes the segments at off in full. Returns 0, or a negative errno after
// a failed write.
int write_all(int fd, const struct iovec* iov, int iovcnt, uint64_t off,
              int rwf_flags) {
  // The first segment that is not fully written, and how much of it is.
  int idx = 0;
  size_t skip = 0;
  while (idx < iovcnt) {
    // The unwritten part of the segments, up to the per-call limit.
    struct iovec rest[IOV_MAX];
    int count = 0;
    for (int i = idx; i < iovcnt && count < IOV_MAX; i++) {
      const size_t advance = i == idx ? skip : 0;
      rest[count].iov_base = static_cast<char*>(iov[i].iov_base) + advance;
      rest[count].iov_len = iov[i].iov_len - advance;
      if (rest[count].iov_len > 0) {
        count++;
      }
    }
    const ssize_t r = write_once(fd, rest, count, off, rwf_flags);
    if (r < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -errno;
    }
    size_t remaining = static_cast<size_t>(r);
    off += remaining;
    while (remaining > 0 && idx < iovcnt) {
      const size_t left = iov[idx].iov_len - skip;
      const size_t take = std::min(left, remaining);
      skip += take;
      remaining -= take;
      if (skip == iov[idx].iov_len) {
        idx++;
        skip = 0;
      }
    }
  }
  return 0;
}

int hint_to_rwf_flags(int write_hint) {
#ifdef RWF_WRITE_LIFE_NOT_SET
  switch (write_hint) {
    case WRITE_LIFE_NONE:
      return RWF_WRITE_LIFE_NONE;
    case WRITE_LIFE_SHORT:
      return RWF_WRITE_LIFE_SHORT;
    case WRITE_LIFE_MEDIUM:
      return RWF_WRITE_LIFE_MEDIUM;
    case WRITE_LIFE_LONG:
      return RWF_WRITE_LIFE_LONG;
    case WRITE_LIFE_EXTREME:
      return RWF_WRITE_LIFE_EXTREME;
    default:
      break;
  }
#else
  (void)write_hint;
#endif
  return 0;
}

uint64_t device_size(int fd, bool block_device) {
  if (block_device) {
    uint64_t bytes = 0;
    if (::ioctl(fd, BLKGETSIZE64, &bytes) == 0) {
      return bytes;
    }
  }
  struct stat st;
  if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
    return static_cast<uint64_t>(st.st_size);
  }
  const off_t end = ::lseek(fd, 0, SEEK_END);
  return end > 0 ? static_cast<uint64_t>(end) : 0;
}

uint64_t device_block_size(int fd, bool block_device) {
  if (block_device) {
    int sector_size = 0;
    if (::ioctl(fd, BLKSSZGET, &sector_size) == 0 && sector_size > 0) {
      return static_cast<uint64_t>(sector_size);
    }
  }
  // The block size of a file is the 4096 of Ceph's bdev_block_size,
  // whatever the page size of the host is. BlueFS records the block size in
  // the superblock, creates its allocators with it and checks every
  // allocation against it, so it is part of the format of a volume: a host
  // with 16K or 64K pages has to write the volumes every other host writes.
  return 4096;
}

// The value of a /sys attribute of the block device behind fd, if fd is a
// block device and the attribute exists.
std::optional<std::string> block_device_sysfs_value(
    int fd, const std::string& attribute) {
  struct stat st;
  if (::fstat(fd, &st) != 0 || !S_ISBLK(st.st_mode)) {
    return std::nullopt;
  }
  const std::string file = "/sys/dev/block/" + stringify(major(st.st_rdev)) +
                           ":" + stringify(minor(st.st_rdev)) + "/" + attribute;
  std::ifstream in(file);
  if (!in) {
    return std::nullopt;
  }
  std::string value;
  std::getline(in, value);
  return value;
}

// Whether the kernel turned a request down in a way that leaves room for
// another attempt: with a different alignment (EINVAL), or because it does
// not support what was asked of it, direct I/O or a write hint.
bool is_request_rejected(int r) {
  return r == -EINVAL || r == -ENOTSUP || r == -EOPNOTSUPP;
}

}  // namespace

PosixBlockDevice::PosixBlockDevice(CephContext* c, aio_callback_t cb,
                                   void* cbpriv, aio_callback_t d_cb,
                                   void* d_cbpriv, const char* /*dev_name*/,
                                   const std::string& device_path)
    : BlockDevice(c, cb, cbpriv),
      discard_cb(d_cb),
      discard_cb_priv(d_cbpriv),
      path(device_path) {}

PosixBlockDevice::~PosixBlockDevice() { close(); }

int PosixBlockDevice::open(const std::string& p) {
  struct stat sb;
  if (::stat(p.c_str(), &sb) < 0) {
    const int r = -errno;
    derr << __func__ << " cannot stat " << p << ": " << cpp_strerror(r)
         << dendl;
    return r;
  }
  is_block_device = S_ISBLK(sb.st_mode);

  fd_buffered = ::open(p.c_str(), O_RDWR | O_CLOEXEC, 0644);
  if (fd_buffered < 0) {
    const int r = -errno;
    derr << __func__ << " failed to open " << p << ": " << cpp_strerror(r)
         << dendl;
    return r;
  }
  // Direct I/O is optional: without it the port serves "direct" requests
  // through the buffered descriptor.
  fd_direct = ::open(p.c_str(), O_RDWR | O_CLOEXEC | O_DIRECT, 0644);
  if (fd_direct < 0) {
    dout(1) << __func__ << " O_DIRECT is not available on " << p << " ("
            << cpp_strerror(-errno) << ")" << dendl;
  }

  if (lock_exclusive) {
    if (::flock(fd_buffered, LOCK_EX | LOCK_NB) < 0) {
      const int r = -errno;
      derr << __func__ << " failed to lock " << p << ": " << cpp_strerror(r)
           << dendl;
      close();
      return r;
    }
  }

  const uint64_t bytes = device_size(fd_buffered, is_block_device);
  block_size = device_block_size(fd_buffered, is_block_device);
  if (bytes < block_size) {
    derr << __func__ << " " << p << " is too small: " << bytes << " bytes"
         << dendl;
    close();
    return -EINVAL;
  }
  size = bytes - bytes % block_size;
  optimal_io_size = 0;

  const std::optional<std::string> rotational_value =
      block_device_sysfs_value(fd_buffered, "queue/rotational");
  rotational = rotational_value && *rotational_value == "1";

  // Only a block device can discard: punching holes into a file would need
  // support from the file system, which is not probed here.
  const std::optional<std::string> discard_granularity =
      block_device_sysfs_value(fd_buffered, "queue/discard_granularity");
  support_discard = discard_granularity && *discard_granularity != "0";

  dout(1) << __func__ << " size " << byte_u_t(size) << " block_size "
          << block_size << " rotational " << (int)rotational << " discard "
          << (int)support_discard << " direct " << (int)(fd_direct >= 0)
          << dendl;
  return 0;
}

int PosixBlockDevice::refresh_size() {
  if (fd_buffered < 0) {
    return -ENODEV;
  }
  const uint64_t bytes = device_size(fd_buffered, is_block_device);
  if (bytes < block_size) {
    return -EINVAL;
  }
  const uint64_t new_size = bytes - bytes % block_size;
  if (new_size != size) {
    dout(1) << __func__ << " size " << byte_u_t(size) << " -> " << byte_u_t(new_size) << dendl;
    size = new_size;
  }
  return 0;
}

void PosixBlockDevice::close() {
  if (fd_buffered >= 0) {
    ::close(fd_buffered);
    fd_buffered = -1;
  }
  if (fd_direct >= 0) {
    ::close(fd_direct);
    fd_direct = -1;
  }
}

ssize_t PosixBlockDevice::write_segment(int fd, const char* data, size_t len,
                                        uint64_t off, int rwf_flags) {
  struct iovec iov;
  iov.iov_base = const_cast<char*>(data);
  iov.iov_len = len;
  return write_all(fd, &iov, 1, off, rwf_flags);
}

int PosixBlockDevice::write(uint64_t off, ceph::buffer::list& bl, bool buffered,
                            int write_hint) {
  const int hints = hints_supported ? hint_to_rwf_flags(write_hint) : 0;
  std::vector<iovec> iov;
  bl.prepare_iov(&iov);
  const int count = static_cast<int>(iov.size());

  if (!buffered && fd_direct >= 0) {
    // Direct I/O needs every segment aligned to the block size, so the
    // segments are written one at a time.
    const uint64_t align = std::max<uint64_t>(block_size, CEPH_PAGE_SIZE);
    uint64_t pos = off;
    for (const auto& segment : iov) {
      if (segment.iov_len == 0) {
        continue;
      }
      struct iovec one = segment;
      // A segment the kernel would refuse for its alignment is written
      // through the buffered descriptor. That says nothing about the
      // device, which keeps serving the segments that are aligned.
      const bool aligned =
          (pos & (align - 1)) == 0 && (segment.iov_len & (align - 1)) == 0 &&
          (reinterpret_cast<uintptr_t>(segment.iov_base) & (align - 1)) == 0;
      int r = -EINVAL;
      if (aligned) {
        r = write_all(fd_direct, &one, 1, pos, hints);
        if (is_request_rejected(r)) {
          // The kernel turned the direct write down. If a write hint was
          // given, the hint is the first thing to do without.
          if (hints != 0) {
            r = write_all(fd_direct, &one, 1, pos, 0);
            hints_supported = r != -EOPNOTSUPP && r != -ENOTSUP;
          }
          if (is_request_rejected(r)) {
            // Without the hint the kernel still refuses: this device cannot
            // do direct I/O after all (for example a file on a file system
            // without O_DIRECT support). Stop offering it, and write
            // through the buffered descriptor instead.
            dout(1) << __func__ << " the kernel rejected a direct write ("
                    << cpp_strerror(r) << "); not using direct I/O on this device"
                    << dendl;
            ::close(fd_direct);
            fd_direct = -1;
          }
        }
      }
      if (!aligned || fd_direct < 0) {
        // This segment, and every one after it once the device has given
        // up on direct I/O.
        r = write_all(fd_buffered, &one, 1, pos, 0);
      }
      if (r < 0) {
        derr << __func__ << " write at " << pos
             << " failed: " << cpp_strerror(r) << dendl;
        return r;
      }
      pos += segment.iov_len;
    }
    return 0;
  }

  int r = write_all(fd_buffered, iov.data(), count, off, hints);
  if (is_request_rejected(r)) {
    // The write life-time hints are optional: write again without them.
    hints_supported = false;
    r = write_all(fd_buffered, iov.data(), count, off, 0);
  }
  if (r < 0) {
    derr << __func__ << " write at " << off << " failed: " << cpp_strerror(r)
         << dendl;
  }
  return r;
}

int PosixBlockDevice::aio_write(uint64_t off, ceph::buffer::list& bl,
                                IOContext* ioc, bool buffered, int write_hint) {
  aio_t aio;
  aio.offset = off;
  aio.buffered = buffered;
  aio.write_hint = write_hint;
  // The record shares the caller's buffers, so they stay alive until the
  // write has been carried out and the record is retired.
  aio.bl = bl;
  {
    std::lock_guard l(ioc->lock);
    ioc->pending_aios.push_back(std::move(aio));
    ioc->num_pending.fetch_add(1, std::memory_order_relaxed);
  }
  return 0;
}

void PosixBlockDevice::submit(IOContext* ioc) {
  std::list<aio_t> pending;
  size_t count = 0;
  {
    std::lock_guard l(ioc->lock);
    pending.splice(pending.end(), ioc->pending_aios);
    count = pending.size();
    ioc->num_pending.fetch_sub(count, std::memory_order_relaxed);
    ioc->num_running.fetch_add(count, std::memory_order_relaxed);
  }
  for (auto& aio : pending) {
    const int r = write(aio.offset, aio.bl, aio.buffered, aio.write_hint);
    aio.rval = r < 0 ? r : static_cast<int>(aio.bl.length());
  }
  {
    std::lock_guard l(ioc->lock);
    // Completed I/Os stay with the context until BlueFS retires them.
    ioc->running_aios.splice(ioc->running_aios.end(), pending);
  }
  for (size_t i = 0; i < count; i++) {
    ioc->try_aio_wake();
  }
}

void PosixBlockDevice::aio_submit(IOContext* ioc) { submit(ioc); }

int PosixBlockDevice::aio_read(uint64_t off, uint64_t len,
                               ceph::buffer::list* pbl, IOContext* /*ioc*/) {
  // The port has no asynchronous read: the data is in the list on return.
  return read(off, len, pbl, nullptr, false);
}

int PosixBlockDevice::read(uint64_t off, uint64_t len, ceph::buffer::list* pbl,
                           IOContext* /*ioc*/, bool buffered) {
  if (!buffered && fd_direct >= 0) {
    // Direct I/O needs the offset, the length and the buffer to be block
    // aligned, and the page size where that is larger than the block size:
    // read an aligned range into an aligned buffer and hand out the part
    // that was asked for.
    const uint64_t align = std::max<uint64_t>(block_size, CEPH_PAGE_SIZE);
    const uint64_t align_off = p2align(off, align);
    const uint64_t align_len = round_up_to(off + len, align) - align_off;
    ceph::buffer::ptr buf(
        ceph::buffer::create_page_aligned(static_cast<unsigned>(align_len)));
    ssize_t r = read_some(fd_direct, align_off, align_len, buf.c_str());
    if (r == -EINVAL) {
      // The kernel will not read this request directly: read through the
      // buffered descriptor instead.
      r = read_some(fd_buffered, align_off, align_len, buf.c_str());
    }
    if (r < 0) {
      derr << __func__ << " read at " << off
           << " failed: " << cpp_strerror(static_cast<int>(r)) << dendl;
      return static_cast<int>(r);
    }
    // Hand out the part that was asked for; a file that ends early
    // gives a shorter list.
    const uint64_t skip = off - align_off;
    const uint64_t available =
        static_cast<uint64_t>(r) > skip ? static_cast<uint64_t>(r) - skip : 0;
    const uint64_t got = std::min<uint64_t>(len, available);
    if (got > 0) {
      pbl->append(buf, skip, got);
    }
    return 0;
  }

  ceph::buffer::ptr buf(static_cast<unsigned>(len));
  const ssize_t bytes = read_some(fd_buffered, off, len, buf.c_str());
  if (bytes < 0) {
    derr << __func__ << " read at " << off
         << " failed: " << cpp_strerror(static_cast<int>(bytes)) << dendl;
    return static_cast<int>(bytes);
  }
  buf.set_length(static_cast<unsigned>(bytes));
  pbl->append(std::move(buf));
  return 0;
}

int PosixBlockDevice::read_random(uint64_t off, uint64_t len, char* buf,
                                  bool buffered) {
  const int fd = (!buffered && fd_direct >= 0) ? fd_direct : fd_buffered;
  ssize_t r = read_some(fd, off, len, buf);
  if (fd == fd_direct && r == -EINVAL) {
    // The kernel will not read this request directly (alignment, or no
    // direct I/O support): read through the buffered descriptor instead.
    r = read_some(fd_buffered, off, len, buf);
  }
  const ssize_t bytes = r;
  if (bytes < 0) {
    derr << __func__ << " read at " << off
         << " failed: " << cpp_strerror(static_cast<int>(bytes)) << dendl;
    return static_cast<int>(bytes);
  }
  if (static_cast<uint64_t>(bytes) != len) {
    derr << __func__ << " short read at " << off << ": got " << bytes << " of "
         << len << dendl;
    return -EIO;
  }
  return 0;
}

int PosixBlockDevice::flush() {
  if (fd_buffered >= 0 && ::fsync(fd_buffered) < 0) {
    const int r = -errno;
    derr << __func__ << " fsync failed: " << cpp_strerror(r) << dendl;
    return r;
  }
  return 0;
}

bool PosixBlockDevice::try_discard(interval_set<uint64_t>& to_release,
                                   bool /*async*/, bool /*force*/) {
  if (!support_discard) {
    return false;
  }
  // The discards are carried out here. Whatever the device does with them,
  // the extents go back through the callback, so that the allocator forgets
  // each extent exactly once.
  for (auto& [start, length] : to_release) {
    uint64_t range[2] = {p2roundup(start, block_size),
                         p2align(length, block_size)};
    if (range[1] == 0) {
      continue;
    }
    if (::ioctl(fd_buffered, BLKDISCARD, range) < 0) {
      dout(1) << __func__ << " BLKDISCARD at " << range[0] << "~" << range[1]
              << " failed: " << cpp_strerror(-errno) << dendl;
    }
  }
  discard_cb(discard_cb_priv, &to_release);
  return true;
}

int PosixBlockDevice::invalidate_cache(uint64_t off, uint64_t len) {
  return ::posix_fadvise(fd_buffered, static_cast<off_t>(off),
                         static_cast<off_t>(len), POSIX_FADV_DONTNEED);
}

int PosixBlockDevice::collect_metadata(
    const std::string& /*prefix*/,
    std::map<std::string, std::string>* /*pm*/) const {
  return 0;
}
