# T133：应用缺口清零与 VFS 能力演进（选型与判据，起批前冻结）

日期：2026-12-29　　起批前冻结，读数出来不改本文判据数值。

## 0. 一句话

用户指令「把不支持的全部修了，让他们全部支持，vfs 也是我们自己的项目改了推上去，然后文件
系统可以增加一些了不要只有 littlefs」。T129–T132 累计登记的全部「未达成」项一次修完并复测；
VFS 上游独立仓 `ark_vfs`（自有项目）补齐 littlefs 权限/时间、把 `/proc` 从 5 个扁平只读文件重写为
Linux 风格层次树、新增 FAT12/16/32（读写）与 ext2（只读）两个文件系统驱动，改动推送上游并把
能力接进主仓；主仓同步 VFS 副本、给 littlefs 门面补 chmod/utimes/mtime、补齐 Linux ABI 层的
6 处缺口（utimensat NULL path、`LX_MAX_FD` 8→32、landlock v1 位图、`execve` 相对路径、
`O_TMPFILE`/打开中文件延迟删除、`ARKRTOS_USE_LINUX_THREAD=1` 实测），最后在 QEMU LA64 动态档
用原样本二进制把全部失败应用重跑为 exit 0。

## 1. 选型（缺口事实与根因）

### 1.1 逐条事实（只读复核，2026-12-29）

- **未达成应用清单（T129/T130/T131 读数）**：
  1. `dos2unix -n` / `unix2dos -n` exit 38：临时输出文件 `fchmodat`/`utimensat` 回 `-ENOSYS`
     （littlefs 无 chmod/utimes）。→ 本批给 littlefs 加权限位与 mtime（主仓 `arkrtos_fs` +
     `arkrtos_vfs_lfs` 桥；上游 `fsdrv/littlefs` 同步实现）。
  2. `lzop -k` exit 2：`can't copy file time/mode: Function not implemented`。→ 同上。
  3. `gzip -k` exit 2：`utimensat(-100, NULL, times)` 回 `-EFAULT`（`lx_copy_path` 对 NULL 路径）
     + `fchmod` `-ENOSYS`。→ utimensat path 为 NULL 时按 `futimens`（fd 路径）语义 + 同上。
  4. `bzip2 -k` exit 1：`bzip2: Function not implemented`（`fchmod`/`utimensat` 链路，非堆不足；
     T129 摘要里的 mmap -ENOMEM 是 4 MB 窗口时期读数，本批在 12 MB 窗口下先实测再定）。
  5. `xz --version`/`xz -k`/`xz -dc` exit 1：`Failed to enable the sandbox`，landlock
     `lx_landlock_create_ruleset` 对 `handled & ~SUPPORTED`（现只置 `READ_FILE|WRITE_FILE` 两位）
     回 `-EINVAL`，而 xz 传 v1 全 13 位（0x1FFF）。→ `LX_LL_FS_SUPPORTED` 扩为 v1 全 13 位，
     但只对 READ/WRITE 两位执法、其余「接受并记账、不执法」（写进诚实边界）。
  6. `cpio -o` exit 1：busybox sh `fcntl(F_DUPFD_CLOEXEC, 10)` 回 `-ENFILE`/`-EINVAL`
     （`LX_MAX_FD=8`）。→ `LX_MAX_FD` 8→32（同步 `F_DUPFD`、`RLIMIT_NOFILE`、select nfds、
     相关注释与宿主冻结断言）。
  7. `cpio -it` exit 127：`lx_execve()` 未对相对路径做 cwd 归一（`lx_execveat` 已做）。→
     `lx_execve` 先 `lx_copy_path` 再 `lx_dirfd_check(AT_FDCWD)` 归一。
  8. `ed -s` exit 1：`O_TMPFILE` 未支持（走目录分支 `-EISDIR`），回退 `O_CREAT|O_EXCL` + `unlink`
     又因 fd 按路径解析而在 `write/read` 失败。→ 支持 `O_TMPFILE`（建隐藏名文件 + fd 标记
     unlinked，关闭时删），并支持「unlink 一个仍有打开 fd 的路径」的延迟删除（改名隐藏 + 标记）。
  9. `lz4 -dc` exit 22、`pigz -k` / `pigz -dc`、`zstd -dc` exit 104：`clone3`/`clone` 的
     `CLONE_THREAD` 形态（线程池）/`madvise`/`rt_sigaction` 报错。→ 构建加
     `-DARKRTOS_USE_LINUX_THREAD=1` 实测；暴露的真实缺口在本批补齐（以实测为准登记 §1.3/§4）。
  10. `ps --version` exit 47（`libproc2` 初始化读 `/proc` 失败）、`vmstat` exit 1、
      `pgrep` exit 1、`netstat -r` exit 1（`/proc/net/route` 不存在）、`ifconfig -a` exit 1
      （`/proc/net/dev` 不存在）：VFS `/proc` 只有 5 个扁平只读文件、没有 `/proc/<pid>` 层次、
      没有 `/proc/net`。→ 上游 `ports/arkrtos/ark_vfs_procfs.c` 重写为层次树（见 §1.2 第 3 条）。
- **ark_vfs 仓现状**：HEAD `2a0a6eb`（含 `third_party/littlefs 2.9.3`：有 `lfs_setattr/lfs_getattr`，
  `cfg->attr_max = ARK_LFS_ATTR_MAX = 64`；`lfs_drv_stat` 填 `mtime=0`/默认 mode、vtable 的
  chmod/chown/utimes 为 NULL；`fsdrv/` 下只有 `littlefs`）。主仓 `kernelsrc/components/ark_vfs`
  是 `tools/sync_ark_vfs.py` 的 sync 副本（`COPY_MAP` 只含 `include`/`src`/`ports/arkrtos`，
  **不含 `fsdrv/`**），主仓运行时 littlefs 走 `kernelsrc/src/arkrtos_fs.c` +
  `kernelsrc/src/arkrtos_vfs_lfs.c` 桥（直接调 `kernelsrc/fs/littlefs/lfs.c`）。
- **主仓 VFS 链路**：`arkrtos_vfs_chmod/app_chmod/app_utimes` → `ark_vfs_chmod/utimes` →
  littlefs 桥 fsdrv vtable（现 chmod/utimes 为 NULL）；`arkrtos_fs.c` 未见 chmod/utimes 入口，
  需新增门面函数并让桥调用。
- **Linux ABI 层关键点位**：`LX_MAX_FD (8u)`（arkrtos_linux_abi.c 约 1120 行）；`lx_landlock_*`
  与 `LX_LL_FS_SUPPORTED`；`lx_execve()` 与 `lx_execve_core()`；`lx_openat2_parse_how` flags
  白名单（无 `O_TMPFILE`）；`lx_open_core` / `lx_fd_release` / `lx_unlinkat_core`；
  `utimensat`（`path==NULL` 时 `lx_copy_path` 回 `-EFAULT`，`path[0]==0` 才走 fd 路径）。
- **冻结断言需随语义修正**（`kernelsrc/tests/test_linux_abi_host.c`）：`F_DUPFD(b, 11)` 回
  `-T_EINVAL`（现 4371-4372 行，改为成功回 11 + 超上限 `-EINVAL`）；`utimensat(-100, NULL, ...)`
  回 `-T_EFAULT`（现 14143 行，改为 futimens 语义）；`fchmod` 在无 chmod 回调的桩 fsdrv 上回
  `-ENOSYS`（现 14172 行，保留为无能 FS 断言，另加 littlefs/桥可 chmod/utimes 的断言）。
- **样本与工具**：样本签名副本沿用 `t129/signed`、`t130/signed`、`t131/signed`（原件 Debian 官方
  loong64 包，不重编译不改字节；sha256 见 T129/T130/T131 判据）；构建参数沿用 T132（见 §2.1）
  另加 `-DARKRTOS_USE_LINUX_THREAD=1`。

### 1.2 选型结论与诚实边界

1. **littlefs 权限与时间**：在 littlefs 2.9.3 上定义一个自定义属性（`lfs_setattr/lfs_getattr`，
   类型号留 `0x41`，数据 8 字节：magic(2) + mode(2) + mtime(4)），文件/目录通用；未写属性的条目
   读回默认权限位与 `mtime=0`（保持「不存时间 = 0」口径）。`chmod` 只改权限位（保留 mtime），
   `utimes` 只改 mtime（保留权限位），均在原属性上读改写。**只做报告与持久化，不做访问控制**
   （VFS 层没有权限检查，与既有口径一致）。主仓侧 `arkrtos_fs` 加 `chmod/utimes/stat_meta`
   三个门面入口，`arkrtos_vfs_lfs` 桥给 vtable 填 `chmod`/`utimes` 回调、`lfs_stat` 填权限位与
   mtime；上游 `fsdrv/littlefs` 用同一属性编号与布局（两边各自可独立工作，不共享代码）。
2. **stat 权限位**：桥与上游驱动 `stat` 都把 `ARK_S_PERM` 各位如实报出（`chmod` 后 stat 看得见），
   默认权限沿用 `ARK_S_DEFAULT_FILE`/`ARK_S_DEFAULT_DIR`（见 `ark_vfs_config.h`）。
3. **/proc 层次树（上游 `ports/arkrtos/ark_vfs_procfs.c` 重写）**：保留既有 5 个扁平文件路径
   （`/proc/version`、`/proc/uptime`、`/proc/meminfo`、`/proc/cpuinfo`、`/proc/tasks`），新增：
   - 目录：`/proc/<pid>`（每个任务/进程一个数字目录）、`/proc/self`（指向当前任务的别名）、
     `/proc/sys`、`/proc/sys/kernel`、`/proc/net`；
   - 每个 `/proc/<pid>`：`stat`（至少 52 个空格分隔字段，首字段 pid、第 2 字段 comm）、
     `status`（`Name:`、`Pid:`、`PPid:`、`State:`、`VmRSS:` 等键值行）、`comm`、`cmdline`
     （NUL 结尾）、`maps`（空或最小占位，允许读空）；
   - 新增全局文件：`/proc/stat`（`cpu ` 行与 `processes`/`procs_running`）、`/proc/loadavg`、
     `/proc/vmstat`、`/proc/filesystems`（含 `lfs`、`fat`、`ext2`、`procfs`、`devfs` 名称、
     已挂载项带 `nodev` 与否）、`/proc/mounts`（逐挂载点 `dev mountpoint fstype rw/ro 0 0`）、
     `/proc/uptime` 已有；
   - `/proc/sys/kernel/{osrelease,ostype,version,hostname,pid_max}`（hostname 沿用 `arkrtos`）；
   - `/proc/net/dev`（至少 lo 行 + 收发计数，按 lwip 统计可读则读数，不可读写 0）、
     `/proc/net/route`（表头行；有默认路由则一行）、`/proc/net/tcp`、`/proc/net/udp`（表头行）。
   - 进程/任务来源：优先经进程源钩子（由主仓 Linux ABI 层注册，提供 pid/comm/ppid/state 等），
     没有注册源时退化为 `arkrtos_task_table` 视图；不引入对被端口层不可见的内核内部符号。
   - 所有 `/proc` 文件只读（`chmod`/`utimes`/写返回 `ARK_E_ROFS` 或 `ARK_E_NOSYS`，见判据）。
4. **新增文件系统（上游 `ark_vfs` `fsdrv/`，各带独立宿主测试）**：
   - **FAT12/16/32（`fsdrv/fat/ark_vfs_fat.{c,h}`，fsdrv 名 `"fat"`）**：块后端上的只读/读写
     完整驱动——挂载（BPB 解析、FAT12/16/32 与簇链）、`stat/open/read/write/seek/opendir/readdir/
     closedir/create/unlink/mkdir/rename/truncate`；文件名 8.3 读写、长文件名（LFN）可读；
     提供 `format`（FAT12/16/32 自动按卷大小选，最低 FAT12/FAT16）供宿主测试与 QEMU 演示；
     不支持 LFN 写（写时截短为 8.3，诚实边界）、不支持 exFAT。
   - **ext2（`fsdrv/ext2/ark_vfs_ext2.{c,h}`，fsdrv 名 `"ext2"`，只读）**：挂载（超级块、
     块组/描述符、inode 读）、`stat/open/read/seek/opendir/readdir/closedir`；支持直接块与
     一/二/三级间接块；只读（任何写/创建/删除/改名返回只读错误）。
   - 两个驱动都在 `ark_vfs` 仓内实现并跑宿主测试，随后由 `tools/sync_ark_vfs.py` 扩 `COPY_MAP`
     同步到主仓 `kernelsrc/components/ark_vfs/fsdrv/{fat,ext2}`（**不加 littlefs**，主仓 littlefs
     走自己的 `arkrtos_fs`），并在主仓 `arkrtos_vfs` 给 FAT 挂载入口与 QEMU 演示（见下条）。
5. **主仓 FAT/ext2 挂载与 QEMU 演示**：`arkrtos_vfs.c` 暴露 FAT/ext2 挂载函数（由内核 VFS
   初始化或测试入口调用），`board/qemu_loongarch64/drvblk.c` 新增第二块 RAM 盘 `ram1`
   （4 MB，可读写字节语义），启动自证里对 `ram1` 格式化 FAT16、挂载 `/mnt/fat`、写一个文件并
   读回比对、`ls /mnt/fat` 可见；ext2 只做宿主测试（不占 QEMU 几何，诚实登记为只 QEMU 的 FAT
   演示 + 宿主 ext2 全量测试）。
6. **Linux ABI 修复**（`kernelsrc/src/arkrtos_linux_abi.c`）：
   - `utimensat(dirfd, NULL, times, flags)`：按 `futimens`（用 fd 路径解析）语义；`times==NULL`
     用当前时间、`UTIME_OMIT` 仅校验存在、`UTIME_NOW` 写当前时间（保持 T131 既有逻辑）。
   - `LX_MAX_FD` 8→32：`lx_fd_dup_least`（`F_DUPFD`/`F_DUPFD_CLOEXEC`）允许选到 ≤31；
     `RLIMIT_NOFILE` 软硬限随之为 32；`select` `LX_SEL_NFD` 同步；`s_proc` 静态表随之增大
     （约 +25 KB .bss，确认内核 RAM 预算仍够，实测为准）。
   - landlock：`LX_LL_FS_SUPPORTED = 0x1FFF`（v1 全 13 位，含 EXECUTE/READ_DIR/REMOVE_*/MAKE_*/
     MAKE_SYM 等），`create_ruleset` 对 v1 全位接受不报 `-EINVAL`；**只对 `READ_FILE`、`WRITE_FILE`
     两位实际执法**，其余位「接受并记账、不执法」（诚实边界，宿主断言要覆盖这层语义）。
   - `lx_execve()`：先拷贝路径，再按 `lx_dirfd_check(LX_AT_FDCWD, path, ...)` 做 cwd 归一，再
     传 `pre_path` 进 `lx_execve_core`（与 `execveat` 一致）。
   - `O_TMPFILE`：识别 `__O_TMPFILE`（0x400000）与 `O_DIRECTORY` 组合（glibc 传
     `O_RDWR|O_DIRECTORY|0x400000`）；在目标目录建隐藏名文件（如 `.tmpXXXXXX` 形态，用 pid+序号
     生成），fd 标记 `unlinked`，关闭时删除（写/读/stat/truncate 按 fd 路径照常工作）。
     「unlink 一个仍有打开 fd 的路径」：不立即从 VFS 删，改为改名到隐藏名（同目录）并把打开 fd
     的路径改成隐藏名，最后一个引用释放时删除；没有打开 fd 时按原路径直接删。隐藏名生成有界
     （目录项可写时可行），空间不足时如实回错。
   - 线程：`-DARKRTOS_USE_LINUX_THREAD=1` 打开后按实测结果补齐 `clone3 CLONE_THREAD` 路径的
     实际缺口（lz4/pigz/zstd 目标：`lz4 -dc`、`zstd -dc`、`pigz -k`/`-dc` exit 0）。
7. **不做的（诚实边界）**：不声称真机、不声称 100%；不做访问控制（权限位只报告不拦截）；
   不做 exFAT、不做 ext2 写；landlock 只执法读写两位；`/proc` 不提供完整内核 `/proc/sys` 可调项
   （只读展示）；不改发行版二进制；不改板级默认窗口、不改 `genboard.py` 默认、不改门禁脚本与
   覆盖率基线、不改档位集合；不新建分支、逐文件 `git add`、只推 `origin master`；全量
   `ci_gate`/`coverage_gate.py` 须用户明确许可。

### 1.3 勘误（实现与实测后登记；不改 §2 判据数值）

（待实现后填写）

## 2. 判据（正向 + 反假绿，数值冻结）

1. **构建与几何自证**：动态档镜像按 T132 同一组参数重编（`WIN_VA=0x120000000`、
   `APP_SIZE=12 MB`、`ARKRTOS_USE_DYNLOAD=1`、`ARKRTOS_LINUX_ABI_SYSSTAT=1`、
   `ARKRTOS_USE_PAGING_FILEMAP=1`、`ARKRTOS_USE_PAGING_DEMAND=1`、`ARKRTOS_USE_LINUX_SCHED=1`、
   `ARKRTOS_USE_LWIP=1`、`ARKRTOS_USE_LINUX_SOCKET=1`、`ARKRTOS_USE_LINUX_FORK=1`、
   `ARKRTOS_USE_LINUX_FUTEX=1`、`ARKRTOS_USE_LINUX_SELECT=1`、`ARKRTOS_USE_USHELL_ISO=0`、
   `ARKRTOS_USE_PAGING_COW=1`、`ARKRTOS_ELF_INTERP_ROOT` 指卷根、`ARKRTOS_ELF_INTERP_BASE =
   窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE = 0x80000`；**另加
   `-DARKRTOS_USE_LINUX_THREAD=1`**）：0 Warning、`EXIT=0`；
   `tools/kconfig/genboard.py --board qemu_loongarch64 --check` 输出 `is up to date`（生成头
   `ARKRTOS_PAGING_APPS_MAX` 仍为 `4u`）；同参数短 boot 串口含
   `[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] blk ram1 found=1`、
   `[FS] format rc=0`、`[FS] vfs_init rc=0`、FAT 挂载与读写回比对成功日志（`fat` 自证行）、
   `[FS] PASS`。
2. **ark_vfs 独立仓（自有项目）测试全过**：`sh tests/run_host_tests.sh`、
   `sh ports/arkrtos/tests/run_port_tests.sh`、`sh fsdrv/littlefs/tests/run_littlefs_tests.sh`、
   `sh fsdrv/fat/tests/run_fat_tests.sh`、`sh fsdrv/ext2/tests/run_ext2_tests.sh` 五个脚本
   全部退出码 0（0 failed）；其中新增断言覆盖：
   - littlefs：chmod 0o600 后 `stat` 权限位=0600 且 mtime 原值不变；utimes(0x12345678) 后
     `stat` mtime 相等且权限位保留；重复设定保留另一字段；卸载重挂后仍保持（持久化）；
     `stat` 默认权限位为 `ARK_S_DEFAULT_FILE`/`ARK_S_DEFAULT_DIR`、默认 mtime=0；`chmod`/`utimes`
     对目录同样生效。
   - FAT：FAT12/FAT16/FAT32 三种卷各自 format→mount→mkdir→写文件→读回→truncate→rename→
     unlink→重挂仍可读；LFN 名可读；目录 readdir；写满/坏簇报错不崩溃。
   - ext2：挂载只读、readdir、stat（size/mode）、读文件（含 >12 个直接块与间接块）、
     写/创建/删除返回只读错误、坏超级块报错。
   - procfs（port 测试）：`/proc` 含 `self`、`net`、`sys` 与至少一个数字目录；`/proc/self/stat`
     至少 52 字段；`/proc/self/status` 含 `Name:`/`Pid:`/`PPid:`/`State:`；`/proc/self/cmdline`、
     `/proc/self/comm` 可读；`/proc/stat`、`/proc/meminfo`、`/proc/filesystems`、`/proc/mounts`、
     `/proc/net/dev`、`/proc/net/route`、`/proc/sys/kernel/osrelease` 可读且关键行存在；
     对 `/proc/version` 的 `chmod`/写入被拒。
3. **主仓 littlefs 能力链路（宿主断言）**：`test_linux_abi_host.c` 三档 `linuxabi`/
   `linuxabifork`/`linuxabifutex` 均 `0 failed`、条数只增不减（不低于 T132 读数
   14 630 / 17 319 / 15 830）；新增/更新断言至少覆盖：
   - `utimensat(-100, NULL, times, 0)` 按 futimens 语义（有效 fd 成功、坏 fd `-EBADF`/`-EINVAL`）；
   - `F_DUPFD(b, 11)` 成功返回 11（旧断言改为成功）、`F_DUPFD(b, LX_MAX_FD+3)` `-EINVAL`、
     `F_DUPFD_CLOEXEC(b, 10)` 成功；
   - `LX_MAX_FD=32`：打开 32 个后再开回 `-ENFILE`，`RLIMIT_NOFILE` 回 32；
   - landlock：v1 位图 `0x1FFF` 的 `create_ruleset` 成功（旧 `-EINVAL` 语义消失）、
     `READ_FILE`/`WRITE_FILE` 仍执法、未执法位只记账不拦截；
   - `execve` 相对路径按 cwd 归一（找不到仍 `-ENOENT`）；
   - `O_TMPFILE`：打开后写/读/stat 可用、目录不出现目录项、close 后文件消失；
     unlink 打开中路径后原 fd 仍可写、close 后路径消失；
   - 无 chmod/utimes 回调的桩 fsdrv 仍回 `-ENOSYS`（保留既有语义）。
4. **Boot A / Boot B 应用复测（全部此前未达成项，每条退出码 0、`enosys=0`、`efault=0`）**：
   - 压缩/文本（Boot A 样本沿用 T129/T130/T131）：
     `bzip2 -k /mnt/ram/t_bz.txt` → 0 且生成 `t_bz.txt.bz2`；
     `xz --version` → 输出含 `xz (XZ Utils)`；
     `xz -k /mnt/ram/t_xz.txt` → 0 且生成 `t_xz.txt.xz`；`xz -dc /mnt/ram/t_xz.txt.xz` → 输出含 `xz-ok`；
     `zstd -dc /mnt/ram/t_zs.txt.zst` → 输出含 `zstd-ok`；
     `gzip -k /mnt/ram/t_gz.txt` → 0 且生成 `t_gz.txt.gz`；
     `lz4 -dc /mnt/ram/t_lz.txt.lz4` → 输出含 `lz4-ok`；
     `pigz -k /mnt/ram/t_pg.txt` → 0 且生成 `t_pg.txt.gz`；
     `lzop -k /mnt/ram/t_lzo.txt` → 0 且生成 `t_lzo.txt.lzo`；
     `dos2unix -n /mnt/ram/crlf.txt /mnt/ram/lf.txt` → 0 且后续 `xxd -p /mnt/ram/lf.txt` 含 `610a620a`；
     `unix2dos -n /mnt/ram/lines.txt /mnt/ram/dos.txt` → 0 且后续 `xxd -l 8 /mnt/ram/dos.txt` 含 `0d0a`；
     `cpio -o`（busybox sh：`cd /mnt/ram; ./cpio -o -H newc < cpiolist > x.cpio`）→ 0；
     `cpio -it`（`cd /mnt/ram; ./cpio -it < x.cpio`）→ 0 且输出含 `lines.txt`；
     `ed -s /mnt/ram/lines.txt < /mnt/ram/ed.script` → 0 且 `ed.out` 含 `apricot`（`grep apricot /mnt/ram/ed.out` 输出 `apricot`）。
   - 进程/网络（Boot B）：`ps --version` → 含 `procps-ng 4.0.8`；`ps` → 0 且有任务行；
     `vmstat` → 0；`pgrep init`（或 `pgrep` 对真实 comm）→ 0 有输出；
     `netstat -r` → 0 无 `/proc/net/route` 报错；`ifconfig -a` → 0；`free` → 0；`uptime` → 0。
   - 回归（原已过项抽检）：`flex --version`、`bison --version`、`xxd -l 4`、`time --version` 仍 exit 0。
5. **新增 FS 与 VFS 能力的 QEMU 证据**：短 boot 串口含 FAT 自证（`format` → 挂载 `/mnt/fat` →
   创建 `hi.txt` 写内容 → 读回比对相等 → `ls /mnt/fat` 出现 `hi.txt`）；主仓 `/proc` 层次在
   QEMU 下可读（`ls /proc` 含 `self`/`net`/`sys`/数字目录，`cat /proc/self/stat` 首字段为数字、
   字段数 ≥ 52，`cat /proc/filesystems` 含 `fat`/`ext2`/`lfs`）；ext2 只做宿主测试（诚实登记，
   QEMU 不演示）。
6. **反假绿（至少 2 条）**：`exec /mnt/ram/xz --version`（去 `LD_LIBRARY_PATH`）→ `exit code 127`；
   `chmod 600 /proc/version`（对只读 procfs 写权限）→ 非 0 且报拒绝（不得静默成功）；
   不得挂死、不得静默成功。
7. **局部检查**：改动/新增 TU 过 `tools/warn_gate.py` 输出 `WARN-GATE OK`（0 Warning）；
   `tools/kconfig/genboard.py --board qemu_loongarch64 --check` 通过；
   `tools/stack_guard_gate.py` PASS（环境适配如实登记）；`ci_gate.check_encoding_eol()`、
   `ci_gate.check_doc_index()` 通过；`tools/sync_ark_vfs.py --check` 无漂移；
   全量 `ci_gate`/`coverage_gate.py` 未跑（须用户明确许可）。
8. **提交流程**：主仓冻结提交只含本判据 + 两个 README 索引；`ark_vfs` 上游改动独立提交并
   推送 `origin master`；主仓实现提交只含实现/测试/同步副本/配置重新生成；回填提交含 §4 +
   已知限制 zh/en + 路线图 1 行 + 欠账盘点（blob 法）；两仓逐文件 `git add`，只推 `origin master`。

## 3. 交付物

- 本判据冻结文档 + `docs/README.md`/`docs/README.en.md` 索引行（先推 gitee 冻结）。
- `ark_vfs` 上游：littlefs chmod/utimes/mtime、层次 `/proc`、`fsdrv/fat`、`fsdrv/ext2`、
  各自测试与文档（README/CHANGELOG/docs/fsdrv.md），推送 `origin master`。
- 主仓：`tools/sync_ark_vfs.py` 扩展与同步副本；`arkrtos_fs`/`arkrtos_vfs_lfs` 能力、VFS FAT/ext2
  挂载入口、`drvblk.c` `ram1`、`arkrtos_linux_abi.c` 六处修复、`test_linux_abi_host.c` 断言更新。
- 局部验证读数（临时件不入库）：动态档镜像构建、Boot A/B 复测、反假绿、宿主测试与告警门禁、
  编码/换行/索引检查。
- 回填：本判据 §4；`docs/已知限制.md`/`.en.md`；`docs/Linux二进制100%兼容-口径与路线图.md` 1 行；
  `docs/Linux可执行文件兼容-系统调用ABI.md`/`.en.md`；`docs/VFS路径命名空间.md`；`docs/欠账盘点.md`
  （blob 法）；`ark_vfs` 仓 README/CHANGELOG。

## 4. 实现附记（读数后填写，不改 §2 判据数值）

（待实现后填写）
