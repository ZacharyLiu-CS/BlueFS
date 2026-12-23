//  Copyright (c) Meta Platforms, Inc. and affiliates.
//  This source code is licensed under both the GPLv2 (found in the
//  COPYING file in the root directory) and Apache 2.0 License
//  (found in the LICENSE.Apache file in the root directory).
//
// bluefs-tool: the commands that Ceph's ceph-bluestore-tool and its admin
// socket offer for BlueFS, run on a BlueFS volume of this module.
//
// The commands are named as in Ceph. What is not here is what belongs to
// BlueStore rather than to BlueFS: the device labels (show-label,
// set-label-key, create-bdev-labels), BlueStore's own fsck, repair and
// quick-fix, and the tools built on them (ceph-kvstore-tool, ceph-volume).
//
// Two things differ from Ceph's tool, because this module has no device
// labels and no admin socket:
//
// - The devices are named by their role: --dev is the main device, --db-dev
//   a dedicated DB device, --wal-dev a dedicated WAL device. In Ceph the
//   roles are read from the labels.
// - The admin socket commands are commands of this tool. They run on a
//   mounted volume and exit, so a command that only changes the state of a
//   running BlueFS (bluefs debug_inject_read_zeros) has no counterpart.
//
// A device is locked while a BlueFS has it open, so the tool refuses to
// touch a volume that is in use. The commands that only read mount the
// volume and unmount it without compacting its journal, so they do not
// write to it.
//
// Four commands are not Ceph's. `mkfs`, `ls` and `stat` have no counterpart
// in ceph-bluestore-tool. `fsck` does more than BlueFS's own `fsck()`, which
// is a stub that leaves the checks to a mount: it reads the superblock and
// walks the journal itself, so that it verifies the CRC of every transaction
// and reports extents that overlap and files that no directory links, also
// in a volume that a mount would refuse or would silently cut short.
//
// A device that a volume no longer uses keeps its old superblock and data.
// Nothing marks it as replaced, so opening the volume with the old set of
// devices can succeed against that stale state. A volume has to be opened
// with the devices it was last written with.

#include "tools/bluefs_tool.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "bluefs/Allocator.h"
#include "bluefs/AllocatorBase.h"
#include "bluefs/BlueFS.h"
#include "bluefs/bluefs_types.h"
#include "bluefs/compat/common/errno.h"
#include "bluefs/compat/common/types.h"
#include "bluefs/compat/include/buffer.h"
#include "bluefs/compat/include/interval_set.h"
#include "bluefs/compat/include/intarith.h"
#include "bluefs/compat/include/stringify.h"
#include "bluefs/compat/os/bluestore/bluestore_common.h"

namespace bluefs_tool {
namespace {

// A malformed command line.
struct UsageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// The decoding functions of the types of the journal.
using ceph::decode;

const char kUsage[] =
    R"(usage: bluefs-tool [options] <command>

Devices (required by every command):
  --dev <path>          the main device
  --db-dev <path>       a dedicated DB device, if the volume has one
  --wal-dev <path>      a dedicated WAL device, if the volume has one

Making a volume:
  mkfs                              format a new volume on the devices; a device
                                     that does not exist or is empty is created
                                     with --size. --force replaces a volume

Reading a volume:
  ls [<dir>]                        list the files: size, mtime, use per device
  stat [<dir>/<name>]               the space in use on each device, or what
                                     one file uses and where
  bluefs-super-dump                 print the superblock
  bluefs-log-dump                   print the journal, one transaction per line
  bluefs-files                      print the files as JSON
  bluefs-stats                      print the extents in use and the volume selector
  bluefs-stats-reset                reset the volume selector's history
  bluefs-device-info                print each device's size and use as JSON
  bluefs-spillover-cleaner-stats    print the spillover cleaner's statistics as JSON
  bluefs-bdev-sizes                 print the extents in use on each device
  free-dump                         print an allocator's free extents as JSON
  free-score                        print an allocator's fragmentation score as JSON
  free-fragmentation                print an allocator's fragmentation as JSON
  free-fragmentation-histogram      print an allocator's free extents by size as JSON
  fsck                              check the superblock and every transaction's
                                     CRC, and look for extents that overlap and
                                     for files that no directory links

Copying files:
  bluefs-export --out-dir <dir> [<dir>/<name>...]
                                     copy the files to a directory: all of them,
                                     or the ones named, which may also be given
                                     as <name> alone
  bluefs-import --input-file <file> --dest-file <dir/name>
                                     write a file into the volume

Changing the devices:
  bluefs-bdev-expand                 mount the volume and print the size of each
                                     device
  bluefs-bdev-new-db --dev-target <path> [--size <bytes>]
  bluefs-bdev-new-wal --dev-target <path> [--size <bytes>]
  bluefs-bdev-migrate --devs-source <path>... --dev-target <path>
  revert-wal-to-plain                rewrite the files in db.wal that use the
                                     envelope format as plain files

Other options:
  --allocator <name>     the allocator of free-dump and the other free-*
                         commands: bluefs-db or bluefs-wal. May be repeated;
                         the default is every allocator the volume has.
  --size <bytes>         the size of a device to add, in bytes or with a K, M,
                         G or T suffix. Needed when the device does not exist
                         yet or is an empty file.
  --force                let mkfs replace a volume that is already there
  --<setting> <value>    a BlueFS setting, by its Ceph name, for example
                         --bluefs_replay_recovery=true. See
                         bluefs/compat/common/ceph_context.h.
  --debug                log everything BlueFS logs
  --help                 print this text
)";

// ---------------------------------------------------------------------------
// Settings

// The settings a command line may give, with their types.
#define BLUEFS_SETTINGS(X)          \
  X(int, debug_logger)              \
  X(int, debug_bluestore)           \
  X(int, debug_bluefs)              \
  X(int, debug_bdev)                \
  X(int, debug_allocator)           \
  X(std::string, bluefs_allocator)  \
  X(uint64_t, bluefs_alloc_size)    \
  X(bool, bluefs_buffered_io)       \
  X(bool, bluefs_check_for_zeros)   \
  X(bool, bluefs_check_volume_selector_often) \
  X(bool, bluefs_check_volume_selector_on_mount) \
  X(bool, bluefs_compact_log_sync)  \
  X(bool, bluefs_debug_force_slow)  \
  X(double, bluefs_failed_shared_alloc_cooldown) \
  X(double, bluefs_log_compact_min_ratio) \
  X(uint64_t, bluefs_log_compact_min_size) \
  X(bool, bluefs_log_replay_check_allocations) \
  X(uint64_t, bluefs_max_log_runway) \
  X(uint64_t, bluefs_max_prefetch)  \
  X(uint64_t, bluefs_min_flush_size) \
  X(uint64_t, bluefs_min_log_runway) \
  X(bool, bluefs_replay_recovery)   \
  X(bool, bluefs_replay_recovery_disable_compact) \
  X(uint64_t, bluefs_shared_alloc_size) \
  X(bool, bluefs_spillover_cleaner) \
  X(double, bluefs_spillover_cleaner_work_ratio) \
  X(unsigned, bluefs_spillover_idle_time) \
  X(bool, bluefs_sync_write)        \
  X(bool, bluefs_wal_envelope_mode) \
  X(int, bluestore_debug_small_allocations) \
  X(uint64_t, bluestore_volume_selection_reserved) \
  X(double, bluestore_volume_selection_reserved_factor)

template <typename T>
T parse_value(const std::string& name, const std::string& value) {
  try {
    if constexpr (std::is_same_v<T, std::string>) {
      return value;
    } else if constexpr (std::is_same_v<T, bool>) {
      if (value == "true" || value == "1") {
        return true;
      }
      if (value == "false" || value == "0") {
        return false;
      }
    } else if constexpr (std::is_same_v<T, double>) {
      size_t used = 0;
      const double parsed = std::stod(value, &used);
      if (used == value.size()) {
        return parsed;
      }
    } else if (!value.empty() && value[0] >= '0' && value[0] <= '9') {
      size_t used = 0;
      const unsigned long long parsed = std::stoull(value, &used);
      if (used == value.size()) {
        return static_cast<T>(parsed);
      }
    }
  } catch (const std::exception&) {
    // fall through to the error below
  }
  throw UsageError("invalid value '" + value + "' for " + name);
}

// A size in bytes, with an optional binary suffix: K, M, G or T.
uint64_t parse_size(const std::string& value) {
  size_t digits = 0;
  uint64_t size = 0;
  try {
    size = std::stoull(value, &digits);
  } catch (const std::exception&) {
    digits = 0;
  }
  uint64_t unit = 1;
  if (digits > 0 && digits < value.size()) {
    switch (value[digits]) {
      case 'K':
      case 'k':
        unit = 1ull << 10;
        break;
      case 'M':
      case 'm':
        unit = 1ull << 20;
        break;
      case 'G':
      case 'g':
        unit = 1ull << 30;
        break;
      case 'T':
      case 't':
        unit = 1ull << 40;
        break;
      default:
        digits = 0;
    }
    if (digits > 0 && digits + 1 != value.size()) {
      digits = 0;
    }
  }
  if (digits == 0) {
    throw UsageError("invalid value '" + value + "' for size");
  }
  return size * unit;
}

// Whether `name` is a setting.
bool is_setting(const std::string& name) {
#define BLUEFS_IS_SETTING(type, field) \
  if (name == #field) {                \
    return true;                       \
  }
  BLUEFS_SETTINGS(BLUEFS_IS_SETTING)
#undef BLUEFS_IS_SETTING
  return false;
}

void apply_setting(md_config_t& conf, const std::string& name, const std::string& value) {
#define BLUEFS_APPLY_SETTING(type, field) \
  if (name == #field) {                   \
    conf.field = parse_value<type>(name, value); \
    return;                               \
  }
  BLUEFS_SETTINGS(BLUEFS_APPLY_SETTING)
#undef BLUEFS_APPLY_SETTING
  throw UsageError("unknown setting " + name);
}

// ---------------------------------------------------------------------------
// Command line

struct Options {
  std::string main_dev;
  std::string db_dev;
  std::string wal_dev;
  std::vector<std::pair<std::string, std::string>> settings;
  bool debug = false;
  bool help = false;
  bool force = false;
  std::string command;
  // What follows the command, for the commands that take arguments.
  std::vector<std::string> args;
  std::string out_dir;
  std::string input_file;
  std::string dest_file;
  std::string dev_target;
  std::vector<std::string> devs_source;
  std::vector<std::string> allocators;
  uint64_t size = 0;
  bool has_size = false;
};

Options parse(int argc, const char* const* argv) {
  Options o;
  for (int i = 1; i < argc; i++) {
    const std::string arg = argv[i];
    if (arg.size() < 2 || arg.compare(0, 2, "--") != 0) {
      if (o.command.empty()) {
        o.command = arg;
      } else {
        o.args.push_back(arg);
      }
      continue;
    }
    std::string name = arg.substr(2);
    std::string value;
    bool has_value = false;
    if (const size_t eq = name.find('='); eq != std::string::npos) {
      value = name.substr(eq + 1);
      name = name.substr(0, eq);
      has_value = true;
    }
    if (name == "help") {
      o.help = true;
      continue;
    }
    if (name == "debug" && !has_value) {
      o.debug = true;
      continue;
    }
    if (name == "force" && !has_value) {
      o.force = true;
      continue;
    }
    if (!has_value) {
      if (i + 1 >= argc) {
        throw UsageError("option --" + name + " needs a value");
      }
      value = argv[++i];
    }
    if (name == "dev") {
      o.main_dev = value;
    } else if (name == "db-dev") {
      o.db_dev = value;
    } else if (name == "wal-dev") {
      o.wal_dev = value;
    } else if (name == "out-dir") {
      o.out_dir = value;
    } else if (name == "input-file") {
      o.input_file = value;
    } else if (name == "dest-file") {
      o.dest_file = value;
    } else if (name == "dev-target") {
      o.dev_target = value;
    } else if (name == "devs-source") {
      o.devs_source.push_back(value);
    } else if (name == "allocator") {
      o.allocators.push_back(value);
    } else if (name == "size") {
      o.size = parse_size(value);
      o.has_size = true;
    } else if (is_setting(name)) {
      o.settings.emplace_back(name, value);
    } else {
      throw UsageError("unknown option --" + name);
    }
  }
  return o;
}

// ---------------------------------------------------------------------------
// A BlueFS with the command line's devices

// The layout the mounted volume has, from the devices it was given.
bluefs_layout_t current_layout(const BlueFS& fs);

class Session {
 public:
  // `avoid_compact` makes the unmount leave the journal as it is, so that a
  // command that only reads does not write to the volume.
  Session(const Options& options, bool avoid_compact)
      : fs_(&cct_), options_(options), avoid_compact_(avoid_compact) {
    if (options_.main_dev.empty()) {
      throw UsageError("no device: give --dev");
    }
    for (const auto& [name, value] : options_.settings) {
      apply_setting(cct_._conf, name, value);
    }
    if (options_.debug) {
      cct_._conf.debug_logger = 20;
      cct_._conf.debug_bluefs = 20;
      cct_._conf.debug_bdev = 20;
    }
  }

  ~Session() {
    if (mounted_) {
      fs_.umount(avoid_compact_);
    }
  }

  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  BlueFS& fs() { return fs_; }
  CephContext& cct() { return cct_; }

  // Adds the devices. Returns 0 or a negative errno.
  int add_devices() {
    // The main device is the slow device when the volume has a dedicated
    // DB device, and the DB device otherwise.
    const unsigned main_id = options_.db_dev.empty() ? BlueFS::BDEV_DB : BlueFS::BDEV_SLOW;
    int r = fs_.add_block_device(main_id, options_.main_dev, false);
    if (r < 0) {
      return r;
    }
    if (!options_.db_dev.empty()) {
      r = fs_.add_block_device(BlueFS::BDEV_DB, options_.db_dev, false);
      if (r < 0) {
        return r;
      }
    }
    if (!options_.wal_dev.empty()) {
      r = fs_.add_block_device(BlueFS::BDEV_WAL, options_.wal_dev, false);
      if (r < 0) {
        return r;
      }
    }
    return 0;
  }

  // Adds the devices and mounts the volume. Returns 0 or a negative errno.
  int mount() {
    const int r = add_devices();
    return r < 0 ? r : mount_added();
  }

  // Unmounts and mounts again, so that a device added since the mount is
  // set up. Returns 0 or a negative errno.
  int remount() {
    fs_.umount(false);
    mounted_ = false;
    return mount_added();
  }

  // Checks the devices against the layout the volume's superblock records.
  int verify_layout() { return fs_.maybe_verify_layout(current_layout(fs_)); }

 private:
  // Mounts the volume whose devices are added.
  int mount_added() {
    const int r = fs_.mount();
    if (r < 0) {
      return r;
    }
    mounted_ = true;
    return verify_layout();
  }

  // The context comes first: the file system uses it until it is destroyed.
  CephContext cct_;
  BlueFS fs_;
  const Options& options_;
  const bool avoid_compact_;
  bool mounted_ = false;
};

bluefs_layout_t current_layout(const BlueFS& fs) {
  bluefs_layout_t layout;
  layout.dedicated_db = fs.get_block_device(BlueFS::BDEV_SLOW) != nullptr;
  layout.shared_bdev = layout.dedicated_db ? BlueFS::BDEV_SLOW : BlueFS::BDEV_DB;
  layout.dedicated_wal = fs.get_block_device(BlueFS::BDEV_WAL) != nullptr;
  return layout;
}

const char* const kDeviceNames[] = {"wal", "db", "slow"};

// The name of a device in listings.
std::string device_name(unsigned id) {
  return id < sizeof(kDeviceNames) / sizeof(*kDeviceNames) ? kDeviceNames[id]
                                                           : "dev-" + std::to_string(id);
}

// The ids of the devices the command line names, by path.
std::map<std::string, unsigned> current_devices(const Options& o) {
  std::map<std::string, unsigned> devices;
  devices[o.main_dev] = o.db_dev.empty() ? BlueFS::BDEV_DB : BlueFS::BDEV_SLOW;
  if (!o.db_dev.empty()) {
    devices[o.db_dev] = BlueFS::BDEV_DB;
  }
  if (!o.wal_dev.empty()) {
    devices[o.wal_dev] = BlueFS::BDEV_WAL;
  }
  return devices;
}

// Makes sure the device at `path` exists: a file that does not exist, or is
// empty, is created with `size` bytes. Returns 0 or a negative errno.
int prepare_device(const std::string& path, uint64_t size, bool has_size) {
  struct stat st;
  if (::stat(path.c_str(), &st) == 0) {
    if (S_ISBLK(st.st_mode) || (S_ISREG(st.st_mode) && st.st_size > 0)) {
      return 0;
    }
    if (!S_ISREG(st.st_mode)) {
      return -EINVAL;
    }
    if (!has_size) {
      throw UsageError(path + " is empty: give --size");
    }
  } else if (!has_size) {
    throw UsageError(path + " does not exist: give --size to create it");
  }
  const int fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
  if (fd < 0) {
    return -errno;
  }
  const int r = ::ftruncate(fd, static_cast<off_t>(size));
  ::close(fd);
  return r < 0 ? -errno : 0;
}

int prepare_target(const Options& o) {
  if (o.dev_target.empty()) {
    throw UsageError("no target device: give --dev-target");
  }
  return prepare_device(o.dev_target, o.size, o.has_size);
}

// The layout of the devices the command line names.
bluefs_layout_t given_layout(const Options& o) {
  bluefs_layout_t layout;
  layout.dedicated_db = !o.db_dev.empty();
  layout.shared_bdev = layout.dedicated_db ? BlueFS::BDEV_SLOW : BlueFS::BDEV_DB;
  layout.dedicated_wal = !o.wal_dev.empty();
  return layout;
}

// ---------------------------------------------------------------------------
// Reading a volume without mounting it

// Where BlueFS keeps its superblock: the second 4K block of the DB device,
// which is what BlueFS::get_super_offset() and get_super_length() return.
constexpr uint64_t kSuperOffset = 4096;
constexpr uint64_t kSuperLength = 4096;

// Reads the superblock from the DB device and verifies its CRC. Returns 0, or
// -ENODATA when the device does not hold a BlueFS superblock, or -EIO when
// the superblock is damaged.
int read_super(BlueFS& fs, bluefs_super_t* super) {
  BlockDevice* db = fs.get_block_device(BlueFS::BDEV_DB);
  if (db == nullptr) {
    return -ENODEV;
  }
  ceph::bufferlist bl;
  const int r = db->read(kSuperOffset, kSuperLength, &bl, nullptr, false);
  if (r < 0) {
    return r;
  }
  try {
    auto p = bl.cbegin();
    decode(*super, p);
    ceph::bufferlist encoded;
    encoded.substr_of(bl, 0, p.get_off());
    uint32_t expected_crc = 0;
    decode(expected_crc, p);
    if (encoded.crc32c(-1) != expected_crc) {
      return -EIO;
    }
  } catch (const ceph::buffer::error&) {
    return -ENODATA;
  }
  return 0;
}

// Reads `len` bytes at offset `off` of a file with the given extents, through
// the devices of `fs`. Returns the number of bytes read, which is short only
// at the end of the extents, or a negative errno.
int64_t read_extents(BlueFS& fs, const std::vector<bluefs_extent_t>& extents,
                     uint64_t off, uint64_t len, ceph::bufferlist* bl) {
  uint64_t logical = 0;
  uint64_t done = 0;
  for (const bluefs_extent_t& e : extents) {
    if (done >= len) {
      break;
    }
    const uint64_t end = logical + e.length;
    if (off + done < end) {
      BlockDevice* bdev = fs.get_block_device(e.bdev);
      if (bdev == nullptr) {
        return -ENODEV;
      }
      const uint64_t skip = off + done - logical;
      const uint64_t n = std::min<uint64_t>(e.length - skip, len - done);
      ceph::bufferlist part;
      const int r = bdev->read(e.offset + skip, n, &part, nullptr, true);
      if (r < 0) {
        return r;
      }
      if (part.length() != n) {
        break;
      }
      bl->append(part);
      done += n;
    }
    logical = end;
  }
  return static_cast<int64_t>(done);
}

// ---------------------------------------------------------------------------
// Files

// An extent as "db:0x1000~0x2000".
std::string format_extent(const bluefs_extent_t& e) {
  std::ostringstream ss;
  ss << device_name(e.bdev) << ":0x" << std::hex << e.offset << "~" << std::dec << e.length;
  return ss.str();
}

// The bytes of a file on each device.
std::vector<uint64_t> device_bytes(const bluefs_fnode_t& fnode) {
  std::vector<uint64_t> sizes(BlueFS::MAX_BDEV, 0);
  for (const auto& extent : fnode.extents) {
    sizes[extent.bdev] += extent.length;
  }
  return sizes;
}

// Calls `visit` with every file of the volume, or of the directories `dirs`
// names when it is not empty. Returns 0 or a negative errno.
template <typename Visitor>
int for_each_file(BlueFS& fs, const std::vector<std::string>& dirs, Visitor&& visit) {
  std::vector<std::string> all;
  int r = 0;
  if (dirs.empty()) {
    r = fs.readdir("", &all);
    if (r < 0) {
      return r;
    }
  } else {
    all = dirs;
  }
  for (const std::string& dir : all) {
    if (dir == "." || dir == "..") {
      continue;
    }
    std::vector<std::string> names;
    r = fs.readdir(dir, &names);
    if (r < 0) {
      return r;
    }
    for (const std::string& name : names) {
      if (name == "." || name == "..") {
        continue;
      }
      BlueFS::FileReader* reader = nullptr;
      r = fs.open_for_read(dir, name, &reader, false);
      if (r < 0) {
        return r;
      }
      visit(dir, name, reader->file->fnode);
      delete reader;
    }
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Making a volume

int cmd_mkfs(const Options& o, std::ostream& out) {
  Session s(o, false);
  BlueFS& fs = s.fs();
  for (const std::string* path : {&o.main_dev, &o.db_dev, &o.wal_dev}) {
    if (!path->empty()) {
      const int r = prepare_device(*path, o.size, o.has_size);
      if (r < 0) {
        return r;
      }
    }
  }
  int r = s.add_devices();
  if (r < 0) {
    return r;
  }

  // Formatting replaces whatever is on the devices.
  bluefs_super_t super;
  r = read_super(fs, &super);
  if ((r == 0 || r == -EIO) && !o.force) {
    throw UsageError(std::string("the db device already holds ") +
                     (r == 0 ? "a BlueFS volume, uuid " + stringify(super.uuid)
                             : std::string("a damaged BlueFS superblock")) +
                     ": give --force to replace it");
  }

  // The journal is written to the WAL device when the volume has one, and to
  // the DB device otherwise, and takes the log runway out of that device.
  const unsigned log_dev = o.wal_dev.empty() ? BlueFS::BDEV_DB : BlueFS::BDEV_WAL;
  const uint64_t reserved =
      log_dev == BlueFS::BDEV_DB ? SUPER_RESERVED : BDEV_LABEL_BLOCK_SIZE;
  const uint64_t needed =
      p2roundup(s.cct()._conf.bluefs_max_log_runway + reserved, s.cct()._conf.bluefs_alloc_size);
  const uint64_t have = fs.get_block_device_size(log_dev);
  if (have < needed) {
    out << "the " << device_name(log_dev) << " device has " << have
        << " bytes; the journal needs " << needed << std::endl;
    return -ENOSPC;
  }

  uuid_d fsid;
  fsid.generate_random();
  r = fs.mkfs(fsid, given_layout(o));
  if (r < 0) {
    return r;
  }
  out << "created volume " << fsid << " on " << o.main_dev;
  if (!o.db_dev.empty()) {
    out << ", db " << o.db_dev;
  }
  if (!o.wal_dev.empty()) {
    out << ", wal " << o.wal_dev;
  }
  out << std::endl;
  return 0;
}

// ---------------------------------------------------------------------------
// Listing files and space

int cmd_ls(const Options& o, std::ostream& out) {
  if (o.args.size() > 1) {
    throw UsageError("ls takes at most one directory");
  }
  Session s(o, true);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  uint64_t files = 0;
  uint64_t bytes = 0;
  r = for_each_file(s.fs(), o.args,
                    [&](const std::string& dir, const std::string& name,
                        const bluefs_fnode_t& fnode) {
                      out << dir << "/" << name << "\t" << fnode.size << "\t" << fnode.mtime
                          << "\t";
                      const std::vector<uint64_t> sizes = device_bytes(fnode);
                      bool first = true;
                      for (size_t i = 0; i < sizes.size(); i++) {
                        if (sizes[i] > 0) {
                          out << (first ? "" : " ") << device_name(i) << ":" << sizes[i];
                          first = false;
                        }
                      }
                      out << std::endl;
                      ++files;
                      bytes += fnode.size;
                    });
  if (r < 0) {
    return r;
  }
  out << files << " files, " << bytes << " bytes" << std::endl;
  return 0;
}

// The name of a file encoding.
const char* encoding_name(uint8_t encoding) {
  switch (encoding) {
    case bluefs_node_encoding::PLAIN:
      return "plain";
    case bluefs_node_encoding::ENVELOPE:
      return "envelope";
    case bluefs_node_encoding::ENVELOPE_FIN:
      return "envelope, closed";
    default:
      return "unknown";
  }
}

int cmd_stat(const Options& o, std::ostream& out) {
  if (o.args.size() > 1) {
    throw UsageError("stat takes at most one file");
  }
  Session s(o, true);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  if (o.args.empty()) {
    for (unsigned id = 0; id < BlueFS::MAX_BDEV; id++) {
      if (fs.get_block_device(id) == nullptr) {
        continue;
      }
      out << device_name(id) << ": size " << fs.get_block_device_size(id) << ", used "
          << fs.get_used(id) << ", free " << fs.get_free(id) << std::endl;
    }
    out << "journal: " << fs.get_perf_counters()->get(l_bluefs_log_bytes) << " bytes"
        << std::endl;
    uint64_t files = 0;
    uint64_t bytes = 0;
    r = for_each_file(fs, {},
                      [&](const std::string&, const std::string&, const bluefs_fnode_t& fnode) {
                        ++files;
                        bytes += fnode.size;
                      });
    if (r < 0) {
      return r;
    }
    out << "files: " << files << ", " << bytes << " bytes" << std::endl;
    return 0;
  }

  const std::string& path = o.args[0];
  const size_t slash = path.rfind('/');
  if (slash == std::string::npos || slash + 1 == path.size()) {
    throw UsageError("stat takes <dir>/<name>, for example db/CURRENT");
  }
  BlueFS::FileReader* reader = nullptr;
  r = fs.open_for_read(path.substr(0, slash), path.substr(slash + 1), &reader, false);
  if (r < 0) {
    return r;
  }
  const bluefs_fnode_t& fnode = reader->file->fnode;
  out << path << ": ino " << fnode.ino << ", size " << fnode.size << ", mtime " << fnode.mtime
      << ", allocated " << fnode.get_allocated() << ", encoding "
      << encoding_name(fnode.encoding);
  if (fnode.encoding != bluefs_node_encoding::PLAIN) {
    // The size of an envelope file is its payload and the headers around it.
    out << ", content " << fnode.content_size << " bytes";
  }
  out << std::endl;
  for (const auto& e : fnode.extents) {
    out << "  " << format_extent(e) << " (" << e.length << " bytes)" << std::endl;
  }
  delete reader;
  return 0;
}

// ---------------------------------------------------------------------------
// Reading a volume

// Returns -ENODEV when the volume was written with a dedicated device that
// the command line does not give. BlueFS assumes that every device of a
// volume is attached, and a command that reads a volume without mounting it
// would read the journal through a null pointer.
int missing_device(const Options& o, BlueFS& fs) {
  bluefs_super_t super;
  if (read_super(fs, &super) != 0 || !super.memorized_layout) {
    // Nothing to check against; the command reports what is wrong with the
    // superblock.
    return 0;
  }
  const bluefs_layout_t given = given_layout(o);
  const bluefs_layout_t& recorded = *super.memorized_layout;
  if ((recorded.dedicated_db && !given.dedicated_db) ||
      (recorded.dedicated_wal && !given.dedicated_wal)) {
    return -ENODEV;
  }
  return 0;
}

int cmd_super_dump(const Options& o, std::ostream&) {
  // Neither command mounts the volume: they read the superblock and the
  // journal from the devices.
  Session s(o, true);
  const int r = s.add_devices();
  return r < 0 ? r : s.fs().super_dump();
}

int cmd_log_dump(const Options& o, std::ostream&) {
  Session s(o, true);
  int r = s.add_devices();
  if (r == 0) {
    r = missing_device(o, s.fs());
  }
  return r < 0 ? r : s.fs().log_dump();
}

int cmd_files(const Options& o, std::ostream& out) {
  Session s(o, true);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  const std::unique_ptr<ceph::Formatter> f = ceph::Formatter::create("json");
  f->open_array_section("files");
  std::vector<std::string> dirs;
  r = fs.readdir("", &dirs);
  if (r < 0) {
    return r;
  }
  for (const std::string& dir : dirs) {
    if (dir == "." || dir == "..") {
      continue;
    }
    std::vector<std::string> names;
    r = fs.readdir(dir, &names);
    if (r < 0) {
      return r;
    }
    for (const std::string& name : names) {
      if (name == "." || name == "..") {
        continue;
      }
      BlueFS::FileReader* reader = nullptr;
      r = fs.open_for_read(dir, name, &reader, false);
      if (r < 0) {
        return r;
      }
      const bluefs_fnode_t& fnode = reader->file->fnode;
      f->open_object_section("file");
      f->dump_int("ino", fnode.ino);
      f->dump_string("name", dir + "/" + name);
      const std::vector<uint64_t> sizes = device_bytes(fnode);
      for (size_t i = 0; i < sizes.size(); i++) {
        if (sizes[i] > 0) {
          f->dump_int(device_name(i), sizes[i]);
        }
      }
      f->dump_int("size", fnode.size);
      std::ostringstream mtime;
      mtime << fnode.mtime;
      f->dump_string("mtime", mtime.str());
      f->close_section();
      delete reader;
    }
  }
  f->close_section();
  f->flush(out);
  return 0;
}

int cmd_stats(const Options& o, std::ostream& out) {
  Session s(o, true);
  const int r = s.mount();
  if (r < 0) {
    return r;
  }
  std::ostringstream ss;
  s.fs().dump_block_extents(ss);
  s.fs().dump_volume_selector(ss);
  out << ss.str();
  return 0;
}

int cmd_stats_reset(const Options& o, std::ostream& out) {
  Session s(o, true);
  const int r = s.mount();
  if (r < 0) {
    return r;
  }
  std::ostringstream ss;
  s.fs().reset_volume_selector(ss);
  out << ss.str();
  return 0;
}

int cmd_device_info(const Options& o, std::ostream& out) {
  Session s(o, true);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  const std::unique_ptr<ceph::Formatter> f = ceph::Formatter::create("json");
  f->open_object_section("bluefs_device_info");
  for (unsigned dev = BlueFS::BDEV_WAL; dev <= BlueFS::BDEV_SLOW; dev++) {
    if (fs.get_block_device(dev) == nullptr) {
      continue;
    }
    f->open_object_section("dev");
    f->dump_string("device", device_name(dev));
    f->dump_int("total", fs.get_block_device_size(dev));
    f->dump_int("free", fs.get_free(dev));
    f->dump_int("bluefs_used", fs.get_used(dev));
    f->close_section();
  }
  f->close_section();
  f->flush(out);
  return 0;
}

int cmd_spillover_cleaner_stats(const Options& o, std::ostream& out) {
  Session s(o, true);
  const int r = s.mount();
  if (r < 0) {
    return r;
  }
  const std::unique_ptr<ceph::Formatter> f = ceph::Formatter::create("json");
  s.fs().dump_spillover_cleaner_stats(f.get());
  f->flush(out);
  return 0;
}

int cmd_bdev_sizes(const Options& o, std::ostream& out) {
  Session s(o, true);
  const int r = s.mount();
  if (r < 0) {
    return r;
  }
  s.fs().dump_block_extents(out);
  return 0;
}

enum class AllocatorReport { kDump, kScore, kFragmentation, kHistogram };

// The allocators the free-* commands report on, by the names BlueFS gives
// them: bluefs-wal, bluefs-db, bluefs-slow.
int cmd_allocator(const Options& o, std::ostream& out, AllocatorReport report) {
  Session s(o, true);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  std::vector<std::string> names = o.allocators;
  if (names.empty()) {
    for (unsigned id = 0; id < BlueFS::MAX_BDEV; id++) {
      const Allocator* alloc = fs.get_allocator(id);
      if (alloc != nullptr) {
        names.push_back(alloc->get_name());
      }
    }
  }
  for (const std::string& name : names) {
    Allocator* alloc = nullptr;
    for (unsigned id = 0; id < BlueFS::MAX_BDEV && alloc == nullptr; id++) {
      const Allocator* candidate = fs.get_allocator(id);
      if (candidate != nullptr && candidate->get_name() == name) {
        alloc = fs.get_allocator(id);
      }
    }
    if (alloc == nullptr) {
      return -ENOENT;
    }
    out << name << ":" << std::endl;
    const std::unique_ptr<ceph::Formatter> f = ceph::Formatter::create("json");
    switch (report) {
      case AllocatorReport::kDump:
        f->open_object_section("allocator_dump");
        f->dump_unsigned("capacity", alloc->get_capacity());
        f->dump_unsigned("alloc_unit", alloc->get_block_size());
        f->dump_string("alloc_type", alloc->get_type());
        f->dump_string("alloc_name", name);
        f->open_array_section("extents");
        alloc->foreach([&f](uint64_t offset, uint64_t length) {
          char offset_hex[30];
          char length_hex[30];
          std::snprintf(offset_hex, sizeof(offset_hex), "0x%llx",
                        static_cast<unsigned long long>(offset));
          std::snprintf(length_hex, sizeof(length_hex), "0x%llx",
                        static_cast<unsigned long long>(length));
          f->open_object_section("free");
          f->dump_string("offset", offset_hex);
          f->dump_string("length", length_hex);
          f->close_section();
        });
        f->close_section();
        f->close_section();
        break;
      case AllocatorReport::kScore:
        f->open_object_section("fragmentation_score");
        f->dump_float("fragmentation_score", alloc->get_fragmentation_score());
        f->close_section();
        break;
      case AllocatorReport::kFragmentation:
        f->open_object_section("fragmentation");
        f->dump_float("fragmentation_rating", alloc->get_fragmentation());
        f->close_section();
        break;
      case AllocatorReport::kHistogram: {
        const uint64_t alloc_unit = alloc->get_block_size();
        AllocatorBase::FreeStateHistogram hist(8);
        alloc->foreach([&hist, alloc_unit](uint64_t offset, uint64_t length) {
          hist.record_extent(alloc_unit, offset, length);
        });
        f->open_array_section("extent_counts");
        hist.foreach([&f](uint64_t max_len, uint64_t total, uint64_t aligned, uint64_t units) {
          f->open_object_section("c");
          f->dump_unsigned("max_len", max_len);
          f->dump_unsigned("total", total);
          f->dump_unsigned("aligned", aligned);
          f->dump_unsigned("units", units);
          f->close_section();
        });
        f->close_section();
        break;
      }
    }
    f->flush(out);
    out << std::endl;
  }
  return 0;
}

// ---------------------------------------------------------------------------
// Checking a volume

// What fsck found. Every finding is printed as it is made, up to a limit.
class Findings {
 public:
  explicit Findings(std::ostream& out) : out_(out) {}

  void error(const std::string& what) {
    ++errors_;
    show("error: " + what);
  }
  void warning(const std::string& what) {
    ++warnings_;
    show("warning: " + what);
  }

  int errors() const { return errors_; }
  int warnings() const { return warnings_; }
  int hidden() const { return errors_ + warnings_ - shown_; }

 private:
  void show(const std::string& line) {
    if (shown_ < kLimit) {
      out_ << line << std::endl;
      ++shown_;
    }
  }

  static constexpr int kLimit = 100;
  std::ostream& out_;
  int errors_ = 0;
  int warnings_ = 0;
  int shown_ = 0;
};

std::string hex(uint64_t value) {
  std::ostringstream ss;
  ss << "0x" << std::hex << value;
  return ss.str();
}

// The blocks of a device. Not the strict interval set, which refuses a range
// that overlaps one it has: the journal is what fsck checks, and it may name
// a block twice.
using BlockSet = interval_set<uint64_t, std::map, false>;

// What the journal says about a volume.
struct JournalState {
  std::map<uint64_t, bluefs_fnode_t> files;                     // ino -> file
  std::map<std::string, std::map<std::string, uint64_t>> dirs;  // dir -> name -> ino
  // Per device: the blocks a file refers to.
  std::vector<BlockSet> owned{BlueFS::MAX_BDEV};
};

// Forgets the extents of a file.
void release_extents(JournalState& st, const bluefs_fnode_t& fnode) {
  for (const auto& e : fnode.extents) {
    if (e.bdev >= BlueFS::MAX_BDEV) {
      continue;
    }
    BlockSet one;
    one.insert(e.offset, e.length);
    st.owned[e.bdev].subtract(one);
  }
}

// Takes one extent for the file `ino`, and reports what is wrong with it: a
// device that does not exist or is not attached, an extent that is not
// aligned or that reaches past the end of its device, and a block that a
// file refers to as well.
void claim_extent(BlueFS& fs, JournalState& st, uint64_t ino, const bluefs_extent_t& e,
                  Findings& findings) {
  const std::string who = "ino " + std::to_string(ino) + ": ";
  if (e.bdev >= BlueFS::MAX_BDEV) {
    findings.error(who + "extent " + format_extent(e) + " is on a device that does not exist");
    return;
  }
  BlockDevice* bdev = fs.get_block_device(e.bdev);
  if (bdev == nullptr) {
    findings.error(who + "extent " + format_extent(e) + " is on a device that is not attached");
    return;
  }
  const uint64_t block_size = bdev->get_block_size();
  if ((e.offset & (block_size - 1)) != 0 || (e.length & (block_size - 1)) != 0) {
    findings.error(who + "extent " + format_extent(e) + " is not aligned to the block size " +
                   std::to_string(block_size));
  }
  if (e.offset + e.length > bdev->get_size()) {
    findings.error(who + "extent " + format_extent(e) + " reaches past the end of the device, " +
                   std::to_string(bdev->get_size()) + " bytes");
  }
  if (st.owned[e.bdev].intersects(e.offset, e.length)) {
    for (const auto& [other_ino, other] : st.files) {
      bool overlaps = false;
      for (const auto& o : other.extents) {
        if (o.bdev == e.bdev && o.offset < e.offset + e.length && e.offset < o.offset + o.length) {
          overlaps = true;
          break;
        }
      }
      if (!overlaps) {
        continue;
      }
      if (other_ino == ino) {
        findings.error(who + "extent " + format_extent(e) + " overlaps another of its extents");
      } else {
        findings.error(who + "extent " + format_extent(e) + " overlaps ino " +
                       std::to_string(other_ino));
      }
      break;
    }
  }
  st.owned[e.bdev].insert(e.offset, e.length);
}

void claim_extents(BlueFS& fs, JournalState& st, const bluefs_fnode_t& fnode,
                   Findings& findings) {
  for (const auto& e : fnode.extents) {
    claim_extent(fs, st, fnode.ino, e, findings);
  }
}

bool all_zero(const ceph::bufferlist& bl) {
  const char* data = bl.c_str();
  for (unsigned i = 0; i < bl.length(); i++) {
    if (data[i] != 0) {
      return false;
    }
  }
  return true;
}

// What a walk of the journal found.
struct JournalSummary {
  uint64_t transactions = 0;
  uint64_t last_seq = 0;
  uint64_t end = 0;  // where the journal ends, as an offset in it
  std::string end_reason;
};

// Walks the journal of the volume from its start: it verifies every
// transaction and applies its operations to `st`. Returns 0, or a negative
// errno when the journal cannot be read.
int walk_journal(BlueFS& fs, const bluefs_super_t& super, JournalState& st, Findings& findings,
                 JournalSummary* summary) {
  const uint64_t block_size = super.block_size;
  uint64_t pos = 0;
  uint64_t expected_seq = 1;
  while (true) {
    summary->end = pos;
    ceph::bufferlist block;
    const int64_t got = read_extents(fs, st.files[1].extents, pos, block_size, &block);
    if (got < 0) {
      return static_cast<int>(got);
    }
    if (static_cast<uint64_t>(got) < block_size) {
      summary->end_reason = "the journal's extents end";
      return 0;
    }
    if (all_zero(block)) {
      summary->end_reason = "unused space";
      return 0;
    }

    // The head of a transaction: the encoding version, the compatibility
    // version and the length of what follows them; the uuid and the sequence
    // number of the volume; the length of the operations.
    __u8 version = 0;
    __u8 compat = 0;
    __u32 len = 0;
    __u32 op_len = 0;
    uuid_d uuid;
    uint64_t seq = 0;
    bool head_ok = true;
    try {
      auto p = block.cbegin();
      decode(version, p);
      decode(compat, p);
      decode(len, p);
      decode(uuid, p);
      decode(seq, p);
      decode(op_len, p);
      head_ok = len >= 32 && len - 32 == op_len;
    } catch (const ceph::buffer::error&) {
      head_ok = false;
    }
    const bool ours = head_ok && uuid == super.uuid;
    if (!ours || seq != expected_seq) {
      if (summary->transactions == 0) {
        findings.error("the journal does not start with a transaction of this volume");
        summary->end_reason = "no transaction";
      } else if (ours && seq > expected_seq) {
        findings.error("sequence gap at " + hex(pos) + ": expected seq " +
                       std::to_string(expected_seq) + ", found " + std::to_string(seq));
        summary->end_reason = "a sequence gap";
      } else {
        summary->end_reason = "the next block is not a transaction of this journal";
      }
      return 0;
    }

    // A transaction is its head and, after it, the operations and their CRC.
    const uint64_t total = 6 + static_cast<uint64_t>(len);
    ceph::bufferlist record;
    const int64_t rec_got = read_extents(fs, st.files[1].extents, pos, total, &record);
    if (rec_got < 0) {
      return static_cast<int>(rec_got);
    }
    if (static_cast<uint64_t>(rec_got) < total) {
      findings.warning("transaction seq " + std::to_string(seq) + " at " + hex(pos) +
                       " is incomplete: it takes " + std::to_string(total) +
                       " bytes and the journal has " + std::to_string(rec_got));
      summary->end_reason = "an incomplete transaction";
      return 0;
    }
    ceph::bufferlist ops;
    uint32_t crc = 0;
    try {
      auto p = record.cbegin();
      decode(version, p);
      decode(compat, p);
      decode(len, p);
      decode(uuid, p);
      decode(seq, p);
      decode(op_len, p);
      p.copy(op_len, ops);
      decode(crc, p);
    } catch (const ceph::buffer::error& e) {
      findings.error("transaction seq " + std::to_string(seq) + " at " + hex(pos) +
                     " is malformed: " + e.what());
      summary->end_reason = "a malformed transaction";
      return 0;
    }
    if (ops.crc32c(-1) != crc) {
      findings.error("transaction seq " + std::to_string(seq) + " at " + hex(pos) +
                     " has a bad CRC: stored " + hex(crc) + ", computed " + hex(ops.crc32c(-1)));
      summary->end_reason = "a transaction with a bad CRC";
      return 0;
    }

    uint64_t next_pos = p2roundup(pos + total, block_size);
    uint64_t next_seq = seq + 1;
    bool stop = false;
    try {
      auto p = ops.cbegin();
      while (!p.end() && !stop) {
        __u8 op = 0;
        decode(op, p);
        switch (op) {
          case bluefs_transaction_t::OP_INIT:
            break;
          case bluefs_transaction_t::OP_JUMP: {
            uint64_t jump_seq = 0;
            uint64_t offset = 0;
            decode(jump_seq, p);
            decode(offset, p);
            if (offset < next_pos || (offset & (block_size - 1)) != 0) {
              findings.error("transaction seq " + std::to_string(seq) + " jumps to " +
                             hex(offset) + ", which is not a block at or after it");
              stop = true;
              break;
            }
            next_pos = offset;
            // The transaction after the jump is the one the jump names.
            next_seq = jump_seq + 1;
            break;
          }
          case bluefs_transaction_t::OP_JUMP_SEQ: {
            uint64_t jump_seq = 0;
            decode(jump_seq, p);
            next_seq = jump_seq + 1;
            break;
          }
          case bluefs_transaction_t::OP_ALLOC_ADD:
          case bluefs_transaction_t::OP_ALLOC_RM: {
            // Records of allocations, which the journal no longer uses.
            __u8 id = 0;
            uint64_t offset = 0;
            uint64_t length = 0;
            decode(id, p);
            decode(offset, p);
            decode(length, p);
            break;
          }
          case bluefs_transaction_t::OP_DIR_LINK: {
            std::string dirname;
            std::string filename;
            uint64_t ino = 0;
            decode(dirname, p);
            decode(filename, p);
            decode(ino, p);
            st.dirs[dirname][filename] = ino;
            break;
          }
          case bluefs_transaction_t::OP_DIR_UNLINK: {
            std::string dirname;
            std::string filename;
            decode(dirname, p);
            decode(filename, p);
            st.dirs[dirname].erase(filename);
            break;
          }
          case bluefs_transaction_t::OP_DIR_CREATE: {
            std::string dirname;
            decode(dirname, p);
            st.dirs[dirname];
            break;
          }
          case bluefs_transaction_t::OP_DIR_REMOVE: {
            std::string dirname;
            decode(dirname, p);
            st.dirs.erase(dirname);
            break;
          }
          case bluefs_transaction_t::OP_FILE_UPDATE: {
            bluefs_fnode_t fnode;
            decode(fnode, p);
            const auto it = st.files.find(fnode.ino);
            if (it != st.files.end()) {
              release_extents(st, it->second);
            }
            st.files[fnode.ino] = fnode;
            claim_extents(fs, st, st.files[fnode.ino], findings);
            break;
          }
          case bluefs_transaction_t::OP_FILE_UPDATE_INC: {
            bluefs_fnode_delta_t delta;
            decode(delta, p);
            bluefs_fnode_t& fnode = st.files[delta.ino];
            if (delta.offset != fnode.allocated && !delta.extents.empty()) {
              findings.error("transaction seq " + std::to_string(seq) +
                             " adds extents to ino " + std::to_string(delta.ino) +
                             " that do not continue the file");
            }
            fnode.ino = delta.ino;
            fnode.mtime = delta.mtime;
            fnode.size = delta.size;
            fnode.encoding = delta.encoding;
            fnode.content_size = delta.content_size;
            for (const auto& e : delta.extents) {
              claim_extent(fs, st, delta.ino, e, findings);
            }
            fnode.claim_extents(delta.extents);
            break;
          }
          case bluefs_transaction_t::OP_FILE_REMOVE: {
            uint64_t ino = 0;
            decode(ino, p);
            const auto it = st.files.find(ino);
            if (it != st.files.end()) {
              release_extents(st, it->second);
              st.files.erase(it);
            }
            break;
          }
          default:
            findings.error("transaction seq " + std::to_string(seq) +
                           " has the unrecognized operation " +
                           std::to_string(static_cast<int>(op)));
            stop = true;
            break;
        }
      }
    } catch (const ceph::buffer::error& e) {
      findings.error("transaction seq " + std::to_string(seq) + " at " + hex(pos) +
                     " is malformed: " + e.what());
      stop = true;
    }
    if (stop) {
      summary->end_reason = "a transaction that could not be applied";
      return 0;
    }

    ++summary->transactions;
    summary->last_seq = seq;
    pos = next_pos;
    expected_seq = next_seq;
  }
}

int cmd_fsck(const Options& o, std::ostream& out) {
  // fsck does not mount the volume. It reads the superblock and walks the
  // journal itself: so that it reports what it finds instead of the first
  // thing that stops a mount, and so that it can check a volume whose
  // journal a mount would refuse.
  Session s(o, true);
  BlueFS& fs = s.fs();
  int r = s.add_devices();
  if (r < 0) {
    return r;
  }
  Findings findings(out);
  bluefs_super_t super;
  r = read_super(fs, &super);
  if (r == -ENODATA) {
    out << "there is no BlueFS superblock on the db device" << std::endl;
    return 1;
  }
  if (r < 0) {
    out << "superblock: " << (r == -EIO ? "bad CRC" : cpp_strerror(r)) << std::endl;
    return r == -EIO ? 1 : r;
  }
  out << "superblock: seq " << super.seq << ", block size " << super.block_size
      << ", journal of " << super.log_fnode.size << " bytes in "
      << super.log_fnode.extents.size() << " extents" << std::endl;

  // The devices have to be the ones the volume was written with.
  const bluefs_layout_t given = given_layout(o);
  if (super.memorized_layout) {
    const bluefs_layout_t& recorded = *super.memorized_layout;
    const bool lacks_db = recorded.dedicated_db && !given.dedicated_db;
    const bool lacks_wal = recorded.dedicated_wal && !given.dedicated_wal;
    if (lacks_db || lacks_wal) {
      out << "the volume has a dedicated " << (lacks_db ? "db" : "wal")
          << " device, which was not given" << std::endl;
      return -ENODEV;
    }
    if (!(recorded == given)) {
      findings.error("the volume was written with another layout of devices");
    }
  }

  JournalState st;
  st.files[1] = super.log_fnode;
  claim_extents(fs, st, st.files[1], findings);
  JournalSummary summary;
  r = walk_journal(fs, super, st, findings, &summary);
  if (r < 0) {
    return r;
  }
  out << "journal: " << summary.transactions << " transactions, seq 1.." << summary.last_seq
      << ", ends at " << hex(summary.end) << " (" << summary.end_reason << ")" << std::endl;

  // What the journal leaves behind: every file a directory links to, and no
  // other, and no link to a file it does not describe.
  std::map<uint64_t, unsigned> links;
  for (const auto& [dir, entries] : st.dirs) {
    for (const auto& [name, ino] : entries) {
      if (st.files.count(ino) == 0) {
        findings.error(dir + "/" + name + " links to ino " + std::to_string(ino) +
                       ", which the journal does not describe");
      }
      ++links[ino];
    }
  }
  for (const auto& [ino, fnode] : st.files) {
    if (ino == 1) {
      continue;  // the journal itself
    }
    if (links[ino] == 0) {
      findings.error("ino " + std::to_string(ino) + " holds " + std::to_string(fnode.size) +
                     " bytes in " + std::to_string(fnode.extents.size()) +
                     " extents, and no directory links to it: its blocks are allocated and "
                     "nothing can reach them");
    }
  }
  out << "files: " << st.files.size() - 1 << ", directories: " << st.dirs.size() << std::endl;

  if (findings.errors() == 0) {
    out << "fsck success" << std::endl;
    return 0;
  }
  out << "fsck: " << findings.errors() << " errors, " << findings.warnings() << " warnings";
  if (findings.hidden() > 0) {
    out << ", " << findings.hidden() << " more not shown";
  }
  out << std::endl;
  return 1;
}

// ---------------------------------------------------------------------------
// Copying files

// Copies one file of the volume to `path`.
int export_file(BlueFS& fs, const std::string& dir, const std::string& name,
                const std::string& path) {
  uint64_t size = 0;
  utime_t mtime;
  int r = fs.stat(dir, name, &size, &mtime);
  if (r < 0) {
    return r;
  }
  const int fd = ::open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    return -errno;
  }
  if (size > 0) {
    BlueFS::FileReader* reader = nullptr;
    r = fs.open_for_read(dir, name, &reader, false);
    if (r < 0) {
      ::close(fd);
      return r;
    }
    uint64_t pos = 0;
    while (pos < size) {
      ceph::bufferlist bl;
      const int64_t got = fs.read(reader, pos, size - pos, &bl, nullptr);
      if (got <= 0) {
        delete reader;
        ::close(fd);
        return got < 0 ? static_cast<int>(got) : -EIO;
      }
      if (bl.write_fd(fd) < 0) {
        delete reader;
        ::close(fd);
        return -EIO;
      }
      pos += static_cast<uint64_t>(got);
    }
    delete reader;
  }
  ::close(fd);
  return 0;
}

// Finds the file `arg` names: <dir>/<name>, or <name> in any directory.
// Returns 0 or -ENOENT; a bare name that is in several directories is a
// usage error.
int resolve_file(BlueFS& fs, const std::string& arg, std::string* dir, std::string* name) {
  const size_t slash = arg.rfind('/');
  if (slash != std::string::npos) {
    *dir = arg.substr(0, slash);
    *name = arg.substr(slash + 1);
    uint64_t size = 0;
    return fs.stat(*dir, *name, &size, nullptr);
  }
  std::vector<std::string> dirs;
  int r = fs.readdir("", &dirs);
  if (r < 0) {
    return r;
  }
  std::vector<std::string> found;
  for (const std::string& d : dirs) {
    if (d == "." || d == "..") {
      continue;
    }
    std::vector<std::string> names;
    r = fs.readdir(d, &names);
    if (r < 0) {
      return r;
    }
    if (std::find(names.begin(), names.end(), arg) != names.end()) {
      found.push_back(d);
    }
  }
  if (found.empty()) {
    return -ENOENT;
  }
  if (found.size() > 1) {
    std::string list;
    for (const std::string& d : found) {
      list += (list.empty() ? "" : ", ") + d + "/" + arg;
    }
    throw UsageError(arg + " is in several directories: " + list + "; give <dir>/<name>");
  }
  *dir = found.front();
  *name = arg;
  return 0;
}

int cmd_export(const Options& o, std::ostream& out) {
  if (o.out_dir.empty()) {
    throw UsageError("bluefs-export needs --out-dir");
  }
  Session s(o, true);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  std::vector<std::pair<std::string, std::string>> files;
  if (o.args.empty()) {
    r = for_each_file(fs, {},
                      [&](const std::string& dir, const std::string& name, const bluefs_fnode_t&) {
                        files.emplace_back(dir, name);
                      });
    if (r < 0) {
      return r;
    }
  } else {
    for (const std::string& arg : o.args) {
      std::string dir;
      std::string name;
      r = resolve_file(fs, arg, &dir, &name);
      if (r < 0) {
        return r;
      }
      files.emplace_back(dir, name);
    }
  }
  if (::access(o.out_dir.c_str(), F_OK) != 0 && ::mkdir(o.out_dir.c_str(), 0755) < 0) {
    return -errno;
  }
  // The files keep the directories they have in the volume: a database is
  // <out-dir>/db, its write-ahead log <out-dir>/db.wal.
  for (const auto& [dir, name] : files) {
    const std::string full = o.out_dir + "/" + dir;
    if (::access(full.c_str(), F_OK) != 0 && ::mkdir(full.c_str(), 0755) < 0) {
      return -errno;
    }
    out << dir << "/" << name << std::endl;
    r = export_file(fs, dir, name, full + "/" + name);
    if (r < 0) {
      return r;
    }
  }
  return 0;
}

int cmd_import(const Options& o, std::ostream&) {
  if (o.input_file.empty() || o.dest_file.empty()) {
    throw UsageError("bluefs-import needs --input-file and --dest-file");
  }
  const size_t slash = o.dest_file.rfind('/');
  if (slash == std::string::npos || slash + 1 == o.dest_file.size()) {
    throw UsageError("--dest-file must be <dir>/<name>, for example db/CURRENT");
  }
  const std::string dir = o.dest_file.substr(0, slash);
  const std::string name = o.dest_file.substr(slash + 1);

  std::ifstream input(o.input_file, std::ios::binary);
  if (!input) {
    return -ENOENT;
  }
  Session s(o, false);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS::FileWriter* writer = nullptr;
  r = s.fs().open_for_write(dir, name, &writer, false);
  if (r < 0) {
    return r;
  }
  char buf[4096];
  while (input) {
    input.read(buf, sizeof(buf));
    const std::streamsize got = input.gcount();
    if (got > 0) {
      writer->append(buf, static_cast<size_t>(got));
    }
  }
  if (input.bad()) {
    s.fs().close_writer(writer);
    return -EIO;
  }
  r = s.fs().fsync(writer);
  s.fs().close_writer(writer);
  return r;
}

// ---------------------------------------------------------------------------
// Changing the devices

int cmd_expand(const Options& o, std::ostream& out) {
  // A volume uses the whole device it is mounted on: its allocator is built
  // from the device's size at that moment, so a device that has grown needs
  // no expansion here. The command mounts the volume, which is what makes
  // the new space available, and prints the size of each device.
  Session s(o, true);
  const int r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  for (unsigned dev = BlueFS::BDEV_WAL; dev <= BlueFS::BDEV_SLOW; dev++) {
    if (fs.get_block_device(dev) == nullptr) {
      continue;
    }
    const uint64_t size = fs.get_block_device_size(dev);
    out << dev << " : size 0x" << std::hex << size << std::dec << " (" << byte_u_t(size)
        << "), nothing to do" << std::endl;
  }
  return 0;
}

int cmd_new_device(const Options& o, std::ostream& out, bool need_db) {
  const int id = need_db ? BlueFS::BDEV_NEWDB : BlueFS::BDEV_NEWWAL;
  const bool has_db = !o.db_dev.empty();
  const bool has_wal = !o.wal_dev.empty();
  if (has_db && has_wal) {
    throw UsageError("can't allocate new device, both WAL and DB exist");
  } else if (need_db && has_db) {
    throw UsageError("can't allocate new DB device, already exists");
  } else if (!need_db && has_wal) {
    throw UsageError("can't allocate new WAL device, already exists");
  }
  int r = prepare_target(o);
  if (r < 0) {
    return r;
  }

  Session s(o, false);
  r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  r = fs.add_block_device(id, o.dev_target, false);
  if (r < 0) {
    return r;
  }
  // Mount again, so that the new device has an allocator.
  r = s.remount();
  if (r < 0) {
    return r;
  }
  bluefs_layout_t layout = current_layout(fs);
  if (need_db) {
    layout.shared_bdev = BlueFS::BDEV_SLOW;
    layout.dedicated_db = true;
  } else {
    layout.dedicated_wal = true;
  }
  r = fs.prepare_new_device(id, layout);
  if (r == 0) {
    out << (need_db ? "DB" : "WAL") << " device added " << o.dev_target << std::endl;
  }
  return r;
}

int cmd_migrate(const Options& o, std::ostream& out) {
  if (o.devs_source.empty()) {
    throw UsageError("bluefs-bdev-migrate needs --devs-source");
  }
  if (o.dev_target.empty()) {
    throw UsageError("bluefs-bdev-migrate needs --dev-target");
  }
  const std::map<std::string, unsigned> devices = current_devices(o);
  std::set<int> source_ids;
  std::vector<std::pair<std::string, unsigned>> sources;
  for (const std::string& source : o.devs_source) {
    const auto it = devices.find(source);
    if (it == devices.end()) {
      throw UsageError("can't migrate " + source + ", not a valid bluefs volume");
    }
    if (source == o.dev_target) {
      out << "Device " << o.dev_target
          << " is present in both source and target lists, omitted." << std::endl;
      continue;
    }
    sources.emplace_back(it->first, it->second);
    source_ids.emplace(static_cast<int>(it->second));
  }

  const auto target = devices.find(o.dev_target);
  if (target != devices.end()) {
    // Migrate to a device the volume already has.
    const unsigned target_id = target->second;
    if (target_id == BlueFS::BDEV_WAL) {
      throw UsageError("Migrate to WAL device isn't supported.");
    }
    Session s(o, false);
    int r = s.mount();
    if (r < 0) {
      return r;
    }
    BlueFS& fs = s.fs();
    uint64_t used = 0;
    for (const int source : source_ids) {
      used += fs.get_used(static_cast<unsigned>(source));
    }
    if (fs.get_free(target_id) < used) {
      return -ENOSPC;
    }
    bluefs_layout_t layout = current_layout(fs);
    if (source_ids.count(BlueFS::BDEV_DB) != 0) {
      layout.shared_bdev = BlueFS::BDEV_DB;
      layout.dedicated_db = false;
    }
    if (source_ids.count(BlueFS::BDEV_WAL) != 0) {
      layout.dedicated_wal = false;
    }
    r = fs.device_migrate_to_existing(&s.cct(), source_ids, static_cast<int>(target_id),
                                      layout);
    if (r == 0) {
      for (const auto& [path, id] : sources) {
        if (id != BlueFS::BDEV_SLOW) {
          out << " device removed:" << id << " " << path << std::endl;
        }
      }
    }
    return r;
  }

  // Migrate to a new device, which becomes the DB or the WAL device.
  int id;
  if (source_ids.count(BlueFS::BDEV_DB) != 0) {
    id = BlueFS::BDEV_NEWDB;
  } else if (source_ids.count(BlueFS::BDEV_WAL) != 0) {
    id = BlueFS::BDEV_NEWWAL;
  } else {
    throw UsageError(
        "Unable to migrate Slow volume to new location, please allocate new DB or WAL "
        "with bluefs-bdev-new-db or bluefs-bdev-new-wal command");
  }
  int r = prepare_target(o);
  if (r < 0) {
    return r;
  }
  Session s(o, false);
  r = s.mount();
  if (r < 0) {
    return r;
  }
  BlueFS& fs = s.fs();
  bluefs_layout_t layout = current_layout(fs);
  if (source_ids.count(BlueFS::BDEV_DB) != 0 && layout.shared_bdev != BlueFS::BDEV_DB) {
    layout.shared_bdev = BlueFS::BDEV_DB;
    layout.dedicated_db = false;
  }
  if (source_ids.count(BlueFS::BDEV_WAL) != 0) {
    layout.dedicated_wal = false;
  }
  if (id == BlueFS::BDEV_NEWWAL) {
    layout.dedicated_wal = true;
  } else {
    layout.shared_bdev = BlueFS::BDEV_SLOW;
    layout.dedicated_db = true;
  }
  r = fs.add_block_device(id, o.dev_target, false);
  if (r < 0) {
    return r;
  }
  // Mount again, so that the new device has an allocator.
  r = s.remount();
  if (r < 0) {
    return r;
  }
  r = fs.device_migrate_to_new(&s.cct(), source_ids, id, layout);
  if (r == 0) {
    for (const auto& [path, source_id] : sources) {
      if (source_id != BlueFS::BDEV_SLOW) {
        out << " device removed:" << source_id << " " << path << std::endl;
      }
    }
    out << " device added: " << (id == BlueFS::BDEV_NEWDB ? BlueFS::BDEV_DB : BlueFS::BDEV_WAL)
        << " " << o.dev_target << std::endl;
  }
  return r;
}

int cmd_revert_wal_to_plain(const Options& o, std::ostream& out) {
  Session s(o, false);
  const int r = s.mount();
  if (r < 0) {
    return r;
  }
  const int reverted = s.fs().revert_wal_to_plain();
  if (reverted == 0) {
    out << "revert-wal-to-plain success" << std::endl;
  }
  return reverted;
}

}  // namespace

int run(int argc, const char* const* argv, std::ostream& out, std::ostream& err) {
  int status = 0;
  try {
    const Options o = parse(argc, argv);
    if (o.help || (o.command.empty() && argc == 1)) {
      out << kUsage;
      return o.help ? 0 : 2;
    }
    if (o.command.empty()) {
      throw UsageError("no command");
    }
    int r = 0;
    if (o.command == "mkfs") {
      r = cmd_mkfs(o, out);
    } else if (o.command == "ls") {
      r = cmd_ls(o, out);
    } else if (o.command == "stat") {
      r = cmd_stat(o, out);
    } else if (o.command == "bluefs-super-dump") {
      r = cmd_super_dump(o, out);
    } else if (o.command == "bluefs-log-dump") {
      r = cmd_log_dump(o, out);
    } else if (o.command == "bluefs-files") {
      r = cmd_files(o, out);
    } else if (o.command == "bluefs-stats") {
      r = cmd_stats(o, out);
    } else if (o.command == "bluefs-stats-reset") {
      r = cmd_stats_reset(o, out);
    } else if (o.command == "bluefs-device-info") {
      r = cmd_device_info(o, out);
    } else if (o.command == "bluefs-spillover-cleaner-stats") {
      r = cmd_spillover_cleaner_stats(o, out);
    } else if (o.command == "bluefs-bdev-sizes") {
      r = cmd_bdev_sizes(o, out);
    } else if (o.command == "free-dump") {
      r = cmd_allocator(o, out, AllocatorReport::kDump);
    } else if (o.command == "free-score") {
      r = cmd_allocator(o, out, AllocatorReport::kScore);
    } else if (o.command == "free-fragmentation") {
      r = cmd_allocator(o, out, AllocatorReport::kFragmentation);
    } else if (o.command == "free-fragmentation-histogram") {
      r = cmd_allocator(o, out, AllocatorReport::kHistogram);
    } else if (o.command == "fsck") {
      r = cmd_fsck(o, out);
    } else if (o.command == "bluefs-export") {
      r = cmd_export(o, out);
    } else if (o.command == "bluefs-import") {
      r = cmd_import(o, out);
    } else if (o.command == "bluefs-bdev-expand") {
      r = cmd_expand(o, out);
    } else if (o.command == "bluefs-bdev-new-db") {
      r = cmd_new_device(o, out, true);
    } else if (o.command == "bluefs-bdev-new-wal") {
      r = cmd_new_device(o, out, false);
    } else if (o.command == "bluefs-bdev-migrate") {
      r = cmd_migrate(o, out);
    } else if (o.command == "revert-wal-to-plain") {
      r = cmd_revert_wal_to_plain(o, out);
    } else {
      throw UsageError("unknown command " + o.command);
    }
    if (r != 0) {
      // A command that reports findings returns 1; a failure returns an errno.
      if (r < 0) {
        err << o.command << " failed: " << cpp_strerror(r) << std::endl;
      }
      status = 1;
    }
  } catch (const UsageError& e) {
    err << "bluefs-tool: " << e.what() << std::endl
        << "Try 'bluefs-tool --help'." << std::endl;
    status = 2;
  }
  return status;
}

}  // namespace bluefs_tool
