# bluefs-tool 教程

`bluefs-tool` 是 BlueFS 卷的离线工具：建卷、看文件、体检、把文件导出给
`ldb` / `sst_dump`、改设备。本教程用一个 RocksDB 库走一遍，每条命令的输出都是实际跑出来的。

| 想做的事 | 命令 |
| --- | --- |
| 建一个卷 | `mkfs` |
| 看有哪些文件、占了多少空间 | `ls`、`stat` |
| 检查卷是否完好 | `fsck` |
| 把 SST / WAL / MANIFEST 导出到普通目录 | `bluefs-export` |
| 加设备、迁移数据 | `bluefs-bdev-new-wal`、`bluefs-bdev-new-db`、`bluefs-bdev-migrate` |

## 准备

在 `fleet_projects` 下构建 BlueFS 模块，产出 `tmp-bluefs-build/bluefs-tool`：

```sh
cmake -S bluefs -B tmp-bluefs-build
cmake --build tmp-bluefs-build -j24
```

第 2 节要往卷上写一个 RocksDB 库，第 5 节要用 `ldb` 和 `sst_dump`，它们来自
RocksDB 的 `bluefs_port` 分支（worktree `async_rocksdb-bluefs-port-wt`）：

```sh
make -C async_rocksdb-bluefs-port-wt AUTO_CLEAN=1 WITH_BLUEFS=1 \
     BLUEFS_LIBDIR=$PWD/tmp-bluefs-build -j24 sst_dump ldb
```

下面的 `bluefs-tool` 指 `tmp-bluefs-build/bluefs-tool`，示例文件都放在一个目录里。

三条规则贯穿所有命令：

1. **设备按角色给。** `--dev` 是主设备，`--db-dev` 是专用 DB 设备，`--wal-dev` 是专用
   WAL 设备。卷必须用它最后一次写入时的设备组打开，少给一个会报 `No such device`。
2. **卷在使用时打不开。** 设备在 BlueFS 打开期间有锁，工具会报
   `Resource temporarily unavailable`，不会碰它。
3. **退出码。** 0 成功；1 命令失败，或 `fsck` 发现了 error；2 用法错误。BlueFS 的日志写到
   stderr，`--debug` 打开全部日志。

## 1. 建卷

```console
$ bluefs-tool --dev demo.dev --size 256M mkfs
created volume c40caa38-e919-dd74-5e81-8fdf36fe30b6 on demo.dev
```

- `--size`：设备文件不存在或为空时，按它创建（可以带 K/M/G/T 后缀）。设备已有内容就按原大小用。
- 三个设备一起建：`bluefs-tool --dev main --db-dev db --wal-dev wal --size 64M mkfs`。
- 设备上已经有卷时会被拒绝，`--force` 才会覆盖。
- 日志放不下时会报错，默认至少要 5 MiB：

```console
$ bluefs-tool --dev small.dev --size 4M mkfs
the db device has 4194304 bytes; the journal needs 5242880
```

## 2. 让 RocksDB 用这个卷

BlueFS 上建库和 BlueStore 一样：库放在 `db` 目录，WAL 放在 `db.wal` 目录，两个目录要先建好。
`demo_db.cc` 写 1000 个键并刷成一个 SST，再写一个只留在 WAL 里的键：

```cpp
// demo_db.cc: a small RocksDB database on a BlueFS volume.
//   demo_db <device>
#include <cstdio>
#include <memory>
#include <string>

#include "bluefs/BlueFS.h"
#include "env/bluefs_env.h"
#include "rocksdb/db.h"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: demo_db <device>\n");
    return 2;
  }
  CephContext cct;
  BlueFS fs(&cct);
  if (fs.add_block_device(BlueFS::BDEV_DB, argv[1], false) != 0 || fs.mount() != 0) {
    std::fprintf(stderr, "cannot open %s\n", argv[1]);
    return 1;
  }
  // RocksDB does not create the directories of a database.
  fs.mkdir("db");
  fs.mkdir("db.wal");
  int status = 0;
  {
    rocksdb::BlueRocksEnv env(&fs);
    rocksdb::Options options;
    options.env = &env;
    options.create_if_missing = true;
    options.wal_dir = "db.wal";
    std::unique_ptr<rocksdb::DB> db;
    rocksdb::Status s = rocksdb::DB::Open(options, "db", &db);
    for (int i = 0; s.ok() && i < 1000; i++) {
      s = db->Put(rocksdb::WriteOptions(), "key" + std::to_string(i), std::string(100, 'v'));
    }
    if (s.ok()) {
      s = db->Flush(rocksdb::FlushOptions());
    }
    if (s.ok()) {
      s = db->Put(rocksdb::WriteOptions(), "after_flush", "in the log");
    }
    if (!s.ok()) {
      std::fprintf(stderr, "%s\n", s.ToString().c_str());
      status = 1;
    }
  }
  fs.umount();
  return status;
}
```

编译并运行（`demo_db` 不输出内容，RocksDB 的日志在 stderr）：

```sh
g++ -std=c++20 -I async_rocksdb-bluefs-port-wt -I async_rocksdb-bluefs-port-wt/include -I bluefs \
    demo_db.cc -L async_rocksdb-bluefs-port-wt -lrocksdb -L tmp-bluefs-build -lbluefs \
    -Wl,-rpath,$PWD/async_rocksdb-bluefs-port-wt -Wl,-rpath,$PWD/tmp-bluefs-build -o demo_db
./demo_db demo.dev
```

## 3. 看文件：ls 和 stat

```console
$ bluefs-tool --dev demo.dev ls
db/000009.sst	10604	2026-12-23T16:44:18.248911+0800	db:65536
db/CURRENT	16	2026-12-23T16:44:18.230542+0800	db:65536
db/IDENTITY	36	2026-12-23T16:44:18.210268+0800	db:65536
db/LOCK	0	2026-12-23T16:44:18.207470+0800	
db/MANIFEST-000005	245	2026-12-23T16:44:18.267123+0800	db:65536
db/OPTIONS-000007	9531	2026-12-23T16:44:18.235703+0800	db:65536
db.wal/000008.log	59	2026-12-23T16:44:18.265716+0800	db:65536
7 files, 20491 bytes
```

每行四列：卷内路径（目录/文件名）、大小（盘上的字节数）、mtime、在各设备上占的字节数
（`db`、`wal`、`slow`，没有的不列）。`ls db` 只列一个目录。

`db.wal` 里的 `.log` 是 envelope 格式，大小是 payload 加上 envelope 头，所以 1234 字节的
WAL 在盘上是 1250 字节。

```console
$ bluefs-tool --dev demo.dev stat
db: size 268435456, used 4653056, free 263782400
journal: 86016 bytes
files: 7, 20491 bytes
```

`used` 是该设备上文件占的字节数，包含日志占的空间。`stat` 后面带一个文件，看它的大小和位置：

```console
$ bluefs-tool --dev demo.dev stat db/MANIFEST-000005
db/MANIFEST-000005: ino 7, size 245, mtime 2026-12-23T16:44:18.267123+0800, allocated 65536, encoding plain
  db:0x440000~65536 (65536 bytes)
$ bluefs-tool --dev demo.dev stat db.wal/000008.log
db.wal/000008.log: ino 10, size 59, mtime 2026-12-23T16:44:18.265716+0800, allocated 65536, encoding envelope, closed, content 43 bytes
  db:0x4ee0000~65536 (65536 bytes)
```

`allocated` 是为这个文件分配的字节数，下面每行是一个 extent：`设备:偏移~长度`。

## 4. 体检：fsck

```console
$ bluefs-tool --dev demo.dev fsck
superblock: seq 1, block size 4096, journal of 4096 bytes in 1 extents
journal: 21 transactions, seq 1..21, ends at 0x15000 (unused space)
files: 7, directories: 2
fsck success
```

`fsck` 不挂载卷，自己读 superblock、从头走一遍日志，检查这些：

- superblock 的 CRC；
- 每条事务的 CRC，以及序号是否连续；
- 每个 extent：设备存在、按块大小对齐、没有越过设备末尾、没有和别的文件或日志重叠；
- 日志结束后每个文件都有目录项指向它，没有指向不存在文件的目录项；
- 给的设备和 superblock 记录的布局一致。

没有 error 时打印 `fsck success` 并返回 0；有 error 时逐条打印并返回 1。

损坏的例子。日志从 superblock 里 `log_fnode` 的第一个 extent 开始，这里是设备偏移 `0x10000`；
第一条事务的 CRC 从它的第 35 个字节开始：

```console
$ cp --sparse=always demo.dev demo.bad
$ printf '\xff' | dd of=demo.bad bs=1 seek=$((0x10000 + 35)) conv=notrunc
$ bluefs-tool --dev demo.bad fsck
superblock: seq 1, block size 4096, journal of 4096 bytes in 1 extents
error: transaction seq 1 at 0x0 has a bad CRC: stored 0x5fe92fff, computed 0x5fe92fad
journal: 0 transactions, seq 1..0, ends at 0x0 (a transaction with a bad CRC)
files: 0, directories: 0
fsck: 1 errors, 0 warnings
$ echo $?
1
$ bluefs-tool --dev demo.bad ls
ls failed: (5) Input/output error
```

`fsck` 只校验元数据（superblock 和日志），不校验文件内容；文件内容用
`sst_dump --command=check`。它也没有修复功能，只报告。

## 5. 导出

整卷导出，保持卷内的目录结构：

```console
$ bluefs-tool --dev demo.dev bluefs-export --out-dir out
db/000009.sst
db/CURRENT
db/IDENTITY
db/LOCK
db/MANIFEST-000005
db/OPTIONS-000007
db.wal/000008.log
```

按名字导出，`目录/名字` 和裸文件名都可以：

```console
$ bluefs-tool --dev demo.dev bluefs-export --out-dir one db/000009.sst 000008.log
db/000009.sst
db.wal/000008.log
```

- 裸文件名会在所有目录里找，只能有一个；有多个时报错并列出候选，这时写全 `目录/名字`。
- 导出的文件在 `<out-dir>/<目录>/<名字>`，所以库是 `out/db`，WAL 是 `out/db.wal`。
- 点名的文件不存在时返回 1。

导出的文件可以直接给 `sst_dump` 和 `ldb`：

```console
$ sst_dump --file=one/db/000009.sst --command=check
Process .../one/db/000009.sst
Sst file format: block-based
from [] to []
$ ldb --db=out/db get key42
vvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvvv
```

`ldb` 读的是 SST。WAL 文件在卷里是 envelope 格式，导出的是盘上的原始字节；想要普通格式的
WAL，先在卷上跑 `revert-wal-to-plain` 再导出。

反方向是 `bluefs-import --input-file <文件> --dest-file db/NAME`，往卷里写一个文件
（目录要已经存在）。

## 6. 改设备

给卷加一个 WAL 设备：

```console
$ bluefs-tool --dev demo.dev bluefs-bdev-new-wal --dev-target demo.wal --size 64M
WAL device added demo.wal
$ bluefs-tool --dev demo.dev --wal-dev demo.wal stat
wal: size 67108864, used 7340032, free 59768832
db: size 268435456, used 458752, free 267976704
journal: 69632 bytes
files: 7, 20491 bytes
$ bluefs-tool --dev demo.dev fsck
superblock: seq 2, block size 4096, journal of 0 bytes in 1 extents
the volume has a dedicated wal device, which was not given
fsck failed: (19) No such device
```

从这以后，每条命令都要带 `--wal-dev demo.wal`。

同类的命令还有：

| 命令 | 作用 |
| --- | --- |
| `bluefs-bdev-new-db --dev-target <路径> [--size <字节>]` | 加一个 DB 设备，主设备变成慢设备 |
| `bluefs-bdev-migrate --devs-source <路径>... --dev-target <路径>` | 把文件从一个设备迁到卷里已有的或新的设备 |
| `bluefs-bdev-expand` | 挂载并打印每个设备的大小；设备变大后下次挂载自然用上 |
| `revert-wal-to-plain` | 把 `db.wal` 里 envelope 格式的文件改写成普通格式 |

被替换下来的设备留着旧的 superblock 和数据，没有任何标记说明它已作废。所以卷要用它最后一次
写入时的设备组打开。

## 7. 其他命令

| 命令 | 作用 |
| --- | --- |
| `bluefs-super-dump`、`bluefs-log-dump` | 打印 superblock、逐条打印日志；不挂载卷 |
| `bluefs-files` | 所有文件的 JSON |
| `bluefs-stats`、`bluefs-bdev-sizes` | 每个设备在用的 extent |
| `bluefs-device-info` | 每个设备的 total / free / bluefs_used，JSON |
| `free-dump`、`free-score`、`free-fragmentation`、`free-fragmentation-histogram` | 分配器的空闲 extent 和碎片 |
| `bluefs-stats-reset` | 清掉卷选择器的历史 |

任何 BlueFS 配置项都可以用 Ceph 的名字传，例如 `--bluefs_replay_recovery=true`；完整的列表见
`bluefs/compat/common/ceph_context.h`。`bluefs-tool --help` 列出所有命令和选项。

## 8. 常见报错

| 报错 | 原因 |
| --- | --- |
| `... failed: (11) Resource temporarily unavailable` | 设备被另一个 BlueFS 打开着 |
| `... failed: (19) No such device`、`the volume has a dedicated wal device, which was not given` | 少给了设备 |
| `bluefs-tool: ...` 和 `Try 'bluefs-tool --help'.`，退出码 2 | 用法错误 |
| `the db device already holds a BlueFS volume ...: give --force to replace it` | `mkfs` 的目标上已经有卷 |
| `the db device has N bytes; the journal needs M` | `mkfs` 的设备太小 |
| WAL 文件比预期大 16 字节 | envelope 格式，见第 3 节 |
