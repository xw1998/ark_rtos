# 与 Linux 的差距盘点

**[简体中文](与Linux差距盘点.md) | English([与Linux差距盘点.en.md](与Linux差距盘点.en.md))**

**这份文档回答一个问题：把 Ark RTOS 和 Linux 摆在一起，App 侧与内核侧还差什么？**

> **2026-11-19 修订**：本页最早写成于 ELF 装载、页帧分配、ASID、SMP 之前，下面「进程与执行模型」「内存管理」两节以及文末「不打算做的」清单已按今天的事实改写：**静态链接的原生 ELF 已经能 `exec`**（LA64 页表 + PLV3、RV32 PMP + U 模式，读数见 [MMU进程模型与ELF装载](MMU进程模型与ELF装载.md) §9 / [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.25），**根因是缺一层 Linux 系统调用 ABI 转译**——`ecall` 带的是 Ark 自己的服务号 `0x10..0x22`，不是 Linux 的 `write=64` / `exit=93`，且没有 `brk` / `mmap` / `open` 这组号、没有 fd 继承与信号、动态链接（`PT_INTERP` / `ld.so`）在装载器里被明确拒绝。这条差距已按验收条款登记进[欠账盘点](欠账盘点.md)。

> **2026-11-21 修订**：上面这段「缺一层 Linux 系统调用 ABI」已经不是现状——ABI 档
> （`ARKRTOS_USE_LINUX_ABI`）已落地 32 个 asm-generic 号（含默认阻塞的 `pipe2`（U-26，另有 `O_NONBLOCK` 档）与最小一档信号），
> QEMU LA64 上三份夹具实跑（`exit code 7` / `55` / `138`，读数见
> [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md)）。现在真正的差距是
> **「进程」这个对象**（`fork` / `clone` / fd 继承 / 跨任务信号），以及 glibc 那一整条 libc 兼容面。

> **2026-12-06 修订**：号表按 asm-generic 编号，门禁把 42 个核心号与 Linux UAPI 逐条对账相等；
> 五份夹具 QEMU LA64 实跑（hello 14 条 / `exit code 7`、管道 30 条 / `exit code 55`、信号 31 条 / `exit code 138`、
> `dup` 56 条 / `exit code 56`、`rseq` 16 条 / `exit code 57`）。**动态链接不再是「明确拒绝」**：
> `ARKRTOS_USE_DYNLOAD`（默认关）按 Linux 约定装载 `PT_INTERP`、铺 `auxv`、把入口换成解释器，
> 解释器由本仓自带（`ldso.c`，RELATIVE / `R_LARCH_64` / JUMP_SLOT / `R_LARCH_TLS_TPREL64` 四种
> 重定位 + `PT_TLS`），QEMU LA64 两次 `[dyn] PASS`、`exit code 105`（见
> [动态链接与PT_INTERP](动态链接与PT_INTERP.md)）。`fork`/`clone` 已到十档（写时复制、共享匿名页、
> futex、文件映射、`mprotect`、`select`、socket、线程、进程配额），末档 322 条 check。**仍不做**
> 的是发行版 glibc 二进制：`ld-linux-loongarch-lp64d.so.1` 不在仓内，且它要 futex/rseq/文件映射
> 一大片 syscall；`mmap` 只做一次性快照 + 整文件写回。
>
> **2027-01-02 修订（T141–T148 后）**：上面「仍不做」的几项已经做了——符号链接/硬链接/节点文件（T141）、
> FIFO 命名管道（T142）、`/dev/shm` 与 `shm_open` 落点（T143）、共享文件页与 `MAP_SHARED`+`MAP_FIXED`（T144）、
> SysV 共享内存默认档软件后端（T145）、实时信号 32..64 + `sigqueue` 排队 + 抢占式投递（T146）、
> PID 命名空间（T147）、64 位墙钟 + RTC + 可设 `CLOCK_REALTIME` 与阻塞等待睡到截止点（T148），`/proc` 也补到
> 19 个固定名。发行版 glibc 动态二进制自 T119–T135 起已实跑（第七批 70 个应用，QEMU L2）。下表只把
> T141–T148 直接改到的行按现状订正；其余行是 2026-11 的底稿，**逐条口径与边界以 [已知限制](已知限制.md) 与
> [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md) 为准**。

先说清口径，免得把两种东西的差异当成"缺陷"：

- Ark RTOS 的目标**不是**做一个 Linux，而是让 MCU "像手机一样安装、升级、卸载应用与驱动"。
  Linux 的目标是通用分时操作系统（进程模型 + 虚拟内存 + 多用户 + 完整生态）。
  两者**共享的只是"给用户态程序用的那套名字"**（POSIX：文件、socket、pthread、信号量……），
  名字对齐了、语义能落到真实现上，迁移成本才低。
- 因此下面把差距分成三类，**只有第 2 类才是"欠账"**：
  1. **本质设计取舍**——Linux 有、但 Ark RTOS 的定位决定了不打算做（做了就不是它了）；
  2. **口径内的欠账**——已经承诺"像 Linux 一样用"，但目前没做到或明确报错的；
  3. **生态维度**——Linux 靠几十年积累的库/协议/认证，本项目不声称在这一维度上更强。
- 所有结论都指向仓库里可核验的文件，不写"大概""应该"。
  凡"不支持"，仓库的做法一律是**返回错误并置 `errno`**，而不是返回一个看着合理的结果
  （见 [POSIX与Windows兼容层说明](POSIX与Windows兼容层说明.md) §1）。

---

## 一、已经"像 Linux"的部分（先把账算平）

不看生态，只看"用户态程序能用到什么"，这几样是真的按 Linux 习惯做的：

| 维度 | 已经有的东西 | 出处 |
|------|------------|------|
| 路径命名空间 | `/` 是易失 ramfs、`/dev` 是设备注册表镜像、`/mnt/<名字>` 是持久卷、`/proc` 是只读扁平虚拟 fs；`ls /` 会合并子挂载点列出 `dev` 与 `proc` | [VFS路径命名空间](VFS路径命名空间.md) |
| POSIX 名字 | `pthread` / `semaphore` / `mqueue` / `unistd` / `dirent` / `sys/stat` / `fcntl` / `errno`；一份普通 C 程序改 include 列表即可编译上板 | [POSIX与Windows兼容层说明](POSIX与Windows兼容层说明.md) §4、§10 |
| 文件类 POSIX | `open/read/write/lseek/stat/fstat/unlink/opendir/readdir/closedir` 直接打到 VFS；`FS_DEMO` 上板全过 | 同上 §4.7 |
| socket / select | lwIP 2.1.3 + `socket/select` 兼容面，`SOCKET_DEMO` `pass=36 fail=0`（**回环**网卡） | [socket与select兼容层](socket与select兼容层.md) |
| `/proc` | `version`/`uptime`/`meminfo`/`cpuinfo`/`tasks`/`mounts`/`mountinfo`/`swaps`/`partitions`/`devices`/`modules`/`cmdline` 等 19 个固定名 + 每任务 `stat`/`statm`/`environ`/`mounts`/`mountinfo` 等（T148 G5 补全），内容每次读取现生成；仍缺 fd/fdinfo/exe/cwd/root/limits/sched 等无内核数据源的文件 | `kernelsrc/include/arkrtos_features.h`（`ARKRTOS_USE_PROCFS`） |
| 设备模型 | 设备树（DTS 子集）+ compatible 匹配；`dt` 命令打印 20 节点 | [设备树](设备树.md) |
| 驱动写法 | **Linux 驱动源码级移植 shim**：`platform_driver`+`probe()`+`of_*`+`devm_*`+`readl/writel`+`gpio_chip` 原样编进镜像（开关 `ARKRTOS_USE_LINUX_DRV` 默认 0）；首个驱动 i.MX6UL `gpio-mxc` 5 路 160 线，QEMU `[LDRV] PASS` | [Linux驱动源码级移植-shim](Linux驱动源码级移植-shim.md) |
| 内核控制台 | `console` 命令族 + `mount/ls/cat/fs` 等，操作习惯向 Linux 靠 | [内核Shell控制台使用说明](内核Shell控制台使用说明.md)、[Shell与日志Linux化](Shell与日志Linux化.md) |
| 线程服务 | 内核新增 SVC 0x1B（`arkrtos_thread_create/self/exit`），POSIX `pthread` 建在其上 | [POSIX与Windows兼容层说明](POSIX与Windows兼容层说明.md) §5 |
| 权限模型 | 任务跑非特权态、SVC 陷入内核、MPU 逐任务隔离，越权当场硬件拦下（`pass=78 fail=0`） | [内存保护与App越权验证](内存保护与App越权验证.md) |

一句话：**"用法像 Linux"这一层，主干是通的**；下面列的是没做到的部分。

> 反过来，Ark RTOS 还有几样 Linux **没有对应物**的机制（不是差距，是反过来多出来的）：
> 所有者任务死亡时由**内核**把设备带回安全态的**"遗言"**（[App崩溃硬件安全与遗言机制](App崩溃硬件安全与遗言机制.md)）、
> 两个小程序**运行中交接控制权**的无缝升级（[无缝升级例程](无缝升级例程.md)）、
> 设备间的**软总线**（事件 / RPC / 数据平面，[软总线接入](软总线接入.md)）、
> 以及随镜像上板的**板端单元测试**（`utest`，[单元测试框架](单元测试框架.md)）。
> Linux 侧要么没有等价概念（硬件残留状态由驱动各自处理），要么由用户态中间件承担。

---

## 二、逐维度差距表

### 1. 进程与执行模型（差距最大的一块）

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| 进程（独立地址空间）+ `fork` / `exec` / `waitpid` | `fork` / `waitpid` 已有一档（`ARKRTOS_USE_LINUX_FORK`，默认关，2026-11-23 起，2026-12-06 实测十档）：十档按写时复制、`MAP_SHARED` 匿名共享页、futex（含 PI 与 robust）、文件映射写回、`mprotect` 页级写保护、`select`、socket、`CLONE_THREAD` 线程、进程配额逐档叠进，末档 `[fork]` 322 条 check（另有 LOCK 32、`[sched]` 63、`[sio]` 38、`[rseq]` 16（线程档 20）段每档都跑）；每进程 fd 表与继承、跨任务 `SIGCHLD`、真阻塞的 `wait4`（可重启系统调用）都已有读数。`exec` **有**两种形态：shell 的 `exec` 是内核命令（装载一个新 ELF 到新任务上跑），`execve`（Linux ABI 号 221，2026-11-21，QEMU LA64 实跑）是**真的替换当前任务映像**（任务号不变、fd 保留、成功不返回）；被装载的程序按 Linux 入口约定拿到 `sp -> argc/argv`。**边界**：SMP 下的 `exit_group` 强杀协议有实现（`ARKRTOS_USE_LINUX_SMP_KILL`，默认关），QEMU `-smp 2` 已拿到 `[lxkill] group exit victims=1 waited=1 skipped=0` 与跨核回收断言读数，真机双核验收仍待；`execve` 从非组长线程发起一律 `-EINVAL`（U-32：本内核 tid 即任务号、`exec` 不换任务号，做不到「tid 变 pid」就不假装） | 已做（静态 ELF 装载、同任务 `execve`、十档 `fork`+`wait4`、写时复制、线程、进程配额） |
| `getpid` / `getppid` / PID 命名空间 | `getpid`/`getppid`/`gettid` 等按当前命名空间作答（root ns 恒等 = 内部任务号）；**T147 起 PID 命名空间真实现**：`unshare`/`setns`/`clone(.3)` 的 `CLONE_NEWPID`、4 槽子 ns 表、祖先链每 ns 各一号、全链 pid 翻译、退出杀子与槽回收；只有 FORK 档有子进程可加入子 ns，USER/NS/MNT/UTS/IPC/CGROUP/TIME 仍 `-EPERM` | 部分已做（PID ns 一种）+ 取舍（其余命名空间） |
| 动态链接、`.so` 共享库、ELF 加载器 | 三类输入并存：装应用的 `.svcapp` 容器（整体复制到 RAM）、**静态链接的原生 ELF**（`exec`/`ld`，LA64 与 RV32 实跑；64 位/32 位字段表按 `__SIZEOF_LONG__` 选），以及 **`ARKRTOS_USE_DYNLOAD` 一档**（默认关，依赖 `ARKRTOS_USE_ELF`，板级要给 `ARKRTOS_ELF_INTERP_BASE/SIZE`）：按 Linux 约定装载 `PT_INTERP` 指定的解释器、铺 `auxv`、把入口换成解释器；解释器由本仓自带（`example/qemu_loongarch64/elf/ldso.c`），自己 `mmap` 装库、按各对象 `PT_TLS` 建线程块、做 RELATIVE / `R_LARCH_64` / JUMP_SLOT / `R_LARCH_TLS_TPREL64` 四种重定位后跳回主程序，QEMU LA64 两次 `[dyn] PASS … TLS all applied`、两次 `exit code 105`（[动态链接与PT_INTERP](动态链接与PT_INTERP.md)）。系统调用按 asm-generic 编号，门禁把 42 个核心号与 Linux UAPI 逐条对账相等（[Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md)）。**发行版 glibc 动态二进制已跑通**（2026-12-06 起 `PT_INTERP` 认真 `ld.so`；T119–T135 七批实跑 Debian loong64 原件，第七批 70 个应用，只有 QEMU L2 读数，边界逐条在 [已知限制](已知限制.md)）；`mmap` 文件映射自 T144 起在 FILEMAP 档支持共享页 `MAP_SHARED` 与 `MAP_FIXED` | 已做（静态 / 自带解释器 / 发行版 glibc 动态，QEMU L2） |
| `argv` / `argc` / 环境变量 | `.svcapp` 的 App 入口仍是 `main(void)`，没有 argv；**被 `exec` 装载的 ELF 程序按 Linux 入口约定拿到 `sp -> argc/argv`**（实测 `argc=4`、`argv[0..3]` 逐字对上），但**无 `environ`** | 取舍（`.svcapp`）+ 已做（ELF 的 argv） |
| 信号（`signal` / `sigaction` / `kill`） | Ark 自己的 POSIX 层**没有 signal API**，任务间同步用事件组、信号量、互斥量、消息队列、条件变量。**Linux ABI 档下有真信号面**（T146 收口）：信号 1..64（`LX_NSIG=65`）、64 位屏蔽字、`rt_sigaction`/`rt_sigprocmask`/`rt_sigpending`/`rt_sigtimedwait`/`rt_sigqueueinfo`/`rt_tgsigqueueinfo`/`rt_sigreturn`/`kill`/`tkill`/`tgkill`、`F_SETSIG`/`F_GETSIG`；每进程 `LX_RTQ_MAX=16` 条 FIFO 实时信号队列（满 `-EAGAIN`）、`siginfo`/`SA_SIGINFO`、`sigaltstack`/`SA_ONSTACK`、跨任务投递 + 抢占式投递（LA64 trap 出口与对称调度切换点各一处）；边界：非 FORK 档无作业控制（FORK 档自 T90/T92 起简化作业控制）、16 条排队上限、单核验证、内核态不打断 | 部分已做（Linux ABI 档）+ 取舍（Ark POSIX 层） |
| `pipe` / `FIFO` / Unix domain socket | `pipe2`（59）环形缓冲 + 两端引用计数、默认阻塞 + `O_NONBLOCK` 档、跨 `execve` 存活；**FIFO（T142）**：`mknodat` S_IFIFO 节点上 open 得到真管道（`lx_fifo_open` 复用管道环形缓冲，O_RDONLY/O_WRONLY/O_RDWR，阻塞重放与退出清登记，stat/statx/poll/fcntl）；**Unix domain socket 只有受限真实现**（命名 bind / 抽象名 / `listen` / `accept4` / `connect` / DGRAM 按名字路由 / `unlinkat` 摘名）；边界：FIFO 缓冲固定 256 B、`F_SETPIPE_SZ` 不扩缩容、单核验证 | 部分已做 |
| System V / POSIX 共享内存 `shm` | **T143 `/dev/shm` 命名共享内存**（`shm_open` / `shm_unlink` 落点：虚拟目录 + 8 个命名对象，权限/时间/目录项语义，不落盘）；**T144 共享文件页**（FILEMAP 档 `MAP_SHARED` 影子 diff 合并 + 12 入口同步点，`MAP_SHARED`+`MAP_FIXED` 已接受）；**T145 SysV `shm*` 默认档也有软件后端**（8 KB 四槽，系统调用边界同步）；边界见 [已知限制](已知限制.md) | 已做（受限真实现） |
| `clone` / 命名空间 / 容器 | `clone`/`clone3` 十档（含 `CLONE_THREAD` 线程、`CLONE_NEWPID` 自 T147）；**PID 命名空间真实现**（4 槽子 ns 表、祖先链各一号、`unshare`/`setns`/`clone` 的 `CLONE_NEWPID`、全链 pid 翻译与退出杀子回收）；其余命名空间位（USER/NS/MNT/UTS/IPC/CGROUP/TIME）仍 `-EPERM`，无容器/cgroup | 部分已做（PID ns）+ 取舍（其余） |

### 2. 内存管理

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| MMU 虚拟内存、地址翻译、按需分页、swap | **窗口档**（Cortex-M / RV32）：只有 MPU/PMP 分段保护，没有地址翻译。**页表档**（LoongArch64）：页表 + PLV3 已实跑，且有每 App 地址空间（同 VA 多实例）、每空间 ASID、4 KB 页帧分配器、按需缺页、页替换（swap），读数见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md) §5.21–§5.29；**仍缺** TLB shootdown（改映射后按 ASID 定向失效，多核要 IPI）与真实硬件验证 | 窗口档是取舍（硬件前提）；页表档的 shootdown 是欠账（[欠账盘点](欠账盘点.md) 的 U-7 剩余半条） |
| `mmap` / `munmap` / `brk` / `sbrk` | 默认档无；App 内存来自槽位 RAM 窗口 + App 侧 arena（`arkrtos_posix_malloc`，默认 1 KB）。Linux ABI 档：匿名 `mmap` + 按需分页 `MAP_FIXED`；文件映射（`ARKRTOS_USE_PAGING_FILEMAP`，默认关）自 T144 起支持 **共享文件页**（O_RDWR 文件 `MAP_SHARED`，影子 base 逐字节 diff 合并、12 个入口同步点）与 `MAP_SHARED`+`MAP_FIXED` 覆盖旧映射；一致性是「入口同步点 + 影子合并」不是页缓存，边界见 [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md) §8.5 | 取舍 + 部分交付（Linux ABI 档） |
| 内核统一管理物理内存 | 内核不是分配器：地址在 `config/arkrtos_partition.h` 定义一次，槽位窗口在安装时绑定 | 取舍 |
| 内存超售 / OOM killer | 无。越界由 MPU/PMP 或 TLB 条目当场拦；**栈哨兵只写入没人检查**（`stack_bottom[0]` 写 `0xed01`，全仓没有读它，见 [欠账盘点](欠账盘点.md) 的 U-13） | 取舍 + 欠账（栈哨兵） |

> 这一块在 Cortex-M 上是架构性的：没有 MMU 就没有虚拟内存，也就没有 `fork` 的
> COW 基础——这不是"没做完"，是硬件前提决定的。
> 但在 LoongArch64 上硬件前提已经具备（页表 + PLV3 已实跑），软件侧也已补上每空间 ASID、
> 页帧分配器、按需缺页与页替换；**剩下的欠账只有 TLB shootdown 与真实硬件验证**
> （`stack_bottom[0]` 哨兵那一行是另一条独立欠账，见 [欠账盘点](欠账盘点.md)）。

### 3. 文件系统 / VFS（口径内欠账较集中的一块）

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| ext4 / xfs / btrfs / tmpfs / sysfs / debugfs / FUSE… | 只有四种：**ramfs（易失 `/`）、littlefs（持久卷）、devfs 镜像、procfs（只读扁平）** | 取舍（小系统） |
| 符号链接 `symlink` / 硬链接 `link` | **T141 已补**：上游 `ark_vfs` 6ac4fff 起保存符号链接目标、硬链接、FIFO/设备节点/socket 节点与 canonicalize；VFS 门面 `app_symlink`/`app_link`/`app_mknod`/`app_readlink` 等落地，Linux ABI 的 `symlinkat`/`linkat`/`readlinkat`/`mknodat` 等 15 个号接线（见 [路线图](Linux二进制100%兼容-口径与路线图.md) T141） | 已补齐（Linux ABI 档） |
| `truncate` / `ftruncate` | **已支持**：`ark_vfs_truncate`/`ark_vfs_ftruncate` + fsdrv `truncate` 回调 + `ARK_FS_CAP_TRUNC`，littlefs 与 ramfs 都实现；POSIX 名 `truncate()`/`ftruncate()` 已接线 | 已补齐 |
| `mkdir` / `rename` / `rmdir` | VFS 有 `mkdir` / `rename` / `unlink`，POSIX 层**已全部接线**（`mkdir` 在 `sys/stat.h`，`rmdir`/`rename`/`unlink` 在 `unistd.h`） | 已补齐 |
| `inode` 语义（`st_ino` / `st_nlink`） | Linux ABI 档的 `struct stat`：`st_ino` 是规范化绝对路径的 FNV-1a 64 位哈希（T119；无路径身份的标准流/memfd 恒 0），`st_nlink`/硬链接随 T141 的 VFS meta 有真实值；`statx` `stx_ino` 同口径；改名后路径哈希会变 | 部分已做（Linux ABI 档） |
| 文件权限 `rwx`、属主/属组 | VFS 节点自 B5b 起存 `mode`/`uid`/`gid`/`mtime`（Linux ABI 档 `chmod`/`chown`/`utimensat` 族落在这里）；**只存不强制**：无多用户、`chmod`/`chown` 不做权限检查、`umask` 只记账，`access` 按 mode 位判；POSIX 层仍是「这个 App 能不能走到这个路径」 | 取舍 + 部分已做（Linux ABI 档） |
| `ioctl` / `fcntl` 锁 / `flock` | 无文件锁；设备侧 `ctrl` 是私有控制接口，不是 POSIX `ioctl` | 取舍 |
| `inotify` / `epoll` | 无（有 `select`/`poll` 兼容面，底在 lwIP）；无 `epoll`、无 `inotify` | 取舍 |
| 挂载选项 / loop 设备 / 绑定挂载 | `mount` 只按名字挂卷，无选项、无 loop、无 bind mount | 取舍 |
| 磁盘配额 / 审计 | 无 | 取舍 |
| 挂载点自动发现 / `fstab` | 无；`/mnt/<名字>` 由内核按块设备注册表生成 | 取舍 |

> 注：VFS 的 `ark_vfs` 上游 API 面**确实**有 `mkdir` / `rename` / `resolve` / `normalize` 等，
> 缺的是 **POSIX 层的名字没有对应封装**（见 `kernelsrc/sdk/posix/`）。这一条属于"接口没接线"，不是"内核没有"。
> 详见 [VFS路径命名空间](VFS路径命名空间.md) 与 `kernelsrc/include/arkrtos_vfs.h`。

### 4. 权限与安全

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| 多用户、uid/gid、`setuid` | **无多用户、无 uid/gid**；POSIX 的 `chmod`/`chown` 有名字但无强制语义 | 取舍 |
| capabilities、LSM（SELinux/AppArmor）、seccomp | 无 | 取舍 |
| Secure Boot 信任链、签名验证 | 有**可选**的镜像签名（HMAC-SHA256，对称，默认关），是"防篡改 + 认来源"，**不是完整信任链**；明确不做 A/B 回滚 | 取舍（已划边界） |
| 内核地址空间隔离 / KASLR | 非特权任务与内核靠硬件特权级 + MPU 隔离；无 ASLR | 取舍 |

### 5. 调度与并发

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| SMP 多核、CPU 亲和性、`cgroup` | **单核**；`arkrtos_spin.h` 为 SMP 预留了抽象，但当前实现是单核 | 取舍 |
| 完全公平调度 / 多种调度类 | 优先级抢占 + 同优先级时间片；就绪集是 256 位两级位图（O(1)） | 取舍 |
| 实时补丁 PREEMPT_RT | 本身就是 RTOS：确定性优于 Linux 主线 | —— |
| `nice` / `sched_setscheduler` | 无对应 POSIX 名字（优先级在建线程时给） | 欠账（小） |

### 6. 网络

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| 完整 TCP/IP、netfilter、netlink、raw socket、多网卡、无线 | lwIP **回环**（`127.0.0.1/8`），无真实 PHY 收发；`socket`/`select` 兼容面可用 | 欠账（板级缺 PHY） |
| DNS / DHCP / NTP 客户端 | 无 | 生态 |
| TLS / OpenSSL | 无 | 生态 |
| `getaddrinfo` / `if_nametoindex` 等一整套 | 只有兼容面覆盖到的那部分 | 生态 |

> 网络这块是"能验语义、不能验收发"：见 [lwIP协议栈接入](lwIP协议栈接入.md) §1 与 readme「仍未上板验证」清单。

### 7. 时间

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| RTC、墙钟、时区、`localtime` / `strftime` | **T148 起有 64 位墙钟 + RTC**：首次读墙钟惰性向 port 问一次 RTC（`arkrtos_port_rtc_epoch_ms`；LA64 读 QEMU LS7A RTC，UTC 口径），无 RTC 退回「开机时长 + 0 偏移」；`CLOCK_REALTIME` 可设（`clock_settime`/`settimeofday`，单身份按 Linux 特权调用者语义）、`gettimeofday` 真实现；边界：RTC 按 UTC 解释、设墙钟不回写 RTC、`st_mtime` 仍是开机以来秒数、无时区库/`localtime` | 部分已做 + 取舍（时区/日历库） |
| `timerfd` / POSIX 定时器 | 软件定时器（SVC 0x17）+ Linux ABI 档的 `timerfd_create/settime/gettime`（T3）与 `timer_create/settime/gettime`（T16，受限真实现，边界见 [已知限制](已知限制.md)） | 部分已做（Linux ABI 档） |

### 8. 系统管理 / 用户空间

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| init / systemd / service manager | 无 init 系统；有**开机自启清单**（镜像头 `auto-start`） | 取舍 |
| 完整 coreutils、包管理（apt/opkg） | 无包管理器；内核控制台给了一套精简命令（`info/app/drv/task/sched/fault/install/log/pool/trace/cfg` + `mount/ls/cat/fs`） | 取舍 |
| 内核模块 `.ko` | 无内核模块，**`.ko` 已明确移出范围**（Ark 自研 ABI）；驱动改走**源码级移植 + Linux 驱动 API shim**（[Linux驱动源码级移植-shim](Linux驱动源码级移植-shim.md)），App 走 `.svcapp` → `install` 动态安装通道 | 取舍 |
| 用户 / 登录 / 会话 / `su` / `sudo` | 无 | 取舍 |
| 电源管理（DVFS / suspend / resume） | 无 | 取舍 |
| `/sys` / `sysctl` / `udev` 热插拔 | 无 `/sys`、无热插拔；设备在启动时按设备树枚举 | 取舍 |

### 9. 开发 / 调试 / 工具链

| Linux 有 | Ark RTOS | 归类 |
|---------|---------|------|
| GCC/Clang + make/cmake + GDB | 主工程是 Keil（AC5/AC6，`uvprojx`）；有 Kconfig 工具链与 `tools/` 脚本；调试走 `mdkdebug`（UVSOCK）而非 GDB | 取舍 |
| `ptrace` / `perf` / `ftrace` / `strace` | 无；等价物是内核 trace/scope、`dmesg`、崩溃日记 | 取舍 |
| 动态分析桩 / eBPF | 无 | 取舍 |

---

## 三、如果把"欠账"排个序

只列**口径内**（"已经承诺像 Linux、但还没做到或明确报错"）的项，按"补起来值不值"排：

| 优先级 | 欠账 | 现状 | 备注 |
|--------|------|------|------|
| 高 | 真实以太网收发 | 只有回环网卡 | 需板级 PHY 驱动 + RMII 引脚；是"能不能说支持网络"的分水岭 |
| 中 | 软/硬链接能力 | **已补（T141）**：VFS 符号/硬链接 + `symlinkat`/`linkat`/`readlinkat`/`mknodat` 等 15 个号 | 见 [路线图](Linux二进制100%兼容-口径与路线图.md) T141 |
| 中 | 文件锁、`epoll` | **Linux ABI 档已有**：`flock`/记录锁/OFD 锁（T2e/T39）、`epoll_*` 与 `inotify_*`（T3） | 见 [Linux可执行文件兼容-系统调用ABI](Linux可执行文件兼容-系统调用ABI.md) |
| 低 | `nice` / `sched_setscheduler` 等调度 POSIX 名字 | 无 | 建线程时已能定优先级，够用 |
| 低 | `/sys` 风格可写内核属性面 | 无（`/proc` 只读） | 有需要再做 |

**不打算做的**（第一类取舍，这里明确写下以免反复被当成"还没做"）：
多用户 / uid-gid、电源管理、ASLR、内核模块（`.ko` 移出范围，见 [已知限制](已知限制.md)）、
包管理器、`/sys`+热插拔、对称多核自动负载均衡
（SMP 已有 AMP 分核与显式任务迁移；**静态 ELF 装载、Linux 入口约定、asm-generic 系统调用 ABI（含默认
阻塞管道（U-26）、信号 1..64 与实时队列、`dup`/`fcntl`、`rseq`）、自带解释器与发行版 glibc 的动态链接、
`fork`/`wait4` 十档、写时复制、线程与进程配额、FIFO、`/dev/shm`、共享文件页、SysV 共享内存、PID 命名空间、
64 位墙钟与 RTC、`/proc` 19 个固定名都已经做了，不在此列**；抢占式信号投递 T146 已做，SMP 下 `exit_group` 强杀
协议已做、QEMU `-smp 2` 有读数，仍欠真机双核验收）。

---

## 四、一句话结论

- **"用法像 Linux"的主干是通的**（路径命名空间、POSIX/Windows 兼容层、文件类 POSIX、socket/select、pthread、`/proc`、设备树、控制台）。
- **真正算欠账的不多**：最值得补的是 **POSIX 层缺的目录操作封装**（内核已具备，纯接线）与 **真实以太网收发**（板级缺 PHY）。
- **其余大部分差距是定位差**，不是完成度差：没有 MMU 就没有虚拟内存，没有进程模型就没有 `fork`——
  这些是 Cortex-M 的硬件前提 + 本项目"动态安装应用/驱动"的定位共同决定的。
  把 Linux 的通用 OS 清单拿来逐条打分，会把这些"本就不打算做"的项误判成缺失。

---

## 相关文档

- [POSIX与Windows兼容层说明](POSIX与Windows兼容层说明.md) —— 兼容层能力表与边界
- [socket与select兼容层](socket与select兼容层.md)
- [VFS路径命名空间](VFS路径命名空间.md)
- [小程序设计](小程序设计.md) —— 与 ELF 的对照
- [崩溃恢复与镜像版本把关](崩溃恢复与镜像版本把关.md) —— 签名/回滚边界
- [硬件耦合审计](硬件耦合审计.md) —— 能力/选配/契约/布局四层
- [Linux驱动源码级移植-shim](Linux驱动源码级移植-shim.md) —— Linux 写法驱动源码级移植：26 个自研薄头、arena/devres、platform 总线、gpiolib-lite + gpiod 描述符层（两格 `<编号,标志>`）、regmap（MMIO-only，无寄存器缓存）、pinctrl（状态名 + 板级 apply 回调，无回调 -ENOTSUP）、DMA 映射（分配/cache 维护交板级 ops，无 ops 即响亮失败）、sysfs 属性表（登记/分组前缀/按名派发/emit 按页截断）、debugfs 调试值表（u8..u64/x8..x64/bool 按名读写）、`/sys` 这层 VFS（`ldrvfs`：`devices/<dev>/<attr>` 与 `kernel/debug/<key>` 从登记表现读现生成、不缓存不编名字，不做 inode/`poll`/`bin_attribute`/`/sys/class`）、dmaengine 传输引擎框架（描述符/cookie/提交队列/完成回调/terminate 在内核层，引擎 register/cache 属板级 ops）、i2c 总线框架（适配器/客户端/驱动与 SMBus 助手在内核层，寄存器时序属板级 `master_xfer`；不做 hwmon 设备类、中断版、总线恢复、10 位地址）、IOMMU 框架（域/设备绑定/映射账本与校验在内核层，页表与 TLB 属板级 ops；4 KiB 粒度、只整条撤销、缺页不解绑）、`request_irq` 接到内核中断核心、i.MX6UL gpio-mxc
