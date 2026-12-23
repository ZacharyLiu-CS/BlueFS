//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).
//
// The block device the BlueFS port runs on: a regular file or a block device
// accessed through POSIX I/O. Reads and writes are synchronous; the "aio"
// interface BlueFS uses for batching writes keeps its shape (the I/Os are
// queued with aio_write() and carried out by aio_submit()), which is what
// lets the rest of BlueFS stay unchanged.

#pragma once

#include <map>
#include <string>

#include "BlockDevice.h"

class PosixBlockDevice : public BlockDevice {
 public:
  PosixBlockDevice(CephContext* cct, aio_callback_t cb, void* cbpriv,
                   aio_callback_t d_cb, void* d_cbpriv, const char* dev_name,
                   const std::string& path);
  ~PosixBlockDevice() override;

  void aio_submit(IOContext* ioc) override;

  int collect_metadata(const std::string& prefix,
                       std::map<std::string, std::string>* pm) const override;

  int read(uint64_t off, uint64_t len, ceph::buffer::list* pbl, IOContext* ioc,
           bool buffered) override;
  int read_random(uint64_t off, uint64_t len, char* buf,
                  bool buffered) override;
  int write(uint64_t off, ceph::buffer::list& bl, bool buffered,
            int write_hint = WRITE_LIFE_NOT_SET) override;

  int aio_read(uint64_t off, uint64_t len, ceph::buffer::list* pbl,
               IOContext* ioc) override;
  int aio_write(uint64_t off, ceph::buffer::list& bl, IOContext* ioc,
                bool buffered, int write_hint = WRITE_LIFE_NOT_SET) override;
  int flush() override;
  bool try_discard(interval_set<uint64_t>& to_release, bool async = true,
                   bool force = false) override;
  // for managing buffered readers/writers
  int invalidate_cache(uint64_t off, uint64_t len) override;

  int open(const std::string& path) override;
  void close() override;

  // Re-reads the size of the device after it has grown.
  int refresh_size() override;

 private:
  // Writes one segment of `bl` at `off`. Returns the number of bytes
  // written or a negative errno.
  ssize_t write_segment(int fd, const char* data, size_t len, uint64_t off,
                        int rwf_flags);
  // Carries out the writes queued in `ioc` and reports them complete.
  void submit(IOContext* ioc);

  // called when discarded extents can be released by the caller
  aio_callback_t discard_cb = nullptr;
  void* discard_cb_priv = nullptr;
  std::string path;
  // file descriptor for buffered I/O
  int fd_buffered = -1;
  // file descriptor for direct I/O; -1 when the device does not support it
  int fd_direct = -1;
  bool is_block_device = false;
  // false once the kernel reported that it does not take write hints
  bool hints_supported = true;
};
