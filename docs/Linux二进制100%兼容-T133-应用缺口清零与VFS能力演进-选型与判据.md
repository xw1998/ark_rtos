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

1. **构建窗口偏离（§2.1 写 `APP_SIZE=12 MB`）**：实测探针头把窗口扩到 512 MB
   （`ARKRTOS_QEMU_APP_SIZE 0x20000000`、`ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"`、
   `ARKRTOS_ELF_INTERP_BASE = 窗口基址 + 0x00280000`、`ARKRTOS_ELF_INTERP_SIZE 0x80000`），栈 768 KB、
   argv 192 KB 保持；xz 5.8.5 总 VA 需求约 273 MB，先试 256 MB 窗口仍 `-ENOMEM`，512 MB 通过
   （`WIN_TOP 0x140000000`、`ARGV_START 0x13FFD0000`、`STACK_BOTTOM 0x13FF10000`、
   `EXEC_TOP 0x13FF0E000`，帧池 4096 帧/16 MB）。构建另加 `-Os` 与 `-DARKRTOS_USE_LINUX_THREAD=1`。
2. **板级几何**：`CHIP_RAM_SIZE` 16 MB→20 MB（新增 `ram1` 4 MB FAT 卷后 16 MB 档放不下第二块
   4 MB 卷数组；20 MB 时 `__ram_end = 0x01800000`，第三条 PS=22 映射覆盖 16–24 MB，余量约 2.8 MB）；
   `ARKRTOS_PAGING_APPS_MAX` 仍 `4u`。
3. **VFS 配置**：Kconfig 新增 `ARKRTOS_USE_VFS_FAT`/`ARKRTOS_USE_VFS_EXT2`（默认 n），
   qemu_loongarch64 板打开两档；上游 `ark_vfs` 默认 `ARK_VFS_MAX_MOUNTS` 4→8（提交 `4133cab`）。
4. **landlock 池容量（实测根因）**：xz 5.8.5 单进程连续 3 次 `landlock_create_ruleset`（v1 全 13 位），
   原 `LX_LL_MAX=2` 第 3 次回 `-ENFILE`（xz 报 `Failed to enable the sandbox` exit 1）→ `LX_LL_MAX` 2→8、
   `LX_LL_LAYER_MAX` 3→8，v1 位图 `0x1FFF` 全接受、只对 `READ_FILE`/`WRITE_FILE` 执法，其余位记账不执法；
   `add_rule`/`restrict_self` 语义与 fork 继承不变。
5. **只读 `SIOCGIF*` ioctl 族新增**（ifconfig 需要）：`SIOCGIFCONF`/`SIOCGIFFLAGS`/`SIOCGIFADDR`/
   `SIOCGIFDSTADDR`/`SIOCGIFBRDADDR`/`SIOCGIFNETMASK`/`SIOCGIFMTU`/`SIOCGIFHWADDR`/`SIOCGIFTXQLEN`/
   `SIOCGIFMAP`，lo 固定 127.0.0.1/8、`UP|LOOPBACK|RUNNING`、mtu 65536、txqueuelen 1000；未实现 `SIOCSI*`
   写 ioctl（回 `-ENOTTY`），lo 的 peer/broadcast 回 `-EADDRNOTAVAIL(99)`。
6. **§2.4 pgrep 取真实 comm**：用 `pgrep task1`（未用 `pgrep init`；内核任务 comm 为 `task1..task20`，
   输出 `1, 11..19`，exit 0）。
7. **上传口径**：`arkrtos_shell_fs.c` `FS_PUT_CHUNK=256`（ack 0x06/0x15）；Boot A 43 项 PUT 共
   9 787 997 B，Boot B 15 项 PUT 共 6 420 380 B。
8. **启动夹具既有噪声（非本批判据）**：每次启动内核夹具固定报 36 条 `FAIL` 文本（`[fork]` 29、
   `[sec]` 5、`[sched]` 1、`[dup]` 1），T131/T132 基线即有；Boot A 串口 `FAIL` 检索到的唯一一行是反假绿
   `chmod: FAILED (-9: read-only)`（Ark shell 只回字符串、无退出码，属拒绝成功）。
9. **短 boot FAT/`/proc` 自证细节**：`[FS] blk ram1 found=1 init=1 size=4194304`、`[FS] fat format rc=0`、
   `[FS] fat mount rc=0`、`[FS] fat write rc=0 read rc=0 len=7 -> match`、`[FS] ls /mnt/fat` 含 `hi.txt size=7`、
   交互 `cat /mnt/fat/hi.txt` 输出 `fat ok`；`ls /proc` 含 `version/uptime/meminfo/cpuinfo/tasks/stat/
   loadavg/vmstat/filesystems/mounts/self/net/sys` 与 17 个数字目录（1..17）；`/proc/self/stat` 53 字段；
   `/proc/filesystems`（61 B）含 `nodev procfs/devfs/ldrvfs` 与 `ramfs/lfs/fat/ext2`。
10. **ext2 只宿主测试**（QEMU 无 ext2 卷，§2.5 已允许）。
11. **stack_guard 环境故障如实登记**：`tools/stack_guard_gate.py` 唯一失败
    `FAIL: D RV32 ON 编不过 arkrtos_port.c：`，因本机 RV32 fallback 编译器启动即 rc=127；按 §2.7 环境适配
    登记，不绕过门禁、不改判据（与 T132 经进程树外启动编过不同）。
12. **`-DARKRTOS_USE_LINUX_THREAD=1` 实测**：lz4/pigz/zstd 的 `CLONE_THREAD` 线程池路径打开后三条均
    exit 0，未暴露需再补的缺口。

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

### 4.1 实现改动

- **ark_vfs 上游（独立仓 `ark_vfs`，已推 `origin master`）**：`2a0a6eb` 之后 3 提交——`0482e38`
  （FAT12/16/32 与只读 ext2 两个 fsdrv、littlefs chmod/utimes 自定义 attr、层次 `/proc` + procfs 进程源钩子）、
  `1c35d2c`（core 无状态 `write_at` 回调与单一身份 chown 规则）、`4133cab`（默认 `ARK_VFS_MAX_MOUNTS` 4→8）。
  新增 `fsdrv/fat/ark_vfs_fat.{c,h}`、`fsdrv/ext2/ark_vfs_ext2.{c,h}` 及各自 `tests/`；`ports/arkrtos/
  ark_vfs_procfs.c` 重写为层次树（`/proc/<pid>/{stat,status,comm,cmdline,maps}`、`/proc/self`、
  `stat/loadavg/vmstat/filesystems/mounts`、`sys/kernel/{osrelease,ostype,version,hostname,pid_max}`、
  `net/{dev,route,tcp,udp}`，无进程源时退回任务表视图）。
- **主仓同步副本**（`tools/sync_ark_vfs.py` 扩 `COPY_MAP` 加 `fsdrv/fat`/`fsdrv/ext2`，`VENDOR.md` 记源 commit
  `4133cabb35aa26bc168ecc8da6618fc5930c6385`、同步日期 2026-12-29、16 文件）：
  `kernelsrc/components/ark_vfs/{include,port,fsdrv/fat,fsdrv/ext2}`；`fsdrv/littlefs` 不同步（主仓走自己的
  littlefs 桥）。
- **主仓 littlefs 权限/时间**：`kernelsrc/src/arkrtos_fs.c` 新增 chmod/utimes/stat_meta 门面与自定义 attr
  读写（magic + mode + mtime 共 8 字节，只报告不拦截）；`kernelsrc/src/arkrtos_vfs_lfs.c` 桥填 chmod/utimes
  回调、`stat` 报权限位与 mtime；`kernelsrc/include/arkrtos_fs.h`/`arkrtos_vfs.h` 声明。
- **主仓 VFS FAT/ext2 挂载与 QEMU `ram1`**：`kernelsrc/src/arkrtos_vfs.c` 新增 FAT/ext2 挂载入口
  （`ARKRTOS_USE_VFS_FAT`/`ARKRTOS_USE_VFS_EXT2` 守卫）；`board/qemu_loongarch64/drvblk.c`/`.h` 新增第二块
  4 MB RAM 盘 `ram1`；`example/qemu_loongarch64/main.c` 启动自证对 `ram1` 格式化 FAT16、挂 `/mnt/fat`、
  写 `hi.txt` 读回比对；`Kconfig.features`/`Kconfig.qemu_loongarch64`/`qemu_loongarch64_defconfig`、
  `board/qemu_loongarch64/arkrtos_board_config.h`（genboard 重新生成，`CHIP_RAM_SIZE` 20 MB）与其余 example
  Makefile/uvprojx/sources.mk 同步开关。
- **Linux ABI 修复**（`kernelsrc/src/arkrtos_linux_abi.c`，+596/−24 行）：`utimensat` NULL 路径走 fd 路径；
  `LX_MAX_FD` 8→32（`F_DUPFD`/`F_DUPFD_CLOEXEC`、`RLIMIT_NOFILE`、select）；landlock `LX_LL_MAX` 2→8、
  `LX_LL_LAYER_MAX` 3→8、`LX_LL_FS_SUPPORTED 0x1FFF`（只执法 READ/WRITE）；`lx_execve` 相对路径按 cwd 归一；
  `O_TMPFILE`（隐藏名 + fd 标记 unlinked，close 删）与打开中文件 unlink 延迟删除；`SIOCGIF*` 只读 ioctl 族与
  `LX_EADDRNOTAVAIL 99`。
- **port/测试**：`kernelsrc/port/loongarch/la64/arkrtos_port.c`、`kernelsrc/include/arkrtos_features.h` 配套；
  `kernelsrc/tests/test_fs_host.c`/`test_vfs_lfs_host.c`/`test_linux_abi_host.c` 新增 T133 断言（littlefs
  chmod/utimes/持久化、utimensat NULL、F_DUPFD、`LX_MAX_FD=32`、landlock `0x1FFF`、execve 相对路径、
  `O_TMPFILE`/延迟删除、`SIOCGIF*` 等），条数只增不减。
- 工具：`tools/kconfig/genboard.py`（T133 板级项）、`tools/sync_ark_vfs.py`（`COPY_MAP` 扩展）。

### 4.2 提交链

- 判据冻结 `52ef26a` → 实现提交 → 回填（本提交）。ark_vfs 上游：`0482e38`、`1c35d2c`、`4133cab`（已推）。

### 4.3 构建与几何自证

- 动态档镜像按 §2.1 参数 + §1.3 第 1 条探针头与 `-Os` 重编：`EXIT=0`、`grep -cE "warning: |error: "` = 0。
- `tools/kconfig/genboard.py --board qemu_loongarch64 --check`：`is up to date`（rc 0），生成头
  `ARKRTOS_PAGING_APPS_MAX` 为 `4u`。
- `tools/sync_ark_vfs.py --check`：`未变 16 个 / 新增 0 / 更新 0 / 删除 0`，一致（rc 0）。
- 同参数短 boot（DONE 4.1s）串口：`[FS] blk ram0 found=1 init=1 size=12582912 erase=4096`、`[FS] format rc=0`、
  `[FS] vfs_init rc=0`、`[FS] write rc=0 read rc=0 len=17 -> match`、`[FS] cap write rc=0 bytes=655360 read
  len=655360 -> match`、`[FS] blk ram1 found=1 init=1 size=4194304`、`[FS] fat format rc=0`、
  `[FS] fat mount rc=0`、`[FS] fat write rc=0 read rc=0 len=7 -> match`、`[FS] ls /mnt/fat: hi.txt size=7`、
  `[FS] ls /proc`（`self`/`net`/`sys` + `1..17` 数字目录）、`[FS] proc entries self=1 net=1 sys=1 pid=1`、
  `[FS] /proc/self/stat rc=0 fields=53`、`[FS] /proc/filesystems rc=0 fat=1 ext2=1 lfs=1`、`[FS] PASS`；
  交互 `cat /mnt/fat/hi.txt` → `fat ok`；`/proc/filesystems` 61 B。
- ext2 仅宿主测试（QEMU 不演示）。

### 4.4 ark_vfs 独立仓五脚本（全部 rc 0）

- `tests/run_host_tests.sh`：`ark_vfs tests: 322 checks, 0 failures`
- `ports/arkrtos/tests/run_port_tests.sh`：`port tests: 195 checks, 0 failures`（含 `/proc` 层次树断言）
- `fsdrv/littlefs/tests/run_littlefs_tests.sh`：`littlefs tests: 204 checks, 0 failures`
- `fsdrv/fat/tests/run_fat_tests.sh`：`fat tests: 505 checks, 0 failures`
- `fsdrv/ext2/tests/run_ext2_tests.sh`：`128 checks, 0 failures`

### 4.5 主仓宿主断言（32 位 mingw gcc）

- `linuxabi` 15 235 checks / 0 failed、`linuxabifork` 17 906 checks / 0 failed、`linuxabifutex` 16 435 checks /
  0 failed（均不低于 T132 读数 14 630 / 17 319 / 15 830）；另 `linuxabi64sock` 24 361 checks / 0 failed、
  `linuxabisocket` 24 844 checks / 0 failed；`test_fs_host` 两档（fs / fsnofs）rc 0。

### 4.6 Boot A 读数（28 cases，耗时 1776.4 s；43 项 PUT 9 787 997 B）

27 条正向全部 exit 0、`enosys=0 efault=0`；另 1 条反假绿 127、1 条只读拒绝。下表 `handled` 为每命令后
`lxstat` 读数：

| 命令（`LD_LIBRARY_PATH=/mnt/ram`，前缀省略） | 退出码 | handled | 输出与产物核对 |
|---|---|---|---|
| `/mnt/ram/bzip2 -k /mnt/ram/t_bz.txt` | 0 | 64 | 生成 `t_bz.txt.bz2` 49 B |
| `/mnt/ram/xz --version` | 0 | 60 | `xz (XZ Utils) 5.8.5`、`liblzma 5.8.5` |
| `/mnt/ram/xz -k /mnt/ram/t_xz.txt` | 0 | 128 | 生成 `t_xz.txt.xz` 72 B |
| `/mnt/ram/xz -dc /mnt/ram/t_xz.txt.xz` | 0 | 99 | 输出 `xz-ok` |
| `/mnt/ram/zstd -dc /mnt/ram/t_zs.txt.zst` | 0 | 155 | 输出 `zstd-ok` |
| `/mnt/ram/gzip -k /mnt/ram/t_gz.txt` | 0 | 51 | 生成 `t_gz.txt.gz` 37 B |
| `/mnt/ram/lz4 -dc /mnt/ram/t_lz.txt.lz4` | 0 | 127 | 输出 `lz4-ok` |
| `/mnt/ram/pigz -k /mnt/ram/t_pg.txt` | 0 | 131 | 生成 `t_pg.txt.gz` 37 B |
| `/mnt/ram/lzop -k /mnt/ram/t_lzo.txt` | 0 | 78 | 生成 `t_lzo.txt.lzo` 70 B |
| `/mnt/ram/dos2unix -n /mnt/ram/crlf.txt /mnt/ram/lf.txt` | 0 | 45 | 后续 `xxd -p lf.txt` 输出 `610a620a`（exit 0，33） |
| `/mnt/ram/unix2dos -n /mnt/ram/lines.txt /mnt/ram/dos.txt` | 0 | 45 | 后续 `xxd -l 8 dos.txt` 含 `0d0a`（`6261 6e61 6e61 0d0a`，exit 0，34） |
| busybox sh：`cd /mnt/ram; ./cpio -o -H newc < cpiolist > x.cpio` | 0 | 94 | 生成 `x.cpio` |
| busybox sh：`cd /mnt/ram; ./cpio -it < x.cpio` | 0 | 85 | 输出含 `lines.txt` |
| busybox sh：`/mnt/ram/ed -s /mnt/ram/lines.txt < /mnt/ram/ed.script` | 0 | 143 | 生成 `ed.out` |
| busybox sh：`/mnt/ram/grep apricot /mnt/ram/ed.out` | 0 | 239 | 输出 `apricot` |
| `/mnt/ram/flex --version` | 0 | 39 | `flex 2.6.4` |
| `/mnt/ram/bison --version` | 0 | 31 | `bison (GNU Bison) 3.8.2` |
| `/mnt/ram/xxd -l 4 /mnt/ram/lines.txt` | 0 | 34 | `bana` |
| `/mnt/ram/time --version` | 0 | 27 | 含 `Gordon` |

- `ls /mnt/ram` 观测：entries 57→58→59→60→61，新增产物同上表。
- 镜像口径：Boot A 跑于 landlock 修复后镜像（17:16 构）；之后只增 ifconfig 用只读 `SIOCGIF*` ioctl 并重编
  （Boot A 命令不调用该族），Boot B 与短 boot 使用最终镜像。
- 既有基线噪声：启动夹具 36 条 `FAIL` 文本（见 §1.3 第 8 条），不在本批判据内。

### 4.7 Boot B 读数（8 cases，耗时 1010.3 s；15 项 PUT 6 420 380 B）

8 条全部 exit 0、`enosys=0 efault=0`：

| 命令（`LD_LIBRARY_PATH=/mnt/ram`，前缀省略） | handled | 输出核对 |
|---|---|---|
| `/mnt/ram/ps --version` | 102 | `ps from procps-ng 4.0.8` |
| `/mnt/ram/ps` | 374 | 表头 `PID TTY TIME CMD` + `task1..task20` 共 20 行 |
| `/mnt/ram/vmstat` | 102 | 表头 + 数据行 `2 14 0 768 0 0 0 0 0 0 0 0 4 4 93 0 0 0` |
| `/mnt/ram/pgrep task1` | 272 | 输出 `1, 11..19` |
| `/mnt/ram/netstat -r` | 57 | `Kernel IP routing table` 表头，无 `/proc/net/route` 报错 |
| `/mnt/ram/ifconfig -a` | 48 | `lo: flags=73<UP,LOOPBACK,RUNNING> mtu 65536`、`inet 127.0.0.1 netmask 255.0.0.0`、`loop txqueuelen 1000`、RX/TX 计数行 |
| `/mnt/ram/free` | 79 | `Mem: 768 0 768 0 0 768`、`Swap: 0 0 0` |
| `/mnt/ram/uptime` | 77 | `00:05:33 up 5 min, 0 users, load average: 0.00, 0.00, 0.00` |

### 4.8 反假绿（2 条）

| 命令 | 结果 | 说明 |
|---|---|---|
| `exec /mnt/ram/xz --version`（去 `LD_LIBRARY_PATH`） | exit 127、kind=cannot-open、handled=3、enosys=0 efault=0 | `cannot open shared object file`，未静默成功 |
| `chmod 600 /proc/version` | `chmod: FAILED (-9: read-only)` | 非成功、报拒绝；Ark shell 命令回字符串无退出码 |

### 4.9 局部检查读数

- `tools/warn_gate.py`（32 位 mingw gcc）：`WARN-GATE OK`（322 个宿主可编 TU、零告警），EXIT=0。
- `tools/kconfig/genboard.py --board qemu_loongarch64 --check`：`is up to date`（`4u`）。
- `tools/stack_guard_gate.py`：rc=1，唯一失败 `FAIL: D RV32 ON 编不过 arkrtos_port.c：`；环境原因（本机 RV32
  fallback 编译器启动即 rc=127），按 §2.7 如实登记，未绕过门禁。
- `ci_gate.check_encoding_eol()` / `ci_gate.check_doc_index()`（读暂存区与磁盘，三项全过 PASSED=3 FAILURES=0）：
  `ok   encoding  all own sources decode as utf-8 (1 vendored file(s) still GBK)`；
  `ok   mixed-eol  no file mixes CRLF and LF`；
  `ok   doc-index  all 240 docs pages are indexed (zh + en), and every en link resolves`。
- 未跑全量 `ci_gate` / `coverage_gate.py`（须用户明确许可）；未改门禁脚本、覆盖率基线、档位集合。

### 4.10 偏离与边界登记

- 判据数值偏离如实登记（不改 §2）：窗口 `APP_SIZE` 12 MB→512 MB + `-Os`（§1.3 第 1 条）、`CHIP_RAM_SIZE`
  16→20 MB（第 2 条）、`SIOCGIF*` 只读 ioctl 新增（第 5 条）、pgrep 用真实 comm `task1`（第 6 条）、
  stack_guard RV32 环境故障（第 11 条）。
- 诚实边界沿用 §1.2：权限位只报告不拦截；landlock 只执法 READ/WRITE 两位；FAT 不支持 LFN 写与 exFAT；
  ext2 只读且只宿主测试；`/proc/sys` 只读展示。
- 未提交临时探针/样本副本/夹具/日志/构建日志；未改 `.gitignore`；仓库根未跟踪历史文件未触碰。
