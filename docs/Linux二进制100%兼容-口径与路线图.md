# Linux 二进制 100% 兼容：口径与路线图

> 一句话：**"100% 兼容"不是一句话，是一张记分板 + 一条可以被证伪的路线。**
> 本文只写两样东西——口径（什么算达成了）和读数（今天到底到哪一步），
> 并把欠账分成能排期的批次。任何"已经 100% 了"的说法，都必须先过本文
> §2 的判据，否则不算。

## 1. 为什么要把"100% 兼容"拆开

"完全兼容 Linux 程序"至少混着四件难度完全不同的事：

| # | 层次 | 具体是什么 | 难点在哪 |
|---|------|-----------|---------|
| L1 | **静态单文件** | 一个不含 `PT_INTERP` 的 ELF，直接发 syscall | 号表对不对、ABI 字宽对不对、用户指针与窗口边界 |
| L2 | **动态链接** | `ld.so` + `libc.so`，一次装载两个以上 DSO | 解释器装载、重定位、TLS、auxv |
| L3 | **真实程序的调用面** | glibc/musl 启动时会摸几十个号（含 `prctl`、`getrandom`、`rseq`、`membarrier`、`clock_getres`…） | 号多且"少一条就崩在启动里"，不跑真实样本发现不了 |
| L4 | **语义** | `fork` 的 COW、信号的可重启、`epoll` 的就绪语义、`io_uring` 的完成顺序 | 已经不是"号表"问题，是子系统 |

现在的做法是：**L1/L2 用真二进制验，L3 用号表覆盖率记分，L4 按批次逐项钉语义**。
四层都不许用"应该没问题"结账。

## 2. 判据：什么才算达成

下面四条**同时**成立，才允许说"这一档 100% 兼容"：

1. **号表覆盖率**（必要条件，本仓自动读数）：`tools/linux_abi_coverage.py`
   给出 `implemented / total`，且下限只许上提、不许降（本文 §3 是当前基线）。
   号表基准是 Linux 内核的 `asm-generic/unistd.h`，快照在
   `tools/data/linux_abi_asm_generic.json`，随仓库走。
2. **行覆盖率**：`tools/coverage_gate.py` 里 `arkrtos_linux_abi` 的行覆盖率
   不低于基线（当前 97.60%），且 12 个 `linuxabi*` 宿主档全绿。这一条防的是
   "号实现了但分支写错没人走到"。
3. **真二进制跑通**：目标档里至少一个真实工具链产出的二进制在 QEMU 上跑完并
   打印预期输出（静态 / 动态各一）。只有源码级夹具不算。
4. **不知道的就回错误码**：没有实现的号必须 `-ENOSYS`，不能"顺手当别的号处理"。
   `linuxabi` 的 ARM/RV32 两个号段判据就是为了这条。

> 判据 1、2 是机械的、每轮门禁都跑；判据 3 是手工的、每批交付跑一次并在
> 本文 §4 留读数；判据 4 已经钉在 `tools/linux_abi_gate.py` 与宿主断言里。

## 3. 当前读数（2026-12-13，T23 socketpair 端点语义补齐之后）

```
$ python tools/linux_abi_coverage.py
  total       327      # asm-generic 号表（不含 __NR_syscalls 哨兵）
  implemented 327      # LX_SYS_* 共 353 条，其中 26 条是自有/私有号
  missing     0
  coverage    100.00%
```

**口径**：这里的 100% 是**号表覆盖率**——每个 asm-generic 号在源里都有
`LX_SYS_*` 定义、在 `lx_dispatch` 里都能给出一个明确答复。它不是语义等价：
真实现的号给 Linux 同义结果，做不到的号按四档如实表态（见下），**不存在
"没接线、落到 default 一律 -ENOSYS" 的号**。语义层的 100% 不可达，逐条理由在 §3.2。

```
$ python tools/coverage_gate.py --jobs 6
ok   arkrtos_linux_abi  97.72%  (基线 97.60%)      # 12 个 linuxabi* 宿主档行覆盖并集（T19 之后，含 io_uring 环语义用例）
COVERAGE-GATE OK (83 个模块)
```

读法（很重要，别把 100% 当成"Linux 程序在本内核上 100% 能跑"）：

- 327 条里有 **272 条真实现**：`openat`/`read`/`write`/`mmap`/`brk`/`clone`/
  `execve`/`wait4`/`clock_gettime`/`rt_sigaction`/`futex`/`select`/`socket`/
  `getrandom`/`rseq`… 以及 T2 各批补的路径/身份/时钟/内务号，给的是 Linux 同义答复。
- 剩余号的表态分成**四档 errno**，判据是"本机上对同类对象 Linux 会怎么答"：
  - `-EROFS` / `-EOPNOTSUPP`：对象在本机真的是这样（只读卷、无 xattr 的文件系统），
    Linux 在同样对象上也答这个号，程序走向正确分支。
  - `-EPERM`：功能要特权或要内核子系统（`mount`/`reboot`/`kexec`/`setuid` 非 0/
    `bpf`/`ptrace`/`capset` 置位…）。
  - `-ENOSYS`：整块功能不存在（fanotify/
    userfaultfd/landlock/seccomp/bpf/pkey…）。
  - 实现方式：`lx_dispatch` 的 `default:` 先查一张 34 行的表态表
    `s_lx_unsup[]`（不产生可执行代码、不虚降行覆盖、可整表 diff）。
- 语义层做不到的号**不粉饰**：T6 批把 `statfs64`/`fstatfs64`/`sendfile64`/`socketpair`
  做成了**受限真实现**，T7 批把 `personality`/`capget`/`capset`/单节点 NUMA 5 条/
  `sched_rr_get_interval_time64` 做成真实现，T8 批把 `splice`/`tee`/`vmsplice` 做成
  受限真实现（内核缓冲中转、非零拷贝，边界见 §3.2），三个号不再落 `-ENOSYS`；T9 批把 POSIX AIO 7 条（`io_setup`/`io_destroy`/`io_submit`/`io_cancel`/`io_getevents`/`io_pgetevents`/`io_pgetevents_time64`）做成受限真实现（提交即同步完成 + 完成事件环，从不阻塞，边界见 §3.2）。

### 3.1 欠账分桶（互斥；下表是 2026-12-10 快照，合计 191；T2f 后已全部有表态，剩语义欠账见 §3.2）

| 桶 | 条数 | 内容 | 优先级 |
|----|-----:|------|-------|
| K 文件系统/路径 | 32 | `symlinkat`/`linkat`/`mknodat`（VFS 无 symlink/硬链接/设备节点，明确不做）、`flock` **T2e 已交**；`copy_file_range`/`execveat` **T2d 已交**；`fallocate`/`renameat2`/`sync`/`syncfs`/`sync_file_range` **T2c 已交**；`chdir`/`fchdir`/`getcwd`/`openat2`/`faccessat2`/`fsync`/`fdatasync`/`readlinkat` **T2a/T2b 已交** | **T2 先做**：`cd`、`ls`、`cp` 这类程序一进来就要 |
| J 身份/权限/系统管理 | 45 | `setuid` 族、`setpgid`/`setsid`、`prctl`、`getrusage`、`times`、`waitid`、`capget`/`capset`、`unshare`/`setns`、`mount`/`swap`/`kexec`/`module` 族 | 拆两份：`prctl`/`getrusage`/`waitid`/`setpgid` **T2**；特权子系统**不做**（明确 -EPERM/-ENOSYS 并登记） |
| C SysV/POSIX IPC | 21 | `mq_*` 8 条 **T10 已交（受限真实现，见 §3.2）**、`msg*`/`sem*` 8 条 **T12 已交**、`shm*` 4 条 **T21/T22 已交（受限真实现，见 §3.2）** | T4：多进程程序才用；`shm*` **T21/T22 已交**（T20 端口原语 + T21 ABI 层 + T22 语义补齐：8 KB 对粒度、内核挑地址/调用方指定地址、`SHM_RND`、`SHM_STAT`/`IPC_INFO`/`SHM_INFO`） |
| B 内核子对象类 | 19 | `bpf`、`seccomp`、`keyctl`、`landlock`、`pidfd_*`、`memfd_*`、`userfaultfd`、`process_vm_*` | `memfd_create`（T3）、`pidfd_*`/`process_vm_*`（T4）已实现；`keyctl`/`add_key`/`request_key` **T14 已交（内核密钥环，受限真实现，见 §3.2）**；`process_madvise`(440)/`process_mrelease`(448) **T15 已交（仅自身进程，见 §3.2）**；`bpf`/`seccomp`/`landlock`/`userfaultfd` 不做 |
| H 时钟/定时器 | 12 | `gettimeofday`/`settimeofday`、`clock_settime`、`adjtimex`、`timer_create` 族、`getitimer`/`setitimer`、`times`（`clock_gettime64`/`clock_nanosleep64`/`utimensat_time64`/`pselect6_time64`/`futex64` **T2d 已交**） | **T2**：剩余 `gettimeofday`/`settimeofday` 族；`_time64` 变体是 32 位目标的必答题 |
| I 内存高级 | 16 | `mremap`、`mlock` 族、`pkey_*`、`remap_file_pages`、NUMA 5 条（`mincore`/`readahead`/`fadvise64` **T2c 已交**） | `mremap`/`mlock` **T3**；NUMA 5 条 **T7 已交（单节点）**；`remap_file_pages` **T14 已表态（无共享文件映射段，按 Linux 对非共享映射的 `-EINVAL` 回）**；pkey 不做——本架构 Kconfig 无 `ARCH_HAS_PKEYS`，三个号落 `sys_ni_syscall`，`-ENOSYS` 即 Linux 同义答复 |
| E 事件/多路复用 | 14 | `epoll_*` 4 条、`eventfd2`、`timerfd_*`、`signalfd4`、`inotify_*`、`fanotify_*`（`ppoll`/`ppoll_time64` **T2e 已交**） | **T3**：`epoll`/`eventfd`/`timerfd` 是真实程序的高频面；`fanotify` 不做 |
| D xattr 扩展属性 | 12 | `setxattr`/`getxattr`/`listxattr`/`removexattr` × 3 变体 | T5：`cp -a`/`tar` 才摸，可先回 `-ENOTSUP`（要如实） |
| A io_uring/AIO | 10 | `io_setup`/`io_submit`/`io_getevents` 6 条 + `io_uring_*` 4 条 | POSIX AIO 7 条 **T9 已实现**（受限，见 §3.2）；`io_uring_setup`/`io_uring_enter`/`io_uring_register` **T19 已实现**（同步内联完成 + 用户 mmap 环，边界见 §3.2） |
| F 网络补充 | 6 | `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg`/`socketpair` | **T5 已交（2026-12-11）**：`sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg`/`recvmmsg_time64` **T5 已实现**（AF_INET、2KB 拼接缓冲、control 如实 `-EOPNOTSUPP`、非零超时 `-ENOSYS`）；`socketpair` **T6/T23 已实现**（`AF_UNIX` 双向管道对，`SOCK_STREAM`/`SOCK_DGRAM`/`SOCK_SEQPACKET`，新 fd 种类 `LX_FD_SOCKPAIR`；T23 补齐端点语义：报文边界、`MSG_PEEK/TRUNC/DONTWAIT/NOSIGNAL`、getsockname/getpeername、shutdown、getsockopt/setsockopt，边界见 §3.2） |
| G 信号补充 | 4 | `rt_sigtimedwait`/`rt_sigqueueinfo`/`rt_tgsigqueueinfo`/`sigaltstack`（`rt_sigpending` **T2c 已交**、`rt_sigsuspend` **T2e 已交**） | **T3 已交（2026-12-11）**：`sigaltstack`+`SA_ONSTACK` 真铺帧、`rt_sigtimedwait`(137/421)、`rt_sigqueueinfo`(138)、`rt_tgsigqueueinfo`(240) |

> 分桶是**排期工具**，不是判据。判据永远是 §2 那四条。

### 3.2 号表 100% 之后的语义欠账

> T3/T4（事件族、xattr、memfd/pidfd、process_vm、mremap、itimer/POSIX 定时器）
> **已在 2026-12-11 真实现**，读数见 §4；下表只留**仍为 -ENOSYS** 的号与理由，
> 已实现项的边界（ET 按水平触发、inotify 无事件源、xattr 不落盘……）写在 §4 对应行。

| 类别 | 号 | 为什么不做（不是懒，是缺底层） |
|------|----|------------------------------|
| I/O 高级（T19 已实现） | `io_uring_setup`/`io_uring_enter`/`io_uring_register` | T19 做成**受限真实现**：提交环/完成环放用户 mmap 窗口（`lx_heap_base()`..`lx_heap_end()` 的 4K 对齐段，内核经 `copy_from_user`/`copy_to_user` 读写），mmap 偏移 `SQ=0`/`CQ=1<<27`/`SQES=1<<28`；**同步内联完成**——`enter` 内取 SQE→执行→写 CQE→推 SQ head，GETEVENTS 不阻塞、CQ 满 `overflow++` 丢弃；opcode 限 NOP/READV/WRITEV/FSYNC/CLOSE/READ/WRITE（其余 SQE `res=-EINVAL`），READ/WRITE 只接普通只读文件与 memfd（其余 `-EOPNOTSUPP`），`off==~0` 走 fd 当前偏移并推进；**无 SQPOLL/IOPOLL**，`io_uring_register` 不做任何注册一律 `-EINVAL`，fork 不继承环；**POSIX AIO 7 条 T9 已实现**（受限，见下行） |
| 遗留逃逸（T9 已实现） | `io_setup`/`io_destroy`/`io_submit`/`io_cancel`/`io_getevents`/`io_pgetevents`/`io_pgetevents_time64` | T9 做成**受限真实现**：`io_setup` 建上下文（`nr_events`=环容量，上限 `LX_AIO_RING_MAX=8`、槽位 `LX_AIO_CTX_MAX=2`，超/满 `-EAGAIN`，`nr=0` `-EINVAL`），cookie 是 32 位（`aio_context_t` 在 ILP32 上只有 32 位）；`io_submit` **提交即同步完成**——当场把 iocb 搬完、把 `io_event{data,obj,res,res2}` 压进环（`res2=0`）；`io_getevents` FIFO 取事件、**从不阻塞**（事件已在 submit 就绪），不足 `min_nr` 如实返回实际条数；`io_cancel` 回 `-EINVAL`（同步完成模型下没有在飞对象，内核无可取消时同样如此）；iocb 布局固定 64B（ILP32/LP64 一致），支持 `PREAD/PWRITE/FSYNC/FDSYNC/NOOP/PREADV/PWRITEV`，`POLL` 与 `IOCB_FLAG_RESFD` 需内核等待队列/eventfd 入口 → `-EINVAL`；真文件写 `-EROFS`、管道 `-ESPIPE`、目录 `-EISDIR`、坏指针 `-EFAULT`、负偏移/超 2G `-EINVAL`；`io_pgetevents`(292)/`io_pgetevents_time64`(416) 与 `io_getevents` 同实现（忽略 sigset，同步完成无需等待掩码） |
| SysV IPC 消息/信号量（T12 已实现） | `msgget`/`msgsnd`/`msgrcv`/`msgctl`、`semget`/`semop`/`semctl`/`semtimedop_time64` | T12 做成**受限真实现**：消息队列 `LX_MSQ_MAX=4` 条、每队列 `LX_MSQ_MSGMAX=8` 条×`LX_MSQ_MSGSZ=64` 字节、`qbytes` 上限 `LX_MSQ_QBYTES=512`（IPC_SET 的 qbytes 超限钳到 512）；id = `槽下标 | (seq<<15)`，序号对不上回 `-EINVAL`；`msgsnd` 按「内核静态缓冲整条拷入」判 `-EFAULT`/`-EAGAIN`（满且 IPC_NOWAIT），`msgrcv` 支持正 typ / 0 / 负 typ 三种选择与 `MSG_NOERROR`/`MSG_EXCEPT`；阻塞路径走时间片重放，无 timed 变体（`msg*` 没有 `_time64`），超时语义由重放轮自己判；`semget` `LX_SEM_MAX=4` 个集、每集 `LX_SEM_NSEMS=16`、`LX_SEM_VMAX=32767`；`semop` `LX_SEMOPM=32` 个操作批量原子应用（任一失败整批回滚）、`SEM_UNDO` 记 `LX_SEM_UNDO_MAX=32` 格撤销表（进程退出按反向量回填、`0→` 钳 0、超上限钳 `LX_SEM_VMAX`）；`semtimedop_time64`(420) 与 `semop` 同一实现、带绝对超时；`semctl` 覆盖 IPC_SET/STAT/GETALL/SETALL/GETPID/GETNCNT/GETZCNT/GETVAL/SETVAL 与 IPC_RMID，拷贝与 `uarg` 越界如实 `-EFAULT`；**对象不落盘、reset/换镜像即丢**；内核无共享命名空间，按平坦表（本层只有一张表）|
| SysV IPC 共享内存（T20 端口原语 + T21 ABI 层四号，已实现受限语义） | `shmget`(194)/`shmctl`(195)/`shmat`(196)/`shmdt`(197) | T20 只做**端口层原语**，四个号在 `arkrtos_linux_abi.c` 的表态表里**原样留着**（`-ENOSYS`，34 行不变）——本步要证的是「同一份物理页能被两个地址空间同时映射」这件底层能力，SysV 段表/键/`IPC_RMID` 语义是下一步（T21 计划）。la64 端口（`ARKRTOS_USE_PAGING_SHM` 档内）新增四个原语：`arkrtos_port_paging_pair_acquire(pa)`/`arkrtos_port_paging_pair_release(pa)` 把「段持有帧」与「空间挂载帧」拆开（重复认领 -1、已归零 release -1，归零时才 `frame_free(pa,2)` 真还池）；`arkrtos_port_paging_map_foreign(space, va, len, pa)`/`arkrtos_port_paging_unmap_foreign(space, va, len)` **只做挂载/卸载**（refcount +1/-1，不还帧），整段 all-or-nothing、8 KB 对粒度（4 KB 由 ABI 层向上取整）、PA 只要求 4 KB 对齐（`frame_alloc` 只保证 4K 对齐，强求 8K 会拒掉合法段）；复用既有 `s_pg_pair_pa`/`s_pg_pair_shr` 与 `s_pg_frame_ref[]` 账本，`arkrtos_port_paging_space_release` 的 ref 计数天然兼容（`unmap` 后帧仍在段手里）；`map_foreign` 对已挂载 VA 整段拒绝（不写账本），`unmap_foreign` 只在当前空间（ASID 档按 `LA_PG_ASID_OF(space)` 切）失效 TLB。**诚实边界：SWAP 档与 SHM 档不同时开** —— `la_pg_swap_out_one()` 换出时无条件 `frame_free` 驻留对，与 ref>1/`shr` 对冲突；现无任何档同时打开这两者，真要把它们叠起来必须先给 swap 加「ref>1 不换出」守卫。**T21（2026-12-13）ABI 层四号落地**：段表 `LX_SHM_MAX=4`、每段最多 `LX_SHM_ATT_MAX=4` 处挂载，id=`((槽+1)<<15)|seq`；`shmget` 的 size 向上取整到 8 KB（与端口对粒度一致，4 KB 段独占一整对），帧所有权记在段上（`frame_alloc` + 逐对 `pair_acquire`，失败整段回滚），key 非 0 复用 / `IPC_EXCL` `-EEXIST` / 请求大于已有段 `-EINVAL` / 槽满 `-ENOSPC`；`shmat` 只挂载（`map_foreign`）、内核挑地址（`lx_heap_cur` 8 KB 对齐、越窗 `-ENOMEM`）；`shmdt` 按「当前任务 + 地址」卸载、重复 `-EINVAL`；`shmctl` 的 `IPC_RMID` 只置标记（最后一个人撤走才 `pair_release` 还帧）、`IPC_STAT` 只填 key/mode/segsz/atime/dtime/ctime/cpid/nattch（uid/gid 恒 0）、`IPC_SET` 只更 mode 低 9 位、`SHM_LOCK/UNLOCK` 恒 0。**T22（2026-12-13）语义补齐**：`shmat` 支持**调用方指定地址**——`shmaddr!=0` 时要求按 `SHMLBA=8 KB` 对齐（与本端口的 8 KB 对粒度一致，**不是** Linux 的 4 KB；4 KB 对齐的地址本端口也挂不进去，收下再失败会把「对齐问题」伪装成 ENOMEM），带 `SHM_RND` 时按 8 KB 下取整；地址越窗或长度越界 `-EINVAL`，目标 VA 已被占用（端口 `map_foreign` 对已挂载 VA 整段拒绝）`-EINVAL`；挂成功后把堆游标推到 `va+len` 之上，内核挑地址不会撞进来。`shmctl` 增加三个信息类命令：`IPC_INFO`(3) 填 72 字节 `struct shminfo`（`shmmax=帧数×4096`、`shmmin=1`、`shmmni=LX_SHM_MAX=4`、`shmseg=LX_SHM_ATT_MAX=4`、`shmall=帧数`，其余 0）、`SHM_INFO`(14) 填 48 字节（`used_ids` 实际活着的段数、`shm_tot`/`shm_rss` 均按 `Σ len/4096` 真算、swap 三字段恒 0——本层无 swap）、`SHM_STAT`(13) 第一参数当**索引**（Linux 同口径，不是 id），槽空/越界 `-EINVAL`、否则回填 `shmid64_ds` 并返回该段的 id。**诚实边界（T22 口径）**：`SHM_RDONLY`（需「整对只读」映射）、`SHM_REMAP`（就地重映射）、`SHM_EXEC` 仍一律 `-EINVAL`——端口只做可写共享，悄悄收下 `SHM_RDONLY` 会让程序以为拿到只读段其实可写；`nattch` 数 `shmat` 次数，fork 继承来的映射不另记（Linux 同口径），但继承来的段仍是共享的（`space_clone` 保留 `shr=1` 不触发 COW）；对象不落盘、reset/换镜像即丢。 |
| POSIX 消息队列（T10 已实现） | `mq_open`/`mq_unlink`/`mq_timedsend`/`mq_timedreceive`/`mq_notify`/`mq_getsetattr`/`mq_timedsend_time64`/`mq_timedreceive_time64` | T10 做成**受限真实现**：队列是内核常驻内存对象（`LX_MQ_MAX=4` 条队列、每队列 `LX_MQ_MSGS=8` 条×`LX_MQ_MSGSZ=64` 字节，可 attr 缩到 ≥1）；名字平坦表（`/` 开头、≤31 字节、无 mqueue 目录树），跨任务/进程靠同名 `mq_open` 落到同一条队列；`abs_timeout` 按本机单调时钟解释（本机无实时钟）；`mq_notify` 只认 `SIGEV_SIGNAL`、空→非空触发一次后自动撤销；命名对象要 `mq_unlink` 才消失（关最后一个 fd 不回收）；`reset`/换镜像即丢、不落盘 |
| 内核密钥环（T14 已实现） | `add_key`(217)、`request_key`(218)、`keyctl`(219) | T14 做成**受限真实现**：密钥是内核常驻表 `LX_KEY_MAX=8` 条（换镜像/reset 即作废、不落盘）；序列号 = `(槽+1)<<15 | 序号`，序号认出「同槽回收后重建」，老的认不出新的；type≤16/desc≤32/payload≤64 字节，超长如实 `-EINVAL`（不截断）；只有**一张环**——`KEY_SPEC_THREAD/PROCESS/SESSION/USER/USER_SESSION` 五个负号都映射到固定序列号 `0x40000001`（本层一个进程只有一组凭证）；`perm`/`uid`/`gid` 记住并回读但不施用（单用户，与 `capget` 同口径）；被 `REVOKE`/`INVALIDATE` 的密钥对 `READ`/`UPDATE`/`DESCRIBE`/`LINK` 如实 `-EKEYREVOKED`；`request_key` 没有 callout，找不到就 `-ENOKEY`（不假装去跑 `/sbin/request-key`）；`keyctl` 覆盖 GET_KEYRING_ID/JOIN/UPDATE/REVOKE/CHOWN/SETPERM/DESCRIBE/CLEAR/LINK/UNLINK/SEARCH/READ/INVALIDATE/SET_REQKEY_KEYRING/SESSION_TO_PARENT/REPLACE，不认识的命令如实 `-EOPNOTSUPP`（内核认识这个号、只是命令不支持）。同批三个「如实表态」号：`restart_syscall`(128) 无待重启块 → `-EINTR`；`remap_file_pages`(234) 无共享文件映射段 → `-EINVAL`（Linux 对非共享映射同样 `-EINVAL`）；`name_to_handle_at`(264)/`open_by_handle_at`(265) VFS 不导出句柄 → `-EOPNOTSUPP`（Linux 对不支持导出的 FS 同样如此） |
| futex_waitv（T15 已实现） | `futex_waitv`(449) | T15 做成**受限真实现**：一次等一组键（每项 24 字节：`val`/`uaddr`/`flags`/`__reserved`），`flags` 必带 `FUTEX_32`、只允许再带 `FUTEX_PRIVATE_FLAG`，`__reserved` 必须 0，`uaddr` 必须 4 对齐，同一 `uaddr` 不许重复；任一地址上的字与期望不等当场 `-EAGAIN`（不登记任何键）；键无效（窗口外 / 未驻留页）如实 `-ENOSYS`，不拿 VA 当键。等待槽只有 `LX_FW_SLOTS=2` 个、每槽 `LX_FW_MAX=128` 个键，第三个并发 waitv 如实 `-ENOMEM`；超时按本机单调时钟的**绝对时刻**解释（REALTIME 带 timeout 如实 `-ENOSYS`，本机无墙钟），`sec>2147483` 饱和到 2^31-1 ms 上限；重放按槽认领（阻塞返回把 a0 清 0、参数不可信，只认自己那一槽），任一地址上的字变了就当被叫醒回 0，到点 `-ETIMEDOUT`，有未屏蔽信号 `-EINTR`，端口不能重放 `-ENOSYS`；唤醒时按 `lx_futex_key_task` **现算键**（分页后端物理帧可能换窗，登记时抄下的键会过期）。**与 Linux 的差异**：REQUEUE 不搬 waitv 的等待者（它们等的是一组键，不是单键队列） |
| 进程内存建议/归还（T15 已实现） | `process_madvise`(440)、`process_mrelease`(448) | T15 做成**受限真实现**：两者都只认 pidfd、且只对**自身进程**生效（`pid != self` 如实 `-EPERM`，与 pidfd_getfd 同口径；pid 越界 / 代次不符 / 已退出 `-ESRCH`，FORK 档按 `generation` 比对）。`process_madvise`：flags 必须 0、`vlen∈[1,LX_IOV_MAX]`、逐 iovec 累加且总长 >2^31-1 `-EINVAL`；advice 0..3/20/21 成功无操作，4(DONTNEED)/8(FREE) 用 `LX_IO_CHUNK` 分块 `copy_to_user` **真清零**，100(HWPOISON) 如实 `-EPERM`，其它 `-EINVAL`；返回处理字节数，全 0 长度 `-EINVAL`。`process_mrelease`：flags 必须 0；目标还活着 `-EBUSY`；占分页后端时经 `space_of`→`space_release` 归还（从没占过帧回 0，调用者正站在窗口里 `-EBUSY`，其它负值 `-EINVAL`）。**与 Linux 的差异：重复调用仍回 0（Linux 第二次是 `-ESRCH`），退出路径已释放过一次故本层幂等** |
| 时钟查询 / dcookie（T16 已实现） | `adjtimex`(171)、`clock_adjtime`(266)、`clock_adjtime64`(405)、`lookup_dcookie`(18) | T16 做成**受限真实现**，四条的答复在本机上都是可兑现的真话。`adjtimex`/`clock_adjtime`：只做**只读查询**——`modes == 0` 或 `ADJ_OFFSET_SS_READ` 时把 `struct timex` 整块写 0、`status = STA_UNSYNC`、返回 `TIME_ERROR(5)`（Linux 在一台从未同步过的机器上给的正是这一对；chrony / ntpd / timedatectl 由此得到「时钟未同步」，而不是「内核没这个接口」）；`tick`/`constant`/`precision` 一律如实 0（本机既不按 tick 记账也不跑 PLL，填数是编）；任何真的要求调钟的 `modes` 位回 `-EPERM`（无 `CAP_SYS_TIME`，与本层 `clock_settime`/`settimeofday` 同口径），不认识的位先判 `-EINVAL`（顺序同 Linux）；`utx` 读不出来时按「全 0 的只读查询」继续且不回写（Linux 同），写回失败才 `-EFAULT`；`clock_adjtime*` 只认 `CLOCK_REALTIME`(0) 与 `CLOCK_TAI`(11)，其余 `-EINVAL`；`struct timex` 两套布局（ILP32 100B / LP64 184B，`status@20` / `status@40`），`clock_adjtime` 与 `clock_adjtime64` 都是 native `__kernel_timex`（同一个布局）。`lookup_dcookie`：本层 `getdents64` 从不置 `DCACHE` 位、也没有 dcookie 注册表，所以**任何** cookie 都查不到 —— Linux 对未登记 cookie 回的正是 `-ENOENT`，参数校验顺序照抄（`len` 上限 `PATH_MAX=4096`、空 `buf` `-EFAULT`），查不到时一个字节都不动用户内存；ILP32 的 compat 入口把 64 位 cookie 拆成 `(lo, hi, buf, len)` 四格，搬错一格就会把长度当指针读。 |
| 进程 / 命名空间 / 配额（T17 已实现） | `unshare`(97)、`setns`(268)、`quotactl`(60)、`quotactl_fd`(443) | T17 做成**分支判别对齐内核、边界如实表态**：本内核没有命名空间对象、没有带配额的卷、没有任何 `S_IFBLK` 块设备节点，所以 unshare 的命名空间位（含 NEWUSER）一律 `-EPERM`（`ns_capable`/`CAP_SYS_ADMIN` 失败，与 Linux 能力检查同义）、quotactl 的可解析设备路径 `-ENOTBLK`（`lookup_bdev` 找不到块设备）、quotactl_fd 在只读卷上的写命令 `-EROFS`（`mnt_want_write` 先撞）、其余读命令 `-ENOSYS`（本层无文件系统带 `s_qcop`）；这些不是「没实现」，是本机上对同类对象 Linux 会最先撞到的返回码。共享位（FILES/FS/SYSVSEM、单任务下的 VM/THREAD/SIGHAND）按真·空操作成功；未知位 `-EINVAL` 先于命名空间 `-EPERM`。逐条分支见 §4 T17 行。 |
| mount API 族（T18 已实现） | `open_tree`(428)、`move_mount`(429)、`fsopen`(430)、`fsconfig`(431)、`fsmount`(432)、`fspick`(433)、`mount_setattr`(442) | T18 按内核 v6.6 源码的真实判序落地；这七个号原来一律 `-ENOSYS`，那是**错的**——它们在所有架构上都编进内核（`fs/namespace.c`、`fs/fsopen.c`），内核永远不会对它们回 ENOSYS。真正的边界是本层没有挂载命名空间、`capget` 全 0，所以 `may_mount()` 恒假：`move_mount`/`fsopen`/`fsmount`/`fspick` 的内核第一条就是 `may_mount()`，因此恒 `-EPERM`（旗标/参数的 `-EINVAL` 都排在它之后）；`mount_setattr` 先 `flags` 白名单 `-EINVAL`、`usize>PAGE_SIZE` `-E2BIG`、`usize<MOUNT_ATTR_SIZE_VER0(32)` `-EINVAL`，参数合法之后才 `-EPERM`；`fsconfig` **不问权限**（内核靠 fd 上的 `f_op` 判别），按 cmd 形状校验（`SET_BINARY` 的 1B..1MB 长度、`SET_PATH` 的 `aux` 须是 `AT_FDCWD` 或 ≥0、`SET_FD` 不许带 value、`CMD_*` 不许带 key/value/aux）`-EINVAL`、未知 cmd `-EOPNOTSUPP`、未打开 fd `-EBADF`、打开着的普通 fd `-EINVAL`；`open_tree` 只有 detached（`OPEN_TREE_CLONE`）分支要权限 `-EPERM`，`RECURSIVE` 不带 `CLONE` `-EINVAL`，非 detached 分支真的给一个指向该路径的句柄（**与 Linux 的差异：本层 fd 表没有 O_PATH 语义，退化为只读句柄**，对它的 `read` 不会像 O_PATH 那样回 `EBADF`），`AT_EMPTY_PATH` + 空路径取 dfd 自己的路径。不假装挂载：没有任何一条会造出 super block 或搬动挂载点。 |
| 事件/多路复用 | `fanotify_*` | `epoll_*`/`eventfd2`/`timerfd_*`/`signalfd4`/`inotify_*` **T3 已实现**（对象表 + 水平触发就绪 + 时间片重放）；`fanotify_*` 仍 `-ENOSYS`：需要常驻的文件系统通知源 |
| 网络补充 | `socketpair` | `sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg`/`recvmmsg_time64` **T5 已实现**（仅 `AF_INET`；一条消息先拼进 2KB 内核静态缓冲，超过 `-EMSGSIZE`；发送带控制消息一律 `-EOPNOTSUPP`，不假装丢掉 SCM_RIGHTS；`recvmmsg` 只接受 NULL/零超时，非零如实 `-ENOSYS`；来源地址按 `getsockname` 同一条路裸写用户 sockaddr 再按 `namelen` 容量截断）。`socketpair`(199) **T6 已实现、T23 语义补齐**：仅 `AF_UNIX` 匿名对、`SOCK_STREAM`/`SOCK_DGRAM`/`SOCK_SEQPACKET`（一对新 fd 映射两条内核管道、dup 复用同一对、关一端对侧 EOF/-EPIPE，受 `LX_PIPE_MAX=8`/`LX_SP_MAX=4`/`LX_FD=8` 槽约束）。**T23 端点语义**：204–210 七个号在默认档（无套接字服务）下对 socketpair 端点也走本地实现——`getsockname`/`getpeername` 回 `AF_UNIX` 空地址（只写 `sa_family` 2 字节、`addrlen=2`，对端全关时 `getpeername` `-ENOTCONN`，`addr`/`lenp` 为 NULL `-EFAULT`）；`sendto`/`recvfrom` 认 `MSG_PEEK`（不消费）、`MSG_TRUNC`（回整条长度）、`MSG_DONTWAIT`（空队列 `-EAGAIN`）、`MSG_NOSIGNAL`（写关端不投 `SIGPIPE`）；`SOCK_DGRAM`/`SOCK_SEQPACKET` **保留报文边界**（`dg_len[LX_SP_DG_MAX=4]` 长度环，字节仍在 `LX_PIPE_BUF=256` 缓冲，整条入队/整条出队；`want` 小于报文时 DGRAM 截断回 `want`、`MSG_TRUNC` 回整条、SEQPACKET 一样按报文出队不粘连）；零长报文可收发；`SOCK_DGRAM` 对端全关时读 `-ECONNREFUSED`/写 `-ECONNREFUSED`，`SOCK_SEQPACKET` 对端关读回 0（EOF）/写 `-EPIPE`（无 `MSG_NOSIGNAL` 时投 `SIGPIPE`）；`shutdown` 按 per-端点位置 `SHUT_RD`/`SHUT_WR`（`SHUT_WR` 后本端写 `-EPIPE`、对端读到 EOF），`how>2` `-EINVAL`，不改管道引用计数；`getsockopt` 只认 `SOL_SOCKET` 的 `SO_TYPE`/`SO_DOMAIN`/`SO_ERROR`（其余与 `level!=SOL_SOCKET`、`setsockopt` 一律 `-ENOPROTOOPT`）；非 socketpair 的合法 fd 走 `-ENOTSOCK`（有套接字档时转 net 层）、不存在 fd `-EBADF`。**诚实边界（T23 口径）**：只有匿名 `socketpair`，`AF_INET` 套接字对端未做（未开套接字档时如实 `-ENOTSOCK`）；单条报文 ≤ `LX_PIPE_BUF=256B`、一条管道最多排 `LX_SP_DG_MAX=4` 条；无 `SCM_RIGHTS`/控制消息；命名 socket（`bind` 到路径）未做；`SOCK_SEQPACKET` 的 record 语义只做到「不粘连、边界在」，不带 out-of-band/优先级标志 |
| 内核子对象 | `bpf`、`seccomp`、`landlock`、`userfaultfd` | `memfd_create`（≤4KB×2、进程退出即丢）、`pidfd_open/getfd/send_signal`（`getfd` 如实 `-EPERM`，不提供跨进程句柄窃取）、`process_vm_readv/writev`（仅自身进程，`pid!=self` → `-ESRCH`）**T3/T4 已实现**；`keyctl`/`add_key`/`request_key` **T14 已交（内核密钥环，见上行）**；`seccomp` 仍 `-ENOSYS`：过滤点若只放在 Linux ABI 分发口，沙箱程序仍可从**Ark 号表那条 SVC 入口**绕过去，装上一个只在一条入口生效的过滤器就是给调用方一种假的安全感 —— 要真做必须把求值放到两条入口共同的 SVC 分发处（`arkrtos_task.c` / svc 路径，当前是 WIP），并先给出各架构的 `AUDIT_ARCH` 与 `seccomp_data`；`bpf` 缺 cBPF 之外的底层（JIT/verifier 之外的 map 与 attach 面）；`userfaultfd` 缺缺页上呼通路；`landlock_*`(444/445/446) 仍 `-ENOSYS` 且口径写明：本内核没有 LSM 框架，`security/landlock` 整目录不编 —— **子系统未编进内核时 Linux 自己的答复就是 `-ENOSYS`**（编了但 `landlock_initialized==0` 时才是 `-EOPNOTSUPP`），我们按「未编」这一档表态，与上表 `seccomp` 的行文一致，不假装装了 LSM |
| 特权/系统管理（**T17 部分已实现**） | `mount`/`umount2`、`reboot`、`kexec_*`、`init_module`/`finit_module`/`delete_module`、`swapon`/`swapoff`、`sethostname` 之外的特权号 | 需要根/特权模型；本内核单地址空间，无命名空间切分。这些号的 Linux 第一条几乎都是能力检查，本层 `-EPERM` 就是正确答复，不改。`unshare`/`setns` 与 `quotactl`/`quotactl_fd` **T17 已实现**（分支判别对齐内核、边界见下 T17 行）；`open_tree`/`move_mount`/`fsopen`/`fsconfig`/`fsmount`/`fspick`/`mount_setattr` **T18 已实现判序**（`may_mount()` 恒假所以多数终点是 `-EPERM`，但 `-EINVAL`/`-E2BIG`/`-EBADF`/`-EOPNOTSUPP` 这些先判的分支都是真判，见 T18 行） |
| 时钟高级 | —（**T16 已实现只读查询**） | `timer_create/settime/gettime`（进程级 POSIX 定时器，clockid∈{REALTIME,MONOTONIC}，到期在系统调用入口懒算、迟到 ≤1 时间片）、`getitimer`/`setitimer`（记账并触发对应信号）**T4 已实现**；`adjtimex`/`clock_adjtime`/`clock_adjtime64` **T16 已实现**（只读查询如实回 `TIME_ERROR` + `STA_UNSYNC`，调钟位 `-EPERM`，边界见 T16 行） |
| 内存高级 | `pkey_*`、`remap_file_pages` | `mremap` **T3 已实现**（缩小原址回；增长须 `MREMAP_MAYMOVE`，另划一段拷旧区分块 + 清零新增段；旧区不回还、`MREMAP_FIXED` 拒绝）；NUMA 5 条（`mbind`/`set_mempolicy`/`get_mempolicy`/`move_pages`/`migrate_pages`）**T7 已实现——单节点诚实语义**：本机只有一个内存节点 node 0，绑/迁到 node 0 返回成功、`get_mempolicy` 如实回 `MPOL_DEFAULT`、`move_pages` 的 status 全 0（没有页面需要跨节点迁移），未知 mode `-EINVAL`、非对齐地址 `-EINVAL`；`pkey_*`(288/289/290) 仍 `-ENOSYS`，且**这是唯一正确的答复**：LoongArch 的 `arch/loongarch/Kconfig` 没有 `ARCH_HAS_PKEYS`（`grep -n pkey` 空），`pkey_mprotect`/`pkey_alloc`/`pkey_free` 的 `SYSCALL_DEFINE` 全在 `#ifdef CONFIG_ARCH_HAS_PKEYS` 里面，配置关掉后这三个号在本架构上**落回 `sys_ni_syscall`** —— 内核里根本不存在它们，回 `-ENOSYS` 与 Linux 一致，不是「有硬件没做」也不是占位 |
| xattr 扩展属性 | —（**T4 已实现，进程内对象表**） | `setxattr`/`getxattr`/`listxattr`/`removexattr` × 3 变体（path/fd/lpath）：`LX_XATTR_MAX=8`、名 ≤32、值 ≤64；**不落文件系统、进程退出（reset/换镜像）即丢**；`fsetxattr(memfd)` 如实 `-EOPNOTSUPP`（匿名对象无 fs 属性） |
| 遗留逃逸（T8 已实现） | `splice`/`tee`/`vmsplice` | T8 做成**受限真实现**：用 `LX_IO_CHUNK` 内核缓冲在 fd 之间搬运（**不是零拷贝**——单地址空间没有 DMA 通道，硬说零拷贝就是假读数）。`splice`(76) 至少一端必须是管道，入端 ∈ {管道读端、真文件、memfd}、出端 ∈ {管道写端、memfd、真文件→`-EROFS`}，管道端不许带显式偏移（`-EINVAL`），memfd/文件端可按 `*off` 定位并在搬运后把新偏移写回用户内存；源空/目标满在无 `SPLICE_F_NONBLOCK` 时挂起重放、带 NONBLOCK 回 `-EAGAIN`，源管道写端全关回 0（EOF），目标管道无读者投 `SIGPIPE` 回 `-EPIPE`，有未屏蔽待投递信号回 `-EINTR`；`tee`(77) 从源管道 **peek 不消费**拷进另一管道，两端必须读/写端，方向错 `-EINVAL`；`vmsplice`(75) 把用户 iovec 逐段拷进管道（`SPLICE_F_GIFT` 只当提示、不消费用户页），管道满短写、一字节没写时按 NONBLOCK/信号/挂起处理，非管道写端 `-EBADF`。真文件当目标是只读卷的 `-EROFS`，不是"没实现" |
| 能力/个性化/调度时间片（T7） | `personality`、`capget`/`capset`、`sched_rr_get_interval_time64`、`set_mempolicy_home_node` | `personality`(92)：记住并回旧值，`0xFFFFFFFF` 只查询，不做执行域切换（本层无 32/64 位执行域）；`capget`(90)：版本 1/2 字长（`0x19980330`→1 字、`0x20071026`/`0x20080522`→2 字），有效/允许/可继承能力一律全 0（单用户无特权是**真实**能力集，不是空实现）；`capset`(91)：全 0 通过，任何置位 `-EPERM`（无能力可授予）；`sched_rr_get_interval_time64`(423)：与 127 同值（内核时间片），把 `timespec` 换成两个 int64；`set_mempolicy_home_node`(450)：单节点下对齐即成功 | 
| 受限真实现（T6） | `sendfile64`、`statfs64`/`fstatfs64`、`socketpair` | `sendfile64`：in∈{文件, memfd}、out∈{memfd, 管道写端}，经 `LX_IO_CHUNK` 内核缓冲分块搬运，其余种类 `-EINVAL`，目标管道无读者 `-EPIPE`；`statfs64`/`fstatfs64`：经 VFS 门面取后端真实卷容量（`blocks`）与块大小（`bsize`/`frsize`），`bfree` 如实 0（无空闲统计），`namelen=32`；均按 ILP32/LP64 两套布局写 |
| 日志/诊断（T11 已实现） | `syslog`(116) | T11 做成**受限真实现**：数据源是内核 dmesg 日志环（`ARKRTOS_USE_LOG_RING`），只读快照、不落盘，环被裁掉时 capacity/used 如实回 0；READ(2)/READ_ALL(3)/READ_CLEAR(4) 都是当场取快照——无日志唤醒队列、不做「等新日志」的阻塞（Linux 的 READ 会阻塞），空环回 0；用户 len 小于快照时按 Linux 口径回**尾部** len 字节（保留最新）；CLEAR(5) 清空；SIZE_UNREAD(9)/SIZE_BUFFER(10) 回环用量/容量；OPEN(1)/CLOSE(0) 无副作用；CONSOLE_OFF/ON/LEVEL(6/7/8) 只记一个控制台级别并可回读（type 8 返回旧值），本构建没有「按级别门控控制台输出」的通路，故只记账不生效；未知 type 与 READ 系列空 buf/负 len 一律 `-EINVAL`，拷贝失败 `-EFAULT` |

## 4. 已完成（有读数的，不是"写了代码"）

| 里程碑 | 读数 | 出处 |
|--------|------|------|
| L1 静态 Linux ELF（LA64 + RV32） | QEMU `[linux]` 14 条 check + `exit 7`；`[pipe]` 30、`[sig]` 31、`[dup]` 56 | `tools/linux_abi_gate.py` |
| L2 自研 `ld-ark.so`（`ARKRTOS_USE_DYNLOAD`） | 2×`PASS` + `exit 105`，坏夹具 `exit 127` | `tools/dynlink_gate.py` |
| L2 真 musl 1.2.5 动态（LA64，自建工具链） | `hello from musl loongarch64` + 全段装载读数 | `docs/真实Linux动态链接-范围与分期.md` §P4 |
| 号表批 T1：12 个常用号 | `clock_getres`/`getgroups`/`getrlimit`/`setrlimit`/`getppid`/`getgid`/`getegid`/`sysinfo`/`prlimit64`/`membarrier`/`statx`/`clock_getres64`；宿主 **1108 checks / 0 failed**（LA64 布局）+ **124 / 0**（ARM 32 位布局） | `kernelsrc/tests/test_linux_abi_host.c`、`tools/coverage_gate.py` |
| 号表批 T2f（2026-12-11）：号表推满 100% + 153 条 errno 表态表 | 真做 22 个号：`pwrite64`/`preadv`/`pwritev`/`preadv2`/`pwritev2`（定位读写，只读卷 EROFS、目录 EISDIR、管道 ESPIPE，`preadv` 跨 iovec 累加偏移、> `LX_IO_CHUNK` 分块、短读即停）、`setuid`/`setgid`/`setreuid`/`setregid`/`setfsuid`/`setfsgid`/`setgroups`（单用户身份，0/-1 过、其余 EPERM）、`ioprio_set`/`ioprio_get`（记-读自洽，不参与调度）、`sethostname`/`setdomainname`（真进 `uname`，64 上限、NULL/窗口外 EFAULT）、`mknodat`/`symlinkat`/`linkat`（已存在 EEXIST 先于 EROFS）；其余 153 个号按四档表态（EROFS/EOPNOTSUPP/EPERM/ENOSYS，见 §3.2）；号表 **327/327 = 100.00%**；宿主 **1546 checks / 0 failed**；`arkrtos_linux_abi` 行覆盖 **97.77%**（基线 97.60）；QEMU `[linux]` **15 条 check + exit 7**、parser 4/4；全量门禁 `--jobs 4` 与覆盖率门禁 `--jobs 6` 均全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`tools/ci_gate.py` |
| 语义层批 T3/T4（2026-12-11）：事件族 + xattr + 内存/子对象/定时器 | `eventfd2`/`timerfd_create/settime/gettime`/`signalfd4`/`inotify_init1/add_watch/rm_watch`/`epoll_create1/ctl/wait/pwait`（水平触发就绪 + 时间片重放；`epoll_pwait` 按 native timespec；inotify 只登记 watch、无事件源）；xattr 12 条（进程内表，见 §3.2）；`memfd_create`/`pidfd_open/getfd/send_signal`/`process_vm_readv/writev`/`mremap`/`timer_create/settime/gettime`/`getitimer`/`setitimer`；容量 `LX_MAX_FD=8`/`LX_PIPE_MAX=2`/`LX_EVFD_MAX=4`/`LX_TFD_MAX=4`/`LX_SFD_MAX=2`/`LX_INO_MAX=1`/`LX_EP_MAX=2`/`LX_MEMFD_MAX=2`/`LX_PIDFD_MAX=2`/`LX_PTIMER_MAX=2`；修 `arkrtos_linux_abi_reset` 未清 `s_xattr[]` 的槽位泄漏（进程间串味）；宿主默认档 **1757 checks / 0 failed**、SELECT 档 **2259 / 0 failed**；`arkrtos_linux_abi` 行覆盖 **97.61%**（基线 97.60）；`ci_gate`/`coverage_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| socket 补充面批 T5（2026-12-11）：`sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg`/`recvmmsg_time64` | 五个号真实现：`sendmsg`(211)/`recvmsg`(212)/`sendmmsg`(269)/`recvmmsg`(243)/`recvmmsg_time64`(417)。msghdr 两套布局（ILP32 28B / LP64 56B，`LX_ABI_ILP32` 判据）；iovec 逐段拼进内核静态 2KB `s_msg_buf`（>16 段 `-EINVAL`、总长 >2048 `-EMSGSIZE`）；带 name 走 SENDTO/RECVFROM，来源地址按 `getsockname` 同一条路裸写用户 sockaddr、再按 `namelen` 容量截断、回写真实长度 16；`msg_flags` 每次回写 0（不产生控制消息/截断标记）；`sendmsg` 带非空 control 一律 `-EOPNOTSUPP`；`recvmmsg` 非零超时如实 `-ENOSYS`，`MSG_DONTWAIT` 按 Linux 语义「不等」而非「只收一条」（收满 vlen 或撞 EAGAIN 才停）；批量号第一条允许阻塞重放、后续没有进度就收手，已交付条数照常返回；无任务身份（内核上下文）四个号一律 `-ENOSYS`；从表态表删掉 5 行、分发表接线；宿主 **1757 / 2259 / 2719 checks、0 failed**（default / select / socket 三档），12 条告警 flag 四档（含 FORCE64）零告警；`arkrtos_linux_abi` 行覆盖并集 **97.64%**（基线 97.60，新增 62+39 条断言把新增段顶回去）；`ci_gate`/`coverage_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T6（2026-12-11）：`statfs64`/`fstatfs64`/`sendfile64`/`socketpair` | 四个号真实现（受限，边界见 §3.2）：`statfs64`(43)/`fstatfs64`(44) 经 VFS 门面 `arkrtos_vfs_app_statfs` 取后端真实卷容量（`blocks`/`bsize`/`frsize`，`bfree` 如实 0），ILP32 84B / LP64 120B 两套布局；`sendfile64`(71) in∈{文件,memfd} out∈{memfd,管道写端}，`LX_IO_CHUNK` 内核缓冲分块搬运、短写即停、目标管道无读者 `-EPIPE`、显式 `*uoff` 搬运后越窗返回已搬量；`socketpair`(199) `AF_UNIX` 双向管道对（新 fd 种类 `LX_FD_SOCKPAIR`，一对占 2 管道 + 2 fd 槽，dup 复用同一对、关一端对侧 EOF/-EPIPE，就绪并入 select/poll 判据）；`LX_PIPE_MAX 2→8`、新增 `LX_SP_MAX=4`/`LX_FD=8`；`splice`/`tee`/`vmsplice` 保持 `-ENOSYS` 并登记；宿主 **1855 / 2361 / 2821 checks、0 failed**（default / select / socket 三档）、FORCE64 **1902 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.64%**（基线 97.60）、vfs **98.87%**（基线 98.79）；`warn_gate` 零告警、`coverage_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`kernelsrc/src/arkrtos_vfs.c`、`kernelsrc/include/arkrtos_vfs.h`、`kernelsrc/tests/test_vfs_host.c` |
| 号表批 T7（2026-12-11）：`personality`/`capget`/`capset`/单节点 NUMA/`sched_rr_get_interval_time64` | 十个号真实现（边界见 §3.2）：`personality`(92) 记值回旧值、`0xFFFFFFFF` 只查询，`arkrtos_linux_abi_reset` 一并归零（进程属性不跨 exec）；`capget`(90) 三种版本字长（`0x19980330`→1 字、`0x20071026`/`0x20080522`→2 字）、能力全 0（单用户无特权是真实能力集）、data 可空、hdr 回写版本；`capset`(91) 全 0 通过、置位一律 `-EPERM`；单节点 NUMA：`mbind`(235)/`set_mempolicy`(237)/`set_mempolicy_home_node`(450) 对齐即成功、未知 mode 与非对齐地址 `-EINVAL`，`get_mempolicy`(236) 回 `MPOL_DEFAULT` 且 nodemask 清 0，`migrate_pages`(238) 回 0（无页可迁），`move_pages`(239) 逐页 status 全 0，坏 pid `-ESRCH`；`sched_rr_get_interval_time64`(423) 与 127 同值（内核时间片），`timespec` 换成两个 int64；从表态表删 10 行（102→92）、分发表接线；宿主 **1903 / 2409 / 2869 checks、0 failed**（default / select / socket 三档）、FORCE64 **1903 / 0**、SCHED 档 **2025 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.63%**（基线 97.60）；`warn_gate`/`coverage_gate`/`ci_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T8（2026-12-11）：`splice`/`tee`/`vmsplice` | 三个号受限真实现（边界见 §3.2）：`splice`(76) 6 参（fd_in/off_in/fd_out/off_out/len/flags），至少一端是管道，入端 ∈ {管道读端、真文件、memfd}、出端 ∈ {管道写端、memfd、真文件→`-EROFS`}，管道端带偏移 `-EINVAL`、未知 flags `-EINVAL`，memfd/文件端按 `*uoff` 定位并在搬运后回写新偏移（坏指针 `-EFAULT`），`LX_IO_CHUNK` 分块搬运、短写即停；源空/目标满无 NONBLOCK 时 `lx_pipe_sleep` 挂起重放、带 NONBLOCK `-EAGAIN`、源管道写端全关回 0、目标无读者 `-EPIPE`+`SIGPIPE`、待投递信号 `-EINTR`；`tee`(77) 从源管道 peek 不消费拷入目标管道，两端方向校验、未知 flags `-EINVAL`；`vmsplice`(75) 用户 iovec 逐段拷进管道写端，`vlen<0`/`>LX_IOV_MAX` `-EINVAL`、非写端 `-EBADF`、管道满短写、一字节没写时按 NONBLOCK/信号/挂起；从表态表删 3 行（92→89）、分发表接线；宿主 **1989 / 2507 / 2967 checks、0 failed**（default / select / socket 三档）、FORCE64 **1989 / 0**、SCHED 档 **2080 / 0**、ARM 两档各 **124 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.64%**（基线 97.60）；`warn_gate`/`coverage_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T9（2026-12-12）：POSIX AIO 7 条 | `io_setup`/`io_destroy`/`io_submit`/`io_cancel`/`io_getevents`/`io_pgetevents`/`io_pgetevents_time64` 受限真实现（受限语义见 §3.2）：提交即同步完成 + 固定事件环（`LX_AIO_RING_MAX=8`、`LX_AIO_CTX_MAX=2`），cookie 32 位，`io_getevents` 从不阻塞、不足 `min_nr` 如实回实际条数；iocb 固定 64B（ILP32/LP64 一致），支持 PREAD/PWRITE/FSYNC/FDSYNC/NOOP/PREADV/PWRITEV，POLL/RESFD `-EINVAL`；从表态表删 7 行（89→82）、分发表接线、`reset` 清 `s_aio[]`；宿主 **2083 / 2601 / 3061 checks、0 failed**（default / select / socket 三档）、ARM 两档各 **124 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.67%**（基线 97.60）；`warn_gate`/`coverage_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T10（2026-12-12）：POSIX mq 8 条 | `mq_open`(180)/`mq_unlink`(181)/`mq_timedsend`(182)/`mq_timedreceive`(183)/`mq_notify`(184)/`mq_getsetattr`(185)/`mq_timedsend_time64`(418)/`mq_timedreceive_time64`(419) 受限真实现（边界见 §3.2）：内核常驻队列 + 名字平坦表 + 优先级降序 FIFO + 时间片重放阻塞；从表态表删 8 行（82→74）、分发表接线、`reset` 清 `s_mq[]`/`s_mq_wait[]`；修 3 个真 bug（`mq_timedreceive` 出队返回长度错用已前移的 `e->len`、`lx_obj_dec` 关最后一个 fd 就回收命名队列、`lx_mq_abs_ms` 钳到 `0xFFFFFFFF` 回绕致远期超时误判过期）；宿主 **2206 / 2740 / 3200 checks、0 failed**（default / select / socket 三档）、ARM 两档各 **124 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.64%**（基线 97.60）；`warn_gate`/`coverage_gate`/`ci_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T11（2026-12-12）：`syslog`(116) | `syslog`(116) 受限真实现（边界见 §3.2）：接内核 dmesg 日志环做快照读，覆盖 READ/READ_ALL/READ_CLEAR + CLEAR + SIZE_UNREAD/SIZE_BUFFER + OPEN/CLOSE + CONSOLE_OFF/ON/LEVEL；从表态表删 1 行（74→73）、分发表接线、`reset` 恢复控制台级别为 7；宿主用例给四个环函数同名强定义驱动本号（产物构建由 arkrtos_log.c 真实实现顶掉），`-Wmissing-prototypes` 前置声明消警；宿主 **2232 / 2766 / 3226 checks、0 failed**（default / select / socket 三档）、ARM 两档不变；`arkrtos_linux_abi` 行覆盖并集 **97.63%**（基线 97.60）；`warn_gate`(318 TU 0 告警)/`coverage_gate`/`ci_gate` 全绿；开档后原以 116 当「未知号」样本的 `example/qemu_loongarch64/elf/linux_hello.c` 3c) 格改用 425（`io_uring_setup`）；T19 又把 425 做成真实现，遂换成 241（`perf_event_open`，仍在表态表里回 `-ENOSYS`）——116 已真实现，再拿它验「未知号」就是假判据 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`example/qemu_loongarch64/elf/linux_hello.c` |
| 号表批 T12（2026-12-12）：SysV msg/sem + `kcmp` + `clone3` | `msgget`(186)/`msgsnd`(189)/`msgrcv`(188)/`msgctl`(187)、`semget`(190)/`semop`(193)/`semctl`(191)/`semtimedop_time64`(420)、`kcmp`(272)、`clone3`(435) 真实现（msg/sem 边界见 §3.2）：消息队列与信号量集都是内核常驻对象表 + 序号 id，阻塞走时间片重放（`semtimedop_time64` 带绝对超时）；`kcmp` 只支持同 pid（跨 pid 无跨地址空间对象可比较，`-EPERM`）；`clone3` 解析固定 88 字节 args（size 超长截断、未知 flags `-EINVAL`、THREAD 形态要求栈）；从表态表删 11 行（73→62）、分发表接线、`reset` 清 `s_msq[]`/`s_sem[]` 与等待标记；宿主 **2346 / 2882 / 3342 checks、0 failed**（default / select / socket 三档）、FORK 档 **2370 / 0**；`arkrtos_linux_abi` 行覆盖并集 **94.94%**（T12 新增段本身把并集拉到基线以下，靠紧随的 T13 补测顶回 97.62%，见下行）；`warn_gate`/`coverage_gate`/`ci_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`tools/coverage_gate.py` |
| 覆盖率补测批 T13（2026-12-12）：`linuxabifork` 档 + 跨进程记录锁 | 新增覆盖率档 `linuxabifork`（`-DARKRTOS_USE_LINUX_FORK=1 -DARKRTOS_USE_PAGING_DEMAND=1`，`-Wl,--wrap=arkrtos_port_svc_exec_frame`）；补 `t_t13` 钉 T12 的边界行：msg 的 id 太小/带 mode 取回/`qbytes` 钳位/RMID 后同槽重建老 id `-EINVAL`/0 号身份，sem 的 4 集上限/`SEM_UNDO` 两笔合并与钳位/UNDO 表满 32 格/`uarg` 越界/`nsems=0` 集，FORK 档的 `clone`/`clone3` 各形态、5 种 `fork` errno 映射、`wait4`/`waitid` 全部边界（含 `WNOWAIT`/`siginfo` 字段偏移/代次不匹配/「别人的儿子」不认领）、`SIGCHLD` 通知（`rt_sigprocmask` 屏蔽 + `rt_sigpending` 读 bit16）、fork 时 fd 表复制（普通文件 + `mq_open` 对象 fd）、跨进程记录锁（`F_GETLK` 回填五字段、路径不同不冲突、`F_SETLK` `-EAGAIN`、`F_SETLKW` 无重放 `-ENOSYS`、解锁后可加、中间压锁劈裂成两条）；宿主 **2402 / 2942 / 3402 checks、0 failed**（default / select / socket 三档）、FORK 档 **2527 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.62%**（基线 97.60）；`coverage_gate`/`linux_abi_gate`(14 passed)/`fork_gate`(71 passed)/`dynlink_gate`(13 passed)/`ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**（同日一次 `linux-abi` 红是 QEMU chardev 丢了 `[ELF] tamper check PASS` 整行：单独复跑 14 passed / 0 failed；已按 `dynlink_gate` 同源口径给 `linux_abi_gate` 加「只在丢行类问题上重开一次、判据不变」的重放，条数/退出码/坏夹具被放过这类语义问题不重试） | `kernelsrc/tests/test_linux_abi_host.c`、`tools/coverage_gate.py`、`tools/linux_abi_gate.py` |
| 号表批 T14（2026-12-12）：内核密钥环 + 三个如实表态号 | `add_key`(217)/`request_key`(218)/`keyctl`(219) 真实现（边界见 §3.2）：内核常驻密钥表 `LX_KEY_MAX=8` 条、序列号 `(槽+1)<<15|序号`、type≤16/desc≤32/payload≤64、单张会话环 `0x40000001`、revoke/invalidate 后如实 `-EKEYREVOKED`、未知命令 `-EOPNOTSUPP`；同批 `restart_syscall`(128)→`-EINTR`、`remap_file_pages`(234)→`-EINVAL`、`name_to_handle_at`(264)/`open_by_handle_at`(265)→`-EOPNOTSUPP` 按 Linux 在本层条件下的正确返回码表态；从表态表删 7 行（62→55）、分发表接线、`reset` 清 `s_key[]` 与序号；宿主 `t_t14` 覆盖建/幂等/读回/DESCRIBE/UPDATE/环号/查找/链接/权限/吊销/失效/容量 `-EDQUOT`/CLEAR 后序号复用/UNLINK/换镜像失效与各条 `-EFAULT`/`-EINVAL`/`-ENOKEY` 坏入参；宿主 **2494 / 3034 / 3494 checks、0 failed**（default / select / socket 三档）、FORK 档 **2619 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.66%**（基线 97.60）；`warn_gate`/`coverage_gate`/`linux_abi_gate`(14 passed) 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T15（2026-12-12）：`futex_waitv` + `process_madvise`/`process_mrelease` | 三个号真实现（边界见 §3.2）：`futex_waitv`(449) 一次等多个键、2 槽×128 键、按槽重放、唤醒时现算键；`process_madvise`(440) 仅自身、DONTNEED/FREE 真清零、其余 advice 无操作或如实表态；`process_mrelease`(448) 仅自身、已退出经分页后端归还、幂等回 0；`pidfd` 记录任务 `generation`（FORK 档）避免任务号复用认错人，非 FORK 档按 pid 判；从表态表删 3 行（55→52）、分发表接线、`reset` 释放 waitv 槽；宿主 `t_t15`/`t_t15f` 覆盖各边界（含重放 EFAULT/ENOSYS、超时饱和、逐项读失败、总长溢出、分块清零）；宿主 **2531 / 3071 / 3531 checks、0 failed**（default / select / socket 三档）、FORK **2659 / 0**、futex **2966 / 0**、sigio **2581 / 0**、filemap **2639 / 0**；`arkrtos_linux_abi` 行覆盖并集 **97.65%**（基线 97.60）；`warn_gate`/`coverage_gate`/`linux_abi_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T16（2026-12-12）：`adjtimex` + `clock_adjtime(64)` + `lookup_dcookie` | 四个号真实现（边界见 §3.2）：`adjtimex`(171)/`clock_adjtime`(266)/`clock_adjtime64`(405) 共一份实现 —— 只读查询（`modes==0` 或 `ADJ_OFFSET_SS_READ`）写 0 + `STA_UNSYNC` + `TIME_ERROR(5)`，调钟位 `-EPERM`，未知位 `-EINVAL`，`clockid` 只认 REALTIME/TAI，`struct timex` 两套布局（ILP32 100B `status@20` / LP64 184B `status@40`），读不出 `utx` 时按全 0 查询继续且不回写；`lookup_dcookie`(18) 无 dcookie 注册表 → `-ENOENT`（Linux 对未登记 cookie 的返回），`len` 上限 4096、空 `buf` `-EFAULT`，ILP32 compat 参数格 `(lo,hi,buf,len)`；从表态表删 4 行（52→48）、分发表接线；宿主 `t_t16` 覆盖 `status`/`modes` 回写、除 `status` 外整块 0、NULL、三类 modes、坏 clockid 与 modes 的判序、读失败不回写、写失败 `-EFAULT`、dcookie 三种坏参数与「查不到不动用户内存」；宿主 **2562 / 3102 / 3562 / 2690 / 2997 / 2612 / 2670 checks、0 failed**（default / select / socket / FORK / futex / sigio+FORCE64 / filemap 七档，含 LP64 布局档）；`arkrtos_linux_abi` 行覆盖并集 **97.66%**（基线 97.60）；`linux_abi_gate` 14 passed、`gen_api_doc` 无 diff | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T17（2026-12-12）：`unshare` / `setns` / `quotactl(_fd)` + `nfsservctl` 表态纠正 | 四个号真实现（边界见 §3.2），分支顺序逐条对齐内核源：`unshare`(97) 先补隐含位（`NEWUSER→THREAD\|FS`、`VM→SIGHAND`、`SIGHAND→THREAD`、`EMPTY_MNTNS→NEWNS`、`NEWNS→FS`），不在 `THREAD\|FS\|FILES\|SIGHAND\|VM\|SYSVSEM\|NS_ALL\|EMPTY_MNTNS` 内的位 `-EINVAL`，`THREAD\|SIGHAND\|VM` 且组内多于自身 `-EINVAL`，命名空间位（含 NEWUSER）`-EPERM`（无 ns 对象 / 无 CAP_SYS_ADMIN），其余共享位成功；`setns`(268) fd 未打开 `-EBADF`，标准流/非 pidfd `-EINVAL`，pidfd 且 `flags==0` 或含 NS_ALL 外位 `-EINVAL`、否则 `-EPERM`；`quotactl`(60) `type=cmd&0xff>=3` `-EINVAL`，`special=NULL` 时 `Q_SYNC` 回 0、其余 `-ENODEV`，有设备则解析路径（坏指针 `-EFAULT`）后 `-ENOTBLK`（本层无块设备节点）；`quotactl_fd`(443) fd 未打开 `-EBADF`、`type>=3` `-EINVAL`，普通文件/目录上的写类命令 `-EROFS`（只读卷 `mnt_want_write` 先撞），其余（含 memfd 读写、普通文件读命令）`-ENOSYS`（无 `s_qcop`）；`nfsservctl`(42) 按 asm-generic `sys_ni_syscall` 把表态从 `-EPERM` 改 `-ENOSYS`；从表态表删 4 行（48→44）、改 1 行、分发表接线；宿主 `t_t17` 覆盖上列每个分支（含 `NEWNS\|IO` 未知位先判、`EMPTY_MNTNS` 别名、pidfd flags 网格、quotactl 坏指针/ENOTBLK、quotactl_fd 文件 vs memfd 的 EROFS/ENOSYS 分野）；宿主 **2596 / 3136 / 3596 / 2724 / 3031 / 2646 / 2704 checks、0 failed**（default / select / socket / FORK / futex / sigio+FORCE64 / filemap 七档）；`arkrtos_linux_abi` 行覆盖并集 **97.66%**（基线 97.60）；`linux_abi_gate` 14 passed、`coverage_gate` 全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T18（2026-12-12）：mount API 族 7 个号 | `open_tree`(428)/`move_mount`(429)/`fsopen`(430)/`fsconfig`(431)/`fsmount`(432)/`fspick`(433)/`mount_setattr`(442) 按内核 v6.6 判序落地（边界见 §3.2）：`move_mount`/`fsopen`/`fsmount`/`fspick` 首查 `may_mount()`（本层恒假、caps 全 0）→ 恒 `-EPERM`；`mount_setattr` flags 白名单 `-EINVAL` → `usize>4096` `-E2BIG` / `usize<32` `-EINVAL` → `-EPERM`；`fsconfig` 不查权限，cmd 形状 `-EINVAL`、未知 cmd `-EOPNOTSUPP`、未打开 fd `-EBADF`、打开着的普通 fd（不是 fs_context）`-EINVAL`；`open_tree` flags `-EINVAL`、`RECURSIVE` 无 `CLONE` `-EINVAL`、detached `-EPERM`、坏指针 `-EFAULT`、`AT_EMPTY_PATH` 空路径取 dfd、非 detached 返回只读句柄（无 O_PATH，已在 §3.2 写明差异）；从表态表删 7 行（44→37）、分发表接线；宿主 `t_t18` 覆盖上列每个分支（含每个 `fsconfig` cmd 的「形状合法」路径）；宿主 **2636 / 3176 / 3636 / 2764 / 3071 / 2686 / 2744 checks、0 failed**（default / select / socket / FORK / futex / sigio+FORCE64 / filemap 七档）+ `riscv32 off` 档 `0 failed`；`arkrtos_linux_abi` 行覆盖并集 **97.68%**（基线 97.60）；`coverage_gate` 83 个模块全绿 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T19（2026-12-12）：io_uring 三号 + 环映射 | `io_uring_setup`(425)/`io_uring_enter`(426)/`io_uring_register`(427) 受限真实现（边界见 §3.2）：提交环/完成环放用户 mmap 窗口（4K 对齐空闲段，内核经 `copy_from_user`/`copy_to_user` 读写），mmap 偏移 `SQ=0`/`CQ=1<<27`/`SQES=1<<28`，`io_uring_params` 112 字节按 UAPI 绝对偏移回填（sq_entries@0、cq_entries@4、flags@8、sq_off@40、cq_off@80）；**同步内联完成**——`io_uring_enter` 当场从 SQ array 取 SQE、执行、写 16 字节 CQE 并推进 SQ head，CQ 满则 `overflow++` 丢弃、GETEVENTS 不阻塞；opcode 支持 NOP/READV/WRITEV/FSYNC/CLOSE/READ/WRITE，其余 SQE 回 `res=-EINVAL`，READ/WRITE 只接普通文件（只读）与 memfd，其余 `-EOPNOTSUPP`，`off==~0` 走 fd 当前偏移并推进；`io_uring_register` 不做任何注册一律 `-EINVAL`；容量 `LX_URING_MAX=4`/`LX_URING_ENTRIES_MAX=64`；修 setup params 回填失败时不归还 `s_uring[]` 槽的真 bug（用户可用尾部指针触发）；从表态表删 3 行（37→34）、分发表接线、`lx_obj_inc/dec`/`lx_mmap`/`reset` 接线；宿主 `t_t19` 覆盖环布局、提交/完成、CQ 溢出、坏参数与 setup 三条失败面；宿主 **2749 / 3289 / 3749 / 2877 / 3184 / 2799 / 2857 checks、0 failed**（default / select / socket / FORK / futex / sigio+FORCE64 / filemap 七档）+ `riscv32 off` 档 `0 failed`；`arkrtos_linux_abi` 行覆盖并集 **97.72%**（基线 97.60）；`linux_abi_gate` 14 passed；`coverage_gate` 83 个模块全绿；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped** | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T20（2026-12-12）：SysV shm 第一步 —— la64 同 PA 跨 space 映射原语 | 未新增 syscall：`shmget`(194)/`shmctl`(195)/`shmat`(196)/`shmdt`(197) 仍在表态表回 `-ENOSYS`（34 行不变） | 端口层四个原语（`ARKRTOS_USE_PAGING_SHM` 档内，关档由 `arkrtos_hal.h` 的 `#else` 宏一律 `(-1)`、零符号）：`pair_acquire/pair_release` 分离「段持有帧」与「空间挂载帧」；`map_foreign/unmap_foreign` 只做跨 space 挂载/卸载（refcount ±1、不还帧），整段 all-or-nothing。QEMU 现场自检 `[SX]`（`example/qemu_loongarch64/main.c`，`arkrtos_port_irq_init()` 之后、调度器起来之前、全在临界区内同步完成）：同一对帧同时挂进 space0/space1 的两个不同 VA，space0 写 A、space1 读到 A 且反向写 B、space0 读到 B；八种坏参数（重复认领 / 空间越界 / VA 未 8 KB 对齐 / 长度非 8 KB 倍数 / PA 未对齐 / VA 越窗 / PA 越池 / 重复映射）逐条必须 -1（`neg=255`）；两个空间都撤之后 `release` 才归零、再 release -1、帧池可再分配到帧。读数（SHM 档实跑）：`[SX] alloc pa=0x04000000 acq=0 acq2=-1`、`[SX] map s0=0 s1=0 neg=255`、`[SX] see0=0x53483041 see1=0x53483041 see0b=0x53483042`、`[SX] unmap1=0 unmap0=0 unmap-again=-1`、`[SX] release=0 release-again=-1 realloc=0 free=0`、`[SX] result=ok`。`tools/fork_gate.py` 的 SHM 档新增这六条锚点（逐行钉：`acq=0 acq2=-1`、`s0=0 s1=0 neg=255`、`see0==see1` 且 `see0b!=see0` 的等值检查、`release/release-again/realloc/free`）与三条反假绿坏样本（删结论行 / 两空间看到不同字 / 坏参数被放过）；check 条数不变（SHM 档仍 92 条），十档读数 `79/84/92/179/199/210/226/274/310/322` 全 ok、`parser-selfcheck` 全判红；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**。 | `kernelsrc/port/loongarch/la64/arkrtos_port.c`、`kernelsrc/include/arkrtos_hal.h`、`example/qemu_loongarch64/main.c`、`tools/fork_gate.py` |
| 号表批 T21（2026-12-13）：SysV shm 四号 ABI 层 | `shmget`(194)/`shmctl`(195)/`shmat`(196)/`shmdt`(197) 受限真实现（边界见 §3.2）：段表 `LX_SHM_MAX=4`、每段最多 `LX_SHM_ATT_MAX=4` 处挂载，id=`((槽+1)<<15)|seq`；`shmget` size 向上取整到 8 KB、帧所有权记在段上（`frame_alloc` + 逐对 `pair_acquire`，失败整段回滚）、key 复用/`IPC_EXCL` `-EEXIST`/请求大于已有段 `-EINVAL`/槽满 `-ENOSPC`；`shmat` 只挂载（`map_foreign`）、内核挑地址、`shmaddr!=0`/`SHM_RDONLY`/`SHM_RND`/`SHM_REMAP`/`SHM_EXEC` 一律 `-EINVAL`、已 RMID `-EIDRM`；`shmdt` 按「当前任务+地址」卸载、重复 `-EINVAL`；`shmctl` 支持 `IPC_RMID`（最后一个挂载撤走才 `pair_release` 还帧）/`IPC_STAT`（80B `shmid64_ds`，uid/gid 恒 0）/`IPC_SET`（只更 mode 低 9 位）/`SHM_LOCK`/`SHM_UNLOCK` 恒 0；退出钩子与 `reset` 各增补 `lx_shm_task_exit`/`lx_shm_reset_all`；表态表 4 行按 `#if` 条件化（SHM 档消失、关档仍在）、分发表接线。QEMU 夹具 `example/qemu_loongarch64/elf/linux_fork.c` 新增 `[shm]` 段 17 条（前缀独立，不扰十档 `[fork]` 期望值）：段建/挂/`SHM_RDONLY` 回 -EINVAL/起始清零、fork 子进程双向可见（bits=1 与 0xA5A5=42405）、`IPC_STAT` 的 segsz=8192 与 nattch=1、RMID 后 `shmat` 回 -EIDRM、`shmdt` 与重复 `shmdt`、key 复用/同 id/`IPC_EXCL` 回 -EEXIST。`tools/fork_gate.py` 加 `SHM_SEC_CHECKS=17`（独立前缀计数、非 SHM 档要求 0 条）、11 条逐行锚点、3 条坏样本；十档读数 `79/84/92/179/199/210/226/274/310/322` 全 ok、`parser-selfcheck` 全判红；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**（coverage_gate 83 模块不低于基线、linux_abi_gate 14 passed、linux-abi-cov 100%） | `kernelsrc/src/arkrtos_linux_abi.c`、`example/qemu_loongarch64/elf/linux_fork.c`、`tools/fork_gate.py` |
| 号表批 T22（2026-12-13）：SysV shm 语义补齐（固定地址 / `SHM_RND` / `SHM_STAT` / `IPC_INFO` / `SHM_INFO`） | `shmat`(196)/`shmctl`(195) 边界扩展（不动端口——`arkrtos_port.c` 是用户 WIP；`SHM_RDONLY` 需要端口只读映射，留待端口侧落地）：`shmat` 支持调用方指定地址（`shmaddr!=0`，按 8 KB 对齐校验、越窗 `-EINVAL`、目标 VA 已占用 `-EINVAL`、成功后推堆游标），`SHM_RND` 按 8 KB 下取整后挂载；`shmctl` 新增 `IPC_INFO`(3) 72B `struct shminfo`（shmmax=帧数×4096、shmmin=1、shmmni=4、shmseg=4、shmall=帧数）、`SHM_INFO`(14) 48B（used_ids/shm_tot/shm_rss 真算、swap 三项 0）、`SHM_STAT`(13) 首参当索引（槽空/越界 `-EINVAL`，成功返回段 id 并回填 ds）；`SHM_RDONLY`/`SHM_REMAP`/`SHM_EXEC` 仍 `-EINVAL`（诚实边界不变）。QEMU 夹具 `[shm]` 段由 17 条扩到 31 条（新增 14 条 `T22 …`：固定地址落位 / 未对齐 `-EINVAL` / 同址重复挂载 `-EINVAL` / `SHM_RND` 回 8 KB 对齐地址 / 按地址依次 `shmdt`、`SHM_STAT` 回 id 且 segsz=8192、`IPC_INFO` 的 rc+shmmni+shmseg、`SHM_INFO` 的 rc+used_ids=1+shm_tot=2 页）。`tools/fork_gate.py`：`SHM_SEC_CHECKS` 17→**31**、新增 13 条逐字锚点 + 1 条「SHM_RND 回来的地址必须 8 KB 对齐」语义检查、新增 5 条坏样本（少一条读数 / 固定地址没落位 / `SHM_RND` 返回 12345 未对齐 / `shmmni` 改 3 / `used_ids` 改 2）；十档读数 `79/84/92/179/199/210/226/274/310/322` 全 ok（`[shm]` 31 条只在 SHM 档出现，非 SHM 档仍要求 0 条）、`parser-selfcheck` 全判红；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**（coverage_gate 83 模块不低于基线、linux_abi_gate 14 passed） | `kernelsrc/src/arkrtos_linux_abi.c`、`example/qemu_loongarch64/elf/linux_fork.c`、`tools/fork_gate.py` |
| 号表批 T23（2026-12-13）：socketpair 端点语义补齐（204–210 七号默认档本地实现） | `getsockname`/`getpeername`/`sendto`/`recvfrom`/`shutdown`/`getsockopt`/`setsockopt` 对 socketpair 端点走本地实现：`SOCK_DGRAM`/`SOCK_SEQPACKET` 保留报文边界（`dg_len[LX_SP_DG_MAX=4]` 长度环、字节仍在 `LX_PIPE_BUF=256` 缓冲，整条入队/整条出队），认 `MSG_PEEK`（不消费）/`MSG_TRUNC`（回整条）/`MSG_DONTWAIT`（空队列 `-EAGAIN`）/`MSG_NOSIGNAL`；`SOCK_DGRAM` 对端全关读/写 `-ECONNREFUSED`，`SOCK_SEQPACKET` 对端关读回 0（EOF）/写 `-EPIPE`；`shutdown` 按 per-端点 `SHUT_RD`/`SHUT_WR`（不回改管道引用计数，`how>2` `-EINVAL`）；`getsockopt` 只认 `SOL_SOCKET` 的 `SO_TYPE`/`SO_DOMAIN`/`SO_ERROR`、`setsockopt` 一律 `-ENOPROTOOPT`；非 sockpair 的合法 fd `-ENOTSOCK`、不存在 `-EBADF`。QEMU 夹具 `[spair]` 段 38 条 ok（修 `int sp[2]` 类型、`SHUT_WR` 后写改用 `MSG_NOSIGNAL` `sendto`）exit 56；宿主 default/select/socket/futex/arm **2890/3435/3895/3325/124 checks、0 failed**；`tools/linux_abi_gate.py` 新增 `EXPECT_SPAIR_CHECKS=38` + spair 2 条坏样本（14 passed）；`arkrtos_linux_abi` 覆盖率 **97.65%**（基线 97.60，未用 `--update`）；全量 `ci_gate --jobs 1` **143 passed / 0 failed / 0 skipped**。 | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`example/qemu_loongarch64/elf/linux_dup.c`、`tools/linux_abi_gate.py` |
| 号表批 T3：4 个信号号 | `sigaltstack`（`SS_DISABLE`/`SS_ONSTACK`、两向 `-EFAULT`、`-EINVAL`/`-ENOMEM`/`-EPERM`）、`rt_sigtimedwait`(137/421)（从 pending 取号并回填 `siginfo`、`timeout=0` → `-EAGAIN`、到期 re-pend、纳秒越界 `-EINVAL`）、`rt_sigqueueinfo`(138)/`rt_tgsigqueueinfo`(240)（`si_code>0` 拒绝、载荷 `-EFAULT`、`tgid!=tid` → `-ESRCH`）、`SA_ONSTACK` 帧址在 ABI 层按 atop-total 自算；宿主 **6093/6239 行 = 97.66%**（11 档并集，基线 97.60）；QEMU `[linux]` **15 条 check** 全 ok；号表 **141/327 = 43.12%**；全量门禁 **142 passed / 0 failed / 0 skipped** | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c`、`tools/linux_abi_gate.py` |
| 号表批 T2 收尾：`gettimeofday`/`settimeofday` + `mlock` 族 + `waitid` | `gettimeofday`(169) 如实 `-ENOSYS`（无墙钟，与 `clock_gettime(CLOCK_REALTIME)` 同口径）、`settimeofday`(170) `-EPERM`；`mlock`(228)/`munlock`(229)/`mlockall`(230)/`munlockall`(231)/`mlock2`(284)（无 swap → 常驻语义，仍按窗口校验：越界/窗口外 `-ENOMEM`、`len=0` 回 0、`mlockall` 只认 `MCL_CURRENT|MCL_FUTURE`、`mlock2` 只认 `MLOCK_ONFAULT`）；`waitid`(95) 只认 `WEXITED|WNOHANG|WNOWAIT` + `P_ALL`/`P_PID`，写 128B `siginfo`（`si_pid`/`si_uid`/`si_status`、`si_code=CLD_EXITED`/`CLD_KILLED`），成功回 **0**，`WNOWAIT` 不回收、`WNOHANG` 清零 infop 回 0、无子 `-ECHILD`，复用 `wait4` 记账与「置 WAIT + 重放」阻塞；宿主 **1443 checks / 0 failed**（LA64 布局）；fork 十档 QEMU 全绿（`waitid` 编入 fork=1 档）；号表 **149/327 = 45.57%**；欠账：`waitid` 的宿主运行时断言留 QEMU fork 夹具（fork 档宿主不编），本批只保证 fork=1 编过与 `wait4` 路径不回归 | `kernelsrc/src/arkrtos_linux_abi.c` |
| 号表批 T2 身份/优先级收尾：`getpriority`/`setpriority` + `getresuid`/`getresgid`/`setresuid`/`setresgid` | `getresuid`(148)/`getresgid`(150)：唯一身份是 0，三个出参各写 0、任一 `NULL` 允许、坏指针 `-EFAULT`；`setresuid`(147)/`setresgid`(149)：只接受 0（保持）或 `-1`（不改），设非 0 一律 `-EPERM`；`getpriority`(141)/`setpriority`(140)：只认 `PRIO_PROCESS`（其余 `-EINVAL`），who 非 0/自己 `-ESRCH`，nice 记进 `lx_proc_t` 并钳到 `-20..19`，`getpriority` 按 Linux 编码回 `20-nice`，**只记录不参与调度权重**（如实，不假装改 CPU 份额）；宿主 **1466 checks / 0 failed**（LA64 布局）；`arkrtos_linux_abi` 行覆盖 **97.68%**（基线 97.60）；号表 **155/327 = 47.40%** | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T2e：`flock` / `ppoll` / `ppoll_time64` / `rt_sigsuspend` | `flock`（按**打开文件描述**记账：`dup` 共用一把、先关不放、最后一个关才放；两把 `SH` 兼容；`LOCK_NB` 冲突 `-EAGAIN`；表 6 格满 `-ENOLCK`；管道/控制台 `-EINVAL`）、`ppoll`/`ppoll_time64`（复用 `pselect6` 的登记表与截止时刻，`pollfd` 逐格 8 字节；`POLLHUP`/`POLLERR` 不受 `events` 约束；**临时信号掩码** `lx_ss_arm`/`lx_ss_restore` 六条退出路径全复原）、`rt_sigsuspend`（换掩码→等一个未屏蔽信号→`-EINTR` 前复原旧掩码；无任务身份 `-ENOSYS`）；宿主 **1361 / 0**（LA64）、**1411 / 0**（FORCE64）、**1469 / 0**（filemap）、**1717 / 0**（futex）、**1564 / 0**（select，阻塞/重放/EINTR 全在这档）、**1923 / 0**（socket）、**1478 / 0**（sched）、**1411 / 0**（sigio）、**124 / 0**（ARM 32 位）；行覆盖并集 **97.68%**（基线 97.60%）；号表 **136/327 = 41.59%**；欠账：`flock` 的 `-EINTR` 与记录锁跨槽冲突在宿主原理不可达（留 QEMU fork 档，本批未跑） | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T2d：7 个 time64 / 两个同族入口 | `clock_gettime64`/`clock_nanosleep64`/`utimensat_time64`/`pselect6_time64`/`futex64`（time64 宽度由 `lx_tspec_read`/`lx_ts_write` 的 layout 参数按号铺开，判据是「同一块内存、两个号、两个不同结果」的差分读数）、`execveat`（含 `AT_EMPTY_PATH`）、`copy_file_range`（只读卷 `-EROFS`，`len==0` 回 0，不写回偏移）；宿主 **1319 checks / 0 failed**（LA64 布局）、**1369 / 0**（FORCE64）、**1427 / 0**（filemap）、**1675 / 0**（futex）、**1464 / 0**（select）、**1823 / 0**（socket）、**124 / 0**（ARM 32 位）；行覆盖 **97.62%**（基线 97.60%）；号表 **132/327 = 40.37%** | `kernelsrc/src/arkrtos_linux_abi.c`、`kernelsrc/tests/test_linux_abi_host.c` |
| 号表批 T2c：9 个内务/数据号 | `sync`/`syncfs`/`sync_file_range`/`readahead`/`fadvise64`/`fallocate`/`mincore`/`rt_sigpending`/`renameat2`；判据是「只读卷 + 无 swap + 无 RTC」下的真实答复（fallocate 一律 `-EROFS`、mincore 逐页报在核、rt_sigpending = pending ∩ blocked）；宿主 **1280 checks / 0 failed**（LA64 布局）、**1330 / 0**（FORCE64）、**124 / 0**（ARM 32 位）；行覆盖 **97.66%**（基线 97.60%）；号表 **125/327 = 38.23%** | `kernelsrc/tests/test_linux_abi_host.c`、`tools/coverage_gate.py` |
| 号表批 T2b：5 个命名空间级号 | `getcwd`/`chdir`/`fchdir`/`readlinkat`/`openat2`；引入 per-proc 当前目录与统一相对路径归一（`.`/`..`/越界 `-ENAMETOOLONG`）；`openat` 因此支持相对路径；宿主 **1240 checks / 0 failed**（LA64 布局）、**1290 / 0**（FORCE64）、**124 / 0**（ARM 32 位）；行覆盖 **97.63%**（基线 97.60%）；号表 **116/327 = 35.47%** | 同上 |
| 号表批 T2a：13 个"不碰命名空间"的号 | `fsync`/`fdatasync`/`clock_settime`/`clock_settime64`/`times`/`setpgid`/`getpgid`/`getsid`/`setsid`/`getrusage`/`prctl`/`close_range`/`faccessat2`；宿主 **1168 checks / 0 failed**（LA64 布局）、**1218 / 0**（FORCE64 布局）、**124 / 0**（ARM 32 位布局）；行覆盖 **97.65%**（基线 97.60%）；号表 **111/327 = 33.94%** | 同上 |

## 5. 路线（按批，每批都要有读数）

### T2：文件系统与"程序能 cd / ls / cp"

- `chdir`/`fchdir`/`getcwd`（cwd 三件套，相对路径的根）、`openat2`（含
  `RESOLVE_*` 的"只认合法旗标，其余 `-EINVAL`"）、`faccessat2`、
  `readlinkat`/`symlinkat`/`linkat`/`mknodat`、`fallocate`（最小：`0` 与
  `FALLOC_FL_KEEP_SIZE`）、`fsync`/`fdatasync`（挂到 VFS 的 flush）、
  `copy_file_range`、`close_range`、`execveat`。
- 身份面：`prctl`（只认 `PR_SET_NAME`/`PR_GET_NAME`/`PR_SET_DUMPABLE`，
  其余 `-EINVAL`）、`getrusage`、`times`、`waitid`（复用 `wait4` 的僵尸回收）、
  `setpgid`/`getpgid`/`setsid`/`getsid`（进程组 = 任务槽号，如实记）。
  **（T2 收尾已交：`waitid`）**
  **（T2a 已交：`prctl`/`getrusage`/`times`/`setpgid` 族）**
- 时钟面：`gettimeofday`/`settimeofday`（`settimeofday` 无非特权实现 → `-EPERM`）、
  `clock_settime`（同上）、`timerfd_create`/`timerfd_settime`/`timerfd_gettime`、
  `*_time64` 变体（32 位目标的布局与 T1 的 `rlimit` 同一套做法）。
  **（T2a 已交：`clock_settime`/`clock_settime64`；T2 收尾已交：`gettimeofday`/`settimeofday`）**
- 文件面 T2a 已交：`fsync`/`fdatasync`、`close_range`、`faccessat2`。
- 路径面 T2b 已交：`getcwd`/`chdir`/`fchdir`、`openat2`、`readlinkat`；
  per-proc cwd 与相对路径归一已落在 `lx_path_resolve` 一处。
- T2c 已交：`sync`/`syncfs`/`sync_file_range`、`readahead`/`fadvise64`、`mincore`、
  `rt_sigpending`、`fallocate`（只读卷上一律 `-EROFS`）、`renameat2`（flags 只认 0）。
- T2d 已交：`execveat`、`copy_file_range`、`clock_gettime64`/`clock_nanosleep64`/
  `utimensat_time64`/`pselect6_time64`/`futex64`（time64 宽度按号走，改由
  `lx_tspec_read`/`lx_ts_write` 的 layout 参数统一铺开）。
- T2f 已交（2026-12-11）：号表推到 **327/327 = 100.00%**。真做 22 个号
  （`pwrite64`/`preadv`/`pwritev`/`preadv2`/`pwritev2`、单用户身份族、
  `ioprio_*`、`sethostname`/`setdomainname`、`mknodat`/`symlinkat`/`linkat`），
  其余 153 个号进 `lx_dispatch` 的 errno 表态表（EROFS/EOPNOTSUPP/EPERM/ENOSYS，
  逐条理由见 §3.2）；`tools/ci_gate.py` 覆盖率下限同步上提到 100%。
- T2e 已交：`flock`、`ppoll`、`ppoll_time64`、`rt_sigsuspend`（读数见 §4；`flock` 的 `-EINTR` 与记录锁跨槽冲突留 QEMU fork 档）；
  `symlinkat`/`linkat`/`mknodat` 因 VFS 无对应对象（无 symlink、硬链接、
  设备节点）明确不做，在“明确不支持”表里登记，不假装成功。

**判据**：`linux_abi_coverage.py` 覆盖率 ≥ 45%；`arkrtos_linux_abi` 行覆盖率
不降；QEMU 上跑一个"`cd` + `ls` + `cp`"的夹具。

### T3：事件面与内存高级

- `epoll_create1`/`epoll_ctl`/`epoll_wait`/`epoll_pwait`（就绪语义按现有
  `select` 的轮询登记来实现，不假装有回调）、`eventfd2`、`signalfd4`、
  `inotify_init1`/`inotify_add_watch`/`inotify_rm_watch`。（**2026-12-11 T3 已交**）
- 网络：`sendmsg`/`recvmsg`（含 `MSG_*` 里已有语义的子集）、`socketpair`
  （`AF_UNIX` 环回，**T6/T23 已交**：双向管道对 + 端点语义，边界见 §3.2）、`sendmmsg`/`recvmmsg`。
- 信号：`sigaltstack`、`rt_sigtimedwait`、`rt_sigqueueinfo`。（**2026-12-11 T3 已交**）
- 内存：`mremap`（同窗口内搬移 + `MREMAP_MAYMOVE` 的最小语义）、
  `mlock`/`munlock`/`mlockall`/`munlockall`（本内核全是常驻 → 记"钉住"成功）、
  `mincore`（按窗口内是否映射回答）、`memfd_create`（匿名内存 + fd 的最小档）。（**2026-12-11 T3/T4 已交**）

**判据**：覆盖率 ≥ 60%；`epoll`/`eventfd` 有宿主断言 + QEMU 读数。

### T4：IPC 与多进程面

- `mq_*`（POSIX 消息队列，用内核对象池）、`msg*`/`sem*`/`shm*`（SysV）。
  这一批的前提是"多进程"这件事本身真（现在 `clone` 只有 fork 一档）。

**判据**：覆盖率 ≥ 75%。

### T5：边角与"如实不承诺"

- xattr 12 条：**T4 已交**为进程内对象表（不落盘、进程退出即丢，边界见 §3.2/§4）；
  `cp -a` 的降级行为写进文档。
- 网络补充 **T5 已交**（2026-12-11）：`sendmsg`/`recvmsg`/`sendmmsg`/`recvmmsg`
  五个号真实现（边界见 §3.2）；`socketpair` **T6 已交（管道对）/ T23 已交（端点语义）**（边界见 §3.2）。
- 剩余号做一次"逐条表态"：每条要么实现、要么在
  `docs/Linux可执行文件兼容-系统调用ABI.md` 的"明确不支持"表里出现，
  **不允许存在"没表态"的号**。这一条是"100%"这个词唯一诚实的收尾方式。

### 不做（并且要写明为什么）

`bpf`、`seccomp`、`kexec`、`init_module`/`finit_module`/`delete_module`、
`swapon`/`swapoff`、`mount`/`umount2`/`pivot_root`/`fsopen` 族、
`userfaultfd`、`ptrace`、`process_vm_readv/writev`、
NUMA（`mbind`/`set_mempolicy` 等）、`perf_event_open`、`fanotify`、
`nfsservctl`、`quotactl`、`vhangup`。（`syslog` **T11 已实现**、
`lookup_dcookie`/`adjtimex`/`clock_adjtime(64)` **T16 已实现**，见 §3.2）

理由统一是**缺子系统**而不是"懒得做"：这些号要么要求内核里存在一个对应的
机制（模块加载器、块设备层、调度域），要么要求一个特权/审计模型。给它们
写个返回 0 的壳会让程序**以为成功了然后走错路**，比 `-ENOSYS` 危险得多。

## 6. 仪器（谁产生这些读数）

| 工具 | 作用 |
|------|------|
| `tools/linux_abi_coverage.py` | 号表记分板：`--update` 刷快照、`--check PC` 卡下限、`--all` 打全欠账、`--json` 出机器可读 |
| `tools/data/linux_abi_asm_generic.json` | 号表快照（Linux UAPI，随仓库走，不依赖 `/d/AItools` 路径） |
| `tools/coverage_gate.py` | `arkrtos_linux_abi` 行覆盖率（11 个 `linuxabi*` 宿主档并集），基线只升不降 |
| `tools/linux_abi_gate.py` | 开关/号表/ABI 分界/QEMU 读数（14 check + exit 7） |
| `kernelsrc/tests/test_linux_abi_host.c` | 布局与语义的宿主断言（LA64 64 位布局 + ARM 32 位布局两套） |

## 7. 本文不声称的东西

- 不声称已经 100% 兼容：号表 100%、行覆盖 97.66%；语义欠账（仍回 `-ENOSYS`/`-EPERM`/`-EROFS` 的号）在 §3.2 逐条列着。
- 不声称"号表 100% = 程序 100%"：号是必要条件，语义是另一回事（L4）。
- 不声称服从 LTP 全量：还没有接 LTP，接的时候要另写一个"跑哪一子集、多少
  条通过"的读数，不接受"跑起来了"这种说法。
- 不声称真板已验：所有读数都来自 QEMU/宿主，真板一项未做，见
  `docs/欠账盘点.md`。
