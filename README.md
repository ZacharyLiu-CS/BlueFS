# BlueFS

[BlueFS](https://github.com/ceph/ceph/blob/main/src/os/bluestore/BlueFS.cc)
is the small append-only file system that Ceph's BlueStore keeps its RocksDB
files on. This repository holds a port of it that builds without Ceph, as a
shared and a static library. The port comes from Ceph commit `ada9ec24e70`,
directory `src/os/bluestore`.

BlueFS does not depend on RocksDB. RocksDB keeps a database on it through an
Env, `BlueRocksEnv`, which lives in the RocksDB tree (`env/bluefs_env.{h,cc}`);
see [Using it from RocksDB](#using-it-from-rocksdb).

## Building

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
```

This produces `build/libbluefs.so`, `build/libbluefs.a` and the test binary
`build/bluefs_test`. A C++20 compiler and pthreads are all that is needed;
there is no dependency on Boost or fmt. The options are

| Option | Default | Effect |
| --- | --- | --- |
| `BLUEFS_BUILD_SHARED` | ON | build `libbluefs.so` |
| `BLUEFS_BUILD_STATIC` | ON | build `libbluefs.a` |
| `BLUEFS_BUILD_TESTS` | ON | build `bluefs_test` |

## Using it

The include root is the top of this source tree, and the headers are
included as `bluefs/BlueFS.h`:

```cpp
#include "bluefs/BlueFS.h"

CephContext cct;                        // carries BlueFS's settings
BlueFS fs(&cct);
fs.add_block_device(BlueFS::BDEV_DB, "/path/to/device", false);
uuid_d fsid;
fsid.generate_random();
fs.mkfs(fsid, {BlueFS::BDEV_DB, false, false});   // once; later: fs.mount()
fs.mount();
fs.mkdir("db");
fs.mkdir("db.wal");
```

A device is a regular file or a block device. It stays locked while a BlueFS
has it open, so a second process cannot open it. BlueFS's settings are the
fields of `cct._conf` (`bluefs/compat/common/ceph_context.h`) and carry
Ceph's defaults. Set them before `add_block_device()`: the allocator and the
writers read them when they are created. BlueFS logs to stderr by default;
`cct.set_log_function()` sends its log lines elsewhere.

Files are named by a directory and a file name inside BlueFS, both relative.
They can be appended to and read sequentially or at random offsets; they
cannot be rewritten in place, truncated beyond what has been flushed, or
hard-linked. The metadata of all files is kept in one journal, which BlueFS
replays at mount.

## Using it from RocksDB

The `bluefs_port` branch of `async_rocksdb` builds `BlueRocksEnv` and links
it against this library when it is asked to. Build the library first, then:

```sh
# Make
AUTO_CLEAN=1 WITH_BLUEFS=1 make -j24 bluefs_env_test
TEST_TMPDIR=../tmp-bluefs-test ./bluefs_env_test

# CMake
cmake -S . -B build -DWITH_BLUEFS=ON -DBLUEFS_DIR=../bluefs
cmake --build build -j --target bluefs_env_test
```

| Variable | Default | Meaning |
| --- | --- | --- |
| `WITH_BLUEFS` | 0 | build the Env and link libbluefs |
| `BLUEFS_DIR` | `../bluefs` | the root of this repository; added to the include path |
| `BLUEFS_LIBDIR` | `$(BLUEFS_DIR)/build` | where `libbluefs.so` and `libbluefs.a` are |
| `BLUEFS_LINK` | shared | which of the two to link |

For CMake the names are `WITH_BLUEFS` and `BLUEFS_DIR`. `find_library`
prefers the shared library; set `BLUEFS_LIBRARY` to the path of
`libbluefs.a` to link the static one. When RocksDB links the shared library,
its own shared library records this build directory as a run path, so an
installed copy needs `libbluefs.so` on the loader's path.

Without `WITH_BLUEFS` the RocksDB build is unchanged: it neither compiles the
Env nor links libbluefs. The generated BUCK file has no BlueFS wiring.

A database on BlueFS uses names, not paths: `DB::Open(options, "db", &db)`
with `options.env = &env` and `options.wal_dir = "db.wal"`, with `db` and
`db.wal` created in BlueFS beforehand. `BlueFS` and the `CephContext` must
outlive the Env, and the Env must outlive the database.

`BlueRocksEnv` supports what BlueFS supports. It does not support reopening
a file for writing, random-access writes, truncating a file by name, or hard
links. RocksDB asks for the first two when it truncates the tail of a
recovered write-ahead log and when it appends to an existing MANIFEST; the
Env refuses them with `NotSupported` and RocksDB falls back (the log is not
truncated, and a new MANIFEST is written at every open). Hard links are
needed by link-based SST file ingestion and by `Checkpoint`; there the Env
aborts the process, as Ceph's does.

All file operations are synchronous. The asynchronous read paths of RocksDB
and the Photon read route are not connected to BlueFS.

## Layout

| Path | Content |
| --- | --- |
| `bluefs/BlueFS.{h,cc}`, `bluefs_types.{h,cc}` | BlueFS and the structures it keeps in its metadata log |
| `bluefs/Allocator.{h,cc}`, `AllocatorBase.{h,cc}`, `StupidAllocator.{h,cc}` | The space allocator BlueFS uses for each device |
| `bluefs/compat/` | Stand-ins for the parts of Ceph that BlueFS uses: buffer lists, encoding, logging, configuration, counters, threads, and the block device |
| `test/bluefs_test.cc` | The tests |
| `third_party/gtest-1.8.1/` | Google Test, for the tests only |

`bluefs/compat/` keeps the names and the directory layout of the Ceph files
it stands in for, so that the ported sources need as few changes as possible:

* Copied from Ceph, with only their include paths and the note on their
  origin changed: `include/intarith.h`, `int_types.h`, `page.h`,
  `likely.h`, `scope_guard.h`, `cpp_lib_backport.h`, `ceph_hash.h`,
  `hash.h`, `inline_memory.h`, `utime.h`, and `common/ceph_hash.cc`,
  `page.cc`, `ceph_time.h`, `Clock.h`, `Thread.h`, `container_concepts.h`,
  `convenience.h`.
* Copied and cut down: `include/denc.h` and `encoding.h` (the Boost
  containers are gone), `interval_set.h` (the fmt formatting is gone),
  `utime.cc` (date parsing is gone), `blk/BlockDevice.h` (the parts for
  external and SPDK devices are gone).
* Written for the port, as the rest of `compat/`: chief among them
  `include/buffer.h` and `common/buffer.cc` (Ceph's buffer list, reduced to
  what BlueFS and the encoding need), `common/dout.h` (the logging macros),
  `common/ceph_context.{h,cc}` (the settings), `common/perf_counters.{h,cc}`,
  `common/Formatter.h` and `JSONFormatter.cc`, `crc32c.{h,cc}`,
  `include/intrusive_list.h`, `dynamic_bitset.h`, `string_utils.h`,
  `container_ios.h`, and `blk/PosixBlockDevice.{h,cc}`, the block device.

The first two commits of this repository are the unmodified Ceph files and
the port, so `git diff <first commit> <second commit>` shows what the port
changed.

## What differs from Ceph

**Block device.** Ceph's `KernelDevice` is replaced by `PosixBlockDevice`,
which serves a regular file or a block device through POSIX I/O.

* Reads and writes are synchronous. The interface BlueFS uses to batch its
  writes (`aio_write` and `aio_submit`) is kept, and the writes are carried
  out by `aio_submit`. Ceph's device completes them from a separate AIO
  thread.
* Unbuffered I/O uses `O_DIRECT` when the kernel accepts it for the device
  and falls back to buffered I/O when it does not.
* Discard is issued only for block devices that advertise support for it.
* There is no support for SPDK devices, for BlueStore's device labels, or
  for the device metadata and alerts BlueStore collects.

**Allocator.** Only Ceph's "stupid" allocator is ported, and
`bluefs_allocator` defaults to it; Ceph's default is "hybrid".

**Logging.** There is no admin socket. The hooks that register BlueFS's
admin commands are compiled but never registered.

**Other replacements.** Boost is not needed: the three Boost uses of the
Ceph sources (the intrusive list of dirty files, the dynamic bitset of the
allocation check, `ends_with`) have equivalents in `compat/include/`, and
the `fmt` calls are stream output now.

The port has no process-wide configuration. The two settings that Ceph's
BlueFS reads from it, the buffer size of a `FileWriter` and
`bluefs_debug_force_slow`, are read from the configuration of the BlueFS
instance instead.

`ceph_assert` keeps checking in release builds, as it does in Ceph.

**Formatting.** The Ceph-derived sources keep Ceph's formatting, so that
they can be compared with Ceph. Each of them starts with a note on its
origin and carries pragmas that keep it warning-free under RocksDB's
warning flags. The files written for the port follow RocksDB's format.

## Not ported

BlueStore itself is not here: nothing mounts a BlueStore volume, reads its
labels, or shares an allocator with it. Neither is Ceph's offline tool
(`ceph-bluestore-tool`) or `ceph-volume`: their BlueFS commands are built
on BlueStore's labels, metadata and admin socket. What those commands call
is here, as methods of `BlueFS`: `super_dump()`, `log_dump()`, `fsck()`,
`dump_block_extents()`, `dump_perf_counters()`, `readdir()`, `stat()`,
`expand_device()`, `prepare_new_device()`, `device_migrate_to_new()`,
`device_migrate_to_existing()` and `revert_wal_to_plain()`. There is no
command-line tool in this repository yet.

There is no repair. As in Ceph, `fsck()` returns 0: the checks are the ones
mount performs (the superblock's and the journal's checksums, the
consistency of the allocation records, and the layout), and a superblock or
journal that fails its checksum cannot be recovered.

The code for several of BlueFS's features is compiled but has no test here:
the WAL envelope mode, moving files between devices, the spillover cleaner
thread, and layouts with separate WAL, DB and slow devices.

## Tests

```sh
./build/bluefs_test
```

The tests cover the buffer list and the encoding, and BlueFS on a
file-backed device: writing and reading, renames, locks, a device in use,
unmounting and mounting again, replaying the journal after a crash, journal
compaction, and unbuffered I/O. They create their files in
`tmp-bluefs-test-*` directories under the directory the binary is started
in, or under `BLUEFS_TEST_TMPDIR` when that is set, and remove them
afterwards.

## License

The files under `bluefs/` derive from Ceph and are licensed under LGPL
version 2.1 or, at your option, version 3; the license texts are in
`bluefs/COPYING-LGPL2.1` and `bluefs/COPYING-LGPL3`. The files written for
the port carry RocksDB's dual license (GPL version 2 or Apache 2.0) instead,
and Google Test is under the BSD 3-Clause license.

RocksDB on its own can be redistributed under either GPL version 2 or the
Apache License. Code linked with this library cannot be redistributed under
the Apache License alone; whether and how to redistribute it is a licensing
decision to make before shipping it.
