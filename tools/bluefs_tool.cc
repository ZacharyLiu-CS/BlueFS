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
// A device that a volume no longer uses keeps its old superblock and data.
// Nothing marks it as replaced, so opening the volume with the old set of
// devices can succeed against that stale state. A volume has to be opened
// with the devices it was last written with.

#include "tools/bluefs_tool.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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
#include "bluefs/compat/include/intarith.h"

namespace bluefs_tool {
namespace {

// A malformed command line.
struct UsageError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

const char kUsage[] =
    R"(usage: bluefs-tool [options] <command>

Devices (required by every command):
  --dev <path>          the main device
  --db-dev <path>       a dedicated DB device, if the volume has one
  --wal-dev <path>      a dedicated WAL device, if the volume has one

Reading a volume:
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
  fsck                              mount the volume and run BlueFS's checks

Copying files:
  bluefs-export --out-dir <dir>                     copy the files to a directory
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
  std::string command;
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
      if (!o.command.empty()) {
        throw UsageError("more than one command: " + o.command + " and " + arg);
      }
      o.command = arg;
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

// Makes sure the path of a device to add exists: a new file of the given
// size is created when it does not. Returns 0 or a negative errno.
int prepare_target(const Options& o) {
  if (o.dev_target.empty()) {
    throw UsageError("no target device: give --dev-target");
  }
  struct stat st;
  if (::stat(o.dev_target.c_str(), &st) == 0) {
    if (S_ISBLK(st.st_mode) || (S_ISREG(st.st_mode) && st.st_size > 0)) {
      return 0;
    }
    if (!S_ISREG(st.st_mode)) {
      return -EINVAL;
    }
    if (!o.has_size) {
      throw UsageError(o.dev_target + " is empty: give --size");
    }
  } else if (!o.has_size) {
    throw UsageError(o.dev_target + " does not exist: give --size to create it");
  }
  const int fd = ::open(o.dev_target.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
  if (fd < 0) {
    return -errno;
  }
  const int r = ::ftruncate(fd, static_cast<off_t>(o.size));
  ::close(fd);
  return r < 0 ? -errno : 0;
}

// ---------------------------------------------------------------------------
// Reading a volume

int cmd_super_dump(const Options& o, std::ostream&) {
  // Neither command mounts the volume: they read the superblock and the
  // journal from the devices.
  Session s(o, true);
  const int r = s.add_devices();
  return r < 0 ? r : s.fs().super_dump();
}

int cmd_log_dump(const Options& o, std::ostream&) {
  Session s(o, true);
  const int r = s.add_devices();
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
      std::vector<uint64_t> sizes(BlueFS::MAX_BDEV, 0);
      for (const auto& extent : fnode.extents) {
        sizes[extent.bdev] += extent.length;
      }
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

int cmd_fsck(const Options& o, std::ostream& out) {
  // BlueFS has no checks beyond the ones mount performs, and nothing to
  // repair: a volume that mounts is as consistent as BlueFS can tell.
  Session s(o, true);
  int r = s.mount();
  if (r < 0) {
    return r;
  }
  r = s.fs().fsck();
  if (r == 0) {
    out << "fsck success" << std::endl;
  }
  return r;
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
  std::vector<std::string> dirs;
  r = fs.readdir("", &dirs);
  if (r < 0) {
    return r;
  }
  if (::access(o.out_dir.c_str(), F_OK) != 0 && ::mkdir(o.out_dir.c_str(), 0755) < 0) {
    return -errno;
  }
  for (const std::string& dir : dirs) {
    if (dir[0] == '.') {
      continue;
    }
    out << dir << "/" << std::endl;
    std::vector<std::string> names;
    r = fs.readdir(dir, &names);
    if (r < 0) {
      return r;
    }
    const std::string full = o.out_dir + "/" + dir;
    if (::access(full.c_str(), F_OK) != 0 && ::mkdir(full.c_str(), 0755) < 0) {
      return -errno;
    }
    for (const std::string& name : names) {
      if (name[0] == '.') {
        continue;
      }
      out << dir << "/" << name << std::endl;
      r = export_file(fs, dir, name, full + "/" + name);
      if (r < 0) {
        return r;
      }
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
    if (o.command == "bluefs-super-dump") {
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
    if (r < 0) {
      err << o.command << " failed: " << cpp_strerror(r) << std::endl;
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
