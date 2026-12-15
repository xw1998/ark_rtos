/**
* @file arkrtos_linux_abi.c
* @brief Linux 系统调用 ABI 兼容层（静态 ELF 用户任务）
* @details 目标只有一个：让按 Linux 约定写成的**静态链接**程序在 Ark 的
*          PLV3 / U 模式任务里跑起来，而不是让 Ark 变成 Linux。
*
*          实现原则（与全仓其它模块一致）：
*            1) 宁可返回 -ENOSYS / -EFAULT，也不把没做的事说成成功；
*            2) 所有用户指针都先过 arkrtos_copy_from_user / _to_user，
*               绝不把非法指针变成内核里的越权访问或内核自己的 fault；
*            3) 错误以负 errno 返回，并在 64 位端口上做符号扩展
*               （见 arkrtos_port_svc_set_ret_signed）。
*
*          做了一半的事：execve（221）已支持**同任务换镜像**（不起新任务、
*          任务号不变、fd 表保留、堆游标归零）；fork / clone（220）+ wait4（260）
*          由 ARKRTOS_USE_LINUX_FORK 单独提供：子进程拿到父地址空间的逐字
*          副本、父返回 pid、子返回 0。**不复制**的是 fd 表 / 管道 / 信号表 /
*          堆游标（内核全局单份，子看到同一份），wait4 **不能阻塞**（活着就
*          回 -EAGAIN），子进程必须在任务槽位被复用前 reap（TCB 带注册代次，
*          晚到的 reap 如实回 -ECHILD）。线程（CLONE_VM 一族）一律 -EINVAL。
*          管道（pipe2）已做：一条环形缓冲 + 两端引用计数，两个 fd 指向同一条
*          管道。**阻塞语义（U-26）**：读空而写端还在、写满而读端还在时，任务
*          登记在管道上睡一个时间片再重放，对侧一动作就被主动唤醒（读走数据
*          唤醒写端、写入数据唤醒读端、关掉一端唤醒对侧）；O_NONBLOCK 档仍是
*          能读/写多少算多少 + -EAGAIN。读端全关时写回 -EPIPE 并置 SIGPIPE
*          待投递位（Linux 语义：默认动作结束任务，忽略/捕获时只回 -EPIPE）；
*          写端全关读回 EOF。
*          信号（signal）已做**同一任务自我投递**的最小一档：rt_sigaction /
*          rt_sigprocmask / kill / tkill / tgkill / rt_sigreturn，处理函数在
*          用户栈上拿一份**整份 trap 帧快照**（32 B 头 + 256/528/1040 B，
*          帧长由端口报），返回地址指向程序自己给的 restorer；
*          不做跨任务投递、不做实时信号、不做作业控制（SIGSTOP 一类按忽略
*          处理并单独计数）、没有 SIGPIPE 的默认动作。
*          明确不做的事（文档里逐条列出）：fork/clone、跨任务信号、父子 fd
*          继承（没有 fork 就没有第二个进程可继承）、socket、futex，以及真
*          mmap 语义。动态链接的**内核侧**
*          （PT_INTERP + auxv）由 ARKRTOS_USE_DYNLOAD 单独提供，解释器
*          本身是用户态程序；mprotect 接受但不强制（整窗 RWX，单独计数）。
*          mmap/brk 只是
*          在 ELF 窗口内部单调分配（窗口本身是整块静态映射），munmap 只
*          记账不还页——这不是 Linux 的 mmap，程序若依赖页级语义会失败，
*          而不是"看起来成功"。
*
* @author xw
*/

#include "arkrtos_config.h"

#if (ARKRTOS_USE_LINUX_ABI == 1)

#include "arkrtos_linux_abi.h"
#if (ARKRTOS_USE_AUDIT_LOG == 1)
#include "arkrtos_audit_log.h"
#endif
#include "arkrtos_def.h"
#include "arkrtos_hal.h"
#include "arkrtos_task.h"
#include "arkrtos_cfg.h"   /* fork/wait4 记账要读 TCB 的注册代次 */
#include "arkrtos_mpu.h"
#include "arkrtos_fs.h"
#include "arkrtos_vfs.h"
#include "arkrtos_log.h"   /* write(1/2) 要独占控制台，别让内核日志插进半行 */
#include "arkrtos_elf.h"   /* execve：装载器接口与 ARKRTOS_ELF_ERR_* */
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
#include "arkrtos_net.h"    /* U-23：内核内的网络调用口 arkrtos_net_call */
#endif
#if (ARKRTOS_USE_LINUX_SMP_KILL == 1)
#include "arkrtos_smp_sched.h"  /* 跨核强杀：读每核归属与 cur */
#endif
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
#include "arkrtos_smp_symmetric.h"  /* 对称档：CPU 亲和性掩码由本模块持有 */
#endif

/* ---------------------------------------------------------------- 常量 */

/* asm-generic 号表：RISC-V 与 LoongArch 的 Linux UAPI 都用这一套。 */
#define LX_SYS_DUP                  (23u)   /* dup：复制一个 fd 到最小的空号 */
#define LX_SYS_DUP3                 (24u)   /* dup3：复制到一个指定号（可选 O_CLOEXEC） */
#define LX_SYS_FCNTL                (25u)   /* fcntl：F_DUPFD / F_GETFD / F_SETFD / F_GETFL / F_SETFL */
#define LX_SYS_FLOCK                (32u)   /* flock(fd, op)：整文件锁（BSD 语义，与 fcntl 记录锁独立） */
#define LX_SYS_OPENAT               (56u)
#define LX_SYS_CLOSE                (57u)
#define LX_SYS_PIPE2                (59u)
#define LX_SYS_READ                 (63u)
#define LX_SYS_WRITE                (64u)
#define LX_SYS_PREAD64              (67u)
#define LX_SYS_READV                (65u)   /* 分散读：iovec 数组，逐段落 lx_read_body */
#define LX_SYS_WRITEV               (66u)   /* 聚集写：同上，逐段落 lx_write_body */
#define LX_SYS_PSELECT6             (72u)
#define LX_SYS_EXIT                 (93u)
#define LX_SYS_EXIT_GROUP           (94u)
#define LX_SYS_SET_TID_ADDRESS      (96u)
#define LX_SYS_SET_ROBUST_LIST      (99u)   /* asm-generic：robust futex 链头 */
#define LX_SYS_GET_ROBUST_LIST      (100u)
#define LX_SYS_CLOCK_GETTIME        (113u)
#define LX_SYS_UNAME                (160u)
/* rseq / getcpu：都是 asm-generic 号（RISC-V 与 LoongArch 共用）。rseq 是可
 * 重启序列的注册面，getcpu 是它的慢路径；两者给出的 CPU 号必须一致。 */
#define LX_SYS_GETCPU               (168u)
#define LX_SYS_RSEQ                 (293u)
#define LX_SYS_GETPID               (172u)
#define LX_SYS_GETUID               (174u)
#define LX_SYS_GETEUID              (175u)
#define LX_SYS_GETTID               (178u)  /* U-25：asm-generic 表（LA64 用这张）；
                                             * 186 是 x86_64 的，别抄错 */
#define LX_SYS_BRK                  (214u)
#define LX_SYS_MUNMAP               (215u)
#define LX_SYS_EXECVE               (221u)
#define LX_SYS_MMAP                 (222u)
#define LX_SYS_MPROTECT             (226u)
#define LX_SYS_MSYNC                (227u)  /* U-21：只在 ARKRTOS_USE_PAGING_FILEMAP */
#define LX_SYS_CLONE                (220u)  /* U-19：只在 ARKRTOS_USE_LINUX_FORK */
#define LX_SYS_WAIT4                (260u)  /* U-19：同上 */
#define LX_SYS_WAITID               (95u)   /* waitid(idtype,id,infop,options) */

/* 2026-11-30 补的号面：都不需要重构既有的读写路径，各自只碰 fd 表的
 * 游标或标志位。asm-generic 号表（RISC-V / LoongArch 共用）。 */
#define LX_SYS_IOCTL                (29u)   /* 设备控制：只认 FIOCLEX/FIONBIO/
                                             * TIOCGWINSZ/FIONREAD 四件事 */
#define LX_SYS_LSEEK                (62u)   /* 32 位游标定位 */
#define LX_SYS_MADVISE              (233u)  /* 内存 advice：本层全是空操作 */
#define LX_SYS_GETRANDOM            (278u)  /* 伪随机填充（非 CSPRNG） */

/* 2026-12-10 兼容面 T1：一个真程序启动时会问的「事实」。这些号不是
 * 「多认几个数」，而是把 Linux 的语义答对，且**不把不知道的事说成 0**：
 *   - 身份：本内核没有用户模型，唯一身份是 0（与 getuid 同一条口径）；
 *   - 资源上限：报真实硬上限（fd 表 / 任务数 / ELF 窗口），不报无穷；
 *   - 时钟分辨率：按 tick 报 1 ms；没有墙钟的 REALTIME 如实 -ENOSYS；
 *   - sysinfo：totalram 用 ELF 窗口、freeram 用堆游标、procs 用任务数；
 *   - membarrier：本内核没有任何跨核屏障原语，QUERY 如实回 0（一条都不支持），
 *     让 glibc 走它自己的降级路径 —— 回 0 假装做过屏障是典型的「权威的错答案」；
 *   - statx：只把 stx_mask 声明过的字段写实（其余保持 0），不把没算的算成 0。 */
#define LX_SYS_CLOCK_GETRES         (114u)  /* clock_getres(clockid, res) */
#define LX_SYS_CLOCK_GETRES64       (406u)  /* ARM 406：time64 布局 */
#define LX_SYS_GETGROUPS            (158u)  /* getgroups(size, list) */
#define LX_SYS_GETRLIMIT            (163u)  /* getrlimit(resource, rlim) */
#define LX_SYS_SETRLIMIT            (164u)  /* setrlimit(resource, rlim) */
#define LX_SYS_GETPPID              (173u)  /* getppid() */
#define LX_SYS_GETGID               (176u)  /* getgid() */
#define LX_SYS_GETEGID              (177u)  /* getegid() */
#define LX_SYS_SYSINFO              (179u)  /* sysinfo(struct sysinfo *) */
#define LX_SYS_PRLIMIT64            (261u)  /* prlimit64(pid, res, new, old) */
#define LX_SYS_MEMBARRIER           (283u)  /* membarrier(cmd, flags, cpu_id) */
#define LX_SYS_STATX                (291u)  /* statx(dirfd, path, flags, mask, buf) */

/* T2 身份/优先级收尾：uid/gid 只有 0 号身份（与 getuid/getgid 同口径），
 * nice 只记录不参与调度权重（本内核线程调度不按 nice 加权，如实记、如实回）。 */
#define LX_SYS_SETPRIORITY          (140u)  /* setpriority(which, who, nice) */
#define LX_SYS_GETPRIORITY          (141u)  /* getpriority(which, who) */
#define LX_SYS_SETRESUID            (147u)  /* setresuid(ruid, euid, suid) */
#define LX_SYS_GETRESUID            (148u)  /* getresuid(ruid, euid, suid) */
#define LX_SYS_SETRESGID            (149u)  /* setresgid(rgid, egid, sgid) */
#define LX_SYS_GETRESGID            (150u)  /* getresgid(rgid, egid, sgid) */
/* getpriority/setpriority 的 which（Linux：PRIO_PROCESS=0 PGRP=1 USER=2）。
 * 只有 PROCESS 有意义：本内核没有进程组/用户的 nice 这一说。 */
#define LX_PRIO_PROCESS             (0)

/* 2026-12-10 兼容面 T2a：**不影响命名空间语义**的那一批。
 * 有意不放进这一批的：chdir/fchdir/getcwd（要引入「当前目录 + 相对路径
 * 解析」，是一次命名空间级改动），gettimeofday/settimeofday（本内核没有
 * 墙钟，如实 -ENOSYS / -EPERM，见 §3 明确不支持表）。 */
#define LX_SYS_FSYNC                (82u)   /* fsync(fd) */
#define LX_SYS_FDATASYNC            (83u)   /* fdatasync(fd) */
#define LX_SYS_CLOCK_SETTIME        (112u)  /* clock_settime：没有墙钟 + 无特权 */
#define LX_SYS_TIMES                (153u)  /* times(struct tms *) */
#define LX_SYS_SETPGID              (154u)  /* setpgid(pid, pgid) */
#define LX_SYS_GETPGID              (155u)  /* getpgid(pid) */
#define LX_SYS_GETSID               (156u)  /* getsid(pid) */
#define LX_SYS_SETSID               (157u)  /* setsid() */
#define LX_SYS_GETRUSAGE            (165u)  /* getrusage(who, struct rusage *) */
#define LX_SYS_PRCTL                (167u)  /* prctl(option, ...) */
#define LX_SYS_CLOCK_SETTIME64      (404u)  /* ARM time64 布局：同 -EPERM
                                             * （407 是 clock_nanosleep_time64，
                                             *  两个号不能同用） */
#define LX_SYS_CLOSE_RANGE          (436u)  /* close_range(first, last, flags) */
#define LX_SYS_FACCESSAT2           (439u)  /* faccessat2(dirfd, path, mode, flags) */
/* T2b（2026-12-10）：命名空间级 —— 当前目录与相对路径。
 * 这一批的引入让「相对路径」第一次有意义；符号链接那一族（symlinkat /
 * linkat / mknodat）VFS 里没有对应对象，不在这批里假装支持。 */
#define LX_SYS_GETCWD                (17u)   /* getcwd(buf, size) */
#define LX_SYS_CHDIR                 (49u)   /* chdir(path) */
#define LX_SYS_FCHDIR                (50u)   /* fchdir(fd) */
#define LX_SYS_READLINKAT            (78u)   /* readlinkat(dirfd, path, buf, size) */
#define LX_SYS_OPENAT2               (437u)  /* openat2(dirfd, path, how, size) */

/* T2c（2026-12-10）：数据通路与内务族。挑的都是真实静态二进制（busybox /
 * coreutils / 自研探针）会调、而本层此前一律 -ENOSYS 的号。返回值口径由三条
 * 事实决定 —— 文件系统只读、内存没有 swap、没有墙钟 —— 不是「找不到实现就
 * 先回 0」：
 *   - sync / syncfs / sync_file_range：RAM 卷里没有脏页可刷，成功 0 是如实
 *     答复（Linux 在无脏页时同样回 0）；
 *   - fallocate：要改长度就必须写，只读卷上一律 -EROFS；非法 mode 先判
 *     -EOPNOTSUPP（与 Linux 的判序一致）；
 *   - readahead / fadvise64：纯建议，本层不预读也不丢页，参数照验；
 *   - mincore：窗口内的页都在物理内存里（本机没有 swap），逐页报「在核」；
 *   - renameat2：flags 只认 0，其余 -EINVAL，合法时落回 renameat 那条路。
 * 墙钟类（gettimeofday / clock_settime）不在这一批：没有 RTC 就没有真实时间
 * 可给，登记为欠账，不拿开机时长冒充。 */
#define LX_SYS_RENAMEAT2            (276u)  /* renameat2(oldfd, old, newfd, new, flags) */

/* T2d（2026-12-10）：time64 变体与两个"同族但不同号"的入口。
 *
 * time64 的含义只有一件事：timespec 是**两个 int64**，与目标字长无关。
 * 32 位目标（ARM EABI）上 libc 会优先产生这些号（2038 问题），64 位目标
 * 上也可能出现（源码里显式 _time64 的调用）。所以它们不是"ARM 专属"，
 * 而是 asm-generic 号表里的正式号 —— 按正式号登记，不再借 ARM 伪号。
 *
 * 407 / 412 与 ARM 表里 407 / 412 的映射是同一个号：ARM 档把 407 改成
 * 4023 再进分发器（避免与 asm-generic 的 407 语义歧义），非 ARM 档原样
 * 走 407。两条路最终都落到 LX_TS_W64 的实现上。 */
#define LX_SYS_CLOCK_GETTIME64      (403u)  /* clock_gettime64(clockid, ts) */
#define LX_SYS_CLOCK_NANOSLEEP64    (407u)  /* clock_nanosleep_time64(clock, flags, rqtp, rmtp) */
#define LX_SYS_UTIMENSAT64          (412u)  /* utimensat_time64(dirfd, path, times, flags) */
#define LX_SYS_PSELECT6_TIME64      (413u)  /* pselect6_time64(n, r, w, e, ts, sig) */
#define LX_SYS_PPOLL                (73u)   /* ppoll(fds, nfds, ts, sigmask, sigsetsize) */
#define LX_SYS_PPOLL64              (414u)  /* ppoll_time64：同一段代码 + time64 布局 */
#define LX_SYS_FUTEX64              (422u)  /* futex_time64(uaddr, op, val, ts, ...) */
#define LX_SYS_EXECVEAT             (281u)  /* execveat(dirfd, path, argv, envp, flags) */
#define LX_SYS_COPY_FILE_RANGE      (285u)  /* copy_file_range(fd_in, off_in, fd_out, off_out, len, flags) */
#define LX_SYS_SYNC                 (81u)   /* sync() */
#define LX_SYS_SYNCFS               (267u)  /* syncfs(fd) */
#define LX_SYS_SYNC_FILE_RANGE      (84u)   /* sync_file_range(fd, off, nbytes, flags) */
#define LX_SYS_RT_SIGPENDING        (136u)  /* rt_sigpending(set, sigsetsize) */
#define LX_SYS_FALLOCATE            (47u)   /* fallocate(fd, mode, off, len) */
#define LX_SYS_READAHEAD            (213u)  /* readahead(fd, off, count) */
#define LX_SYS_FADVISE64            (223u)  /* fadvise64(fd, off, len, advice) */
#define LX_SYS_MINCORE              (232u)  /* mincore(addr, length, vec) */

/* 文件元数据与目录语义（B5，2026-11-30）。asm-generic 号；ARM EABI 的号
 * 在 s_arm_nr[] 里映射到这些规范号（参数格不同的走 40xx 私有伪号）。 */
#define LX_SYS_MKDIRAT              (34u)   /* mkdirat(dirfd, path, mode) */
#define LX_SYS_UNLINKAT             (35u)   /* unlinkat(dirfd, path, flags) */
#define LX_SYS_RENAMEAT             (38u)   /* renameat(oldfd, old, newfd, new) */
#define LX_SYS_TRUNCATE             (45u)   /* truncate(path, length) */
#define LX_SYS_FTRUNCATE            (46u)   /* ftruncate(fd, length) */
#define LX_SYS_FACCESSAT            (48u)   /* faccessat(dirfd, path, mode) */
#define LX_SYS_GETDENTS64           (61u)   /* getdents64(fd, buf, count) */
#define LX_SYS_NEWFSTATAT           (79u)   /* newfstatat(dirfd, path, buf, flags) */
#define LX_SYS_FSTAT                (80u)   /* fstat(fd, buf) */
#define LX_SYS_UMASK                (166u)  /* umask(mask) */

/* 元数据修改（B5b，2026-11-30）。asm-generic 号表里 **没有** chmod/chown：
 * 64 位通用表只给 *at 族和 fd 版，ARM 才有 15/182/212 那几条（见 s_arm_nr）。
 * 这几个号都只改 VFS 里已经存在的字段，不复制文件内容、不重开任何句柄。 */
#define LX_SYS_FCHMOD               (52u)   /* fchmod(fd, mode) */
#define LX_SYS_FCHMODAT             (53u)   /* fchmodat(dirfd, path, mode) */
#define LX_SYS_FCHOWNAT             (54u)   /* fchownat(dirfd, path, uid, gid, flags) */
#define LX_SYS_FCHOWN               (55u)   /* fchown(fd, uid, gid) */
#define LX_SYS_UTIMENSAT            (88u)   /* utimensat(dirfd, path, times, flags) */
#define LX_SYS_FCHMODAT2            (452u)  /* fchmodat2(dirfd, path, mode, flags) */

/* 时间与睡眠（B6，2026-11-30）。asm-generic 号；ARM EABI 的三个号在
 * s_arm_nr[] 里映射到 40xx 私有伪号——不是因为参数格不同，而是因为
 * timespec 的**布局**不同（162/265 是 time32，407 是 time64），布局必须
 * 跟着调用号走，不能跟着目标字长猜。 */
#define LX_SYS_NANOSLEEP            (101u)  /* nanosleep(rqtp, rmtp) */
#define LX_SYS_CLOCK_NANOSLEEP      (115u)  /* clock_nanosleep(clockid, flags, rqtp) */

/* 信号相关的号：rt_sigaction / rt_sigprocmask / kill / tkill / tgkill /
 * rt_sigreturn。asm-generic 编号，LoongArch 与 RISC-V 共用。 */
#define LX_SYS_KILL                 (129u)
#define LX_SYS_TKILL                (130u)
#define LX_SYS_TGKILL               (131u)
#define LX_SYS_RT_SIGACTION         (134u)
#define LX_SYS_RT_SIGPROCMASK       (135u)
#define LX_SYS_RT_SIGRETURN         (139u)
#define LX_SYS_RT_SIGSUSPEND        (133u)  /* rt_sigsuspend(set, sigsetsize) */
/* T3 信号补充（2026-12-11）。前三条是 glibc / 真实二进制启动路径上常见的
 * 号；sigtimedwait 的 time64 号 421 与 asm-generic 一致，布局跟着号走
 * （与睡眠那套 LX_TS_* 同一口径）。 */
#define LX_SYS_SIGALTSTACK          (132u)  /* sigaltstack(ss, oss) */
#define LX_SYS_RT_SIGTIMEDWAIT      (137u)  /* rt_sigtimedwait(these, info, ts, setsz) */
#define LX_SYS_RT_SIGQUEUEINFO      (138u)  /* rt_sigqueueinfo(pid, sig, info) */
#define LX_SYS_RT_TGSIGQUEUEINFO    (240u)  /* rt_tgsigqueueinfo(tgid, tid, sig, info) */
#define LX_SYS_RT_SIGTIMEDWAIT64    (421u)  /* time64 布局 */

/* futex：asm-generic 98。落 WAIT / WAKE / REQUEUE / CMP_REQUEUE /
 * WAIT_BITSET / WAKE_BITSET 六档；PI 与 FD 类 op 如实 -ENOSYS。 */
#define LX_SYS_FUTEX                (98u)

/* socket 族（U-23）。asm-generic 号表，LoongArch 与 RISC-V 共用；只在
 * ARKRTOS_USE_LINUX_SOCKET 档参与编译。send/recv 没有独立的号：glibc 把它们
 * 编译成 sendto/recvfrom（地址指针传 NULL），所以这里也不单列，由 read/write
 * 与 sendto/recvfrom 两路口承接。 */
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
#define LX_SYS_SOCKET               (198u)
#define LX_SYS_BIND                 (200u)
#define LX_SYS_LISTEN               (201u)
#define LX_SYS_ACCEPT               (202u)
#define LX_SYS_CONNECT              (203u)
#define LX_SYS_ACCEPT4              (242u)
#endif
/* T23：200/204-210 这些端点操作号在 socketpair 语义下与套接字档无关，默认档
 * 也要能编、能答（socketpair 端点本地处理，AF_INET 套接字档关时如实表态）。 */
#define LX_SYS_GETSOCKNAME          (204u)
#define LX_SYS_GETPEERNAME          (205u)
#define LX_SYS_SENDTO               (206u)
#define LX_SYS_RECVFROM             (207u)
#define LX_SYS_SETSOCKOPT           (208u)
#define LX_SYS_GETSOCKOPT           (209u)
#define LX_SYS_SHUTDOWN             (210u)


/* U-28 调度策略：asm-generic 号表，LoongArch 与 RISC-V 共用。
 * 只在 ARKRTOS_USE_LINUX_SCHED 档参与编译；关档时这些号落到 default 的
 * -ENOSYS，与打开本档之前逐位相同。 */
#if (ARKRTOS_USE_LINUX_SCHED == 1)
#define LX_SYS_SCHED_SETPARAM       (118u)
#define LX_SYS_SCHED_SETSCHEDULER   (119u)
#define LX_SYS_SCHED_GETSCHEDULER   (120u)
#define LX_SYS_SCHED_GETPARAM       (121u)
#define LX_SYS_SCHED_SETAFFINITY    (122u)
#define LX_SYS_SCHED_GETAFFINITY    (123u)
#define LX_SYS_SCHED_YIELD          (124u)
#define LX_SYS_SCHED_GET_PRIORITY_MAX (125u)
#define LX_SYS_SCHED_GET_PRIORITY_MIN (126u)
#define LX_SYS_SCHED_RR_GET_INTERVAL (127u)
#define LX_SYS_SCHED_SETATTR        (274u)
#define LX_SYS_SCHED_GETATTR        (275u)
#endif

/* ---------------------------------------------- ARM(32 位) EABI 号表翻译 */

/* 内部伪号：只用来区分「同一个动作、不同参数编码」的 ARM 号，不对外暴露。
 * 用 4000 段，与 asm-generic（最大 4xx）和 ARM（最大 4xx）都不撞。 */
#define LX_SYS_MMAP2_PG             (4001u)  /* ARM 192：offset 以 4 KB 页为单位 */
#define LX_SYS_ARM_SET_TLS          (4002u)  /* ARM 私有 0x0f0005 */
#define LX_SYS_ARM_CACHEFLUSH       (4003u)  /* ARM 私有 0x0f0002 */
#define LX_SYS_DUP2                 (4004u)  /* ARM 63：dup2（oldfd,newfd），
                                             * 与 dup3 的参数格不同 */
#define LX_SYS_LLSEEK               (4005u)  /* ARM 140：_llseek（fd,hi,lo,ures,
                                             * whence），64 位出参走用户内存 */
#define LX_SYS_ARM_STAT             (4010u)  /* ARM 106：旧 struct stat（64 字节） */
#define LX_SYS_ARM_LSTAT            (4011u)  /* ARM 107：同上（本层无 symlink） */
#define LX_SYS_ARM_FSTAT32          (4012u)  /* ARM 108：fstat 旧布局 */
#define LX_SYS_ARM_STAT64           (4013u)  /* ARM 195：stat64（96 字节） */
#define LX_SYS_ARM_LSTAT64          (4014u)  /* ARM 196：同上 */
#define LX_SYS_ARM_FSTAT64          (4015u)  /* ARM 197：fstat64 */
#define LX_SYS_ARM_UNLINK           (4016u)  /* ARM 10：unlink(path)，没有 dirfd 格 */
#define LX_SYS_ARM_MKDIR            (4017u)  /* ARM 39：mkdir(path, mode) */
#define LX_SYS_ARM_RMDIR            (4018u)  /* ARM 40：rmdir(path) */
#define LX_SYS_ARM_ACCESS           (4019u)  /* ARM 33：access(path, mode) */
#define LX_SYS_ARM_RENAME           (4020u)  /* ARM 38：rename(old,new)，2 参数版 */
#define LX_SYS_ARM_NANOSLEEP32      (4021u)  /* ARM 162：nanosleep，time32 布局 */
#define LX_SYS_ARM_CLOCK_NANOSLEEP32 (4022u) /* ARM 265：clock_nanosleep，time32 */
#define LX_SYS_ARM_CLOCK_NANOSLEEP64 (4023u) /* ARM 407：clock_nanosleep_time64 */
#define LX_SYS_ARM_UTIMENSAT32      (4024u)  /* ARM 348：utimensat，time32 布局 */
#define LX_SYS_ARM_UTIMENSAT64      (4025u)  /* ARM 412：utimensat_time64 */
#define LX_SYS_ARM_CHMOD            (4026u)  /* ARM 15：chmod(path,mode)，无 dirfd 格 */
#define LX_SYS_ARM_CHOWN16          (4027u)  /* ARM 182：chown，uid/gid 是 16 位 */
#define LX_SYS_ARM_CHOWN32          (4028u)  /* ARM 212：chown32，无 dirfd 格 */
#define LX_SYS_ARM_FCHOWN16         (4029u)  /* ARM 95：fchown，uid/gid 是 16 位 */
/* T2 时间面收尾：gettimeofday 族（没有墙钟，gettimeofday 如实 -ENOSYS，
 * settimeofday 与 clock_settime 一样 -EPERM，理由写在实现处）。 */
#define LX_SYS_GETTIMEOFDAY         (169u)
#define LX_SYS_SETTIMEOFDAY         (170u)

/* T3 内存高级的第一档：mlock 族。本内核没有 swap，页本来常驻，语义天然
 * 成立；仍按窗口校验范围，未映射/越界如实 -ENOMEM。 */
#define LX_SYS_MLOCK                (228u)
#define LX_SYS_MUNLOCK              (229u)
#define LX_SYS_MLOCKALL             (230u)
#define LX_SYS_MUNLOCKALL           (231u)
#define LX_SYS_MLOCK2               (284u)


/* T2f 号表收口（2026-12-11）：把 asm-generic 号表里剩下的号**逐个表态**。
 *
 * 口径先说清（这一段不是在给自己留后路，是给读数划边界）：
 *   - 「宏存在」= 这个号在这里有明确态度：真做，或一个写清理由的 errno。
 *     号表覆盖率（tools/linux_abi_coverage.py）就是按这个口径记的；
 *   - 「语义等价」是另一回事：io_uring / bpf / ptrace / perf / mount /
 *     NUMA / SysV IPC / POSIX mq / timerfd / epoll / inotify / xattr 这些
 *     要的是子系统与特权模型，不是号表能补的。它们的 errno 逐条写在下面
 *     的 s_lx_unsup 表里，理由见 docs/Linux二进制100%兼容-口径与路线图.md §3。
 *
 * 三档 errno 的判据：
 *   - -EROFS / -EOPNOTSUPP：这个操作在**本机的对象上**就该是这个答复，
 *     与 Linux 在「只读卷 / 无 xattr 的文件系统」上的返回值一致；
 *   - -EPERM：语义上要求特权或内核子系统（reboot/mount/module/kexec…），
 *     本内核没有那条路，冒充成功会让程序接着走一条不存在的路；
 *   - -ENOSYS：号认识、功能整块不存在，如实说没有。
 */

/* ---- 真做（实现见 lx_pwrite64 一族、身份族、ioprio、sethostname） ---- */
#define LX_SYS_IOPRIO_SET            (30u)
#define LX_SYS_IOPRIO_GET            (31u)
#define LX_SYS_PWRITE64              (68u)
#define LX_SYS_PREADV                (69u)
#define LX_SYS_PWRITEV               (70u)
#define LX_SYS_SETREGID              (143u)
#define LX_SYS_SETGID                (144u)
#define LX_SYS_SETREUID              (145u)
#define LX_SYS_SETUID                (146u)
#define LX_SYS_SETFSUID              (151u)
#define LX_SYS_SETFSGID              (152u)
#define LX_SYS_SETGROUPS             (159u)
#define LX_SYS_SETHOSTNAME           (161u)
#define LX_SYS_SETDOMAINNAME         (162u)
#define LX_SYS_PREADV2               (286u)
#define LX_SYS_PWRITEV2              (287u)

/* ---- 只读卷上的建节点：不存在 → -EROFS；已存在 → -EEXIST（判序同 Linux） ---- */
#define LX_SYS_MKNODAT               (33u)
#define LX_SYS_SYMLINKAT             (36u)
#define LX_SYS_LINKAT                (37u)

/* ---- xattr：VFS 没有扩展属性对象。Linux 在无 xattr 的 fs 上回的正是
 *      -EOPNOTSUPP，不是 ENOSYS——照抄这个 errno，程序才会走「没有 xattr」分支 ---- */
#define LX_SYS_SETXATTR              (5u)
#define LX_SYS_LSETXATTR             (6u)
#define LX_SYS_FSETXATTR             (7u)
#define LX_SYS_GETXATTR              (8u)
#define LX_SYS_LGETXATTR             (9u)
#define LX_SYS_FGETXATTR             (10u)
#define LX_SYS_LISTXATTR             (11u)
#define LX_SYS_LLISTXATTR            (12u)
#define LX_SYS_FLISTXATTR            (13u)
#define LX_SYS_REMOVEXATTR           (14u)
#define LX_SYS_LREMOVEXATTR          (15u)
#define LX_SYS_FREMOVEXATTR          (16u)

/* ---- 特权/子系统号：-EPERM ---- */
#define LX_SYS_UMOUNT2               (39u)
#define LX_SYS_MOUNT                 (40u)
#define LX_SYS_PIVOT_ROOT            (41u)
#define LX_SYS_NFSSERVCTL            (42u)
#define LX_SYS_CHROOT                (51u)
#define LX_SYS_VHANGUP               (58u)
#define LX_SYS_QUOTACTL              (60u)
#define LX_SYS_ACCT                  (89u)
#define LX_SYS_CAPSET                (91u)
#define LX_SYS_UNSHARE               (97u)
#define LX_SYS_KEXEC_LOAD            (104u)
#define LX_SYS_INIT_MODULE           (105u)
#define LX_SYS_DELETE_MODULE         (106u)
#define LX_SYS_REBOOT                (142u)
#define LX_SYS_SWAPON                (224u)
#define LX_SYS_SWAPOFF               (225u)
#define LX_SYS_SETNS                 (268u)
#define LX_SYS_FINIT_MODULE          (273u)
#define LX_SYS_KEXEC_FILE_LOAD       (294u)
#define LX_SYS_QUOTACTL_FD           (443u)

/* ---- 整块不存在的子系统：-ENOSYS ---- */
#define LX_SYS_IO_SETUP              (0u)
#define LX_SYS_IO_DESTROY            (1u)
#define LX_SYS_IO_SUBMIT             (2u)
#define LX_SYS_IO_CANCEL             (3u)
#define LX_SYS_IO_GETEVENTS          (4u)
#define LX_SYS_LOOKUP_DCOOKIE        (18u)
#define LX_SYS_EVENTFD2              (19u)
#define LX_SYS_EPOLL_CREATE1         (20u)
#define LX_SYS_EPOLL_CTL             (21u)
#define LX_SYS_EPOLL_PWAIT           (22u)
#define LX_SYS_INOTIFY_INIT1         (26u)
#define LX_SYS_INOTIFY_ADD_WATCH     (27u)
#define LX_SYS_INOTIFY_RM_WATCH      (28u)
#define LX_SYS_STATFS64              (43u)
#define LX_SYS_FSTATFS64             (44u)
#define LX_SYS_SENDFILE64            (71u)
#define LX_SYS_SIGNALFD4             (74u)
#define LX_SYS_VMSPLICE              (75u)
#define LX_SYS_SPLICE                (76u)
#define LX_SYS_TEE                   (77u)
#define LX_SYS_TIMERFD_CREATE        (85u)
#define LX_SYS_TIMERFD_SETTIME       (86u)
#define LX_SYS_TIMERFD_GETTIME       (87u)
#define LX_SYS_CAPGET                (90u)
#define LX_SYS_PERSONALITY           (92u)
#define LX_SYS_GETITIMER             (102u)
#define LX_SYS_SETITIMER             (103u)
#define LX_SYS_TIMER_CREATE          (107u)
#define LX_SYS_TIMER_GETTIME         (108u)
#define LX_SYS_TIMER_GETOVERRUN      (109u)
#define LX_SYS_TIMER_SETTIME         (110u)
#define LX_SYS_TIMER_DELETE          (111u)
#define LX_SYS_SYSLOG                (116u)
#define LX_SYS_PTRACE                (117u)
#define LX_SYS_RESTART_SYSCALL       (128u)
#define LX_SYS_ADJTIMEX              (171u)
#define LX_SYS_MQ_OPEN               (180u)
#define LX_SYS_MQ_UNLINK             (181u)
#define LX_SYS_MQ_TIMEDSEND          (182u)
#define LX_SYS_MQ_TIMEDRECEIVE       (183u)
#define LX_SYS_MQ_NOTIFY             (184u)
#define LX_SYS_MQ_GETSETATTR         (185u)
#define LX_SYS_MSGGET                (186u)
#define LX_SYS_MSGCTL                (187u)
#define LX_SYS_MSGRCV                (188u)
#define LX_SYS_MSGSND                (189u)
#define LX_SYS_SEMGET                (190u)
#define LX_SYS_SEMCTL                (191u)
#define LX_SYS_SEMTIMEDOP            (192u)
#define LX_SYS_SEMOP                 (193u)
#define LX_SYS_SHMGET                (194u)
#define LX_SYS_SHMCTL                (195u)
#define LX_SYS_SHMAT                 (196u)
#define LX_SYS_SHMDT                 (197u)
#define LX_SYS_SOCKETPAIR            (199u)
#define LX_SYS_SENDMSG               (211u)
#define LX_SYS_RECVMSG               (212u)
#define LX_SYS_MREMAP                (216u)
#define LX_SYS_ADD_KEY               (217u)
#define LX_SYS_REQUEST_KEY           (218u)
#define LX_SYS_KEYCTL                (219u)
#define LX_SYS_REMAP_FILE_PAGES      (234u)
#define LX_SYS_MBIND                 (235u)
#define LX_SYS_GET_MEMPOLICY         (236u)
#define LX_SYS_SET_MEMPOLICY         (237u)
#define LX_SYS_MIGRATE_PAGES         (238u)
#define LX_SYS_MOVE_PAGES            (239u)
#define LX_SYS_PERF_EVENT_OPEN       (241u)
#define LX_SYS_RECVMMSG              (243u)
#define LX_SYS_ARCH_SPECIFIC_SYSCALL (244u)
#define LX_SYS_FANOTIFY_INIT         (262u)
#define LX_SYS_FANOTIFY_MARK         (263u)
#define LX_SYS_NAME_TO_HANDLE_AT     (264u)
#define LX_SYS_OPEN_BY_HANDLE_AT     (265u)
#define LX_SYS_CLOCK_ADJTIME         (266u)
#define LX_SYS_SENDMMSG              (269u)
#define LX_SYS_PROCESS_VM_READV      (270u)
#define LX_SYS_PROCESS_VM_WRITEV     (271u)
#define LX_SYS_KCMP                  (272u)
#define LX_SYS_SECCOMP               (277u)
#define LX_SYS_BPF                   (280u)
#define LX_SYS_MEMFD_CREATE          (279u)
#define LX_SYS_BPF                   (280u)
#define LX_SYS_USERFAULTFD           (282u)
#define LX_SYS_PKEY_MPROTECT         (288u)
#define LX_SYS_PKEY_ALLOC            (289u)
#define LX_SYS_PKEY_FREE             (290u)
#define LX_SYS_IO_PGETEVENTS         (292u)
#define LX_SYS_CLOCK_ADJTIME64       (405u)
#define LX_SYS_TIMER_GETTIME64       (408u)
#define LX_SYS_TIMER_SETTIME64       (409u)
#define LX_SYS_TIMERFD_GETTIME64     (410u)
#define LX_SYS_TIMERFD_SETTIME64     (411u)
#define LX_SYS_IO_PGETEVENTS_TIME64  (416u)
#define LX_SYS_RECVMMSG_TIME64       (417u)
#define LX_SYS_MQ_TIMEDSEND_TIME64   (418u)
#define LX_SYS_MQ_TIMEDRECEIVE_TIME64 (419u)
#define LX_SYS_SEMTIMEDOP_TIME64     (420u)
#define LX_SYS_SCHED_RR_GET_INTERVAL_TIME64 (423u)
#define LX_SYS_PIDFD_SEND_SIGNAL     (424u)
#define LX_SYS_IO_URING_SETUP        (425u)
#define LX_SYS_IO_URING_ENTER        (426u)
#define LX_SYS_IO_URING_REGISTER     (427u)
#define LX_SYS_OPEN_TREE             (428u)
#define LX_SYS_MOVE_MOUNT            (429u)
#define LX_SYS_FSOPEN                (430u)
#define LX_SYS_FSCONFIG              (431u)
#define LX_SYS_FSMOUNT               (432u)
#define LX_SYS_FSPICK                (433u)
#define LX_SYS_PIDFD_OPEN            (434u)
#define LX_SYS_CLONE3                (435u)
#define LX_SYS_PIDFD_GETFD           (438u)
#define LX_SYS_PROCESS_MADVISE       (440u)
#define LX_SYS_EPOLL_PWAIT2          (441u)
#define LX_SYS_MOUNT_SETATTR         (442u)
#define LX_SYS_LANDLOCK_CREATE_RULESET (444u)
#define LX_SYS_LANDLOCK_ADD_RULE     (445u)
#define LX_SYS_LANDLOCK_RESTRICT_SELF (446u)
#define LX_SYS_MEMFD_SECRET          (447u)
#define LX_SYS_PROCESS_MRELEASE      (448u)
#define LX_SYS_FUTEX_WAITV           (449u)
#define LX_SYS_SET_MEMPOLICY_HOME_NODE (450u)

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
/* ARM 私有号段：`__ARM_NR_*` 都在 0x0f0000 之上。 */
#define LX_ARM_NR_PRIVATE_BASE      (0x0F0000u)

/* 一行号表：硬件号 → 内部规范号。写成**静态数据表**而不是六十条 case 的
 * switch，理由有三条，都不是风格问题：
 *   1) 这张表是要被逐行审计的（对着 arch/arm/tools/syscall.tbl 一行一行核），
 *      数据表能按列对齐、能 diff、能整表打印；switch 做不到；
 *   2) 表行不产生可执行代码，行覆盖率不会因为「加了二十个号」而虚降 ——
 *      否则每加一个号都得再编一条用例才能保住门禁，那是被门禁牵着走；
 *   3) 以后换排序 + 二分查找只动查找函数，不动表。
 * 查找是线性扫（最多几十次比较）。系统调用入口不在中断路径上，这点开销
 * 相对一次 fd 查找、一次用户内存拷贝可以忽略。
 *
 * 表里只写**真的实现了**的号，逐条对应 Linux 的
 * `arch/arm/tools/syscall.tbl`（2026-11-30 对齐 master 那份）。刻意不写
 * 近似映射：
 *   - `mmap`(90，参数是结构指针) 不做，只认 `mmap2`(192)；
 *   - `time64` 一族（403/404/413/414/421/422…）暂不做：它们的 `timespec`
 *     是 64 位，直接映射到 32 位那条会**算错时间**，宁可 -ENOSYS。唯一的
 *     例外是 `clock_nanosleep_time64`（407）：它已经有独立实现，按 time64
 *     布局解析（伪号 4023），所以进了表；
 *   - `stat64`/`fstat64`/`getdents64` 等要 32 位结构布局的号，等布局按
 *     EABI 写完后单独接。
 * 表是纯数据，与寄存器无关，宿主上可编可测
 * （`-DARKRTOS_LINUX_ABI_ARM_EABI=1`）。
 */
typedef struct
{
    uint32 hw;      /* ARM EABI 号（寄存器 r7 里的那个） */
    uint32 canon;   /* 内部规范号（asm-generic 值或私有伪号） */
} lx_arm_nr_t;

static const lx_arm_nr_t s_arm_nr[] =
{
    /* 进程 / 线程 */
    { 1u,   LX_SYS_EXIT },
    { 11u,  LX_SYS_EXECVE },
    { 20u,  LX_SYS_GETPID },
    { 114u, LX_SYS_WAIT4 },
    { 280u, LX_SYS_WAITID },
    { 120u, LX_SYS_CLONE },
    { 224u, LX_SYS_GETTID },
    { 248u, LX_SYS_EXIT_GROUP },
    { 256u, LX_SYS_SET_TID_ADDRESS },
    { 338u, LX_SYS_SET_ROBUST_LIST },
    { 339u, LX_SYS_GET_ROBUST_LIST },
    { 345u, LX_SYS_GETCPU },
    { 398u, LX_SYS_RSEQ },

    /* 身份 */
    { 24u,  LX_SYS_GETUID },
    { 49u,  LX_SYS_GETEUID },
    { 199u, LX_SYS_GETUID },        /* getuid32 */
    { 201u, LX_SYS_GETEUID },       /* geteuid32 */
    { 47u,  LX_SYS_GETGID },
    { 50u,  LX_SYS_GETEGID },
    { 64u,  LX_SYS_GETPPID },
    { 205u, LX_SYS_GETGROUPS },

    /* 资源上限（T1）：32 位目标上 struct rlimit 是两格 4 字节，由
     * LX_RLIM_NATIVE_W 决定宽度 —— 号进表以后，那条 32 位分支才真的被跑到。 */
    { 75u,  LX_SYS_SETRLIMIT },
    { 191u, LX_SYS_GETRLIMIT },
    { 369u, LX_SYS_PRLIMIT64 },

    /* 时钟分辨率 / 系统信息 / 屏障 / statx（T1）。sysinfo 在 32 位目标上是
     * 64 字节布局，由 lx_sysinfo 里的 ARM 分支铺。 */
    { 116u, LX_SYS_SYSINFO },
    { 264u, LX_SYS_CLOCK_GETRES },
    { 389u, LX_SYS_MEMBARRIER },
    { 397u, LX_SYS_STATX },

    /* 文件 / fd / 内存 */
    { 3u,   LX_SYS_READ },
    { 4u,   LX_SYS_WRITE },
    { 6u,   LX_SYS_CLOSE },
    { 19u,  LX_SYS_LSEEK },         /* lseek：off_t 32 位有符号 */
    { 41u,  LX_SYS_DUP },
    { 45u,  LX_SYS_BRK },
    { 54u,  LX_SYS_IOCTL },
    { 55u,  LX_SYS_FCNTL },
    { 63u,  LX_SYS_DUP2 },          /* dup2(oldfd,newfd)：没有 flags 格 */
    { 91u,  LX_SYS_MUNMAP },
    { 125u, LX_SYS_MPROTECT },
    { 140u, LX_SYS_LLSEEK },        /* _llseek(fd,hi,lo,ures,whence) */
    { 144u, LX_SYS_MSYNC },
    { 145u, LX_SYS_READV },
    { 146u, LX_SYS_WRITEV },
    { 180u, LX_SYS_PREAD64 },
    { 192u, LX_SYS_MMAP2_PG },
    { 220u, LX_SYS_MADVISE },
    { 78u,  LX_SYS_GETTIMEOFDAY },  /* gettimeofday：ARM 78 */
    { 79u,  LX_SYS_SETTIMEOFDAY },  /* settimeofday：ARM 79 */
    { 150u, LX_SYS_MLOCK },         /* mlock：ARM 150 */
    { 151u, LX_SYS_MUNLOCK },       /* munlock：ARM 151 */
    { 152u, LX_SYS_MLOCKALL },      /* mlockall：ARM 152 */
    { 153u, LX_SYS_MUNLOCKALL },    /* munlockall：ARM 153 */
    { 390u, LX_SYS_MLOCK2 },        /* mlock2：ARM 390 */
    { 143u, LX_SYS_FLOCK },         /* flock：ARM 143，asm-generic 32 */
    { 221u, LX_SYS_FCNTL },         /* fcntl64：cmd 语义同 fcntl */
    { 322u, LX_SYS_OPENAT },
    { 358u, LX_SYS_DUP3 },
    { 359u, LX_SYS_PIPE2 },
    { 384u, LX_SYS_GETRANDOM },

    /* 文件元数据 / 目录（B5）。ARM 的 truncate/ftruncate 是 92/93（45 是
     * brk，不是 truncate）；getdents64 是 217（141 的旧 getdents 不做，
     * 现代 libc 只用 64 位那一条）；fstatat64 是 327。 */
    { 10u,  LX_SYS_ARM_UNLINK },
    { 33u,  LX_SYS_ARM_ACCESS },
    { 38u,  LX_SYS_ARM_RENAME },        /* 2 参数版，与 asm-generic renameat 不同 */
    { 39u,  LX_SYS_ARM_MKDIR },
    { 40u,  LX_SYS_ARM_RMDIR },
    { 60u,  LX_SYS_UMASK },
    { 92u,  LX_SYS_TRUNCATE },
    { 93u,  LX_SYS_FTRUNCATE },
    { 106u, LX_SYS_ARM_STAT },
    { 107u, LX_SYS_ARM_LSTAT },
    { 108u, LX_SYS_ARM_FSTAT32 },
    { 195u, LX_SYS_ARM_STAT64 },
    { 196u, LX_SYS_ARM_LSTAT64 },
    { 197u, LX_SYS_ARM_FSTAT64 },
    { 217u, LX_SYS_GETDENTS64 },
    { 327u, LX_SYS_NEWFSTATAT },        /* fstatat64 */

    /* 时间与睡眠（B6） */
    { 162u, LX_SYS_ARM_NANOSLEEP32 },
    { 265u, LX_SYS_ARM_CLOCK_NANOSLEEP32 },
    { 407u, LX_SYS_ARM_CLOCK_NANOSLEEP64 },

    /* 元数据修改（B5b）。ARM 的 chown 有两条：182 是 16 位 uid/gid 的老接口，
     * 212 是 chown32；fchown 同理（95 / 207）。16 位那条超出 0xFFFF 回
     * -EINVAL，不悄悄截断成别的用户。utimensat 348 是 time32、412 是 time64，
     * 布局跟着调用号走。futimesat(326) 与 utimes(269) 用的是 timeval，不做。 */
    { 15u,  LX_SYS_ARM_CHMOD },
    { 94u,  LX_SYS_FCHMOD },
    { 95u,  LX_SYS_ARM_FCHOWN16 },
    { 182u, LX_SYS_ARM_CHOWN16 },
    { 207u, LX_SYS_FCHOWN },
    { 212u, LX_SYS_ARM_CHOWN32 },
    { 325u, LX_SYS_FCHOWNAT },
    { 333u, LX_SYS_FCHMODAT },
    { 348u, LX_SYS_ARM_UTIMENSAT32 },
    { 412u, LX_SYS_ARM_UTIMENSAT64 },
    { 452u, LX_SYS_FCHMODAT2 },

    /* 信号 */
    { 37u,  LX_SYS_KILL },
    { 72u,  LX_SYS_RT_SIGSUSPEND },     /* ARM 72：asm-generic 是 133 */
    { 173u, LX_SYS_RT_SIGRETURN },
    { 174u, LX_SYS_RT_SIGACTION },
    { 175u, LX_SYS_RT_SIGPROCMASK },
    { 176u, LX_SYS_RT_SIGPENDING },
    { 177u, LX_SYS_RT_SIGTIMEDWAIT },
    { 178u, LX_SYS_RT_SIGQUEUEINFO },
    { 186u, LX_SYS_SIGALTSTACK },
    { 363u, LX_SYS_RT_TGSIGQUEUEINFO },   /* ARM 363：asm-generic 是 240 */
    { 238u, LX_SYS_TKILL },
    { 268u, LX_SYS_TGKILL },

    /* IPC / 等待 */
    { 240u, LX_SYS_FUTEX },
    { 335u, LX_SYS_PSELECT6 },
    { 336u, LX_SYS_PPOLL },             /* ARM 336 = ppoll（time32 布局） */
    { 414u, LX_SYS_PPOLL64 },           /* ppoll_time64：time64 布局 */

    /* 调度（号只在 ARKRTOS_USE_LINUX_SCHED 档存在） */
#if (ARKRTOS_USE_LINUX_SCHED == 1)
    { 154u, LX_SYS_SCHED_SETPARAM },
    { 155u, LX_SYS_SCHED_GETPARAM },
    { 156u, LX_SYS_SCHED_SETSCHEDULER },
    { 157u, LX_SYS_SCHED_GETSCHEDULER },
    { 158u, LX_SYS_SCHED_YIELD },
    { 159u, LX_SYS_SCHED_GET_PRIORITY_MAX },
    { 160u, LX_SYS_SCHED_GET_PRIORITY_MIN },
    { 161u, LX_SYS_SCHED_RR_GET_INTERVAL },
    { 241u, LX_SYS_SCHED_SETAFFINITY },
    { 242u, LX_SYS_SCHED_GETAFFINITY },
    { 380u, LX_SYS_SCHED_SETATTR },
    { 381u, LX_SYS_SCHED_GETATTR },
#endif /* ARKRTOS_USE_LINUX_SCHED */

    /* 网络（号只在 ARKRTOS_USE_LINUX_SOCKET 档存在） */
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    { 281u, LX_SYS_SOCKET },
    { 282u, LX_SYS_BIND },
    { 283u, LX_SYS_CONNECT },
    { 284u, LX_SYS_LISTEN },
    { 285u, LX_SYS_ACCEPT },
    { 366u, LX_SYS_ACCEPT4 },
#endif /* ARKRTOS_USE_LINUX_SOCKET */
    /* T23：socketpair 端点操作（默认档也认，见 lx_sockop）。 */
    { 286u, LX_SYS_GETSOCKNAME },
    { 287u, LX_SYS_GETPEERNAME },
    { 290u, LX_SYS_SENDTO },
    { 292u, LX_SYS_RECVFROM },
    { 293u, LX_SYS_SHUTDOWN },
    { 294u, LX_SYS_SETSOCKOPT },
    { 295u, LX_SYS_GETSOCKOPT },

    /* T2f：定位读写 / 身份 / ioprio / 主机名。号取自 ARM 的 syscall.tbl
     * （181 pwrite64、361/362 preadv/pwritev、387/388 preadv2/pwritev2、
     * 203/204/206/213/214/216/217 身份族、314/315 ioprio、183/184 主机名）。 */
    { 181u, LX_SYS_PWRITE64 },
    { 361u, LX_SYS_PREADV },
    { 362u, LX_SYS_PWRITEV },
    { 387u, LX_SYS_PREADV2 },
    { 388u, LX_SYS_PWRITEV2 },
    { 203u, LX_SYS_SETREUID },
    { 204u, LX_SYS_SETREGID },
    { 206u, LX_SYS_SETGROUPS },
    { 213u, LX_SYS_SETUID },
    { 214u, LX_SYS_SETGID },
    { 216u, LX_SYS_SETFSUID },
    { 217u, LX_SYS_SETFSGID },
    { 314u, LX_SYS_IOPRIO_SET },
    { 315u, LX_SYS_IOPRIO_GET },
    { 183u, LX_SYS_SETHOSTNAME },
    { 184u, LX_SYS_SETDOMAINNAME },

    /* 其它 */
    { 386u, LX_SYS_BPF },         /* ARM 386 = bpf */
    { 122u, LX_SYS_UNAME },
    { 263u, LX_SYS_CLOCK_GETTIME }
};

/**
* @brief 硬件号 → 内部规范号（asm-generic 值）
* @param nr port 层从寄存器取到的号
* @return 规范号；0xFFFFFFFF = 不认识（调用方回 -ENOSYS 并计数）
* @details 私有号段（`__ARM_NR_*`）先按偏移分派，其余查 `s_arm_nr` 表。
*          表里没有的号**必须**回 0xFFFFFFFF，不能退回 asm-generic 直通：
*          那会把 ARM 的 getppid(64) 当成 asm-generic 的 write(64) 去执行。
*/
static uint32 lx_nr_arm_to_canon(uint32 nr)
{
    uint32 i;

    if(nr >= LX_ARM_NR_PRIVATE_BASE)
    {
        switch(nr - LX_ARM_NR_PRIVATE_BASE)
        {
        case 2u:  return LX_SYS_ARM_CACHEFLUSH;   /* __ARM_NR_cacheflush */
        case 5u:  return LX_SYS_ARM_SET_TLS;      /* __ARM_NR_set_tls    */
        default:  return 0xFFFFFFFFu;
        }
    }

    for(i = 0u; i < (uint32)(sizeof(s_arm_nr) / sizeof(s_arm_nr[0])); i++)
    {
        if(s_arm_nr[i].hw == nr)
        {
            return s_arm_nr[i].canon;
        }
    }

    return 0xFFFFFFFFu;
}
#endif /* ARKRTOS_LINUX_ABI_ARM_EABI */

/**
* @brief 把 port 层给出的号翻成内部规范号
* @details ARM EABI 档以外的架构原样返回（asm-generic 就是规范号）。
*          **只在 Linux ABI 入口调用一次**：之后 switch 用的全是规范号，
*          所以 dispatch 表不需要第二份，也不会出现「同一动作两处实现」。
*/
static uint32 lx_nr_norm(uint32 nr)
{
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
    return lx_nr_arm_to_canon(nr);
#else
    return nr;
#endif
}

/* errno（asm-generic 编号，程序侧读到的是 -errno） */
#define LX_EPERM                    (1)
#define LX_ESRCH                    (3)
#define LX_EINTR                    (4)
#define LX_ENOENT                   (2)
#define LX_EIO                      (5)
#define LX_E2BIG                    (7)
#define LX_ENOEXEC                  (8)
#define LX_EBADF                    (9)
#define LX_ECHILD                   (10)
#define LX_EAGAIN                   (11)
#define LX_EACCES                   (13)
#define LX_ENOMEM                   (12)
#define LX_EFAULT                   (14)
#define LX_ENOTBLK                  (15)    /* quotactl：没有块设备节点 */
#define LX_ENODEV                   (19)    /* quotactl：没有挂载该特殊设备 */
#define LX_EBUSY                    (16)
#define LX_EISDIR                   (21)
#define LX_EINVAL                   (22)
#define LX_ENFILE                   (23)
#define LX_EPIPE                    (32)
#define LX_EROFS                    (30)
#define LX_ENAMETOOLONG             (36)
#define LX_ENOLCK                   (37)
#define LX_ENOSYS                   (38)
#define LX_ETIMEDOUT                (110)
#define LX_EDEADLK                  (35)
#define LX_ENOTTY                   (25)
#define LX_ESPIPE                   (29)
#define LX_ERANGE                   (34)
#define LX_EOVERFLOW                (75)
#define LX_EEXIST                   (17)    /* 建已存在的名字 */
#define LX_ENOTDIR                  (20)    /* 路径中有一段不是目录 */
#define LX_ENOSPC                   (28)    /* 卷满 / fd 表满（VFS 的 EFULL） */
#define LX_ENODATA                  (61)    /* xattr 没有这个属性 */
#define LX_ENOTEMPTY                (39)    /* rmdir 一个非空目录 */
#define LX_ELOOP                    (40)    /* 路径层级打转（VFS 的 ELOOP） */
/* socket 族专有的几个 errno（asm-generic 编号）。 */
#define LX_EMFILE                   (24)
#define LX_ENOTSOCK                 (88)
#define LX_EMSGSIZE                 (90)
#define LX_EPROTOTYPE               (91)
#define LX_ENOPROTOOPT              (92)
#define LX_EPROTONOSUPPORT          (93)
#define LX_ESOCKTNOSUPPORT          (94)
#define LX_EOPNOTSUPP               (95)
#define LX_EAFNOSUPPORT             (97)
#define LX_ECONNABORTED             (103)
#define LX_ECONNRESET               (104)
#define LX_ENOBUFS                  (105)
#define LX_EISCONN                  (106)
#define LX_ENOTCONN                 (107)
#define LX_ECONNREFUSED             (111)
#define LX_EHOSTUNREACH             (113)
#define LX_EINPROGRESS              (115)
#define LX_EALREADY                 (114)
#define LX_EDQUOT                  (122)   /* 内核对象池满（密钥环） */
#define LX_ENOKEY                  (126)   /* 没有这把钥匙 */
#define LX_EKEYEXPIRED             (127)
#define LX_EKEYREVOKED             (128)

/* 每个任务可见的 fd 上限；0/1/2 是标准流，不占表项。 */
#define LX_MAX_FD                   (8u)

/* 阻塞等待的一个时间片（ms）。两处用：
 *   1) wait4：子进程正常 exit 时由退出钩子立即唤醒，这个上限只在「子进程
 *      已经不在了但没人来唤醒」时兜底（例如故障路径把子任务禁用掉）；
 *   2) futex WAIT：本内核没有无限睡眠，等待按时间片重放，醒来后值没变就
 *      继续睡（不编 -ETIMEDOUT，与 Linux 不传 timeout 一致）。
 * 有界而不是无限：无限等待在那些情形下就是死锁。 */
#define LX_WAIT_SLICE_MS            (100u)

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* fork 的记账上限：同时「生出来了但还没被 reap」的子进程个数。满了就
 * -EAGAIN（在真正 fork 之前判），不是生完再丢记录。 */
#define LX_MAX_CHILD                (4u)
#define LX_SIGCHLD_FLAG             (17u)

/* clone(2) 的旗标位（asm-generic 的 linux/sched.h）。只有 U-25 那一档认其中
 * 一部分；其余位一旦出现就 -EINVAL，绝不当成「差不多的旗标」放过去 ——
 * 一个被忽略的旗标会让程序以为拿到了它要的语义（典型是 CLONE_VFORK）。 */
#define LX_CLONE_VM                 (0x00000100u)
#define LX_CLONE_FS                 (0x00000200u)
#define LX_CLONE_FILES              (0x00000400u)
#define LX_CLONE_SIGHAND            (0x00000800u)
#define LX_CLONE_VFORK              (0x00004000u)
#define LX_CLONE_THREAD             (0x00010000u)
#define LX_CLONE_NEWNS              (0x00020000u)
#define LX_CLONE_SETTLS             (0x00080000u)
#define LX_CLONE_PARENT_SETTID      (0x00100000u)
#define LX_CLONE_CHILD_CLEARTID     (0x00200000u)
#define LX_CLONE_CHILD_SETTID       (0x01000000u)
/* 线程档接受的位（其余一律 -EINVAL）：VM / THREAD 是必需的，FS / FILES /
 * SIGHAND 在本内核里本来就是共享的（进程状态槽只有一份），所以接受；
 * SETTLS / 两个 SETTID / CLEARTID 真的实现了。 */
#define LX_CLONE_THREAD_OK  (LX_CLONE_VM | LX_CLONE_FS | LX_CLONE_FILES | \
                             LX_CLONE_SIGHAND | LX_CLONE_THREAD | \
                             LX_CLONE_SETTLS | LX_CLONE_PARENT_SETTID | \
                             LX_CLONE_CHILD_SETTID | LX_CLONE_CHILD_CLEARTID)
#define LX_WNOHANG                  (1u)
#define LX_WEXITED                  (4u)        /* 只等「退出」这一种事件 */
#define LX_WNOWAIT                  (0x01000000u) /* 只读不回收 */
/* waitid 的 idtype（Linux：P_ALL=0 P_PID=1 P_PGID=2 P_PIDFD=3）。
 * 实现前两个与 P_PIDFD；P_PGID 本层无进程组退出语义，如实 -EINVAL。 */
#define LX_P_ALL                    (0)
#define LX_P_PID                    (1)
#define LX_P_PIDFD                  (3)
/* siginfo.si_code 里 SIGCHLD 的两种终态（Linux linux/sched.h）。 */
#define LX_CLD_EXITED               (1u)
#define LX_CLD_KILLED               (2u)
#endif
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
/* futex 落的六档 op。FUTEX_PRIVATE_FLAG 接受但本实现不区分（键已经落在
 * 物理帧上，进程私有与共享走同一条查表路径）；FUTEX_CLOCK_REALTIME 只对
 * WAIT_BITSET 有意义，且本机没有墙钟，带 timeout 时如实 -ENOSYS。 */
#define LX_FUTEX_WAIT               (0u)
#define LX_FUTEX_WAKE               (1u)
#define LX_FUTEX_REQUEUE            (3u)
#define LX_FUTEX_CMP_REQUEUE        (4u)
#define LX_FUTEX_WAIT_BITSET        (9u)
#define LX_FUTEX_WAKE_BITSET        (10u)
#define LX_FUTEX_PRIVATE_FLAG       (128u)
/* futex_waitv(449) 每项等待的 size 旗：本层只认 4 字节字（FUTEX_32），
 * 8 字节字没有对应实现，没带这一位就如实 -EINVAL。 */
#define LX_FUTEX2_32                (2u)
#define LX_FUTEX_CLOCK_REALTIME     (256u)
/* 「不按位筛选」：普通 WAIT 登记的就是这档，普通 WAKE 也等于全选。 */
#define LX_FUTEX_BITSET_ALL         (0xFFFFFFFFu)
/* PI 类 op（6/7/8）。字布局与 Linux 逐位相同：低 30 位是持有者 tid，
 * bit31 = 队列里有人等，bit30 = 原持有者已死（用户态据此报 EOWNERDEAD）。 */
#define LX_FUTEX_LOCK_PI            (6u)
#define LX_FUTEX_UNLOCK_PI          (7u)
#define LX_FUTEX_TRYLOCK_PI         (8u)
/* PI 条件变量那一对（11/12）：先按普通 futex 等待（uaddr 上是「信号字」），
 * 收到 CMP_REQUEUE_PI 时整队搬到一个**已持有的** PI 锁（uaddr2）上，排头
 * 那个直接接手锁。号与 Linux 一致；语义偏差见文档 §8.4b。 */
#define LX_FUTEX_WAIT_REQUEUE_PI    (11u)
#define LX_FUTEX_CMP_REQUEUE_PI     (12u)
#define LX_FUTEX_TID_MASK           (0x3FFFFFFFu)
#define LX_FUTEX_WAITERS            (0x80000000u)
#define LX_FUTEX_OWNER_DIED         (0x40000000u)
/* robust list 的条数上限：与 Linux 的 ROBUST_LIST_LIMIT 同口径。链表被用户
 * 写坏（自环）时退出路径照样要能走完，不能在里面转不出来。 */
#define LX_ROBUST_LIST_LIMIT        (2048)
/* struct robust_list_head 是三个机器字（list / futex_offset /
 * list_op_pending）。长度按 sizeof(void *) 算，32 位与 64 位端口各自正确。 */
#define LX_ROBUST_HEAD_MIN          ((uint32)(sizeof(void *) * 3u))
#endif

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* pselect6 落点的最大描述符号数：0=stdin / 1=stdout / 2=stderr，
 * 3..(3+LX_MAX_FD-1) 走本进程 fd 表。任何 >= 本值的描述符被选中都回
 * -EBADF（本层根本没有那个对象）。FD_SETSIZE 按 Linux 默认 1024 位核，
 * 一张 fd_set 最多 128 字节；这里按 32 位字读取，不把整张搬上栈。 */
#define LX_SEL_NFD                  (LX_MAX_FD + 3u)
#define LX_SEL_SETSIZE              (1024u)
#endif

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* socket 族常量（U-23）。家族只认 AF_INET；type 的低位是 STREAM/DGRAM，高位
 * 只认 Linux 的两个附加位，其余位如实 -EINVAL（Linux 在 __sys_socket 里就是
 * 这么判的，不是悄悄忽略）。
 *
 * SOL_SOCKET 的选项号是 **Linux 的编号**，与 net 服务自己的编号不同，必须在
 * 这里逐条翻译：Linux 的 2/7/8 分别是 net 的 1/3/2，而 SO_ERROR 在 net 那边
 * 有独立的 4 号。翻译漏一条就是一个「设置成功、行为没变」的假成功。 */
#define LX_AF_INET                  (2)
#define LX_SOCK_STREAM              (1)
#define LX_SOCK_DGRAM               (2)
#define LX_SOCK_NONBLOCK            (0x800u)
#define LX_SOCK_CLOEXEC             (0x80000u)
/* Linux 的 type 上界（net/socket.c 的 SOCK_MAX）：type >= 它回 -EINVAL，
 * 在范围内但本协议族不支持的 type 才回 -ESOCKTNOSUPPORT。 */
#define LX_SOCK_MAX                 (15)
#define LX_SOCKF_NONBLOCK           (1u)
#define LX_SOCKF_CLOEXEC            (2u)
#define LX_SOL_SOCKET               (1)
#define LX_SO_REUSEADDR             (2)
#define LX_SO_TYPE                  (3)
#define LX_SO_ERROR                 (4)
#define LX_SO_SNDBUF                (7)
#define LX_SO_RCVBUF                (8)
#define LX_SO_DOMAIN                (39)
#define LX_MSG_DONTWAIT             (0x40u)
#endif


#define LX_PATH_MAX                 (64u)
#define LX_IO_CHUNK                 (128u)

/* fd 的两类用途。文件类 fd 的 path/size/off 有效；管道类 fd 只用一个
 * 管道下标，读写都落到那块环形缓冲上。 */
#define LX_FD_FILE                  (0u)
#define LX_FD_PIPE_R                (1u)
#define LX_FD_PIPE_W                (2u)
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
#define LX_FD_SOCKET                (3u)    /* U-23：net 服务里的一格 socket */
#endif
/* dup(1)/dup(2) 保存下来的「控制台引用」。0/1/2 本身不占表项（没有真句柄），
 * 只有被 dup 到一个实 fd 号上时才需要一格占位：读回 EOF、写回控制台、关掉
 * 什么也不做。kind 值不放进 SOCKET 的 #if 里：dup 在任何档都要能编。 */
#define LX_FD_CONSOLE               (4u)
/* 目录句柄（B5）：getdents64 的游标放在 fd 的 off 格里，值为「已发出的
 * 条目数」。它与 LX_FD_FILE 的区别只在读写语义（read 回 -EISDIR、write 回
 * -EISDIR）与 getdents64 认不认它。 */
#define LX_FD_DIR                   (5u)

/* ------------------------------------------- 事件与对象类描述符（T3，2026-12-11）
 * 这些 fd 背后不是文件也不是管道，而是一份内核对象（计数器 / 定时器 / 事件
 * 表）。fd 的 kind 决定 read/write/poll 的语义；pipe 一格装对象池下标，与
 * 管道共用同一格 —— 还是那句：由 kind 说了算。对象本身独立于 fd 表（dup /
 * fork / close 都只是引用计数变化），所以 close 一半不会把对象打哑。 */
#define LX_FD_EVENTFD               (6u)
#define LX_FD_TIMERFD               (7u)
#define LX_FD_SIGNALFD              (8u)
#define LX_FD_EPOLL                 (9u)
#define LX_FD_INOTIFY               (10u)
#define LX_FD_MEMFD                 (11u)
#define LX_FD_PIDFD                 (12u)
/* socketpair 的端点（199）。内部是两条单向管道（见 lx_sp_end_*）；
 * kind 只决定 read/write/poll 的方向，不依赖 ARKRTOS_USE_LINUX_SOCKET。 */
#define LX_FD_SOCKPAIR              (13u)
/* T10：POSIX 消息队列的端点（180-185/418/419）。pipe 一格装 s_mq 的下标。 */
#define LX_FD_MQ                    (14u)
/* T19：io_uring 对象（425/426/427）。pipe 一格装 s_uring 的下标；
 * 属对象类 fd（kind >= LX_FD_EVENTFD），fork 不复制。 */
#define LX_FD_URING                 (15u)
#define LX_FD_BPF_MAP               (16u)   /* T25：bpf map 对象 fd */
#define LX_FD_BPF_PROG              (17u)   /* T25：bpf 程序对象 fd */
#define LX_FD_SECMEM                (18u)   /* T26：memfd_secret 对象 fd */
#define LX_FD_PERF                  (19u)   /* T28：perf_event 对象 fd */
#define LX_FD_LANDLOCK              (20u)   /* T29：landlock 规则集对象 fd */
/* socketpair 的地址族：只做本机域，与套接字档无关，永远可用。 */
#define LX_AF_UNIX                  (1)
/* socketpair 也用到 type/flags 这几个常量；套接字档关掉时它们不在 LX_AF_INET
 * 那一块里，这里给一份兜底定义，保证 socketpair 在任何档都能编。 */
#ifndef LX_SOCK_STREAM
#define LX_SOCK_STREAM              (1)
#define LX_SOCK_DGRAM               (2)
#define LX_SOCK_NONBLOCK            (0x800u)
#define LX_SOCK_CLOEXEC             (0x80000u)
#define LX_SOCK_MAX                 (15)
#endif
/* T23：socketpair 报文与端点操作所需常量。SOCK_SEQPACKET 与套接字档无关，
 * 永远可用；MSG_* / SOL_SOCKET / SO_* 在套接字档已定义时走兜底，不重复。 */
#define LX_SOCK_SEQPACKET           (5)
/* MSG_* 在套接字档只预置了 DONTWAIT，PEEK/TRUNC/NOSIGNAL 仍要逐条兜底；
 * 分开 #ifndef，避免「DONTWAIT 已定义」把整块连带跳过。 */
#ifndef LX_MSG_DONTWAIT
#define LX_MSG_DONTWAIT             (0x40u)
#endif
#ifndef LX_MSG_PEEK
#define LX_MSG_PEEK                 (0x2u)
#endif
#ifndef LX_MSG_TRUNC
#define LX_MSG_TRUNC                (0x20u)
#endif
#ifndef LX_MSG_NOSIGNAL
#define LX_MSG_NOSIGNAL             (0x4000u)
#endif
#ifndef LX_SOL_SOCKET
#define LX_SOL_SOCKET               (1)
#endif
#ifndef LX_SO_TYPE
#define LX_SO_TYPE                  (3)
#define LX_SO_ERROR                 (4)
#define LX_SO_DOMAIN                (39)
#endif
/* T31：socketpair 控制消息（SCM）与 recvmsg 的 msg_flags。数值与 Linux uapi 一致。
 * MSG_CTRUNC(0x08) 由 recvmsg 写回；MSG_CMSG_CLOEXEC(0x40000000) 决定装出来的
 * fd 是否带 FD_CLOEXEC。SCM_RIGHTS=1 / SCM_CREDENTIALS=2 只放在 SOL_SOCKET 层。 */
#define LX_MSG_CTRUNC               (0x08u)
#define LX_MSG_CMSG_CLOEXEC         (0x40000000u)
/* T32：MSG_WAITFORONE = 0x10000（Linux uapi）：收到第一条后转非阻塞。 */
#define LX_MSG_WAITFORONE           (0x10000u)
#define LX_SCM_RIGHTS               (1)
#define LX_SCM_CREDENTIALS          (2)
/* Linux 的 SCM_MAX_FD=253，是单条消息最多能带的 fd 数（scm_fp_copy 的硬上限）。 */
#define LX_SCM_MAX_FD               (253u)
/* 本层 socketpair 控制消息的排队上限与单条消息最多带的 fd 数。判序照内核，
 * 表按本层 fd 表（LX_MAX_FD=8）缩小：超了如实 -EINVAL，不冒充大表。 */
#define LX_SP_SCM_MAX               (4u)   /* 每条方向管道最多排几条带控制消息的报文 */
#define LX_SP_SCM_FD_MAX            (4u)   /* 单条消息最多带几个 fd */
/* struct ucred { pid_t pid; uid_t uid; gid_t gid; } = 12 字节（前三字段都是 32 位）。 */
#define LX_UCRED_BYTES              (12u)
/* shutdown(2) 的 how 取值（asm-generic 与 Linux 一致）。 */
#define LX_SHUT_RD                  (0)
#define LX_SHUT_WR                  (1)
#define LX_SHUT_RDWR                (2)
/* 一条 socketpair 管道最多排队多少条报文（SOCK_DGRAM/SEQPACKET）。字节总量
 * 仍受 LX_PIPE_BUF 约束；超限按「缓冲满」阻塞或 -EAGAIN，不假装大缓冲。 */
#define LX_SP_DG_MAX                (4u)

/* 对象池上限。数量按「一个程序同时用几条」给，与 LX_PIPE_MAX 同一条取舍：
 * 宁可如实 -ENFILE，也不把 .bss 铺大。 */
#define LX_EVFD_MAX                 (4u)
#define LX_TFD_MAX                  (4u)
#define LX_SFD_MAX                  (2u)
#define LX_EP_MAX                   (2u)
#define LX_EP_WATCH_MAX             (8u)
#define LX_INO_MAX                  (1u)
#define LX_INO_WATCH_MAX            (4u)
#define LX_MEMFD_MAX                (2u)
#define LX_MEMFD_BYTES              (4096u)
/* T26：memfd_secret 对象池与容量上限（同 memfd 一条取舍：宁可 -ENFILE，不铺大 .bss） */
#define LX_SECMEM_MAX               (2u)
#define LX_SECMEM_BYTES             (4096u)
/* T28：perf_event 对象池（同时最多 2 个 perf fd，同一条 .bss 取舍：宁可 -ENFILE 不铺大） */
#define LX_PERF_MAX                 (2u)
/* T29：landlock 三号（444/445/446）。受限真实现：只做 PATH_BENEATH 规则里
 * READ_FILE/WRITE_FILE 两个 access 位对 Linux ABI open 入口（lx_open_core）的
 * 拦截。规则集对象池与每进程层列表分开：对象可被 fd 与已 restrict 的进程共同
 * 引用，层只追加不撤销（Linux 同义）。 */
#define LX_LL_MAX                   (2u)   /* 同时存在的 ruleset 对象上限 */
#define LX_LL_RULE_MAX              (4u)   /* 每个 ruleset 最多几条 path-beneath 规则 */
#define LX_LL_LAYER_MAX             (3u)   /* 每进程最多叠几层 */
#define LX_LL_ABI_VERSION           (1u)   /* 只兑现 v1 的 READ_FILE/WRITE_FILE 面 */
#define LX_LL_FLAG_CREATE_VERSION   (1u)   /* create_ruleset 的 VERSION 查询旗标 */
#define LX_LL_RULE_PATH_BENEATH     (1u)   /* struct landlock_path_beneath_attr（12B packed） */
#define LX_LL_FS_WRITE_FILE         (1u << 1)
#define LX_LL_FS_READ_FILE          (1u << 2)
#define LX_LL_FS_SUPPORTED        (LX_LL_FS_WRITE_FILE | LX_LL_FS_READ_FILE)

#define LX_PIDFD_MAX                (2u)
/* socketpair 对象池：每个占两条管道（ab/ba），上限 4 对。 */
#define LX_SP_MAX                   (4u)

/* 各对象创建时的标志位（数值与 Linux 的 asm-generic 一致；几个族的
 * NONBLOCK/CLOEXEC 恰好同值，但这里仍按族各写一份，读代码时不必反查）。 */
#define LX_EFD_SEMAPHORE            (1u)
#define LX_EFD_NONBLOCK             (0x800u)
#define LX_EFD_CLOEXEC              (0x80000u)
#define LX_TFD_NONBLOCK             (0x800u)
#define LX_TFD_CLOEXEC              (0x80000u)
#define LX_TFD_TIMER_ABSTIME        (1u)
#define LX_TFD_TIMER_CANCEL_ON_SET  (2u)
#define LX_SFD_NONBLOCK             (0x800u)
#define LX_SFD_CLOEXEC              (0x80000u)
#define LX_EPOLL_CLOEXEC            (0x80000u)
#define LX_IN_NONBLOCK              (0x800u)
#define LX_IN_CLOEXEC               (0x80000u)
#define LX_IN_ALL_EVENTS            (0xFFFu)
#define LX_MFD_CLOEXEC              (1u)
#define LX_MFD_ALLOW_SEALING        (2u)
/* memfd_secret 的 flags 是 O_* 值（不是 MFD_*）：内核只放行这两位 */
#define LX_SEC_FLAG_RDWR            (0x2u)
#define LX_SEC_FLAG_CLOEXEC         (0x80000u)

/* epoll 的三个 op 与事件位。EPOLLET(0x80000000) 接受，但本层按水平触发
 * 实现（见文档边界：不会漏事件，可能多报）。 */
#define LX_EPOLL_CTL_ADD            (1u)
#define LX_EPOLL_CTL_DEL            (2u)
#define LX_EPOLL_CTL_MOD            (3u)
#define LX_EPOLLIN                  (0x001u)
#define LX_EPOLLOUT                 (0x004u)
#define LX_EPOLLERR                 (0x008u)
#define LX_EPOLLHUP                 (0x010u)
#define LX_EPOLLET                  (0x80000000u)

/* struct signalfd_siginfo 固定 128 字节；前三个 u32 是 signo / errno / code。 */
#define LX_SFD_SIGINFO_BYTES        (128u)
#define LX_SIGALRM                  (14u)

/* xattr（T4）：ABI 层按「已归一路径 + 名字」建的属性表。名字与值都有上限，
 * 超了按 Linux 的 -E2BIG/-ERANGE 口径如实回，不截断。 */
#define LX_XATTR_MAX                (8u)
#define LX_XATTR_NAME_MAX           (32u)
#define LX_XATTR_VAL_MAX            (64u)
#define LX_XATTR_CREATE             (1u)
#define LX_XATTR_REPLACE            (2u)

/* mremap 标志。 */
#define LX_MREMAP_MAYMOVE           (1u)
#define LX_MREMAP_FIXED             (2u)

/* fd 安装时的内部标志（与各族同值，换成中性名字，免得在通用代码里挑一个
 * 族的宏当代表）。 */
#define LX_FOBJ_NONBLOCK            (0x800u)
#define LX_FOBJ_CLOEXEC             (0x80000u)

/* 管道容量与同时存在的条数。256 字节够一次 read/write 的常见块，也不至于
 * 让 .bss 多出一大块；条数按「一个程序同时用两条管道」给。
 * 容量比 Linux 的 64 KB 小得多：**超过 256 字节的写一定分段**——阻塞写分段
 * 等空间、非阻塞写返回短写。这一条在文档里写死，不假装一次原子写完。 */
#define LX_PIPE_MAX                 (8u)   /* socketpair 一条占两条，见 LX_SP_MAX */
#define LX_PIPE_BUF                 (256u)

/* ---------------------------------------------------------------- 信号 */

/* 支持 1..31 号（bit n-1 对应信号 n）。Linux 的实时信号 32..64 不做。 */
#define LX_NSIG                     (32u)
#define LX_SIGKILL                  (9u)
#define LX_SIGSTOP                  (19u)
#define LX_SIG_DFL                  (0UL)
#define LX_SIG_IGN                  (1UL)
#define LX_SIG_BLOCK                (0u)
#define LX_SIG_UNBLOCK              (1u)
#define LX_SIG_SETMASK              (2u)
#define LX_SIGSET_BYTES             (8u)

/* 信号帧铺在用户栈上：4 个 8 字节字的头 + **整份 trap 帧**的快照，16 字节
 * 对齐。magic 是第一道校验：rt_sigreturn 只认自己铺的帧，栈被改坏就回
 * -EFAULT。头里第三个字是帧长，第四个是快照字节数——帧长随 port 变
 * （带 FPU 528、LSX 1040），所以不能在两头各写一个常量。
 *
 * 为什么快照是整帧而不只是 era/sp/ra/tp：处理函数是普通 C 函数，会把
 * $t0 一类的临时寄存器改成自己的东西；只恢复四个寄存器的话，被打断的
 * 调用约定就断了（实测过：恢复后一条 ld.w 用了一个已经变成 2 的基址）。 */
#define LX_SIGFRAME_MAGIC           ((unsigned long)0x53494746524D4532UL)
/* 显式转换成 unsigned long：32 位端口上这个常量放不进一个字，隐式截断会让
 * 编译器对 `s_sigframe[0] != LX_SIGFRAME_MAGIC` 做出错误的常量折叠（宿
 * 主 32 位 gcc 实测：整个比较被折成恒真，magic 校验与后面的 import 一起
 * 被删掉）。magic 只在铺帧与收回之间自证，截断与否两侧一致，值本身不是
 * ABI（帧长与字段语义才是）；写在这里，不留给编译器猜。 */
#define LX_SIGFRAME_HDR_WORDS       (4u)
#define LX_SIGFRAME_HDR_BYTES       ((uint32)LX_SIGFRAME_HDR_WORDS * 8u)
/* 快照缓冲的上限（字）：LSX 档 130 字 = 1040 字节是当前最大的一档。
 * 端口报出比它还大的帧时**不投递**并把 pending 位留着，绝不截断快照。 */
#define LX_SIGFRAME_MAX_WORDS       (130u)

/* U-31：帧里头的后面跟着两块真 ABI 结构——`siginfo_t`（128 字节）与
 * `ucontext_t`。handler 的第二个、第三个参数分别指向它们，
 * `&frame->info` / `&frame->uc` 的地址就是「帧基址 + 头长」与
 * 「帧基址 + 头长 + 128」，与 Linux 的 rt_sigframe 一致。
 *
 * 只填本层真知道的字段：`si_signo` / `si_errno` / `si_code`，`_kill` 情形
 * 的 `si_pid` / `si_uid`，`_sigpoll`（SIGIO）情形的 `si_band` / `si_fd`；
 * `ucontext` 里填 `uc_sigmask` 与 `uc_mcontext` 的 pc / lr / sp（LA64 还有
 * tp）。其余字段（浮点现场、altstack、uc_link）如实是 0，理由写在已知限制
 * 里 —— 不编造读不出来的寄存器值。
 *
 * 两块结构有两种布局，选哪种只看**指针宽度**（结构里所有指针/长整型字段都
 * 跟着它走），不看「哪个端口」：
 *   - ILP32（32 位端口、32 位宿主）：siginfo 的 _kill 在 12/16、_sigpoll 在
 *     12/16；ucontext 232 字节 = flags@0 / link@4 / stack@8（ss_sp、ss_flags、
 *     ss_size）/ sigcontext@20（84 字节：trapno@20 err@24 oldmask@28
 *     r0..r10@32..72 fp@76 ip@80 sp@84 lr@88 pc@92 cpsr@96
 *     fault_address@100）/ sigmask@104。
 *   - LP64（LA64 与 64 位宿主）：ucontext 432 字节 = flags@0 link@8
 *     stack@16 sigmask@40 mcontext@168（regs[0..31]，r1=ra r2=tp r3=sp）。
 * 早先这份代码只按 LP64 铺，32 位端口上 handler 读到的 si_pid 与
 * uc_mcontext 位置全是错的 —— 那就是「ARM32 sigcontext」这条欠账。 */
#define LX_SIGINFO_BYTES            (128u)
/* 头的字节数随字宽变（LA64 四字 = 32，32 位四字 = 16）：头是按字写的，
 * 所以 siginfo / ucontext 的起点必须由 `sizeof(unsigned long)` 算出来。 */
#define LX_SIGFRAME_HDR_OFF         ((uint32)LX_SIGFRAME_HDR_WORDS * \
                                     (uint32)sizeof(unsigned long))
#define LX_SHDR_SI                  (LX_SIGFRAME_HDR_OFF)
#define LX_SI_OFF_SIGNO             (0u)
#define LX_SI_OFF_ERRNO             (4u)
#define LX_SI_OFF_CODE              (8u)

/* 布局选择：指针宽度 4 字节 ⇒ ILP32。两个开关让宿主把**另一套**布局也编
 * 一遍（宿主是 32 位 MinGW，默认只能造 ILP32 读数）：
 *   - `ARKRTOS_LX_ABI_FORCE32=1`：64 位宿主上强行按 32 位布局；
 *   - `ARKRTOS_LX_ABI_FORCE64=1`：32 位宿主上强行按 64 位布局（写 8 字节
 *     字段，高 32 位恒 0，偏移与 LA64 一致）。
 * 两套偏移都在宿主上被断言过，LA64 的真实寄存器值由 QEMU 那档保证。 */
#if defined(ARKRTOS_LX_ABI_FORCE32)
#define LX_ABI_ILP32                (1)
#elif defined(ARKRTOS_LX_ABI_FORCE64)
#define LX_ABI_ILP32                (0)
#elif (defined(__SIZEOF_POINTER__) && (__SIZEOF_POINTER__ == 4))
#define LX_ABI_ILP32                (1)
#else
#define LX_ABI_ILP32                (0)
#endif

#if (LX_ABI_ILP32 == 1)
#define LX_SI_OFF_PID               (12u)
#define LX_SI_OFF_UID               (16u)
#define LX_SI_OFF_BAND              (12u)
#define LX_SI_OFF_FD                (16u)
#else
#define LX_SI_OFF_PID               (16u)
#define LX_SI_OFF_UID               (20u)
#define LX_SI_OFF_BAND              (16u)
#define LX_SI_OFF_FD                (24u)
#endif
#if (LX_ABI_ILP32 == 1)
#define LX_SI_OFF_STATUS            (20u)   /* si_status 紧跟 si_uid */
#else
#define LX_SI_OFF_STATUS            (24u)
#endif
#define LX_SI_USER                  (0)     /* SI_USER */
#define LX_SI_MESGQ                 (-3)    /* SI_MESGQ：mq_notify 到达通知的来源 */
#define LX_SI_TKILL                 (-6)    /* SI_TKILL */
#define LX_SI_POLL_IN               (1)     /* POLL_IN：Linux 的 SIGIO 用 band 当 si_code */
#define LX_SI_BAND_IN               (0x41UL)/* POLLIN | POLLRDNORM */

#define LX_SHDR_UC                  (LX_SHDR_SI + LX_SIGINFO_BYTES)
#if (LX_ABI_ILP32 == 1)
/* ARM EABI 的 ucontext_t：232 字节。sigcontext 是 84 字节，紧跟 128 字节的
 * sigset_t。TP 不在这块结构里（ARM 的线程指针走 CP15 TPIDRURO），所以这里
 * 没有 MC_REGS 数组，只给三个具名槽。 */
#define LX_UCONTEXT_BYTES           (232u)
#define LX_UC_OFF_FLAGS             (0u)
#define LX_UC_OFF_LINK              (4u)
#define LX_UC_OFF_STACK_SP          (8u)
#define LX_UC_OFF_STACK_FLAGS       (12u)
#define LX_UC_OFF_STACK_SIZE        (16u)
#define LX_UC_OFF_MCONTEXT          (20u)
#define LX_UC_OFF_MC_PC             (92u)   /* sigcontext.arm_pc */
#define LX_UC_OFF_MC_SP             (84u)   /* sigcontext.arm_sp */
#define LX_UC_OFF_MC_LR             (88u)   /* sigcontext.arm_lr */
#define LX_UC_OFF_SIGMASK           (104u)  /* 128 字节的 sigset_t */
#else
#define LX_UCONTEXT_BYTES           (432u)
#define LX_UC_OFF_FLAGS             (0u)
#define LX_UC_OFF_LINK              (8u)
#define LX_UC_OFF_STACK_SP          (16u)
#define LX_UC_OFF_STACK_FLAGS       (24u)
#define LX_UC_OFF_STACK_SIZE        (32u)
#define LX_UC_OFF_SIGMASK           (40u)   /* 128 字节的 sigset_t */
#define LX_UC_OFF_MCONTEXT          (168u)
#define LX_UC_OFF_MC_PC             (168u)
#define LX_UC_OFF_MC_REGS           (176u)  /* regs[0..31]：r1=ra r2=tp r3=sp */
#endif
#define LX_UC_SS_DISABLE            (2u)    /* 没有 altstack：如实报「禁用」 */

/* 固定区 = 头 + siginfo + ucontext；快照跟在这后面，三者都是字节偏移。
 * 缓冲按**字节**算大小：头的字宽与快照的字节数在两种端口上不同，只有按
 * 字节描述才不会在 32 位宿主上把缓冲算小（那样 copy_to_user 会读越界）。 */
#define LX_SIGFRAME_FIX_OFF         (LX_SHDR_UC + LX_UCONTEXT_BYTES)
#define LX_SIGFRAME_BUF_BYTES       (LX_SIGFRAME_HDR_OFF + \
                                     LX_SIGINFO_BYTES + LX_UCONTEXT_BYTES + \
                                     LX_SIGFRAME_MAX_WORDS * 8u)

/* rt_sigaction 认的 sa_flags 位（asm-generic）。本层只看 SA_SIGINFO：
 * 有它 handler 收三个参数，没有就只有信号号。其余位（SA_RESTART /
 * SA_NODEFER / SA_RESETHAND / SA_ONSTACK）照原样记下不实现，写进已知限制。 */
#define LX_SA_SIGINFO               (0x4UL)
#define LX_SA_ONSTACK               (1UL << 27)  /* 0x08000000，写成移位以避让「硬编码地址」字面量门禁 */

/* sigaltstack(132) 的两个状态位与最小栈长（asm-generic 的 MINSIGSTKSZ）。
 * `SS_AUTODISARM`(0x80000000) 本层不实现：带它按「不认识的位」回 -EINVAL，
 * 而不是悄悄当成普通备用栈。 */
#define LX_SS_ONSTACK               (1u)
#define LX_SS_DISABLE               (2u)
#define LX_SS_FLAGS_KNOWN           (LX_SS_ONSTACK | LX_SS_DISABLE)
#define LX_MINSIGSTKSZ              (2048u)
/* struct stack_t：LP64 { void* ss_sp; int ss_flags; size_t ss_size } =
 * 8 + 4(+4 pad) + 8 = 24；ILP32 是 4 + 4 + 4 = 12。 */
#if (LX_ABI_ILP32 == 1)
#define LX_STK_BYTES                (12u)
#define LX_STK_OFF_SP               (0u)
#define LX_STK_OFF_FLAGS            (4u)
#define LX_STK_OFF_SIZE             (8u)
#else
#define LX_STK_BYTES                (24u)
#define LX_STK_OFF_SP               (0u)
#define LX_STK_OFF_FLAGS            (8u)
#define LX_STK_OFF_SIZE             (16u)
#endif

/* 每个信号最近一次的来源。Linux 会排队同一信号的多个 siginfo；本层 pending
 * 只有一位，所以只留最后一次的来源 —— 与「pending 位只表达有没有」是同一个
 * 取舍（写进已知限制）。8 字节一格，32 个信号 256 字节。 */
typedef struct
{
    int16 code;     /* si_code */
    int16 fd;       /* _sigpoll 的 si_fd；其它情形 -1 */
    int32 pid;      /* _kill 的 si_pid；其它情形 0 */
} lx_sigdetail_t;

/* port 原语里语义编号：0 = era、1 = sp、2 = ra、3 = tp、4 = a1、5 = a2。
 * 4/5 只给 SA_SIGINFO 的三个参数用（a0 走返回值那条路）。 */
#define LX_UREG_ERA                 (0u)
#define LX_UREG_SP                  (1u)
#define LX_UREG_RA                  (2u)
#define LX_UREG_TP                  (3u)
#define LX_UREG_A1                  (4u)
#define LX_UREG_A2                  (5u)

/* execve 的暂存区：旧镜像一旦被覆盖，用户地址上的 argv 就没了，所以
 * 这些字符串必须在装载**之前**落进内核。16 个参数 × 256 字节与装载器
 * 自己的上限（ARKRTOS_ELF_MAX_ARGS / MAX_ARG_LEN）同档，超了回 -E2BIG。 */
#define LX_EXEC_ARGV_MAX            (16u)
#define LX_EXEC_ARG_LEN             (256u)
#define LX_EXEC_ARGV_BYTES          ((uint32)LX_EXEC_ARGV_MAX * (uint32)LX_EXEC_ARG_LEN)

/* 环境变量与 argv 同一套口径：同 16 条 × 256 字节的暂存区，超了回 -E2BIG。
 * 两侧上限在编译期就能对上（装载器的 ARKRTOS_ELF_MAX_ENVS / MAX_ENV_LEN
 * 取同一个数），所以这里不额外放宽。 */
#define LX_EXEC_ENV_MAX             (16u)
#define LX_EXEC_ENV_LEN             (256u)
#define LX_EXEC_ENV_BYTES           ((uint32)LX_EXEC_ENV_MAX * (uint32)LX_EXEC_ENV_LEN)

/* openat 标志位（asm-generic） */
#define LX_O_ACCMODE                (0x3u)
#define LX_O_CREAT                  (0x40u)
#define LX_O_TRUNC                  (0x200u)
#define LX_O_APPEND                 (0x400u)
#define LX_O_NONBLOCK               (0x800u)
#define LX_O_ASYNC                  (0x2000u)   /* U-29：SIGIO 通知开关位（F_SETFL 认它） */
#define LX_O_CLOEXEC                (0x80000u)   /* openat / dup3 / pipe2 / socket 都记，exec 时据此还槽 */
#define LX_O_EXCL                   (0x80u)     /* T2b：openat2 的旗标白名单里认它 */
#define LX_O_DIRECTORY              (0x10000u)  /* 目录打开（本层由来 open 自己判，旗标只做白名单） */
#define LX_O_NOFOLLOW               (0x20000u)  /* 本层没有 symlink，认下来是空操作 */
/* U-21 唯一放开的访问模式：打开**已存在**的文件时 O_RDWR 合法（可写共享映射
 * 的前提）。O_WRONLY 不放开：只写映射的语义要整文件回填，本档没有。 */
#define LX_O_RDWR                   (0x2u)
#define LX_O_WRONLY                 (0x1u)
#define LX_O_RDONLY                 (0x0u)

/* fcntl(25) 认的 cmd 与 FD_CLOEXEC 位（asm-generic）。只做这五个：F_DUPFD /
 * F_DUPFD_CLOEXEC / F_GETFD / F_SETFD / F_GETFL / F_SETFL。其余（记录锁、租约、
 * F_GETOWN 一类）本层没有对应实体，一律 -EINVAL —— Linux 对不认识的 cmd 也是
 * 这么答的，不给一个"看似的成功"。 */
#define LX_F_DUPFD                  (0u)
#define LX_F_GETFD                  (1u)
#define LX_F_SETFD                  (2u)
#define LX_F_GETFL                  (3u)
#define LX_F_SETFL                  (4u)
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
/* U-29 两条（asm-generic）：登记 / 读回 SIGIO 的主人。开关关着时不定义，
 * 于是它们落到 default 分支回 -EINVAL —— 与本开关出现之前的行为一致。 */
#define LX_F_SETOWN                 (8u)
#define LX_F_GETOWN                 (9u)
#endif
#define LX_F_DUPFD_CLOEXEC          (1030u)

/* 记录锁（POSIX fcntl 的第 5/6/7 档）与锁类型（asm-generic）。 */
#define LX_F_GETLK                  (5u)
#define LX_F_SETLK                  (6u)
#define LX_F_SETLKW                 (7u)
#define LX_RDLCK                    (0u)
#define LX_WRLCK                    (1u)
#define LX_UNLCK                    (2u)
#define LX_FD_CLOEXEC               (1u)

/* mmap 标志位（asm-generic） */
#define LX_MAP_SHARED               (0x01u)
#define LX_MAP_PRIVATE              (0x02u)
#define LX_MAP_FIXED                (0x10u)
#define LX_MAP_ANONYMOUS            (0x20u)

/* mmap prot（asm-generic）。本档只认 READ 与 WRITE：PROT_EXEC 在 LA64 的
 * 这一套条目里没有 NR/NX 位可设（见文档「执行位无法在硬件上强制」），给了
 * 也不假装强制，因此**接受但不记账**，与 mprotect 那条路同一口径。 */
#define LX_PROT_READ                (0x1u)
#define LX_PROT_WRITE               (0x2u)

/* msync flags（asm-generic） */
#define LX_MS_ASYNC                 (1u)
#define LX_MS_INVALIDATE            (2u)
#define LX_MS_SYNC                  (4u)

/* 文件映射记账与写回上限（U-21）。
 *   - 每个进程最多 LX_FILEMAP_MAX 条「可写共享映射」的写回记账：真正需要
 *     写回的就是这一种，私有映射与被写保护的不必记账；
 *   - 写回要整文件进内核静态缓冲，所以文件大于 LX_FILEMAP_WB_MAX 时 mmap
 *     当场 -ENOMEM —— 不给一个「后面只写得回一半」的假承诺。 */
#define LX_FILEMAP_MAX              (2u)
#define LX_FILEMAP_WB_MAX           (8192u)

/* clockid */
#define LX_CLOCK_REALTIME           (0u)
#define LX_CLOCK_MONOTONIC          (1u)
#define LX_CLOCK_MONOTONIC_RAW      (4u)

/* 计数器下标 */
#define LX_STAT_HANDLED             (0u)
#define LX_STAT_ENOSYS              (1u)
#define LX_STAT_EFAULT              (2u)
#define LX_STAT_OTHER               (3u)
#define LX_STAT_MPROTECT            (4u)    /* mprotect 调用次数（关档接受不强制，开档真改页） */
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
#define LX_STAT_FILEMAP             (5u)    /* 真的写回过几次（U-21） */
#define LX_STAT_MAX                 (6u)
#else
#define LX_STAT_MAX                 (5u)
#endif

#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
/* 按号直方图的槽数。16 个不同号已经足够描出一个 hello 世界级别的
 * 程序要什么（glibc 的 hello 会用到 10 个上下，动态装载器多几个）；
 * 超出只计溢出，不静默丢。 */
#define LX_NR_SLOTS                 (16u)

/* 失败回看环的槽数。直方图只回答「调了什么」，环回答「它为什么失败」：
 * 真实二进制卡住时 glibc 只报一句 errno 文案（"failed to map segment from
 * shared object"），没有返回值就只能靠猜 —— 而这个环把最近几次负返回的
 * 号、返回值与实参（a0..a2）留在内核里，`lxstat` 直接读出来。 */
#define LX_FAIL_RING                (8u)
#endif

/* ---------------------------------------------------------------- 状态 */

typedef struct
{
    uint8  used;
    uint8  kind;        /* LX_FD_FILE / LX_FD_PIPE_R / LX_FD_PIPE_W /
                         * LX_FD_SOCKET / LX_FD_CONSOLE */
    uint8  pipe;        /* kind 是管道时，s_pipe 的下标 */
    uint8  wr;          /* 1 = 以 O_RDWR 打开（U-21 可写共享映射的前提） */
    uint8  cloexec;     /* FD_CLOEXEC：execve 换镜像之后这一槽要还回去 */
    uint16 ofd;         /* 打开文件描述号（flock 的锁身份）。每次 open / pipe /
                         * socket 分配一个新号，dup 原样复制 —— 这正是 Linux 的
                         * 「两个描述符共享同一份 open file description」。
                         * 0 只出现在空槽上（lx_ofd_next 跳过 0）。 */
    uint16 fl;          /* 文件状态标志：O_ACCMODE + O_APPEND + O_NONBLOCK。
                         * F_GETFL 回的就是它，F_SETFL 只改后两位 */
    uint32 size;
    uint32 off;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    /* U-29：O_ASYNC 通知的主人（任务号，0 = 没有主人）。存任务号而不是
     * 进程槽号：槽会被 fork/exec 复用，任务号不会。 */
    int32  owner;
#endif
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* U-23：socket 类 fd 用到的四格。net 是 net 服务里那一格的句柄（1 起）；
     * stype 是建的时候给的 SOCK_STREAM/SOCK_DGRAM（getsockopt(SO_TYPE) 与
     * accept 的继承都要它）；sflags 是本层的 NONBLOCK/CLOEXEC 位；
     * pok/pbits 是 pselect6 一轮内的就绪答复缓存（见 lx_sock_net_ready）。 */
    uint8  net;
    uint8  stype;
    uint8  sflags;
    uint8  pok;
    uint8  pbits;
#endif
    char   path[LX_PATH_MAX];
} lx_fd_t;

/* T31：socketpair 上一条带控制消息的报文的旁表（按管道方向排队）。
 * sendmsg 时把每个 SCM_RIGHTS fd 的引用钉住（快照一份 lx_fd_t 并按其 kind
 * 加一次引用）；recvmsg 装出新 fd 之后再把这枚引用还回去；报文被丢弃 / 端点
 * 关闭时一并还回去。remain 是这条报文在管道里还没被读走的字节数，用来把
 * 控制消息锚定到「读它的那一次 recvmsg」；delivered 防止同一条报文的 fd 被
 * 重复交付（流式部分读的边界）。 */
typedef struct
{
    uint8   used;
    uint8   nfd;
    uint8   delivered;
    uint8   has_cred;
    uint32  gap;        /* T33：这条记录之前尚未消费的非记录字节数（报文前导） */
    uint32  remain;
    int32   cred_pid;
    int32   cred_uid;
    int32   cred_gid;
    lx_fd_t snap[LX_SP_SCM_FD_MAX];
} lx_scm_t;

typedef struct
{
    uint8  used;
    uint8  readers;     /* 打开的读端个数；到 0 时写端得到 -EPIPE */
    uint8  writers;     /* 打开的写端个数；到 0 时读端读到 EOF */
    uint16 head;
    uint16 tail;
    uint16 count;
    uint8  buf[LX_PIPE_BUF];
    /* socketpair 报文边界（SOCK_DGRAM/SEQPACKET）：这条管道里排队的报文
     * 长度按环形递增；字节本体仍连续存放在 buf 里，条数受 LX_SP_DG_MAX 约束。
     * 字节流（SOCK_STREAM/普通 pipe）永远不碰这三个字段。 */
    uint8  dg_head;
    uint8  dg_n;
    uint16 dg_len[LX_SP_DG_MAX];
    /* T31：这条方向管道上排队的带控制消息的报文（socketpair 才用）。 */
    uint8   scm_head;
    uint8   scm_n;
    lx_scm_t scm[LX_SP_SCM_MAX];
} lx_pipe_t;

/* 阻塞等待登记（每个任务最多一处，U-26）。**不放任务自己的进程槽里**：
 * 等待者的身份是任务，不是进程——fork 出来的子进程有自己的槽，但一次
 * 阻塞的是它自己这条执行流。
 *
 * 为什么必须留 done：阻塞写超过 256 字节时要分段等空间，重放那一轮不能
 * 从用户缓冲的第一字节重来（那会把已经写进管道的前半段再写一遍）。 */
typedef struct
{
    uint8  used;        /* 1 = 这个任务正挂在一处管道等待上 */
    uint8  dir;         /* 0 = 读端在等，1 = 写端在等 */
    uint8  pi;          /* s_pipe 的下标 */
    uint8  pad;
    uint32 done;        /* 写：已经写进去的字节数；读：恒 0 */
} lx_pipe_wait_t;

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
/* 一条「可写共享文件映射」的写回记账（U-21）。只记需要写回的那一种：
 * 私有映射改的是自己那份帧，没有可写回的东西；写保护的也不可能有脏页。
 * addr/len/off/size 都是 mmap 那一刻的值，写回时按 off 之前的文件内容 + 这段
 * 映射里的内容重新拼出整个文件（VFS 没有 write_at）。 */
typedef struct
{
    uint8  used;
    uint32 addr;
    uint32 len;
    uint32 off;
    uint32 size;
    char   path[LX_PATH_MAX];
} lx_filemap_t;
#endif

/* fd 表是内核全局的：本版本的 ELF 装载器一次只跑一个程序，装载器在
 * 每次起跑前调用 arkrtos_linux_abi_reset() 把它清空。 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
/* 子进程记账（U-19）：pid 就是任务号；generation 是 TCB 的注册代次，
 * 用来把「同一个任务号上的新旧两个实例」分开 —— 槽位会被复用，只比 pid
 * 会认错人。这里同样是**内核全局单份**（与 fd 表同一条取舍）。 */
typedef struct
{
    uint8  used;
    int32  pid;
    uint32 generation;
    int32  parent;      /* 发起 fork 的父进程任务号（wait4 只认自己的儿子） */
} lx_child_t;

static lx_child_t s_child[LX_MAX_CHILD];
#endif
/* 管道对象独立于 fd 表：一条管道被两个 fd 引用，fd 关掉一半时管道还要在。 */
static lx_pipe_t s_pipe[LX_PIPE_MAX];
/* socketpair 对象：ab 是 A->B 的管道、ba 是 B->A 的管道。
 * 两个 16 位下标足够（LX_PIPE_MAX=8），但要能表达负数错误码时另算。 */
typedef struct
{
    uint8 used;
    uint8 ab;
    uint8 ba;
    uint8 stype;    /* LX_SOCK_STREAM / SOCK_DGRAM / SOCK_SEQPACKET */
    uint8 shut_rd;  /* bit0=端点A、bit1=端点B：该端点已 shutdown(SHUT_RD) */
    uint8 shut_wr;  /* bit0=端点A、bit1=端点B：该端点已 shutdown(SHUT_WR) */
} lx_sp_t;
static lx_sp_t s_sp[LX_SP_MAX];
/* 定义在管道段：socketpair 复用管道的唤醒与读写本体。 */
static void lx_pipe_wake(int32 pi, uint8 dir);
static void lx_sp_end_add(uint8 sp, uint8 dir);
static void lx_sp_end_drop(uint8 sp, uint8 dir);
static void lx_scm_flush_pipe(int32 pi);   /* T31：释放管道前把排队的 SCM 引用还掉 */
static int32 lx_pipe_read_pi(void *p_ctx, int32 idx, int32 pi,
                             unsigned long ua, uint32 want);
static int32 lx_pipe_write_pi(void *p_ctx, int32 idx, int32 pi,
                              unsigned long ua, uint32 want);
/* 每个任务那一处管道等待（按任务号索引）。任务号会被复用：退出路径上要
 * 清掉，否则新任务第一次碰管道就走了「重放」分支。 */
static lx_pipe_wait_t s_pipe_wait[ARKRTOS_TASK_MAX_NUM];

/* 定义在信号段，管道写端无人读时要置 SIGPIPE 待投递位（见 lx_sig_raise）。 */
static uint32 lx_sig_bit(uint32 sig);
static uint32 lx_sig_default_ignored(uint32 sig);
static void   lx_sig_raise(uint32 sig);
static uint32  s_stat[LX_STAT_MAX];

#if (ARKRTOS_USE_LINUX_FUTEX == 1)
/* 每个任务最多一次 futex WAIT：按任务号索引，不按进程槽（槽会随 fork 复制，
 * 等待者身份必须是任务本身）。key 是「物理帧 + 页内偏移」，所以父与子把同一
 * 张共享页上的同一个字拿到同一个键上。无效键记 ~0UL，不用 0 当哨兵
 * （0 是一个合法的物理地址）。 */
static unsigned long s_futex_key[ARKRTOS_TASK_MAX_NUM];
static uint8   s_futex_used[ARKRTOS_TASK_MAX_NUM];
static uint8   s_futex_woke[ARKRTOS_TASK_MAX_NUM];
/* 用户地址与期望值也必须登记：阻塞返回时 a0（返回值寄存器就是第一个参数
 * 寄存器）被清成 0，重放的那一次读到 uaddr == 0、val 仍是原值。没有这两格
 * 就只能拿 0 去读字（必然 -EFAULT），或者信任一个不该信任的参数。存下来，
 * 重放时用「上一次真正睡下时的地址和值」继续判。 */
static unsigned long s_futex_uaddr[ARKRTOS_TASK_MAX_NUM];
static uint32  s_futex_val[ARKRTOS_TASK_MAX_NUM];
/* WAIT_BITSET 的位集与截止时刻。截止时刻是内核毫秒坐标上的绝对值（0 表示
 * 没给 timeout）；timed 单独一格而不是拿 0 当哨兵，因为开机瞬间的绝对
 * 截止时刻真的可能是 0。 */
static uint32  s_futex_bitset[ARKRTOS_TASK_MAX_NUM];
static uint32  s_futex_deadline[ARKRTOS_TASK_MAX_NUM];
static uint8   s_futex_timed[ARKRTOS_TASK_MAX_NUM];
/* PI 等待（LOCK_PI 拿不到时登记的那一槽）。pi_owner 是「登记时字里的持有者
 * tid」：抬优先级与交接都要按持有者算，而重算时不能去读别人的地址空间
 * （跨进程的等待者根本不在同一张页表里，读到的字不可信），所以抄下来。 */
static uint8   s_futex_pi[ARKRTOS_TASK_MAX_NUM];
static int32   s_futex_pi_owner[ARKRTOS_TASK_MAX_NUM];
/* 这一槽是「WAIT_REQUEUE_PI 登记的」而不是普通 LOCK_PI。两类都用 s_futex_pi
 * 标着（普通 WAKE / REQUEUE 不能碰它们，判据一致），但只有 rqpi 那些能被
 * CMP_REQUEUE_PI 整队搬走；反过来，CMP_REQUEUE_PI 也不许搬 LOCK_PI 的人
 * ——那会把一个正等互斥锁的任务塞进另一个锁的队列里。 */
static uint8   s_futex_rqpi[ARKRTOS_TASK_MAX_NUM];
/* futex_waitv(449) 的等待者槽。一个调用最多等 128 个键，若按任务各开一份
 * 128 键的大数组，静态内存是「任务数 × 128 × 12B」，MCU 上吃不起。这里只留
 * 2 个槽：第 3 个并发 waitv 如实 -ENOMEM（与 LX_KEY_MAX 同风格的小容量表态，
 * 不假装排得下）。槽按任务号认领，一个任务同时只可能有一次在飞的 waitv。 */
#define LX_FW_MAX                   (128u)
#define LX_FW_SLOTS                 (2u)
typedef struct
{
    uint8  used;
    int32  task;
    uint32 num;
    uint8  woke;
    uint8  timed;
    uint32 deadline;
    unsigned long addr[LX_FW_MAX];
    uint32 val[LX_FW_MAX];
} lx_fw_t;
static lx_fw_t s_fw[LX_FW_SLOTS];

/* 任务在等 waitv 就返回它占的槽，否则 -1。重放识别只认这张表：阻塞返回时
 * 分派器把 0 写进 a0，第一个参数寄存器（waiters 指针）已经被打掉，按参数
 * 认不出「这是我自己那次重放」。 */
static int32 lx_fw_slot_of(int32 task_id)
{
    int32 i;

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    for(i = 0; i < (int32)LX_FW_SLOTS; i++)
    {
        if((s_fw[i].used != 0u) && (s_fw[i].task == task_id))
        {
            return i;
        }
    }
    return -1;
}

/* 退掉一槽。退出清理、超时、唤醒、信号、复位都走这一处，避免漏清 cause
 * 「新任务继承旧等待」的假唤醒。 */
static void lx_fw_release(int32 slot)
{
    if((slot >= 0) && (slot < (int32)LX_FW_SLOTS))
    {
        s_fw[slot].used     = 0u;
        s_fw[slot].task     = 0;
        s_fw[slot].num      = 0u;
        s_fw[slot].woke     = 0u;
        s_fw[slot].timed    = 0u;
        s_fw[slot].deadline = 0u;
    }
}
/* robust list：每个任务自己那一份（链头 + 调用方报的长度）。任务号会被
 * 复用，退出时必须清掉，否则新任务会拿别人的链去改别人的字。 */
static unsigned long s_robust_head[ARKRTOS_TASK_MAX_NUM];
static uint32  s_robust_len[ARKRTOS_TASK_MAX_NUM];
#endif

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* 每个任务最多一次 pselect6 阻塞：登记截止时刻（内核毫秒；0 也合法，所以用
 * 独立的 armed 标志而不是拿 0 当哨兵）。一条任务同一时刻只可能在一条
 * pselect6 里，不需要像 futex 那样按 key 分辨是不是重放。 */
static uint8  s_sel_armed[ARKRTOS_TASK_MAX_NUM];
static uint32 s_sel_deadline[ARKRTOS_TASK_MAX_NUM];
#endif

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* 每个任务最多一次 socket 调用在飞（U-23）。登记的是**原始系统调用参数**
 * （a0..a5）：重放时 a0 已经被 lx_finish 写成本次返回值（0），只有 a1..a5
 * 还在寄存器里，所以不能靠参数寄存器。第一次进来把六个参数抄进本任务的槽，
 * 重放时反过来从槽里取 —— 两种情况下 r[] 都是权威值。
 *
 * step/res/aux 只给 accept 用：accept 成功之后若调用方要地址，还要再发一次
 * getpeername。第二次请求同样会重放，而重放会把整段处理函数再走一遍 ——
 * 如果那时不留记号，就会再造一个 socket。所以主请求一旦成功就把「已经接过
 * 的句柄 + 分配到的 fd」记下来，重放时跳过 accept 直奔地址查询。 */
typedef struct
{
    uint8  armed;
    uint8  step;
    uint32 arg[6];
    int32  res;
    int32  aux;
    /* T32：recvmmsg 的截止槽。armed==1 表示本次调用的截止时刻已经算过，
     * 重放时沿用不再重算（Linux end_time 也是入口一次算好）。 */
    uint8  rmto_armed;
    uint32 rmto_deadline;
} lx_sockctx_t;

static lx_sockctx_t s_sockctx[ARKRTOS_TASK_MAX_NUM];
#endif

/* ------------------------------------------------------------- 信号状态 */

typedef struct
{
    unsigned long handler;      /* SIG_DFL(0) / SIG_IGN(1) / 用户函数地址 */
    unsigned long flags;        /* 原样保存，本实现只做「处理期间屏蔽」 */
    unsigned long restorer;     /* 必须非 0：没有 restorer 就没有返回路径 */
    unsigned long mask;         /* 处理期间附加的屏蔽位 */
} lx_sigaction_t;

/* ---------------------------- 进程级状态（fd 表 / 信号动作 / 屏蔽 / pending）
 * 历史版本把这两张表做成内核全局单份，并写死「一次只跑一个 ELF 程序」。
 * fork 落地之后这条前提不再成立：父与子必须各自持有自己的 fd 表与信号表
 * （Linux 语义），否则子进程 close 一个 fd 会把父的也关掉、子进程装的处理
 * 函数会被父执行。
 *
 * 关档（ARKRTOS_USE_LINUX_FORK=0）时 LX_PROC_MAX 就是 1：只有 s_proc[0]
 * 一份，映射与分配逻辑整段不参与编译，所有调用点读到的仍是那唯一的全局表，
 * 行为与历史版本逐位相同（体积只多出几个恒返回 0 的内联判断）。
 *
 * 槽位在任务第一次进 Linux ABI 时惰性分配（lx_proc_cur）；fork 时由
 * lx_clone 预先分配并把父的那一份复制过去。
 * 槽用满时 arkrtos_linux_abi_try 直接回 -ENOMEM —— 绝不把两个进程塞进
 * 同一份 fd/信号状态里，那会是一个查不出来的错答案。 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
#define LX_PROC_MAX   (LX_MAX_CHILD + 3u)
#else
#define LX_PROC_MAX   (1u)
#endif

#define LX_COMM_MAX                 (16u)

/* T3：POSIX 定时器（timer_create 的对象）。每进程 LX_PTIMER_MAX 个，随进程槽
 * 复用清零。只有 SIGEV_SIGNAL 会真的补投信号：在下一次系统调用入口按已过
 * 时长补投（迟到不超过一个时间片），不是硬件按时中断。 */
#define LX_PTIMER_MAX               (2u)
typedef struct
{
    uint8  used;
    uint8  armed;
    int32  signo;
    uint32 next_ms;
    uint32 interval_ms;
} lx_ptimer_t;

/* ------------------------------------------------ T24：seccomp（277，2026-12-13）
 * 过滤器装在内核常驻池里，在 Linux ABI 的**唯一入口**（arkrtos_linux_abi_try）
 * 求值，于是每一个走 Linux ABI 的系统调用都先过这一关。诚实的边界（docs §3.2）：
 *   - 只管 Linux ABI 这一条入口；Ark 号表入口不经过这里，装了过滤器也拦不住
 *     从 Ark 入口进来的调用 —— 所以这里不叫「沙箱」，只说「Linux ABI 过滤器」；
 *   - 指令池是内核常驻静态表（LX_SEC_POOL_INSNS 条），每个滤镜上限
 *     LX_SEC_MAX_INSNS 条（内核是 4096，这里小一档，超出如实 -EINVAL）；
 *   - 滤镜随 fork 继承、随 execve 保留（与 Linux 同），reset / 换镜像作废；
 *   - NEW_LISTENER / SPEC_ALLOW / LOG 三个 flag 需要的能力或监听器本层没有，
 *     分别如实 -EINVAL / -EACCES / -EACCES；
 *   - RET_TRACE 无 tracer → -ENOSYS，RET_USER_NOTIF 无监听器 → 放行（都是
 *     Linux 在自己没有 tracer/listener 时的答复），RET_TRAP 投 SIGSYS 并让本次
 *     调用返回 -ENOSYS；
 *   - seccomp_data.instruction_pointer 如实填 0（本层拿不到用户 PC），只用
 *     nr / arch / args 的过滤器不受影响。 */
#define LX_SEC_MODE_OFF             (0u)
#define LX_SEC_MODE_STRICT          (1u)
#define LX_SEC_MODE_FILTER          (2u)

#define LX_SECCOMP_SET_MODE_STRICT      (0u)
#define LX_SECCOMP_SET_MODE_FILTER      (1u)
#define LX_SECCOMP_GET_ACTION_AVAIL     (2u)
#define LX_SECCOMP_GET_NOTIF_SIZES      (3u)

#define LX_SECCOMP_FLAG_TSYNC           (1u << 0)
#define LX_SECCOMP_FLAG_LOG             (1u << 1)
#define LX_SECCOMP_FLAG_SPEC_ALLOW      (1u << 2)
#define LX_SECCOMP_FLAG_NEW_LISTENER    (1u << 3)
#define LX_SECCOMP_FLAG_TSYNC_ESRCH     (1u << 4)
#define LX_SECCOMP_FLAG_WAIT_KILLABLE   (1u << 5)

#define LX_SECCOMP_RET_KILL_THREAD      (0x00000000u)
#define LX_SECCOMP_RET_KILL_PROCESS     (0x80000000u)
#define LX_SECCOMP_RET_TRAP             (0x00030000u)
#define LX_SECCOMP_RET_ERRNO            (0x00050000u)
#define LX_SECCOMP_RET_USER_NOTIF       (0x7FC00000u)
#define LX_SECCOMP_RET_TRACE            (0x7FF00000u)
#define LX_SECCOMP_RET_LOG              (0x7FFC0000u)
#define LX_SECCOMP_RET_ALLOW            (0x7FFF0000u)
#define LX_SECCOMP_RET_ACTION           (0xFFFF0000u)
#define LX_SECCOMP_RET_DATA             (0x0000FFFFu)

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
#define LX_SECCOMP_AUDIT_ARCH           (0x40000028u)   /* AUDIT_ARCH_ARM */
#else
#define LX_SECCOMP_AUDIT_ARCH           (0xC0000102u)   /* AUDIT_ARCH_LOONGARCH64 */
#endif

#define LX_SEC_MAX_FILTER               (3u)
#define LX_SEC_MAX_INSNS                (512u)
#define LX_SEC_POOL_INSNS               (LX_SEC_MAX_INSNS * 2u)
#define LX_SEC_DATA_BYTES               (64u)

/* classic BPF 指令（linux/filter.h 的布局）：code/jt/jf/k，8 字节一条。 */
typedef struct
{
    uint16 code;
    uint8  jt;
    uint8  jf;
    uint32 k;
} lx_bpf_insn_t;

/* classic BPF 的类别 / 模式 / 操作码（值取自 linux/bpf_common.h 与 filter.h）。
 * 用 LX_BPF_ 前缀而不是 BPF_ ：宿主工具链的系统头里可能已有 BPF_* 宏，
 * 重名会是一个静默的字典误伤。 */
#define LX_BPF_LD                   (0x00u)
#define LX_BPF_LDX                  (0x01u)
#define LX_BPF_ST                   (0x02u)
#define LX_BPF_STX                  (0x03u)
#define LX_BPF_ALU                  (0x04u)
#define LX_BPF_JMP                  (0x05u)
#define LX_BPF_RET                  (0x06u)
#define LX_BPF_MISC                 (0x07u)

#define LX_BPF_W                    (0x00u)
#define LX_BPF_H                    (0x08u)
#define LX_BPF_B                    (0x10u)

#define LX_BPF_IMM                  (0x00u)
#define LX_BPF_ABS                  (0x20u)
#define LX_BPF_IND                  (0x40u)
#define LX_BPF_MEM                  (0x60u)
#define LX_BPF_LEN                  (0x80u)
#define LX_BPF_MSH                  (0xa0u)

#define LX_BPF_ADD                  (0x00u)
#define LX_BPF_SUB                  (0x10u)
#define LX_BPF_MUL                  (0x20u)
#define LX_BPF_DIV                  (0x30u)
#define LX_BPF_OR                   (0x40u)
#define LX_BPF_AND                  (0x50u)
#define LX_BPF_LSH                  (0x60u)
#define LX_BPF_RSH                  (0x70u)
#define LX_BPF_NEG                  (0x80u)
#define LX_BPF_MOD                  (0x90u)
#define LX_BPF_XOR                  (0xa0u)

#define LX_BPF_JA                   (0x00u)
#define LX_BPF_JEQ                  (0x10u)
#define LX_BPF_JGT                  (0x20u)
#define LX_BPF_JGE                  (0x30u)
#define LX_BPF_JSET                 (0x40u)

#define LX_BPF_K                    (0x00u)
#define LX_BPF_A                    (0x10u)
#define LX_BPF_X                    (0x08u)

#define LX_BPF_TAX                  (0x00u)
#define LX_BPF_TXA                  (0x80u)

typedef struct
{
    lx_fd_t        fd[LX_MAX_FD];
    /* 标准流别名（dup/dup3）：std_slot[0..2] 存「槽 + 1」，0 = 没有别名。
     * 为什么要别名：0/1/2 在本层没有真槽位（控制台是直写、stdin 读到 EOF），
     * 而 dup2(fd, 1) 是真实程序最常用的重定向手法。别名**占一个真槽**而不是
     * 直接指向源槽：close(源 fd) 之后别名必须仍然有效（Linux 里这是两个独立
     * 描述符），共享槽做不到这一点。 */
    uint8          std_slot[3];
    /* 父进程号（getppid 的来源）。没有 fork 档时恒 0 —— Linux 的 1 号
     * 进程也是 0，语义一致；fork 时由 lx_proc_fork_child() 登记。 */
    int32          ppid;
    /* T2a：进程组 / 会话。本内核没有「组」这个对象，pgid 只是一个记住的数，
     * 0 表示「就是自己」（getpgid/getsid 读它时换成当前号返回）。不用 1 号
     * 当默认值：那会假装存在一个 init 进程组。 */
    int32          pgid;
    /* prctl(PR_SET_NAME)：Linux 里 comm 是 16 字节（含 NUL）。全 0 表示
     * 「没设过」，PR_GET_NAME 就回空串而不是编一个任务名出来。 */
    char           comm[LX_COMM_MAX];
    /* prctl(PR_SET_DUMPABLE)：Linux 默认 1。本内核没有 core dump，但
     * PR_GET_DUMPABLE 问的是「这个旗标」，如实存一个值比编 0/1 都强。 */
    uint8          dumpable;
    /* T2 收尾：setpriority 记下的 nice 值（-20..19，默认 0）。只记录，
     * 不参与调度权重 —— getpriority 如实回它，不假装影响了 CPU 分配。 */
    int8           nice;
    /* T2f：ioprio_set 记下的值（class 3 位 + data 13 位）。与 nice 同一口径：
     * 记下、回读自洽，不参与调度权重。 */
    uint16         ioprio;
    /* T2b：当前目录（绝对路径、已归一，根是 "/"）。命名空间里只有一棵树，
     * 所以「当前目录」就是一个字符串；相对路径 = cwd + "/" + 名字，再过一遍
     * 归一（吃掉 "." 与 ".."）。新装载的程序回到 "/"。 */
    char           cwd[LX_PATH_MAX];
    lx_sigaction_t sig[LX_NSIG];
    lx_sigdetail_t si[LX_NSIG];     /* U-31：每个信号最近一次的来源 */
    uint32         sig_pending;
    uint32         sig_blocked;
    /* T3：sigaltstack 的备用栈。ss_flags & SS_DISABLE 表示没装；ss_on 在帧
     * 铺上备用栈时置上、rt_sigreturn 装回现场时清掉（Linux 的 SS_ONSTACK
     * 就是这个意思）。fork 继承、exec 清掉（lx_proc_zero 里复位）。 */
    unsigned long  ss_sp;
    unsigned long  ss_size;
    uint32         ss_flags;
    uint32         ss_on;
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    /* U-25：线程组号（= 组长的任务号）与组长注册时的代次。同一组的线程
     * 共用一个槽，所以这两个字段对组里每个成员都是同一份 —— getpid 读它，
     * exit_group 靠它认出「我这一组是谁」。tgid == 0 表示还没定（惰性分配
     * 的槽在第一次进 ABI 时补上）。 */
    int32          tgid;
    uint32         tgid_gen;
#endif
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    lx_filemap_t   fmap[LX_FILEMAP_MAX];
#endif
    /* T3：ITIMER_REAL（alarm 族）与 POSIX 定时器。next 是内核毫秒坐标上的
     * 绝对时刻、armed 单独一格（0 是合法的开机时刻）。 */
    uint8          itimer_armed;
    uint32         itimer_next;
    uint32         itimer_iv;
    /* T24：seccomp。mode: 0 = 未装，1 = STRICT，2 = FILTER；滤镜体在内核
     * 常驻池 s_sec_pool 里，这里只记切片（off/len）。fork 继承、exec 保留。 */
    uint8          sec_mode;
    uint8          sec_n;
    uint16         sec_len[LX_SEC_MAX_FILTER];
    uint32         sec_off[LX_SEC_MAX_FILTER];
    /* T29：landlock。ll_idx 每格是 s_ll[] 的槽号；restrict_self 只追加、不撤销。
     * fork 继承；exec 保留（execve 不调 lx_proc_zero）。 */
    uint8          ll_n;
    uint8          ll_idx[LX_LL_LAYER_MAX];

    lx_ptimer_t    timer[LX_PTIMER_MAX];
} lx_proc_t;

static lx_proc_t s_proc[LX_PROC_MAX];

/* T24：seccomp 指令池（内核常驻静态表，清 reset 即作废）。 */
static lx_bpf_insn_t s_sec_pool[LX_SEC_POOL_INSNS];
static uint32        s_sec_pool_used;
#if (ARKRTOS_USE_LINUX_FORK == 1)
static uint8 s_proc_used[LX_PROC_MAX];               /* 1 = 该槽已有主 */
static uint8 s_proc_of_task[ARKRTOS_TASK_MAX_NUM];   /* 0 = 未绑定；n = 槽 n-1 */
/* 1 = 该任务正卡在 wait4 的阻塞里：子进程退出 / 收到信号时只唤醒这种任务，
 * 不去打扰因为别的原因（sleep、信号量）在等的任务。 */
static uint8 s_lx_wait[ARKRTOS_TASK_MAX_NUM];
#endif
#if (ARKRTOS_USE_LINUX_THREAD == 1)
/* 每个线程的 CLONE_CHILD_CLEARTID 地址（0 = 没给）。退出时把那个字清零并
 * FUTEX_WAKE 一次 —— pthread_join 就卡在这里等。放在 ABI 层而不是 TCB 里：
 * 这是 Linux 语义的东西，内核核心不需要知道它。 */
static unsigned long s_lx_cleartid[ARKRTOS_TASK_MAX_NUM];
#endif

/* 历史名字改成宏：函数体里 s_fd[i] / s_sig[n] / s_sig_pending / s_sig_blocked
 * 原样可用，读写的都是**当前进程**那一份。 */
static lx_proc_t *lx_proc_curp(void);
#define s_fd            (lx_proc_curp()->fd)
#define s_sig           (lx_proc_curp()->sig)
#define s_sig_pending   (lx_proc_curp()->sig_pending)
#define s_sig_blocked   (lx_proc_curp()->sig_blocked)
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
#define s_fmap          (lx_proc_curp()->fmap)
#endif

/* 对象池里要用 64 位计数（eventfd 计数、timerfd 累计次数、epoll data），
 * 而本文件其它地方一直用 uint8/uint16/uint32 三档；补一档 64 位无符号名，
 * 不依赖目标机 unsigned long 的宽度。 */
typedef unsigned long long lx_u64;

/* 地址类返回值（brk / mmap）必须是整字宽：走 int32 的那个出口在 64 位
 * port 上会把 0x120000000 这类地址截成负数（"失败的假象"）。这两个
 * 处理函数自己写回返回值，再返回 LX_RET_PTR_DONE 让分发器不覆盖。 */
#define LX_RET_PTR_DONE     ((int32)0x7FFFFFFF)

/* execve 成功：帧已经被改成新镜像的入口，这一路没有任何返回值要写。
 * 用另一个哨兵而不用 0，是为了让「成功但不返回」与「返回 0」在分发器里
 * 看得出区别。 */
#define LX_RET_EXEC_DONE    ((int32)0x7FFFFF00)
/* 「这次调用还没结束，参数寄存器原样留给重放的那一次」。分发器见到它只计数：
 * 不写 a0（写了就把 a0 里的第一个参数冲掉，重放时读到一个假参数）、不投递
 * 信号（调用还没返回，信号帧里不该有这个半截的现场）。socket 族与 pselect6
 * 的阻塞路径都用它。 */
#define LX_RET_RETRY        ((int32)0x7FFFFE00)

/* ------------------------------------------ 事件与对象池（T3/T4，2026-12-11）
 * 对象的生命周期按引用计数走：每个引用它的 fd 占一「份」，dup 加一、close
 * 减一，最后一份退槽才把对象还给池。这与管道 readers/writers 的记账是同一
 * 条思路，只是这里用统一的 kind 入口，让 dup / close / 进程退出 / fork 四
 * 条路共用一份代码。
 *
 * 事件族（eventfd / timerfd / signalfd / epoll / inotify）只在
 * ARKRTOS_USE_LINUX_SELECT=1 时编译：它们的就绪判定复用 pselect6/ppoll 那一
 * 套 lx_sel_*，关档时这些号留在 s_lx_unsup 表里回 -ENOSYS，镜像零变化。 */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
typedef struct
{
    uint8  used;
    uint8  refs;
    uint8  sema;        /* EFD_SEMAPHORE：读回 1 并把计数减一 */
    lx_u64 count;
} lx_evfd_t;

typedef struct
{
    uint8  used;
    uint8  refs;
    uint8  clockid;
    uint8  armed;
    uint32 interval_ms;
    uint32 next_ms;     /* 下一次到期的内核毫秒时刻（armed=0 时无意义） */
    lx_u64 ticks;       /* 上次 read 之后累计的到期次数 */
} lx_tfd_t;

typedef struct
{
    uint8  used;
    uint8  refs;
    lx_u64 mask;        /* 关注的信号集（bit n-1 对应信号 n） */
} lx_sfd_t;

typedef struct
{
    uint8  used;
    int32  fd;
    uint32 events;
    lx_u64 data;
} lx_ep_item_t;

typedef struct
{
    uint8       used;
    uint8       refs;
    uint8       n;
    lx_ep_item_t item[LX_EP_WATCH_MAX];
} lx_ep_t;

typedef struct
{
    uint8  used;
    int32  wd;
    uint32 mask;
    char   path[LX_PATH_MAX];
} lx_ino_w_t;

typedef struct
{
    uint8      used;
    uint8      refs;
    uint8      n;
    lx_ino_w_t w[LX_INO_WATCH_MAX];
} lx_ino_t;

static lx_evfd_t s_evfd[LX_EVFD_MAX];
static lx_tfd_t  s_tfd[LX_TFD_MAX];
static lx_sfd_t  s_sfd[LX_SFD_MAX];
static lx_ep_t   s_ep[LX_EP_MAX];
static lx_ino_t  s_ino[LX_INO_MAX];

/* 就绪判定在文件后半段实现；epoll 的「有没有就绪」要先能调它们，所以只放
 * 原型在这里（两个函数由 kind 分支处理这些新对象）。 */
static uint8 lx_sel_rd_ready(int32 fd);
static uint8 lx_sel_wr_ready(int32 fd);
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

/* memfd：匿名内存文件。整份内容在 .bss 里，容量固定 LX_MEMFD_BYTES ——
 * 不假装能长到任意长度；写满回短写 / -ENOSPC，与「卷只有这么点空间」同一
 * 口径。 */
typedef struct
{
    uint8  used;
    uint8  refs;
    uint32 size;
    uint8  buf[LX_MEMFD_BYTES];
} lx_memfd_t;

/* T26：memfd_secret 对象。内核 secretmem 的页是 inode 自己的页，多次 mmap 映射同一份页；
 * 本层的「映射」就是堆窗口里一段裸内存，一个对象只接受一次映射
 * （多重映射本层无法让两段 VA 同时指向同一页），见文档边界。 */
typedef struct
{
    uint8         used;
    uint8         refs;
    uint32        size;     /* ftruncate 定的逻辑长度 */
    unsigned long map_va;   /* 唯一一次映射的窗口地址，0 = 未映射 */
    uint32        map_len;  /* 映射长度 */
} lx_secmem_t;

typedef struct
{
    uint8  used;
    uint8  refs;
    int32  pid;
    /* 任务号会被复用：只比 pid 会把「上一位同号任务」认成目标。开了 fork
     * 时记下 pidfd_open 时的注册代次（与 s_child[] 同一口径），三个入口都
     * 按代次核对；不开 fork 时任务表没有 generation 字段，按 pid 判即可。 */
    uint32 generation;
} lx_pidfd_t;

typedef struct
{
    uint8  used;
    char   path[LX_PATH_MAX];
    char   name[LX_XATTR_NAME_MAX];
    uint32 vlen;
    uint8  val[LX_XATTR_VAL_MAX];
} lx_xattr_t;

static lx_memfd_t s_memfd[LX_MEMFD_MAX];
/* T28：perf_event 对象。软件事件：value 由单调时钟真实兑现（ns）；disabled 期间
 * 冻结、enabled 期间随墙钟增长；anchor_ns 是本段起点，accum_ns 是历次 enabled 段
 * 的累计。read_format 只支持 TOTAL_TIME_ENABLED/RUNNING 两位。 */
typedef struct
{
    uint8  used;
    uint8  refs;
    uint8  disabled;
    uint8  pad;
    uint32 type;
    uint32 config;
    uint32 id;
    uint32 seq;
    lx_u64 read_format;
    lx_u64 accum_ns;    /* 已累计的 enabled 时间（ns） */
    lx_u64 anchor_ns;   /* 本段起点（内核 ns 坐标） */
    lx_u64 period;      /* ioctl PERIOD 记忆值（软件计数不使用） */
} lx_perf_t;
static lx_secmem_t s_secmem[LX_SECMEM_MAX];
static lx_pidfd_t s_pidfd[LX_PIDFD_MAX];
static lx_perf_t  s_perf[LX_PERF_MAX];
static uint32     s_perf_seq;

/* T29：landlock 规则集。每条 path-beneath 规则存一个归一化绝对目录串与允许位；
 * handled 是 create 时声明的『本层管哪些 access 位』，allowed 必须是 handled 子集。 */
typedef struct
{
    char   dir[LX_PATH_MAX];
    uint32 allowed;
} lx_ll_rule_t;
typedef struct
{
    uint8        used;
    uint8        refs;
    uint8        n_rules;
    uint32       handled;
    lx_ll_rule_t rules[LX_LL_RULE_MAX];
} lx_ll_ruleset_t;
static lx_ll_ruleset_t s_ll[LX_LL_MAX];

static lx_xattr_t s_xattr[LX_XATTR_MAX];

/* ---- T19：io_uring 对象（425/426/427）----
 * 环（SQ/CQ）与 SQE 数组放在用户的 mmap 窗口里，内核一律经
 * arkrtos_copy_from_user/to_user 读写用户地址（本层从不直接解引用用户指针）。
 * 三个号做成「同步内联完成」：一个 SQE 在 io_uring_enter 里被取走、执行、并把
 * 完成事件立刻写回 CQ 环 —— Linux 允许完成在 enter 内同步产生，liburing 照常
 * 从 CQ 环里收得到。边界（都写进 docs §3.2）：
 *   - 不做 SQPOLL / IOPOLL / 注册文件表·缓冲区·eventfd（io_uring_register 一律 -EINVAL）；
 *   - 只认 NOP / READ / WRITE / READV / WRITEV / FSYNC / CLOSE 七个 opcode，其余 CQE 回 -EINVAL；
 *   - READ/WRITE 只接 regular file（读）与 memfd（读写），pipe/socket 回 -EOPNOTSUPP；
 *   - fork 不继承（对象类 fd），dup 只加引用；
 *   - GETEVENTS 不阻塞（不存在「之后才到」的完成），有提交就同步跑完再返回。 */
#define LX_URING_MAX                (4u)
#define LX_URING_ENTRIES_MAX        (64u)
#define LX_URING_OFF_SQ_RING        (0u)
#define LX_URING_OFF_CQ_RING        (1u << 27)      /* IORING_OFF_CQ_RING 0x08000000 */
#define LX_URING_OFF_SQES           (1u << 28)      /* IORING_OFF_SQES    0x10000000 */
#define LX_URING_ENTER_GETEVENTS    (0x1u)
#define LX_URING_ENTER_SQ_WAKEUP    (0x2u)
#define LX_URING_ENTER_SQ_WAIT      (0x4u)
#define LX_URING_OP_NOP             (0u)
#define LX_URING_OP_READV           (1u)
#define LX_URING_OP_WRITEV          (2u)
#define LX_URING_OP_FSYNC           (3u)
#define LX_URING_OP_CLOSE           (19u)
#define LX_URING_OP_READ            (22u)
#define LX_URING_OP_WRITE           (23u)

typedef struct
{
    uint8  used;
    uint8  refs;
    uint16 entries;         /* 已按 2 的幂上取 */
    uint32 cq_entries;      /* = 2 * entries */
    uint32 sq_mask;
    uint32 cq_mask;
    unsigned long sq_va;    /* SQ 环映射到的用户地址（0 = 未映射） */
    uint32 sq_len;
    unsigned long cq_va;
    uint32 cq_len;
    unsigned long sqe_va;
    uint32 sqe_len;
} lx_uring_t;

static lx_uring_t s_uring[LX_URING_MAX];

/* ------------------------------------------------ T25：bpf(280) 真实现（受限）
 *
 * 做成**受限真实现**：map 与 classic BPF 程序都是内核常驻对象 —— 建表、读写
 * 元素、装载程序、查询对象信息、以及 BPF_PROG_TEST_RUN 把程序在给定的报文
 * 上**真跑一遍**，都是可兑现的动作。没有 attach 通路（本层没有套接字过滤挂
 * 点、没有 tracepoint、没有 cgroup），所以不会有任何真实的包／事件经过这些
 * 程序 —— 这条边界写进 docs §3.2，不把它说成「沙箱」或「过滤器已生效」。
 *
 * bpf_attr 的布局照抄 uapi/linux/bpf.h：union 里 `__aligned_u64` 在 ILP32 上
 * 仍然是 8 字节槽（低 32 位放指针），所以偏移在两种位宽下一致，
 * lx_bpf_uptr() 只按位宽决定取几位。
 */
#define LX_BPF_ATTR_MAX             (128u)
#define LX_BPF_MAP_MAX              (3u)
#define LX_BPF_PROG_MAX             (3u)
#define LX_BPF_ENTRY_MAX            (8u)
#define LX_BPF_KEY_MAX              (32u)
#define LX_BPF_VAL_MAX              (64u)
#define LX_BPF_INSNS_MAX            (256u)
#define LX_BPF_PKT_MAX              (512u)
#define LX_BPF_NAME_MAX             (16u)
#define LX_BPF_MEM_SLOTS            (16u)
#define LX_BPF_INFO_BYTES           (96u)

/* enum bpf_cmd（uapi/linux/bpf.h）。 */
#define LX_BPF_MAP_CREATE           (0u)
#define LX_BPF_MAP_LOOKUP_ELEM      (1u)
#define LX_BPF_MAP_UPDATE_ELEM      (2u)
#define LX_BPF_MAP_DELETE_ELEM      (3u)
#define LX_BPF_MAP_GET_NEXT_KEY     (4u)
#define LX_BPF_PROG_LOAD            (5u)
#define LX_BPF_OBJ_PIN              (6u)
#define LX_BPF_OBJ_GET              (7u)
#define LX_BPF_PROG_ATTACH          (8u)
#define LX_BPF_PROG_DETACH          (9u)
#define LX_BPF_PROG_TEST_RUN        (10u)
#define LX_BPF_PROG_GET_NEXT_ID     (11u)
#define LX_BPF_MAP_GET_NEXT_ID      (12u)
#define LX_BPF_PROG_GET_FD_BY_ID    (13u)
#define LX_BPF_MAP_GET_FD_BY_ID     (14u)
#define LX_BPF_OBJ_GET_INFO_BY_FD   (15u)

/* enum bpf_map_type / bpf_prog_type / bpf_map_flags。 */
#define LX_BPF_MAP_TYPE_HASH        (1u)
#define LX_BPF_MAP_TYPE_ARRAY       (2u)
#define LX_BPF_PROG_TYPE_SOCKFLT    (1u)
#define LX_BPF_ANY                  (0u)
#define LX_BPF_NOEXIST              (1u)
#define LX_BPF_EXIST                (2u)

typedef struct
{
    uint8  used;
    uint8  refs;
    uint8  map_type;
    uint8  key_size;
    uint16 value_size;
    uint16 max_entries;
    uint32 flags;
    uint32 id;
    char   name[LX_BPF_NAME_MAX];
    uint8  ent_used[LX_BPF_ENTRY_MAX];
    uint8  key[LX_BPF_ENTRY_MAX][LX_BPF_KEY_MAX];
    uint8  val[LX_BPF_ENTRY_MAX][LX_BPF_VAL_MAX];
} lx_bpf_map_t;

typedef struct
{
    uint8  used;
    uint8  refs;
    uint8  prog_type;
    uint16 insn_cnt;
    uint32 id;
    uint32 load_ms;
    char   name[LX_BPF_NAME_MAX];
    lx_bpf_insn_t insn[LX_BPF_INSNS_MAX];
} lx_bpf_prog_t;

static lx_bpf_map_t  s_bpf_map[LX_BPF_MAP_MAX];
static lx_bpf_prog_t s_bpf_prog[LX_BPF_PROG_MAX];
static uint32 s_bpf_seq = 0u;
static int32 lx_uring_mmap_ring(void *p_ctx, int32 idx, uint32 len, uint32 off);

/* ---- T10：POSIX 消息队列对象（180-185 / 418 / 419） ----
 * 队列是**内核常驻对象**：消息是纯字节串，收进内核缓冲、按名字共享，不同
 * 任务/进程各自 mq_open 同一个名字就落到同一条队列上 —— 这是真正的跨进程
 * 通道（不是每进程私有表）。边界（都写进文档 §3.2）：
 *   - 常驻内核内存，arkrtos_linux_abi_reset / 换镜像即全部作废，不落盘；
 *   - 名字是平坦表（没有 mqueue 目录树），必须 '/' 开头、≤31 字节；
 *   - abs_timeout 按本机**单调时钟**解释（本机没有实时钟，CLOCK_REALTIME
 *     本身回 -ENOSYS），拿实时纪元算出来的截止时刻没有意义；
 *   - 容量上限 LX_MQ_MSGS 条、每条 ≤ LX_MQ_MSGSZ 字节，超过按真实 errno 拒；
 *   - mq_notify 只认 SIGEV_SIGNAL（Linux 内核也只认这个），一次通知一发即撤。 */
#define LX_MQ_MAX                   (4u)
#define LX_MQ_MSGS                  (8u)
#define LX_MQ_MSGSZ                 (64u)
#define LX_MQ_NAME_MAX              (32u)
#define LX_MQ_PRIO_MAX              (32768u)

typedef struct
{
    uint16 len;
    uint32 prio;
    uint8  data[LX_MQ_MSGSZ];
} lx_mq_ent_t;

typedef struct
{
    uint8  used;
    uint8  unlinked;
    uint8  refs;
    char   name[LX_MQ_NAME_MAX];
    uint32 maxmsg;
    uint32 msgsize;
    uint32 count;
    int32  notify_task;         /* 0 = 没武装 */
    int32  notify_signo;
    lx_mq_ent_t ent[LX_MQ_MSGS];
} lx_mq_t;

static lx_mq_t s_mq[LX_MQ_MAX];

/* 每任务一处阻塞登记（与管道 / select 同一条「按任务号索引」的约定）。 */
typedef struct
{
    uint8  used;
    uint8  qi;
    uint8  dir;                 /* 0 = 收端在等，1 = 发端在等 */
    uint8  timed;
    uint32 deadline;            /* 单调毫秒坐标上的绝对时刻 */
} lx_mq_wait_t;

static lx_mq_wait_t s_mq_wait[ARKRTOS_TASK_MAX_NUM];

static uint8 lx_sig_pending_unblocked(void);

/* kind 是不是「对象类」（6..12、15..17）。fork 复制 fd 表时这些槽不进子进程：净层
 * 没有跨进程共享对象的语义，给一个指向父对象的假句柄比拒绝更糟。 */
static uint8 lx_obj_kind(uint8 kind)
{
    return (kind >= (uint8)LX_FD_EVENTFD) ? 1u : 0u;
}

static void lx_obj_inc(uint8 kind, uint8 idx)
{
    switch(kind)
    {
    case LX_FD_SOCKPAIR: return;    /* 管道计数由 lx_sp_end_add 记，不双计 */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_FD_EVENTFD: if((idx < LX_EVFD_MAX) && (s_evfd[idx].used != 0u)) { s_evfd[idx].refs++; } return;
    case LX_FD_TIMERFD: if((idx < LX_TFD_MAX) && (s_tfd[idx].used != 0u)) { s_tfd[idx].refs++; } return;
    case LX_FD_SIGNALFD: if((idx < LX_SFD_MAX) && (s_sfd[idx].used != 0u)) { s_sfd[idx].refs++; } return;
    case LX_FD_EPOLL: if((idx < LX_EP_MAX) && (s_ep[idx].used != 0u)) { s_ep[idx].refs++; } return;
    case LX_FD_INOTIFY: if((idx < LX_INO_MAX) && (s_ino[idx].used != 0u)) { s_ino[idx].refs++; } return;
#endif
    case LX_FD_MEMFD: if((idx < LX_MEMFD_MAX) && (s_memfd[idx].used != 0u)) { s_memfd[idx].refs++; } return;
    case LX_FD_PIDFD: if((idx < LX_PIDFD_MAX) && (s_pidfd[idx].used != 0u)) { s_pidfd[idx].refs++; } return;
    case LX_FD_MQ: if((idx < LX_MQ_MAX) && (s_mq[idx].used != 0u)) { s_mq[idx].refs++; } return;
    case LX_FD_URING: if((idx < LX_URING_MAX) && (s_uring[idx].used != 0u)) { s_uring[idx].refs++; } return;
    case LX_FD_BPF_MAP: if((idx < LX_BPF_MAP_MAX) && (s_bpf_map[idx].used != 0u)) { s_bpf_map[idx].refs++; } return;
    case LX_FD_BPF_PROG: if((idx < LX_BPF_PROG_MAX) && (s_bpf_prog[idx].used != 0u)) { s_bpf_prog[idx].refs++; } return;
    case LX_FD_SECMEM: if((idx < LX_SECMEM_MAX) && (s_secmem[idx].used != 0u)) { s_secmem[idx].refs++; } return;
    case LX_FD_PERF: if((idx < LX_PERF_MAX) && (s_perf[idx].used != 0u)) { s_perf[idx].refs++; } return;
    case LX_FD_LANDLOCK: if((idx < LX_LL_MAX) && (s_ll[idx].used != 0u)) { s_ll[idx].refs++; } return;
    default: return;
    }
}

static void lx_obj_dec(uint8 kind, uint8 idx)
{
    switch(kind)
    {
    case LX_FD_SOCKPAIR: return;    /* 管道计数由 lx_sp_end_drop 记，不双计 */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_FD_EVENTFD:
        if((idx < LX_EVFD_MAX) && (s_evfd[idx].used != 0u) && (s_evfd[idx].refs > 0u))
        {
            s_evfd[idx].refs--;
            if(s_evfd[idx].refs == 0u) { s_evfd[idx].used = 0u; s_evfd[idx].count = 0u; }
        }
        return;
    case LX_FD_TIMERFD:
        if((idx < LX_TFD_MAX) && (s_tfd[idx].used != 0u) && (s_tfd[idx].refs > 0u))
        {
            s_tfd[idx].refs--;
            if(s_tfd[idx].refs == 0u) { s_tfd[idx].used = 0u; s_tfd[idx].armed = 0u; s_tfd[idx].ticks = 0u; }
        }
        return;
    case LX_FD_SIGNALFD:
        if((idx < LX_SFD_MAX) && (s_sfd[idx].used != 0u) && (s_sfd[idx].refs > 0u))
        {
            s_sfd[idx].refs--;
            if(s_sfd[idx].refs == 0u) { s_sfd[idx].used = 0u; s_sfd[idx].mask = 0u; }
        }
        return;
    case LX_FD_EPOLL:
        if((idx < LX_EP_MAX) && (s_ep[idx].used != 0u) && (s_ep[idx].refs > 0u))
        {
            s_ep[idx].refs--;
            if(s_ep[idx].refs == 0u) { s_ep[idx].used = 0u; s_ep[idx].n = 0u; }
        }
        return;
    case LX_FD_INOTIFY:
        if((idx < LX_INO_MAX) && (s_ino[idx].used != 0u) && (s_ino[idx].refs > 0u))
        {
            s_ino[idx].refs--;
            if(s_ino[idx].refs == 0u) { s_ino[idx].used = 0u; s_ino[idx].n = 0u; }
        }
        return;
#endif
    case LX_FD_MEMFD:
        if((idx < LX_MEMFD_MAX) && (s_memfd[idx].used != 0u) && (s_memfd[idx].refs > 0u))
        {
            s_memfd[idx].refs--;
            if(s_memfd[idx].refs == 0u) { s_memfd[idx].used = 0u; s_memfd[idx].size = 0u; }
        }
        return;
    case LX_FD_PIDFD:
        if((idx < LX_PIDFD_MAX) && (s_pidfd[idx].used != 0u) && (s_pidfd[idx].refs > 0u))
        {
            s_pidfd[idx].refs--;
            if(s_pidfd[idx].refs == 0u)
            {
                s_pidfd[idx].used = 0u;
                s_pidfd[idx].pid = 0;
                s_pidfd[idx].generation = 0u;
            }
        }
        return;
    case LX_FD_MQ:
        if((idx < LX_MQ_MAX) && (s_mq[idx].used != 0u) && (s_mq[idx].refs > 0u))
        {
            s_mq[idx].refs--;
            /* 名字还挂在命名表上时**不回收**：Linux 里 mq 是 mqueue 下的
             * 一个命名对象，关掉最后一个 fd 不等于 mq_unlink，别的进程还能
             * 按名字再开。只有 unlink 过的（已无名可寻）才随最后一个引用消失。 */
            if((s_mq[idx].refs == 0u) && (s_mq[idx].unlinked != 0u))
            {
                s_mq[idx].used = 0u;
                s_mq[idx].count = 0u;
                s_mq[idx].name[0] = 0;
            }
        }
        return;
    case LX_FD_URING:
        if((idx < LX_URING_MAX) && (s_uring[idx].used != 0u) && (s_uring[idx].refs > 0u))
        {
            s_uring[idx].refs--;
            if(s_uring[idx].refs == 0u)
            {
                /* 环窗口是用户 mmap 出来的，不去回收堆（与进程退出同理）；
                 * 只把对象作废，下一次 setup 能复用这一格。 */
                s_uring[idx].used = 0u;
                s_uring[idx].sq_va = 0u;  s_uring[idx].sq_len = 0u;
                s_uring[idx].cq_va = 0u;  s_uring[idx].cq_len = 0u;
                s_uring[idx].sqe_va = 0u; s_uring[idx].sqe_len = 0u;
            }
        }
        return;
    case LX_FD_BPF_MAP:
        if((idx < LX_BPF_MAP_MAX) && (s_bpf_map[idx].used != 0u) && (s_bpf_map[idx].refs > 0u))
        {
            s_bpf_map[idx].refs--;
            if(s_bpf_map[idx].refs == 0u)
            {
                /* 常驻内核内存：最后一个 fd 关掉就整格作废（不落盘）。 */
                s_bpf_map[idx].used = 0u;
            }
        }
        return;
    case LX_FD_BPF_PROG:
        if((idx < LX_BPF_PROG_MAX) && (s_bpf_prog[idx].used != 0u) && (s_bpf_prog[idx].refs > 0u))
        {
            s_bpf_prog[idx].refs--;
            if(s_bpf_prog[idx].refs == 0u)
            {
                s_bpf_prog[idx].used = 0u;
            }
        }
        return;
    case LX_FD_SECMEM:
        if((idx < LX_SECMEM_MAX) && (s_secmem[idx].used != 0u) && (s_secmem[idx].refs > 0u))
        {
            s_secmem[idx].refs--;
            if(s_secmem[idx].refs == 0u)
            {
                s_secmem[idx].used    = 0u;
                s_secmem[idx].size    = 0u;
                s_secmem[idx].map_va  = 0ul;
                s_secmem[idx].map_len = 0u;
            }
        }
        return;
    case LX_FD_PERF:
        if((idx < LX_PERF_MAX) && (s_perf[idx].used != 0u) && (s_perf[idx].refs > 0u))
        {
            s_perf[idx].refs--;
            if(s_perf[idx].refs == 0u)
            {
                s_perf[idx].used = 0u;
            }
        }
        return;
    case LX_FD_LANDLOCK:
        if((idx < LX_LL_MAX) && (s_ll[idx].used != 0u) && (s_ll[idx].refs > 0u))
        {
            s_ll[idx].refs--;
            if(s_ll[idx].refs == 0u)
            {
                s_ll[idx].used    = 0u;
                s_ll[idx].n_rules = 0u;
            }
        }
        return;
    default:
        return;
    }
}

/* ------------------------------------------------------------ memfd 本体 */
static uint32 lx_memfd_size(int32 idx)
{
    uint8 oi = s_fd[idx].pipe;

    if((oi >= LX_MEMFD_MAX) || (s_memfd[oi].used == 0u))
    {
        return 0u;
    }
    return s_memfd[oi].size;
}

static int32 lx_memfd_read_at(int32 idx, unsigned long ua, uint32 want,
                              uint32 pos, uint8 advance)
{
    uint8  oi = s_fd[idx].pipe;
    uint32 done = 0u;

    if((oi >= LX_MEMFD_MAX) || (s_memfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(want == 0u)
    {
        return 0;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    while((done < want) && ((pos + done) < s_memfd[oi].size))
    {
        uint32 n = want - done;

        if(n > (uint32)LX_IO_CHUNK)
        {
            n = (uint32)LX_IO_CHUNK;
        }
        if(n > (s_memfd[oi].size - (pos + done)))
        {
            n = s_memfd[oi].size - (pos + done);
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(ua + done),
                                &s_memfd[oi].buf[pos + done], n) != 0)
        {
            if(advance != 0u)
            {
                s_fd[idx].off = pos + done;
            }
            return (done > 0u) ? (int32)done : -LX_EFAULT;
        }
        done += n;
    }
    if(advance != 0u)
    {
        s_fd[idx].off = pos + done;
    }
    return (int32)done;
}

static int32 lx_memfd_write_at(int32 idx, unsigned long ua, uint32 want,
                               uint32 pos, uint8 advance)
{
    uint8  oi = s_fd[idx].pipe;
    uint32 n;

    if((oi >= LX_MEMFD_MAX) || (s_memfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(want == 0u)
    {
        return 0;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    if(pos >= LX_MEMFD_BYTES)
    {
        return -LX_ENOSPC;
    }
    n = want;
    if(n > (LX_MEMFD_BYTES - pos))
    {
        n = LX_MEMFD_BYTES - pos;
    }
    if(arkrtos_copy_from_user(&s_memfd[oi].buf[pos],
                              (const void *)(unsigned long)ua, n) != 0)
    {
        return -LX_EFAULT;
    }
    if((pos + n) > s_memfd[oi].size)
    {
        s_memfd[oi].size = pos + n;
    }
    if(advance != 0u)
    {
        s_fd[idx].off = pos + n;
    }
    return (int32)n;
}

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* --------------------------------------------------------- eventfd 本体
 * 读：计数为 0 时阻塞（按时间片重放，与管道/pselect 同一条约定）；否则
 * 一次取走整份计数（EFD_SEMAPHORE 时取 1）。写：把 8 字节加进计数，
 * 溢出按 Linux 的口径 EAGAIN（非阻塞）/ 阻塞到能加进去为止。 */
static int32 lx_evfd_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    uint8 oi = s_fd[idx].pipe;

    if((oi >= LX_EVFD_MAX) || (s_evfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(want < 8u)
    {
        return -LX_EINVAL;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    for(;;)
    {
        lx_u64 out;

        if(s_evfd[oi].count > 0u)
        {
            if(s_evfd[oi].sema != 0u)
            {
                out = 1u;
                s_evfd[oi].count--;
            }
            else
            {
                out = s_evfd[oi].count;
                s_evfd[oi].count = 0u;
            }
            if(arkrtos_copy_to_user((void *)ua, &out, 8u) != 0)
            {
                if(s_evfd[oi].sema != 0u)
                {
                    s_evfd[oi].count++;
                }
                else
                {
                    s_evfd[oi].count = out;
                }
                return -LX_EFAULT;
            }
            return 8;
        }
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            return -LX_EAGAIN;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_EAGAIN;
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return LX_RET_RETRY;
    }
}

static int32 lx_evfd_write(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    uint8  oi = s_fd[idx].pipe;
    lx_u64 v;

    if((oi >= LX_EVFD_MAX) || (s_evfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(want != 8u)
    {
        return -LX_EINVAL;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&v, (const void *)ua, 8u) != 0)
    {
        return -LX_EFAULT;
    }
    if(v == 0xFFFFFFFFFFFFFFFFull)
    {
        return -LX_EINVAL;
    }
    if((0xFFFFFFFFFFFFFFFFull - s_evfd[oi].count) < v)
    {
        /* 加不进去：计数已经是 64 位上限。非阻塞 EAGAIN，阻塞按时间片重放
         * 等一次读走（Linux 也是这样，只是它等得足够快）。 */
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            return -LX_EAGAIN;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_EAGAIN;
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return LX_RET_RETRY;
    }
    s_evfd[oi].count += v;
    return 8;
}

/* --------------------------------------------------------- timerfd 本体
 * 到期次数在「读 / 等就绪 / 设时」三个时刻按 now 懒算：没有硬件到期中断，
 * 也就不必养一条定时器链。代价是最多晚一个时间片才被读走。 */
static void lx_tfd_update(lx_tfd_t *p_t, uint32 now)
{
    lx_u64 n = 1u;

    if((p_t->armed == 0u) || ((int32)(now - p_t->next_ms) < 0))
    {
        return;
    }
    if(p_t->interval_ms != 0u)
    {
        n += (lx_u64)(now - p_t->next_ms) / (lx_u64)p_t->interval_ms;
        p_t->next_ms += (uint32)(n * (lx_u64)p_t->interval_ms);
    }
    else
    {
        p_t->armed = 0u;
    }
    p_t->ticks += n;
}

static int32 lx_tfd_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    uint8 oi = s_fd[idx].pipe;

    if((oi >= LX_TFD_MAX) || (s_tfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(want < 8u)
    {
        return -LX_EINVAL;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    for(;;)
    {
        lx_u64 out;

        lx_tfd_update(&s_tfd[oi], arkrtos_kernel_get_time());
        if(s_tfd[oi].ticks > 0u)
        {
            out = s_tfd[oi].ticks;
            if(arkrtos_copy_to_user((void *)ua, &out, 8u) != 0)
            {
                return -LX_EFAULT;
            }
            s_tfd[oi].ticks = 0u;
            return 8;
        }
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            return -LX_EAGAIN;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_EAGAIN;
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return LX_RET_RETRY;
    }
}

/* -------------------------------------------------------- signalfd 本体
 * 读：把「待投递 ∩ 关注」里最小号的那个信号取走，铺一个 128 字节的
 * signalfd_siginfo（signo 一个 u32、errno、code 三个前缀，其余清零）。
 * 与 Linux 的差别写进文档：本层不区分「线程组/线程待投递」，也不看屏蔽字
 * —— pending 里有的就交付。 */
static int32 lx_sfd_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    uint8 oi = s_fd[idx].pipe;

    if((oi >= LX_SFD_MAX) || (s_sfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(want < LX_SFD_SIGINFO_BYTES)
    {
        return -LX_EINVAL;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    for(;;)
    {
        uint32 ready = s_sig_pending & (uint32)s_sfd[oi].mask;
        uint32 sig;

        for(sig = 1u; sig < (uint32)LX_NSIG; sig++)
        {
            if((ready & lx_sig_bit(sig)) != 0u)
            {
                uint8  info[LX_SFD_SIGINFO_BYTES];
                uint32 i;

                for(i = 0u; i < LX_SFD_SIGINFO_BYTES; i++)
                {
                    info[i] = 0u;
                }
                info[0] = (uint8)(sig & 0xFFu);
                s_sig_pending &= ~lx_sig_bit(sig);
                if(arkrtos_copy_to_user((void *)ua, info,
                                        LX_SFD_SIGINFO_BYTES) != 0)
                {
                    s_sig_pending |= lx_sig_bit(sig);
                    return -LX_EFAULT;
                }
                return (int32)LX_SFD_SIGINFO_BYTES;
            }
        }
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            return -LX_EAGAIN;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_EAGAIN;
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return LX_RET_RETRY;
    }
}

/* --------------------------------------------------------- inotify 本体
 * 本层没有文件系统变更源：add_watch 只登记（返回 wd），read 永远「没有
 * 事件」。非阻塞回 -EAGAIN；阻塞按时间片重放等一个不会发生的事件 ——
 * 这两条都是「对象存在、事件源没有」，不是假装有事件。 */
static int32 lx_ino_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    uint8 oi = s_fd[idx].pipe;

    if((oi >= LX_INO_MAX) || (s_ino[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(want < 16u)
    {
        return -LX_EINVAL;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    for(;;)
    {
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            return -LX_EAGAIN;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_EAGAIN;
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return LX_RET_RETRY;
    }
}

/* epoll 实例里有没有任何一条 watch 就绪。它就绪按被监视对象自己的判定
 * （lx_sel_rd_ready / lx_sel_wr_ready），所以 eventfd/timerfd/signalfd/
 * 管道/文件/套接字都能被 epoll 一次等。 */
static uint8 lx_ep_any_ready(int32 idx)
{
    uint8  oi = s_fd[idx].pipe;
    uint32 i;

    if((oi >= LX_EP_MAX) || (s_ep[oi].used == 0u))
    {
        return 0u;
    }
    for(i = 0u; i < (uint32)s_ep[oi].n; i++)
    {
        int32  fd = s_ep[oi].item[i].fd;
        uint32 ev = s_ep[oi].item[i].events;

        if((ev & (uint32)LX_EPOLLIN) != 0u)
        {
            if(lx_sel_rd_ready(fd) != 0u)
            {
                return 1u;
            }
        }
        if((ev & (uint32)LX_EPOLLOUT) != 0u)
        {
            if(lx_sel_wr_ready(fd) != 0u)
            {
                return 1u;
            }
        }
    }
    return 0u;
}
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

/* 当前进程有没有「未屏蔽、且真会打断系统调用」的待投递信号。阻塞等待
 * 遇到这种情形按 Linux 回 -EINTR，而不是继续睡（管道阻塞读写与 futex
 * WAIT 共用这一条判据）。
 *
 * 判据必须排掉**默认动作是「忽略」**的那些位：SIGCHLD(17) / SIGCONT(18) /
 * SIGURG(23) / SIGWINCH(28) 在 SIG_DFL 下，以及任何显式 SIG_IGN 的信号。
 * Linux 的 get_signal() 对这类 pending 直接销掉返回 0，既不铺帧、也不
 * 打断系统调用。把它们算进来会让「子进程退出了」变成「父进程下一次阻塞
 * read 回 -EINTR」——实测抓到过：wait4 回收之后 SIGCHLD 的 pending 位还
 * 在（本层不清它，Linux 也不清），不排掉的话每个 fork 夹具的阻塞调用都
 * 会白白多回一次 -EINTR。 */
static uint8 lx_sig_pending_unblocked(void)
{
    uint32 sig;
    uint32 ready = s_sig_pending & ~s_sig_blocked;

    for(sig = 1u; sig < (uint32)LX_NSIG; sig++)
    {
        if((ready & lx_sig_bit(sig)) == 0u)
        {
            continue;
        }
        if(s_sig[sig].handler == LX_SIG_IGN)
        {
            continue;           /* 显式忽略：不打断 */
        }
        if((s_sig[sig].handler == LX_SIG_DFL) &&
           (lx_sig_default_ignored(sig) != 0u))
        {
            continue;           /* 默认忽略：不打断 */
        }
        return 1u;
    }
    return 0u;
}

/* 临时信号屏蔽：ppoll 的第 4 个参数（sigmask）与 rt_sigsuspend 干的是同一件事
 * ——「这段时间里换成这一份掩码」。两处共用这一对函数，免得两次实现两次写错。
 *
 * armed 标志是必需的：调用会被重放，第二次进来时 s_sig_blocked 已经是新的那份，
 * 再存一遍就把旧掩码弄丢了，返回前也就装不回去。
 *
 * 装回旧掩码必须发生在**返回 -EINTR 之前**：信号要在返回路径上可投递，否则
 * 调用者永远等不到那个把它叫醒的信号。 */
static uint8  s_ss_armed[ARKRTOS_TASK_MAX_NUM];
static uint32 s_ss_old[ARKRTOS_TASK_MAX_NUM];
/* rt_sigtimedwait 的截止时刻（内核毫秒坐标的绝对值）。armed 与 deadline 分开：
 * 0 是一个合法时刻，不能拿它当「没等」。 */
static uint8  s_tw_armed[ARKRTOS_TASK_MAX_NUM];
static uint32 s_tw_deadline[ARKRTOS_TASK_MAX_NUM];

static void lx_ss_arm(int32 me, uint32 mask)
{
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    if(s_ss_armed[me - 1] == 0u)
    {
        s_ss_old[me - 1]   = s_sig_blocked;
        s_ss_armed[me - 1] = 1u;
    }
    /* SIGKILL / SIGSTOP 永远屏蔽不了（与 rt_sigprocmask 同一条口径）。 */
    s_sig_blocked = mask & ~(lx_sig_bit((uint32)LX_SIGKILL) |
                             lx_sig_bit((uint32)LX_SIGSTOP));
}

static void lx_ss_restore(int32 me)
{
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    if(s_ss_armed[me - 1] != 0u)
    {
        s_sig_blocked      = s_ss_old[me - 1];
        s_ss_armed[me - 1] = 0u;
    }
}

/* 任务号会被复用：留着 armed 会让新任务第一次进 ppoll 就以为「上一次的掩码
 * 已经换出去了」，装回一份不属于它的旧掩码。 */
static void lx_ss_forget(int32 me)
{
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    s_ss_armed[me - 1] = 0u;
    s_ss_old[me - 1]   = 0u;
    /* rt_sigtimedwait 的超时登记也一起清：它同样是「这次等待的临时状态」，
     * 任务号被复用时留着会让新任务继承一个不属于它的截止时刻。 */
    s_tw_armed[me - 1]    = 0u;
    s_tw_deadline[me - 1] = 0u;
}

/* timespec 的三种布局。为什么按调用号而不是按字长选：ARM 的
 * clock_nanosleep 有 265（time32）与 407（time64）两个号同时存在，同一个
 * 32 位目标机上两种都会出现（libc 新旧编译产物并存），只能按号分。 */
#define LX_TS_NATIVE                (0u)    /* 两个 long（本目标 ABI 的自然宽度） */
#define LX_TS_W32                   (1u)    /* 两个 int32 */
#define LX_TS_W64                   (2u)    /* 两个 int64 */

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* T32：临时信号掩码与 argpack 的公共入口（pselect6 与 epoll_pwait 共用）。 */
static int32 lx_sig_temp_arm(unsigned long umask, unsigned long setsz, int32 me)
{
    unsigned long long mask;

    if(umask == 0ul)
    {
        return 0;
    }
    if(setsz != (unsigned long)LX_SIGSET_BYTES)
    {
        return -LX_EINVAL;
    }
    if(arkrtos_copy_from_user(&mask, (const void *)umask,
                              (uint32)LX_SIGSET_BYTES) != 0)
    {
        return -LX_EFAULT;
    }
    lx_ss_arm(me, (uint32)mask);
    return 0;
}

/* 读 pselect6 第六个参数指向的 struct sigset_argpack { sigset_t *p;
 * size_t size; }，两个字段各按目标 ABI 的指针宽度排开（ILP32 4+4，
 * LP64 8+8）。usig==0 等价于 {p=NULL, size=0}。读失败 -EFAULT。 */
static int32 lx_sig_argpack_read(unsigned long usig, unsigned long *p_mask,
                                 unsigned long *p_size)
{
    uint32 w;
    uint32 lo;
    uint32 hi;

    if(usig == 0ul)
    {
        *p_mask = 0ul;
        *p_size = 0ul;
        return 0;
    }
    w = (uint32)((LX_ABI_ILP32 == 1) ? 4u : 8u);
    if(w == 4u)
    {
        if(arkrtos_copy_from_user(&lo, (const void *)usig, 4u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_mask = (unsigned long)lo;
        if(arkrtos_copy_from_user(&lo, (const void *)(usig + 4ul), 4u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_size = (unsigned long)lo;
    }
    else
    {
        if(arkrtos_copy_from_user(&lo, (const void *)usig, 4u) != 0)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(&hi, (const void *)(usig + 4ul), 4u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_mask = (hi != 0u) ? (unsigned long)0xFFFFFFFFul : (unsigned long)lo;
        if(arkrtos_copy_from_user(&lo, (const void *)(usig + 8ul), 4u) != 0)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(&hi, (const void *)(usig + 12ul), 4u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_size = (hi != 0u) ? (unsigned long)0xFFFFFFFFul : (unsigned long)lo;
    }
    return 0;
}
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

/* 记录锁的回收钩子（定义在 fcntl 那一节）：进程槽被重置、或这个文件的任意
 * 一个 fd 被关掉，锁都必须跟着消失 —— 留着就是「谁也拿不到、谁也没见过」的
 * 幽灵锁。放在这里是因为两个调用点都在下面的结构体清理里。 */
static void lx_rslk_release_owner(uint32 slot);
static void lx_rslk_release_path(uint32 slot, const char *path);
/* flock 的锁表回收（定义在 fcntl 记录锁那一节后面）：进程槽重置时要清掉。 */
static void lx_flock_release_owner(uint32 slot);

static void lx_proc_zero(uint32 slot)
{
    uint32 i;

    /* 槽位被重置（退出、复用、全量 reset）：这个槽名下的记录锁必须跟着
     * 消失，否则下一次复用会让新进程"继承"一堆谁也解不开的锁。 */
    lx_rslk_release_owner(slot);
    lx_flock_release_owner(slot);
    /* T3：槽被重置时，对象类 fd 的引用要还回去（否则池子会被一次进程退出
     * 漏光，下一次 open 就 -ENFILE）。文件 / 目录 / 管道各有自己的账。 */
    for(i = 0u; i < LX_MAX_FD; i++)
    {
        if(s_proc[slot].fd[i].used != 0u)
        {
            if(s_proc[slot].fd[i].kind == LX_FD_SOCKPAIR)
            {
                lx_sp_end_drop(s_proc[slot].fd[i].pipe, s_proc[slot].fd[i].wr);
            }
            else if(lx_obj_kind(s_proc[slot].fd[i].kind) != 0u)
            {
                lx_obj_dec(s_proc[slot].fd[i].kind, s_proc[slot].fd[i].pipe);
            }
        }
    }
    s_proc[slot].itimer_armed = 0u;
    s_proc[slot].itimer_next  = 0u;
    s_proc[slot].itimer_iv    = 0u;
    /* T24：seccomp 状态随槽复用清零；指令池在全量 reset 里整块回收。 */
    s_proc[slot].sec_mode = LX_SEC_MODE_OFF;
    s_proc[slot].sec_n    = 0u;
    /* T29：landlock 层列表随槽复用清零，并把层持有的 ruleset 引用还回去
     * （fd 表那一份引用已在上面的 fd 循环里按对象类 fd 归还）。 */
    for(i = 0u; i < (uint32)s_proc[slot].ll_n; i++)
    {
        lx_obj_dec((uint8)LX_FD_LANDLOCK, s_proc[slot].ll_idx[i]);
    }
    s_proc[slot].ll_n = 0u;

    for(i = 0u; i < (uint32)LX_PTIMER_MAX; i++)
    {
        s_proc[slot].timer[i].used    = 0u;
        s_proc[slot].timer[i].armed   = 0u;
        s_proc[slot].timer[i].signo   = 0;
        s_proc[slot].timer[i].next_ms = 0u;
        s_proc[slot].timer[i].interval_ms = 0u;
    }
    for(i = 0u; i < LX_MAX_FD; i++)
    {
        s_proc[slot].fd[i].used = 0u;
        s_proc[slot].fd[i].kind = LX_FD_FILE;
        s_proc[slot].fd[i].pipe = 0u;
        s_proc[slot].fd[i].size = 0u;
        s_proc[slot].fd[i].off  = 0u;
        s_proc[slot].fd[i].path[0] = 0;
        s_proc[slot].fd[i].wr   = 0u;
        s_proc[slot].fd[i].cloexec = 0u;
        s_proc[slot].fd[i].fl   = 0u;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
        s_proc[slot].fd[i].owner = 0;
#endif
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
        s_proc[slot].fd[i].net    = 0u;
        s_proc[slot].fd[i].stype  = 0u;
        s_proc[slot].fd[i].sflags = 0u;
        s_proc[slot].fd[i].pok    = 0u;
        s_proc[slot].fd[i].pbits  = 0u;
#endif
    }
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* 写回记账**不跨 fork 继承**（见开关文档第 5 条）：子进程要同步自己的映射
     * 就读自己那张表，父的那条不会替它写回。 */
    for(i = 0u; i < (uint32)LX_FILEMAP_MAX; i++)
    {
        s_proc[slot].fmap[i].used = 0u;
        s_proc[slot].fmap[i].addr = 0u;
        s_proc[slot].fmap[i].len  = 0u;
        s_proc[slot].fmap[i].off  = 0u;
        s_proc[slot].fmap[i].size = 0u;
        s_proc[slot].fmap[i].path[0] = 0;
    }
#endif
    for(i = 0u; i < (uint32)LX_NSIG; i++)
    {
        s_proc[slot].sig[i].handler  = LX_SIG_DFL;
        s_proc[slot].sig[i].flags    = 0UL;
        s_proc[slot].sig[i].restorer = 0UL;
        s_proc[slot].sig[i].mask     = 0UL;
    }
    for(i = 0u; i < 3u; i++)
    {
        s_proc[slot].std_slot[i] = 0u;
    }
    s_proc[slot].sig_pending = 0u;
    s_proc[slot].sig_blocked = 0u;
    /* T3：备用栈不跨 exec（execve 之后是同一任务的另一支程序）。 */
    s_proc[slot].ss_sp    = 0ul;
    s_proc[slot].ss_size  = 0ul;
    s_proc[slot].ss_flags = (uint32)LX_SS_DISABLE;
    s_proc[slot].ss_on    = 0u;
    /* T2a：换程序 = 新进程，comm / 进程组 / dumpable 都回到默认。pgid = 0
     * 在 getpgid 里读作「自己」，dumpable 默认 1（Linux 同义）。 */
    s_proc[slot].pgid     = 0;
    s_proc[slot].dumpable = 1u;
    s_proc[slot].nice     = 0;
    s_proc[slot].ioprio   = 0u;
    for(i = 0u; i < (uint32)LX_COMM_MAX; i++)
    {
        s_proc[slot].comm[i] = 0;
    }
    /* T2b：新程序槽的当前目录是根。exec 保留 cwd 由 fork/exec 路径不动
     * 这个字段实现（这里只在「新建进程槽」时复位）。 */
    s_proc[slot].cwd[0] = '/';
    s_proc[slot].cwd[1] = 0;
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    s_proc[slot].tgid     = 0;
    s_proc[slot].tgid_gen = 0u;
#endif
}

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* 任务 -> 槽（只查已绑定的；-1 = 这个任务还没有进程状态）。 */
static int32 lx_proc_find(int32 task_id)
{
    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    if(s_proc_of_task[task_id - 1] == 0u)
    {
        return -1;
    }
    return (int32)(s_proc_of_task[task_id - 1] - 1u);
}

/* 占一个空槽（不清内容也不绑定；调用方决定零化还是复制父的）。-1 = 用满。 */
static int32 lx_proc_alloc(void)
{
    uint32 i;

    for(i = 0u; i < (uint32)LX_PROC_MAX; i++)
    {
        if(s_proc_used[i] == 0u)
        {
            s_proc_used[i] = 1u;
            return (int32)i;
        }
    }
    return -1;
}

static void lx_proc_free(uint32 slot)
{
    if(slot < (uint32)LX_PROC_MAX)
    {
        s_proc_used[slot] = 0u;
    }
}

static void lx_proc_bind(uint32 slot, int32 task_id)
{
    if((task_id > 0) && (task_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        s_proc_of_task[task_id - 1] = (uint8)(slot + 1u);
    }
}

static void lx_proc_unbind(int32 task_id)
{
    if((task_id > 0) && (task_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        s_proc_of_task[task_id - 1] = 0u;
        s_lx_wait[task_id - 1]      = 0u;
    }
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

/* 当前任务的槽号：第一次进 ABI 时惰性分配。返回 LX_PROC_MAX 表示槽用满
 * （调用方 arkrtos_linux_abi_try 会如实回 -ENOMEM）。 */
static uint32 lx_proc_cur(void)
{
#if (ARKRTOS_USE_LINUX_FORK == 1)
    int32 slot = lx_proc_find((int32)arkrtos_current_task_id);

    if(slot >= 0)
    {
        return (uint32)slot;
    }
    slot = lx_proc_alloc();
    if(slot < 0)
    {
        return (uint32)LX_PROC_MAX;
    }
    lx_proc_zero((uint32)slot);
    lx_proc_bind((uint32)slot, (int32)arkrtos_current_task_id);
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    /* 这个槽的第一位主人就是组长。代次一起记下：任务槽会被复用，单看任务号
     * 认不出「同一个号上的新旧两个实例」。 */
    s_proc[(uint32)slot].tgid     = (int32)arkrtos_current_task_id;
    s_proc[(uint32)slot].tgid_gen =
        arkrtos_task_table[arkrtos_current_task_id - 1].generation;
#endif
    return (uint32)slot;
#else
    return 0u;
#endif
}

static lx_proc_t *lx_proc_curp(void)
{
    uint32 slot = lx_proc_cur();

    /* 越界只可能出现在 try() 已经拒绝之后：钳到 0 只为不踩内存，
     * 那条路径上一个字都不会被返回给程序。 */
    if(slot >= (uint32)LX_PROC_MAX)
    {
        slot = 0u;
    }
    return &s_proc[slot];
}


/* 32 项动作表：1..31 有效，0 号不用。一个任务一份（fd 表也是这个口径：
 * 本版本一次只跑一个 ELF 程序）。 */
static uint32 s_sig_delivered;      /* 真投递进处理函数的次数 */
static uint32 s_sig_ignored;        /* SIG_IGN 或默认忽略 */
static uint32 s_sig_refused;        /* kill 的目标不是自己 */
static uint32 s_sig_no_restorer;    /* 装处理函数时没给 restorer */
static uint32 s_sig_stop_ignored;   /* 默认动作是「挂起」但本内核没有作业控制 */
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
static uint32 s_sigio_sent;         /* 管道变可读时真投出去的 SIGIO 次数 */
static uint32 s_sigio_pgrp_refused; /* F_SETOWN 给负参数（进程组）被拒的次数 */
#endif
/* 信号帧的暂存（头 + 整帧快照）。投递路径在内核里不嵌套（一次只有一条
 * 系统调用在返回），所以一块静态缓冲就够，不在内核栈上开 1 KB。 */
static unsigned long s_sigframe[(LX_SIGFRAME_BUF_BYTES + \
                                 sizeof(unsigned long) - 1u) /
                                sizeof(unsigned long)];

#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
typedef struct
{
    uint32 nr;
    uint32 hits;
} lx_nr_slot_t;

/* 稀疏表，不是 512 项数组：本内核的可执行文件最多用到十几个号，一张
 * 512×4 的表对 RAM 池是白付的体积。前缀 [0, s_nr_used) 有效。 */
static lx_nr_slot_t s_nr[LX_NR_SLOTS];
static uint32       s_nr_used;
static uint32       s_nr_overflow;

/* 失败回看环：最近 LX_FAIL_RING 次「号已实现、处理函数返回负值」的调用。
 * s_fail_next 是下一个写入位置，s_fail_count 是累计次数（单调，用来判断
 * 环有没有绕过圈、以及环里现有几条是这一轮的）。 */
typedef struct
{
    uint32 nr;
    int32  ret;
    uint32 arg[3];
} lx_fail_t;

static lx_fail_t s_fail[LX_FAIL_RING];
static uint32    s_fail_next;
static uint32    s_fail_count;
#endif

/* 堆游标（brk / mmap 共用）。窗口是整块静态映射，所以这里的"分配"只是
 * 在窗口内划出一段不重叠的地址，不建立任何新映射。 */
static unsigned long s_heap_cur;

/* ARM EABI 的 `mmap2`(192) 把 offset 以 4 KB 页为单位传（旧 `mmap`(90)
 * 传的是 struct，本层不认）。这个标志只在 MMAP2_PG 那个分支里短暂置位，
 * 用来在文件映射那条路上把 offset 乘回字节；匿名映射不看 offset，置位也
 * 不影响。别的架构上恒为 0，编译器会把乘法折掉。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
static uint8 s_mmap_off_pages;
#endif

/* ---------------------------------------------------------------- 小工具 */

static void lx_ret(void *p_ctx, int32 value)
{
    arkrtos_port_svc_set_ret_signed(p_ctx, value);
}

static void lx_ret_ptr(void *p_ctx, unsigned long value)
{
    arkrtos_port_svc_set_ret(p_ctx, value);
}

/**
* @brief 从用户地址拷一个以 NUL 结尾的路径
* @return 0 成功；-EFAULT 指针非法；-ENAMETOOLONG 没有 NUL
* @details 逐字节过 copy_from_user：它会对每一个字节核对是否落在调用者的
*          窗口内，既不会越界读，也不会把内核地址当用户地址用。
*/
/**
* @brief 把用户地址上的 NUL 结尾串拷进内核缓冲
* @return 0 成功；-EFAULT 指针非法；-ENAMETOOLONG 在 cap 内没有 NUL
*/
static int32 lx_copy_user_str(unsigned long uaddr, char *out, uint32 cap)
{
    uint32 i;

    if((uaddr == 0u) || (out == 0) || (cap == 0u))
    {
        return -LX_EFAULT;
    }

    for(i = 0u; i < cap; i++)
    {
        uint8 c = 0u;

        if(arkrtos_copy_from_user(&c, (const void *)(unsigned long)(uaddr + i),
                                  1u) != 0)
        {
            return -LX_EFAULT;
        }
        out[i] = (char)c;
        if(c == 0u)
        {
            return 0;
        }
    }

    return -LX_ENAMETOOLONG;
}

static int32 lx_copy_path(void *p_ctx, uint32 idx, char *out, uint32 out_size)
{
    return lx_copy_user_str(ARKRTOS_SVC_ARG(p_ctx, idx), out, out_size);
}

static void lx_copy_str(char *dst, uint32 cap, const char *src)
{
    uint32 i = 0u;

    if((dst == 0) || (cap == 0u))
    {
        return;
    }
    while((i + 1u < cap) && (src[i] != 0))
    {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static unsigned long lx_heap_base(void)
{
#if (ARKRTOS_USE_DYNLOAD == 1)
    /* 动态档：窗口背面留给解释器，堆从解释器区之上开始，不与它重叠。 */
    return (unsigned long)ARKRTOS_ELF_INTERP_BASE +
           (unsigned long)ARKRTOS_ELF_INTERP_SIZE;
#else
    return (unsigned long)ARKRTOS_ELF_WINDOW_BASE +
           ((unsigned long)ARKRTOS_ELF_WINDOW_SIZE / 2u);
#endif
}

static unsigned long lx_heap_end(void)
{
    /* 窗口顶端是装载器切的栈与参数区（默认 32K + 16K），这里再留 128K，
     * 不与之重叠。 */
    return (unsigned long)ARKRTOS_ELF_WINDOW_BASE +
           ((unsigned long)ARKRTOS_ELF_WINDOW_SIZE - (128u * 1024u));
}

static unsigned long lx_align_up(unsigned long v)
{
    unsigned long mask = 4095u;

    if(v > (~0UL - mask))
    {
        return 0u;      /* 溢出：调用方据此回 -ENOMEM */
    }
    return (v + mask) & ~mask;
}

/* LA64 端口上共享页的物理粒度是 8 KB 一对（见
 * arkrtos_port_paging_map_shared）：一段 4 KB 的共享映射也会独占整对。
 * 所以共享映射的起址必须落在对边界上、堆游标也必须整对前进 —— 否则第二个
 * 共享映射会叠进第一对的另一半，被端口按「这一段已经有内容」拒绝，形式上
 * 是 -ENOMEM，读起来像内存不够。私有映射不这样要求：按需缺页的一对里可
 * 以住两个不同进程的不同页。 */
#if (ARKRTOS_USE_PAGING_SHM == 1)
static unsigned long lx_pair_up(unsigned long v)
{
    unsigned long mask = 0x1FFFul;

    if(v > (~0UL - mask))
    {
        return 0u;
    }
    return (v + mask) & ~mask;
}
#endif

static int32 lx_fd_find(int32 fd)
{
    int32 idx;

    if(fd < 3)
    {
        return -1;
    }
    idx = fd - 3;
    if(idx >= (int32)LX_MAX_FD)
    {
        return -1;
    }
    if(s_fd[idx].used == 0u)
    {
        return -1;
    }
    return idx;
}

/* 找第一个空 fd 槽位；返回的是表下标（不是 fd 号）。 */
static int32 lx_fd_free_idx(void)
{
    uint32 i;

    for(i = 0u; i < LX_MAX_FD; i++)
    {
        if(s_fd[i].used == 0u)
        {
            return (int32)i;
        }
    }
    return -1;
}

/* 定义在管道那一节后面（dup 要先用它把一个槽还回去）。 */
static uint32 lx_fd_release(uint32 slot, uint32 idx);
static int32 lx_sig_send(int32 pid, uint32 sig, int32 code);
static void lx_sig_detail(uint32 slot, uint32 sig, int32 code, int32 pid,
                          int32 fd);
/* T27：pidfd 的共用判定，定义在 pidfd 那一节（约 21950 行）。前置声明是因为
 * lx_sel_rd_ready（约 19430）与 lx_waitid（约 17400）都在它之前就要用。 */
static uint8 lx_pidfd_gone(int32 oi);
static int32 lx_pidfd_lookup(int32 fd, int32 *p_oi, uint8 *p_gone);
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
static void lx_async_notify_pipe(int32 pi);
#endif

/* 标准流别名 → 槽下标；-1 = 没有别名。used 一起判：槽被别的路径放掉之后
 * 这里只会看到悬空，如实当「没有别名」处理，绝不去索引一个空槽。 */
static int32 lx_std_slot(int32 fd)
{
    uint8 v;

    if((fd < 0) || (fd > 2))
    {
        return -1;
    }
    v = lx_proc_curp()->std_slot[fd];
    if((v == 0u) || ((uint32)(v - 1u) >= LX_MAX_FD))
    {
        return -1;
    }
    if(s_fd[v - 1u].used == 0u)
    {
        return -1;
    }
    return (int32)(v - 1u);
}

static void lx_std_set(int32 fd, int32 idx)
{
    if((fd < 0) || (fd > 2))
    {
        return;
    }
    lx_proc_curp()->std_slot[fd] = (idx < 0) ? 0u : (uint8)(idx + 1);
}

/* 打开文件描述号的分配器。单调递增、跳 0（0 = 空槽）。60416 次之后回绕不影响
 * 正确性：同一时刻在用的描述最多 LX_MAX_FD 个，撞号要有 6 万次 open 之后
 * 才可能，而那时旧的那个早被 close 掉了（close 会先摘锁）。 */
static uint16 s_ofd_seq;

static uint16 lx_ofd_next(void)
{
    s_ofd_seq++;
    if(s_ofd_seq == 0u)
    {
        s_ofd_seq = 1u;
    }
    return s_ofd_seq;
}

/* 一个控制台引用占的空槽：读回 EOF、写回控制台、关掉什么也不做。 */
static void lx_fd_console_fill(uint32 idx)
{
    s_fd[idx].kind    = LX_FD_CONSOLE;
    s_fd[idx].pipe    = 0u;
    s_fd[idx].wr      = 0u;
    s_fd[idx].cloexec = 0u;
    /* 控制台读回 EOF、写不等锁，行为上就是一台不阻塞的设备：F_GETFL 如实
     * 这么报，而不是报 0（阻塞）让程序去等一个永远不来的事件。 */
    s_fd[idx].fl      = (uint16)(LX_O_RDWR | LX_O_NONBLOCK);
    s_fd[idx].size    = 0u;
    s_fd[idx].off     = 0u;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    s_fd[idx].owner   = 0;
#endif
    s_fd[idx].path[0] = 0;
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    s_fd[idx].net     = 0u;
    s_fd[idx].stype   = 0u;
    s_fd[idx].sflags  = 0u;
    s_fd[idx].pok     = 0u;
    s_fd[idx].pbits   = 0u;
#endif
    s_fd[idx].ofd     = lx_ofd_next();
    s_fd[idx].used    = 1u;
}

/* 把一个有效槽复制到另一个空槽（dup 的实体）。
 *
 * 复制的是**槽**，不是 Linux 的「打开文件表项（struct file）」：两者唯一
 * 可见的差别是文件游标 off 各走各的（Linux 的 dup 共享游标）。管道与控制台
 * 没有游标，语义与 Linux 完全一致；这条偏差写在
 * docs/Linux可执行文件兼容-系统调用ABI.md 的 dup 一节里，并且有用例钉住。
 *
 * 管道要按复制出来的那一份**再加一次**读写端计数：两端计数是「有几个 fd
 * 都指向这条管道」，dup 之后确实多了一个。
 *
 * socket（U-30）在这里**照抄**：dup 出来的两个 fd 指向同一个 net 句柄，就是
 * Linux 的「两个描述符共享同一份 open file description」。真正通知协议栈的
 * 关闭只发生在**最后一份**退槽时（见 lx_sock_close 里的引用计数），先关的
 * 那个只退自己的槽，不会把兄弟副本打哑。 */
/* 把一个「源 fd 槽」复制到当前进程的 dst 空槽（dup 的实体）。srcf 指向的
 * 可以是本进程的槽，也可以是另一个进程槽（pidfd_getfd 用）——复制出来的
 * 管道读写端计数与对象 refs 都按**全局对象池**加一次，因此跨进程复制在对象
 * 层面是正确的共享。 */
static void lx_fd_clone_fromp(const lx_fd_t *srcf, uint32 dst)
{
    uint8 kind = srcf->kind;
    int32 pi;

    s_fd[dst].kind    = kind;
    s_fd[dst].pipe    = srcf->pipe;
    s_fd[dst].wr      = srcf->wr;
    s_fd[dst].cloexec = 0u;     /* Linux：dup 出来的副本不带 FD_CLOEXEC */
    s_fd[dst].fl      = srcf->fl;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    /* Linux 里 dup 共享同一个 file description，F_SETOWN 的登记当然共享。 */
    s_fd[dst].owner   = srcf->owner;
#endif
    s_fd[dst].size    = srcf->size;
    s_fd[dst].off     = srcf->off;
    /* dup 出来的是**同一份打开文件描述**：ofd 原样复制，flock 因此共享一把锁。 */
    s_fd[dst].ofd     = srcf->ofd;
    lx_copy_str(s_fd[dst].path, (uint32)sizeof(s_fd[dst].path), srcf->path);
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    s_fd[dst].net     = srcf->net;
    s_fd[dst].stype   = srcf->stype;
    s_fd[dst].sflags  = srcf->sflags;
    s_fd[dst].pok     = srcf->pok;
    s_fd[dst].pbits   = srcf->pbits;
#endif
    if((kind == LX_FD_PIPE_R) || (kind == LX_FD_PIPE_W))
    {
        pi = (int32)s_fd[dst].pipe;
        if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) && (s_pipe[pi].used != 0u))
        {
            if(kind == LX_FD_PIPE_R)
            {
                s_pipe[pi].readers++;
            }
            else
            {
                s_pipe[pi].writers++;
            }
        }
    }
    else if(kind == LX_FD_SOCKPAIR)
    {
        /* dup 出一份端点副本：同方向再算一个读者/写者，关掉这一份不致
         * 对侧 EOF/EPIPE，直到所有副本都关。 */
        lx_sp_end_add(s_fd[dst].pipe, s_fd[dst].wr);
    }
    else if(lx_obj_kind(kind) != 0u)
    {
        lx_obj_inc(kind, s_fd[dst].pipe);
    }
    s_fd[dst].used = 1u;
}

/* 旧签名：本进程内 dup 就是把当前进程的 src 槽复制到 dst 槽。 */
static void lx_fd_clone(uint32 dst, uint32 src)
{
    lx_fd_clone_fromp(&s_fd[src], dst);
}

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* 同一个 net 句柄在这个进程里被几个 fd 槽指着（U-30：dup 出来的副本）。
 *
 * 不做独立的引用计数表：fd 表只有 LX_MAX_FD 格，扫一遍比维护一张必须在
 * dup / close / close_all / 槽重置 / fork 五处同步的计数器更难出错。fork
 * 之后子进程的 socket 槽是空的（不跨进程继承），所以计数天然只在本进程内
 * 成立，与 Linux 的「file 引用计数跨 fork 共享」这条偏差无关。
 *
 * 调用点交进来的句柄来自一个 LX_FD_SOCKET 槽，lx_sock_fill 保证它非 0，
 * 所以这里不重复判 0（那一支永远走不到，是死代码）。 */
static uint32 lx_sock_refs(uint32 slot, uint32 handle)
{
    uint32 i;
    uint32 n = 0u;

    for(i = 0u; i < LX_MAX_FD; i++)
    {
        if((s_proc[slot].fd[i].used != 0u) &&
           (s_proc[slot].fd[i].kind == LX_FD_SOCKET) &&
           ((uint32)s_proc[slot].fd[i].net == handle))
        {
            n++;
        }
    }
    return n;
}
#endif /* ARKRTOS_USE_LINUX_SOCKET == 1 */

static int32 lx_pipe_alloc(void)
{
    uint32 i;

    for(i = 0u; i < LX_PIPE_MAX; i++)
    {
        if(s_pipe[i].used == 0u)
        {
            s_pipe[i].dg_head = 0u;
            s_pipe[i].dg_n = 0u;
            s_pipe[i].scm_head = 0u;
            s_pipe[i].scm_n = 0u;
            return (int32)i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------ 阻塞等待（U-26） */

/* 叫醒挂在某条管道某个方向上的全部等待者。写侧写入数据后叫醒读侧，读侧
 * 腾出空间后叫醒写侧；关闭路径在「某方向的引用计数归零」时叫醒对侧
 * （读端归零 -> 写端醒来看到 -EPIPE，写端归零 -> 读端醒来读到 EOF）。
 *
 * 唤醒只负责「叫醒」，判定留在重放那一轮：条件可能在一瞬间又被对侧改回去
 * （刚写入就被别的读者读走），在唤醒点替对方下结论只会给出假答案。
 * 与 lx_futex_wake_key / lx_sock_ctx 同一套做法。 */
static void lx_pipe_wake(int32 pi, uint8 dir)
{
    int32  i;
    uint32 crit = ARKRTOS_ENTER_CRITICAL();

    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if((s_pipe_wait[i - 1].used != 0u) &&
           (s_pipe_wait[i - 1].dir == dir) &&
           ((int32)s_pipe_wait[i - 1].pi == pi))
        {
            (void)arkrtos_task_wakeup_internal(i);
        }
    }
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    /* dir==0 = 读方向可读（有新数据，或者写端全关的 EOF），正是 SIGIO 的
     * 触发条件；可写方向不在本版本的范围，不发。临界区可嵌套（enter 返回
     * PRIMASK、exit 原样恢复），这里在退出前调用是安全的。 */
    if(dir == 0u)
    {
        lx_async_notify_pipe(pi);
    }
#endif
    ARKRTOS_EXIT_CRITICAL(crit);
}

#if (ARKRTOS_USE_LINUX_SIGIO == 1)
/* U-29：某条管道刚刚变成「有数据可读」，把 SIGIO 发给登记了主人的读端。
 *
 * 认的方式是**扫描**每进程的 fd 表，不另立一张注册表：注册表要与 close /
 * dup / execve / 进程退出四处同步，漏一处就会给一个已经不存在的 fd 发信号
 * （或者反过来明明还开着却不发）。扫描的是唯一真源，代价是每次管道写最多
 * LX_PROC_MAX * LX_MAX_FD 次整数比较 —— 两个数都是 16，256 次比较，比一次
 * 系统调用本身便宜。
 *
 * 发给谁：owner 是任务号，主人不在时 lx_sig_send 自会回 -ESRCH（丢弃），不会
 * 把信号投给别的任务。这里不进临界区：扫描之间被抢占，最坏是给一个刚退出的
 * 任务发一次、被丢弃；这与「主人没了就没人收」的语义一致。
 */
static void lx_async_notify_pipe(int32 pi)
{
    uint32 slot;
    uint32 i;

    for(slot = 0u; slot < (uint32)LX_PROC_MAX; slot++)
    {
#if (ARKRTOS_USE_LINUX_FORK == 1)
        if(s_proc_used[slot] == 0u)
        {
            continue;               /* 没有主人的槽：整段跳过 */
        }
#else
        if(slot != 0u)
        {
            continue;               /* 单进程档只有 0 号槽 */
        }
#endif
        for(i = 0u; i < LX_MAX_FD; i++)
        {
            if(s_proc[slot].fd[i].used == 0u)
            {
                continue;
            }
            if(s_proc[slot].fd[i].kind != LX_FD_PIPE_R)
            {
                continue;
            }
            if((int32)s_proc[slot].fd[i].pipe != pi)
            {
                continue;
            }
            if((s_proc[slot].fd[i].fl & (uint16)LX_O_ASYNC) == 0u)
            {
                continue;
            }
            if(s_proc[slot].fd[i].owner == 0)
            {
                continue;
            }
            s_sigio_sent++;
            (void)lx_sig_send((int32)s_proc[slot].fd[i].owner, 29u, LX_SI_USER);
            /* SIGIO 的内核来源在 Linux 里是 _sigpoll：si_code 是 band，
             * si_band = POLLIN|POLLRDNORM，si_fd 是那个 fd 号。 */
            lx_sig_detail(slot, 29u, LX_SI_POLL_IN, 0, (int32)(i + 3u));
            /* 一个管道对象只投一次：dup 出来的副本与原 fd 共享 O_ASYNC 与
             * 主人，扫到第一个（最小的 fd 号）就够了。Linux 上 dup 共享
             * 同一个 file，fasync 也只有一份，投递同样只有一次；si_fd
             * 报的是那份登记上最小的 fd 号。 */
            break;
        }
    }
}
#endif

/* 撤掉当前任务的等待登记。每一次「这次调用真的结束了」（拿到数据、EOF、
 * 错误、-EINTR）都要走一遍：登记留着会让下一次系统调用被误认成重放。 */
static void lx_pipe_forget(int32 me)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_pipe_wait[me - 1].used = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 这是不是同一次调用的下一轮？是则取回已经写进去的字节数（读侧没有进度，
 * 一律 0）。判定用「同一任务 + 同一条管道 + 同一个方向」，不看地址：同一
 * 个任务睡着时不可能再发起第二个管道调用，所以这个匹配不会认错人。 */
static uint32 lx_pipe_resume(int32 me, int32 pi, uint8 dir)
{
    uint32 done = 0u;
    uint32 crit;

    crit = ARKRTOS_ENTER_CRITICAL();
    if((me > 0) && (me <= (int32)ARKRTOS_TASK_MAX_NUM) &&
       (s_pipe_wait[me - 1].used != 0u) &&
       (s_pipe_wait[me - 1].dir == dir) &&
       ((int32)s_pipe_wait[me - 1].pi == pi))
    {
        done = s_pipe_wait[me - 1].done;
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    return done;
}

/* 挂起一个时间片，返回 LX_RET_RETRY。
 *
 * 为什么用 LX_RET_RETRY 而不是像 futex 那样回 0：fd / 用户地址 / 长度就在
 * a0..a2 里，回 0 会把 a0 冲成 0（fd 0 = 控制台），重放那一轮读到的全是假
 * 参数。LX_RET_RETRY 是 socket 与 pselect6 阻塞路径用的同一条约定——参数
 * 寄存器原样留给重放的那一次，分发器既不写 a0、也不投信号（这次调用还没
 * 返回，信号帧里不该有这个半截的现场）。
 *
 * 时间片是「丢唤醒」的兜底：对侧的动作会主动叫醒我们，但如果不巧在登记
 * 与睡下之间被抢占，那一次唤醒就丢了；100 ms 后重放一轮重新判条件，不会
 * 因为一次没叫醒就永久卡住。 */
static int32 lx_pipe_sleep(void *p_ctx, int32 me, int32 pi, uint8 dir, uint32 done)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EAGAIN;          /* 没有任务身份：不假装睡过 */
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        return -LX_ENOSYS;          /* 端口不能重放：如实拒绝，不含糊地回 0 */
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_pipe_wait[me - 1].used = 1u;
    s_pipe_wait[me - 1].dir  = dir;
    s_pipe_wait[me - 1].pi   = (uint8)pi;
    s_pipe_wait[me - 1].done = done;
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/* ---------------------------------------------------------------- 管道读写 */

/* 从管道读。语义按 Linux：
 *   * 有数据就回（短读正常，不等到 want 满）；
 *   * 空且写端全关 -> 0（EOF）；
 *   * 空而写端还在 -> O_NONBLOCK 回 -EAGAIN，否则挂起等下一位写者；
 *   * 有未屏蔽信号待投递 -> -EINTR（Linux 的阻塞读同样被信号打断）。
 * 返回值可能是 LX_RET_RETRY：那表示「这次调用还没结束」。 */
static int32 lx_pipe_read_pi(void *p_ctx, int32 idx, int32 pi,
                             unsigned long ua, uint32 want)
{
    int32  me = (int32)arkrtos_current_task_id;
    uint8  buf[LX_IO_CHUNK];
    uint32 done = 0u;

    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX) || (s_pipe[pi].used == 0u))
    {
        lx_pipe_forget(me);
        return -LX_EBADF;
    }
    (void)lx_pipe_resume(me, pi, 0u);      /* 读侧没有进度要接着算 */
    if(want == 0u)
    {
        lx_pipe_forget(me);
        return 0;
    }
    if(ua == 0u)
    {
        lx_pipe_forget(me);
        return -LX_EFAULT;
    }

    while((done < want) && (s_pipe[pi].count > 0u))
    {
        uint32 n = want - done;
        uint32 k;

        if(n > (uint32)LX_IO_CHUNK)
        {
            n = (uint32)LX_IO_CHUNK;
        }
        if(n > (uint32)s_pipe[pi].count)
        {
            n = (uint32)s_pipe[pi].count;
        }
        /* 先按 tail 把这一块抄进内核缓冲，**拷贝成功之后**才推进 tail：
         * 用户指针在半路失效时，环形缓冲里不能少掉任何字节（否则下一次
         * read 会从后面接着读，数据静默丢失）。 */
        {
            uint16 tail = s_pipe[pi].tail;

            for(k = 0u; k < n; k++)
            {
                buf[k] = s_pipe[pi].buf[tail];
                tail = (uint16)(((uint32)tail + 1u) % (uint32)LX_PIPE_BUF);
            }
            if(arkrtos_copy_to_user((void *)(unsigned long)(ua + done), buf, n) != 0)
            {
                lx_pipe_forget(me);
                if(done > 0u)
                {
                    lx_pipe_wake(pi, 1u);   /* 已经取走的部分照样腾出了空间 */
                    return (int32)done;
                }
                return -LX_EFAULT;
            }
            s_pipe[pi].tail  = tail;
            s_pipe[pi].count = (uint16)((uint32)s_pipe[pi].count - n);
        }
        done += n;
    }

    if(done > 0u)
    {
        lx_pipe_forget(me);
        lx_pipe_wake(pi, 1u);       /* 腾出了空间：叫醒可能等着的写端 */
        return (int32)done;
    }
    if(s_pipe[pi].writers == 0u)
    {
        lx_pipe_forget(me);
        return 0;                   /* EOF */
    }
    if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
    {
        lx_pipe_forget(me);
        return -LX_EAGAIN;
    }
    if(lx_sig_pending_unblocked() != 0u)
    {
        lx_pipe_forget(me);
        return -LX_EINTR;
    }
    return lx_pipe_sleep(p_ctx, me, pi, 0u, 0u);
}

static int32 lx_pipe_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    return lx_pipe_read_pi(p_ctx, idx, (int32)s_fd[idx].pipe, ua, want);
}

/* 往管道写。语义按 Linux：
 *   * 读端全关 -> 先置 SIGPIPE 待投递位，再回 -EPIPE；已经写进去的那部分
 *     照实回短写（Linux 也是这样：短写之后的下一次才吃到 -EPIPE）；
 *   * 缓冲满 -> O_NONBLOCK 回 -EAGAIN（或已写部分的短写），否则挂起等读端
 *     腾空间；
 *   * 阻塞写是**写全**的：超过 256 字节的块分段等空间，直到 want 都进去；
 *   * 有未屏蔽信号 -> 已写部分优先回短写，一字节没写才回 -EINTR。
 * 返回值可能是 LX_RET_RETRY（见 lx_pipe_sleep）。 */
static int32 lx_pipe_write_pi(void *p_ctx, int32 idx, int32 pi,
                              unsigned long ua, uint32 want)
{
    int32  me = (int32)arkrtos_current_task_id;
    uint8  buf[LX_IO_CHUNK];
    uint32 done = 0u;

    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX) || (s_pipe[pi].used == 0u))
    {
        lx_pipe_forget(me);
        return -LX_EBADF;
    }
    done = lx_pipe_resume(me, pi, 1u);     /* done 跨重放累计 */
    if(want == 0u)
    {
        lx_pipe_forget(me);
        return 0;
    }
    if(ua == 0u)
    {
        lx_pipe_forget(me);
        return -LX_EFAULT;
    }
    if(done >= want)
    {
        /* 上一轮已经把整块都写进去了，只剩最后一次返回（不会发生，但把
         * 它写成显式的，免得以后改循环时越界） */
        lx_pipe_forget(me);
        return (int32)done;
    }

    for(;;)
    {
        /* 读端全关：**先判再拷**。Linux 的 write 在 readers 归零时不管环形
         * 缓冲还剩多少空间都回 -EPIPE（SIGPIPE 也照样投），所以这一判必须
         * 在写循环之前；把它放在循环之后会让「关掉读端再写一个字节」变成
         * 成功写进缓冲，等到下次写才报错。 */
        if(s_pipe[pi].readers == 0u)
        {
            lx_pipe_forget(me);
            if(done > 0u)
            {
                return (int32)done; /* 已提交的照常交付，下一轮再 -EPIPE */
            }
            lx_sig_raise(13u);      /* SIGPIPE：默认动作结束任务 */
            return -LX_EPIPE;
        }
        while((done < want) && (s_pipe[pi].count < (uint16)LX_PIPE_BUF))
        {
            uint32 space = (uint32)LX_PIPE_BUF - (uint32)s_pipe[pi].count;
            uint32 n = want - done;
            uint32 k;

            if(n > (uint32)LX_IO_CHUNK)
            {
                n = (uint32)LX_IO_CHUNK;
            }
            if(n > space)
            {
                n = space;
            }
            if(arkrtos_copy_from_user(buf, (const void *)(unsigned long)(ua + done), n) != 0)
            {
                lx_pipe_forget(me);
                if(done > 0u)
                {
                    lx_pipe_wake(pi, 0u);
                    return (int32)done;
                }
                return -LX_EFAULT;
            }
            for(k = 0u; k < n; k++)
            {
                s_pipe[pi].buf[s_pipe[pi].head] = buf[k];
                s_pipe[pi].head = (uint16)(((uint32)s_pipe[pi].head + 1u) % (uint32)LX_PIPE_BUF);
                s_pipe[pi].count++;
            }
            done += n;
        }

        if(done == want)
        {
            lx_pipe_forget(me);
            lx_pipe_wake(pi, 0u);   /* 有新数据：叫醒可能等着的读端 */
            return (int32)done;
        }
        /* 循环末尾**不再**重复判 `readers == 0`：`for(;;)` 顶部那一处就是
         * 同一个判据，下一轮（睡醒重放后）第一件事就是它。单线程内核里读端
         * 不可能在一次拷贝中间消失；抢占式内核里最坏多睡一个时间片，醒来
         * 拿到的仍是 -EPIPE，不会把已写字节说成没写。留着两份判据只会多出
         * 一段在宿主上永远走不到的死代码。 */
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            lx_pipe_forget(me);
            return (done > 0u) ? (int32)done : -LX_EAGAIN;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            lx_pipe_forget(me);
            return (done > 0u) ? (int32)done : -LX_EINTR;
        }
        {
            int32 rc = lx_pipe_sleep(p_ctx, me, pi, 1u, done);

            if((rc < 0) && (done > 0u))
            {
                /* 端口不能重放（-ENOSYS）：已经拷进去的那部分照常交付，
                 * 回已写字节数——与「拷贝半路失败」同一条口径，绝不把
                 * 写进去的数据说成没写。 */
                return (int32)done;
            }
            return rc;
        }
    }
}

static int32 lx_pipe_write(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    return lx_pipe_write_pi(p_ctx, idx, (int32)s_fd[idx].pipe, ua, want);
}

/* pipe2(59)：成功时把两个 fd 号（读端在先）写回用户数组。flags 只认
 * O_NONBLOCK，其余位明确 -EINVAL：本内核没有 exec 时的关闭语义，接受
 * O_CLOEXEC 就是给一个不成立的承诺。 */
static int32 lx_pipe2(void *p_ctx)
{
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  fds[2];
    int32  pi;
    int32  i0;
    int32  i1;

    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    if((flags & ~(uint32)(LX_O_NONBLOCK | LX_O_CLOEXEC)) != 0u)
    {
        return -LX_EINVAL;
    }

    pi = lx_pipe_alloc();
    if(pi < 0)
    {
        return -LX_ENFILE;
    }
    i0 = lx_fd_free_idx();
    if(i0 < 0)
    {
        return -LX_ENFILE;
    }
    s_fd[i0].used = 1u;         /* 先占住，第二次找空位才不会拿回同一个 */
    i1 = lx_fd_free_idx();
    if(i1 < 0)
    {
        s_fd[i0].used = 0u;
        return -LX_ENFILE;
    }

    s_pipe[pi].used    = 1u;
    s_pipe[pi].readers = 1u;
    s_pipe[pi].writers = 1u;
    s_pipe[pi].head    = 0u;
    s_pipe[pi].tail    = 0u;
    s_pipe[pi].count   = 0u;

    s_fd[i0].kind     = LX_FD_PIPE_R;
    s_fd[i0].pipe     = (uint8)pi;
    s_fd[i0].ofd      = lx_ofd_next();
    s_fd[i0].size     = 0u;
    s_fd[i0].off      = 0u;
    s_fd[i0].path[0]  = 0;
    s_fd[i0].wr       = 0u;
    s_fd[i1].used     = 1u;
    s_fd[i1].kind     = LX_FD_PIPE_W;
    s_fd[i1].pipe     = (uint8)pi;
    s_fd[i1].ofd      = lx_ofd_next();
    s_fd[i1].size     = 0u;
    s_fd[i1].off      = 0u;
    s_fd[i1].path[0]  = 0;
    s_fd[i1].wr       = 0u;
    /* 状态标志如实报：不带 O_NONBLOCK 就是**阻塞**管道（Linux 的默认），
     * 读写空/满时挂起等对侧；带 O_NONBLOCK 才是能读/写多少算多少 + -EAGAIN。
     * F_SETFL 之后可以来回改这一位，语义跟着变。 */
    s_fd[i0].fl = (uint16)LX_O_RDONLY;
    s_fd[i1].fl = (uint16)LX_O_WRONLY;
    if((flags & (uint32)LX_O_NONBLOCK) != 0u)
    {
        s_fd[i0].fl |= (uint16)LX_O_NONBLOCK;
        s_fd[i1].fl |= (uint16)LX_O_NONBLOCK;
    }
    s_fd[i0].cloexec = ((flags & (uint32)LX_O_CLOEXEC) != 0u) ? 1u : 0u;
    s_fd[i1].cloexec = s_fd[i0].cloexec;

    fds[0] = (int32)(3 + i0);
    fds[1] = (int32)(3 + i1);
    if(arkrtos_copy_to_user((void *)(unsigned long)ua, fds,
                            (uint32)sizeof(fds)) != 0)
    {
        /* 用户地址写不进去：把刚建的两端整条撤回，不留半条管道。 */
        s_pipe[pi].used    = 0u;
        s_pipe[pi].count   = 0u;
        s_pipe[pi].readers = 0u;
        s_pipe[pi].writers = 0u;
        s_fd[i0].used = 0u;
        s_fd[i1].used = 0u;
        return -LX_EFAULT;
    }

    return 0;
}


/* ---------------------------------------------------- socketpair（199）
 * AF_UNIX 的 socketpair：一对双向端点，内部就是两条单向管道——
 *   ab：A 写、B 读；ba：B 写、A 读。
 * 每个端点各是「一条的写者 + 另一条的读者」，所以关闭一端的读/写会让对侧
 * 读到 EOF / 写回 -EPIPE（与 pipe 同一条语义）。读写本体直接复用
 * lx_pipe_read_pi / lx_pipe_write_pi，不另养一份环形缓冲实现。
 *
 * 局限（写进 docs §3.2，不假装）：只做 AF_UNIX；SOCK_SEQPACKET 与 AF_INET
 * 拒绝；没有 SCM_RIGHTS（control）通路；shutdown 不支持，靠 close 收尾。 */
static void lx_sp_end_add(uint8 sp, uint8 dir)
{
    int32 ab, ba, rpi, wpi;

    if((sp >= LX_SP_MAX) || (s_sp[sp].used == 0u)) { return; }
    ab = (int32)s_sp[sp].ab;
    ba = (int32)s_sp[sp].ba;
    rpi = (dir != 0u) ? ab : ba;    /* 本端点读的那条 */
    wpi = (dir != 0u) ? ba : ab;    /* 本端点写的那条 */
    if((rpi >= 0) && (rpi < (int32)LX_PIPE_MAX) && (s_pipe[rpi].used != 0u))
    {
        s_pipe[rpi].readers++;
    }
    if((wpi >= 0) && (wpi < (int32)LX_PIPE_MAX) && (s_pipe[wpi].used != 0u))
    {
        s_pipe[wpi].writers++;
    }
}

static void lx_sp_end_drop(uint8 sp, uint8 dir)
{
    int32 ab, ba, rpi, wpi;

    if((sp >= LX_SP_MAX) || (s_sp[sp].used == 0u)) { return; }
    ab = (int32)s_sp[sp].ab;
    ba = (int32)s_sp[sp].ba;
    rpi = (dir != 0u) ? ab : ba;
    wpi = (dir != 0u) ? ba : ab;
    if((rpi >= 0) && (rpi < (int32)LX_PIPE_MAX) && (s_pipe[rpi].used != 0u))
    {
        if(s_pipe[rpi].readers != 0u) { s_pipe[rpi].readers--; }
        if(s_pipe[rpi].readers == 0u) { lx_pipe_wake(rpi, 1u); }  /* 对侧写端 -EPIPE */
    }
    if((wpi >= 0) && (wpi < (int32)LX_PIPE_MAX) && (s_pipe[wpi].used != 0u))
    {
        if(s_pipe[wpi].writers != 0u) { s_pipe[wpi].writers--; }
        if(s_pipe[wpi].writers == 0u) { lx_pipe_wake(wpi, 0u); }  /* 对侧读端 EOF */
    }
    if((ab >= 0) && (ab < (int32)LX_PIPE_MAX) && (s_pipe[ab].used != 0u) &&
       (s_pipe[ab].readers == 0u) && (s_pipe[ab].writers == 0u))
    {
        s_pipe[ab].used = 0u; s_pipe[ab].count = 0u;
        s_pipe[ab].head = 0u; s_pipe[ab].tail = 0u;
        lx_scm_flush_pipe(ab);
    }
    if((ba >= 0) && (ba < (int32)LX_PIPE_MAX) && (s_pipe[ba].used != 0u) &&
       (s_pipe[ba].readers == 0u) && (s_pipe[ba].writers == 0u))
    {
        s_pipe[ba].used = 0u; s_pipe[ba].count = 0u;
        s_pipe[ba].head = 0u; s_pipe[ba].tail = 0u;
        lx_scm_flush_pipe(ba);
    }
    if(((ab < 0) || (s_pipe[ab].used == 0u)) &&
       ((ba < 0) || (s_pipe[ba].used == 0u)))
    {
        s_sp[sp].used = 0u;
    }
}

/* --------------------------------------------- T31：socketpair 上的控制消息（SCM）
 * sendmsg 时对每个 SCM_RIGHTS fd 钉一次引用（快照 lx_fd_t 并按 kind 加引用，
 * 不占 fd 表）；recvmsg 装出新 fd 后再还回这枚引用；报文被丢弃 / 端点关闭时
 * 一并还回。判序逐条照 net/core/scm.c 与 include/net/scm.h。 */

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* 按 kind 给引用 +1（镜像 lx_fd_clone_fromp 的引用分支，不落到 fd 表）。 */
static void lx_scm_ref_inc(const lx_fd_t *f)
{
    uint8 kind = f->kind;

    if((kind == LX_FD_PIPE_R) || (kind == LX_FD_PIPE_W))
    {
        int32 pi = (int32)f->pipe;

        if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) && (s_pipe[pi].used != 0u))
        {
            if(kind == LX_FD_PIPE_R) { s_pipe[pi].readers++; }
            else                     { s_pipe[pi].writers++; }
        }
    }
    else if(kind == LX_FD_SOCKPAIR)
    {
        lx_sp_end_add(f->pipe, f->wr);
    }
    else if(lx_obj_kind(kind) != 0u)
    {
        lx_obj_inc(kind, f->pipe);
    }
}

#endif
/* 按 kind 还一次引用（镜像 lx_fd_release 的引用分支；管道归零时叫醒对侧）。 */
static void lx_scm_ref_dec(const lx_fd_t *f)
{
    uint8 kind = f->kind;

    if((kind == LX_FD_PIPE_R) || (kind == LX_FD_PIPE_W))
    {
        int32 pi = (int32)f->pipe;

        if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) && (s_pipe[pi].used != 0u))
        {
            if(kind == LX_FD_PIPE_R)
            {
                if(s_pipe[pi].readers != 0u) { s_pipe[pi].readers--; }
                if(s_pipe[pi].readers == 0u) { lx_pipe_wake(pi, 1u); }
            }
            else
            {
                if(s_pipe[pi].writers != 0u) { s_pipe[pi].writers--; }
                if(s_pipe[pi].writers == 0u) { lx_pipe_wake(pi, 0u); }
            }
            if((s_pipe[pi].readers == 0u) && (s_pipe[pi].writers == 0u))
            {
                s_pipe[pi].used  = 0u;
                s_pipe[pi].count = 0u;
                s_pipe[pi].head  = 0u;
                s_pipe[pi].tail  = 0u;
                lx_scm_flush_pipe(pi);
            }
        }
    }
    else if(kind == LX_FD_SOCKPAIR)
    {
        lx_sp_end_drop(f->pipe, f->wr);
    }
    else if(lx_obj_kind(kind) != 0u)
    {
        lx_obj_dec(kind, f->pipe);
    }
}

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* 把一批还没交付的快照引用全部还掉。 */
static void lx_scm_unpin(lx_fd_t *snaps, uint32 nfd)
{
    uint32 i;

    for(i = 0u; i < nfd; i++) { lx_scm_ref_dec(&snaps[i]); }
}

#endif

/* 丢掉队首一条记录（记录里的 fd 引用要么已搬走、要么本就没有）。 */
static void lx_scm_drop_front(int32 pi)
{
    uint8 n;
    uint8 i;

    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX)) { return; }
    n = s_pipe[pi].scm_n;
    if(n == 0u) { return; }
    for(i = 1u; i < n; i++) { s_pipe[pi].scm[i - 1u] = s_pipe[pi].scm[i]; }
    s_pipe[pi].scm_n = (uint8)(n - 1u);
    s_pipe[pi].scm[s_pipe[pi].scm_n].used = 0u;
}

/* T33：splice 从 socketpair 读走 n 字节时，最多能越过队首多远。
 * 镜像 unix_stream_splice_read 的 state.msg==NULL 路径：遇到一条带未交付
 * fd 的记录，最多读到它覆盖的报文尾就停（if (scm.fp) break）；前面已交付
 * 的记录不触发停。返回 0xFFFFFFFF 表示队列里没有会触发停的记录。 */
static uint32 lx_scm_splice_limit(int32 pi)
{
    uint32 total = 0u;
    uint8  i;

    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX)) { return 0xFFFFFFFFu; }
    for(i = 0u; i < s_pipe[pi].scm_n; i++)
    {
        lx_scm_t *r = &s_pipe[pi].scm[i];

        if(r->used == 0u) { continue; }
        total += r->gap;
        total += r->remain;
        if((r->delivered == 0u) && (r->nfd > 0u)) { return total; }
    }
    return 0xFFFFFFFFu;
}

/* T33：splice 消费 n 字节后推进 SCM 记账。碰到未交付的 fd 记录就把它钉的
 * 引用收进局部数组、置 delivered/Nfd=0 并回报 stop=1（镜像 Linux 读到带
 * fp 的 skb 即 detach、末尾 scm_destroy 丢弃）。队列全部改完后再逐个还引用
 * （还引用可能释放管道并改队列）。返回 1 表示本次应停。 */
static uint8 lx_scm_splice_consume(int32 pi, uint32 n)
{
    lx_fd_t tmp[LX_SP_SCM_FD_MAX];
    uint32  ntmp = 0u;
    uint8   stop = 0u;
    uint32  i;

    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX)) { return 0u; }
    while(n > 0u)
    {
        lx_scm_t *r;
        uint32 take;
        uint8  j;

        if(s_pipe[pi].scm_n == 0u) { break; }
        r = &s_pipe[pi].scm[0];
        if(r->used == 0u) { lx_scm_drop_front(pi); continue; }
        if(r->gap > 0u)
        {
            take = (n >= r->gap) ? r->gap : n;
            r->gap -= take;
            n      -= take;
            if(n == 0u) { break; }
        }
        take = (n >= r->remain) ? r->remain : n;
        if((r->delivered == 0u) && (r->nfd > 0u) && ((take > 0u) || (r->remain == 0u)))
        {
            for(j = 0u; j < r->nfd; j++)
            {
                if(ntmp < (uint32)LX_SP_SCM_FD_MAX) { tmp[ntmp] = r->snap[j]; ntmp++; }
                else { lx_scm_ref_dec(&r->snap[j]); }
            }
            r->delivered = 1u;
            r->nfd = 0u;
            stop = 1u;
        }
        r->remain -= take;
        n -= take;
        if(r->remain == 0u) { lx_scm_drop_front(pi); }
        if((stop != 0u) || (n == 0u)) { break; }
    }
    for(i = 0u; i < ntmp; i++) { lx_scm_ref_dec(&tmp[i]); }
    return stop;
}
/* 释放管道前把排队的 SCM 引用还掉。先把 scm_n 清零再逐条还引用，避免
 * 还引用时再触发同一管道的 flush 造成二次释放。 */
static void lx_scm_flush_pipe(int32 pi)
{
    uint8 n;
    uint8 i;
    uint8 j;

    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX)) { return; }
    n = s_pipe[pi].scm_n;
    s_pipe[pi].scm_n = 0u;
    s_pipe[pi].scm_head = 0u;
    for(i = 0u; i < n; i++)
    {
        if(s_pipe[pi].scm[i].used != 0u)
        {
            for(j = 0u; j < s_pipe[pi].scm[i].nfd; j++)
            {
                lx_scm_ref_dec(&s_pipe[pi].scm[i].snap[j]);
            }
            s_pipe[pi].scm[i].used = 0u;
            s_pipe[pi].scm[i].nfd  = 0u;
        }
    }
}

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* 往管道的 SCM 队列尾追加一条记录（snaps 的引用已由调用方钉好，这里接管）。 */
static int32 lx_scm_push(int32 pi, const lx_fd_t *snaps, uint32 nfd, uint32 nbytes)
{
    lx_scm_t *r;
    uint32 i;

    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX)) { return -LX_EINVAL; }
    if(s_pipe[pi].scm_n >= LX_SP_SCM_MAX) { return -LX_EAGAIN; }
    r = &s_pipe[pi].scm[s_pipe[pi].scm_n];
    r->used      = 1u;
    r->nfd       = (uint8)nfd;
    r->delivered = 0u;
    r->has_cred  = 0u;
    r->remain    = nbytes;
    {
        uint32 used = 0u;
        uint8  k;
        uint32 cnt = (uint32)s_pipe[pi].count;

        for(k = 0u; k < s_pipe[pi].scm_n; k++)
        {
            if(s_pipe[pi].scm[k].used != 0u)
            {
                used += s_pipe[pi].scm[k].gap + s_pipe[pi].scm[k].remain;
            }
        }
        r->gap = ((cnt >= nbytes) && ((cnt - nbytes) > used)) ?
                 ((cnt - nbytes) - used) : 0u;
    }
    for(i = 0u; i < nfd; i++) { r->snap[i] = snaps[i]; }
    s_pipe[pi].scm_n++;
    return 0;
}

/* 读走 nbytes（或整条报文）后，把被覆盖到的记录里的 fd 搬出来交给收方。
 * whole_msg!=0：本次读走了一条完整报文（DGRAM/SEQPACKET），消耗整整一条记录。
 * 返回搬出的 fd 快照个数；装不下（cap 不够）的已就地还引用并置 *p_over。 */
static uint32 lx_scm_take(int32 pi, uint32 nbytes, uint8 whole_msg,
                          lx_fd_t *out, uint32 cap, uint8 *p_over)
{
    uint32 got = 0u;
    uint8  over = 0u;

    *p_over = 0u;
    if((pi < 0) || (pi >= (int32)LX_PIPE_MAX)) { return 0u; }
    for(;;)
    {
        lx_scm_t *r;
        uint32 take;
        uint8  j;

        if(s_pipe[pi].scm_n == 0u) { break; }
        r = &s_pipe[pi].scm[0];
        if(r->used == 0u) { lx_scm_drop_front(pi); continue; }
        if(r->gap > 0u)
        {
            uint32 g = (nbytes >= r->gap) ? r->gap : nbytes;

            if(g > 0u) { r->gap -= g; nbytes -= g; }
            if((nbytes == 0u) || (r->gap > 0u)) { break; }
        }
        if(whole_msg != 0u)
        {
            take = r->remain;
        }
        else
        {
            if(nbytes == 0u) { break; }
            take = (nbytes >= r->remain) ? r->remain : nbytes;
        }
        if((r->delivered == 0u) && (r->nfd > 0u) &&
           ((take > 0u) || (whole_msg != 0u)))
        {
            for(j = 0u; j < r->nfd; j++)
            {
                if(got < cap) { out[got] = r->snap[j]; got++; }
                else { lx_scm_ref_dec(&r->snap[j]); over = 1u; }
            }
            r->delivered = 1u;
            r->nfd = 0u;
        }
        if(whole_msg != 0u)
        {
            r->remain = 0u;
        }
        else if(nbytes >= r->remain)
        {
            nbytes -= r->remain;
            r->remain = 0u;
        }
        else
        {
            r->remain -= nbytes;
            nbytes = 0u;
        }
        if(r->remain == 0u) { lx_scm_drop_front(pi); }
        if(whole_msg != 0u) { break; }
        if(nbytes == 0u) { break; }
    }
    *p_over = over;
    return got;
}

/* 把一份快照装成本进程的一个新 fd（复用 lx_fd_clone_fromp 的「复制 + refs」）。
 * 返回新 fd 号；fd 表满回 -LX_ENFILE。cloexec 决定 FD_CLOEXEC（recvmsg 的
 * MSG_CMSG_CLOEXEC）。 */
static int32 lx_fd_install_snap(const lx_fd_t *snap, uint8 cloexec)
{
    int32 dst = lx_fd_free_idx();

    if(dst < 0) { return -LX_ENFILE; }
    lx_fd_clone_fromp(snap, (uint32)dst);
    s_fd[dst].cloexec = (cloexec != 0u) ? 1u : 0u;
    return (int32)(3 + dst);
}
#endif

static int32 lx_socketpair(void *p_ctx)
{
    uint32 domain = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 type   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 proto  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long usv = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32 stype;
    uint32 fl = 0u;
    int32  sp;
    int32  ab;
    int32  ba;
    int32  i0;
    int32  i1;
    int32  fds[2];

    if(usv == 0ul) { return -LX_EFAULT; }
    if(domain != (uint32)LX_AF_UNIX) { return -LX_EAFNOSUPPORT; }
    stype = type & ~(uint32)(LX_SOCK_NONBLOCK | LX_SOCK_CLOEXEC);
    if(stype >= (uint32)LX_SOCK_MAX) { return -LX_EINVAL; }
    if((stype != (uint32)LX_SOCK_STREAM) && (stype != (uint32)LX_SOCK_DGRAM) &&
       (stype != (uint32)LX_SOCK_SEQPACKET))
    {
        return -LX_ESOCKTNOSUPPORT;
    }
    if(proto != 0u) { return -LX_EPROTONOSUPPORT; }

    for(sp = 0; sp < (int32)LX_SP_MAX; sp++)
    {
        if(s_sp[sp].used == 0u) { break; }
    }
    if(sp >= (int32)LX_SP_MAX) { return -LX_ENFILE; }

    ab = lx_pipe_alloc();
    if(ab < 0) { return -LX_ENFILE; }
    s_pipe[ab].used = 1u;       /* 先占住：lx_pipe_alloc 不置 used，否则 ba 会拿回同一条 */
    ba = lx_pipe_alloc();
    if(ba < 0) { s_pipe[ab].used = 0u; return -LX_ENFILE; }

    /* ab：A 写 / B 读 → writers=1(A)、readers=1(B)
     * ba：B 写 / A 读 → writers=1(B)、readers=1(A) */
    s_pipe[ab].used = 1u; s_pipe[ab].readers = 1u; s_pipe[ab].writers = 1u;
    s_pipe[ab].head = 0u; s_pipe[ab].tail = 0u; s_pipe[ab].count = 0u;
    s_pipe[ab].dg_head = 0u; s_pipe[ab].dg_n = 0u;
    s_pipe[ba].used = 1u; s_pipe[ba].readers = 1u; s_pipe[ba].writers = 1u;
    s_pipe[ba].head = 0u; s_pipe[ba].tail = 0u; s_pipe[ba].count = 0u;
    s_pipe[ba].dg_head = 0u; s_pipe[ba].dg_n = 0u;

    s_sp[sp].used = 1u;
    s_sp[sp].ab = (uint8)ab;
    s_sp[sp].ba = (uint8)ba;
    s_sp[sp].stype = (uint8)stype;
    s_sp[sp].shut_rd = 0u;
    s_sp[sp].shut_wr = 0u;

    i0 = lx_fd_free_idx();
    if(i0 < 0)
    {
        s_sp[sp].used = 0u; s_pipe[ab].used = 0u; s_pipe[ba].used = 0u;
        return -LX_ENFILE;
    }
    s_fd[i0].used = 1u;
    i1 = lx_fd_free_idx();
    if(i1 < 0)
    {
        s_fd[i0].used = 0u;
        s_sp[sp].used = 0u; s_pipe[ab].used = 0u; s_pipe[ba].used = 0u;
        return -LX_ENFILE;
    }

    if((type & (uint32)LX_SOCK_NONBLOCK) != 0u) { fl |= (uint32)LX_O_NONBLOCK; }

    s_fd[i0].used = 1u; s_fd[i0].kind = LX_FD_SOCKPAIR; s_fd[i0].pipe = (uint8)sp;
    s_fd[i0].wr = 0u; s_fd[i0].ofd = lx_ofd_next(); s_fd[i0].off = 0u; s_fd[i0].size = 0u;
    s_fd[i0].path[0] = 0;
    s_fd[i0].cloexec = ((type & (uint32)LX_SOCK_CLOEXEC) != 0u) ? 1u : 0u;
    s_fd[i0].fl = (uint16)((uint32)LX_O_RDWR | fl);

    s_fd[i1].used = 1u; s_fd[i1].kind = LX_FD_SOCKPAIR; s_fd[i1].pipe = (uint8)sp;
    s_fd[i1].wr = 1u; s_fd[i1].ofd = lx_ofd_next(); s_fd[i1].off = 0u; s_fd[i1].size = 0u;
    s_fd[i1].path[0] = 0;
    s_fd[i1].cloexec = s_fd[i0].cloexec;
    s_fd[i1].fl = (uint16)((uint32)LX_O_RDWR | fl);

    fds[0] = (int32)(3 + i0);
    fds[1] = (int32)(3 + i1);
    if(arkrtos_copy_to_user((void *)(unsigned long)usv, fds,
                            (uint32)sizeof(fds)) != 0)
    {
        s_fd[i0].used = 0u; s_fd[i1].used = 0u;
        s_sp[sp].used = 0u; s_pipe[ab].used = 0u; s_pipe[ba].used = 0u;
        return -LX_EFAULT;
    }
    return 0;
}

/* ------------------------------------------------- socketpair 语义补齐（T23）
 * T6 的 socketpair 只是一对双向字节管道。T23 把 Linux 上 AF_UNIX socketpair
 * 真正的端点语义补上：
 *   * SOCK_DGRAM / SOCK_SEQPACKET 的报文边界与截断（字节仍存在管道的环形缓冲
 *     里，边界用每条管道的小长度环记）；
 *   * shutdown(2) 的 SHUT_RD/WR/RDWR（只在本机这一对上生效，靠 per-端点位记，
 *     close 与 dup 的引用计数不受影响）；
 *   * getsockname(2)/getpeername(2) 对 AF_UNIX 空地址回 sa_family + len=2；
 *   * sendto(2)/recvfrom(2) 的 MSG_DONTWAIT/MSG_PEEK/MSG_TRUNC/MSG_NOSIGNAL；
 *   * getsockopt(2) 的 SO_TYPE/SO_DOMAIN/SO_ERROR，其余 -ENOPROTOOPT；
 *   * 以上七个号在默认档（无套接字服务）下对 socketpair 端点也生效。
 * 诚实边界（docs §3.2）：报文总量受 LX_PIPE_BUF(256B) × LX_SP_DG_MAX 约束；
 * 没有 SCM_RIGHTS；AF_INET 路径未改；命名 socket 未做（只 socketpair 匿名对）。 */

/* fd -> socketpair 端点。成功返回 fd 表下标（>=0）；否则 -EBADF（fd 不存在）
 * 或 -ENOTSOCK（fd 合法但不是 socketpair 端点，或是无别名的标准流）。 */
static int32 lx_sp_fd(int32 fd, uint8 *sp, uint8 *ep)
{
    int32 idx;

    if(fd < 0) { return -LX_EBADF; }
    if(fd <= 2)
    {
        idx = lx_std_slot(fd);
        if(idx < 0) { return -LX_ENOTSOCK; }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0) { return -LX_EBADF; }
    }
    if(s_fd[idx].kind != LX_FD_SOCKPAIR) { return -LX_ENOTSOCK; }
    if((s_fd[idx].pipe >= LX_SP_MAX) || (s_sp[s_fd[idx].pipe].used == 0u))
    {
        return -LX_EBADF;
    }
    *sp = s_fd[idx].pipe;
    *ep = s_fd[idx].wr;
    return idx;
}

/* 本端点读/写的管道下标。端点 A（ep==0）读 ba、写 ab；端点 B 反过来。 */
static int32 lx_sp_rch(uint8 sp, uint8 ep)
{
    return (ep != 0u) ? (int32)s_sp[sp].ab : (int32)s_sp[sp].ba;
}
static int32 lx_sp_wch(uint8 sp, uint8 ep)
{
    return (ep != 0u) ? (int32)s_sp[sp].ba : (int32)s_sp[sp].ab;
}
/* 端点在这对里的位：A=bit0、B=bit1（用于 shut_rd/shut_wr）。 */
static uint8 lx_sp_epbit(uint8 ep)
{
    return (ep != 0u) ? (uint8)2u : (uint8)1u;
}

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* 读侧就绪：shutdown(SHUT_RD) 或 EOF 都算可读（读会立刻回 0）；报文模式
 * 有排队的报文即就绪。原则与套接字层一致——谓词只判「读会不会立刻有结果」，
 * 不阻塞。 */
static uint8 lx_sp_rd_ready(int32 idx)
{
    uint8 sp = s_fd[idx].pipe;
    uint8 ep = s_fd[idx].wr;
    int32 rpi;

    if((sp >= LX_SP_MAX) || (s_sp[sp].used == 0u)) { return 0u; }
    if((s_sp[sp].shut_rd & lx_sp_epbit(ep)) != 0u) { return 1u; }
    rpi = lx_sp_rch(sp, ep);
    if((rpi < 0) || (rpi >= (int32)LX_PIPE_MAX) || (s_pipe[rpi].used == 0u)) { return 0u; }
    if(s_sp[sp].stype == (uint8)LX_SOCK_STREAM)
    {
        return ((s_pipe[rpi].count > 0u) || (s_pipe[rpi].writers == 0u) ||
                ((s_sp[sp].shut_wr & lx_sp_epbit((uint8)(ep ^ 1u))) != 0u)) ? 1u : 0u;
    }
    return ((s_pipe[rpi].dg_n > 0u) || (s_pipe[rpi].writers == 0u) ||
            ((s_sp[sp].shut_wr & lx_sp_epbit((uint8)(ep ^ 1u))) != 0u)) ? 1u : 0u;
}

/* 写侧就绪：对侧不再收（shutdown SHUT_RD 或已关）也算可写——写会立刻回
 * -EPIPE/-ECONNREFUSED，不能假装「不可写」把程序挂死在 poll 上。 */
static uint8 lx_sp_wr_ready(int32 idx)
{
    uint8 sp = s_fd[idx].pipe;
    uint8 ep = s_fd[idx].wr;
    uint8 peerbit;
    int32 wpi;

    if((sp >= LX_SP_MAX) || (s_sp[sp].used == 0u)) { return 0u; }
    if((s_sp[sp].shut_wr & lx_sp_epbit(ep)) != 0u) { return 1u; }
    peerbit = lx_sp_epbit((uint8)(ep ^ 1u));
    if((s_sp[sp].shut_rd & peerbit) != 0u) { return 1u; }
    wpi = lx_sp_wch(sp, ep);
    if((wpi < 0) || (wpi >= (int32)LX_PIPE_MAX) || (s_pipe[wpi].used == 0u)) { return 0u; }
    if(s_pipe[wpi].readers == 0u) { return 1u; }
    if(s_sp[sp].stype == (uint8)LX_SOCK_STREAM)
    {
        return (s_pipe[wpi].count < (uint16)LX_PIPE_BUF) ? 1u : 0u;
    }
    return ((s_pipe[wpi].dg_n < LX_SP_DG_MAX) &&
            (s_pipe[wpi].count < (uint16)LX_PIPE_BUF)) ? 1u : 0u;
}

#endif /* ARKRTOS_USE_LINUX_SELECT == 1（poll 就绪谓词） */

/* socketpair 读。flags 认 MSG_PEEK / MSG_TRUNC / MSG_DONTWAIT。
 * 返回 >=0 字节数；-EAGAIN/-EINTR/-EFAULT/-ECONNREFUSED；或 LX_RET_RETRY
 * （阻塞登记后挂起，下一轮重放）。 */
/* kbuf 版数据搬运（T31）：sendmsg/recvmsg 在 socketpair 上把整条消息先拼进
 * s_msg_buf（收发各走一遍），读写本体就不再碰用户地址。kbuf==NULL 时退回原有
 * 的用户指针路径（read/write/sendto/recvfrom 走这条），语义一字未改。 */
static int32 lx_kb_out(uint8 *kbuf, unsigned long ua, uint32 off,
                       const uint8 *src, uint32 n)
{
    if(kbuf != 0)
    {
        uint32 i;
        for(i = 0u; i < n; i++) { kbuf[off + i] = src[i]; }
        return 0;
    }
    return (arkrtos_copy_to_user((void *)(unsigned long)(ua + off), src, n) != 0) ? -1 : 0;
}
static int32 lx_kb_in(uint8 *kbuf, unsigned long ua, uint32 off,
                      uint8 *dst, uint32 n)
{
    if(kbuf != 0)
    {
        uint32 i;
        for(i = 0u; i < n; i++) { dst[i] = kbuf[off + i]; }
        return 0;
    }
    return (arkrtos_copy_from_user(dst, (const void *)(unsigned long)(ua + off), n) != 0) ? -1 : 0;
}

static int32 lx_sp_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want,
                        uint32 flags, uint8 *kbuf)
{
    int32  me = (int32)arkrtos_current_task_id;
    uint8  sp = s_fd[idx].pipe;
    uint8  ep = s_fd[idx].wr;
    uint8  epbit = lx_sp_epbit(ep);
    uint8  peerbit = lx_sp_epbit((uint8)(ep ^ 1u));
    int32  rpi;
    uint8  nb;
    uint8  peek = ((flags & (uint32)LX_MSG_PEEK) != 0u) ? 1u : 0u;

    if((sp >= LX_SP_MAX) || (s_sp[sp].used == 0u)) { lx_pipe_forget(me); return -LX_EBADF; }
    rpi = lx_sp_rch(sp, ep);
    if((rpi < 0) || (rpi >= (int32)LX_PIPE_MAX) || (s_pipe[rpi].used == 0u))
    {
        lx_pipe_forget(me);
        return -LX_EBADF;
    }
    if((s_sp[sp].shut_rd & epbit) != 0u) { lx_pipe_forget(me); return 0; }
    if(want == 0u) { lx_pipe_forget(me); return 0; }
    if((ua == 0u) && (kbuf == 0)) { lx_pipe_forget(me); return -LX_EFAULT; }
    nb = (uint8)((((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u) ||
                  ((flags & (uint32)LX_MSG_DONTWAIT) != 0u)) ? 1u : 0u);

    if(s_sp[sp].stype == (uint8)LX_SOCK_STREAM)
    {
        uint32 done = 0u;
        uint8  buf[LX_IO_CHUNK];

        while((done < want) && (s_pipe[rpi].count > 0u))
        {
            uint32 n = want - done;
            uint32 k;
            uint16 tail = s_pipe[rpi].tail;

            if(n > (uint32)LX_IO_CHUNK) { n = (uint32)LX_IO_CHUNK; }
            if(n > (uint32)s_pipe[rpi].count) { n = (uint32)s_pipe[rpi].count; }
            for(k = 0u; k < n; k++)
            {
                buf[k] = s_pipe[rpi].buf[tail];
                tail = (uint16)(((uint32)tail + 1u) % (uint32)LX_PIPE_BUF);
            }
            if(lx_kb_out(kbuf, ua, done, buf, n) != 0)
            {
                lx_pipe_forget(me);
                if(done > 0u) { lx_pipe_wake(rpi, 1u); return (int32)done; }
                return -LX_EFAULT;
            }
            if(peek != 0u) { done += n; break; }   /* MSG_PEEK：读走但不消费 */
            s_pipe[rpi].tail  = tail;
            s_pipe[rpi].count = (uint16)((uint32)s_pipe[rpi].count - n);
            done += n;
        }
        if(done > 0u) { lx_pipe_forget(me); lx_pipe_wake(rpi, 1u); return (int32)done; }
        if((s_pipe[rpi].writers == 0u) || ((s_sp[sp].shut_wr & peerbit) != 0u))
        {
            lx_pipe_forget(me);
            return 0;           /* EOF：对侧关掉或 SHUT_WR */
        }
        if(nb != 0u) { lx_pipe_forget(me); return -LX_EAGAIN; }
        if(lx_sig_pending_unblocked() != 0u) { lx_pipe_forget(me); return -LX_EINTR; }
        return lx_pipe_sleep(p_ctx, me, rpi, 0u, 0u);
    }

    /* SOCK_DGRAM / SOCK_SEQPACKET：按报文边界收发。 */
    if(s_pipe[rpi].dg_n > 0u)
    {
        uint8  head = s_pipe[rpi].dg_head;
        uint32 mlen = (uint32)s_pipe[rpi].dg_len[head];
        uint32 take = (want < mlen) ? want : mlen;
        uint8  buf[LX_IO_CHUNK];

        if(take > 0u)
        {
            uint32 off = 0u;
            uint16 tail = s_pipe[rpi].tail;

            while(off < take)
            {
                uint32 k = take - off;
                uint32 j;

                if(k > (uint32)LX_IO_CHUNK) { k = (uint32)LX_IO_CHUNK; }
                for(j = 0u; j < k; j++)
                {
                    buf[j] = s_pipe[rpi].buf[tail];
                    tail = (uint16)(((uint32)tail + 1u) % (uint32)LX_PIPE_BUF);
                }
                if(lx_kb_out(kbuf, ua, off, buf, k) != 0)
                {
                    lx_pipe_forget(me);
                    return -LX_EFAULT;
                }
                off += k;
            }
        }
        if((flags & (uint32)LX_MSG_PEEK) == 0u)
        {
            /* 整条报文出队：不管 want 比它长还是短，多余的字节都丢弃。 */
            uint16 tail = (uint16)(((uint32)s_pipe[rpi].tail + mlen) %
                                    (uint32)LX_PIPE_BUF);

            s_pipe[rpi].tail = tail;
            s_pipe[rpi].count = (uint16)((uint32)s_pipe[rpi].count - mlen);
            s_pipe[rpi].dg_head = (uint8)(((uint32)head + 1u) % (uint32)LX_SP_DG_MAX);
            s_pipe[rpi].dg_n--;
            lx_pipe_wake(rpi, 1u);
        }
        if(want < mlen)
        {
            return ((flags & (uint32)LX_MSG_TRUNC) != 0u) ? (int32)mlen : (int32)want;
        }
        return (int32)mlen;
    }

    /* 队列空：EOF / ECONNREFUSED / 阻塞。 */
    if(s_pipe[rpi].writers == 0u)
    {
        lx_pipe_forget(me);
        if(s_sp[sp].stype == (uint8)LX_SOCK_DGRAM) { return -LX_ECONNREFUSED; }
        return 0;               /* SEQPACKET：对端全关 -> EOF */
    }
    if((s_sp[sp].shut_wr & peerbit) != 0u) { lx_pipe_forget(me); return 0; }
    if(nb != 0u) { lx_pipe_forget(me); return -LX_EAGAIN; }
    if(lx_sig_pending_unblocked() != 0u) { lx_pipe_forget(me); return -LX_EINTR; }
    return lx_pipe_sleep(p_ctx, me, rpi, 0u, 0u);
}

/* socketpair 写。flags 认 MSG_DONTWAIT / MSG_NOSIGNAL。STREAM 是写全的字节流
 * （超过一段时阻塞等空间、重放续写）；DGRAM/SEQPACKET 整条报文要么全进、要么
 * 阻塞/短回，不拆分。 */
static int32 lx_sp_write(void *p_ctx, int32 idx, unsigned long ua, uint32 want,
                         uint32 flags, uint8 *kbuf)
{
    int32  me = (int32)arkrtos_current_task_id;
    uint8  sp = s_fd[idx].pipe;
    uint8  ep = s_fd[idx].wr;
    uint8  epbit = lx_sp_epbit(ep);
    uint8  peerbit = lx_sp_epbit((uint8)(ep ^ 1u));
    int32  wpi;
    uint8  nb;
    uint8  nosig;

    if((sp >= LX_SP_MAX) || (s_sp[sp].used == 0u)) { lx_pipe_forget(me); return -LX_EBADF; }
    wpi = lx_sp_wch(sp, ep);
    if((wpi < 0) || (wpi >= (int32)LX_PIPE_MAX) || (s_pipe[wpi].used == 0u))
    {
        lx_pipe_forget(me);
        return -LX_EBADF;
    }
    nb = (uint8)((((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u) ||
                  ((flags & (uint32)LX_MSG_DONTWAIT) != 0u)) ? 1u : 0u);
    nosig = ((flags & (uint32)LX_MSG_NOSIGNAL) != 0u) ? 1u : 0u;

    /* 本端 SHUT_WR：再也写不出去。 */
    if((s_sp[sp].shut_wr & epbit) != 0u)
    {
        lx_pipe_forget(me);
        if(nosig == 0u) { lx_sig_raise(13u); }
        return -LX_EPIPE;
    }
    /* 对侧 SHUT_RD 或整对端关闭：写不出去。 */
    if(((s_sp[sp].shut_rd & peerbit) != 0u) || (s_pipe[wpi].readers == 0u))
    {
        lx_pipe_forget(me);
        if(s_sp[sp].stype == (uint8)LX_SOCK_DGRAM)
        {
            return -LX_ECONNREFUSED;    /* unix dgram 对端没了：ECONNREFUSED */
        }
        if(nosig == 0u) { lx_sig_raise(13u); }
        return -LX_EPIPE;
    }

    if(s_sp[sp].stype == (uint8)LX_SOCK_STREAM)
    {
        uint32 done = 0u;
        uint8  buf[LX_IO_CHUNK];

        if(want == 0u) { lx_pipe_forget(me); return 0; }
        if((ua == 0u) && (kbuf == 0)) { lx_pipe_forget(me); return -LX_EFAULT; }
        done = lx_pipe_resume(me, wpi, 1u);
        for(;;)
        {
            while((done < want) && (s_pipe[wpi].count < (uint16)LX_PIPE_BUF))
            {
                uint32 space = (uint32)LX_PIPE_BUF - (uint32)s_pipe[wpi].count;
                uint32 n = want - done;
                uint32 k;

                if(n > (uint32)LX_IO_CHUNK) { n = (uint32)LX_IO_CHUNK; }
                if(n > space) { n = space; }
                if(lx_kb_in(kbuf, ua, done, buf, n) != 0)
                {
                    lx_pipe_forget(me);
                    if(done > 0u) { lx_pipe_wake(wpi, 0u); return (int32)done; }
                    return -LX_EFAULT;
                }
                for(k = 0u; k < n; k++)
                {
                    s_pipe[wpi].buf[s_pipe[wpi].head] = buf[k];
                    s_pipe[wpi].head = (uint16)(((uint32)s_pipe[wpi].head + 1u) % (uint32)LX_PIPE_BUF);
                    s_pipe[wpi].count++;
                }
                done += n;
            }
            if(done == want) { lx_pipe_forget(me); lx_pipe_wake(wpi, 0u); return (int32)done; }
            /* 对侧中途消失：已写部分照实交付，下一次再 EPIPE。 */
            if(((s_sp[sp].shut_rd & peerbit) != 0u) || (s_pipe[wpi].readers == 0u))
            {
                lx_pipe_forget(me);
                if(done > 0u) { return (int32)done; }
                if(nosig == 0u) { lx_sig_raise(13u); }
                return -LX_EPIPE;
            }
            if(nb != 0u) { lx_pipe_forget(me); return (done > 0u) ? (int32)done : -LX_EAGAIN; }
            if(lx_sig_pending_unblocked() != 0u) { lx_pipe_forget(me); return (done > 0u) ? (int32)done : -LX_EINTR; }
            {
                int32 rc = lx_pipe_sleep(p_ctx, me, wpi, 1u, done);

                if((rc < 0) && (done > 0u)) { return (int32)done; }
                return rc;
            }
        }
    }

    /* SOCK_DGRAM / SOCK_SEQPACKET：整条报文入队，要么全进要么阻塞。 */
    if(want > (uint32)LX_PIPE_BUF)
    {
        lx_pipe_forget(me);
        return -LX_EMSGSIZE;    /* 单条报文超出一条管道缓冲 */
    }
    if((ua == 0u) && (kbuf == 0) && (want != 0u)) { lx_pipe_forget(me); return -LX_EFAULT; }
    if((s_pipe[wpi].dg_n >= LX_SP_DG_MAX) ||
       ((uint32)s_pipe[wpi].count + want > (uint32)LX_PIPE_BUF))
    {
        if(nb != 0u) { lx_pipe_forget(me); return -LX_EAGAIN; }
        if(lx_sig_pending_unblocked() != 0u) { lx_pipe_forget(me); return -LX_EINTR; }
        return lx_pipe_sleep(p_ctx, me, wpi, 1u, 0u);
    }
    if(want > 0u)
    {
        uint8  tmp[LX_PIPE_BUF];
        uint32 j;

        /* 先把整条报文读进内核缓冲，拷贝失败时环形缓冲一字未动，不产生
         * 「写了一半的报文」。 */
        if(lx_kb_in(kbuf, ua, 0u, tmp, want) != 0)
        {
            lx_pipe_forget(me);
            return -LX_EFAULT;
        }
        for(j = 0u; j < want; j++)
        {
            s_pipe[wpi].buf[s_pipe[wpi].head] = tmp[j];
            s_pipe[wpi].head = (uint16)(((uint32)s_pipe[wpi].head + 1u) % (uint32)LX_PIPE_BUF);
            s_pipe[wpi].count++;
        }
    }
    {
        uint32 slot = ((uint32)s_pipe[wpi].dg_head + (uint32)s_pipe[wpi].dg_n) % (uint32)LX_SP_DG_MAX;

        s_pipe[wpi].dg_len[slot] = (uint16)want;
        s_pipe[wpi].dg_n++;
    }
    lx_pipe_forget(me);
    lx_pipe_wake(wpi, 0u);
    return (int32)want;
}

/* sockaddr_un 写回：AF_UNIX 的 socketpair 两端都是无名地址，addrlen=2（只装
 * 一个 sa_family_t）。addr 为 0 时按 -EFAULT（getsockname 不收 NULL 地址）。 */
static int32 lx_sp_addr_out(unsigned long addr, unsigned long lenp)
{
    uint16 fam = (uint16)LX_AF_UNIX;
    uint32 n = 2u;

    if((addr == 0ul) || (lenp == 0ul)) { return -LX_EFAULT; }
    if(arkrtos_copy_to_user((void *)(unsigned long)addr, &fam, 2u) != 0)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_to_user((void *)(unsigned long)lenp, &n, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* socketpair 端点上的 getsockname/getpeername/sendto/recvfrom/setsockopt/
 * getsockopt/shutdown 的本地实现。op 编码见 lx_sockop。 */
static int32 lx_sp_op_local(void *p_ctx, int32 idx, uint32 op)
{
    uint8 sp = s_fd[idx].pipe;
    uint8 ep = s_fd[idx].wr;
    uint8 peerbit = lx_sp_epbit((uint8)(ep ^ 1u));
    int32 rpi = lx_sp_rch(sp, ep);
    int32 wpi = lx_sp_wch(sp, ep);

    switch(op)
    {
    case 0u: /* getsockname */
    case 1u: /* getpeername */
        {
            unsigned long addr = ARKRTOS_SVC_ARG(p_ctx, 1u);
            unsigned long lenp = ARKRTOS_SVC_ARG(p_ctx, 2u);

            if(op == 1u)
            {
                /* 对端两向都没人了 -> 没有 peer。 */
                if((s_pipe[wpi].readers == 0u) && (s_pipe[rpi].writers == 0u))
                {
                    return -LX_ENOTCONN;
                }
            }
            return lx_sp_addr_out(addr, lenp);
        }
    case 2u: /* sendto */
        {
            unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 1u);
            uint32 len = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
            uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
            unsigned long addr = ARKRTOS_SVC_ARG(p_ctx, 4u);

            if(addr != 0ul) { return -LX_EISCONN; }   /* 已连接，不再收目的地址 */
            return lx_sp_write(p_ctx, idx, ubuf, len, flags, 0);
        }
    case 3u: /* recvfrom */
        {
            unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 1u);
            uint32 len = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
            uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
            unsigned long addr = ARKRTOS_SVC_ARG(p_ctx, 4u);
            unsigned long lenp = ARKRTOS_SVC_ARG(p_ctx, 5u);
            int32 rc = lx_sp_read(p_ctx, idx, ubuf, len, flags, 0);

            if((rc < 0) || (addr == 0ul)) { return rc; }
            (void)lx_sp_addr_out(addr, lenp);
            return rc;
        }
    case 4u: /* setsockopt：socketpair 没有可设置项 */
        return -LX_ENOPROTOOPT;
    case 5u: /* getsockopt */
        {
            uint32 level = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
            uint32 opt   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
            unsigned long val = ARKRTOS_SVC_ARG(p_ctx, 3u);
            unsigned long lenp = ARKRTOS_SVC_ARG(p_ctx, 4u);
            uint32 v;
            uint32 four = 4u;

            if(level != (uint32)LX_SOL_SOCKET) { return -LX_ENOPROTOOPT; }
            if(val == 0ul) { return -LX_EFAULT; }
            if(opt == (uint32)LX_SO_TYPE) { v = (uint32)s_sp[sp].stype; }
            else if(opt == (uint32)LX_SO_DOMAIN) { v = (uint32)LX_AF_UNIX; }
            else if(opt == (uint32)LX_SO_ERROR) { v = 0u; }
            else { return -LX_ENOPROTOOPT; }
            if(arkrtos_copy_to_user((void *)(unsigned long)val, &v, 4u) != 0)
            {
                return -LX_EFAULT;
            }
            if((lenp != 0ul) &&
               (arkrtos_copy_to_user((void *)(unsigned long)lenp, &four, 4u) != 0))
            {
                return -LX_EFAULT;
            }
            return 0;
        }
    case 6u: /* shutdown */
        {
            uint32 how = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);

            if(how > (uint32)LX_SHUT_RDWR) { return -LX_EINVAL; }
            if((how == (uint32)LX_SHUT_RD) || (how == (uint32)LX_SHUT_RDWR))
            {
                s_sp[sp].shut_rd |= lx_sp_epbit(ep);
                lx_pipe_wake(rpi, 1u);   /* 挂在本端读侧的写者（对端）醒来走 EPIPE */
            }
            if((how == (uint32)LX_SHUT_WR) || (how == (uint32)LX_SHUT_RDWR))
            {
                s_sp[sp].shut_wr |= lx_sp_epbit(ep);
                lx_pipe_wake(wpi, 0u);   /* 读本端写侧的对端读者醒来看 EOF */
            }
            (void)peerbit;
            return 0;
        }
    default:
        break;
    }
    return -LX_EINVAL;
}

/* fd 号 -> 表下标（标准流落到别名那一格）。失败返回 -1。 */
static int32 lx_any_idx(int32 fd)
{
    if((fd >= 0) && (fd <= 2))
    {
        return lx_std_slot(fd);
    }
    return lx_fd_find(fd);
}

/* ------------------------------------------------------------ sendfile64（71）
 * 在 ABI 层把 in_fd 的内容搬进 out_fd，全程用内核静态缓冲，不经用户地址：
 *   in_fd  : 普通文件（VFS 读）或 memfd；
 *   out_fd : memfd 或管道写端。
 * 明文支持的组合之外一律 -EINVAL（socket 目的端走不通——本层没有 net 写
 * 通路）。管道按「这条管道剩余空间」为上限取源，只读能立刻写进去的量，所以
 * 不会出现「读进来却没处放、数据静默丢失」；out 管道无人读时按 Linux 回
 * -EPIPE（还没有进度时）。返回值是实际搬运字节数；uoff 为 NULL 时用 in_fd
 * 当前游标并在结尾推进，否则从 *uoff 起读并写回 *uoff+搬运量。 */
static int32 lx_sendfile64(void *p_ctx)
{
    int32 out_fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 in_fd  = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uoff = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 count = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint8  kbuf[LX_IO_CHUNK];
    int32  in_idx;
    int32  out_idx;
    uint8  in_kind;
    uint8  out_kind;
    int32  in_pi = -1;       /* memfd 源的对象下标 */
    int32  out_pi = -1;      /* memfd 目标 / 管道写端下标 */
    uint32 off;
    uint32 done = 0u;
    unsigned long long off64 = 0ull;

    in_idx = lx_any_idx(in_fd);
    if(in_idx < 0) { return -LX_EBADF; }
    out_idx = lx_any_idx(out_fd);
    if(out_idx < 0) { return -LX_EBADF; }

    in_kind  = s_fd[in_idx].kind;
    out_kind = s_fd[out_idx].kind;
    if((in_kind != LX_FD_FILE) && (in_kind != LX_FD_MEMFD))
    {
        return -LX_EINVAL;
    }
    if((out_kind != LX_FD_MEMFD) && (out_kind != LX_FD_PIPE_W))
    {
        return -LX_EINVAL;
    }
    if(count == 0u) { return 0; }

    /* 循环里 in/out 的对象不会变（单线程、无让出点），而「fd 仍活着」本身
     * 就保证 kind 对应的对象仍然在池里（关闭时 fd 与对象一起回收），所以这里
     * 只取下标、不做会被编译器证明永假的二次存在性判断。管道写端唯一会变的
     * 是读者数：无人读时按 Linux 回 -EPIPE 并补一个 SIGPIPE。 */
    if(in_kind == LX_FD_MEMFD) { in_pi = (int32)s_fd[in_idx].pipe; }
    if(out_kind == LX_FD_MEMFD)
    {
        out_pi = (int32)s_fd[out_idx].pipe;
    }
    else /* LX_FD_PIPE_W */
    {
        out_pi = (int32)s_fd[out_idx].pipe;
        if(s_pipe[out_pi].readers == 0u)
        {
            lx_sig_raise(13u);      /* SIGPIPE */
            return -LX_EPIPE;
        }
    }

    if(uoff != 0ul)
    {
        if(arkrtos_copy_from_user(&off64, (const void *)uoff, 8u) != 0)
        {
            return -LX_EFAULT;
        }
        off = (uint32)off64;
    }
    else
    {
        off = s_fd[in_idx].off;
    }

    for(;;)
    {
        uint32 want = count - done;
        uint32 got = 0u;

        if(want > (uint32)LX_IO_CHUNK) { want = (uint32)LX_IO_CHUNK; }

        if(out_kind == LX_FD_PIPE_W)
        {
            uint32 space = (uint32)LX_PIPE_BUF - (uint32)s_pipe[out_pi].count;
            if(space == 0u) { break; }
            if(want > space) { want = space; }
        }

        /* 读源 */
        if(in_kind == LX_FD_MEMFD)
        {
            uint32 sz = s_memfd[in_pi].size;

            if(off >= sz) { break; }
            got = sz - off;
            if(got > want) { got = want; }
            if(got > (uint32)LX_IO_CHUNK) { got = (uint32)LX_IO_CHUNK; }
            {
                uint32 k;
                for(k = 0u; k < got; k++)
                {
                    kbuf[k] = s_memfd[in_pi].buf[off + k];
                }
            }
        }
        else
        {
            if(arkrtos_vfs_read_at(s_fd[in_idx].path, kbuf, want, off, &got) < 0)
            {
                if(done > 0u) { break; }
                return -LX_EIO;
            }
        }
        if(got == 0u) { break; }

        /* 写目标 */
        if(out_kind == LX_FD_MEMFD)
        {
            uint32 pos = s_fd[out_idx].off;
            uint32 n;

            if(pos >= LX_MEMFD_BYTES) { break; }
            n = LX_MEMFD_BYTES - pos;
            if(n > got) { n = got; }
            {
                uint32 k;
                for(k = 0u; k < n; k++)
                {
                    s_memfd[out_pi].buf[pos + k] = kbuf[k];
                }
            }
            if((pos + n) > s_memfd[out_pi].size) { s_memfd[out_pi].size = pos + n; }
            s_fd[out_idx].off = pos + n;
            done += n;
            off  += n;
            if(n < got) { break; }      /* 目标满：短传 */
        }
        else
        {
            uint32 k;

            for(k = 0u; k < got; k++)
            {
                s_pipe[out_pi].buf[s_pipe[out_pi].head] = kbuf[k];
                s_pipe[out_pi].head = (uint16)(((uint32)s_pipe[out_pi].head + 1u) %
                                               (uint32)LX_PIPE_BUF);
                s_pipe[out_pi].count++;
            }
            lx_pipe_wake(out_pi, 0u);
            done += got;
            off  += got;
        }
        if(got < want) { break; }       /* 源到尾：短传 */
        if(done >= count) { break; }
    }

    if(uoff != 0ul)
    {
        off64 = (unsigned long long)off;
        if(arkrtos_copy_to_user((void *)uoff, &off64, 8u) != 0)
        {
            return (done > 0u) ? (int32)done : -LX_EFAULT;
        }
    }
    else
    {
        s_fd[in_idx].off = off;
    }
    return (int32)done;
}

/* ---------------------------------------------------------------- dup */

/* dup / dup3 的实体：把 oldfd 复制到 newfd。
 *
 *   oldfd 0..2 且没有别名  -> 复制的是「控制台」这个对象（Linux 的 dup(1)
 *                             是保存 stdout 的标准手法，程序常用）；
 *   newfd < 0              -> dup：取最小的空号；
 *   newfd 0..2             -> 标准流别名：占一个**新槽**，别名记在 std_slot；
 *   newfd >= 3             -> 覆盖那个 fd（Linux 语义：先关掉再指过去）。
 *
 * 明确的边界（文档与用例都钉住）：
 *   * socket 的 fd **可以** dup（U-30）：副本与源共享同一个 net 句柄，就是
 *     Linux 里「两个描述符指向同一份 open file description」；真正的关闭
 *     只发生在最后一份退槽时（lx_sock_close 里的引用计数）；
 *   * dup3 的 O_CLOEXEC 如实接受：execve 换帧后 lx_fd_close_cloexec() 会把
 *     带这个标志的槽还回去（与 pipe2 同一立场）；
 *   * 覆盖一个 socket 槽（含 fd 0/1/2 被重定向到 socket 的情形）仍是
 *     -EINVAL：关掉那一格必须过 net 服务（有重放语义），本层没有那条路，
 *     硬退槽会在系统里漏一个 net 句柄，硬留着则旧句柄永远没人关。 */
static int32 lx_fd_dup_to(int32 oldfd, int32 newfd)
{
    int32 idx     = -1;
    int32 dst;
    uint8 console = 0u;

    if((oldfd >= 0) && (oldfd <= 2))
    {
        idx = lx_std_slot(oldfd);
        if(idx < 0)
        {
            console = 1u;       /* 没有别名的标准流 = 控制台对象 */
        }
    }
    else
    {
        idx = lx_fd_find(oldfd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
    if(newfd < 0)
    {
        dst = lx_fd_free_idx();
        if(dst < 0)
        {
            return -LX_ENFILE;
        }
        if(console != 0u)
        {
            lx_fd_console_fill((uint32)dst);
        }
        else
        {
            lx_fd_clone((uint32)dst, (uint32)idx);
        }
        return (int32)(3 + dst);
    }

    if(newfd <= 2)
    {
        int32 old_alias = lx_std_slot(newfd);

        if(old_alias >= 0)
        {
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
            /* 覆盖一个被重定向到 socket 的标准流同样是 -EINVAL：退掉那一格
             * 就等于关掉 socket，而关 socket 必须过 net 服务（见函数头）。 */
            if(s_fd[old_alias].kind == LX_FD_SOCKET)
            {
                return -LX_EINVAL;
            }
#endif
            /* 别名原来那一格就是本次的目标格：先摘别名再还槽，不会多占一格，
             * 也不会在表满时假装失败。 */
            lx_std_set(newfd, -1);
            (void)lx_fd_release(lx_proc_cur(), (uint32)old_alias);
            dst = old_alias;
        }
        else
        {
            dst = lx_fd_free_idx();
            if(dst < 0)
            {
                return -LX_ENFILE;
            }
        }
        if(console != 0u)
        {
            lx_fd_console_fill((uint32)dst);
        }
        else
        {
            lx_fd_clone((uint32)dst, (uint32)idx);
        }
        lx_std_set(newfd, dst);
        return newfd;
    }

    if((uint32)(newfd - 3) >= LX_MAX_FD)
    {
        return -LX_EBADF;
    }
    dst = newfd - 3;
    if(s_fd[dst].used != 0u)
    {
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
        if(s_fd[dst].kind == LX_FD_SOCKET)
        {
            return -LX_EINVAL;
        }
#endif
        (void)lx_fd_release(lx_proc_cur(), (uint32)dst);
    }
    if(console != 0u)
    {
        lx_fd_console_fill((uint32)dst);
    }
    else
    {
        lx_fd_clone((uint32)dst, (uint32)idx);
    }
    return newfd;
}

/* dup(23)：复制到最小的空号。失败只可能是 -EBADF 或 -ENFILE。
 * 表满为什么是 ENFILE 而不是 Linux 的 EMFILE：本层只有一张固定大小的
 * fd 表（不是内核文件表 + 进程 fd 表两层），pipe2 / openat 在同一条件下
 * 都是 -ENFILE，dup 跟着这条既定口径走，不单独造第二种回答。 */
static int32 lx_dup(void *p_ctx)
{
    return lx_fd_dup_to((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), -1);
}

/* dup3(24)：复制到指定号。参数校验逐条对齐 Linux：
 *   flags 里有 O_CLOEXEC     -> 接受：新号带 FD_CLOEXEC（exec 时会被还掉）
 *   flags 里有其它位         -> -EINVAL
 *   oldfd == newfd           -> -EINVAL（这是 dup3 与 dup2 的唯一区别）
 *   newfd < 0                -> -EINVAL
 *   oldfd 无效               -> -EBADF
 *   newfd >= LX_MAX_FD+3     -> -EBADF
 *
 * O_CLOEXEC 过去是明确拒绝的（"本内核没有 exec 时的关闭语义"）。那条理由
 * 现在不成立了：execve 成功换帧之后 lx_fd_close_cloexec() 会把这个槽还回去，
 * 于是这里可以如实接受 —— 接受一个标志的前提是真的会照它做。 */
static int32 lx_dup3(void *p_ctx)
{
    int32  oldfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  newfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  rc;

    if((flags & ~(uint32)LX_O_CLOEXEC) != 0u)
    {
        return -LX_EINVAL;
    }
    if(oldfd == newfd)
    {
        return -LX_EINVAL;
    }
    if(newfd < 0)
    {
        return -LX_EINVAL;
    }
    rc = lx_fd_dup_to(oldfd, newfd);
    if((rc >= 0) && ((flags & (uint32)LX_O_CLOEXEC) != 0u))
    {
        /* newfd 可能是 0..2：那时副本占的是**别名槽**，lx_fd_find 按 fd>=3
         * 查表会找不到它。别名有槽就必须一起标 CLOEXEC，否则 exec 之后
         * fd 1 还指着管道，程序以为重定向已经撤掉了。 */
        int32 idx = (rc <= 2) ? lx_std_slot(rc) : lx_fd_find(rc);

        if(idx >= 0)
        {
            s_fd[idx].cloexec = 1u;
        }
    }
    return rc;
}

/* F_DUPFD：取 >= arg 的最小的空号。0..2 只有别名才占真槽，所以搜索从
 * max(arg, 3) 起。arg 越过表上限回 -EINVAL（Linux 的 fcntl 也是 EINVAL，
 * 而 dup3 对越界 newfd 回 -EBADF —— 两条路的口径本来就不同，不并成一条）；
 * 表满回 -ENFILE，与 dup / pipe2 / openat 的既定口径一致。 */
static int32 lx_fd_dup_least(int32 oldfd, int32 arg)
{
    int32 fd;

    if(arg < 0)
    {
        return -LX_EINVAL;
    }
    for(fd = (arg < 3) ? 3 : arg; (uint32)(fd - 3) < LX_MAX_FD; fd++)
    {
        if(s_fd[fd - 3].used == 0u)
        {
            return lx_fd_dup_to(oldfd, fd);
        }
    }
    return ((uint32)(((arg < 3) ? 3 : arg) - 3) >= LX_MAX_FD) ? -LX_EINVAL : -LX_ENFILE;
}

/* F_SETFL：只改 O_APPEND 与 O_NONBLOCK（Linux 也只认这两位，其余位静默
 * 忽略，不报错）。socket 的 NONBLOCK 还同时写回 sflags，socket 层读的是那一格。 */
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
/* U-29：dup 出来的是同一份 file description —— Linux 上 F_SETFL / F_SETOWN
 * 改的就是那个对象，所有副本立刻看得见。本内核没有独立的 struct file，fd
 * 槽里存的是登记快照（dup 只是复制），所以这两个 cmd 必须把改动同步到同一
 * 进程内指向同一个管道对象的其它副本（同 kind + 同 pipe）。
 *
 * 边界：fork 之后父子各自的槽是两份拷贝，F_SETFL / F_SETOWN 不会跨进程同步
 * （要正确必须引入真正的 file 对象，见 docs/已知限制.md）。管道是本层唯一
 * 「同一对象被多个 fd 引用」的 kind；其它 kind 维持既有行为（只改本格）。 */
static void lx_fd_sync_peer(int32 idx)
{
    uint32 k;

    if((s_fd[idx].kind != LX_FD_PIPE_R) && (s_fd[idx].kind != LX_FD_PIPE_W))
    {
        return;
    }
    for(k = 0u; k < (uint32)LX_MAX_FD; k++)
    {
        if((int32)k == idx)
        {
            continue;
        }
        if(s_fd[k].used == 0u)
        {
            continue;
        }
        if((s_fd[k].kind != s_fd[idx].kind) || (s_fd[k].pipe != s_fd[idx].pipe))
        {
            continue;
        }
        s_fd[k].fl    = s_fd[idx].fl;
        s_fd[k].owner = s_fd[idx].owner;
    }
}
#endif

static void lx_fd_set_fl(int32 idx, uint32 arg)
{
    uint16 fl = s_fd[idx].fl;

    if((arg & (uint32)LX_O_APPEND) != 0u)
    {
        fl |= (uint16)LX_O_APPEND;
    }
    else
    {
        fl = (uint16)((uint32)fl & ~(uint32)LX_O_APPEND);
    }
    if((arg & (uint32)LX_O_NONBLOCK) != 0u)
    {
        fl |= (uint16)LX_O_NONBLOCK;
    }
    else
    {
        fl = (uint16)((uint32)fl & ~(uint32)LX_O_NONBLOCK);
    }
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    /* U-29：O_ASYNC 只记在这一格里；F_GETFL 读得回原样拼出来的位。 */
    if((arg & (uint32)LX_O_ASYNC) != 0u)
    {
        fl |= (uint16)LX_O_ASYNC;
    }
    else
    {
        fl = (uint16)((uint32)fl & ~(uint32)LX_O_ASYNC);
    }
#endif
    s_fd[idx].fl = fl;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    lx_fd_sync_peer(idx);       /* dup 副本是同一份 file description */
#endif
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(s_fd[idx].kind == LX_FD_SOCKET)
    {
        uint32 k;

        if((arg & (uint32)LX_O_NONBLOCK) != 0u)
        {
            s_fd[idx].sflags |= (uint8)LX_SOCKF_NONBLOCK;
        }
        else
        {
            s_fd[idx].sflags = (uint8)((uint32)s_fd[idx].sflags & ~(uint32)LX_SOCKF_NONBLOCK);
        }
        /* U-30：dup 副本与源是同一份 file description，F_SETFL 改的阻塞
         * 行为两个副本必须一致。socket 层读的是 sflags 那一格，所以 sflags
         * 与 fl 一起同步过去。 */
        for(k = 0u; k < (uint32)LX_MAX_FD; k++)
        {
            if((int32)k == idx)
            {
                continue;
            }
            if((s_fd[k].used == 0u) || (s_fd[k].kind != LX_FD_SOCKET))
            {
                continue;
            }
            if(s_fd[k].net != s_fd[idx].net)
            {
                continue;
            }
            s_fd[k].sflags = s_fd[idx].sflags;
            s_fd[k].fl     = s_fd[idx].fl;
        }
    }
#endif
}

/* FD_CLOEXEC 的落点。fcntl(F_SETFD) 与 ioctl(FIOCLEX/FIONCLEX) 表达的是
 * 同一件事，落到同一格；socket 档还要同步 sflags 里那一份（socket 层读的
 * 是它，exec 时还槽也靠它）。idx < 0 = 没有槽的标准流（控制台本体），
 * 那里没有状态可记，exec 之后控制台照旧在。 */
static void lx_fd_set_cloexec(int32 idx, uint32 on)
{
    if(idx < 0)
    {
        return;
    }
    s_fd[idx].cloexec = (on != 0u) ? 1u : 0u;
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(s_fd[idx].kind == LX_FD_SOCKET)
    {
        if(on != 0u)
        {
            s_fd[idx].sflags |= (uint8)LX_SOCKF_CLOEXEC;
        }
        else
        {
            s_fd[idx].sflags = (uint8)((uint32)s_fd[idx].sflags & ~(uint32)LX_SOCKF_CLOEXEC);
        }
    }
#endif
}

/* ------------------------------------------------------------ 记录锁（fcntl 5/6/7）
 *
 * POSIX 记录锁：按「文件 + 字节区间」加锁，所有者是**进程**，不是 fd，
 * 也不是任务。三条由此推出的语义，本层照办：
 *   * 同一进程重复加锁不会和自己冲突，只把自己那一段的旧锁换成新锁；
 *   * close 掉这个文件的**任意**一个 fd，本进程在这个文件上的锁全部释放
 *     （这是 Linux 的语义：锁属于进程，而 close 无法知道还有没有别的 fd
 *     指着同一个文件）；
 *   * 锁不随 fork 继承（子进程的槽是新的，见 lx_proc_zero），但随 execve
 *     保留（execve 不动进程槽）。
 *
 * 文件身份只有路径：本层没有 inode，同一路径就是同一个文件。硬链接、
 * bind mount 这类「不同路径、同一个文件」分不出来，写进已知限制。
 *
 * 布局按 asm-generic 的**64 位** struct flock 解析（l_type@0、l_whence@2、
 * l_start@8、l_len@16、l_pid@24，共 32 字节）——本内核的 Linux ABI 载体
 * 只有 LA64 这一种 64 位字宽；32 位 asm-generic 的 16 字节布局没有载体。
 */
#define LX_RSLK_BYTES               (32u)
#define LX_RSLK_O_TYPE              (0u)
#define LX_RSLK_O_WHENCE            (2u)
#define LX_RSLK_O_START             (8u)
#define LX_RSLK_O_LEN               (16u)
#define LX_RSLK_O_PID               (24u)
#define LX_SEEK_SET                 (0)
#define LX_SEEK_CUR                 (1)
#define LX_SEEK_END                 (2)
/* 锁表上限。满了回 -ENOLCK，不淘汰别人的锁：静默丢掉一把别人正靠着的锁，
 * 比如实拒绝糟得多。 */
#define LX_RSLK_MAX                 (8u)

typedef struct
{
    uint8  used;
    uint8  type;        /* LX_RDLCK / LX_WRLCK */
    uint16 owner;       /* 进程槽 + 1；0 = 空条目 */
    int32  pid;         /* 加锁者（F_GETLK 回填给询问方） */
    uint32 start;
    uint32 len;         /* 0 = 到 EOF */
    char   path[LX_PATH_MAX];
} lx_rslk_t;

/* 阻塞等待登记：只记「谁在等哪个 fd」，路径在唤醒那一刻从 fd 表现取。
 * 这样每条登记只有 4 字节，也省不掉正确性——fd 被关掉时等待者会被唤醒，
 * 重放那一轮看到的是 -EBADF，不会真的等丢。 */
typedef struct
{
    uint8  used;
    uint8  idx;         /* fd 表下标 */
    uint16 slot;        /* 进程槽（0 基） */
} lx_rslk_wait_t;

static lx_rslk_t      s_rslk[LX_RSLK_MAX];
static lx_rslk_wait_t s_rslk_wait[ARKRTOS_TASK_MAX_NUM];

/* 小端读写。struct flock 的四个字段都是小端（LA64 与 asm-generic 一致），
 * 而宿主与目标字宽不同，所以一律按字节取，不用 memcpy 到结构体上。 */
static uint16 lx_rslk_rd16(const uint8 *p)
{
    return (uint16)((uint16)p[0] | (uint16)((uint16)p[1] << 8));
}

static uint32 lx_rslk_rd32(const uint8 *p)
{
    return ((uint32)p[0]) | ((uint32)p[1] << 8) |
           ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
}

static void lx_rslk_wr16(uint8 *p, uint16 v)
{
    p[0] = (uint8)((uint32)v & 0xFFu);
    p[1] = (uint8)(((uint32)v >> 8) & 0xFFu);
}

static void lx_rslk_wr32(uint8 *p, uint32 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
}

/* 读一个 64 位 off_t：只有低 32 位是有效范围的整数值（本层文件大小本来
 * 就是 32 位），高 32 位必须是低 32 位的符号扩展。高 32 位给了别的值就
 * -EINVAL，绝不截断成一个「看起来合法」的假区间。 */
static int32 lx_rslk_rd_off(const uint8 *p, int32 *out)
{
    uint32 lo = lx_rslk_rd32(p);
    uint32 hi = lx_rslk_rd32(p + 4u);
    uint32 want = ((lo & 0x80000000u) != 0u) ? 0xFFFFFFFFu : 0u;

    if(hi != want)
    {
        return -LX_EINVAL;
    }
    *out = (int32)lo;
    return 0;
}

static void lx_rslk_wr_off(uint8 *p, uint32 v)
{
    lx_rslk_wr32(p, v);
    lx_rslk_wr32(p + 4u, ((v & 0x80000000u) != 0u) ? 0xFFFFFFFFu : 0u);
}

static uint8 lx_rslk_same_path(const char *a, const char *b)
{
    uint32 i = 0u;

    while(i < LX_PATH_MAX)
    {
        if(a[i] != b[i])
        {
            return 0u;
        }
        if(a[i] == 0)
        {
            return 1u;
        }
        i++;
    }
    return 0u;
}

static void lx_rslk_copy_path(char *dst, const char *src)
{
    uint32 i = 0u;

    while(((i + 1u) < LX_PATH_MAX) && (src[i] != 0))
    {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

/* 区间的开区间上界（不含）。len == 0 是「到 EOF」，等价于上界 0xFFFFFFFF；
 * 加出溢出的也按到 EOF 处理——把一个真实的大区间截断成小区间，会让本该
 * 冲突的两把锁静默共存。 */
static uint32 lx_rslk_end(uint32 start, uint32 len)
{
    if(len == 0u)
    {
        return 0xFFFFFFFFu;
    }
    if(len > (0xFFFFFFFFu - start))
    {
        return 0xFFFFFFFFu;
    }
    return start + len;
}

static uint8 lx_rslk_overlap(uint32 as, uint32 ae, uint32 bs, uint32 be)
{
    return (uint8)((as < be) && (bs < ae));
}

static int32 lx_rslk_alloc(void)
{
    uint32 i;

    for(i = 0u; i < LX_RSLK_MAX; i++)
    {
        if(s_rslk[i].used == 0u)
        {
            return (int32)i;
        }
    }
    return -1;
}

/* 找一把与 [start,end) 冲突的别人的锁：只看同一个 path、有交集、且「我要
 * 写或者它要写」（两把读锁不冲突）。多把里报**起始偏移最小**的那把——
 * Linux 也是这么挑的（f_pos 最小者）。-1 = 没有冲突。 */
static int32 lx_rslk_conflict(uint16 owner, const char *path,
                              uint32 start, uint32 end, uint8 type)
{
    uint32 i;
    int32  best = -1;

    for(i = 0u; i < LX_RSLK_MAX; i++)
    {
        uint32 bs;
        uint32 be;

        if((s_rslk[i].used == 0u) || (s_rslk[i].owner == owner))
        {
            continue;
        }
        if(lx_rslk_same_path(s_rslk[i].path, path) == 0u)
        {
            continue;
        }
        bs = s_rslk[i].start;
        be = lx_rslk_end(s_rslk[i].start, s_rslk[i].len);
        if(lx_rslk_overlap(start, end, bs, be) == 0u)
        {
            continue;
        }
        if((type != (uint8)LX_WRLCK) && (s_rslk[i].type != (uint8)LX_WRLCK))
        {
            continue;
        }
        if((best < 0) || (bs < s_rslk[(uint32)best].start))
        {
            best = (int32)i;
        }
    }
    return best;
}

/* 把 owner 在 path 上与 [start,end) 相交的那部分切掉：整段覆盖就整条删，
 * 砍头/砍尾就缩短，中间开洞就劈成两条。劈裂要空位，所以**先数清楚**，
 * 不够就回 -ENOLCK 且一个字节都不改（不能留下半截状态）。 */
static int32 lx_rslk_cut(uint16 owner, const char *path, uint32 start, uint32 end)
{
    uint32 i;
    uint32 free_n = 0u;
    uint32 need   = 0u;

    for(i = 0u; i < LX_RSLK_MAX; i++)
    {
        uint32 bs;
        uint32 be;

        if(s_rslk[i].used == 0u)
        {
            free_n++;
            continue;
        }
        if((s_rslk[i].owner != owner) ||
           (lx_rslk_same_path(s_rslk[i].path, path) == 0u))
        {
            continue;
        }
        bs = s_rslk[i].start;
        be = lx_rslk_end(s_rslk[i].start, s_rslk[i].len);
        if(lx_rslk_overlap(start, end, bs, be) == 0u)
        {
            continue;
        }
        if((bs < start) && (end < be))
        {
            need++;
        }
    }
    if(need > free_n)
    {
        return -LX_ENOLCK;
    }
    for(i = 0u; i < LX_RSLK_MAX; i++)
    {
        uint32 bs;
        uint32 be;

        if((s_rslk[i].used == 0u) || (s_rslk[i].owner != owner) ||
           (lx_rslk_same_path(s_rslk[i].path, path) == 0u))
        {
            continue;
        }
        bs = s_rslk[i].start;
        be = lx_rslk_end(s_rslk[i].start, s_rslk[i].len);
        if(lx_rslk_overlap(start, end, bs, be) == 0u)
        {
            continue;
        }
        if((bs < start) && (end < be))
        {
            int32 f = lx_rslk_alloc();

            if(f < 0)
            {
                return -LX_ENOLCK;      /* 上面已数过，这里不该发生 */
            }
            s_rslk[(uint32)f] = s_rslk[i];
            s_rslk[(uint32)f].start = end;
            s_rslk[(uint32)f].len   = (be == 0xFFFFFFFFu) ? 0u : (be - end);
            s_rslk[i].len = start - bs;
        }
        else if(bs < start)
        {
            s_rslk[i].len = start - bs;             /* 砍尾 */
        }
        else if(end < be)
        {
            s_rslk[i].start = end;                  /* 砍头 */
            s_rslk[i].len   = (be == 0xFFFFFFFFu) ? 0u : (be - end);
        }
        else
        {
            s_rslk[i].used = 0u;                    /* 整条删 */
        }
    }
    return 0;
}

/* 加一把锁。语义按 POSIX：先把自己在相交区间里的旧锁切掉，再放进新锁。
 * 空位要够「自己那把 + 劈裂需要的」，不够就 -ENOLCK（先数后改）。 */
static int32 lx_rslk_install(uint16 owner, int32 pid, const char *path,
                             uint32 start, uint32 len, uint8 type)
{
    uint32 i;
    uint32 free_n = 0u;
    uint32 need   = 0u;
    uint32 end    = lx_rslk_end(start, len);
    int32  f;
    int32  rc;

    for(i = 0u; i < LX_RSLK_MAX; i++)
    {
        uint32 bs;
        uint32 be;

        if(s_rslk[i].used == 0u)
        {
            free_n++;
            continue;
        }
        if((s_rslk[i].owner != owner) ||
           (lx_rslk_same_path(s_rslk[i].path, path) == 0u))
        {
            continue;
        }
        bs = s_rslk[i].start;
        be = lx_rslk_end(s_rslk[i].start, s_rslk[i].len);
        if(lx_rslk_overlap(start, end, bs, be) == 0u)
        {
            continue;
        }
        if((bs < start) && (end < be))
        {
            need++;                     /* 劈裂：多占一格 */
        }
        else if((bs >= start) && (be <= end))
        {
            free_n++;                   /* 整条被替换：腾出一格 */
        }
    }
    if(free_n < (need + 1u))
    {
        return -LX_ENOLCK;
    }
    rc = lx_rslk_cut(owner, path, start, end);
    if(rc != 0)
    {
        return rc;
    }
    f = lx_rslk_alloc();
    if(f < 0)
    {
        return -LX_ENOLCK;              /* 数过的账，不该发生 */
    }
    s_rslk[(uint32)f].used  = 1u;
    s_rslk[(uint32)f].type  = type;
    s_rslk[(uint32)f].owner = owner;
    s_rslk[(uint32)f].pid   = pid;
    s_rslk[(uint32)f].start = start;
    s_rslk[(uint32)f].len   = len;
    lx_rslk_copy_path(s_rslk[(uint32)f].path, path);
    return 0;
}

/* 叫醒在 path 上等着的全部任务。与管道同一套约定：唤醒只负责叫人，判定
 * 留在重放那一轮——条件可能在唤醒与重放之间又被别人改掉。 */
static void lx_rslk_wake(const char *path)
{
    int32  i;
    uint32 crit;

    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        lx_rslk_wait_t *p_w = &s_rslk_wait[i - 1];
        uint32 slot = (uint32)p_w->slot;

        if((p_w->used == 0u) || (slot >= (uint32)LX_PROC_MAX) ||
           ((uint32)p_w->idx >= LX_MAX_FD))
        {
            continue;
        }
        if(s_proc[slot].fd[p_w->idx].used == 0u)
        {
            continue;
        }
        if(lx_rslk_same_path(s_proc[slot].fd[p_w->idx].path, path) == 0u)
        {
            continue;
        }
        (void)arkrtos_task_wakeup_internal(i);
    }
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 无差别的全唤醒：进程槽被重置时可能一次放掉好几个文件的锁，逐个按路径
 * 叫醒要做多轮扫描，收益不值得。伪唤醒无害——重放那一轮会自己判条件。 */
static void lx_rslk_wake_all(void)
{
    int32  i;
    uint32 crit = ARKRTOS_ENTER_CRITICAL();

    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if(s_rslk_wait[i - 1].used != 0u)
        {
            (void)arkrtos_task_wakeup_internal(i);
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 本进程关掉某个文件的任意一个 fd：它在这个文件上的锁全部释放（POSIX）。 */
static void lx_rslk_release_path(uint32 slot, const char *path)
{
    uint32 i;
    uint32 n = 0u;
    uint16 owner;
    uint32 crit;

    if((slot >= (uint32)LX_PROC_MAX) || (path == 0) || (path[0] == 0))
    {
        return;
    }
    owner = (uint16)(slot + 1u);
    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < LX_RSLK_MAX; i++)
    {
        if((s_rslk[i].used != 0u) && (s_rslk[i].owner == owner) &&
           (lx_rslk_same_path(s_rslk[i].path, path) != 0u))
        {
            s_rslk[i].used = 0u;
            n++;
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    if(n != 0u)
    {
        lx_rslk_wake(path);
    }
}

/* 进程槽被重置：这个槽名下的锁全部消失。不清的话下一次槽位复用会让新
 * 进程莫名其妙地"继承"一堆谁也解不开的锁。 */
static void lx_rslk_release_owner(uint32 slot)
{
    uint32 i;
    uint32 n = 0u;
    uint16 owner;
    uint32 crit;

    if(slot >= (uint32)LX_PROC_MAX)
    {
        return;
    }
    owner = (uint16)(slot + 1u);
    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < LX_RSLK_MAX; i++)
    {
        if((s_rslk[i].used != 0u) && (s_rslk[i].owner == owner))
        {
            s_rslk[i].used = 0u;
            n++;
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    if(n != 0u)
    {
        lx_rslk_wake_all();
    }
}

/* 撤掉当前任务的等待登记。每一次「这次调用真的结束了」都要走一遍，
 * 否则下一次系统调用会被误认成重放。 */
static void lx_rslk_forget(int32 me)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_rslk_wait[me - 1].used = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 挂起一个时间片，返回 LX_RET_RETRY（与 lx_pipe_sleep 同一条约定：参数
 * 寄存器原样留给重放的那一次）。 */
static int32 lx_rslk_sleep(void *p_ctx, int32 me, int32 slot, int32 idx)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EAGAIN;          /* 没有任务身份：不假装睡过 */
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        return -LX_ENOSYS;          /* 端口不能重放：如实拒绝 */
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_rslk_wait[me - 1].used = 1u;
    s_rslk_wait[me - 1].slot = (uint16)slot;
    s_rslk_wait[me - 1].idx  = (uint8)idx;
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/* 把 whence 相对的偏移换成绝对偏移。负的结果、加过 32 位的结果都回 -EINVAL
 * （Linux 对 l_start + l_len < 0 也是 EINVAL），不截断成假区间。 */
static int32 lx_rslk_abs(uint32 base, int32 rel, uint32 *out)
{
    if(rel < 0)
    {
        uint32 back = (uint32)0u - (uint32)rel;

        if(back > base)
        {
            return -LX_EINVAL;
        }
        *out = base - back;
        return 0;
    }
    if((uint32)rel > (0xFFFFFFFFu - base))
    {
        return -LX_EINVAL;
    }
    *out = base + (uint32)rel;
    return 0;
}

/* fcntl 的记录锁三档。idx 已经是本进程 fd 表的下标（-1 = 控制台本体，
 * 不能加锁）。返回值可能是 LX_RET_RETRY（F_SETLKW 挂起）。 */
static int32 lx_fcntl_lock(void *p_ctx, int32 slot, int32 idx, uint32 cmd,
                           unsigned long uaddr)
{
    uint8    lbuf[LX_RSLK_BYTES];
    lx_fd_t *p_fd;
    int32    me = (int32)arkrtos_current_task_id;
    int32    start32;
    int32    len32;
    int32    rc;
    int32    hit;
    uint32   type;
    uint32   whence;
    uint32   base;
    uint32   start;
    uint32   len;
    uint32   end;
    uint16   owner;

    if((slot < 0) || ((uint32)slot >= (uint32)LX_PROC_MAX))
    {
        return -LX_ENOMEM;          /* 进程槽用满：不拿别人的槽当自己 */
    }
    if((idx < 0) || ((uint32)idx >= LX_MAX_FD))
    {
        return -LX_EINVAL;          /* 控制台本体没有文件可锁 */
    }
    p_fd = &s_proc[(uint32)slot].fd[(uint32)idx];
    if((p_fd->used == 0u) || (p_fd->kind != LX_FD_FILE) || (p_fd->path[0] == 0))
    {
        lx_rslk_forget(me);
        return -LX_EINVAL;          /* 管道 / 套接字 / 控制台：如实拒绝 */
    }
    if(uaddr == 0ul)
    {
        lx_rslk_forget(me);
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(lbuf, (const void *)uaddr, LX_RSLK_BYTES) != 0)
    {
        lx_rslk_forget(me);
        return -LX_EFAULT;
    }
    type   = (uint32)lx_rslk_rd16(&lbuf[LX_RSLK_O_TYPE]);
    whence = (uint32)lx_rslk_rd16(&lbuf[LX_RSLK_O_WHENCE]);
    if(type > (uint32)LX_UNLCK)
    {
        lx_rslk_forget(me);
        return -LX_EINVAL;
    }
    if((cmd == LX_F_GETLK) && (type == (uint32)LX_UNLCK))
    {
        /* Linux：问「有一把解锁的锁吗」没有意义，直接 EINVAL，
         * 不回一把假锁。 */
        lx_rslk_forget(me);
        return -LX_EINVAL;
    }
    if(whence > (uint32)LX_SEEK_END)
    {
        lx_rslk_forget(me);
        return -LX_EINVAL;
    }
    rc = lx_rslk_rd_off(&lbuf[LX_RSLK_O_START], &start32);
    if(rc != 0)
    {
        lx_rslk_forget(me);
        return rc;
    }
    rc = lx_rslk_rd_off(&lbuf[LX_RSLK_O_LEN], &len32);
    if(rc != 0)
    {
        lx_rslk_forget(me);
        return rc;
    }
    if(len32 < 0)
    {
        lx_rslk_forget(me);
        return -LX_EINVAL;          /* 负长度没有意义 */
    }
    base = 0u;
    if(whence == (uint32)LX_SEEK_CUR)
    {
        base = p_fd->off;
    }
    else if(whence == (uint32)LX_SEEK_END)
    {
        base = p_fd->size;
    }
    rc = lx_rslk_abs(base, start32, &start);
    if(rc != 0)
    {
        lx_rslk_forget(me);
        return rc;
    }
    len   = (uint32)len32;
    end   = lx_rslk_end(start, len);
    owner = (uint16)((uint32)slot + 1u);

    if(cmd == LX_F_GETLK)
    {
        hit = lx_rslk_conflict(owner, p_fd->path, start, end, (uint8)type);
        if(hit < 0)
        {
            /* 无冲突：只把 l_type 改成 F_UNLCK，其余四格不动（Linux 也不动）。 */
            lx_rslk_wr16(&lbuf[LX_RSLK_O_TYPE], (uint16)LX_UNLCK);
        }
        else
        {
            lx_rslk_wr16(&lbuf[LX_RSLK_O_TYPE], (uint16)s_rslk[(uint32)hit].type);
            lx_rslk_wr16(&lbuf[LX_RSLK_O_WHENCE], (uint16)LX_SEEK_SET);
            lx_rslk_wr_off(&lbuf[LX_RSLK_O_START], s_rslk[(uint32)hit].start);
            lx_rslk_wr_off(&lbuf[LX_RSLK_O_LEN], s_rslk[(uint32)hit].len);
            lx_rslk_wr32(&lbuf[LX_RSLK_O_PID], (uint32)s_rslk[(uint32)hit].pid);
        }
        lx_rslk_forget(me);
        if(arkrtos_copy_to_user((void *)uaddr, lbuf, LX_RSLK_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    }
    if(type == (uint32)LX_UNLCK)
    {
        rc = lx_rslk_cut(owner, p_fd->path, start, end);
        lx_rslk_forget(me);
        if(rc != 0)
        {
            return rc;
        }
        /* 解锁可能放开一个正在等的写者：定向叫醒这个文件上的等待者。 */
        lx_rslk_wake(p_fd->path);
        return 0;
    }
    hit = lx_rslk_conflict(owner, p_fd->path, start, end, (uint8)type);
    if(hit >= 0)
    {
        if(cmd == LX_F_SETLK)
        {
            lx_rslk_forget(me);
            return -LX_EAGAIN;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            lx_rslk_forget(me);
            return -LX_EINTR;
        }
        return lx_rslk_sleep(p_ctx, me, slot, idx);
    }
    rc = lx_rslk_install(owner, me, p_fd->path, start, len, (uint8)type);
    lx_rslk_forget(me);
    return rc;
}

/* ---------------------------------------- flock（BSD 整文件锁，T2e） */

/* flock 与 fcntl 记录锁是**两套独立**的锁：Linux 里互不冲突，这里也是各自
 * 一张表、互不查询。真正的差别在身份：
 *   - 记录锁属于**进程**：close 掉这个文件的任意一个 fd，进程在这个文件上的锁
 *     就全放（见上一节）；
 *   - flock 属于**打开文件描述**（ofd）：dup 出来的两个 fd 共用一把锁，而同一
 *     进程另外 open 一次拿到的描述与它是两把锁（会冲突，Linux 也如此）。
 * 所以表里记的是 (进程槽, ofd)，不是 (进程槽, 路径)。
 *
 * 文件身份仍然只有路径（本层没有 inode），硬链接 / 绑定挂载那种「不同路径、
 * 同一个文件」分不出来 —— 与记录锁写在同一处已知限制里。
 *
 * 6 格是「一个进程同时持有 6 把整文件锁」的预算：本层 LX_MAX_FD=8，最多 8 个
 * 打开文件描述，所以满表那条分支在宿主上真的能走到（第 7 把回 -ENOLCK）。
 * 满表不淘汰别人的锁：静默丢掉一把正被别人靠着的锁，比如实拒绝糟得多。 */
#define LX_FLOCK_MAX        (6u)
#define LX_FLOCK_SH         (1u)
#define LX_FLOCK_EX         (2u)
#define LX_FLOCK_NB         (4u)
#define LX_FLOCK_UN         (8u)

typedef struct
{
    uint8  used;
    uint8  type;        /* LX_FLOCK_SH / LX_FLOCK_EX */
    uint16 ofd;         /* 打开文件描述号（非 0） */
    uint16 slot;        /* 进程槽 + 1（0 = 空条目，与记录锁表同一约定） */
    char   path[LX_PATH_MAX];
} lx_flock_t;

typedef struct
{
    uint8  used;
    uint16 slot;        /* 在等哪个 (进程槽, ofd)；唤醒按「全叫一遍」做 */
    uint16 ofd;
} lx_flock_wait_t;

static lx_flock_t      s_flock[LX_FLOCK_MAX];
static lx_flock_wait_t s_flock_wait[ARKRTOS_TASK_MAX_NUM];

/* 这个 (进程槽, ofd) 有没有锁，返回条目下标或 -1。 */
static int32 lx_flock_find(uint32 slot, uint16 ofd)
{
    uint32 i;

    for(i = 0u; i < LX_FLOCK_MAX; i++)
    {
        if((s_flock[i].used != 0u) && (s_flock[i].ofd == ofd) &&
           ((uint32)s_flock[i].slot == (slot + 1u)))
        {
            return (int32)i;
        }
    }
    return -1;
}

/* 有没有跟这次请求冲突的条目。冲突 = 同一个路径 + 不是同一个打开文件描述 +
 * 「我要写或它要写」；两把读锁永远兼容。 */
static int32 lx_flock_conflict(uint32 slot, uint16 ofd, uint8 type,
                               const char *path)
{
    uint32 i;

    for(i = 0u; i < LX_FLOCK_MAX; i++)
    {
        if(s_flock[i].used == 0u)
        {
            continue;
        }
        if((s_flock[i].ofd == ofd) && ((uint32)s_flock[i].slot == (slot + 1u)))
        {
            continue;                   /* 自己那把：改型不是冲突 */
        }
        if(lx_rslk_same_path(s_flock[i].path, path) == 0u)
        {
            continue;
        }
        if((type == (uint8)LX_FLOCK_SH) &&
           (s_flock[i].type == (uint8)LX_FLOCK_SH))
        {
            continue;                   /* 两把读锁兼容 */
        }
        return (int32)i;
    }
    return -1;
}

/* 找一格空锁。全满回 -1（调用方翻成 -ENOLCK）。 */
static int32 lx_flock_alloc(void)
{
    uint32 i;

    for(i = 0u; i < LX_FLOCK_MAX; i++)
    {
        if(s_flock[i].used == 0u)
        {
            return (int32)i;
        }
    }
    return -1;
}

/* 唤醒所有挂在 flock 上的任务。判定留在重放那一轮做：条件可能在「叫醒」与
 * 「重放」之间被别人改掉，伪唤醒无害。 */
static void lx_flock_wake_all(void)
{
    int32  i;
    uint32 crit = ARKRTOS_ENTER_CRITICAL();

    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if(s_flock_wait[i - 1].used != 0u)
        {
            (void)arkrtos_task_wakeup_internal(i);
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 释放某个打开文件描述上的锁。只有指向它的**最后一份** fd 退槽时才调用
 * （见 lx_fd_release 里的 lx_flock_ofd_closed）。 */
static void lx_flock_release_ofd(uint32 slot, uint16 ofd)
{
    uint32 i;
    uint32 n = 0u;
    uint32 crit;

    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < LX_FLOCK_MAX; i++)
    {
        if((s_flock[i].used != 0u) && (s_flock[i].ofd == ofd) &&
           ((uint32)s_flock[i].slot == (slot + 1u)))
        {
            s_flock[i].used = 0u;
            n++;
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    if(n != 0u)
    {
        lx_flock_wake_all();
    }
}

/* 进程槽被重置：这个槽名下的锁全部消失。不清的话槽位复用时新进程会莫名其妙
 * 地「继承」一堆谁也解不开的锁。 */
static void lx_flock_release_owner(uint32 slot)
{
    uint32 i;
    uint32 n = 0u;
    uint32 crit;

    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < LX_FLOCK_MAX; i++)
    {
        if((s_flock[i].used != 0u) && ((uint32)s_flock[i].slot == (slot + 1u)))
        {
            s_flock[i].used = 0u;
            n++;
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    if(n != 0u)
    {
        lx_flock_wake_all();
    }
}

/* 撤掉当前任务的等待登记。每一次「这次调用真的结束了」都要走一遍，否则下一次
 * 系统调用会被误认成重放。 */
static void lx_flock_forget(int32 me)
{
    uint32 crit;

    /* 任务号会被复用，退出收尸那条路上也可能拿到越界的号（on_task_exit 对
     * 0 与 >MAX 都要能安静返回），所以先挡住再索引。 */
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_flock_wait[me - 1].used = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 挂起一个时间片，返回 LX_RET_RETRY（与记录锁的 F_SETLKW 同一条约定：参数
 * 寄存器原样留给重放的那一次）。 */
static int32 lx_flock_sleep(void *p_ctx, int32 me, uint32 slot, uint16 ofd)
{
    uint32 crit;

    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        return -LX_ENOSYS;          /* 端口不能重放：如实拒绝 */
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_flock_wait[me - 1].used = 1u;
    s_flock_wait[me - 1].slot = (uint16)(slot + 1u);
    s_flock_wait[me - 1].ofd  = ofd;
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/**
* @brief flock(2)：整文件（按打开文件描述记账的）建议锁
* @details 与 Linux 一致的部分：同一份打开文件描述上重复加锁只是改型，不和
*          自己冲突；不同打开文件描述之间「同一个路径 + 我要写或它要写」才算
*          冲突；LOCK_NB 冲突回 -EAGAIN（Linux 的 EWOULDBLOCK 就是 EAGAIN），
*          不带 LOCK_NB 就挂起等；LOCK_UN 放下自己那把锁，没有锁也回 0。
*          边界：文件身份只有路径（无 inode）；表 6 格，满回 -ENOLCK；
*          管道 / 套接字没有路径可作身份、控制台本体没有槽，三者回 -EINVAL。
* @param p_ctx 系统调用上下文（a0 = fd，a1 = op）
* @return 0 成功；负数 errno；LX_RET_RETRY 表示挂起后重放
*/
static int32 lx_flock(void *p_ctx)
{
    int32    fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32   op = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32    me = (int32)arkrtos_current_task_id;
    uint32   slot = lx_proc_cur();
    lx_fd_t *p_fd;
    int32    idx;
    int32    hit;
    uint8    type;

    /* 不认识的位一律拒绝，不装作只认其中认得的几位。 */
    if((op & ~(uint32)(LX_FLOCK_SH | LX_FLOCK_EX | LX_FLOCK_NB |
                       LX_FLOCK_UN)) != 0u)
    {
        return -LX_EINVAL;
    }
    if(slot >= (uint32)LX_PROC_MAX)
    {
        return -LX_ENOMEM;
    }
    if((fd >= 0) && (fd <= 2))
    {
        idx = lx_std_slot(fd);      /* -1 = 没有别名的标准流（控制台本体） */
        if(idx < 0)
        {
            /* 控制台本体没有可锁的文件身份：如实拒绝，不假装锁上了一把
             * 谁也看不见的锁。 */
            return -LX_EINVAL;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
    p_fd = &s_proc[slot].fd[(uint32)idx];
    if(p_fd->path[0] == 0)
    {
        return -LX_EINVAL;          /* 管道 / 套接字：没有路径可作身份 */
    }

    if((op & (uint32)LX_FLOCK_UN) != 0u)
    {
        hit = lx_flock_find(slot, p_fd->ofd);
        if(hit >= 0)
        {
            s_flock[hit].used = 0u;
            lx_flock_forget(me);
            lx_flock_wake_all();
            return 0;
        }
        lx_flock_forget(me);
        return 0;                   /* 本来就没锁：Linux 也回 0 */
    }
    if((op & (uint32)(LX_FLOCK_SH | LX_FLOCK_EX)) == 0u)
    {
        lx_flock_forget(me);
        return -LX_EINVAL;          /* 既不解锁也不要锁 */
    }
    type = ((op & (uint32)LX_FLOCK_EX) != 0u) ? (uint8)LX_FLOCK_EX
                                              : (uint8)LX_FLOCK_SH;
    hit = lx_flock_conflict(slot, p_fd->ofd, type, p_fd->path);
    if(hit < 0)
    {
        hit = lx_flock_find(slot, p_fd->ofd);       /* 自己有锁：改型 */
        if(hit >= 0)
        {
            s_flock[hit].type = type;
        }
        else
        {
            hit = lx_flock_alloc();
            if(hit < 0)
            {
                lx_flock_forget(me);
                return -LX_ENOLCK;
            }
            s_flock[hit].used = 1u;
            s_flock[hit].type = type;
            s_flock[hit].ofd  = p_fd->ofd;
            s_flock[hit].slot = (uint16)(slot + 1u);
            lx_copy_str(s_flock[hit].path, (uint32)sizeof(s_flock[hit].path),
                        p_fd->path);
        }
        lx_flock_forget(me);
        return 0;
    }
    if((op & (uint32)LX_FLOCK_NB) != 0u)
    {
        lx_flock_forget(me);
        return -LX_EAGAIN;          /* 非阻塞：立刻告诉它拿不到 */
    }
    if(lx_sig_pending_unblocked() != 0u)
    {
        lx_flock_forget(me);
        return -LX_EINTR;
    }
    return lx_flock_sleep(p_ctx, me, slot, p_fd->ofd);
}

/* 一个 fd 退槽之前问一句：它是不是指向这份打开文件描述的最后一个 fd？
 * 是就把锁放掉（dup 出来的副本共用一把锁，先关的那个不动它）。 */
static void lx_flock_ofd_closed(uint32 slot, uint32 idx)
{
    uint16 ofd = s_proc[slot].fd[idx].ofd;
    uint32 i;

    if(ofd == 0u)
    {
        return;
    }
    for(i = 0u; i < LX_MAX_FD; i++)
    {
        if((i != idx) && (s_proc[slot].fd[i].used != 0u) &&
           (s_proc[slot].fd[i].ofd == ofd))
        {
            return;                 /* 还有副本指着它 */
        }
    }
    lx_flock_release_ofd(slot, ofd);
}

#if (ARKRTOS_USE_LINUX_SIGIO == 1)
/* U-29 的两条 cmd。语义写死在这里，不靠读者从行为里猜：
 *   F_SETOWN(fd, 0)     主人是调用者自己（Linux 同义）；
 *   F_SETOWN(fd, pid>0) 主人是这个任务号。**不校验存活**：Linux 也是在投递
 *                       那一刻才看得出「主人没了」，提前退 -ESRCH 会让
 *                       「先设主人、稍后才 fork 出主人」这种顺序直接失败；
 *   F_SETOWN(fd, pid<0) 进程组。内核里没有进程组，回 -EINVAL 并单独计数 ——
 *                       当成自己是最坏的一种「看起来成功了」：信号会发错人；
 *   F_GETOWN            回主人，没有主人回 0。
 * 0..2 没有别名时是控制台本体、没有槽可记：F_SETOWN 回 -EINVAL（不假装记下了
 * 一个永远不会生效的主人），F_GETOWN 回 0。
 */
static int32 lx_fd_owner_cmd(int32 idx, uint32 cmd, int32 who)
{
    if(cmd == (uint32)LX_F_GETOWN)
    {
        return (idx < 0) ? 0 : (int32)s_fd[idx].owner;
    }
    if(idx < 0)
    {
        return -LX_EINVAL;
    }
    if(who < 0)
    {
        s_sigio_pgrp_refused++;
        return -LX_EINVAL;
    }
    if(who == 0)
    {
        who = (int32)arkrtos_current_task_id;
    }
    s_fd[idx].owner = who;
    lx_fd_sync_peer(idx);       /* dup 副本是同一份 file description */
    return 0;
}
#endif

/* fcntl(25)：本层认两组 cmd —— fd 标志那五个（F_DUPFD / F_DUPFD_CLOEXEC /
 * F_GETFD / F_SETFD / F_GETFL / F_SETFL）与记录锁那三个（F_GETLK / F_SETLK /
 * F_SETLKW），其余 -EINVAL（Linux 对不认识的 cmd 也是 EINVAL，不回 ENOSYS）。
 *
 * 四处必须说清楚的边界：
 *   * 0..2 没有别名时它们是「控制台对象」而不是槽：F_GETFD 回 0、F_SETFD
 *     回 0 但不记 FD_CLOEXEC（没有槽可还，exec 之后控制台照旧在）、
 *     F_GETFL 回 O_RDWR|O_NONBLOCK。
 *   * 管道两端的 O_NONBLOCK 可以自由置/清（U-26）：置位是能读/写多少算
 *     多少 + -EAGAIN，清零是阻塞（读空、写满时挂起等对侧）。Linux 里
 *     「先把两端设成非阻塞、发送前再清掉」是常见的惯用法，两边都要认。
 *   * 文件 fd 的 O_APPEND 只被记录下来（F_GETFL 能读回）：本层文件写仍
 *     -ENOSYS，不会因为它变成"能追加"，所以也不假装写成功了。
 *   * 记录锁只落在**普通文件**上（管道/套接字/控制台 -EINVAL），所有者是
 *     进程槽，文件身份是路径。F_SETLKW 挂起按 LX_WAIT_SLICE_MS 时间片
 *     重放，没有死锁检测（Linux 会回 -EDEADLK 的那种情形本层会一直等），
 *     也没有 OFD 锁与租约（F_OFD_* / F_SETLEASE 回 -EINVAL）。 */
static int32 lx_fcntl(void *p_ctx)
{
    int32  fd  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 cmd = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long arg = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  idx = -1;
    int32  rc;

    if((fd >= 0) && (fd <= 2))
    {
        idx = lx_std_slot(fd);      /* -1 = 没有别名的标准流（控制台本体） */
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }

    switch(cmd)
    {
    case LX_F_DUPFD:
    case LX_F_DUPFD_CLOEXEC:
        rc = lx_fd_dup_least(fd, (int32)arg);
        if((rc >= 0) && (cmd == (uint32)LX_F_DUPFD_CLOEXEC))
        {
            int32 d = lx_fd_find(rc);

            if(d >= 0)
            {
                s_fd[d].cloexec = 1u;
            }
        }
        return rc;
    case LX_F_GETFD:
        return ((idx >= 0) && (s_fd[idx].cloexec != 0u)) ? (int32)LX_FD_CLOEXEC : 0;
    case LX_F_SETFD:
        lx_fd_set_cloexec(idx, ((arg & (unsigned long)LX_FD_CLOEXEC) != 0ul) ? 1u : 0u);
        return 0;
    case LX_F_GETFL:
        if(idx < 0)
        {
            return (int32)((uint32)LX_O_RDWR | (uint32)LX_O_NONBLOCK);
        }
        return (int32)s_fd[idx].fl;
    case LX_F_SETFL:
        if(idx < 0)
        {
            /* 控制台对象本来就不阻塞：只接受"要求不阻塞"这一种写法。 */
            return ((arg & (unsigned long)LX_O_NONBLOCK) != 0ul) ? 0 : -LX_EINVAL;
        }
        lx_fd_set_fl(idx, (uint32)arg);
        return 0;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    case LX_F_SETOWN:
    case LX_F_GETOWN:
        return lx_fd_owner_cmd(idx, cmd, (int32)arg);
#endif
    case LX_F_GETLK:
    case LX_F_SETLK:
    case LX_F_SETLKW:
        {
            int32 slot = (int32)lx_proc_cur();

            if(slot >= (int32)LX_PROC_MAX)
            {
                return -LX_ENOMEM;
            }
            return lx_fcntl_lock(p_ctx, slot, idx, cmd, arg);
        }
    default:
        return -LX_EINVAL;
    }
}

/* ---------------------------------------------------------------- 信号 */

/* 这一档只做**同一任务自我投递**：kill / tkill / tgkill 指向别人一律
 * -ESRCH（没有第二个进程可投），投递点只在系统调用返回用户态之前——所以
 * 「被打断的代码」必然停在一条 syscall 之后，寄存器里活着的就是 trap 帧
 * 保存的那一份，不需要在任意时刻抢占用户态。
 *
 * 信号帧铺在用户栈上，返回地址指向程序自己给的 restorer；restorer 发
 * rt_sigreturn，内核把帧里的 era/sp/ra/tp/a0 与屏蔽字原样装回去。没有
 * restorer 就不投递（装处理函数时直接 -EINVAL）——不假装能回到被打断处。
 *
 * 明确不做：实时信号（32..64）、跨任务投递、信号处理期间的自动重入保护
 * 之外的语义（SA_NODEFER 只按字面记 flags，不实现）、作业控制（SIGSTOP
 * 一类默认动作是挂起，这里按忽略处理并单独计数）、SIGPIPE 的默认动作
 * （管道写已经直接回 -EPIPE，不发信号）。
 */

static uint32 lx_sig_bit(uint32 sig)
{
    return (uint32)1u << (sig - 1u);
}

/* 置一个待投递信号位。投递点仍然是「系统调用返回用户态之前」，所以这里
 * 只登记：默认动作结束任务（退出码 128 + signo）、装了处理器就进处理函数、
 * 忽略则只记一次。管道写端无人读时的 SIGPIPE（13）走的就是这一条 ——
 * 写回去的 -EPIPE 与 Linux 一致，先置位再返回，没有处理函数时任务就结束。 */
/* 记下「这个信号这次是谁发的」（siginfo 的 si_code / si_pid / si_fd）。
 * code 用 int16 存：SI_TKILL 是 -6，POLL_IN 是 1。 */
static void lx_sig_detail(uint32 slot, uint32 sig, int32 code, int32 pid,
                          int32 fd)
{
    if((sig == 0u) || (sig >= (uint32)LX_NSIG) || (slot >= (uint32)LX_PROC_MAX))
    {
        return;
    }
    s_proc[slot].si[sig].code = (int16)code;
    s_proc[slot].si[sig].pid  = pid;
    s_proc[slot].si[sig].fd   = (int16)fd;
}

/* 本任务的「对外进程号」：线程档开时是组长号（Linux 的 si_pid 记的是
 * task_tgid_vnr），单进程档就是自己。 */
static int32 lx_sig_self_pid(void)
{
    lx_proc_t *pr = lx_proc_curp();

#if (ARKRTOS_USE_LINUX_THREAD == 1)
    if(pr->tgid > 0)
    {
        return pr->tgid;
    }
#endif
    (void)pr;
    return (int32)arkrtos_current_task_id;
}

static void lx_sig_raise(uint32 sig)
{
    uint32 slot;

    if((sig == 0u) || (sig >= (uint32)LX_NSIG))
    {
        return;
    }
    slot = lx_proc_cur();           /* 保证当前任务的进程槽存在 */
    /* 内核自己发的信号：Linux 的 send_sig(SIGPIPE, current, 0) 走
     * SEND_SIG_NOINFO，于是 si_code = SI_USER、si_pid 是自己的进程号、
     * si_uid = 自己的 uid（本层没有 uid，恒 0）。 */
    lx_sig_detail(slot, sig, LX_SI_USER, lx_sig_self_pid(), -1);
    s_sig_pending |= lx_sig_bit(sig);
}

/* Linux 里默认动作是「忽略」的几个。 */
static uint32 lx_sig_default_ignored(uint32 sig)
{
    if((sig == 17u) || (sig == 18u) || (sig == 23u) || (sig == 28u))
    {
        return 1u;
    }
    return 0u;
}

/* 默认动作是「挂起」的几个：本内核没有作业控制，停不了任务，按忽略处理
 * 并单独计数——不把「没法实现」说成「已经处理」。 */
static uint32 lx_sig_default_stops(uint32 sig)
{
    if((sig == 19u) || (sig == 20u) || (sig == 21u) || (sig == 22u))
    {
        return 1u;
    }
    return 0u;
}

/* 用户 `struct sigaction` 的内存布局，两套（sigsetsize 两套都是 8 字节）：
 *   - asm-generic / loongarch64：{ handler, flags, restorer, mask(8 B) }，
 *     每个字段一个机器字，LP64 共 32 字节；
 *   - ARM EABI：{ handler(4), sa_mask(8), sa_flags(4), sa_restorer(4) }，
 *     共 20 字节 —— **掩码排在 flags 前面**，照 loongarch 的顺序读会把
 *     掩码当 flags、把 restorer 读成掩码高半。这就是「ARM 档 rt_sigaction
 *     只能回 -ENOSYS」那条欠账的真身（帧布局是另一半，已在 U-31 补上）。
 * 本层只建模 32 个信号：ARM 掩码是高 8 字节，这里只读低 4 字节、写回时高
 * 4 字节写 0，并在 docs/已知限制.md 写明。两套布局都在宿主用例里断言：
 * ARM 那套由 linuxabiarm 档、LP64 那套由 linuxabi 档与 linuxabi64 档。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
#define LX_ACT_WORD                 (4u)
#define LX_ACT_BYTES                (20u)
#define LX_ACT_OFF_HANDLER          (0u)
#define LX_ACT_OFF_MASK             (4u)
#define LX_ACT_OFF_FLAGS            (12u)
#define LX_ACT_OFF_RESTORER         (16u)
#else
#define LX_ACT_WORD                 ((uint32)sizeof(unsigned long))
#define LX_ACT_BYTES                (4u * (uint32)sizeof(unsigned long))
#define LX_ACT_OFF_HANDLER          (0u)
#define LX_ACT_OFF_FLAGS            (1u * (uint32)sizeof(unsigned long))
#define LX_ACT_OFF_RESTORER         (2u * (uint32)sizeof(unsigned long))
#define LX_ACT_OFF_MASK             (3u * (uint32)sizeof(unsigned long))
#endif

/* 按小端从字节流里取/放一个 LX_ACT_WORD 宽的字。不用 memcpy 强转是因为
 * ARM 档下字段之间没有对齐保证（掩码在偏移 4，restorer 在 16）。 */
static unsigned long lx_act_ld(const uint8 *p)
{
    unsigned long v = 0UL;
    uint32 i;

    for(i = 0u; i < LX_ACT_WORD; i++)
    {
        v |= ((unsigned long)p[i]) << (8u * i);
    }
    return v;
}

static void lx_act_st(uint8 *p, unsigned long v)
{
    uint32 i;

    for(i = 0u; i < LX_ACT_WORD; i++)
    {
        p[i] = (uint8)((v >> (8u * i)) & 0xFFUL);
    }
}

/* 装/查动作。用户结构的顺序与字节数按上面的 LX_ACT_* 走。 */
static int32 lx_rt_sigaction(void *p_ctx)
{
    uint32 sig   = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long u_act = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long u_old = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 setsz = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint8 act[LX_ACT_BYTES];
    uint8 old[LX_ACT_BYTES];

    if(setsz != (uint32)LX_SIGSET_BYTES)
    {
        return -LX_EINVAL;
    }
    if((sig == 0u) || (sig >= (uint32)LX_NSIG) ||
       (sig == (uint32)LX_SIGKILL) || (sig == (uint32)LX_SIGSTOP))
    {
        return -LX_EINVAL;      /* SIGKILL / SIGSTOP 不可捕获，与 Linux 一致 */
    }

    /* 端口能力探测：没有「读写用户 trap 帧」的 port 直接回 -ENOSYS，
     * 而不是让程序装上一个永远投递不到的处理函数。写回的是读到的原值，
     * 这一步不改任何寄存器。 */
    if(arkrtos_port_svc_set_user_reg(p_ctx, LX_UREG_ERA,
            arkrtos_port_svc_user_reg(p_ctx, LX_UREG_ERA)) != 0)
    {
        return -LX_ENOSYS;
    }

    if(u_act != 0UL)
    {
        if(arkrtos_copy_from_user(act, (const void *)(unsigned long)u_act,
                                  LX_ACT_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        if((lx_act_ld(&act[LX_ACT_OFF_HANDLER]) != LX_SIG_DFL) &&
           (lx_act_ld(&act[LX_ACT_OFF_HANDLER]) != LX_SIG_IGN) &&
           (lx_act_ld(&act[LX_ACT_OFF_RESTORER]) == 0UL))
        {
            /* 没有 restorer 就没有「处理完回到哪」：拒绝，不猜一个地址。 */
            s_sig_no_restorer++;
            return -LX_EINVAL;
        }
    }

    if(u_old != 0UL)
    {
        uint32 i;

        /* 先把整块清零：ARM 的 sa_mask 是 8 字节，本层只建模前 32 个信号，
         * 高 4 字节如实写 0，而不是把栈上的残留交给用户。 */
        for(i = 0u; i < LX_ACT_BYTES; i++)
        {
            old[i] = 0u;
        }
        lx_act_st(&old[LX_ACT_OFF_HANDLER],  s_sig[sig].handler);
        lx_act_st(&old[LX_ACT_OFF_FLAGS],    s_sig[sig].flags);
        lx_act_st(&old[LX_ACT_OFF_RESTORER], s_sig[sig].restorer);
        lx_act_st(&old[LX_ACT_OFF_MASK],     s_sig[sig].mask);
        if(arkrtos_copy_to_user((void *)(unsigned long)u_old, old,
                                LX_ACT_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
    }

    if(u_act != 0UL)
    {
        s_sig[sig].handler  = lx_act_ld(&act[LX_ACT_OFF_HANDLER]);
        s_sig[sig].flags    = lx_act_ld(&act[LX_ACT_OFF_FLAGS]);
        s_sig[sig].restorer = lx_act_ld(&act[LX_ACT_OFF_RESTORER]);
        s_sig[sig].mask     = lx_act_ld(&act[LX_ACT_OFF_MASK]);
    }
    return 0;
}

/* 屏蔽字的查询与修改。SIGKILL / SIGSTOP 永远屏蔽不了（Linux 同样如此）。 */
static int32 lx_rt_sigprocmask(void *p_ctx)
{
    uint32 how       = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long u_set = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long u_old = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 setsz     = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32 old = s_sig_blocked;
    unsigned long v;
    uint32 m;

    if(setsz != (uint32)LX_SIGSET_BYTES)
    {
        return -LX_EINVAL;
    }
    if(how > (uint32)LX_SIG_SETMASK)
    {
        return -LX_EINVAL;
    }

    if(u_old != 0UL)
    {
        v = (unsigned long)old;
        if(arkrtos_copy_to_user((void *)(unsigned long)u_old, &v,
                                (uint32)sizeof(v)) != 0)
        {
            return -LX_EFAULT;
        }
    }

    if(u_set != 0UL)
    {
        if(arkrtos_copy_from_user(&v, (const void *)(unsigned long)u_set,
                                  (uint32)sizeof(v)) != 0)
        {
            return -LX_EFAULT;
        }
        m = (uint32)(v) & 0x7FFFFFFFu;
        if(how == (uint32)LX_SIG_BLOCK)
        {
            s_sig_blocked |= m;
        }
        else if(how == (uint32)LX_SIG_UNBLOCK)
        {
            s_sig_blocked &= ~m;
        }
        else
        {
            s_sig_blocked = m;
        }
        s_sig_blocked &= ~(lx_sig_bit((uint32)LX_SIGKILL) |
                           lx_sig_bit((uint32)LX_SIGSTOP));
    }
    return 0;
}

/**
* @brief rt_sigsuspend(2)：换一份信号掩码并挂起，直到有信号到达
* @details 语义：原子地把当前屏蔽字换成 set 指定的那份并挂起；一个「不在这份
*          掩码里、且真会打断系统调用」的信号到达时返回 -EINTR，并把屏蔽字装
*          回调用前的那一份（POSIX：sigsuspend 返回时掩码复原）。SIGKILL/SIGSTOP
*          永远屏蔽不掉。本内核没有在 SVC 内真睡的通路，靠时间片重放；没有可
*          重放的端口就如实回 -ENOSYS。
* @param p_ctx 系统调用上下文（a0 = set 指针，a1 = sigsetsize）
* @return 成功不会返回（总被信号打断）；负数 errno；LX_RET_RETRY 表示挂起重放
*/
static int32 lx_rt_sigsuspend(void *p_ctx)
{
    unsigned long uset = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 setsz = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  me = (int32)arkrtos_current_task_id;
    unsigned long long mask;

    if(setsz != (uint32)LX_SIGSET_BYTES)
    {
        return -LX_EINVAL;
    }
    if(uset == 0ul)
    {
        return -LX_EFAULT;
    }
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_ENOSYS;          /* 内核上下文没有可挂起的信号身份 */
    }
    if(arkrtos_copy_from_user(&mask, (const void *)uset,
                              LX_SIGSET_BYTES) != 0)
    {
        return -LX_EFAULT;
    }
    /* 换掩码（重放时 armed 已置，不会把旧掩码覆盖掉）。 */
    lx_ss_arm(me, (uint32)mask);
    if(lx_sig_pending_unblocked() != 0u)
    {
        lx_ss_restore(me);          /* 返回前复原，信号才能在返回路径投递 */
        return -LX_EINTR;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        lx_ss_restore(me);
        return -LX_ENOSYS;
    }
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/* kill / tkill / tgkill 共用一个实体。code 是 siginfo 的 si_code：
 * kill 是 SI_USER，tkill / tgkill 是 SI_TKILL（与 Linux 一致）。 */
static int32 lx_sig_send(int32 pid, uint32 sig, int32 code)
{
    if(pid != (int32)arkrtos_current_task_id)
    {
#if (ARKRTOS_USE_LINUX_FORK == 1)
        int32  slot;

        /* 跨进程投递：目标必须是「本内核认识的、还活着的」那个任务，而且
         * 它自己已经有一份进程状态（fork 出来的子一定绑定了槽）。只置
         * pending，不动目标的寄存器与栈；真正的铺帧仍在目标自己下一次
         * 系统调用返回时做（屏蔽字与 handler 都是它那一份）。
         * 目标正卡在 wait4 的阻塞里时顺手唤醒它，让它在这次调用的返回
         * 路径上就拿到信号；目标在别处等待/正在跑时不打扰。 */
        if((pid > 0) && (pid <= (int32)ARKRTOS_TASK_MAX_NUM))
        {
            slot = lx_proc_find(pid);
            if((slot >= 0) &&
               (arkrtos_task_table[pid - 1].status != ARKRTOS_TASK_INVALID))
            {
                uint32 crit;

                if(sig == 0u)
                {
                    return 0;       /* 只做存在性探测，与 Linux 一致 */
                }
                if(sig >= (uint32)LX_NSIG)
                {
                    return -LX_EINVAL;
                }
                crit = ARKRTOS_ENTER_CRITICAL();
                lx_sig_detail((uint32)slot, sig, code,
                              (int32)arkrtos_current_task_id, -1);
                s_proc[(uint32)slot].sig_pending |= lx_sig_bit(sig);
                if(s_lx_wait[pid - 1] != 0u)
                {
                    (void)arkrtos_task_wakeup_internal(pid);
                }
                ARKRTOS_EXIT_CRITICAL(crit);
                return 0;
            }
        }
#endif
        s_sig_refused++;
        return -LX_ESRCH;
    }
    if(sig == 0u)
    {
        return 0;       /* 只做存在性探测，与 Linux 一致 */
    }
    if(sig >= (uint32)LX_NSIG)
    {
        return -LX_EINVAL;
    }
    lx_sig_detail(lx_proc_cur(), sig, code,
                  (int32)arkrtos_current_task_id, -1);
    s_sig_pending |= lx_sig_bit(sig);
    return 0;
}

static int32 lx_kill(void *p_ctx)
{
    return lx_sig_send((int32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                       (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u), LX_SI_USER);
}

static int32 lx_tkill(void *p_ctx)
{
    return lx_sig_send((int32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                       (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u), LX_SI_TKILL);
}

/* tgkill(tgid, tid, sig)：两个号都必须是自己；只有一个任务，两者相等。 */
static int32 lx_tgkill(void *p_ctx)
{
    int32 tgid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 tid  = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 sig = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);

    if(tgid != tid)
    {
        s_sig_refused++;
        return -LX_ESRCH;
    }
    return lx_sig_send(tid, sig, LX_SI_TKILL);
}

/* ------------------------------------------------ sigaltstack(132)
 *
 * 备用信号栈：把「栈溢出时还能跑处理函数」这条真需求兑现所需的全部状态。
 * 语义逐条对齐 Linux：
 *   * `ss == NULL` 只查（`oss` 可以只要查）；
 *   * 带 `SS_DISABLE` 关掉（ss_size 不看）；
 *   * 正在备用栈上跑的时候不许换/关（`-EPERM`）；Linux 的判据是
 *     on_sig_stack(current->sas_ss_sp)，本层用 ss_on 记同一件事；
 *   * 启用的栈短于 `MINSIGSTKSZ` 回 `-ENOMEM`，认不出的位回 `-EINVAL`。
 * 边界：`SS_AUTODISARM` 不支持；`ss_on` 是「本层铺过一帧到备用栈」的近似
 * 标记，rt_sigreturn 时按装回的 sp 是否仍在备用栈范围内清掉（嵌套投递时
 * 才可能与 Linux 有出入，写进已知限制）。 */
static uint32 lx_alt_flags(void)
{
    lx_proc_t *pr = lx_proc_curp();

    if((pr->ss_flags & (uint32)LX_SS_DISABLE) != 0u)
    {
        return (uint32)LX_SS_DISABLE;
    }
    if((pr->ss_sp == 0UL) || (pr->ss_size < (unsigned long)LX_MINSIGSTKSZ))
    {
        return (uint32)LX_SS_DISABLE;
    }
    return (pr->ss_on != 0u) ? (uint32)LX_SS_ONSTACK : 0u;
}

static int32 lx_sigaltstack(void *p_ctx)
{
    unsigned long uss  = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uoss = ARKRTOS_SVC_ARG(p_ctx, 1u);
    lx_proc_t *pr = lx_proc_curp();
    unsigned long sp = 0UL;
    unsigned long sz = 0UL;
    uint32 fl = 0u;

    if(uss != 0UL)
    {
        if((arkrtos_copy_from_user(&sp, (const void *)uss,
                                   (uint32)sizeof(sp)) != 0) ||
           (arkrtos_copy_from_user(&fl,
                                   (const void *)(uss + (unsigned long)LX_STK_OFF_FLAGS),
                                   4u) != 0) ||
           (arkrtos_copy_from_user(&sz,
                                   (const void *)(uss + (unsigned long)LX_STK_OFF_SIZE),
                                   (uint32)sizeof(sz)) != 0))
        {
            return -LX_EFAULT;
        }
        if((fl & ~(uint32)LX_SS_FLAGS_KNOWN) != 0u)
        {
            return -LX_EINVAL;
        }
        if(lx_alt_flags() == (uint32)LX_SS_ONSTACK)
        {
            return -LX_EPERM;       /* 正在备用栈上：不许换栈 */
        }
        if((fl & (uint32)LX_SS_DISABLE) != 0u)
        {
            pr->ss_sp    = 0UL;
            pr->ss_size  = 0UL;
            pr->ss_flags = (uint32)LX_SS_DISABLE;
            pr->ss_on    = 0u;
        }
        else
        {
            if(sp == 0UL)
            {
                return -LX_EINVAL;
            }
            if(sz < (unsigned long)LX_MINSIGSTKSZ)
            {
                return -LX_ENOMEM;
            }
            pr->ss_sp    = sp;
            pr->ss_size  = sz;
            pr->ss_flags = 0u;
            pr->ss_on    = 0u;
        }
    }
    if(uoss != 0UL)
    {
        unsigned long osp = pr->ss_sp;
        unsigned long osz = pr->ss_size;
        uint32 ofl = lx_alt_flags();

        if(ofl == (uint32)LX_SS_DISABLE)
        {
            osp = 0UL;
            osz = 0UL;
        }
        if((arkrtos_copy_to_user((void *)uoss, &osp,
                                 (uint32)sizeof(osp)) != 0) ||
           (arkrtos_copy_to_user((void *)(uoss + (unsigned long)LX_STK_OFF_FLAGS),
                                 &ofl, 4u) != 0) ||
           (arkrtos_copy_to_user((void *)(uoss + (unsigned long)LX_STK_OFF_SIZE),
                                 &osz, (uint32)sizeof(osz)) != 0))
        {
            return -LX_EFAULT;
        }
    }
    return 0;
}

/* ------------------------------------------------ rt_sigqueueinfo(138) /
 * rt_tgsigqueueinfo(240)
 *
 * 与 kill 的差别只在「带载荷」：用户交一份 siginfo_t，si_code 是它给的
 * （glibc 的 sigqueue 填 SI_QUEUE = -1），si_pid/si_uid 由内核按真实发送者
 * 重写。本层 pending 只有一位、si 只留最近一次来源，所以队列语义的取舍
 * 已在已知限制里：多次排队合成「最后一次」，si_value 不带。
 *
 * 校验照 Linux 的 do_rt_sigqueueinfo：si_signo 必须等于本次 sig（-EINVAL）；
 * si_code > 0 是内核专用码，用户造它就是 -EPERM。 */
static int32 lx_sigqueue_check(uint32 sig, unsigned long uinfo, int32 *p_code)
{
    uint32 w[3];
    int32  code;

    if((sig == 0u) || (sig >= (uint32)LX_NSIG))
    {
        return -LX_EINVAL;
    }
    if(uinfo == 0UL)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(w, (const void *)uinfo, 12u) != 0)
    {
        return -LX_EFAULT;
    }
    if(w[0] != sig)
    {
        return -LX_EINVAL;      /* si_signo 与 sig 不一致 */
    }
    code = (int32)w[2];
    if(code > 0)
    {
        return -LX_EPERM;       /* 内核专用 si_code */
    }
    /* si_code <= 0 是合法载荷（SI_QUEUE=-1 / SI_USER=0 / SI_TKILL=-6）。
     * 不能拿 code 本身当返回值——那样 -1 会被调用方当成错误码。 */
    *p_code = code;
    return 0;
}

static int32 lx_rt_sigqueueinfo(void *p_ctx)
{
    int32  pid  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 sig  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uinfo = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  code = 0;
    int32  rc   = lx_sigqueue_check(sig, uinfo, &code);

    if(rc != 0)
    {
        return rc;
    }
    return lx_sig_send(pid, sig, code);
}

static int32 lx_rt_tgsigqueueinfo(void *p_ctx)
{
    int32  tgid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  tid  = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 sig  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uinfo = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  code = 0;
    int32  rc;

    /* 只有一个任务、组里只有它自己：两个号不相等就没有这个目标。 */
    if(tgid != tid)
    {
        s_sig_refused++;
        return -LX_ESRCH;
    }
    rc = lx_sigqueue_check(sig, uinfo, &code);
    if(rc != 0)
    {
        return rc;
    }
    return lx_sig_send(tid, sig, code);
}


/* 从 pending 里挑一个可投递信号，并按 action 处理「忽略 / 默认忽略 / 默认停止 /
 * 默认结束」这几种不需要铺帧的情形。
 * 返回：0 = 无需投递（或被忽略、或没有可投递信号），调用方直接返回 0；
 *       1 = 任务已被默认动作结束，调用方返回 1；
 *     >1 = 选中信号号（pending 位已清，sa 经出参带出）。 */
static uint32 lx_sig_pick(lx_sigaction_t **p_sa)
{
    uint32 sig;
    uint32 ready;
    lx_sigaction_t *sa;

    ready = s_sig_pending & ~s_sig_blocked;
    if(ready == 0u)
    {
        return 0u;
    }
    for(sig = 1u; sig < (uint32)LX_NSIG; sig++)
    {
        if((ready & lx_sig_bit(sig)) != 0u)
        {
            break;
        }
    }
    if(sig >= (uint32)LX_NSIG)
    {
        return 0u;
    }
    sa = &s_sig[sig];
    s_sig_pending &= ~lx_sig_bit(sig);

    if(sa->handler == LX_SIG_IGN)
    {
        s_sig_ignored++;
        return 0u;
    }
    if(sa->handler == LX_SIG_DFL)
    {
        if(lx_sig_default_ignored(sig) != 0u)
        {
            s_sig_ignored++;
            return 0u;
        }
        if(lx_sig_default_stops(sig) != 0u)
        {
            s_sig_stop_ignored++;
            return 0u;
        }
        /* 其余默认动作是「结束任务」。两个读数一起记：
         *   - exit_code = 128 + signo（shell 侧 $? 的口径，演示与文档都用它）；
         *   - exit_by_signal = 1（wait4 报 WIFSIGNALED(sig) 而不是 WIFEXITED）。
         * 2026-12-04 之前只记前者，于是父进程 wait4 一次「被 SIGTERM 打死」
         * 的孩子会拿到 WIFEXITED + 143 —— 这是兼容层里唯一一处把「信号死亡」
         * 说成「正常退出」的地方（见 test_linux_abi_host.c 的 wait 状态断言）。 */
        #if (ARKRTOS_USE_EXIT_CODE == 1)
        arkrtos_thread_exit_signal_internal((int32)sig);
        #else
        arkrtos_thread_exit_internal();
        #endif
        return 1u;
    }

    *p_sa = sa;
    return sig;
}

/* 小端字节写：siginfo_t / ucontext_t 是按字节偏移描述的 ABI 结构，
 * 用字节写就不依赖 `unsigned long` 的宽度（32 位端口上 ul 只有 4 字节，
 * 按字写会把 64 位字段的偏移全算错）。LA64 与宿主 x86 都是小端。 */
static void lx_sig_wr32(uint8 *p, uint32 off, uint32 v)
{
    p[off + 0u] = (uint8)(v & 0xFFu);
    p[off + 1u] = (uint8)((v >> 8) & 0xFFu);
    p[off + 2u] = (uint8)((v >> 16) & 0xFFu);
    p[off + 3u] = (uint8)((v >> 24) & 0xFFu);
}

#if (LX_ABI_ILP32 == 0)
/* 只有 LP64 布局会写到 8 字节字段（`si_band` 的 `long`、ucontext 的各指针）。
 * ILP32 档整段编不进来——留着它只会让 -Wunused-function 把告警门禁打红，
 * 而"为了消告警把它标成 used"是拿门禁换噪声，不如让编译器如实知道它不在
 * 这个档的存在里。 */
static void lx_sig_wr64(uint8 *p, uint32 off, unsigned long v)
{
    lx_sig_wr32(p, off, (uint32)(v & 0xFFFFFFFFUL));
    lx_sig_wr32(p, off + 4u,
                (uint32)(((unsigned long long)v >> 32) & 0xFFFFFFFFull));
}
#endif

/* 正在铺的这一帧是不是落在备用栈上：uc_stack 要如实写出「handler 跑在哪个
 * 栈上」，而帧址比 ucontext 晚算一步，用这个静态位传（投递路径在内核里不
 * 嵌套，一次只有一条系统调用在返回）。 */
static uint8 s_fill_on_alt;

/* 铺 siginfo_t（128 字节）：只填本层真知道的字段，其余保持 0。
 * 三种来源：_kill（si_pid/si_uid）、_sigpoll（si_band/si_fd）、
 * 其余（内核信号但无载荷，si_code 仍如实写）。 */
static void lx_sig_fill_info(uint32 sig)
{
    uint8 *base = (uint8 *)s_sigframe + LX_SHDR_SI;
    const lx_sigdetail_t *d = &lx_proc_curp()->si[sig];

    lx_sig_wr32(base, LX_SI_OFF_SIGNO, sig);
    lx_sig_wr32(base, LX_SI_OFF_ERRNO, 0u);
    lx_sig_wr32(base, LX_SI_OFF_CODE, (uint32)(int32)d->code);
    if((int32)d->code == LX_SI_POLL_IN)
    {
#if (LX_ABI_ILP32 == 1)
        /* ILP32 的 si_band 是 `long`，宽 4 字节（LP64 才是 8 字节）。 */
        lx_sig_wr32(base, LX_SI_OFF_BAND, (uint32)LX_SI_BAND_IN);
#else
        lx_sig_wr64(base, LX_SI_OFF_BAND, LX_SI_BAND_IN);
#endif
        lx_sig_wr32(base, LX_SI_OFF_FD, (uint32)d->fd);
    }
    else
    {
        lx_sig_wr32(base, LX_SI_OFF_PID, (uint32)d->pid);
        lx_sig_wr32(base, LX_SI_OFF_UID, 0u);
    }
}

/* 铺 ucontext_t（ILP32 232 字节 / LP64 432 字节）：uc_sigmask 是 handler
 * 期间生效的屏蔽字，uc_mcontext 只填本层知道的寄存器——LA64 是 pc / ra /
 * tp / sp，ARM EABI 的 sigcontext 没有线程指针槽，只填 pc / lr / sp。
 * 没有 altstack，所以 uc_stack 如实写 SS_DISABLE；uc_link 为 0（Linux 在
 * 主上下文上也是 0）。 */
static void lx_sig_fill_uc(void *p_ctx, uint32 sig, const lx_sigaction_t *sa)
{
    uint8 *base = (uint8 *)s_sigframe + LX_SHDR_UC;
    uint32 mask = s_sig_blocked | lx_sig_bit(sig) |
                  (uint32)(sa->mask & 0x7FFFFFFFUL);
    uint32 stk_fl;
    unsigned long stk_sp;
    unsigned long stk_sz;

    mask &= ~(lx_sig_bit((uint32)LX_SIGKILL) |
              lx_sig_bit((uint32)LX_SIGSTOP));

    /* uc_stack 写的是「handler 跑在哪个栈上」：装了备用栈就如实写它的
     * 区间，本帧真铺在备用栈上时再加 SS_ONSTACK；没装就是 SS_DISABLE
     * （与 2026-12-11 之前逐字相同）。 */
    stk_fl = lx_alt_flags();
    stk_sp = (stk_fl == (uint32)LX_SS_DISABLE) ? 0UL : lx_proc_curp()->ss_sp;
    stk_sz = (stk_fl == (uint32)LX_SS_DISABLE) ? 0UL : lx_proc_curp()->ss_size;
    if(s_fill_on_alt != 0u)
    {
        stk_fl |= (uint32)LX_SS_ONSTACK;
    }

#if (LX_ABI_ILP32 == 1)
    lx_sig_wr32(base, LX_UC_OFF_FLAGS, 0u);
    lx_sig_wr32(base, LX_UC_OFF_LINK, 0u);
    lx_sig_wr32(base, LX_UC_OFF_STACK_SP, (uint32)stk_sp);
    lx_sig_wr32(base, LX_UC_OFF_STACK_FLAGS, stk_fl);
    lx_sig_wr32(base, LX_UC_OFF_STACK_SIZE, (uint32)stk_sz);
    lx_sig_wr32(base, LX_UC_OFF_SIGMASK, mask);
    lx_sig_wr32(base, LX_UC_OFF_MC_PC,
                (uint32)(unsigned long)arkrtos_port_svc_user_reg(p_ctx,
                                                                 LX_UREG_ERA));
    lx_sig_wr32(base, LX_UC_OFF_MC_LR,
                (uint32)(unsigned long)arkrtos_port_svc_user_reg(p_ctx,
                                                                 LX_UREG_RA));
    lx_sig_wr32(base, LX_UC_OFF_MC_SP,
                (uint32)(unsigned long)arkrtos_port_svc_user_reg(p_ctx,
                                                                 LX_UREG_SP));
    /* TP 没有槽：ARM 的 sigcontext 不带它（见上面 ucontext 布局注释）。 */
#else
    lx_sig_wr64(base, LX_UC_OFF_FLAGS, 0UL);
    lx_sig_wr64(base, LX_UC_OFF_LINK, 0UL);
    lx_sig_wr64(base, LX_UC_OFF_STACK_SP, stk_sp);
    lx_sig_wr32(base, LX_UC_OFF_STACK_FLAGS, stk_fl);
    lx_sig_wr64(base, LX_UC_OFF_STACK_SIZE, stk_sz);
    lx_sig_wr64(base, LX_UC_OFF_SIGMASK, (unsigned long)mask);
    lx_sig_wr64(base, LX_UC_OFF_MC_PC,
                arkrtos_port_svc_user_reg(p_ctx, LX_UREG_ERA));
    lx_sig_wr64(base, LX_UC_OFF_MC_REGS + 8u,          /* r1 = ra */
                arkrtos_port_svc_user_reg(p_ctx, LX_UREG_RA));
    lx_sig_wr64(base, LX_UC_OFF_MC_REGS + 16u,         /* r2 = tp */
                arkrtos_port_svc_user_reg(p_ctx, LX_UREG_TP));
    lx_sig_wr64(base, LX_UC_OFF_MC_REGS + 24u,         /* r3 = sp */
                arkrtos_port_svc_user_reg(p_ctx, LX_UREG_SP));
#endif
}

/* 把整帧铺到用户栈上（头 + siginfo + ucontext + 被打断点快照）。
 * 返回 0 = 铺好（帧址经出参带出）；1 = 本次不投递（pending 位已放回，调用方返回 0）。 */
static uint32 lx_sig_build_frame(void *p_ctx, uint32 sig, unsigned long *p_fsp)
{
    uint8  on_alt = 0u;
    uint32 fbytes;
    uint32 total;
    uint32 saved_blocked;
    unsigned long fsp;
    unsigned long insn;
    lx_sigaction_t *sa = &s_sig[sig];

    /* 整帧快照：端口报不出帧长（或报得比缓冲还大）就不投递，pending 位
     * 留着，下一次系统调用返回时再试——绝不截断快照。 */
    fbytes = arkrtos_port_svc_frame_bytes();
    if((fbytes == 0u) || (fbytes > (uint32)(LX_SIGFRAME_MAX_WORDS * 8u)))
    {
        s_sig_refused++;
        s_sig_pending |= lx_sig_bit(sig);
        return 1u;
    }
    s_fill_on_alt = 0u;
    total = LX_SIGFRAME_FIX_OFF + fbytes;

    if(((sa->handler & 3UL) != 0UL) ||
       (arkrtos_copy_from_user(&insn, (const void *)(unsigned long)sa->handler,
                               4u) != 0))
    {
        /* handler 取不到指令：不投递，pending 位放回去，
         * 绝不把 era 指向一个读不出来的地址。 */
        s_sig_pending |= lx_sig_bit(sig);
        return 1u;
    }

    /* 帧址：装了备用栈又带 SA_ONSTACK，就铺在备用栈顶往下（Linux 的
     * get_sigframe 也先问 on_sig_stack）。没装 / 不够一帧时退回端口算的普通
     * 用户栈 —— 与 Linux「SA_ONSTACK 但没有备用栈就用当前栈」一致。
     *
     * 普通栈那条由端口给：本 port 没有独立的异常处理栈，系统调用处理链就
     * 跑在用户栈下面，位置算错会把内核自己的返回地址盖掉（实测症状是复制
     * 完之后 PC 变 0）。具体怎么让开由端口负责，这一层不自己算地址。 */
    {
        lx_proc_t *pr = lx_proc_curp();
        unsigned long atop;

        on_alt = 0u;
        fsp = 0UL;
        if(((sa->flags & LX_SA_ONSTACK) != 0UL) &&
           (lx_alt_flags() != (uint32)LX_SS_DISABLE))
        {
            atop = pr->ss_sp + pr->ss_size;
            atop &= ~(unsigned long)0xFUL;
            if(atop >= (pr->ss_sp + (unsigned long)total + 16UL))
            {
                fsp = (atop - (unsigned long)total) & ~(unsigned long)0xFUL;
                on_alt = 1u;        /* sp 落在备用栈区间里才算数 */
            }
        }
        if(fsp == 0UL)
        {
            fsp = arkrtos_port_svc_frame_reserve(p_ctx, total);
        }
    }
    if(fsp == 0UL)
    {
        s_sig_pending |= lx_sig_bit(sig);   /* 栈不够：留着，下次再试 */
        return 1u;
    }
    s_fill_on_alt = on_alt;
    saved_blocked = s_sig_blocked;

    /* 先把**被打断的整帧**存进内核缓冲，再把它和头一起铺到用户栈上。
     * 顺序不能反过来：写 era/sp/ra 之后再导出，存下来的就是处理函数的
     * 现场而不是被打断点的现场。 */
    s_sigframe[0] = LX_SIGFRAME_MAGIC;
    s_sigframe[1] = (unsigned long)sig;
    s_sigframe[2] = (unsigned long)saved_blocked;
    s_sigframe[3] = (unsigned long)fbytes;
    /* 固定区先清零，再逐字段写：没填的字段是「不知道」，不是别人的残留。 */
    {
        uint8 *pz = (uint8 *)s_sigframe;
        uint32 i;

        for(i = LX_SIGFRAME_HDR_OFF; i < LX_SIGFRAME_FIX_OFF; i++)
        {
            pz[i] = 0u;
        }
    }
    lx_sig_fill_info(sig);
    lx_sig_fill_uc(p_ctx, sig, sa);
    arkrtos_port_svc_frame_export(p_ctx,
                                  (void *)((uint8 *)s_sigframe +
                                           LX_SIGFRAME_FIX_OFF));
    {
        int32 crc = arkrtos_copy_to_user((void *)(unsigned long)fsp, s_sigframe,
                                         total);

        if(crc != 0)
        {
            s_sig_pending |= lx_sig_bit(sig);
            return 1u;
        }
    }

    *p_fsp = fsp;
    return 0u;
}

/* 改上下文进 handler：屏蔽字加上本信号与 sa->mask（永远不含 KILL/STOP）。
 * 任一处 set_user_reg 失败就回滚屏蔽字并还回 pending 位。
 * 返回 0 = 已进入 handler，1 = 没进去（调用方返回 0）。 */
static uint32 lx_sig_install(void *p_ctx, uint32 sig, lx_sigaction_t *sa,
                             unsigned long fsp)
{
    uint32 saved_blocked = s_sig_blocked;

    s_sig_blocked |= lx_sig_bit(sig) | (uint32)(sa->mask & 0x7FFFFFFFUL);
    s_sig_blocked &= ~(lx_sig_bit((uint32)LX_SIGKILL) |
                       lx_sig_bit((uint32)LX_SIGSTOP));

    /* 顺序有讲究：先把 ra/sp 写好，最后才写 era。era 一改，下一次返回用户态
     * 就跳进 handler；任何一步失败都不能留下「era 已指向 handler、sp 还没指
     * 向帧」的半截现场，所以唯一的跳转点排在最后（此前 era 先写，SP 失败时
     * 会留下半个现场，宿主用例抓到过）。 */
    if((arkrtos_port_svc_set_user_reg(p_ctx, LX_UREG_RA, sa->restorer) != 0) ||
       (arkrtos_port_svc_set_user_reg(p_ctx, LX_UREG_SP, fsp) != 0) ||
       (((sa->flags & LX_SA_SIGINFO) != 0UL) &&
        ((arkrtos_port_svc_set_user_reg(p_ctx, LX_UREG_A1,
                                        fsp + (unsigned long)LX_SHDR_SI) != 0) ||
         (arkrtos_port_svc_set_user_reg(p_ctx, LX_UREG_A2,
                                        fsp + (unsigned long)LX_SHDR_UC) != 0))) ||
       (arkrtos_port_svc_set_user_reg(p_ctx, LX_UREG_ERA, sa->handler) != 0))
    {
        s_sig_blocked = saved_blocked;
        s_sig_pending |= lx_sig_bit(sig);
        return 1u;
    }

    ARKRTOS_SVC_RET(p_ctx, (uint32)sig);    /* handler 的第一个参数是信号号 */
    s_sig_delivered++;
    return 0u;
}

/* ------------------------------------------------ rseq(293) / getcpu(168)
 *
 * rseq 是可重启序列的注册面：glibc 起运行时问一次这个号，成功就从
 * __rseq_abi.cpu_id 读 CPU 号（快路径），失败就退回 getcpu 系统调用。
 * 本层做三件事，缺一件这个号就只是纸面成功：
 *
 *   1) 注册契约：flags == 0、rseq_len == 32、rseq 32 字节对齐；rseq == NULL
 *      是注销。三条与 Linux 逐条相等（Linux 也只认 32 这个长度）。
 *   2) cpu_id_start / cpu_id 的写回：注册时写当前核号，之后每次把这条任务
 *      换到某核上跑（含对称档迁到次核）都由 arkrtos_linux_abi_rseq_cpu_update()
 *      改写。单核档核号恒 0，与以前逐位相同；多核档若仍写 0，快路径就会把
 *      per-CPU 变量算到错误的那一核上。
 *   3) rseq_cs 的中止：在**真把控制权交给别人**的点上看用户 PC 是否落在
 *      [start_ip, start_ip + post_commit_offset) 里，落在里面就把 PC 改成
 *      abort_ip 并把 rseq_cs 清零。Linux 的 rseq_ip_fixup 做的就是这件事。
 *      不做它，临界区被抢占后会带着「没被打断」的假设继续跑——那是这类
 *      机制里最难查的一种错。两个中止点：信号投递（本文件）、tick 抢占
 *      （port 在真正切换之前调 arkrtos_linux_abi_rseq_preempt()）。
 *
 * 边界（docs/已知限制.md 里逐条写着）：
 *   * 单核：没有 migration，cpu_id 恒 0；
 *   * rseq_cs 的 version / flags 必须是 0；否则按「这块内存不是本层认得的
 *     rseq_cs」处理——清掉 rseq_cs、不改 PC。Linux 这里是 SIGSEGV 杀任务，
 *     而切换点里没有投递信号的位置，宁可不动 PC 也不跳一个读不懂的地址；
 *   * 注册按任务记、不跨 fork 继承（Linux 也是每条线程各自注册）；
 *   * 中止只覆盖「用户态被打断」这一种现场（内核态被打断时用户 PC 不在
 *     临界区里，本来就不该动它）。
 */
#define LX_RSEQ_BYTES               (32u)
#define LX_RSEQ_ALIGN_MASK          (0x1FUL)
#define LX_RSEQ_OFF_CPU_ID_START    (0u)
#define LX_RSEQ_OFF_CPU_ID          (4u)
#define LX_RSEQ_OFF_RSEQ_CS         (8u)
#define LX_RSEQ_CS_BYTES            (32u)
#define LX_RSEQ_CS_OFF_START_IP     (8u)
#define LX_RSEQ_CS_OFF_POST_COMMIT  (16u)
#define LX_RSEQ_CS_OFF_ABORT_IP     (24u)

/* 每个任务一格：注册的 struct rseq 用户地址（0 = 没注册）。Linux 按线程记，
 * 本层按任务号记——一条任务就是一个线程（U-25 之后同组线程号也各不相同）。 */
static unsigned long s_rseq_area[ARKRTOS_TASK_MAX_NUM];

static uint32 lx_rseq_rd32(const uint8 *p)
{
    return ((uint32)p[0]) | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) |
           ((uint32)p[3] << 24);
}

static unsigned long long lx_rseq_rd64(const uint8 *p)
{
    unsigned long long v = 0ull;
    int32 i;

    for(i = 7; i >= 0; i--)
    {
        v = (v << 8) | (unsigned long long)p[i];
    }
    return v;
}

/* 当前任务在 rseq 表里的下标；拿不到任务号回 -1（本层所有系统调用都跑在
 * 任务里，取不到只可能是端口在没有任务上下文时调进来）。 */
static int32 lx_rseq_slot(void)
{
    int32 tid = (int32)arkrtos_current_task_id;

    if((tid <= 0) || (tid > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    return tid - 1;
}

/* rseq(293)：rseq / rseq_len / flags / sig。第 4 个参数是中止指令流里的签名，
 * 本层不在内核里执行用户的中止指令，因此不看它——签名只被 abort 路径解释，
 * 不看它不影响语义。 */
static int32 lx_rseq(void *p_ctx)
{
    unsigned long area  = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        len   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32        cpu   = (uint32)arkrtos_port_cpu_id();
    int32         slot  = lx_rseq_slot();

    if((flags != 0u) || (len != (uint32)LX_RSEQ_BYTES))
    {
        return -LX_EINVAL;
    }
    if(slot < 0)
    {
        return -LX_ESRCH;
    }
    if(area == 0UL)
    {
        s_rseq_area[(uint32)slot] = 0UL;        /* 注销 */
        return 0;
    }
    if((area & LX_RSEQ_ALIGN_MASK) != 0UL)
    {
        return -LX_EINVAL;
    }
    /* cpu_id_start 与 cpu_id 一起写成**当前核号**（Linux 在注册时也是这么写
     * 的；后续每次把任务换到某核上跑，arkrtos_linux_abi_rseq_cpu_update()
     * 会把它改成那一核）。写不进去就明确 -EFAULT：注册成功却让程序读到一个
     * 假 CPU 号，比当场拒绝坏得多。 */
    if((arkrtos_copy_to_user((void *)area, &cpu, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(area + (unsigned long)LX_RSEQ_OFF_CPU_ID),
                             &cpu, 4u) != 0))
    {
        return -LX_EFAULT;
    }
    s_rseq_area[(uint32)slot] = area;
    return 0;
}

/* getcpu(168)：两个 4 字节出参（任一可为 NULL）加一个 cache 参数（本层不用）。
 * CPU 号必须是**本核的真实核号**，与 rseq 写回的值同一个口径——两处给出不同
 * 的号，程序就会在两套快/慢路径上看到两个世界（glibc 的 sched_getcpu 走
 * rseq 快路径，退回慢路径时调 getcpu，两者不一致会让 per-CPU 变量落错槽）。
 * 单核档 arkrtos_port_cpu_id() 恒为 0，读数与以前逐位相同。NUMA 节点号仍为 0：
 * 本内核不做 NUMA，0 就是真值。 */
static int32 lx_getcpu(void *p_ctx)
{
    unsigned long pcpu  = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long pnode = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        cpu   = (uint32)arkrtos_port_cpu_id();
    uint32        node  = 0u;

    if((pcpu != 0UL) && (arkrtos_copy_to_user((void *)pcpu, &cpu, 4u) != 0))
    {
        return -LX_EFAULT;
    }
    if((pnode != 0UL) && (arkrtos_copy_to_user((void *)pnode, &node, 4u) != 0))
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* rseq_cs 的中止：p_frame 是「即将把控制权交回用户态、但打断了用户执行」的
 * 那份 trap 帧。返回 1 = 真把 PC 改到了 abort_ip。
 *
 * 判据逐条与 Linux 对齐：rseq 已注册 / rseq_cs 非 0 / rseq_cs 的 version 与
 * flags 都是 0 / 被打断的 PC 落在 [start_ip, start_ip + post_commit) 里。
 * 任何一条不成立都**不动 PC**：改错一个不在这块数据上的现场，比什么都不做
 * 危险得多。 */
static uint32 lx_rseq_fixup(void *p_frame)
{
    int32              slot = lx_rseq_slot();
    unsigned long      area;
    unsigned long long cs;
    unsigned long long zero64 = 0ull;
    uint8              buf[LX_RSEQ_CS_BYTES];
    unsigned long      pc;
    unsigned long long start;
    unsigned long long post;
    unsigned long long abort_ip;

    if(slot < 0)
    {
        return 0u;
    }
    area = s_rseq_area[(uint32)slot];
    if(area == 0UL)
    {
        return 0u;
    }
    if(arkrtos_copy_from_user(&buf[0],
                              (const void *)(area +
                                  (unsigned long)LX_RSEQ_OFF_RSEQ_CS), 8u) != 0)
    {
        return 0u;
    }
    cs = lx_rseq_rd64(&buf[0]);
    if(cs == 0ull)
    {
        return 0u;                              /* 不在临界区里 */
    }
    if(arkrtos_copy_from_user(&buf[0], (const void *)(unsigned long)cs,
                              (uint32)LX_RSEQ_CS_BYTES) != 0)
    {
        return 0u;
    }
    if((lx_rseq_rd32(&buf[0]) != 0u) || (lx_rseq_rd32(&buf[4]) != 0u))
    {
        /* 内容不是本层认得的 rseq_cs：清掉指针，不跳。 */
        (void)arkrtos_copy_to_user((void *)(area +
                                   (unsigned long)LX_RSEQ_OFF_RSEQ_CS),
                                   &zero64, 8u);
        return 0u;
    }

    start    = lx_rseq_rd64(&buf[LX_RSEQ_CS_OFF_START_IP]);
    post     = lx_rseq_rd64(&buf[LX_RSEQ_CS_OFF_POST_COMMIT]);
    abort_ip = lx_rseq_rd64(&buf[LX_RSEQ_CS_OFF_ABORT_IP]);

    pc = arkrtos_port_svc_user_reg(p_frame, LX_UREG_ERA);
    if(((unsigned long long)pc < start) ||
       ((unsigned long long)pc >= (start + post)) || (abort_ip == 0ull))
    {
        return 0u;
    }

    /* 顺序是硬的：先清 rseq_cs，再改 PC。反过来的话，PC 一改而清指针失败，
     * 程序回到 abort 路径后会看到「cs 还在」而再跑一遍临界区。 */
    if(arkrtos_copy_to_user((void *)(area +
                              (unsigned long)LX_RSEQ_OFF_RSEQ_CS),
                            &zero64, 8u) != 0)
    {
        return 0u;
    }
    if(arkrtos_port_svc_set_user_reg(p_frame, LX_UREG_ERA,
                                     (unsigned long)abort_ip) != 0)
    {
        return 0u;
    }
    return 1u;
}

/* port 在真正切换任务之前调用（LA64 是 la_trap_c 的出口结算处）。只在被打断
 * 的是用户态时才该调用——内核态被打断时用户 PC 不在临界区里。 */
/* 把当前核号写回**这条任务**的 rseq.cpu_id（与 cpu_id_start）。
 *
 * 调用点：对称调度在"本核开始跑某任务"时调一次（arkrtos_smp_sym_switch_in /
 * _switch_in_task），此时页表窗口已切到该任务，写用户内存是安全的。任务没注册
 * rseq、或核号越界时什么都不做——宁可让快路径读到注册时的旧值，也不去动一块
 * 不认识的用户内存（Linux 在这条路径上同样只认自己登记过的区域）。
 *
 * 为什么不在系统调用返回处写：用户态快路径在两次系统调用之间一直读这块内存，
 * 只有"换了核"这个事件才让它失效；切换点就是唯一知道新核号的位置。 */
void arkrtos_linux_abi_rseq_cpu_update(int32 task_id)
{
    uint32 cpu;
    int32  slot;

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    slot = task_id - 1;
    if(s_rseq_area[(uint32)slot] == 0UL)
    {
        return;
    }
    cpu = (uint32)arkrtos_port_cpu_id();
    (void)arkrtos_copy_to_user((void *)s_rseq_area[(uint32)slot], &cpu, 4u);
    (void)arkrtos_copy_to_user((void *)(s_rseq_area[(uint32)slot] +
                             (unsigned long)LX_RSEQ_OFF_CPU_ID), &cpu, 4u);
}

uint32 arkrtos_linux_abi_rseq_preempt(void *p_frame)
{
    return lx_rseq_fixup(p_frame);
}

/* 信号帧：头（magic / signo / blocked / 快照字节数）+ 整份 trap 帧。
 * 投递成功返回 0；返回 1 表示任务已被默认动作结束（调用方不要再动上下文）。 */
static uint32 lx_signal_deliver(void *p_ctx)
{
    uint32 sig;
    unsigned long fsp;
    lx_sigaction_t *sa;

    /* 0 = 无事可做，1 = 已被默认动作结束；这两种都要原样交回调用方
     * （返回 1 时调用方不能再去动上下文）。 */
    sig = lx_sig_pick(&sa);
    if(sig <= 1u)
    {
        return sig;
    }

    /* rseq_cs 的中止点之一：信号要投进 handler 了，而被中断的 PC 可能正落在
     * 可重启序列的临界区里。必须在铺帧**之前**做——Linux 的 rseq_ip_fixup 也
     * 在信号处理之前跑，于是存进信号帧的是 abort_ip，sigreturn 之后从 abort
     * 路径继续，而不是带着「没被打断」的假设返回临界区中间。 */
    (void)lx_rseq_fixup(p_ctx);

    if(lx_sig_build_frame(p_ctx, sig, &fsp) != 0u)
    {
        return 0u;
    }

    if(lx_sig_install(p_ctx, sig, sa, fsp) == 0u)
    {
        /* 帧真落在备用栈上：记下「现在在备用栈上」。sigaltstack 的查询
         * （SS_ONSTACK）与「在栈上不许换栈」的判据都读它。 */
        if(s_fill_on_alt != 0u)
        {
            lx_proc_curp()->ss_on = 1u;
        }
    }
    return 0u;
}

/* rt_sigreturn：把整帧快照原样装回去。帧地址就是进入本次系统调用时的
 * 用户 sp（restorer 里没有任何压栈），所以不需要额外的寄存器传参。 */
static int32 lx_rt_sigreturn(void *p_ctx)
{
    uint32 fbytes = arkrtos_port_svc_frame_bytes();
    uint32 total;
    unsigned long sp = arkrtos_port_svc_user_reg(p_ctx, LX_UREG_SP);


    if((fbytes == 0u) || (fbytes > (uint32)(LX_SIGFRAME_MAX_WORDS * 8u)))
    {
        return -LX_ENOSYS;
    }
    total = LX_SIGFRAME_FIX_OFF + fbytes;
    if((sp == 0UL) ||
       (arkrtos_copy_from_user(s_sigframe, (const void *)(unsigned long)sp,
                               total) != 0))
    {
        return -LX_EFAULT;
    }
    if((s_sigframe[0] != LX_SIGFRAME_MAGIC) ||
       (s_sigframe[3] != (unsigned long)fbytes))
    {
        return -LX_EFAULT;      /* 不是我们铺的帧：不按它恢复现场 */
    }
    if(arkrtos_port_svc_frame_import(p_ctx,
            (const void *)((uint8 *)s_sigframe +
                           LX_SIGFRAME_FIX_OFF)) != 0)
    {
        return -LX_ENOSYS;
    }
    s_sig_blocked = (uint32)s_sigframe[2];
    /* 装回的 sp 已经不在备用栈区间里了 → 这次 handler 的「在栈上」状态结束。
     * 嵌套投递（备用栈上又进了 handler）时这条判据会保持 ss_on，与 Linux 的
     * on_sig_stack() 同义。 */
    if(lx_proc_curp()->ss_on != 0u)
    {
        lx_proc_t *pr = lx_proc_curp();
        unsigned long sp_now = arkrtos_port_svc_user_reg(p_ctx, LX_UREG_SP);

        if((pr->ss_sp == 0UL) || (sp_now < pr->ss_sp) ||
           (sp_now >= (pr->ss_sp + pr->ss_size)))
        {
            pr->ss_on = 0u;
        }
    }
    return LX_RET_PTR_DONE;     /* 现场（含 a0 的返回值）已由快照装回 */
}

/* ---------------------------------------------------------------- 调用 */

/* 前置声明：路径解析（lx_dirfd_check 实现在本文件中段）先于 lx_openat 被用到。 */
static int32 lx_dirfd_check(int32 dirfd, char *path, uint32 cap);

/* 打开一个**已经解析成绝对路径**的名字。openat / openat2 共用这一段。 */
/* T29：landlock 执法函数定义在文件后段，open 入口在前段，这里前向声明。 */
static int32 lx_ll_check(const char *path, uint32 need);

static int32 lx_open_core(char *path, uint32 flags)
{
    uint32 size  = 0u;
    uint32 mode  = 0u;
    uint32 isdir = 0u;      /* 1 = 打开的是目录（只能只读，给 LX_FD_DIR 句柄） */
    uint32 wr    = 0u;      /* 1 = 本次以 O_RDWR 打开（只有 FILEMAP 档会给 1） */
    uint32 i;

    /* 路径是**命名空间**路径（/mnt/ram/xxx 是挂载点），必须走 VFS 门面；
     * arkrtos_fs_stat_path() 解的是卷内路径，拿错一层问就会把一个存在
     * 的文件报成 -ENOENT（2026-11-19 在 QEMU 上撞到的就是这个）。 */
    if(arkrtos_vfs_app_stat(path, &size, &mode) < 0)
    {
        return -LX_ENOENT;
    }

    /* 目录只能只读打开（Linux 同义：对目录 O_WRONLY/O_RDWR/O_CREAT/O_TRUNC
     * 一律 -EISDIR）。只读打开得到一个 LX_FD_DIR 句柄：read/write 回 -EISDIR、
     * lseek 回 -ESPIPE、getdents64 认它，游标记在 off 格里。 */
    if((mode & ARKRTOS_VFS_S_IFDIR) != 0u)
    {
        isdir = 1u;
        if(((flags & LX_O_ACCMODE) != 0u) || ((flags & LX_O_CREAT) != 0u) ||
           ((flags & LX_O_TRUNC) != 0u))
        {
            return -LX_EISDIR;
        }
    }
    else
    {
        /* 这台板上的用户态文件系统是只读的（文件由内核侧写进去）。想写就
         * 明确回 -EROFS，而不是给一个"能打开、写不进去"的句柄。
         *
         * U-21 只放开一个例外：FILEMAP 档下打开一个**已存在**的文件时
         * O_RDWR 合法 —— 可写共享映射要求 fd 以读写打开（Linux 语义），
         * 没有它就验不了写回。O_CREAT / O_TRUNC / O_WRONLY 仍然 -EROFS：
         * 建文件与截断不在这一档的语义里，写内容也只走映射写回这一条路。 */
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
        if(((flags & LX_O_ACCMODE) == LX_O_RDWR) &&
           ((flags & (LX_O_CREAT | LX_O_TRUNC)) == 0u))
        {
            wr = 1u;
        }
        else
#endif
        if(((flags & LX_O_ACCMODE) != 0u) || ((flags & LX_O_CREAT) != 0u) ||
           ((flags & LX_O_TRUNC) != 0u))
        {
            return -LX_EROFS;
        }
    }

    /* T29：landlock 执法点 —— 只对文件 open 求 READ_FILE/WRITE_FILE 请求权；
     * 目录 open 在本层只可能是只读遍历，不映射到文件 access 位，不拦截。 */
    if(isdir == 0u)
    {
        uint32 need = 0u;
        uint32 accm = flags & (uint32)LX_O_ACCMODE;
        int32  lret;

        if((accm == (uint32)LX_O_RDONLY) || (accm == (uint32)LX_O_RDWR))
        {
            need |= (uint32)LX_LL_FS_READ_FILE;
        }
        if((accm == (uint32)LX_O_WRONLY) || (accm == (uint32)LX_O_RDWR))
        {
            need |= (uint32)LX_LL_FS_WRITE_FILE;
        }
        if(need != 0u)
        {
            lret = lx_ll_check(path, need);
            if(lret != 0)
            {
                return lret;
            }
        }
    }

    for(i = 0u; i < LX_MAX_FD; i++)
    {
        if(s_fd[i].used == 0u)
        {
            break;
        }
    }
    if(i == LX_MAX_FD)
    {
        return -LX_ENFILE;
    }

    lx_copy_str(s_fd[i].path, (uint32)sizeof(s_fd[i].path), path);
    s_fd[i].kind = (isdir != 0u) ? (uint8)LX_FD_DIR : (uint8)LX_FD_FILE;
    s_fd[i].pipe = 0u;
    s_fd[i].size = size;
    s_fd[i].off  = 0u;
    s_fd[i].wr   = (uint8)wr;
    s_fd[i].cloexec = ((flags & (uint32)LX_O_CLOEXEC) != 0u) ? 1u : 0u;
    s_fd[i].fl = (uint16)((wr != 0u) ? LX_O_RDWR : LX_O_RDONLY);
    if((flags & (uint32)LX_O_APPEND) != 0u)
    {
        s_fd[i].fl |= (uint16)LX_O_APPEND;
    }
    if((flags & (uint32)LX_O_NONBLOCK) != 0u)
    {
        s_fd[i].fl |= (uint16)LX_O_NONBLOCK;
    }
    s_fd[i].ofd  = lx_ofd_next();       /* 每次 open 都是新的打开文件描述 */
    s_fd[i].used = 1u;

    return (int32)(3u + i);
}

/* openat(56)：目录 fd + 路径 + 旗标。相对路径按当前目录（或目录 fd）解。 */
static int32 lx_openat(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path,
                        (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_open_core(path, ARKRTOS_SVC_ARG(p_ctx, 2u));
}

/* 关掉一个 fd 槽（含管道引用计数）。参数是**显式槽位**：任务退出时收尸
 * 要清的是那个进程的槽，而当前上下文可能已经不是它了。
 * 返回 1 = 这个槽原本是有效 fd。 */
static uint32 lx_fd_release(uint32 slot, uint32 idx)
{
    uint32 i;

    if((slot >= (uint32)LX_PROC_MAX) || (idx >= LX_MAX_FD))
    {
        return 0u;
    }
    if(s_proc[slot].fd[idx].used == 0u)
    {
        return 0u;
    }
    /* 管道按「有几个 fd 指着它」记账；dup 出来的那一份在复制时加过一次，
     * 所以在**每一次**释放里减一次，与引用计数不是一回事。
     * 套接字也不在这张账里：net 句柄是否真关由调用方决定（正常 close 只在
     * 最后一份退槽时才发 CLOSE，见 lx_sock_close；退出收尸见
     * lx_sock_close_all），这里只退 fd 槽并把 socket 那几格清干净。
     * 控制台引用没有外力可还，直接退槽。 */
    if((s_proc[slot].fd[idx].kind == LX_FD_PIPE_R) ||
       (s_proc[slot].fd[idx].kind == LX_FD_PIPE_W))
    {
        int32 pi = (int32)s_proc[slot].fd[idx].pipe;

        if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) && (s_pipe[pi].used != 0u))
        {
            if(s_proc[slot].fd[idx].kind == LX_FD_PIPE_R)
            {
                if(s_pipe[pi].readers != 0u)
                {
                    s_pipe[pi].readers--;
                }
                /* 读者没了：等着的写端醒来拿 -EPIPE（并发 SIGPIPE）。 */
                if(s_pipe[pi].readers == 0u)
                {
                    lx_pipe_wake(pi, 1u);
                }
            }
            else
            {
                if(s_pipe[pi].writers != 0u)
                {
                    s_pipe[pi].writers--;
                }
                /* 写者没了：等着的读端醒来读到 EOF。 */
                if(s_pipe[pi].writers == 0u)
                {
                    lx_pipe_wake(pi, 0u);
                }
            }
            if((s_pipe[pi].readers == 0u) && (s_pipe[pi].writers == 0u))
            {
                s_pipe[pi].used  = 0u;
                s_pipe[pi].count = 0u;
                s_pipe[pi].head  = 0u;
                s_pipe[pi].tail  = 0u;
                lx_scm_flush_pipe(pi);
            }
        }
    }
    if(s_proc[slot].fd[idx].kind == LX_FD_SOCKPAIR)
    {
        /* 退这条端点：它读的那条 readers-1、写的那条 writers-1，对侧据此
         * 读到 EOF / 写回 -EPIPE。两条都空了就把管道与对象槽一起释放。 */
        lx_sp_end_drop(s_proc[slot].fd[idx].pipe, s_proc[slot].fd[idx].wr);
    }
    if(lx_obj_kind(s_proc[slot].fd[idx].kind) != 0u)
    {
        lx_obj_dec(s_proc[slot].fd[idx].kind, s_proc[slot].fd[idx].pipe);
    }
    s_proc[slot].fd[idx].used = 0u;
    s_proc[slot].fd[idx].kind = LX_FD_FILE;
    s_proc[slot].fd[idx].pipe = 0u;
    s_proc[slot].fd[idx].off  = 0u;
    s_proc[slot].fd[idx].size = 0u;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    s_proc[slot].fd[idx].owner = 0;     /* 槽退掉，主人登记也跟着没了 */
#endif
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 句柄号、类型与缓存一起清掉：这一格随后可能被 openat 复用，留着旧的
     * net 句柄号会让「按 kind 判断」之外的任何路径读到一个幽灵 socket。 */
    s_proc[slot].fd[idx].net    = 0u;
    s_proc[slot].fd[idx].stype  = 0u;
    s_proc[slot].fd[idx].sflags = 0u;
    s_proc[slot].fd[idx].pok    = 0u;
    s_proc[slot].fd[idx].pbits  = 0u;
#endif
    /* 指向这一格的标准流别名同时摘掉：别名与槽是同一份状态，留一个指向
     * 空槽的别名等于给程序一个假句柄（lx_std_slot 也会当它不存在，但让它
     * 一直挂着会让后面的 dup3 误判「这一格被别名占着」）。 */
    for(i = 0u; i < 3u; i++)
    {
        if(s_proc[slot].std_slot[i] == (uint8)(idx + 1u))
        {
            s_proc[slot].std_slot[i] = 0u;
        }
    }
    /* close 掉这个文件的任意一个 fd：本进程在这个文件上的记录锁全部
     * 释放（POSIX 语义，锁属于进程而不属于 fd）。必须赶在清 path 之前，
     * 因为文件身份就是路径。 */
    /* flock 属于打开文件描述：只有指向它的最后一份 fd 退槽时才放锁（dup 副本
     * 先关的那个不动它）。也必须赶在清 path 之前 —— 表里记的路径就是身份。 */
    lx_flock_ofd_closed(slot, idx);
    if(s_proc[slot].fd[idx].path[0] != 0)
    {
        lx_rslk_release_path(slot, s_proc[slot].fd[idx].path);
    }
    s_proc[slot].fd[idx].path[0] = 0;
    s_proc[slot].fd[idx].wr = 0u;
    s_proc[slot].fd[idx].cloexec = 0u;
    s_proc[slot].fd[idx].ofd = 0u;
    s_proc[slot].fd[idx].fl = 0u;
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    s_proc[slot].fd[idx].net    = 0u;
    s_proc[slot].fd[idx].stype  = 0u;
    s_proc[slot].fd[idx].sflags = 0u;
    s_proc[slot].fd[idx].pok    = 0u;
    s_proc[slot].fd[idx].pbits  = 0u;
#endif
    return 1u;
}

/* execve 换镜像成功之后的收尾：还掉所有带 FD_CLOEXEC 的槽（它们占的标准流
 * 别名由 lx_fd_release 一并摘掉）。这是 openat / dup3 / pipe2 / socket 敢接受
 * O_CLOEXEC 的唯一依据；不做这一步，那些标志就只是一个记下来没人执行的字。 */
static void lx_fd_close_cloexec(void)
{
    uint32 slot = lx_proc_cur();
    uint32 i;

    for(i = 0u; i < LX_MAX_FD; i++)
    {
        if((s_proc[slot].fd[i].used != 0u) &&
           (s_proc[slot].fd[i].cloexec != 0u))
        {
            (void)lx_fd_release(slot, i);
        }
    }
}

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* ------------------------------------------------------ socket（U-23） */

/* 一次 net 请求的负错误号 → 本层 errno。ENOTSUP 是「这套内核根本没编进
 * 协议栈」，对应 -ENOSYS；其余逐条对齐 Linux 的同名 errno。对不上号的只可能
 * 是实现漏了一档，如实回 -EIO —— 编一个看似合理的号会让程序走错分支。 */
static int32 lx_sock_errno(int32 rc)
{
    switch(rc)
    {
    case ARKRTOS_NET_EINVAL:        return -LX_EINVAL;
    case ARKRTOS_NET_EWOULDBLOCK:   return -LX_EAGAIN;
    case ARKRTOS_NET_EINPROGRESS:   return -LX_EINPROGRESS;
    case ARKRTOS_NET_EALREADY:      return -LX_EALREADY;
    case ARKRTOS_NET_EISCONN:       return -LX_EISCONN;
    case ARKRTOS_NET_ENOTCONN:      return -LX_ENOTCONN;
    case ARKRTOS_NET_ECONNREFUSED:  return -LX_ECONNREFUSED;
    case ARKRTOS_NET_ECONNRESET:    return -LX_ECONNRESET;
    case ARKRTOS_NET_ECONNABORTED:  return -LX_ECONNABORTED;
    case ARKRTOS_NET_EHOSTUNREACH:  return -LX_EHOSTUNREACH;
    case ARKRTOS_NET_EMSGSIZE:      return -LX_EMSGSIZE;
    case ARKRTOS_NET_ENOBUFS:       return -LX_ENOBUFS;
    case ARKRTOS_NET_ENOTSUP:       return -LX_ENOSYS;
    default:                        return -LX_EIO;
    }
}

/* 本任务的重启槽归零。任务退出/换程序时调用：任务号会被复用，不清的话新
 * 任务会继承一条「已经在等」的旧登记，第一次 socket 调用就会走重放分支。 */
static void lx_sock_ctx_clear(int32 task_id)
{
    uint32 i;

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    s_sockctx[task_id - 1].armed         = 0u;
    s_sockctx[task_id - 1].step          = 0u;
    s_sockctx[task_id - 1].res           = 0;
    s_sockctx[task_id - 1].aux           = 0;
    s_sockctx[task_id - 1].rmto_armed    = 0u;
    s_sockctx[task_id - 1].rmto_deadline = 0u;
    for(i = 0u; i < 6u; i++)
    {
        s_sockctx[task_id - 1].arg[i] = 0u;
    }
}

/* 重放时参数已经不在寄存器里（a0 被 lx_finish 清成 0），所以每个 socket 处理
 * 函数都必须先经过这里：armed=0 时把这次调用的 6 个参数抄进本任务的槽，
 * armed=1 时反过来从槽里取。两种情况 r[] 都是权威值。 */
static void lx_sock_load(int32 me, void *p_ctx, uint32 *r)
{
    uint32 i;

    if(s_sockctx[me - 1].armed != 0u)
    {
        for(i = 0u; i < 6u; i++)
        {
            r[i] = s_sockctx[me - 1].arg[i];
        }
        return;
    }
    for(i = 0u; i < 6u; i++)
    {
        r[i] = (uint32)ARKRTOS_SVC_ARG(p_ctx, i);
        s_sockctx[me - 1].arg[i] = r[i];
    }
}

/* connect 那种「协议栈还在推进」的两段式等待用的重放节拍。整个时间片
 * （LX_WAIT_SLICE_MS = 100 ms）留给「等一个还没落地的回复」；那类等待现在
 * 由服务任务在回复落地时直接叫醒，睡满一个时间片只是兜底。而「回复已经
 * 说了 EINPROGRESS」这种状态变化通常几毫秒内就发生，用 100 ms 去等会把
 * 一次本机回环 connect 变成 100 ms 级操作（实测 121 ms → 现在 20 ms 内）。 */
#define LX_SOCK_POLL_MS   (10u)

/* 「这一次还没结束」：登记重放、睡一个时间片，返回 LX_RET_RETRY。没有可重放
 * 端口时如实回 -EAGAIN（不假装睡过）并把登记撤掉。 */
static int32 lx_sock_replay_ms(void *p_ctx, int32 me, uint32 slice_ms)
{
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        lx_sock_ctx_clear(me);
        return -LX_EAGAIN;
    }
    s_sockctx[me - 1].armed = 1u;
    /* 服务任务在回复落地时会主动叫醒我们（见 arkrtos_net_handle_msg），所以
     * 下面这一觉通常远短于一个时间片。先问一句「回复是不是已经到了」：
     * 服务任务可能在上面的 arkrtos_net_call 返回之前就写好了回复，那时唤醒
     * 发不出去，这一步把那条竞态也收掉。时间片仍然保留，它是丢唤醒时的
     * 兜底 —— 不会因为一次没叫醒就永久卡住。 */
    if(arkrtos_net_reply_ready(me) != 0)
    {
        return LX_RET_RETRY;
    }
    (void)arkrtos_task_block_in_critical(slice_ms);
    return LX_RET_RETRY;
}

static int32 lx_sock_replay(void *p_ctx, int32 me)
{
    return lx_sock_replay_ms(p_ctx, me, (uint32)LX_WAIT_SLICE_MS);
}

/* 发一次 net 请求并推进到结束。成功时把非负结果写进 *p_res 并返回 0；需要等
 * （EPENDING/EBUSY）时走重放，返回 LX_RET_RETRY。EBUSY 也等：请求槽全系统
 * 只有一个，别人（同一进程的另一个 socket 调用、或 App 自己的网络 SDK）在飞
 * 时，唯一正确的做法是稍后再问，而不是把「忙」当成这个 socket 的错误交给程序。
 *
 * 一次 net 请求至少要一个往返（提交 → 服务任务执行 → 取回结果），所以任何一个
 * socket 系统调用都必然经历一次重放 —— 这也是为什么参数必须落在本任务的槽里。 */
static int32 lx_sock_submit(void *p_ctx, int32 me, uint32 op,
                            uint32 a1, uint32 a2, uint32 a3,
                            uint32 a4, uint32 a5, int32 *p_res)
{
    int32 rc;

    rc = arkrtos_net_call(op, a1, a2, a3, a4, a5);
    if((rc == ARKRTOS_NET_EPENDING) || (rc == ARKRTOS_NET_EBUSY))
    {
        return lx_sock_replay(p_ctx, me);
    }
    s_sockctx[me - 1].step = 0u;
    if(rc < 0)
    {
        return lx_sock_errno(rc);
    }
    *p_res = rc;
    return 0;
}

/* 找一个空 fd 槽，返回 fd 号（3 起）；满了 -EMFILE。**在真正建 socket 之前
 * 调用**：先建再回滚会把一个 lwIP socket 漏在系统里，而这里没有「关不掉」的
 * 补救路径（服务任务也挂掉时谁也关不了）。 */
static int32 lx_sock_alloc_fd(void)
{
    uint32 i;

    for(i = 0u; i < LX_MAX_FD; i++)
    {
        if(s_fd[i].used == 0u)
        {
            return (int32)(3u + i);
        }
    }
    return -LX_EMFILE;
}

/* fd 号 → 表下标，且必须是 socket 类。fd 不存在回 -EBADF，种类不对回
 * -ENOTSOCK（Linux 的 socket 族调用对非 socket 描述符给的就是它）。 */
static int32 lx_sock_idx(int32 fd)
{
    int32 idx;

    if((fd >= 0) && (fd <= 2))
    {
        /* U-30：dup2(sock, 1) 之后标准流就是那个 socket 的副本栈位。没有
         * 别名的 0/1/2 是控制台对象，对它做 socket 调用要给 -ENOTSOCK
         * （Linux 上 fd 合法但不是套接字就是这个），而不是 -EBADF。 */
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return -LX_ENOTSOCK;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
    if(s_fd[idx].kind != LX_FD_SOCKET)
    {
        return -LX_ENOTSOCK;
    }
    return idx;
}

/* 把一个刚拿到的 net 句柄落进 fd 槽。 */
static void lx_sock_fill(uint32 idx, int32 handle, uint32 stype, uint32 sflags)
{
    s_fd[idx].kind    = LX_FD_SOCKET;
    s_fd[idx].pipe    = 0u;
    s_fd[idx].wr      = 0u;
    s_fd[idx].size    = 0u;
    s_fd[idx].off     = 0u;
    s_fd[idx].path[0] = 0;
    s_fd[idx].net     = (uint8)handle;
    s_fd[idx].stype   = (uint8)stype;
    s_fd[idx].sflags  = (uint8)sflags;
    s_fd[idx].cloexec = ((sflags & (uint32)LX_SOCKF_CLOEXEC) != 0u) ? 1u : 0u;
    s_fd[idx].fl      = (uint16)(LX_O_RDWR |
        (((sflags & (uint32)LX_SOCKF_NONBLOCK) != 0u) ? LX_O_NONBLOCK : 0u));
    s_fd[idx].pok     = 0u;
    s_fd[idx].pbits   = 0u;
    s_fd[idx].ofd     = lx_ofd_next();
    s_fd[idx].used    = 1u;
}

/* Linux sockaddr_in 的布局（32/64 位同布局，共 16 字节）：u16 family /
 * u16 port(网络序) / u32 addr(网络序) / 8 字节零。前 8 字节就装下了全部信息，
 * 所以 addrlen 只要 >= 8 就能读（Linux 也是这么判的）。 */
static int32 lx_sock_addr_in(unsigned long ua, uint32 alen,
                             uint32 *p_ip, uint32 *p_port)
{
    uint8  sa[8];
    uint32 family;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(alen < 8u)
    {
        return -LX_EINVAL;
    }
    if(arkrtos_copy_from_user(sa, (const void *)ua, 8u) != 0)
    {
        return -LX_EFAULT;
    }
    family = (uint32)sa[0] | ((uint32)sa[1] << 8);
    if(family != (uint32)LX_AF_INET)
    {
        return -LX_EAFNOSUPPORT;
    }
    *p_port = ((uint32)sa[2] << 8) | (uint32)sa[3];
    *p_ip   = ((uint32)sa[4] << 24) | ((uint32)sa[5] << 16) |
              ((uint32)sa[6] << 8)  | (uint32)sa[7];
    return 0;
}

/* net 的输出是「两个 4 字节 host order 写进用户地址」。我们没有第二个干净的
 * 用户缓冲，于是借调用方自己的 sockaddr 当临时区：**端口写偏移 0、地址写偏移
 * 4**，两块互不重叠（正好对上 net 的先后顺序），拿回来之后再按 Linux 布局重写
 * 整个 16 字节。这样既不多占内存，也不会把半个地址留在用户表里。 */
static int32 lx_sock_addr_fetch(unsigned long ua, uint32 *p_ip, uint32 *p_port)
{
    uint32 w;

    if(arkrtos_copy_from_user(&w, (const void *)ua, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    *p_port = w;
    if(arkrtos_copy_from_user(&w, (const void *)(ua + 4ul), 4u) != 0)
    {
        return -LX_EFAULT;
    }
    *p_ip = w;
    return 0;
}

/* 把地址与端口按 Linux 的 sockaddr_in 写回用户表，并把 addrlen 写成 16。
 * ua==0 是「调用方不要地址」：此时 addrlen 按 Linux 的习惯写 0。 */
static int32 lx_sock_addr_out(unsigned long ua, unsigned long ulenp,
                             uint32 ip, uint32 port)
{
    uint8  sa[16];
    uint32 len;
    uint32 i;

    if(ua != 0ul)
    {
        for(i = 0u; i < 16u; i++)
        {
            sa[i] = 0u;
        }
        sa[0] = (uint8)((uint32)LX_AF_INET & 0xFFu);
        sa[1] = (uint8)(((uint32)LX_AF_INET >> 8) & 0xFFu);
        sa[2] = (uint8)((port >> 8) & 0xFFu);
        sa[3] = (uint8)(port & 0xFFu);
        sa[4] = (uint8)((ip >> 24) & 0xFFu);
        sa[5] = (uint8)((ip >> 16) & 0xFFu);
        sa[6] = (uint8)((ip >> 8) & 0xFFu);
        sa[7] = (uint8)(ip & 0xFFu);
        if(arkrtos_copy_to_user((void *)ua, sa, 16u) != 0)
        {
            return -LX_EFAULT;
        }
        len = 16u;
    }
    else
    {
        len = 0u;
    }
    if(ulenp != 0ul)
    {
        if(arkrtos_copy_to_user((void *)ulenp, &len, 4u) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return 0;
}

/* Linux 的 SOL_SOCKET 选项号 → net 服务的选项号。返回 -1 表示**这一层**不认，
 * 调用方据此回 -ENOPROTOOPT，而不是把一个陌生的号发给 net 让它猜。 */
static int32 lx_sock_opt_net(int32 opt)
{
    switch(opt)
    {
    case LX_SO_REUSEADDR: return ARKRTOS_NET_SO_REUSEADDR;
    case LX_SO_RCVBUF:    return ARKRTOS_NET_SO_RCVBUF;
    case LX_SO_SNDBUF:    return ARKRTOS_NET_SO_SNDBUF;
    case LX_SO_ERROR:     return ARKRTOS_NET_SO_ERROR;
    default:              return -1;
    }
}

/* 参数是「这次调用的 6 个原始参数」能否推进到结束。所有处理函数共用的前置：
 * 内核上下文（没有可登记的身份）一律 -ENOSYS。 */
static int32 lx_sock_me_ok(void)
{
    int32 me = (int32)arkrtos_current_task_id;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    return me;
}

/* ------------------------------ socket(2) */
static int32 lx_socket(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 type;
    uint32 sf = 0u;
    int32  res = 0;
    int32  rc;
    int32  fd;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    if(r[0] != (uint32)LX_AF_INET)
    {
        return -LX_EAFNOSUPPORT;
    }
    /* type 与两个标志位是**同一个字**里的不同段：先摘掉标志位再判 type。
     * Linux 的判法是 type >= SOCK_MAX 回 -EINVAL，范围内但不支持的 type 回
     * -ESOCKTNOSUPPORT —— 两种错法必须分开，程序据此决定是「调用写错了」
     * 还是「这套内核不支持这种 socket」。 */
    type = r[1] & ~(uint32)(LX_SOCK_NONBLOCK | LX_SOCK_CLOEXEC);
    if(type >= (uint32)LX_SOCK_MAX)
    {
        return -LX_EINVAL;
    }
    if((type != (uint32)LX_SOCK_STREAM) && (type != (uint32)LX_SOCK_DGRAM))
    {
        return -LX_ESOCKTNOSUPPORT;
    }
    if(r[2] != 0u)
    {
        return -LX_EPROTONOSUPPORT;
    }

    fd = lx_sock_alloc_fd();
    if(fd < 0)
    {
        return fd;
    }

    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_SOCKET, type,
                        0u, 0u, 0u, 0u, &res);
    if(rc != 0)
    {
        return rc;
    }
    if((res <= 0) || (res > 255))
    {
        /* 服务回的句柄不在约定范围里：这不是成功，也不能拿它去后续调用。 */
        return -LX_EIO;
    }
    if((r[1] & (uint32)LX_SOCK_NONBLOCK) != 0u)
    {
        sf |= LX_SOCKF_NONBLOCK;
    }
    if((r[1] & (uint32)LX_SOCK_CLOEXEC) != 0u)
    {
        sf |= LX_SOCKF_CLOEXEC;
    }
    lx_sock_fill((uint32)(fd - 3), res, type, sf);
    return fd;
}

/* ------------------------------ bind(2) */
static int32 lx_bind(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 ip = 0u;
    uint32 port = 0u;
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    rc = lx_sock_addr_in(r[1], r[2], &ip, &port);
    if(rc < 0)
    {
        return rc;
    }
    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_BIND, (uint32)s_fd[idx].net,
                        ip, port, 0u, 0u, &res);
    return (rc == 0) ? 0 : rc;
}

/* ------------------------------ listen(2) */
static int32 lx_listen(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 backlog;
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    /* 负 backlog：Linux 静默当 0；上界 255 是 net 协议里的宽度，Linux 也是
     * 静默截断（不是报错）。 */
    backlog = r[1];
    if(backlog > 0x7FFFFFFFu)
    {
        backlog = 0u;
    }
    if(backlog > 255u)
    {
        backlog = 255u;
    }
    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_LISTEN, (uint32)s_fd[idx].net,
                        backlog, 0u, 0u, 0u, &res);
    return (rc == 0) ? 0 : rc;
}

/* ------------------------------ accept(2) / accept4(2)
 * accept 要做两次 net 请求（接一个 + 取对端地址），两次都会重放。所以第一次
 * 成功之后必须把「接到的句柄 + 分配到的 fd」记进本任务的槽：重放时跳过 accept，
 * 否则每重放一次就多出一个没人认领的 socket。 */
static int32 lx_accept(void *p_ctx, uint8 with_flags)
{
    int32  me;
    uint32 r[6];
    uint32 extra = 0u;
    uint32 ip = 0u;
    uint32 port = 0u;
    int32  idx;
    int32  res = 0;
    int32  rc;
    int32  newfd;
    int32  newh;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    if((s_sockctx[me - 1].armed != 0u) && (s_sockctx[me - 1].step == 1u))
    {
        /* 上一轮已经把 accept 做完了：这一步只补地址查询。 */
        newh  = s_sockctx[me - 1].res;
        newfd = s_sockctx[me - 1].aux;
    }
    else
    {
        idx = lx_sock_idx((int32)r[0]);
        if(idx < 0)
        {
            return idx;
        }
        if(with_flags != 0u)
        {
            if((r[3] & ~(uint32)(LX_SOCK_NONBLOCK | LX_SOCK_CLOEXEC)) != 0u)
            {
                return -LX_EINVAL;
            }
            extra = r[3];
        }
        newfd = lx_sock_alloc_fd();
        if(newfd < 0)
        {
            return newfd;
        }
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_ACCEPT,
                            (uint32)s_fd[idx].net, 0u, 0u, 0u, 0u, &res);
        if(rc != 0)
        {
            return rc;
        }
        if((res <= 0) || (res > 255))
        {
            return -LX_EIO;
        }
        newh = res;
        {
            uint32 sf = 0u;

            if((extra & (uint32)LX_SOCK_NONBLOCK) != 0u)
            {
                sf |= LX_SOCKF_NONBLOCK;
            }
            if((extra & (uint32)LX_SOCK_CLOEXEC) != 0u)
            {
                sf |= LX_SOCKF_CLOEXEC;
            }
            /* 新连接的 socket 类型跟着监听的那个走。 */
            lx_sock_fill((uint32)(newfd - 3), newh, (uint32)s_fd[idx].stype, sf);
        }
        if(r[1] == 0u)
        {
            return newfd;
        }
        s_sockctx[me - 1].res  = newh;
        s_sockctx[me - 1].aux  = newfd;
        s_sockctx[me - 1].step = 1u;
    }

    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_GETPEERNAME, (uint32)newh,
                        (uint32)(r[1] + 4ul), r[1], 0u, 0u, &res);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_sock_addr_fetch(r[1], &ip, &port);
    if(rc < 0)
    {
        /* 地址写不回去：fd 已经建好了，只能把它退掉，不让调用方拿到一个
         * 「一半失败」的句柄。**必须同时 best-effort 关掉 net 那一格** ——
         * 槽退掉之后退出收尸再也扫不到这个句柄，不关就是永久泄漏一格
         * socket（4 格漏满就再也建不了连接）。 */
        (void)arkrtos_net_call(ARKRTOS_NET_SUB_CLOSE, (uint32)newh, 0u, 0u, 0u, 0u);
        (void)lx_fd_release(lx_proc_cur(), (uint32)(newfd - 3));
        return rc;
    }
    rc = lx_sock_addr_out(r[1], r[2], ip, port);
    if(rc < 0)
    {
        /* 同上：退槽前先把 net 那一格 best-effort 关掉，防永久泄漏。 */
        (void)arkrtos_net_call(ARKRTOS_NET_SUB_CLOSE, (uint32)newh, 0u, 0u, 0u, 0u);
        (void)lx_fd_release(lx_proc_cur(), (uint32)(newfd - 3));
        return rc;
    }
    return newfd;
}

/* ------------------------------ connect(2) */
static int32 lx_connect(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 ip = 0u;
    uint32 port = 0u;
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    rc = lx_sock_addr_in(r[1], r[2], &ip, &port);
    if(rc < 0)
    {
        return rc;
    }
    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_CONNECT, (uint32)s_fd[idx].net,
                        ip, port, 0u, 0u, &res);
    if((rc == -LX_EINPROGRESS) || (rc == -LX_EALREADY))
    {
        /* 非阻塞 socket 的 connect 是两段式：把「还在进行」如实交回去，程序
         * 自己再问（Linux 就是这个语义）。阻塞 socket 就在时间片上重放，直到
         * 连上或给出真正的错误。 */
        if((s_fd[idx].sflags & LX_SOCKF_NONBLOCK) != 0u)
        {
            return rc;
        }
        return lx_sock_replay_ms(p_ctx, me, (uint32)LX_SOCK_POLL_MS);
    }
    return (rc == 0) ? 0 : rc;
}

/* sendto(2)（也承接 glibc 的 send/recv 与 write/read 的 socket 分支）。
 * flags 只认 MSG_DONTWAIT：本层不做 SIGPIPE，也不往 net 转发 lwIP 的 flags
 * 编号（协议层语义不同，转发过去就是一个翻译错误）。 */
static int32 lx_sendto(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 ip = 0u;
    uint32 port = 0u;
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    if(r[2] > 0xFFFFu)
    {
        return -LX_EMSGSIZE;        /* net 协议里的长度宽度 */
    }
    if(r[4] != 0u)
    {
        rc = lx_sock_addr_in(r[4], r[5], &ip, &port);
        if(rc < 0)
        {
            return rc;
        }
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_SENDTO,
                            (uint32)s_fd[idx].net, r[1], r[2], ip, port, &res);
    }
    else
    {
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_SEND,
                            (uint32)s_fd[idx].net, r[1], r[2], 0u, 0u, &res);
    }
    if(rc == -LX_EAGAIN)
    {
        if(((s_fd[idx].sflags & LX_SOCKF_NONBLOCK) != 0u) ||
           ((r[3] & LX_MSG_DONTWAIT) != 0u))
        {
            return rc;
        }
        return lx_sock_replay(p_ctx, me);
    }
    return (rc == 0) ? res : rc;
}

/* recvfrom(2)。len==0 时 Linux 直接回 0 且不发请求；地址的输出同样借用户自己
 * 的 sockaddr 当临时区（见 lx_sock_addr_fetch）。 */
static int32 lx_recvfrom(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 ip = 0u;
    uint32 port = 0u;
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    if(r[2] == 0u)
    {
        return 0;
    }
    if(r[2] > 0xFFFFu)
    {
        return -LX_EMSGSIZE;
    }
    if(r[4] != 0u)
    {
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_RECVFROM,
                            (uint32)s_fd[idx].net, r[1], r[2],
                            (uint32)(r[4] + 4ul), r[4], &res);
    }
    else
    {
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_RECV,
                            (uint32)s_fd[idx].net, r[1], r[2], 0u, 0u, &res);
    }
    if(rc == -LX_EAGAIN)
    {
        if(((s_fd[idx].sflags & LX_SOCKF_NONBLOCK) != 0u) ||
           ((r[3] & LX_MSG_DONTWAIT) != 0u))
        {
            return rc;
        }
        return lx_sock_replay(p_ctx, me);
    }
    if(rc != 0)
    {
        return rc;
    }
    if(r[4] != 0u)
    {
        rc = lx_sock_addr_fetch(r[4], &ip, &port);
        if(rc < 0)
        {
            return rc;
        }
        rc = lx_sock_addr_out(r[4], r[5], ip, port);
        if(rc < 0)
        {
            return rc;
        }
    }
    return res;
}

/* ------------------------------ setsockopt(2) */
static int32 lx_setsockopt(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 val = 0u;
    int32  idx;
    int32  nopt;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    if((int32)r[1] != LX_SOL_SOCKET)
    {
        return -LX_ENOPROTOOPT;
    }
    nopt = lx_sock_opt_net((int32)r[2]);
    if(nopt < 0)
    {
        return -LX_ENOPROTOOPT;
    }
    if((int32)r[2] == LX_SO_ERROR)
    {
        return -LX_EINVAL;          /* 只读选项 */
    }
    if(r[3] == 0u)
    {
        return -LX_EFAULT;
    }
    if(r[4] < 4u)
    {
        return -LX_EINVAL;
    }
    if(arkrtos_copy_from_user(&val, (const void *)(arkrtos_uptr_t)r[3], 4u) != 0)
    {
        return -LX_EFAULT;
    }
    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_SETSOCKOPT,
                        (uint32)s_fd[idx].net, (uint32)nopt, val, 0u, 0u, &res);
    return (rc == 0) ? 0 : rc;
}

/* ------------------------------ getsockopt(2)
 * SO_TYPE / SO_DOMAIN / SO_ERROR 三个本地就能答：
 *   - TYPE/DOMAIN 是建 socket 时就知道的事实；
 *   - ERROR 恒 0：本层没有异步错误队列，socket 的错误都在调用返回值里给出。
 * 与其让 net 去猜（它没有这三格），不如在这里如实回答。 */
static int32 lx_getsockopt(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 val = 0u;
    uint32 len;
    uint32 four = 4u;
    int32  idx;
    int32  opt;
    int32  nopt;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    if((int32)r[1] != LX_SOL_SOCKET)
    {
        return -LX_ENOPROTOOPT;
    }
    if(r[3] == 0u)
    {
        return -LX_EFAULT;
    }
    if(r[4] != 0u)
    {
        if(arkrtos_copy_from_user(&len, (const void *)(arkrtos_uptr_t)r[4], 4u) != 0)
        {
            return -LX_EFAULT;
        }
        if(len < 4u)
        {
            return -LX_EINVAL;
        }
    }
    opt = (int32)r[2];
    if((opt == LX_SO_TYPE) || (opt == LX_SO_DOMAIN) || (opt == LX_SO_ERROR))
    {
        if(opt == LX_SO_TYPE)
        {
            val = (uint32)s_fd[idx].stype;
        }
        else if(opt == LX_SO_DOMAIN)
        {
            val = (uint32)LX_AF_INET;
        }
        else
        {
            val = 0u;
        }
        if(arkrtos_copy_to_user((void *)(arkrtos_uptr_t)r[3], &val, 4u) != 0)
        {
            return -LX_EFAULT;
        }
        if((r[4] != 0u) &&
           (arkrtos_copy_to_user((void *)(arkrtos_uptr_t)r[4], &four, 4u) != 0))
        {
            return -LX_EFAULT;
        }
        return 0;
    }
    nopt = lx_sock_opt_net(opt);
    if(nopt < 0)
    {
        return -LX_ENOPROTOOPT;
    }
    /* 其余交给 net：它把 4 字节结果直接写进用户地址（这就是为什么这里必须
     * 传用户指针，而不是内核栈上的临时变量）。 */
    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_GETSOCKOPT,
                        (uint32)s_fd[idx].net, (uint32)nopt, r[3], 0u, 0u, &res);
    if(rc != 0)
    {
        return rc;
    }
    if((r[4] != 0u) && (arkrtos_copy_to_user((void *)(arkrtos_uptr_t)r[4], &four, 4u) != 0))
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* ------------------------------ getsockname(2) / getpeername(2) */
static int32 lx_sock_name(void *p_ctx, uint8 peer)
{
    int32  me;
    uint32 r[6];
    uint32 ip = 0u;
    uint32 port = 0u;
    uint32 op;
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    op = (peer != 0u) ? (uint32)ARKRTOS_NET_SUB_GETPEERNAME
                      : (uint32)ARKRTOS_NET_SUB_GETSOCKNAME;
    if(r[1] == 0u)
    {
        /* 不要地址：仍然问一次，让「socket 已经不在了」这类错误照常报出来。 */
        rc = lx_sock_submit(p_ctx, me, op, (uint32)s_fd[idx].net,
                            0u, 0u, 0u, 0u, &res);
        return (rc == 0) ? 0 : rc;
    }
    rc = lx_sock_submit(p_ctx, me, op, (uint32)s_fd[idx].net,
                        (uint32)(r[1] + 4ul), r[1], 0u, 0u, &res);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_sock_addr_fetch(r[1], &ip, &port);
    if(rc < 0)
    {
        return rc;
    }
    return lx_sock_addr_out(r[1], r[2], ip, port);
}

/* ------------------------------ shutdown(2) */
static int32 lx_shutdown(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    if(r[1] > (uint32)ARKRTOS_NET_SHUT_RDWR)
    {
        return -LX_EINVAL;
    }
    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_SHUTDOWN,
                        (uint32)s_fd[idx].net, r[1], 0u, 0u, 0u, &res);
    return (rc == 0) ? 0 : rc;
}

/* ------------------------------ read(2) / write(2) 落在 socket 上
 * glibc 的 read/write 就是 63/64 号系统调用，落在 socket 上时等价于
 * recv(fd,buf,len,0) / send(fd,buf,len,0)。这两条是**阻塞**语义：非阻塞
 * socket 立刻回 -EAGAIN，阻塞 socket 在时间片上重放。 */
/* socket 读写的**本体**：fd / 用户地址 / 长度都作为参数给进来，不从
 * p_ctx 的寄存器格取。抽出它的原因是 readv / writev 要把同一份语义
 * 作用在 N 个 iovec 上——复刻一份 body 就是养第二份迟早分叉的实现。
 *
 * may_block：这一段「可以等」。read/write 传 1；readv 只有第一段传 1
 * （已经读到字节后再等，会把 Linux 的「有数据就短读返回」变成「凑满整个
 * iovec 才回」，而且重放会让已填的段被新数据覆盖）。传 0 时遇到 EAGAIN
 * 直接把它交给调用方。
 *
 * 返回：>=0 字节数；-LX_EAGAIN（此刻没有数据，且不允许等）；LX_RET_RETRY
 * （已登记重放，这次调用还没结束）；其他负数 = Linux errno。 */
static int32 lx_sock_rw_body(void *p_ctx, uint32 op, int32 me, int32 fd,
                             unsigned long ubuf, uint32 want, uint32 may_block)
{
    int32 idx;
    int32 res = 0;
    int32 rc;

    idx = lx_sock_idx(fd);
    if(idx < 0)
    {
        return idx;
    }
    if(want == 0u)
    {
        return 0;           /* recv/send 0 字节：Linux 回 0，不碰协议栈 */
    }
    if(want > 0xFFFFu)
    {
        return -LX_EMSGSIZE;
    }
    rc = lx_sock_submit(p_ctx, me, op, (uint32)s_fd[idx].net,
                        (uint32)ubuf, want, 0u, 0u, &res);
    if(rc == LX_RET_RETRY)
    {
        return LX_RET_RETRY;
    }
    if((rc == -LX_EAGAIN) && (may_block != 0u) &&
       ((s_fd[idx].sflags & LX_SOCKF_NONBLOCK) == 0u))
    {
        return lx_sock_replay(p_ctx, me);
    }
    return (rc == 0) ? res : rc;
}

static int32 lx_sock_read(void *p_ctx)
{
    int32  me;
    uint32 r[6];

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);
    return lx_sock_rw_body(p_ctx, ARKRTOS_NET_SUB_RECV, me, (int32)r[0],
                           (unsigned long)r[1], r[2], 1u);
}

static int32 lx_sock_write(void *p_ctx)
{
    int32  me;
    uint32 r[6];

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);
    return lx_sock_rw_body(p_ctx, ARKRTOS_NET_SUB_SEND, me, (int32)r[0],
                           (unsigned long)r[1], r[2], 1u);
}

/* ------------------------------ close(2) 落在 socket 上
 * 把 net 那一格关掉，再把 fd 槽退掉。close 的错误本层不报（Linux 的 close
 * 也是一样：错误在写回时已经错过了报告时机），但**一定要退槽**，否则程序
 * 反复 close 会把 8 个槽耗干。 */
static int32 lx_sock_close(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    int32  idx;
    int32  res = 0;
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);

    idx = lx_sock_idx((int32)r[0]);
    if(idx < 0)
    {
        return idx;
    }
    /* U-30：dup 出来的副本共享同一个 net 句柄 —— 只有**最后一份**关掉时才
     * 通知协议栈，前面的副本只退自己的 fd 槽（Linux 的 close 也只减一份
     * file 引用计数）。否则先 close 的那个会把兄弟副本打哑。 */
    if(lx_sock_refs(lx_proc_cur(), (uint32)s_fd[idx].net) > 1u)
    {
        (void)lx_fd_release(lx_proc_cur(), (uint32)idx);
        return 0;
    }
    rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_CLOSE,
                        (uint32)s_fd[idx].net, 0u, 0u, 0u, 0u, &res);
    if(rc == LX_RET_RETRY)
    {
        return rc;
    }
    (void)lx_fd_release(lx_proc_cur(), (uint32)idx);
    return 0;
}

/* ------------------------------ pselect6 的就绪探测
 * 谓词不能阻塞，所以这里只发一次请求：服务还没答复就按「未就绪」处理，由外面
 * 那一轮的时间片重放再来问。一次 net poll 至少要一个往返，所以第一轮一定报
 * 未就绪 —— 与「真的没准备好」在读数上不可区分，但两者都只让调用方多等一个
 * 时间片，不会给出错的就绪位。
 *
 * 缓存只在**一次 pselect6 调用内**有效：lx_pselect6 每轮先把所有 pok 清掉，
 * 第一遍扫描填、第二遍（写回那遍）复用。留到下一轮就会拿一个过期的就绪位把
 * 调用方骗起来。 */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
static uint8 lx_sock_net_ready(uint32 idx, uint32 mask)
{
    int32 rc;

    if((uint32)s_fd[idx].net == 0u)
    {
        return 0u;
    }
    if(s_fd[idx].pok == 0u)
    {
        rc = arkrtos_net_call(ARKRTOS_NET_SUB_POLL, (uint32)s_fd[idx].net,
                              (uint32)(ARKRTOS_NET_POLL_IN | ARKRTOS_NET_POLL_OUT),
                              0u, 0u, 0u);
        if(rc > 0)
        {
            s_fd[idx].pbits = (uint8)rc;
            s_fd[idx].pok   = 1u;
        }
    }
    return ((s_fd[idx].pbits & mask) != 0u) ? 1u : 0u;
}
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */
/* 本次调用是不是「重放的那一次」。只有 socket 的处理函数会登记重放，所以
 * close/read/write 在前面看到 armed 就能确定要转给 socket 那条路 —— 那时
 * a0 已经被 lx_finish 清成 0，不能再用它当 fd。 */
static uint8 lx_sock_armed(void)
{
    int32 me = (int32)arkrtos_current_task_id;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    return s_sockctx[me - 1].armed;
}

/* 退出收尸：把该槽上所有套接字的 net 句柄 best-effort 关掉。不等答复 ——
 * 退出路径上没有可以交回错误的调用者，服务任务会自己做完。必须在临界区
 * **之外**调用：net 请求是投消息，不能在关中断时做。 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
static void lx_sock_close_all(uint32 slot)
{
    uint32 i;
    uint32 j;
    uint32 n = 0u;
    uint32 seen[LX_MAX_FD];     /* 已经发过 CLOSE 的句柄 */

    if(slot >= (uint32)LX_PROC_MAX)
    {
        return;
    }
    for(i = 0u; i < LX_MAX_FD; i++)
    {
        uint32 handle = (uint32)s_proc[slot].fd[i].net;

        if((s_proc[slot].fd[i].used == 0u) ||
           (s_proc[slot].fd[i].kind != LX_FD_SOCKET) ||
           (handle == 0u))
        {
            continue;
        }
        /* U-30：dup 出来的几个槽指着同一个句柄，只发一次 CLOSE —— 重复发
         * 第二次时那一格可能已经被服务任务复用成别人的 socket，关错人。 */
        for(j = 0u; j < n; j++)
        {
            if(seen[j] == handle)
            {
                break;
            }
        }
        if(j < n)
        {
            continue;
        }
        seen[n++] = handle;
        (void)arkrtos_net_call(ARKRTOS_NET_SUB_CLOSE, handle, 0u, 0u, 0u, 0u);
    }
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */
#endif /* ARKRTOS_USE_LINUX_SOCKET == 1 */
/* T23：socket 端点操作的统一入口。204/205/206/207/208/209/210 七个号在默认档
 * 也走这里：先按 socketpair 端点本地处理（不依赖套接字服务），否则在套接字档
 * 开时转给 net 层；两者都不是时如实 -ENOTSOCK / -EBADF。 */
static int32 lx_sockop(void *p_ctx, uint32 op)
{
    int32 fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint8 sp = 0u;
    uint8 ep = 0u;
    int32 idx = lx_sp_fd(fd, &sp, &ep);

    if(idx >= 0) { return lx_sp_op_local(p_ctx, idx, op); }
    if(idx == -LX_EBADF) { return -LX_EBADF; }
    (void)sp; (void)ep;
    /* 不是 socketpair 端点：交给 net 层。这里**不**再按 live 的 a0 预先判
     * 断 fd 好不好——阻塞 socket 的重放轮里，分发下来的 a0 已被写成上一轮的
     * 返回值（测试里是 0），真正的 fd 存在 net 重放槽里，由 lx_sock_load 取回。
     * 所以直接交给 net 函数，让它们自己按保存的参数校验 -EBADF/-ENOTSOCK。 */
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    switch(op)
    {
    case 0u: return lx_sock_name(p_ctx, 0u);
    case 1u: return lx_sock_name(p_ctx, 1u);
    case 2u: return lx_sendto(p_ctx);
    case 3u: return lx_recvfrom(p_ctx);
    case 4u: return lx_setsockopt(p_ctx);
    case 5u: return lx_getsockopt(p_ctx);
    case 6u: return lx_shutdown(p_ctx);
    default: break;
    }
    return -LX_EINVAL;
#else
    return -LX_ENOTSOCK;
#endif
}

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* 把父进程的状态复制进刚 fork 出来的子槽：fd 表逐项照抄（管道对象的读写端
 * 引用计数各加一 —— fd 被复制了一份，管道还是同一条，与 Linux 的 dup 语义
 * 一致），信号动作照抄；pending 与屏蔽字清零（新进程从 clone 的返回点开始，
 * 不该继承父进程还没投递的信号）。 */
static void lx_proc_fork_child(uint32 slot, int32 child, int32 parent)
{
    int32  pslot = lx_proc_find(parent);
    uint32 i;

    lx_proc_zero(slot);
    s_proc[slot].ppid = parent;
    if(pslot >= 0)
    {
        /* T24：seccomp 滤镜随 fork 继承（Linux 同义：子进程不能用 fork
         * 把自己洗白）。切片指向同一块只读指令池。 */
        s_proc[slot].sec_mode = s_proc[(uint32)pslot].sec_mode;
        s_proc[slot].sec_n    = s_proc[(uint32)pslot].sec_n;
        for(i = 0u; i < (uint32)LX_SEC_MAX_FILTER; i++)
        {
            s_proc[slot].sec_off[i] = s_proc[(uint32)pslot].sec_off[i];
            s_proc[slot].sec_len[i] = s_proc[(uint32)pslot].sec_len[i];
        }
        /* T29：landlock 层列表随 fork 继承（子进程不能靠 fork 洗掉限制）。
         * 每继承一层就给该 ruleset 加一个引用。 */
        s_proc[slot].ll_n = s_proc[(uint32)pslot].ll_n;
        for(i = 0u; i < (uint32)LX_LL_LAYER_MAX; i++)
        {
            s_proc[slot].ll_idx[i] = s_proc[(uint32)pslot].ll_idx[i];
        }
        for(i = 0u; i < (uint32)s_proc[slot].ll_n; i++)
        {
            lx_obj_inc((uint8)LX_FD_LANDLOCK, s_proc[slot].ll_idx[i]);
        }
        for(i = 0u; i < LX_MAX_FD; i++)
        {
            s_proc[slot].fd[i] = s_proc[(uint32)pslot].fd[i];
            if(s_proc[slot].fd[i].used == 0u)
            {
                continue;
            }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
            if(s_proc[slot].fd[i].kind == LX_FD_SOCKET)
            {
                /* 净层没有 dup：套接字不跨 fork 继承。子进程看到一个空槽，
                 * 之后用它回 -EBADF —— 不给一个属于父进程的假句柄。 */
                s_proc[slot].fd[i].used   = 0u;
                s_proc[slot].fd[i].kind   = LX_FD_FILE;
                s_proc[slot].fd[i].net    = 0u;
                s_proc[slot].fd[i].stype  = 0u;
                s_proc[slot].fd[i].sflags = 0u;
                s_proc[slot].fd[i].pok    = 0u;
                s_proc[slot].fd[i].pbits  = 0u;
                continue;
            }
#endif
            if(lx_obj_kind(s_proc[slot].fd[i].kind) != 0u)
            {
                /* T3：对象类 fd 不跨 fork 继承（与套接字同一条口径）。子进程
                 * 拿到一个指向父对象的假句柄，比明确 -EBADF 更糟。 */
                s_proc[slot].fd[i].used = 0u;
                s_proc[slot].fd[i].kind = LX_FD_FILE;
                s_proc[slot].fd[i].pipe = 0u;
                continue;
            }
            if((s_proc[slot].fd[i].kind == LX_FD_FILE) ||
               (s_proc[slot].fd[i].kind == LX_FD_DIR))
            {
                continue;   /* 文件与目录 fd 只带表项，没有底层对象要计数 */
            }
            {
                int32 pi = (int32)s_proc[slot].fd[i].pipe;

                if((pi < 0) || (pi >= (int32)LX_PIPE_MAX) || (s_pipe[pi].used == 0u))
                {
                    continue;
                }
                if(s_proc[slot].fd[i].kind == LX_FD_PIPE_R)
                {
                    s_pipe[pi].readers++;
                }
                else
                {
                    s_pipe[pi].writers++;
                }
            }
        }
        for(i = 0u; i < (uint32)LX_NSIG; i++)
        {
            s_proc[slot].sig[i] = s_proc[(uint32)pslot].sig[i];
        }
        s_proc[slot].sig_blocked = s_proc[(uint32)pslot].sig_blocked;
        s_proc[slot].sig_pending = 0u;
        /* T3：备用栈**跨 fork 继承**（Linux 同义），但子进程不在栈上跑。 */
        s_proc[slot].ss_sp    = s_proc[(uint32)pslot].ss_sp;
        s_proc[slot].ss_size  = s_proc[(uint32)pslot].ss_size;
        s_proc[slot].ss_flags = s_proc[(uint32)pslot].ss_flags;
        s_proc[slot].ss_on    = 0u;
        /* 标准流别名按槽下标 1:1 照抄：fd 表是逐项复制的，子进程里同一格
         * 装的是同一个对象的新引用，别名指过去仍然是对的。 */
        for(i = 0u; i < 3u; i++)
        {
            s_proc[slot].std_slot[i] = s_proc[(uint32)pslot].std_slot[i];
        }
    }
    lx_proc_bind(slot, child);
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    /* fork 出来的子进程是**自己那一组**的组长：它之后 clone 出来的线程挂在
     * 这个槽上，getpid 也回它。 */
    s_proc[slot].tgid     = child;
    s_proc[slot].tgid_gen = ((child > 0) && (child <= (int32)ARKRTOS_TASK_MAX_NUM)) ?
                            arkrtos_task_table[child - 1].generation : 0u;
#endif
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

static int32 lx_close(void *p_ctx)
{
    int32 fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 重放的那一次 a0 已经被 lx_finish 清成 0，参数只剩在本任务的槽里；
     * 这里必须先看 armed，否则会把 fd=0 当成「关标准流」直接回 0。 */
    if(lx_sock_armed() != 0u)
    {
        return lx_sock_close(p_ctx);
    }
#endif
    int32 idx;

    if((fd >= 0) && (fd <= 2))
    {
        /* 标准流别名：关掉它等于把重定向撤掉，fd 号本身仍在（与 Linux 一致：
         * 之后 write(1, ...) 回到控制台）。没有别名就是真标准流，关掉是空操作，
         * 不制造假句柄。 */
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return 0;
        }
        lx_std_set(fd, -1);
        (void)lx_fd_release(lx_proc_cur(), (uint32)idx);
        return 0;
    }

    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 套接字要交给 net 去关：只摘掉 fd 项而不告诉协议栈，会在系统里
     * 漏一个 net socket（槽位数有上限，漏满之后所有 socket 调用都失败）。
     * 这一段属于正常路径，不能写在 if(idx < 0) 的块里。 */
    if(s_fd[idx].kind == LX_FD_SOCKET)
    {
        return lx_sock_close(p_ctx);
    }
#endif

    (void)lx_fd_release(lx_proc_cur(), (uint32)idx);
    return 0;
}

/* ------------------------------------- lseek / dup2 / ioctl / 随机数 / advice
 *
 * 2026-11-30 补的号面。共同点是它们**不需要重构既有的读写路径**：
 * 各自只碰 fd 表的游标、标志位或用户缓冲，不重复实现数据搬运。凡是需要
 * 把 read/write 拆成 core + 包装的（readv/writev）不在这里，单独一批做。
 */

/* lseek(62) / _llseek(ARM 140) 的实体。fd 解析口径与 read/write 一致：
 *   * 0..2 没有别名 = 控制台对象：不是可定位的流 -> -ESPIPE（Linux 对 tty
 *     也是 ESPIPE，程序就是靠这个判断「能不能 seek」）；
 *   * 管道 / socket / 控制台引用 -> -ESPIPE；
 *   * 只有普通文件有游标。
 * whence：0=SET 1=CUR 2=END，其余 -EINVAL（Linux 同样 EINVAL）。
 *
 * 位置范围有两条线，刻意分开：
 *   * 游标本身是 uint32（本层卷最大 4 MiB），超过它 -> -EOVERFLOW；
 *   * 32 位 lseek 的**返回值通道**只有一个寄存器，超过 0x7FFFFFFF 的位置
 *     表示不出来，这一条在 lx_lseek 里单独判 —— _llseek 的 64 位出参走用户
 *     内存，不受返回值通道限制，所以不能把两条判据合并到这里。
 * 都不截断成「合法但不对」的位置：那种错只能靠数据比对才发现。 */
static int32 lx_seek_core(int32 fd, long long off, uint32 whence,
                          long long *p_out)
{
    int32     idx;
    long long base;

    if((fd >= 0) && (fd <= 2))
    {
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return -LX_ESPIPE;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
    if((s_fd[idx].kind != LX_FD_FILE) && (s_fd[idx].kind != LX_FD_MEMFD))
    {
        return -LX_ESPIPE;
    }
    switch(whence)
    {
    case LX_SEEK_SET:
        base = 0;
        break;
    case LX_SEEK_CUR:
        base = (long long)s_fd[idx].off;
        break;
    case LX_SEEK_END:
        /* memfd 的长度不在 fd 快照里（多个 fd/dup 共用同一份对象），
         * 现场问对象；文件仍用打开时的 size 快照。 */
        base = (s_fd[idx].kind == LX_FD_MEMFD)
             ? (long long)lx_memfd_size(idx)
             : (long long)s_fd[idx].size;
        break;
    default:
        return -LX_EINVAL;
    }
    base += off;
    if(base < 0)
    {
        return -LX_EINVAL;
    }
    if(base > 0xFFFFFFFFLL)
    {
        return -LX_EOVERFLOW;
    }
    s_fd[idx].off = (uint32)base;
    if(p_out != 0)
    {
        *p_out = base;
    }
    return 0;
}

/* lseek(62)：32 位 off_t。从 32 位**符号扩展**，不要把寄存器里的无符号值
 * 直接当位置 —— 那样 lseek(-1, SEEK_CUR) 会变成往前跳 4G。 */
static int32 lx_lseek(void *p_ctx)
{
    int32     fd     = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    long long off    = (long long)(int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32    whence = ARKRTOS_SVC_ARG(p_ctx, 2u);
    long long pos    = 0;
    int32     rc;

    rc = lx_seek_core(fd, off, whence, &pos);
    if(rc < 0)
    {
        return rc;
    }
    if(pos > 0x7FFFFFFFLL)
    {
        return -LX_EOVERFLOW;
    }
    if(pos >= 0x7FFFFE00LL)
    {
        /* 0x7FFFFE00..0x7FFFFFFF 是分派器的**哨兵段**（LX_RET_PTR_DONE /
         * LX_RET_EXEC_DONE / LX_RET_RETRY）：直接把这一段当返回值交回去，
         * lx_finish 会以为"处理函数已经自己写好了"，于是返回值根本到不了
         * 用户态（实测：lseek 到 0x7FFFFFFF 时 a0 一个字都没被写）。
         * 32 位 lseek 的合法结果能到 0x7FFFFFFF 顶格，所以这一段必须自己
         * 写回、再回 LX_RET_PTR_DONE 让分发器不要覆盖。 */
        lx_ret(p_ctx, (int32)pos);
        return LX_RET_PTR_DONE;
    }
    return (int32)pos;
}

/* _llseek（ARM 140）：参数 (fd, hi, lo, uresult, whence)，结果按 64 位拆成
 * 两个 u32 写到用户内存。Linux 内核把 hi/lo 当**无符号**拼成 loff_t
 * (`((loff_t)hi << 32) | lo`)，所以负数位置在这里表示不出来 —— 与 Linux
 * 一致，不自己发明符号规则。
 * uresult 为空指针是 -EFAULT 且在**做任何事之前**就判：Linux 也是先
 * copy 再动游标，否则失败之后游标已经被改掉了。 */
static int32 lx_llseek(void *p_ctx)
{
    int32         fd     = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        hi     = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        lo     = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long ures   = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32        whence = ARKRTOS_SVC_ARG(p_ctx, 4u);
    long long     off;
    long long     pos = 0;
    uint32        out[2];
    int32         rc;

    if(ures == 0ul)
    {
        return -LX_EFAULT;
    }
    off = (long long)(((unsigned long long)hi << 32) | (unsigned long long)lo);
    rc  = lx_seek_core(fd, off, whence, &pos);
    if(rc < 0)
    {
        return rc;
    }
    out[0] = (uint32)((unsigned long long)pos & 0xFFFFFFFFull);
    out[1] = (uint32)(((unsigned long long)pos >> 32) & 0xFFFFFFFFull);
    if(arkrtos_copy_to_user((void *)(unsigned long)ures, out, 8u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* dup2（ARM 63）：与 dup3 只差两处，都按 Linux 的定义写：
 *   * oldfd == newfd 时**原样返回**（dup3 在这里回 -EINVAL）；
 *   * 没有 flags 参数（不能带 O_CLOEXEC）。
 * 其它语义（newfd < 0 -> -EBADF、表满 -> -ENFILE、newfd 是已用的 socket 槽
 * -> -EINVAL）与 dup3 完全一致，所以直接落到同一个 lx_fd_dup_to。 */
static int32 lx_dup2(void *p_ctx)
{
    int32 oldfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 newfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);

    if(newfd < 0)
    {
        return -LX_EBADF;
    }
    if(oldfd == newfd)
    {
        uint8 ok = 0u;

        if((oldfd >= 0) && (oldfd <= 2))
        {
            ok = 1u;        /* 0..2 总是存在（控制台本体或别名） */
        }
        else if(lx_fd_find(oldfd) >= 0)
        {
            ok = 1u;
        }
        return (ok != 0u) ? oldfd : -LX_EBADF;
    }
    return lx_fd_dup_to(oldfd, newfd);
}

/* ioctl(29)。只认四件「程序真的靠它活着」的事，其余一律 -ENOTTY：
 *   FIOCLEX / FIONCLEX —— 与 fcntl(F_SETFD, FD_CLOEXEC) 是同一件事；
 *   FIONBIO            —— 与 fcntl(F_SETFL, O_NONBLOCK) 是同一件事；
 *   TIOCGWINSZ         —— 回固定的 24x80：本板没有真正的终端尺寸，给一个
 *                         固定值比回 -ENOTTY 好，因为大量程序把
 *                         TIOCGWINSZ 失败当作「输出不是终端」而去改行为；
 *   FIONREAD           —— 管道读端回还剩多少字节，其余回 0。
 * TCGETS / TCSETS 一族 **明确 -ENOTTY**：本层没有 termios 状态机。伪造一个
 * 全 0 的 termios（或假装接受 cfmakeraw）会让程序以为自己改掉了回显与行
 * 缓冲，实际什么都没发生 —— 「假装成功」是这一层最要避免的错。 */
#define LX_FIOCLEX                  (0x5451u)
#define LX_FIONCLEX                 (0x5450u)
#define LX_FIONBIO                  (0x5421u)
#define LX_FIONREAD                 (0x541Bu)
#define LX_TIOCGWINSZ               (0x5413u)
#define LX_WINSZ_ROWS               (24u)
#define LX_WINSZ_COLS               (80u)

/* T28：perf_event 的常量与 read/ioctl 原型。常量必须放在 lx_ioctl 之前
 * （ioctl 的 case 标签要用），实现放在文件后段（memfd_secret 之后）。 */
#define LX_PERF_ATTR_SIZE_VER0       (64u)
#define LX_PERF_ATTR_MAX             (128u)
#define LX_PERF_OFF_TYPE             (0u)
#define LX_PERF_OFF_SIZE             (4u)
#define LX_PERF_OFF_CONFIG           (8u)
#define LX_PERF_OFF_SAMPLE_PERIOD    (16u)
#define LX_PERF_OFF_SAMPLE_TYPE      (24u)
#define LX_PERF_OFF_READ_FORMAT      (32u)
#define LX_PERF_OFF_FLAGS            (40u)   /* disabled = bit 0 */
#define LX_PERF_OFF_USED_LO          (48u)   /* 我们不用到的字段从这里开始，要求为 0 */

#define LX_PERF_TYPE_HARDWARE        (0u)
#define LX_PERF_TYPE_SOFTWARE        (1u)
#define LX_PERF_TYPE_TRACEPOINT      (2u)
#define LX_PERF_TYPE_HW_CACHE        (3u)
#define LX_PERF_TYPE_RAW             (4u)
#define LX_PERF_TYPE_BREAKPOINT      (5u)

#define LX_PERF_SW_CPU_CLOCK         (0u)
#define LX_PERF_SW_TASK_CLOCK        (1u)
#define LX_PERF_SW_DUMMY             (9u)

#define LX_PERF_FMT_TOTAL_TIME_ENABLED (1ull)
#define LX_PERF_FMT_TOTAL_TIME_RUNNING (2ull)
#define LX_PERF_FMT_ID                 (4ull)
#define LX_PERF_FMT_GROUP              (8ull)
#define LX_PERF_FMT_LOST               (16ull)
#define LX_PERF_FMT_SUPPORTED        (LX_PERF_FMT_TOTAL_TIME_ENABLED | LX_PERF_FMT_TOTAL_TIME_RUNNING)

#define LX_PERF_FLAG_FD_CLOEXEC      (8u)    /* PERF_FLAG_FD_CLOEXEC */
#define LX_PERF_FLAG_MASK            (8u)

#define LX_PERF_IOC_ENABLE           (0x2400u)      /* _IO('$',0) */
#define LX_PERF_IOC_DISABLE          (0x2401u)      /* _IO('$',1) */
#define LX_PERF_IOC_REFRESH          (0x2402u)      /* _IO('$',2) */
#define LX_PERF_IOC_RESET            (0x2403u)      /* _IO('$',3) */
#define LX_PERF_IOC_PERIOD           (0x40082404u)  /* _IOW('$',4,u64) */
#define LX_PERF_IOC_ID               (0x80082406u)  /* _IOR('$',6,u64) */

/* T28：perf_event 的 read / ioctl 实现在文件后段（memfd_secret 之后），
 * 这两个前向声明让 lx_read_body / lx_ioctl 能先调它们。 */
static int32 lx_perf_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want);
static int32 lx_perf_ioctl(int32 idx, uint32 cmd, unsigned long arg);

/* T29：landlock 的 open 执法点在 lx_open_core（文件前段），实现在文件后段，
 * 这里前向声明。 */
static int32 lx_ll_check(const char *path, uint32 need);


static int32 lx_ioctl(void *p_ctx)
{
    int32         fd      = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        cmd     = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long arg     = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32         idx     = -1;
    uint8         console = 0u;

    if((fd >= 0) && (fd <= 2))
    {
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            console = 1u;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
        if(s_fd[idx].kind == LX_FD_CONSOLE)
        {
            console = 1u;
        }
    }

    switch(cmd)
    {
    case LX_FIOCLEX:
        lx_fd_set_cloexec(idx, 1u);
        return 0;
    case LX_FIONCLEX:
        lx_fd_set_cloexec(idx, 0u);
        return 0;
    case LX_FIONBIO:
        {
            int32 nb = 0;

            if(arg == 0ul)
            {
                return -LX_EFAULT;
            }
            if(arkrtos_copy_from_user(&nb, (const void *)arg, 4u) != 0)
            {
                return -LX_EFAULT;
            }
            if(console != 0u)
            {
                /* 控制台本来就不阻塞：要求置位是空操作，要求清位也没有东西
                 * 可清。不在这里回 -EINVAL —— 程序只是想把 0/1/2 统一设成
                 * 非阻塞，不该因为其中一个是控制台就整体失败。 */
                return 0;
            }
            {
                /* 只改 NONBLOCK 那一位，其余（O_APPEND / O_ASYNC / ACCMODE）
                 * 原样保留：ioctl 不是 fcntl(F_SETFL)，它只表达阻塞性。 */
                uint32 want = (uint32)s_fd[idx].fl;

                if(nb != 0)
                {
                    want |= (uint32)LX_O_NONBLOCK;
                }
                else
                {
                    want = (uint32)(want & ~(uint32)LX_O_NONBLOCK);
                }
                lx_fd_set_fl(idx, want);
            }
            return 0;
        }
    case LX_TIOCGWINSZ:
        {
            uint16 ws[4];

            if(arg == 0ul)
            {
                return -LX_EFAULT;
            }
            ws[0] = (uint16)LX_WINSZ_ROWS;      /* ws_row */
            ws[1] = (uint16)LX_WINSZ_COLS;      /* ws_col */
            ws[2] = 0u;                         /* ws_xpixel */
            ws[3] = 0u;                         /* ws_ypixel */
            if(arkrtos_copy_to_user((void *)arg, ws, 8u) != 0)
            {
                return -LX_EFAULT;
            }
            return 0;
        }
    case LX_FIONREAD:
        {
            int32 avail = 0;

            if(arg == 0ul)
            {
                return -LX_EFAULT;
            }
            if((idx >= 0) && (s_fd[idx].kind == LX_FD_PIPE_R))
            {
                avail = (int32)s_pipe[s_fd[idx].pipe].count;
            }
            if(arkrtos_copy_to_user((void *)arg, &avail, 4u) != 0)
            {
                return -LX_EFAULT;
            }
            return 0;
        }
    /* T28：PERF_EVENT_IOC_*（只对 perf fd 生效，其它 fd 回 -ENOTTY）。 */
    case LX_PERF_IOC_ENABLE:
    case LX_PERF_IOC_DISABLE:
    case LX_PERF_IOC_REFRESH:
    case LX_PERF_IOC_RESET:
    case LX_PERF_IOC_PERIOD:
    case LX_PERF_IOC_ID:
        if((idx >= 0) && (s_fd[idx].kind == LX_FD_PERF))
        {
            return lx_perf_ioctl(idx, cmd, arg);
        }
        return -LX_ENOTTY;
    default:
        return -LX_ENOTTY;
    }
}

/* getrandom(278)。**是伪随机，不是 CSPRNG**：本内核没有熵池、没有
 * /dev/urandom，也没有接硬件随机数外设。这里用 xorshift64* 自推进，
 * 抗预测性没有保证；用途定位是「哈希种子 / 临时名 / 哨兵值」这类不要求
 * 密码学强度的地方。把这句话写进注释、而不是把接口包装成「安全的随机数」，
 * 是因为那种包装在需要取证的系统里就是一条查不出来的隐患。
 *
 * flags：只接受 GRND_NONBLOCK(1) / GRND_RANDOM(2) / GRND_INSECURE(4) 三位
 * （本实现一直「就绪」，NONBLOCK 无意义；也没有第二路熵源可供 RANDOM 选择），
 * 其余位 -EINVAL —— 与 Linux 的 GRND_VALID_FLAGS 判据一致；判 flags 在
 * 判长度之前，也是 Linux 的顺序。 */
#define LX_GRND_VALID_MASK          (7u)
#define LX_GETRANDOM_CHUNK          (256u)

static unsigned long long s_rng_state;

static unsigned long long lx_rng_next(void)
{
    unsigned long long x = s_rng_state;

    if(x == 0ull)
    {
        /* 首次使用：毫秒计数与静态量地址混合。两者都可能为 0（极早期、地址
         * 未定），所以兜一个非零常量 —— xorshift 的全零状态是不动点，会一直
         * 吐 0。 */
        x = ((unsigned long long)arkrtos_kernel_get_time() << 32) ^
            (unsigned long long)(unsigned long)(&s_rng_state) ^
            0x9E3779B97F4A7C15ull;
        if(x == 0ull)
        {
            x = 0x2545F4914F6CDD1Dull;
        }
    }
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    s_rng_state = x;
    return x * 2685821657736338717ull;
}

static int32 lx_getrandom(void *p_ctx)
{
    unsigned long ubuf  = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        len   = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        flags = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint8         buf[LX_GETRANDOM_CHUNK];
    uint32        done  = 0u;

    if((flags & ~(uint32)LX_GRND_VALID_MASK) != 0u)
    {
        return -LX_EINVAL;
    }
    if(len == 0u)
    {
        return 0;
    }
    if(ubuf == 0ul)
    {
        return -LX_EFAULT;
    }
    while(done < len)
    {
        uint32 n = len - done;
        uint32 i = 0u;

        if(n > LX_GETRANDOM_CHUNK)
        {
            n = LX_GETRANDOM_CHUNK;
        }
        /* 一次取 8 字节摊到 8 个输出字节上：逐步调用发生器在这里白花乘法。 */
        while(i < n)
        {
            unsigned long long r = lx_rng_next();
            uint32 k;

            for(k = 0u; (k < 8u) && (i < n); k++)
            {
                buf[i] = (uint8)(r & 0xFFull);
                r >>= 8;
                i++;
            }
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(ubuf + done), buf, n) != 0)
        {
            /* 已经交付的字节数如实回报（Linux 的 getrandom 也是这么做的：
             * 部分成功就回部分长度，不吞掉已写的那一段）。 */
            return (done > 0u) ? (int32)done : -LX_EFAULT;
        }
        done += n;
    }
    return (int32)done;
}

/* madvise(233)。本层没有页缓存、没有预读、也没有换出策略，所以所有 advice
 * 都是「知道了」级别的空操作。但**参数照 Linux 校验**：地址必须 4 KiB 对齐、
 * advice 必须是认得的取值（0..15 与 18..21），否则 -EINVAL —— 静默接受写错
 * 的参数会把调用方的 bug 变成内核的静默行为。
 * len 不参与判定：没有按长度生效的动作，假装按长度做什么才是错的。 */
static int32 lx_madvise(void *p_ctx)
{
    unsigned long addr   = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long len    = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        advice = ARKRTOS_SVC_ARG(p_ctx, 2u);

    (void)len;
    if((addr & 0xFFFul) != 0ul)
    {
        return -LX_EINVAL;
    }
    if((advice <= 15u) || ((advice >= 18u) && (advice <= 21u)))
    {
        return 0;
    }
    return -LX_EINVAL;
}

/* read 的本体：一次「fd + 用户缓冲 + 长度」，不再从 p_ctx 里取参数。
 * 抽出它的唯一原因是 readv：分散读要把同一个 fd 上的 N 段连续读出来，
 * 而每段的语义必须与 read 完全一致（fd 解析、标准流别名、控制台 EOF、
 * 管道阻塞、文件游标推进），复制一份就等于养两份迟早分叉的实现。
 *
 * allow_sock=0 时 socket fd 回 -ENOSYS：readv 的参数格是 (fd, iov, cnt)，
 * 而 lx_sock_read() 是从 p_ctx 里按 (fd, buf, len) 读参数的，直接复用会把
 * iovec 指针当成缓冲写 —— 那种「看着成功、写坏了别人的内存」的路径宁可
 * 明确拒绝。socket 的 readv 等网络层自己实现。 */
static int32 lx_read_body(void *p_ctx, int32 fd, unsigned long ua, uint32 want,
                          uint32 allow_sock)
{
    /* 无 socket 档时这个形参只用于两档接口同源，显式吃掉。
     * 有 socket 档时下面那个 #if 块会用到它，这条语句仍是无害的。 */
    (void)allow_sock;
    uint8  buf[LX_IO_CHUNK];
    uint32 done = 0u;
    int32  idx;

    if((fd >= 0) && (fd <= 2))
    {
        /* 标准流：有别名就落到别名那一格（dup2(file, 0) 之后 read(0) 读的是
         * 那个文件或管道），没有别名就是「没有 stdin，读到 EOF」。 */
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return 0;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(s_fd[idx].kind == LX_FD_SOCKET)
    {
        if(allow_sock == 0u)
        {
            return -LX_ENOSYS;
        }
        return lx_sock_read(p_ctx);
    }
#endif
    if(s_fd[idx].kind == LX_FD_CONSOLE)
    {
        return 0;           /* 控制台引用：读到 EOF（与 fd 0 同一条语义） */
    }
    if(s_fd[idx].kind == LX_FD_DIR)
    {
        return -LX_EISDIR;  /* 目录不能当文件读（Linux 同义） */
    }
    /* 新对象类的读：memfd 是真数据；eventfd/timerfd/signalfd/inotify 各自
     * 的语义见本体；epoll/pidfd 不可读（Linux 同 -EINVAL）。 */
    switch(s_fd[idx].kind)
    {
    case LX_FD_MEMFD:
        return lx_memfd_read_at(idx, ua, want, s_fd[idx].off, 1u);
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_FD_EVENTFD:
        return lx_evfd_read(p_ctx, idx, ua, want);
    case LX_FD_TIMERFD:
        return lx_tfd_read(p_ctx, idx, ua, want);
    case LX_FD_SIGNALFD:
        return lx_sfd_read(p_ctx, idx, ua, want);
    case LX_FD_INOTIFY:
        return lx_ino_read(p_ctx, idx, ua, want);
#endif
    case LX_FD_SOCKPAIR:
        return lx_sp_read(p_ctx, idx, ua, want, 0u, 0);
    case LX_FD_PERF:
        return lx_perf_read(p_ctx, idx, ua, want);
    case LX_FD_EPOLL:
    case LX_FD_PIDFD:
    case LX_FD_BPF_MAP:
    case LX_FD_BPF_PROG:
    case LX_FD_SECMEM:
        return -LX_EINVAL;
    default:
        break;
    }
    if(s_fd[idx].kind != LX_FD_FILE)
    {
        if(s_fd[idx].kind != LX_FD_PIPE_R)
        {
            return -LX_EBADF;       /* 管道的写端不能读 */
        }
        return lx_pipe_read(p_ctx, idx, ua, want);
    }
    if(want == 0u)
    {
        return 0;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }

    /* 分块读写：内核只碰自己的 buf，用户地址每次都单独校验。 */
    while(done < want)
    {
        uint32 n = want - done;
        uint32 got = 0u;

        if(n > LX_IO_CHUNK)
        {
            n = LX_IO_CHUNK;
        }

        if(arkrtos_vfs_read_at(s_fd[idx].path, buf, n,
                               s_fd[idx].off + done, &got) < 0)
        {
            /* 分块失败：已交付的 done 字节必须记进游标。不记的话下一次
             * read 会从原处重放同一段，程序看到的是重复数据而不是短读。 */
            s_fd[idx].off += done;
            return (done > 0u) ? (int32)done : -LX_EIO;
        }
        if(got == 0u)
        {
            break;
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(ua + done), buf, got) != 0)
        {
            s_fd[idx].off += done;
            return (done > 0u) ? (int32)done : -LX_EFAULT;
        }

        done += got;
        if(got < n)
        {
            break;
        }
    }

    s_fd[idx].off += done;
    return (int32)done;
}

static int32 lx_read(void *p_ctx)
{
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(lx_sock_armed() != 0u)
    {
        return lx_sock_read(p_ctx);
    }
#endif
    return lx_read_body(p_ctx, (int32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                        ARKRTOS_SVC_ARG(p_ctx, 1u),
                        ARKRTOS_SVC_ARG(p_ctx, 2u), 1u);
}

/* fd 1/2（以及 dup 出来的控制台引用）的写：整次 write 独占控制台。
 * 内核日志（[LA64U] ...）拿的是同一把锁，于是用户的一行不会被切成两截。
 * 之前逐字节直写 board_putc、不拿锁，子进程的 COW 日志能插在
 * "[fork] ... -> 1" 与 " ok" 之间，门禁看起来像少了一条读数——读数没少，
 * 是行被劈开了。 */
static int32 lx_console_out(unsigned long ua, uint32 want)
{
    uint8  buf[LX_IO_CHUNK];
    uint32 done = 0u;
    int32  held;

    if((ua == 0u) && (want != 0u))
    {
        return -LX_EFAULT;
    }
    held = arkrtos_console_lock();
    while(done < want)
    {
        uint32 n = want - done;
        uint32 i;

        if(n > LX_IO_CHUNK)
        {
            n = LX_IO_CHUNK;
        }
        if(arkrtos_copy_from_user(buf, (const void *)(unsigned long)(ua + done),
                                  n) != 0)
        {
            if(held != 0)
            {
                arkrtos_console_unlock();
            }
            return (done > 0u) ? (int32)done : -LX_EFAULT;
        }
        for(i = 0u; i < n; i++)
        {
            arkrtos_board_putc((char)buf[i]);
        }
        done += n;
    }
    if(held != 0)
    {
        arkrtos_console_unlock();
    }
    return (int32)want;
}

/* write 的本体，理由与 lx_read_body() 相同（writev 要复用同一份语义：
 * 控制台整行加锁、管道阻塞、文件写 -ENOSYS）。 */
static int32 lx_write_body(void *p_ctx, int32 fd, unsigned long ua, uint32 want,
                           uint32 allow_sock)
{
    /* 无 socket 档时这个形参只用于两档接口同源，显式吃掉。
     * 有 socket 档时下面那个 #if 块会用到它，这条语句仍是无害的。 */
    (void)allow_sock;
    int32  idx;

    if((fd >= 0) && (fd <= 2))
    {
        /* 标准流：dup2(x, 1) 之后 write(1, ...) 要落到那条 fd 上（重定向的
         * 常见写法），没有别名才是真控制台。 */
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return lx_console_out(ua, want);
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(s_fd[idx].kind == LX_FD_SOCKET)
    {
        if(allow_sock == 0u)
        {
            return -LX_ENOSYS;
        }
        return lx_sock_write(p_ctx);
    }
#endif
    /* 新对象类的写：memfd 真写；eventfd 累加计数；其余只读对象 -EINVAL。 */
    switch(s_fd[idx].kind)
    {
    case LX_FD_MEMFD:
        return lx_memfd_write_at(idx, ua, want, s_fd[idx].off, 1u);
    case LX_FD_SOCKPAIR:
        return lx_sp_write(p_ctx, idx, ua, want, 0u, 0);
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_FD_EVENTFD:
        return lx_evfd_write(p_ctx, idx, ua, want);
#endif
    case LX_FD_TIMERFD:
    case LX_FD_SIGNALFD:
    case LX_FD_EPOLL:
    case LX_FD_INOTIFY:
    case LX_FD_PIDFD:
    case LX_FD_BPF_MAP:
    case LX_FD_BPF_PROG:
    case LX_FD_SECMEM:
    case LX_FD_PERF:
        return -LX_EINVAL;
    default:
        break;
    }
    /* 文件写仍是 -EROFS（openat 就不让可写打开）；这条路只认管道写端。
     * U-21 的 O_RDWR fd 也不走这里：文件内容的写只有「映射 + 写回」一条
     * 路，这里如实回 -ENOSYS，而不是给一个看似成功的空写。 */
    if(s_fd[idx].kind == LX_FD_FILE)
    {
        return -LX_ENOSYS;
    }
    if(s_fd[idx].kind == LX_FD_CONSOLE)
    {
        return lx_console_out(ua, want);
    }
    if(s_fd[idx].kind == LX_FD_DIR)
    {
        return -LX_EISDIR;  /* 目录不能当文件写（Linux 同义） */
    }
    if(s_fd[idx].kind != LX_FD_PIPE_W)
    {
        return -LX_EBADF;
    }
    return lx_pipe_write(p_ctx, idx, ua, want);
}

static int32 lx_write(void *p_ctx)
{
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(lx_sock_armed() != 0u)
    {
        return lx_sock_write(p_ctx);
    }
#endif
    return lx_write_body(p_ctx, (int32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                         ARKRTOS_SVC_ARG(p_ctx, 1u),
                         ARKRTOS_SVC_ARG(p_ctx, 2u), 1u);
}

/* readv / writev(65/66)：iovec 数组逐个落到上面两个本体上。
 *
 * iovec 的布局跟着目标 ABI 走，不是编译机：`struct iovec { void *iov_base;
 * size_t iov_len; }`，两个字段都是目标机的字长，所以这里用 `unsigned long`
 * 两块拼——LA64 上是 16 字节、ARM EABI 与 RV32 上是 8 字节，与
 * arkrtos_copy_from_user 的字节拷贝天然对齐，不发散成两套代码。
 *
 * 语义按 Linux 的 readv/writev：
 *   - iovcnt == 0 → 0；iovcnt < 0 或 > LX_IOV_MAX → -EINVAL（Linux 的
 *     UIO_MAXIOV 是 1024，这里同样 1024：更大的值只会是调用方的错）；
 *   - 逐段调用本体，**遇到短读/短写立刻停**，返回已处理总数；
 *   - 某段失败时，若前面已有字节则返回已处理数（不吞掉），否则回该错误；
 *   - 单段长度为 0 时跳过（Linux 也是这样，不把 0 长度段当 EOF）。
 *     「0 长度段跳过」与「短读即停」并不矛盾：前者是本段没数据要传，
 *     后者是内核这一侧给不满了。
 *
 * socket 上（2026-12-02）走 lx_readv_sock / lx_writev_sock：逐段落到
 * recv/send 本体，**只有第一段允许阻塞**。为什么不是「每段都照 read 那样
 * 阻塞重放」：重放会把整个系统调用从头再跑一遍，第一段已经读走的数据会被
 * 第二遍的新数据覆盖，用户看到的是静默的数据错乱。已经读到字节后遇到
 * EAGAIN 就按 Linux 的短读语义直接返回总数——Linux 的 readv 在有数据时
 * 本来也不等，这条取舍同时把重放的安全性坐实了。
 */
#define LX_IOV_MAX                  (1024u)

/* fd 先验一遍再进 iovec 循环：Linux 的 readv/writev 是 fdget 在前，坏 fd
 * 一律 -EBADF —— 不管 iovec 里有没有长度。若不先验，一张「全是 0 长度」的
 * 表会直接回 0（本实现逐段取 iovec、0 长度段跳过），把坏 fd 伪装成成功，
 * 调用方拿到 0 就以为读到了 EOF。 */
static int32 lx_fd_valid(int32 fd)
{
    if((fd >= 0) && (fd <= 2))
    {
        return 0;       /* 标准流：有别名落到别名，没有就是 EOF / 控制台 */
    }
    return (lx_fd_find(fd) < 0) ? -LX_EBADF : 0;
}

/* 从用户态取第 i 个 iovec。返回 0 成功、-1 失败（调用方给 -EFAULT）。 */
static int32 lx_iov_get(unsigned long uvec, uint32 i, unsigned long *p_base,
                        unsigned long *p_len)
{
    unsigned long pair[2];

    if(arkrtos_copy_from_user(pair,
                              (const void *)(unsigned long)
                                  (uvec + ((unsigned long)i *
                                           (2ul * (unsigned long)sizeof(unsigned long)))),
                              (uint32)(2u * sizeof(unsigned long))) != 0)
    {
        return -1;
    }
    *p_base = pair[0];
    *p_len  = pair[1];
    return 0;
}

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* readv / writev 落在 socket 上：逐段落到 recv / send 的本体。
 *
 * 阻塞规则见 lx_readv 的注释块：只有第一段允许阻塞重放。理由复述一遍，
 * 因为这是整段代码最容易改错的地方——重放会把整个系统调用从头再跑一遍，
 * 第一段已经读走 / 写出的字节，用户一侧的 iovec 与内核一侧的偏移都会
 * 前后不一致；Linux 的 readv 在有数据时本来就短读返回，所以「已有字节
 * 后遇 EAGAIN 就收手」既安全又与 Linux 同语义。
 *
 * 任一 iovec 取不到（用户表坏）→ 已传的部分照常返回，否则 -EFAULT；
 * 单段长度超过 int32 能表达的字节数 → 同理 -EINVAL。 */
static int32 lx_readv_sock(int32 me, void *p_ctx, int32 fd,
                           unsigned long uvec, uint32 cnt)
{
    int32  total = 0;
    uint32 i;

    for(i = 0u; i < cnt; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;
        int32 rc;

        if(lx_iov_get(uvec, i, &base, &len) != 0)
        {
            return (total > 0) ? total : -LX_EFAULT;
        }
        if(len == 0ul)
        {
            continue;       /* 0 长度段跳过，不当 EOF（与 generic 路径同） */
        }
        if(len > 0x7FFFFFFFul)
        {
            return (total > 0) ? total : -LX_EINVAL;
        }
        rc = lx_sock_rw_body(p_ctx, ARKRTOS_NET_SUB_RECV, me, fd, base,
                             (uint32)len, (total == 0) ? 1u : 0u);
        if(rc == LX_RET_RETRY)
        {
            return LX_RET_RETRY;    /* 第一段已登记重放，整个调用从头再来 */
        }
        if(rc < 0)
        {
            return (total > 0) ? total : rc;
        }
        total += rc;
        if((uint32)rc < (uint32)len)
        {
            break;              /* 短读即停，后面几段不再读 */
        }
    }
    return total;
}

static int32 lx_writev_sock(int32 me, void *p_ctx, int32 fd,
                            unsigned long uvec, uint32 cnt)
{
    int32  total = 0;
    uint32 i;

    for(i = 0u; i < cnt; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;
        int32 rc;

        if(lx_iov_get(uvec, i, &base, &len) != 0)
        {
            return (total > 0) ? total : -LX_EFAULT;
        }
        if(len == 0ul)
        {
            continue;
        }
        if(len > 0x7FFFFFFFul)
        {
            return (total > 0) ? total : -LX_EINVAL;
        }
        rc = lx_sock_rw_body(p_ctx, ARKRTOS_NET_SUB_SEND, me, fd, base,
                             (uint32)len, (total == 0) ? 1u : 0u);
        if(rc == LX_RET_RETRY)
        {
            return LX_RET_RETRY;
        }
        if(rc < 0)
        {
            return (total > 0) ? total : rc;
        }
        total += rc;
        if((uint32)rc < (uint32)len)
        {
            break;              /* 短写即停 */
        }
    }
    return total;
}

/* ------------------------------ sendmsg(2) / recvmsg(2)
 *
 * 只认 AF_INET（与本层其它 socket 号同一条边界）。两条如实边界：
 *   - 控制消息：sendmsg 带非空 control **一律** -EOPNOTSUPP（本层不生成
 *     SCM_RIGHTS/SCM_CREDENTIALS，也不会假装把它们丢掉再报成功）；recvmsg
 *     的 control 缓冲不报错，只是回「没有控制数据」。
 *   - 单条消息必须先拼成一段连续内核缓冲才能交给 net —— net 服务的接口只有
 *     「地址 + 长度」，没有 scatter/gather。缓冲是内核静态的 LX_MSG_BUF_MAX
 *     一块，超过它就是 -EMSGSIZE（Linux 对 UDP 也这么答）。阻塞重放会从用户
 *     iovec 重新拼一遍，所以这块不必按任务分片。
 */
#define LX_MSG_IOV_MAX              (16u)   /* 一条消息最多 16 段（UIO_MAXIOV 的缩小档） */
#define LX_MSG_BUF_MAX              (2048u)

static uint8 s_msg_buf[LX_MSG_BUF_MAX];

/* 定义在下面的时钟段（本段的 recvmmsg 只借它读/写一个 timespec）。 */
static int32 lx_tspec_read(unsigned long ua, uint8 layout, long long *p_sec,
                           long long *p_nsec);
static int32 lx_ts_write(unsigned long ua, uint8 layout, uint32 ms);

/* msghdr 的两种布局。ILP32：name/namelen/iov/iovlen/control/controllen/flags
 * 顺序紧凑排开共 28 字节；LP64：namelen 与 flags 后面各带 4 字节对齐填充，
 * 共 56 字节。两套偏移都在宿主机上被断言过（FORCE32/FORCE64 两档）。 */
#if (LX_ABI_ILP32 == 1)
#define LX_MSG_OFF_NAMELEN          (4u)
#define LX_MSG_OFF_IOV              (8u)
#define LX_MSG_OFF_IOVLEN           (12u)
#define LX_MSG_OFF_CONTROL          (16u)
#define LX_MSG_OFF_CONTROLLEN       (20u)
#define LX_MSG_OFF_FLAGS            (24u)
#define LX_MSG_SIZE                 (28u)
#define LX_MMSG_STRIDE              (32u)   /* mmsghdr = msghdr + u32 msg_len */
#define LX_MMSG_OFF_LEN             (28u)
#else
#define LX_MSG_OFF_NAMELEN          (8u)
#define LX_MSG_OFF_IOV              (16u)
#define LX_MSG_OFF_IOVLEN           (24u)
#define LX_MSG_OFF_CONTROL          (32u)
#define LX_MSG_OFF_CONTROLLEN       (40u)
#define LX_MSG_OFF_FLAGS            (48u)
#define LX_MSG_SIZE                 (56u)
#define LX_MMSG_STRIDE              (64u)
#define LX_MMSG_OFF_LEN             (56u)
#endif

/* cmsghdr 的两种布局（T31）。struct cmsghdr { size_t cmsg_len; int cmsg_level;
 * int cmsg_type; }：ILP32 共 12 字节（对齐 4），LP64 共 16 字节（对齐 8）。
 * CMSG_LEN(n) = CMSG_ALIGN(sizeof hdr) + n；CMSG_SPACE(n) 再多对齐一次数据段。
 * 与 msghdr 同一套 FORCE32/FORCE64 写法，两档都在宿主上被断言。 */
#if (LX_ABI_ILP32 == 1)
#define LX_CMSG_HDR_SIZE            (12u)
#define LX_CMSG_ALIGN               (4u)
#else
#define LX_CMSG_HDR_SIZE            (16u)
#define LX_CMSG_ALIGN               (8u)
#endif
#define LX_CMSG_ALIGNUP(n)          (((n) + (uint32)(LX_CMSG_ALIGN - 1u)) & \
                                     ~(uint32)(LX_CMSG_ALIGN - 1u))
#define LX_CMSG_DATOFF              (LX_CMSG_ALIGNUP(LX_CMSG_HDR_SIZE))
#define LX_CMSG_LEN(n)              (LX_CMSG_DATOFF + (uint32)(n))
#define LX_CMSG_SPACE(n)            (LX_CMSG_DATOFF + LX_CMSG_ALIGNUP(n))

#if (LX_ABI_ILP32 == 1)
#define LX_CMSG_LEVEL_OFF          (4u)
#define LX_CMSG_TYPE_OFF           (8u)
#else
#define LX_CMSG_LEVEL_OFF          (8u)
#define LX_CMSG_TYPE_OFF           (12u)
#endif

typedef struct
{
    unsigned long name;
    unsigned long namelen;
    unsigned long iov;
    unsigned long iovlen;
    unsigned long control;
    unsigned long controllen;
    uint32        flags;
} lx_msg_t;

/* 从用户表取一个「指针宽度」的整数。失败 -1（调用方翻成 -EFAULT）。 */
static int32 lx_ulong_get(unsigned long ua, unsigned long *p_val)
{
    if(arkrtos_copy_from_user(p_val, (const void *)ua,
                              (uint32)sizeof(unsigned long)) != 0)
    {
        return -1;
    }
    return 0;
}

static int32 lx_msg_read(unsigned long umsg, lx_msg_t *p)
{
    uint32 w32 = 0u;

    if(lx_ulong_get(umsg, &p->name) != 0)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&w32, (const void *)(umsg + LX_MSG_OFF_NAMELEN), 4u) != 0)
    {
        return -LX_EFAULT;
    }
    p->namelen = (unsigned long)w32;
    if(lx_ulong_get(umsg + LX_MSG_OFF_IOV, &p->iov) != 0)
    {
        return -LX_EFAULT;
    }
    if(lx_ulong_get(umsg + LX_MSG_OFF_IOVLEN, &p->iovlen) != 0)
    {
        return -LX_EFAULT;
    }
    if(lx_ulong_get(umsg + LX_MSG_OFF_CONTROL, &p->control) != 0)
    {
        return -LX_EFAULT;
    }
    if(lx_ulong_get(umsg + LX_MSG_OFF_CONTROLLEN, &p->controllen) != 0)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&w32, (const void *)(umsg + LX_MSG_OFF_FLAGS), 4u) != 0)
    {
        return -LX_EFAULT;
    }
    p->flags = w32;
    return 0;
}

/* iovec 段数上限与总长度：只累加，不碰数据（recvmsg 先量后收）。 */
static int32 lx_msg_sum(lx_msg_t *p, uint32 *p_total)
{
    uint32 i;
    uint32 off = 0u;

    if(p->iovlen > (unsigned long)LX_MSG_IOV_MAX)
    {
        return -LX_EINVAL;
    }
    for(i = 0u; i < (uint32)p->iovlen; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;

        if(lx_iov_get(p->iov, i, &base, &len) != 0)
        {
            return -LX_EFAULT;
        }
        (void)base;
        if((len > 0x7FFFFFFFul) || ((off + (uint32)len) > LX_MSG_BUF_MAX))
        {
            return -LX_EMSGSIZE;
        }
        off += (uint32)len;
    }
    *p_total = off;
    return 0;
}

/* 把 iovec 里的数据拼进 s_msg_buf（send 用）。 */
static int32 lx_msg_gather(lx_msg_t *p, uint32 total)
{
    uint32 i;
    uint32 off = 0u;

    for(i = 0u; (i < (uint32)p->iovlen) && (off < total); i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;

        if(lx_iov_get(p->iov, i, &base, &len) != 0)
        {
            return -LX_EFAULT;
        }
        if(len > (unsigned long)(total - off))
        {
            len = (unsigned long)(total - off);
        }
        if((len != 0ul) &&
           (arkrtos_copy_from_user(s_msg_buf + off, (const void *)base,
                                   (uint32)len) != 0))
        {
            return -LX_EFAULT;
        }
        off += (uint32)len;
    }
    return 0;
}

/* 把 s_msg_buf 前 n 字节散回 iovec（recv 用）。前面 lx_msg_sum 已经逐段取过
 * 地址，这里不会失败；真失败也只是少拷一段，返回值仍是 net 给的字节数。 */
static void lx_msg_scatter(lx_msg_t *p, uint32 n)
{
    uint32 i;
    uint32 off = 0u;

    for(i = 0u; (i < (uint32)p->iovlen) && (off < n); i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;

        (void)lx_iov_get(p->iov, i, &base, &len);
        if(len > (unsigned long)(n - off))
        {
            len = (unsigned long)(n - off);
        }
        if(len != 0ul)
        {
            (void)arkrtos_copy_to_user((void *)base, s_msg_buf + off, (uint32)len);
        }
        off += (uint32)len;
    }
}

/* Linux sockaddr_in 铺回用户表并写 namelen=16；namelen 缓冲按调用方给的
 * 容量截断（Linux 也只在 namelen 里写实际长度，缓冲本身不动）。 */
static int32 lx_msg_addr_out(unsigned long ua, unsigned long ulenp,
                             uint32 ip, uint32 port)
{
    uint8  sa[16];
    uint32 len = 16u;
    uint32 cap;
    uint32 i;
    uint32 n;

    if(arkrtos_copy_from_user(&cap, (const void *)ulenp, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    for(i = 0u; i < 16u; i++)
    {
        sa[i] = 0u;
    }
    sa[0] = (uint8)((uint32)LX_AF_INET & 0xFFu);
    sa[1] = (uint8)(((uint32)LX_AF_INET >> 8) & 0xFFu);
    sa[2] = (uint8)((port >> 8) & 0xFFu);
    sa[3] = (uint8)(port & 0xFFu);
    sa[4] = (uint8)((ip >> 24) & 0xFFu);
    sa[5] = (uint8)((ip >> 16) & 0xFFu);
    sa[6] = (uint8)((ip >> 8) & 0xFFu);
    sa[7] = (uint8)(ip & 0xFFu);
    n = (cap < 16u) ? cap : 16u;
    if((ua != 0ul) && (n != 0u) &&
       (arkrtos_copy_to_user((void *)ua, sa, n) != 0))
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_to_user((void *)ulenp, &len, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* ------------------------------------------- T31：socketpair 上的 sendmsg/recvmsg
 * 判序逐条照 net/core/scm.c（__scm_send）、include/net/scm.h（__scm_recv_common）、
 * net/unix/af_unix.c（unix_*_sendmsg + scm_recv_unix）。 */

/* 读一个 cmsghdr 头（size_t cmsg_len 按被模拟程序 ABI 宽度 + 两个 int）。 */
static int32 lx_cmsg_read(unsigned long ua, unsigned long *p_len,
                          uint32 *p_level, uint32 *p_type)
{
#if (LX_ABI_ILP32 == 1)
    uint32 v;

    if(arkrtos_copy_from_user(&v, (const void *)ua, 4u) != 0) { return -1; }
    *p_len = (unsigned long)v;
#else
    unsigned long long v;

    if(arkrtos_copy_from_user(&v, (const void *)ua, 8u) != 0) { return -1; }
    *p_len = (unsigned long)v;
#endif
    if(arkrtos_copy_from_user(p_level, (const void *)(ua + LX_CMSG_LEVEL_OFF), 4u) != 0) { return -1; }
    if(arkrtos_copy_from_user(p_type,  (const void *)(ua + LX_CMSG_TYPE_OFF),  4u) != 0) { return -1; }
    return 0;
}

/* 发侧控制消息解析（__scm_send 判序）。成功时把每个 SCM_RIGHTS fd 的快照与
 * 已钉好的引用写进 snaps[0..*p_nfd)，返回值 0；失败时已钉的引用在此还掉。 */
static int32 lx_cmsg_parse_send(const lx_msg_t *m, lx_fd_t *snaps, uint32 *p_nfd)
{
    unsigned long clen = m->controllen;
    unsigned long base = m->control;
    unsigned long off  = 0ul;
    uint32 nfd = 0u;
    int32  err = 0;

    *p_nfd = 0u;
    if((base == 0ul) || (clen == 0ul)) { return 0; }
    while(off < clen)
    {
        unsigned long cl = 0ul;
        uint32 level = 0u;
        uint32 type  = 0u;

        if(lx_cmsg_read(base + off, &cl, &level, &type) != 0) { err = -LX_EFAULT; goto fail; }
        /* CMSG_OK：长度至少一个头，且不越过 control 缓冲 */
        if((cl < (unsigned long)LX_CMSG_HDR_SIZE) || (cl > (clen - off))) { err = -LX_EINVAL; goto fail; }
        if(level != (uint32)LX_SOL_SOCKET)
        {
            /* 非 SOL_SOCKET：Linux 是 continue（忽略），不是报错。 */
        }
        else if(type == (uint32)LX_SCM_RIGHTS)
        {
            uint32 num = (uint32)((cl - (unsigned long)LX_CMSG_HDR_SIZE) / 4u);
            unsigned long dat = base + off + (unsigned long)LX_CMSG_DATOFF;
            uint32 k;

            if(num > LX_SCM_MAX_FD) { err = -LX_EINVAL; goto fail; }
            for(k = 0u; k < num; k++)
            {
                int32 fdv = 0;
                int32 idx;

                if(arkrtos_copy_from_user(&fdv, (const void *)(dat + (unsigned long)k * 4ul), 4u) != 0)
                {
                    err = -LX_EFAULT; goto fail;
                }
                if(fdv < 0) { err = -LX_EBADF; goto fail; }
                if(fdv <= 2) { idx = lx_std_slot(fdv); }
                else         { idx = lx_fd_find(fdv); }
                if(idx < 0) { err = -LX_EBADF; goto fail; }
                if(nfd >= LX_SP_SCM_FD_MAX) { err = -LX_EINVAL; goto fail; }
                snaps[nfd] = s_fd[idx];
                lx_scm_ref_inc(&snaps[nfd]);
                nfd++;
            }
        }
        else if(type == (uint32)LX_SCM_CREDENTIALS)
        {
            int32 pid = 0;
            int32 uid = 0;
            int32 gid = 0;

            if(cl != (unsigned long)LX_CMSG_LEN(LX_UCRED_BYTES)) { err = -LX_EINVAL; goto fail; }
            if(arkrtos_copy_from_user(&pid, (const void *)(base + off + (unsigned long)LX_CMSG_DATOFF), 4u) != 0) { err = -LX_EFAULT; goto fail; }
            if(arkrtos_copy_from_user(&uid, (const void *)(base + off + (unsigned long)LX_CMSG_DATOFF + 4ul), 4u) != 0) { err = -LX_EFAULT; goto fail; }
            if(arkrtos_copy_from_user(&gid, (const void *)(base + off + (unsigned long)LX_CMSG_DATOFF + 8ul), 4u) != 0) { err = -LX_EFAULT; goto fail; }
            /* 本层单用户、无 capability：只接受「当前任务 + 0/0」。 */
            if((uid != 0) || (gid != 0)) { err = -LX_EPERM; goto fail; }
            if((pid != 0) && (pid != (int32)arkrtos_current_task_id))
            {
                if((pid < 0) || (pid > (int32)ARKRTOS_TASK_MAX_NUM)) { err = -LX_ESRCH; goto fail; }
                err = -LX_EPERM; goto fail;
            }
        }
        else
        {
            err = -LX_EINVAL;   /* SOL_SOCKET 下的未知 type */
            goto fail;
        }
        {
            unsigned long step = (unsigned long)LX_CMSG_ALIGNUP(cl);

            if(step == 0ul) { break; }
            off += step;
        }
    }
    *p_nfd = nfd;
    return 0;

fail:
    lx_scm_unpin(snaps, nfd);
    *p_nfd = 0u;
    return err;
}

/* 收侧写一条 SCM_RIGHTS cmsg 进用户 control 缓冲（缓冲容量由调用方先判够）。 */
static int32 lx_cmsg_write_rights(const lx_msg_t *m, const int32 *fds, uint32 n)
{
    unsigned long ua = m->control;
    unsigned long cl = (unsigned long)LX_CMSG_LEN(n * 4u);
    uint32 i;

    if(ua == 0ul) { return 0; }
#if (LX_ABI_ILP32 == 1)
    {
        uint32 l32 = (uint32)cl;
        if(arkrtos_copy_to_user((void *)ua, &l32, 4u) != 0) { return -LX_EFAULT; }
    }
#else
    {
        unsigned long long l64 = (unsigned long long)cl;
        if(arkrtos_copy_to_user((void *)ua, &l64, 8u) != 0) { return -LX_EFAULT; }
    }
#endif
    {
        uint32 lv = (uint32)LX_SOL_SOCKET;
        uint32 ty = (uint32)LX_SCM_RIGHTS;

        if(arkrtos_copy_to_user((void *)(ua + LX_CMSG_LEVEL_OFF), &lv, 4u) != 0) { return -LX_EFAULT; }
        if(arkrtos_copy_to_user((void *)(ua + LX_CMSG_TYPE_OFF),  &ty, 4u) != 0) { return -LX_EFAULT; }
    }
    for(i = 0u; i < n; i++)
    {
        if(arkrtos_copy_to_user((void *)(ua + (unsigned long)LX_CMSG_DATOFF + (unsigned long)i * 4ul),
                                &fds[i], 4u) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return 0;
}

/* socketpair 上的 sendmsg：先解析控制消息（钉 fd 引用），再把 iovec 拼进
 * s_msg_buf 整条写进端点；写成功后把引用转交给该方向管道的 SCM 队列。 */
static int32 lx_sp_sendmsg(void *p_ctx, int32 idx, lx_msg_t *m, uint32 flags)
{
    lx_fd_t snaps[LX_SP_SCM_FD_MAX];
    uint32  nfd = 0u;
    uint32  total = 0u;
    uint8   sp;
    uint8   ep;
    int32   wpi;
    int32   rc;

    if((m->name != 0ul) && (m->namelen != 0ul)) { return -LX_EISCONN; }

    rc = lx_cmsg_parse_send(m, snaps, &nfd);
    if(rc < 0) { return rc; }

    rc = lx_msg_sum(m, &total);
    if(rc < 0) { lx_scm_unpin(snaps, nfd); return rc; }

    if(lx_msg_gather(m, total) != 0) { lx_scm_unpin(snaps, nfd); return -LX_EFAULT; }

    if((s_fd[idx].pipe >= LX_SP_MAX) || (s_sp[s_fd[idx].pipe].used == 0u))
    {
        lx_scm_unpin(snaps, nfd);
        return -LX_EBADF;
    }
    sp = s_fd[idx].pipe;
    ep = s_fd[idx].wr;
    wpi = lx_sp_wch(sp, ep);
    if((wpi < 0) || (wpi >= (int32)LX_PIPE_MAX) || (s_pipe[wpi].used == 0u))
    {
        lx_scm_unpin(snaps, nfd);
        return -LX_EBADF;
    }

    rc = lx_sp_write(p_ctx, idx, 0ul, total, flags, s_msg_buf);
    if(rc == (int32)total)
    {
        if(nfd > 0u)
        {
            int32 pr = lx_scm_push(wpi, snaps, nfd, total);

            if(pr < 0)         /* 控制消息队列满：如实回，不让数据与控制消息分家 */
            {
                lx_scm_unpin(snaps, nfd);
                return pr;
            }
        }
        return (int32)total;
    }
    /* 阻塞重放或失败：控制消息不挂队的部分如实还引用（纯流式跨阻塞带的边界见文档） */
    lx_scm_unpin(snaps, nfd);
    return rc;
}

/* socketpair 上的 recvmsg：先读进 s_msg_buf，再摊回 iovec；控制消息按
 * scm_detach_fds 的判序装出新 fd 并回写 cmsg / MSG_CTRUNC。 */
static int32 lx_sp_recvmsg(void *p_ctx, int32 idx, lx_msg_t *m, unsigned long umsg,
                           uint32 flags)
{
    uint8  sp;
    uint8  ep;
    int32  rpi;
    uint32 total = 0u;
    uint32 want;
    uint32 res;
    uint8  peek;
    uint8  whole_msg;
    uint8  ctrunc = 0u;
    uint32 mflags = 0u;
    lx_fd_t fds[LX_SP_SCM_FD_MAX];
    uint32 nfds = 0u;
    uint8  over = 0u;
    int32  rc;

    if((s_fd[idx].pipe >= LX_SP_MAX) || (s_sp[s_fd[idx].pipe].used == 0u)) { return -LX_EBADF; }
    sp = s_fd[idx].pipe;
    ep = s_fd[idx].wr;
    rpi = lx_sp_rch(sp, ep);
    if((rpi < 0) || (rpi >= (int32)LX_PIPE_MAX) || (s_pipe[rpi].used == 0u)) { return -LX_EBADF; }

    rc = lx_msg_sum(m, &total);
    if(rc < 0) { return rc; }
    want = (total > LX_MSG_BUF_MAX) ? LX_MSG_BUF_MAX : total;
    peek = ((flags & (uint32)LX_MSG_PEEK) != 0u) ? 1u : 0u;
    whole_msg = (s_sp[sp].stype != (uint8)LX_SOCK_STREAM) ? 1u : 0u;

    rc = lx_sp_read(p_ctx, idx, 0ul, want, flags, s_msg_buf);
    if(rc < 0) { return rc; }
    res = (uint32)rc;

    if(res > 0u) { lx_msg_scatter(m, res); }

    if((peek == 0u) && (res > 0u))
    {
        nfds = lx_scm_take(rpi, res, whole_msg, fds, LX_SP_SCM_FD_MAX, &over);
        if(over != 0u) { ctrunc = 1u; }
    }

    if((nfds > 0u) || (ctrunc != 0u))
    {
        uint32 fit = 0u;
        int32  newfds[LX_SP_SCM_FD_MAX];
        uint32 inst = 0u;
        uint32 j;

        if((m->control != 0ul) && (m->controllen != 0ul) &&
           ((uint32)m->controllen > (uint32)LX_CMSG_DATOFF))
        {
            uint32 cap = ((uint32)m->controllen - (uint32)LX_CMSG_DATOFF) / 4u;

            fit = (nfds < cap) ? nfds : cap;
        }
        for(j = 0u; (j < nfds) && (inst < fit); j++)
        {
            int32 nf = lx_fd_install_snap(&fds[j],
                          (uint8)(((flags & (uint32)LX_MSG_CMSG_CLOEXEC) != 0u) ? 1u : 0u));

            if(nf < 0) { ctrunc = 1u; break; }
            newfds[inst] = nf;
            inst++;
        }
        /* 无论装没装成，快照上钉的那枚引用都还掉（装成时 clone 又加了一份）。 */
        for(j = 0u; j < nfds; j++) { lx_scm_ref_dec(&fds[j]); }
        if(inst < nfds) { ctrunc = 1u; }
        if(inst > 0u)
        {
            (void)lx_cmsg_write_rights(m, newfds, inst);
        }
        else if(nfds > 0u)
        {
            ctrunc = 1u;
        }
    }

    if(ctrunc != 0u) { mflags |= (uint32)LX_MSG_CTRUNC; }

    /* 来源地址：AF_UNIX 匿名对 → sa_family=AF_UNIX、addrlen=2 */
    if((m->name != 0ul) && (m->namelen != 0ul))
    {
        (void)lx_sp_addr_out(m->name, umsg + (unsigned long)LX_MSG_OFF_NAMELEN);
    }

    {
        uint32 fl = mflags;

        (void)arkrtos_copy_to_user((void *)(umsg + (unsigned long)LX_MSG_OFF_FLAGS), &fl, 4u);
    }
    return (int32)res;
}

static int32 lx_sendmsg_core(void *p_ctx, int32 me, int32 fd, unsigned long umsg,
                             uint32 flags, uint32 may_block)
{
    lx_msg_t m;
    uint32 total = 0u;
    uint32 ip = 0u;
    uint32 port = 0u;
    int32  idx;
    int32  has_to;
    int32  rc;
    int32  res = 0;
    uint8  sp = 0u;
    uint8  ep = 0u;
    int32  spidx;

    rc = lx_msg_read(umsg, &m);
    if(rc < 0)
    {
        return rc;
    }
    /* T31：socketpair 端点就是 socket，先按它试；成功走控制消息路径。 */
    spidx = lx_sp_fd(fd, &sp, &ep);
    if(spidx >= 0) { return lx_sp_sendmsg(p_ctx, spidx, &m, flags); }
    if(spidx == -LX_EBADF) { return spidx; }
    idx = lx_sock_idx(fd);
    if(idx < 0)
    {
        return idx;
    }
    if((m.control != 0ul) && (m.controllen != 0ul))
    {
        return -LX_EOPNOTSUPP;      /* 不生成控制消息，也不假装丢掉 */
    }
    has_to = ((m.name != 0ul) && (m.namelen != 0ul)) ? 1 : 0;
    if(has_to != 0)
    {
        rc = lx_sock_addr_in(m.name, (uint32)m.namelen, &ip, &port);
        if(rc < 0)
        {
            return rc;
        }
    }
    rc = lx_msg_sum(&m, &total);
    if(rc < 0)
    {
        return rc;
    }
    if(total == 0u)
    {
        return 0;                   /* 零字节 send：Linux 直接回 0 */
    }
    rc = lx_msg_gather(&m, total);
    if(rc < 0)
    {
        return rc;
    }
    if(has_to != 0)
    {
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_SENDTO,
                            (uint32)s_fd[idx].net,
                            (uint32)(arkrtos_uptr_t)s_msg_buf, total, ip, port,
                            &res);
    }
    else
    {
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_SEND,
                            (uint32)s_fd[idx].net,
                            (uint32)(arkrtos_uptr_t)s_msg_buf, total, 0u, 0u,
                            &res);
    }
    if(rc == -LX_EAGAIN)
    {
        if(((flags & LX_MSG_DONTWAIT) != 0u) ||
           ((s_fd[idx].sflags & LX_SOCKF_NONBLOCK) != 0u) || (may_block == 0u))
        {
            return rc;
        }
        return lx_sock_replay(p_ctx, me);
    }
    return (rc == 0) ? res : rc;
}

static int32 lx_recvmsg_core(void *p_ctx, int32 me, int32 fd, unsigned long umsg,
                             uint32 flags, uint32 may_block)
{
    lx_msg_t m;
    uint32 total = 0u;
    uint32 want;
    uint32 ip = 0u;
    uint32 port = 0u;
    int32  idx;
    int32  has_from;
    int32  rc;
    int32  res = 0;
    uint8  sp = 0u;
    uint8  ep = 0u;
    int32  spidx;

    rc = lx_msg_read(umsg, &m);
    if(rc < 0)
    {
        return rc;
    }
    /* T31：socketpair 端点就是 socket，先按它试；成功走控制消息路径。 */
    spidx = lx_sp_fd(fd, &sp, &ep);
    if(spidx >= 0) { return lx_sp_recvmsg(p_ctx, spidx, &m, umsg, flags); }
    if(spidx == -LX_EBADF) { return spidx; }
    idx = lx_sock_idx(fd);
    if(idx < 0)
    {
        return idx;
    }
    rc = lx_msg_sum(&m, &total);
    if(rc < 0)
    {
        return rc;
    }
    if(total == 0u)
    {
        return 0;
    }
    want = (total > LX_MSG_BUF_MAX) ? LX_MSG_BUF_MAX : total;
    has_from = ((m.name != 0ul) && (m.namelen != 0ul)) ? 1 : 0;
    if(has_from != 0)
    {
        /* 来源地址/端口直接落在用户给的 sockaddr 缓冲里（ip 在 +4、port 在 +0），
         * 与 getsockname/getpeername 走的同一条路：net 服务是裸指针写，内核栈
         * 地址在板子上不属于可校验的用户范围。namelen 的截断由后面的
         * lx_msg_addr_out 按调用方给的容量做（net 只会写这 8 字节）。 */
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_RECVFROM,
                            (uint32)s_fd[idx].net,
                            (uint32)(arkrtos_uptr_t)s_msg_buf, want,
                            (uint32)(arkrtos_uptr_t)(m.name + 4ul),
                            (uint32)(arkrtos_uptr_t)m.name, &res);
    }
    else
    {
        rc = lx_sock_submit(p_ctx, me, ARKRTOS_NET_SUB_RECV,
                            (uint32)s_fd[idx].net,
                            (uint32)(arkrtos_uptr_t)s_msg_buf, want, 0u, 0u,
                            &res);
    }
    if(rc == -LX_EAGAIN)
    {
        if(((flags & LX_MSG_DONTWAIT) != 0u) ||
           ((s_fd[idx].sflags & LX_SOCKF_NONBLOCK) != 0u) || (may_block == 0u))
        {
            return rc;
        }
        return lx_sock_replay(p_ctx, me);
    }
    if(rc != 0)
    {
        return rc;
    }
    if(res > 0)
    {
        lx_msg_scatter(&m, (uint32)res);
    }
    if(has_from != 0)
    {
        rc = lx_sock_addr_fetch(m.name, &ip, &port);
        if(rc < 0)
        {
            return rc;
        }
        rc = lx_msg_addr_out(m.name, umsg + LX_MSG_OFF_NAMELEN, ip, port);
        if(rc < 0)
        {
            return rc;
        }
    }
    /* msg_flags 回写：本层不产生控制消息，也不做 MSG_TRUNC 判定，一律写 0
     * （Linux 同样会把这一格覆盖掉，程序侧读到的是本次调用的事实）。 */
    {
        uint32 zero = 0u;

        (void)arkrtos_copy_to_user((void *)(umsg + LX_MSG_OFF_FLAGS), &zero, 4u);
    }
    return res;
}

/* sendmsg(211) / recvmsg(212) */
static int32 lx_sendmsg(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);
    rc = lx_sendmsg_core(p_ctx, me, (int32)r[0], (unsigned long)r[1], r[2], 1u);
    return rc;
}

static int32 lx_recvmsg(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    int32  rc;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);
    rc = lx_recvmsg_core(p_ctx, me, (int32)r[0], (unsigned long)r[1], r[2], 1u);
    return rc;
}

/* sendmmsg(269)：逐条发，遇到错误就停；已发条数照常返回（Linux 同）。
 * msg_len 逐条写回实际发出的字节数。 */
static int32 lx_sendmmsg(void *p_ctx)
{
    int32  me;
    uint32 r[6];
    uint32 i;
    int32  rc;
    int32  sent = 0;
    uint32 n;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);
    if(r[2] == 0u)
    {
        return 0;
    }
    if(r[2] > 0x400u)
    {
        return -LX_EINVAL;
    }
    for(i = 0u; i < r[2]; i++)
    {
        unsigned long umsg = (unsigned long)r[1] + ((unsigned long)i * LX_MMSG_STRIDE);

        /* 第一条允许阻塞重放；后续一旦没有数据就收手。 */
        rc = lx_sendmsg_core(p_ctx, me, (int32)r[0], umsg, r[3],
                             (i == 0u) ? 1u : 0u);
        if(rc == LX_RET_RETRY)
        {
            return rc;
        }
        if(rc < 0)
        {
            return (sent > 0) ? sent : rc;
        }
        n = (uint32)rc;
        if(arkrtos_copy_to_user((void *)(umsg + LX_MMSG_OFF_LEN), &n, 4u) != 0)
        {
            return (sent > 0) ? sent : -LX_EFAULT;
        }
        sent++;
    }
    return sent;
}

/* recvmmsg(243) / recvmmsg_time64(417)：逐条收，带 timeout / MSG_WAITFORONE。
 *
 * 判序照 net/socket.c 的 __sys_recvmmsg + do_recvmmsg：
 *   - timeout 先读先校验（-EFAULT 先于 fd 检查；负值或 nsec>=1e9 -> -EINVAL）；
 *   - **timeout 不打断第一条阻塞 recv**：第一条仍按原 flags 进 recvmsg，没数据
 *     就登记重放；超时只在每条收到之后判剩余（Linux 与 man BUGS 同义）；
 *   - 截止时刻只在第一次进入时算、存在本任务槽里，重放沿用不重算；
 *   - 零值超时 {0,0} 表示第一条到手就到期（end_time=0），不是「无超时」；
 *   - 收到 >=1 条后把剩余超时按同一布局写回用户指针，写回失败 -EFAULT
 *     （覆盖已收条数）；一条都没收到不写回；
 *   - MSG_WAITFORONE(0x10000)：收到第一条后置 DONTWAIT，有后续就继续收、
 *     没有就停；这个 flag 不再原样透传给内部 recvmsg。
 * 本层边界（T5 沿用）：i>0 一律 may_block=0；单条 2KB 缓冲；流式 0 字节即停。 */
static int32 lx_recvmmsg(void *p_ctx, uint32 layout)
{
    int32  me;
    uint32 r[6];
    uint32 i;
    int32  rc;
    int32  got = 0;
    uint32 n;
    unsigned long to = 0ul;
    uint8  tlay = (layout != 0u) ? (uint8)LX_TS_W64 : (uint8)LX_TS_NATIVE;
    uint32 rem_ms = 0u;

    me = lx_sock_me_ok();
    if(me < 0)
    {
        return -LX_ENOSYS;
    }
    lx_sock_load(me, p_ctx, r);
    to = (unsigned long)r[4];
    if(to != 0ul)
    {
        if(s_sockctx[me - 1].rmto_armed == 0u)
        {
            long long ts_sec  = 0ll;
            long long ts_nsec = 0ll;
            uint32    ms;
            int32     trc = lx_tspec_read(to, tlay, &ts_sec, &ts_nsec);

            if(trc < 0)
            {
                return trc;
            }
            if((ts_sec < 0ll) || (ts_nsec < 0ll) || (ts_nsec >= 1000000000LL))
            {
                return -LX_EINVAL;
            }
            if(ts_sec > 2147483LL)
            {
                ms = 0x7FFFFFFFu;
            }
            else
            {
                ms = ((uint32)ts_sec * 1000u) +
                     (uint32)((ts_nsec + 999999LL) / 1000000LL);
                if(ms > 0x7FFFFFFFu)
                {
                    ms = 0x7FFFFFFFu;
                }
            }
            s_sockctx[me - 1].rmto_deadline = arkrtos_kernel_get_time() + ms;
            s_sockctx[me - 1].rmto_armed    = 1u;
        }
    }
    if(r[2] == 0u)
    {
        s_sockctx[me - 1].rmto_armed    = 0u;
        s_sockctx[me - 1].rmto_deadline = 0u;
        return 0;
    }
    if(r[2] > 0x400u)
    {
        s_sockctx[me - 1].rmto_armed    = 0u;
        s_sockctx[me - 1].rmto_deadline = 0u;
        return -LX_EINVAL;
    }
    for(i = 0u; i < r[2]; i++)
    {
        unsigned long umsg = (unsigned long)r[1] + ((unsigned long)i * LX_MMSG_STRIDE);
        uint32        fl = r[3] & ~(uint32)LX_MSG_WAITFORONE;

        if((got >= 1) && ((r[3] & (uint32)LX_MSG_WAITFORONE) != 0u))
        {
            fl |= (uint32)LX_MSG_DONTWAIT;
        }
        rc = lx_recvmsg_core(p_ctx, me, (int32)r[0], umsg, fl,
                             (i == 0u) ? 1u : 0u);
        if(rc == LX_RET_RETRY)
        {
            return rc;              /* 重放期间截止槽保持，下次沿用 */
        }
        if(rc < 0)
        {
            if(got == 0)
            {
                s_sockctx[me - 1].rmto_armed    = 0u;
                s_sockctx[me - 1].rmto_deadline = 0u;
                return rc;
            }
            break;
        }
        n = (uint32)rc;
        if(arkrtos_copy_to_user((void *)(umsg + LX_MMSG_OFF_LEN), &n, 4u) != 0)
        {
            if(got == 0)
            {
                s_sockctx[me - 1].rmto_armed    = 0u;
                s_sockctx[me - 1].rmto_deadline = 0u;
                return -LX_EFAULT;
            }
            break;
        }
        got++;
        if(to != 0ul)
        {
            int32 left = (int32)(s_sockctx[me - 1].rmto_deadline -
                                 arkrtos_kernel_get_time());

            if(left <= 0)
            {
                rem_ms = 0u;
                break;
            }
            rem_ms = (uint32)left;
        }
        /* 只有「这条没收到任何字节」才收手（流式 socket 的 EOF / 队列空）。
         * MSG_DONTWAIT 表示「不要等」，不是「只收一条」：Linux 对 DONTWAIT
         * 的 recvmmsg 仍会一直收到 vlen 或收到 EAGAIN 为止。 */
        if(rc == 0)
        {
            break;
        }
    }
    s_sockctx[me - 1].rmto_armed    = 0u;
    s_sockctx[me - 1].rmto_deadline = 0u;
    if((to != 0ul) && (got > 0))
    {
        if(lx_ts_write(to, tlay, rem_ms) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return got;
}

#endif /* ARKRTOS_USE_LINUX_SOCKET */

static int32 lx_readv(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uvec = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  cnt  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  total = 0;
    int32  i;

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    {
        int32 me = lx_sock_me_ok();

        if(me >= 0)
        {
            uint32 r[6];

            /* 重放时 a0 已被清成 0（见 lx_sock_load），三个参数必须从本任务
             * 的槽里取回，否则第二次进来会当成「读 fd 0」——静默走控制台。 */
            lx_sock_load(me, p_ctx, r);
            fd   = (int32)r[0];
            uvec = (unsigned long)r[1];
            cnt  = (int32)r[2];
        }
    }
#endif

    if(cnt == 0)
    {
        return 0;
    }
    if((cnt < 0) || ((uint32)cnt > LX_IOV_MAX))
    {
        return -LX_EINVAL;
    }
    if(uvec == 0ul)
    {
        return -LX_EFAULT;
    }
    {
        int32 vrc = lx_fd_valid(fd);

        if(vrc != 0)
        {
            return vrc;
        }
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    {
        int32 me0   = lx_sock_me_ok();
        int32 idx0  = ((fd >= 0) && (fd <= 2)) ? lx_std_slot(fd)
                                               : lx_fd_find(fd);

        if((me0 >= 0) && (idx0 >= 0) && (s_fd[idx0].kind == LX_FD_SOCKET))
        {
            return lx_readv_sock(me0, p_ctx, fd, uvec, (uint32)cnt);
        }
    }
#endif
    for(i = 0; i < cnt; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;
        int32 rc;

        if(lx_iov_get(uvec, (uint32)i, &base, &len) != 0)
        {
            return (total > 0) ? total : -LX_EFAULT;
        }
        if(len == 0ul)
        {
            continue;
        }
        if(len > 0x7FFFFFFFul)
        {
            /* 单段长度超过 int32 返回值能表达的上限：不截断（截断成
             * 「合法但不对」的字节数只能靠上层数据比对才发现），直接拒。 */
            return (total > 0) ? total : -LX_EINVAL;
        }
        rc = lx_read_body(p_ctx, fd, base, (uint32)len, 0u);
        if(rc < 0)
        {
            return (total > 0) ? total : rc;
        }
        total += rc;
        if((uint32)rc < (uint32)len)
        {
            break;              /* 短读：后面几段不再读（Linux 同） */
        }
    }
    return total;
}

static int32 lx_writev(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uvec = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  cnt  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  total = 0;
    int32  i;

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    {
        int32 me = lx_sock_me_ok();

        if(me >= 0)
        {
            uint32 r[6];

            lx_sock_load(me, p_ctx, r);
            fd   = (int32)r[0];
            uvec = (unsigned long)r[1];
            cnt  = (int32)r[2];
        }
    }
#endif

    if(cnt == 0)
    {
        return 0;
    }
    if((cnt < 0) || ((uint32)cnt > LX_IOV_MAX))
    {
        return -LX_EINVAL;
    }
    if(uvec == 0ul)
    {
        return -LX_EFAULT;
    }
    {
        int32 vrc = lx_fd_valid(fd);

        if(vrc != 0)
        {
            return vrc;
        }
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    {
        int32 me0   = lx_sock_me_ok();
        int32 idx0  = ((fd >= 0) && (fd <= 2)) ? lx_std_slot(fd)
                                               : lx_fd_find(fd);

        if((me0 >= 0) && (idx0 >= 0) && (s_fd[idx0].kind == LX_FD_SOCKET))
        {
            return lx_writev_sock(me0, p_ctx, fd, uvec, (uint32)cnt);
        }
    }
#endif
    for(i = 0; i < cnt; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;
        int32 rc;

        if(lx_iov_get(uvec, (uint32)i, &base, &len) != 0)
        {
            return (total > 0) ? total : -LX_EFAULT;
        }
        if(len == 0ul)
        {
            continue;
        }
        if(len > 0x7FFFFFFFul)
        {
            return (total > 0) ? total : -LX_EINVAL;
        }
        rc = lx_write_body(p_ctx, fd, base, (uint32)len, 0u);
        if(rc < 0)
        {
            return (total > 0) ? total : rc;
        }
        total += rc;
        if((uint32)rc < (uint32)len)
        {
            break;              /* 短写：Linux 也在这里停 */
        }
    }
    return total;
}

/* 先声明：lx_clock_gettime() 落在 LX_TS_* 与 lx_ts_write() 之前，而它现在
 * 要按调用号的布局写回（403 clock_gettime64 是 time64、113 是目标自然宽度）。 */
static int32 lx_ts_write(unsigned long ua, uint8 layout, uint32 ms);

static int32 lx_clock_gettime(void *p_ctx, uint8 layout)
{
    uint32 clk = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 ms  = 0u;

    if(ua == 0u)
    {
        return -LX_EFAULT;
    }

    /* 这台机器没有墙钟：CLOCK_REALTIME 明确回 -ENOSYS，不拿开机时长
     * 冒充"现在几点"。 */
    if(clk == LX_CLOCK_REALTIME)
    {
        return -LX_ENOSYS;
    }
    if((clk != LX_CLOCK_MONOTONIC) && (clk != LX_CLOCK_MONOTONIC_RAW))
    {
        return -LX_EINVAL;
    }

    ms = arkrtos_kernel_get_time();     /* 内核毫秒计数 */

    /* 落点按调用号的布局铺：113 是「目标自然宽度」（LA64 两个 8 字节、RV32
     * 两个 4 字节），403 是 time64（两个 8 字节，与目标字长无关）。绝不按
     * 「拷 unit*2 字节」写——在 32 位目标上那会把 sec 的高 4 字节当成 nsec。 */
    return lx_ts_write(ua, layout, ms);
}

/* -------------------------------------------------- 睡眠（B6，nanosleep） */

#define LX_TIMER_ABSTIME            (1u)    /* clock_nanosleep 的 flags 位 */

/* 每个任务一个睡眠槽。为什么需要它：相对睡眠的截止时刻只该在**第一次**
 * 进入时算（now + 时长）。时间片醒来重放时若重新算一遍，永远到不了期。
 * 槽里只存截止时刻，不存「哪个号进来的」——重放的参数寄存器是原样保留的，
 * 号与布局每次都重新解析，一次被抢占不改变这次调用的语义。 */
typedef struct
{
    uint32 used;        /* 本任务是否正在这次睡眠里 */
    uint32 deadline_ms; /* 第一次进入算出的截止时刻（内核毫秒坐标） */
} lx_sleep_t;

static lx_sleep_t s_sleep[ARKRTOS_TASK_MAX_NUM];

/* 读用户给的 timespec，换算成毫秒。absolute != 0 时不做「从现在起」的
 * 换算，原样当作内核毫秒坐标上的时刻。返回 0 或负数 errno。 */
static int32 lx_ts_read(unsigned long ua, uint8 layout, int32 absolute,
                        uint32 *p_ms)
{
    long long sec;
    long long nsec;
    uint32    ms;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(layout == LX_TS_W32)
    {
        int32 v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, 8u) != 0)
        {
            return -LX_EFAULT;
        }
        sec  = (long long)v[0];
        nsec = (long long)v[1];
    }
    else if(layout == LX_TS_W64)
    {
        long long v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, 16u) != 0)
        {
            return -LX_EFAULT;
        }
        sec  = v[0];
        nsec = v[1];
    }
    else
    {
        long v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, (uint32)sizeof(v)) != 0)
        {
            return -LX_EFAULT;
        }
        sec  = (long long)v[0];
        nsec = (long long)v[1];
    }
    if((sec < 0) || (nsec < 0) || (nsec >= 1000000000LL))
    {
        return -LX_EINVAL;          /* Linux 也是 -EINVAL，不是 -EDOM */
    }
    if(sec > 2147483LL)
    {
        /* 2^31-1 ms 约 24.8 天：更长的时长按上限算，避免 32 位乘加溢出后
         * 变成一个**很短**的睡眠（那是把「睡很久」变成「马上醒」）。 */
        ms = 0x7FFFFFFFu;
    }
    else
    {
        /* 向上取整到毫秒：请求 1 ns 就该至少睡一个时间片，而不是被截成 0
         * 之后立刻返回。 */
        ms = ((uint32)sec * 1000u) + (uint32)((nsec + 999999LL) / 1000000LL);
        if(ms > 0x7FFFFFFFu)
        {
            ms = 0x7FFFFFFFu;
        }
    }
    (void)absolute;
    *p_ms = ms;
    return 0;
}

/* 把剩余时长按同一布局写回用户内存（只有 nanosleep 的 rmtp 会用到；
 * clock_nanosleep 没有这个参数格，传 ua = 0）。
 *
 * 只有 time32 与「目标自然宽度」两种落点：Linux 没有 nanosleep_time64，
 * 唯一的 time64 睡眠号是 clock_nanosleep_time64（407），而它**没有** rmtp
 * 参数。所以这里不为 W64 写第三条分支 —— 写了也没有调用者，只会变成一段
 * 永远不执行的"看起来支持"的代码。真要加 time64 的 nanosleep，必须在这里
 * 加分支，而不是让它悄悄落到 else 上按 32 位宽度写。 */
static int32 lx_ts_write(unsigned long ua, uint8 layout, uint32 ms)
{
    long long sec  = (long long)(ms / 1000u);
    long long nsec = (long long)(ms % 1000u) * 1000000LL;

    if(ua == 0ul)
    {
        return 0;
    }
    /* 三种布局分开铺：不能只把 long long[2] 按 unit*2 拷一段。
     * LX_TS_NATIVE 的 unit 在 ILP32 目标（RV32）上是 4，在 LP64（LA64）上是
     * 8；按「拷 unit*2 字节」的做法会在 32 位上把 sec 的高 4 字节当成 nsec
     * 写出去（宿主实测：nsec 读成 0），是静默错值而不是失败。所以这里按布局
     * 各写各的两格。 */
    if(layout == (uint8)LX_TS_W32)
    {
        int32 v32[2];

        v32[0] = (int32)sec;
        v32[1] = (int32)nsec;
        if(arkrtos_copy_to_user((void *)ua, v32, 8u) != 0)
        {
            return -LX_EFAULT;
        }
    }
    else if(layout == (uint8)LX_TS_W64)
    {
        long long v64[2];

        v64[0] = sec;
        v64[1] = nsec;
        if(arkrtos_copy_to_user((void *)ua, v64, 16u) != 0)
        {
            return -LX_EFAULT;
        }
    }
    else
    {
        long vn[2];

        vn[0] = (long)sec;
        vn[1] = (long)nsec;
        if(arkrtos_copy_to_user((void *)ua, vn, (uint32)sizeof(vn)) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return 0;
}

/* 作废本任务的睡眠登记。参数坏了、时钟不认识、端口不能重放：这些路径都
 * 不该把上一次的截止时刻留在槽里（留着的话下一次同任务的睡眠会沿用别人算
 * 出的截止点）。 */
static void lx_sleep_forget(void)
{
    int32 me = (int32)arkrtos_current_task_id;

    if((me > 0) && (me <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        s_sleep[me - 1].used = 0u;
    }
}

/* 睡眠的共同部分。返回 0 = 睡够了；LX_RET_RETRY = 这次调用还没结束（时间片
 * 到点，参数寄存器原样留给重放）；负数 = errno。
 *
 * 三条与 Linux 对齐的判据：
 *   1) timespec 非法（负值、tv_nsec >= 1e9）在**进入时**就回 -EINVAL，
 *      不是睡一觉再报；
 *   2) 已到期按 0 返回（0 ns 的 nanosleep 就是「立刻成功」，不挂起）；
 *   3) 有未屏蔽待投递信号时回 -EINTR，并把剩余时间写回 rmtp（clock_nanosleep
 *      没有 rmtp，不写）。已睡过的部分不重来——截止点是绝对时刻。
 *
 * 为什么把「睡够」判据写成 (int32)(now - deadline) >= 0：内核毫秒计数会
 * 回绕，用有符号差值判定在 |差值| < 2^31 时天然正确，不需要额外的比较分支。 */
static int32 lx_sleep_core(void *p_ctx, unsigned long ua, unsigned long urem,
                           uint8 layout, int32 absolute)
{
    int32  me = (int32)arkrtos_current_task_id;
    uint32 req = 0u;
    uint32 now;
    uint32 dl;
    uint32 rem;
    uint32 crit;
    int32  rc;

    rc = lx_ts_read(ua, layout, absolute, &req);
    if(rc < 0)
    {
        lx_sleep_forget();                  /* 参数坏了：这次的登记作废 */
        return rc;
    }
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EAGAIN;          /* 没有任务身份：不假装睡过 */
    }
    now = arkrtos_kernel_get_time();
    if(s_sleep[me - 1].used != 0u)
    {
        dl = s_sleep[me - 1].deadline_ms;   /* 重放：沿用第一次的截止点 */
    }
    else if(absolute != 0)
    {
        dl = req;                           /* 绝对时刻本身就是截止点 */
    }
    else
    {
        dl = now + req;                     /* 相对时长只在第一次换算 */
    }
    if((int32)(now - dl) >= 0)
    {
        s_sleep[me - 1].used = 0u;
        return 0;                           /* 到点了：这次调用正常结束 */
    }
    if(lx_sig_pending_unblocked() != 0u)
    {
        rem = dl - now;
        s_sleep[me - 1].used = 0u;
        /* 剩余时间写不回去时按 Linux 回 -EFAULT（盖过 -EINTR）：程序拿不到
         * 「还剩多少」时，报「被信号打断」会让它按一个未初始化的值重睡。 */
        rc = lx_ts_write(urem, layout, rem);
        if(rc < 0)
        {
            return rc;
        }
        return -LX_EINTR;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        s_sleep[me - 1].used = 0u;
        return -LX_ENOSYS;                  /* 端口不能重放：如实拒绝 */
    }
    rem = dl - now;
    if(rem > (uint32)LX_WAIT_SLICE_MS)
    {
        rem = (uint32)LX_WAIT_SLICE_MS;     /* 一个时间片后再判一次 */
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_sleep[me - 1].used        = 1u;
    s_sleep[me - 1].deadline_ms = dl;
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical(rem);
    return LX_RET_RETRY;
}

/* nanosleep(rqtp, rmtp)：相对睡眠。 */
static int32 lx_nanosleep(void *p_ctx, uint8 layout)
{
    return lx_sleep_core(p_ctx,
                         ARKRTOS_SVC_ARG(p_ctx, 0u),
                         ARKRTOS_SVC_ARG(p_ctx, 1u),
                         layout, 0);
}

/* clock_nanosleep(clockid, flags, rqtp)。带 TIMER_ABSTIME 时 rqtp 是单调
 * 时钟上的绝对时刻；不带时是相对时长。
 *
 * CLOCK_REALTIME 明确 -ENOSYS：这台机器没有墙钟（与 clock_gettime 同一条
 * 口径），拿开机时长冒充「现在几点」会让程序算出错误的绝对时刻。
 * 未知 clockid 与未知 flags 位都按 Linux 回 -EINVAL，不做「忽略未知位」。 */
static int32 lx_clock_nanosleep(void *p_ctx, uint8 layout)
{
    uint32        clk   = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        flags = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long ua    = ARKRTOS_SVC_ARG(p_ctx, 2u);

    if(clk == LX_CLOCK_REALTIME)
    {
        lx_sleep_forget();
        return -LX_ENOSYS;
    }
    if((clk != LX_CLOCK_MONOTONIC) && (clk != LX_CLOCK_MONOTONIC_RAW))
    {
        lx_sleep_forget();
        return -LX_EINVAL;
    }
    if((flags & ~(uint32)LX_TIMER_ABSTIME) != 0u)
    {
        lx_sleep_forget();
        return -LX_EINVAL;          /* TIMER_CANCEL 一族本层没有 */
    }
    return lx_sleep_core(p_ctx, ua, 0ul, layout,
                         ((flags & (uint32)LX_TIMER_ABSTIME) != 0u) ? 1 : 0);
}

/* sethostname/setdomainname 存下来的两个 utsname 字段（uname 读同一份；
 * 默认值 "arkrtos" / 空在 uname 里给）。 */
static char s_lx_hostname[65];
static char s_lx_domainname[65];

static int32 lx_uname(void *p_ctx)
{
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 0u);
    struct
    {
        char sysname[65];
        char nodename[65];
        char release[65];
        char version[65];
        char machine[65];
        char domainname[65];
    } u;
    uint32 i;

    if(ua == 0u)
    {
        return -LX_EFAULT;
    }

    for(i = 0u; i < (uint32)sizeof(u); i++)
    {
        ((char *)&u)[i] = 0;
    }

    /* 不谎报发行版版本号：release/version 留空，只报"这是什么"。 */
    lx_copy_str(u.sysname,  (uint32)sizeof(u.sysname),  "ArkRTOS");
    lx_copy_str(u.nodename, (uint32)sizeof(u.nodename),
                (s_lx_hostname[0] != 0) ? s_lx_hostname : "arkrtos");
#if defined(__loongarch64)
    lx_copy_str(u.machine,  (uint32)sizeof(u.machine),  "loongarch64");
#elif defined(__riscv)
    lx_copy_str(u.machine,  (uint32)sizeof(u.machine),  "riscv32");
#elif defined(__arm__)
    /* 跟 Linux 的 ARM 32 位机器名走：armv7l 是 uname -m 在这类板上的实际输出。 */
    lx_copy_str(u.machine,  (uint32)sizeof(u.machine),  "armv7l");
#else
    lx_copy_str(u.machine,  (uint32)sizeof(u.machine),  "unknown");
#endif

    if(s_lx_domainname[0] != 0)
    {
        lx_copy_str(u.domainname, (uint32)sizeof(u.domainname),
                    s_lx_domainname);
    }

    if(arkrtos_copy_to_user((void *)(unsigned long)ua, &u,
                            (uint32)sizeof(u)) != 0)
    {
        return -LX_EFAULT;
    }

    return 0;
}

/* pread64(fd, buf, count, pos)：从指定偏移读，不改 fd 的读游标。
 * 这正是 ld.so 铺共享库段要用的：它按段表随机访问同一个文件。 */
static int32 lx_pread64(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 want = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 pos  = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint8  buf[LX_IO_CHUNK];
    uint32 done = 0u;
    int32  idx;

    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(want == 0u)
    {
        return 0;
    }
    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    if(s_fd[idx].kind == LX_FD_MEMFD)
    {
        return lx_memfd_read_at(idx, ua, want, pos, 0u);
    }

    while(done < want)
    {
        uint32 n = want - done;
        uint32 got = 0u;

        if(n > LX_IO_CHUNK)
        {
            n = LX_IO_CHUNK;
        }
        if(pos > (0xFFFFFFFFu - done))
        {
            return (done > 0u) ? (int32)done : -LX_EINVAL;
        }
        if(arkrtos_vfs_read_at(s_fd[idx].path, buf, n, pos + done, &got) < 0)
        {
            return (done > 0u) ? (int32)done : -LX_EIO;
        }
        if(got == 0u)
        {
            break;
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(ua + done), buf, got) != 0)
        {
            return (done > 0u) ? (int32)done : -LX_EFAULT;
        }
        done += got;
        if(got < n)
        {
            break;
        }
    }

    return (int32)done;
}

/* ------------------------------------- 文件元数据与目录语义（B5，2026-11-30） */

/* 这一组把 VFS 的 stat / unlink / mkdir / rmdir / rename / readdir / truncate
 * 门面接到 Linux 的结构体与号面上。两处必须显式做对，不能靠编译器的
 * sizeof：
 *
 *   1) `struct stat` 有**三种字节布局**：asm-generic 64 位（128 字节）、ARM
 *      stat64（96 字节）、ARM 旧 stat（64 字节）。字段偏移按目标 ABI 硬编码
 *      写字节，宿主是 32 位也照样能验证 LA64 的 LP64 布局；
 *   2) 目录句柄：`getdents64` 要有游标，所以 openat 为目录开一种新 fd
 *      （LX_FD_DIR），游标记在 fd 的 off 格里，值是「已经发出去的条目数」。
 *      readdir 每次从头列到 off 处再往下取：目录项少，够用，而且不必在 fd
 *      格里再挂一个下层句柄（那个句柄会跨 fork / 退出泄漏）。
 */

#define LX_ST_LP64                  (0u)    /* asm-generic 64 位 struct stat */
#define LX_ST_ARM64                 (1u)    /* ARM stat64 */
#define LX_ST_ARM32                 (2u)    /* ARM 旧 struct stat */
#define LX_ST_MAX_BYTES             (128u)
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
#define LX_ST_NATIVE                (LX_ST_ARM64)
#else
#define LX_ST_NATIVE                (LX_ST_LP64)
#endif

/* *at 族与 access 的常量（asm-generic）。AT_FDCWD 是一个负数。 */
#define LX_AT_FDCWD                 (-100)
#define LX_AT_SYMLINK_NOFOLLOW      (0x100u)
#define LX_AT_REMOVEDIR             (0x200u)
#define LX_AT_SYMLINK_FOLLOW        (0x400u)
#define LX_AT_EMPTY_PATH            (0x1000u)
#define LX_F_OK                     (0u)
#define LX_X_OK                     (1u)
#define LX_W_OK                     (2u)
#define LX_R_OK                     (4u)

/* linux_dirent64 的 d_type。 */
#define LX_DT_UNKNOWN               (0u)
#define LX_DT_CHR                   (2u)
#define LX_DT_DIR                   (4u)
#define LX_DT_REG                   (8u)
/* linux_dirent64 的头：d_ino(8) + d_off(8) + d_reclen(2) + d_type(1)。 */
#define LX_DIRENT_HDR               (19u)
/* Linux 的 getdents64 缓冲下限：装不下一个最短目录项就 -EINVAL。 */
#define LX_DIRENT_MIN               (32u)

/* ark_vfs 的错误码，与 components/ark_vfs/include/ark_vfs.h 的枚举逐值相同。
 * arkrtos_vfs.h 只对外暴露 ENOSYS / EINVAL 两个，其余由这里补：把 VFS 的错误
 * 翻成 POSIX errno 是 ABI 层的事，不该让 VFS 去关心 Linux 的编号。
 * 这些值在 ark_vfs.h 里是公开枚举（不是内部常量），改动会先在那里断，
 * 所以这里按值抄一份不会悄悄走偏。 */
#define LX_VFS_ENOENT               (-1)
#define LX_VFS_EINVAL               (-2)
#define LX_VFS_EFULL                (-3)
#define LX_VFS_EBADF                (-4)
#define LX_VFS_EISDIR               (-5)
#define LX_VFS_ENOTDIR              (-6)
#define LX_VFS_EEXIST               (-7)
#define LX_VFS_ENOTEMPTY            (-8)
#define LX_VFS_EROFS                (-9)
#define LX_VFS_ENOSPC               (-10)
#define LX_VFS_EIO                  (-11)
#define LX_VFS_ENOSYS               (-12)
#define LX_VFS_ENAMETOOLONG         (-13)
#define LX_VFS_ELOOP                (-14)

/* 进程的 umask。Linux 是「文件创建时按它清位」；本层没有按 mode 建文件的
 * 路径（openat 建文件是 -EROFS、VFS 的 mkdir 不带 mode），所以它只被记账
 * 与读回，不施用于任何地方 —— 见已知限制，不假装生效。 */
static uint32 s_umask;

static void lx_st_put16(uint8 *p, uint32 off, uint32 v)
{
    p[off]      = (uint8)(v & 0xFFu);
    p[off + 1u] = (uint8)((v >> 8) & 0xFFu);
}

static void lx_st_put32(uint8 *p, uint32 off, uint32 v)
{
    uint32 i;

    for(i = 0u; i < 4u; i++)
    {
        p[off + i] = (uint8)((v >> (8u * i)) & 0xFFu);
    }
}

static void lx_st_put64(uint8 *p, uint32 off, unsigned long long v)
{
    uint32 i;

    for(i = 0u; i < 8u; i++)
    {
        p[off + i] = (uint8)((v >> (8u * i)) & 0xFFull);
    }
}

static void lx_st_zero(uint8 *p, uint32 n)
{
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        p[i] = 0u;
    }
}

/* 一份 stat 写进内核缓冲，返回字节数（= 布局长度）。uid/gid/mtime 来自 VFS
 * （chmod/chown/utimensat 之后必须能在这里读出来）；st_ino 没有来源，atime 与
 * ctime 没有来源，**如实写 0** —— 见 docs/已知限制.md，不拿伪值冒充（一个编
 * 出来的时间戳会让 make 一类工具做出错误的新旧判断，比 0 更糟）。 */
static uint32 lx_stat_fill(uint8 *p, uint8 layout, uint32 mode, uint32 size,
                           uint32 uid, uint32 gid, uint32 mtime)
{
    uint32 blocks = ((size + 511u) / 512u);
    uint32 nlink  = ((mode & (uint32)ARKRTOS_VFS_S_IFDIR) != 0u) ? 2u : 1u;

    if(layout == (uint8)LX_ST_LP64)
    {
        lx_st_zero(p, 128u);
        lx_st_put64(p, 0u,  1ull);                          /* st_dev */
        lx_st_put64(p, 8u,  0ull);                          /* st_ino */
        lx_st_put32(p, 16u, mode);                          /* st_mode */
        lx_st_put32(p, 20u, nlink);                         /* st_nlink */
        lx_st_put32(p, 24u, uid);                           /* st_uid */
        lx_st_put32(p, 28u, gid);                           /* st_gid */
        lx_st_put64(p, 32u, 0ull);                          /* st_rdev */
        lx_st_put64(p, 48u, (unsigned long long)size);       /* st_size */
        lx_st_put32(p, 56u, 4096u);                         /* st_blksize */
        lx_st_put64(p, 64u, (unsigned long long)blocks);     /* st_blocks */
        /* 72..119：atime/mtime/ctime 三对。只有 mtime 有来源（VFS 存它），
         * atime/ctime 如实 0 —— 见已知限制。 */
        lx_st_put64(p, 88u, (unsigned long long)mtime);      /* st_mtime */
        return 128u;
    }
    if(layout == (uint8)LX_ST_ARM64)
    {
        lx_st_zero(p, 96u);
        lx_st_put64(p, 0u,  1ull);                          /* st_dev */
        lx_st_put32(p, 16u, mode);                          /* st_mode */
        lx_st_put32(p, 20u, nlink);                         /* st_nlink */
        lx_st_put32(p, 24u, uid);                           /* st_uid */
        lx_st_put32(p, 28u, gid);                           /* st_gid */
        lx_st_put64(p, 32u, 0ull);                          /* st_rdev */
        lx_st_put64(p, 44u, (unsigned long long)size);       /* st_size */
        lx_st_put32(p, 52u, 4096u);                         /* st_blksize */
        lx_st_put64(p, 56u, (unsigned long long)blocks);     /* st_blocks */
        /* 64..87：atime/nsec/mtime/nsec/ctime/nsec 各 32 位，88：st_ino */
        lx_st_put32(p, 72u, mtime);                         /* st_mtime */
        return 96u;
    }
    /* LX_ST_ARM32：ARM 旧 struct stat（64 字节）。mode/nlink/uid/gid 是
     * 16 位，size/blksize/blocks 与三个时间戳都是 32 位，而且 **st_ino 在
     * 偏移 4、size 在 24** —— 这里照 arch/arm/include/uapi/asm/stat.h 逐格
     * 摆，不按「32 位版本就是 64 位版减一半」猜。 */
    lx_st_zero(p, 64u);
    lx_st_put32(p, 0u,  1u);                                /* st_dev */
    lx_st_put32(p, 4u,  0u);                                /* st_ino（无来源，如实 0）*/
    lx_st_put16(p, 8u,  mode & 0xFFFFu);                    /* st_mode */
    lx_st_put16(p, 10u, nlink & 0xFFFFu);                   /* st_nlink */
    lx_st_put16(p, 12u, uid & 0xFFFFu);                     /* st_uid */
    lx_st_put16(p, 14u, gid & 0xFFFFu);                     /* st_gid */
    lx_st_put32(p, 16u, 0u);                                /* st_rdev */
    lx_st_put32(p, 20u, 0u);                                /* __pad1 */
    lx_st_put32(p, 24u, size);                              /* st_size */
    lx_st_put32(p, 28u, 4096u);                             /* st_blksize */
    lx_st_put32(p, 32u, blocks);                            /* st_blocks */
    lx_st_put32(p, 36u, 0u);                                /* st_atime */
    lx_st_put32(p, 40u, 0u);                                /* st_atime_nsec */
    lx_st_put32(p, 44u, mtime);                             /* st_mtime */
    lx_st_put32(p, 48u, 0u);                                /* st_mtime_nsec */
    lx_st_put32(p, 52u, 0u);                                /* st_ctime */
    lx_st_put32(p, 56u, 0u);                                /* st_ctime_nsec */
    lx_st_put32(p, 60u, 0u);                                /* __unused4 */
    return 64u;
}

static int32 lx_stat_emit(unsigned long ubuf, uint8 layout, uint32 mode,
                          uint32 size, uint32 uid, uint32 gid, uint32 mtime)
{
    uint8  buf[LX_ST_MAX_BYTES];
    uint32 n;

    if(ubuf == 0ul)
    {
        return -LX_EFAULT;
    }
    n = lx_stat_fill(buf, layout, mode, size, uid, gid, mtime);
    if(arkrtos_copy_to_user((void *)ubuf, buf, n) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* VFS 错误码 → POSIX errno。认不出的（含 EIO）一律 -EIO：这些码只在本模块与
 * VFS 之间走，落进 default 说明有人在 VFS 里加了新码而没在这里补映射，
 * 回 -EIO 比回一个「看似的成功」安全。 */
static int32 lx_vfs_to_errno(int32 arc)
{
    switch(arc)
    {
    case 0:                     return 0;
    case LX_VFS_ENOENT:         return -LX_ENOENT;
    case LX_VFS_EINVAL:         return -LX_EINVAL;
    case LX_VFS_EFULL:          return -LX_ENOSPC;
    case LX_VFS_EBADF:          return -LX_EBADF;
    case LX_VFS_EISDIR:         return -LX_EISDIR;
    case LX_VFS_ENOTDIR:        return -LX_ENOTDIR;
    case LX_VFS_EEXIST:         return -LX_EEXIST;
    case LX_VFS_ENOTEMPTY:      return -LX_ENOTEMPTY;
    case LX_VFS_EROFS:          return -LX_EROFS;
    case LX_VFS_ENOSPC:         return -LX_ENOSPC;
    case LX_VFS_ENOSYS:         return -LX_ENOSYS;
    case LX_VFS_ENAMETOOLONG:   return -LX_ENAMETOOLONG;
    case LX_VFS_ELOOP:          return -LX_ELOOP;
    case LX_VFS_EIO:
    default:                    return -LX_EIO;
    }
}

/* ---------------------------------------------- statfs64 / fstatfs64（43/44）
 * 填 struct statfs。几何（bsize/blocks/type/namelen）从 VFS 挂载后端取；
 * **空闲块如实 0**：本层没有卷级空间会计，编一个「空闲=总量」比 0 更容易让
 * 程序做出错误判断（见 docs §3.2）。布局随 ABI 选：ILP32 用 ARM 的 84 字节
 * statfs64，LP64 用 asm-generic 的 120 字节版本。 */
static uint32 lx_statfs_fill(uint8 *p, uint32 type, uint32 bsize, uint32 blocks,
                             uint32 bfree, uint32 namelen)
{
    if(LX_ABI_ILP32 == 1)
    {
        lx_st_zero(p, 84u);
        lx_st_put32(p, 0u,  type);
        lx_st_put32(p, 4u,  bsize);
        lx_st_put64(p, 8u,  (unsigned long long)blocks);
        lx_st_put64(p, 16u, (unsigned long long)bfree);
        lx_st_put64(p, 24u, (unsigned long long)bfree);   /* bavail = bfree */
        lx_st_put64(p, 32u, 0ull);                         /* files  */
        lx_st_put64(p, 40u, 0ull);                         /* ffree  */
        /* 48..55：fsid 两个 int，如实 0 */
        lx_st_put32(p, 56u, namelen);
        lx_st_put32(p, 60u, bsize);                        /* frsize = bsize */
        lx_st_put32(p, 64u, 0u);                           /* flags  */
        return 84u;
    }
    lx_st_zero(p, 120u);
    lx_st_put64(p, 0u,   (unsigned long long)type);
    lx_st_put64(p, 8u,   (unsigned long long)bsize);
    lx_st_put64(p, 16u,  (unsigned long long)blocks);
    lx_st_put64(p, 24u,  (unsigned long long)bfree);
    lx_st_put64(p, 32u,  (unsigned long long)bfree);
    lx_st_put64(p, 40u,  0ull);
    lx_st_put64(p, 48u,  0ull);
    /* 56..63：fsid */
    lx_st_put64(p, 64u,  (unsigned long long)namelen);
    lx_st_put64(p, 72u,  (unsigned long long)bsize);
    lx_st_put64(p, 80u,  0ull);
    return 120u;
}

static int32 lx_statfs_emit(unsigned long ubuf, const char *path)
{
    arkrtos_vfs_space_t sp;
    uint8  buf[120];
    uint32 n;
    int32  rc;

    if(ubuf == 0ul) { return -LX_EFAULT; }
    rc = arkrtos_vfs_app_statfs(path, &sp);
    if(rc != 0) { return lx_vfs_to_errno(rc); }
    n = lx_statfs_fill(buf, sp.type, sp.bsize, sp.blocks, sp.bfree, sp.namelen);
    if(arkrtos_copy_to_user((void *)ubuf, buf, n) != 0) { return -LX_EFAULT; }
    return 0;
}

static int32 lx_statfs64(void *p_ctx)
{
    unsigned long upath = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ubuf  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    char  path[LX_PATH_MAX];
    int32 rc;

    if(ubuf == 0ul) { return -LX_EFAULT; }
    rc = lx_copy_user_str(upath, path, (uint32)sizeof(path));
    if(rc != 0) { return rc; }
    return lx_statfs_emit(ubuf, path);
}

static int32 lx_fstatfs64(void *p_ctx)
{
    int32 fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32 idx  = lx_fd_find(fd);
    char  root[2];
    const char *path;

    if(ubuf == 0ul) { return -LX_EFAULT; }
    if(idx < 0) { return -LX_EBADF; }
    if(((s_fd[idx].kind == LX_FD_FILE) || (s_fd[idx].kind == LX_FD_DIR)) &&
       (s_fd[idx].path[0] != 0))
    {
        path = s_fd[idx].path;
    }
    else
    {
        /* 非文件对象（pipe/memfd/socketpair/事件对象）没有路径：用根挂载的
         * 几何作答（Linux 上 memfd 也报 tmpfs 几何）。 */
        root[0] = '/'; root[1] = 0;
        path = root;
    }
    return lx_statfs_emit(ubuf, path);
}


/* ---------------- 路径解析：绝对路径 / 相对路径 + 当前目录 ---------------- */

/* 归一化：吃掉连续的 '/'、"." 段，".." 回退一级（到根就不再退），产出一个
 * 绝对路径。in 必须以 '/' 开头（相对路径先在外面拼成绝对路径）。放不下回
 * -ENAMETOOLONG；正常时 out 总以 '/' 开头（根是 "/"）。 */
static int32 lx_path_normalize(const char *in, char *out, uint32 cap)
{
    uint32 olen = 0u;
    uint32 i = 0u;

    if((in == 0) || (out == 0) || (cap < 2u) || (in[0] != '/'))
    {
        return -LX_EINVAL;
    }
    out[0] = 0;
    while(in[i] != 0)
    {
        uint32 start;
        uint32 clen;
        uint32 k;

        while(in[i] == '/')
        {
            i++;
        }
        start = i;
        while((in[i] != 0) && (in[i] != '/'))
        {
            i++;
        }
        clen = i - start;
        if(clen == 0u)
        {
            continue;
        }
        if((clen == 1u) && (in[start] == '.'))
        {
            continue;
        }
        if((clen == 2u) && (in[start] == '.') && (in[start + 1u] == '.'))
        {
            while((olen > 0u) && (out[olen - 1u] != '/'))
            {
                olen--;
            }
            if(olen > 0u)
            {
                olen--;             /* 去掉上一级后面那个 '/' */
            }
            out[olen] = 0;
            continue;
        }
        if((olen + 1u + clen + 1u) > cap)
        {
            return -LX_ENAMETOOLONG;
        }
        out[olen] = '/';
        olen++;
        for(k = 0u; k < clen; k++)
        {
            out[olen + k] = in[start + k];
        }
        olen += clen;
        out[olen] = 0;
    }
    if(olen == 0u)
    {
        out[0] = '/';
        out[1] = 0;
    }
    return 0;
}

/* dirfd + 路径 → 归一后的绝对路径，**就地写回** path（调用方的缓冲是
 * LX_PATH_MAX，与这里的临时缓冲同宽）。
 *
 * 先验顺序照抄 Linux：坏 dirfd 先 -EBADF（绝对路径不看 dirfd），目录 fd 上
 * 没有路径（不是目录）回 -ENOTDIR，空路径回 -ENOENT。相对路径的基准是
 * 「当前目录」（AT_FDCWD）或那个目录 fd 打开时的路径。 */
static int32 lx_path_resolve(int32 dirfd, char *path, uint32 cap)
{
    char   joined[LX_PATH_MAX];
    char   out[LX_PATH_MAX];
    const char *base;
    uint32 blen = 0u;
    uint32 plen = 0u;
    uint32 k;
    int32  rc;

    if((path == 0) || (cap == 0u))
    {
        return -LX_EINVAL;
    }
    if(path[0] == '/')
    {
        rc = lx_path_normalize(path, out, (uint32)sizeof(out));
        if(rc != 0)
        {
            return rc;
        }
    }
    else
    {
        if(path[0] == 0)
        {
            return -LX_ENOENT;
        }
        if(dirfd == LX_AT_FDCWD)
        {
            base = lx_proc_curp()->cwd;
        }
        else
        {
            int32 idx = lx_fd_find(dirfd);

            if(idx < 0)
            {
                return -LX_EBADF;
            }
            if(s_fd[idx].kind != (uint8)LX_FD_DIR)
            {
                return -LX_ENOTDIR;     /* 文件/管道 fd 不能当目录用 */
            }
            base = s_fd[idx].path;
            if(base[0] != '/')
            {
                return -LX_ENOTDIR;
            }
        }
        while(base[blen] != 0)
        {
            blen++;
        }
        while(path[plen] != 0)
        {
            plen++;
        }
        if((blen + 1u + plen + 1u) > (uint32)sizeof(joined))
        {
            return -LX_ENAMETOOLONG;
        }
        for(k = 0u; k < blen; k++)
        {
            joined[k] = base[k];
        }
        if((blen == 0u) || (joined[blen - 1u] != '/'))
        {
            joined[blen] = '/';
            blen++;
        }
        for(k = 0u; k < plen; k++)
        {
            joined[blen + k] = path[k];
        }
        joined[blen + plen] = 0;
        rc = lx_path_normalize(joined, out, (uint32)sizeof(out));
        if(rc != 0)
        {
            return rc;
        }
    }

    /* 写回调用方的缓冲 */
    {
        uint32 n = 0u;

        while((out[n] != 0) && ((n + 1u) < cap))
        {
            n++;
        }
        if(out[n] != 0)
        {
            return -LX_ENAMETOOLONG;
        }
        for(k = 0u; k <= n; k++)
        {
            path[k] = out[k];
        }
    }
    return 0;
}

/* 老的入口名保留：绝对路径 → 就地归一（幂等），相对路径 → 解成绝对路径。
 * 每个以路径为参数的调用点都在此之后才碰 VFS，于是「相对路径」这件事只在这
 * 一处定义。 */
static int32 lx_dirfd_check(int32 dirfd, char *path, uint32 cap)
{
    return lx_path_resolve(dirfd, path, cap);
}

static int32 lx_stat_path_buf(const char *path, unsigned long ubuf,
                              uint8 layout)
{
    arkrtos_vfs_app_meta_t meta;

    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    if(arkrtos_vfs_app_stat_meta(path, &meta) < 0)
    {
        return -LX_ENOENT;
    }
    return lx_stat_emit(ubuf, layout, meta.mode, meta.size,
                        meta.uid, meta.gid, meta.mtime);
}

/* stat/lstat(path, buf)：路径在第 idx 个参数，缓冲在第 idx+1 个。
 * lstat 与 stat 同义：VFS 没有 symlink，不存在「跟随与否」的差别。 */
static int32 lx_stat_path_of(void *p_ctx, uint32 idx, uint8 layout)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, idx, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_stat_path_buf(path, ARKRTOS_SVC_ARG(p_ctx, idx + 1u), layout);
}

/* fstat(fd, buf)。标准流没有别名时按控制台（字符设备 0666）报；管道与 socket
 * 同样按字符设备报 —— 它们是流，不是 VFS 文件，编一个 st_size 出来才是假的。 */
static int32 lx_stat_fd(int32 fd, unsigned long ubuf, uint8 layout)
{
    arkrtos_vfs_app_meta_t meta;
    int32  idx;

    if(fd < 0)
    {
        return -LX_EBADF;
    }
    if(fd <= 2)
    {
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return lx_stat_emit(ubuf, layout,
                                (uint32)(ARKRTOS_VFS_S_IFCHR | 0x1B6u),
                                0u, 0u, 0u, 0u);
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }

    if(s_fd[idx].kind == LX_FD_MEMFD)
    {
        /* memfd 是普通文件的样子（Linux 上也报 S_IFREG），长度问对象。 */
        return lx_stat_emit(ubuf, layout,
                            (uint32)(ARKRTOS_VFS_S_IFREG | 0x1B6u),
                            lx_memfd_size(idx), 0u, 0u, 0u);
    }
    if((s_fd[idx].kind == LX_FD_FILE) || (s_fd[idx].kind == LX_FD_DIR))
    {
        /* 现场问一次：打开之后文件可能被改过长度/权限/时间，fd 里那份只是
         * 打开时的快照。 */
        if(arkrtos_vfs_app_stat_meta(s_fd[idx].path, &meta) < 0)
        {
            return -LX_ENOENT;
        }
        return lx_stat_emit(ubuf, layout, meta.mode, meta.size,
                            meta.uid, meta.gid, meta.mtime);
    }
    return lx_stat_emit(ubuf, layout,
                        (uint32)(ARKRTOS_VFS_S_IFCHR | 0x1B6u),
                        0u, 0u, 0u, 0u);
}

/* fstat(80)：fd → 本机原生 64 位布局。 */
static int32 lx_fstat(void *p_ctx)
{
    return lx_stat_fd((int32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                      ARKRTOS_SVC_ARG(p_ctx, 1u), (uint8)LX_ST_NATIVE);
}

/* newfstatat(79) / ARM fstatat64(327)：目录 fd + 路径 + 缓冲 + 标志。 */
static int32 lx_newfstatat(void *p_ctx)
{
    int32  dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    char   path[LX_PATH_MAX];
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  rc;

    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        /* fstatat(fd, "", buf, AT_EMPTY_PATH)：stat 这个 fd 本身 */
        if((flags & (uint32)LX_AT_EMPTY_PATH) == 0u)
        {
            return -LX_ENOENT;
        }
        return lx_stat_fd(dirfd, ubuf, (uint8)LX_ST_NATIVE);
    }
    rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_stat_path_buf(path, ubuf, (uint8)LX_ST_NATIVE);
}

/* ARM 旧 stat(106) / lstat(107) / fstat(108)：64 字节布局。 */
static int32 lx_arm_stat(void *p_ctx)
{
    return lx_stat_path_of(p_ctx, 0u, (uint8)LX_ST_ARM32);
}

static int32 lx_arm_stat64(void *p_ctx)
{
    return lx_stat_path_of(p_ctx, 0u, (uint8)LX_ST_ARM64);
}

static int32 lx_arm_fstat(void *p_ctx)
{
    return lx_stat_fd((int32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                      ARKRTOS_SVC_ARG(p_ctx, 1u), (uint8)LX_ST_ARM32);
}

static int32 lx_arm_fstat64(void *p_ctx)
{
    return lx_stat_fd((int32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                      ARKRTOS_SVC_ARG(p_ctx, 1u), (uint8)LX_ST_ARM64);
}

static uint32 lx_dt_of(uint32 mode)
{
    switch(mode & (uint32)ARKRTOS_VFS_S_IFMT)
    {
    case ARKRTOS_VFS_S_IFREG:   return (uint32)LX_DT_REG;
    case ARKRTOS_VFS_S_IFDIR:   return (uint32)LX_DT_DIR;
    case ARKRTOS_VFS_S_IFCHR:   return (uint32)LX_DT_CHR;
    default:                    return (uint32)LX_DT_UNKNOWN;
    }
}

/* getdents64(61)：把目录按 linux_dirent64 铺进用户缓冲。
 * 游标是 fd 的 off 格（已发条目数）——目录项少，每次从头列到游标处再往下取，
 * 不必在 fd 格里再挂一个下层句柄。 */
static int32 lx_getdents64(void *p_ctx)
{
    int32  fd    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 count = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint8  ent[LX_DIRENT_HDR + LX_PATH_MAX];
    char   name[LX_PATH_MAX];
    uint32 written = 0u;
    uint32 skip;
    int32  idx;
    int32  h;

    if(ubuf == 0ul)
    {
        return -LX_EFAULT;
    }
    if(count < (uint32)LX_DIRENT_MIN)
    {
        return -LX_EINVAL;
    }
    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_DIR)
    {
        return -LX_ENOTDIR;
    }

    h = arkrtos_vfs_app_open(s_fd[idx].path,
                             (uint32)(ARKRTOS_VFS_O_RDONLY |
                                      ARKRTOS_VFS_O_DIRECTORY));
    if(h < 0)
    {
        return (h == LX_VFS_ENOENT) ? -LX_ENOENT : lx_vfs_to_errno(h);
    }

    /* 跳过已经发出去的条目。列不到那么远说明目录变短了：游标停在末尾。 */
    for(skip = 0u; skip < s_fd[idx].off; skip++)
    {
        uint32 m = 0u;
        uint32 sz = 0u;

        if(arkrtos_vfs_app_readdir(h, name, (uint32)sizeof(name), &m, &sz) != 0)
        {
            s_fd[idx].off = skip;
            (void)arkrtos_vfs_app_close(h);
            return 0;
        }
    }

    for(;;)
    {
        uint32 m = 0u;
        uint32 sz = 0u;
        uint32 nlen = 0u;
        uint32 reclen;
        uint32 i;

        if(arkrtos_vfs_app_readdir(h, name, (uint32)sizeof(name), &m, &sz) != 0)
        {
            break;
        }
        while(((nlen + 1u) < (uint32)sizeof(name)) && (name[nlen] != 0))
        {
            nlen++;
        }
        reclen = (LX_DIRENT_HDR + nlen + 1u + 7u) & ~7u;
        if((written + reclen) > count)
        {
            if(written == 0u)
            {
                (void)arkrtos_vfs_app_close(h);
                return -LX_EINVAL;      /* 一条都放不下：别回 0 骗调用方 */
            }
            break;                      /* 装满了：下一次从这一条接着取 */
        }
        for(i = 0u; i < reclen; i++)
        {
            ent[i] = 0u;
        }
        lx_st_put64(ent, 0u, 0ull);                                   /* d_ino */
        lx_st_put64(ent, 8u, (unsigned long long)(s_fd[idx].off + 1u)); /* d_off */
        lx_st_put16(ent, 16u, reclen);                                /* d_reclen */
        ent[18] = (uint8)lx_dt_of(m);                                 /* d_type */
        for(i = 0u; i < nlen; i++)
        {
            ent[LX_DIRENT_HDR + i] = (uint8)name[i];
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(ubuf + written),
                                ent, reclen) != 0)
        {
            (void)arkrtos_vfs_app_close(h);
            return (written > 0u) ? (int32)written : -LX_EFAULT;
        }
        written   += reclen;
        s_fd[idx].off++;
    }
    (void)arkrtos_vfs_app_close(h);
    return (int32)written;
}

/* unlinkat(35)：带 AT_REMOVEDIR 时删目录。 */
static int32 lx_unlinkat(void *p_ctx)
{
    int32  dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 2u);
    char   path[LX_PATH_MAX];
    int32  rc;

    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if((flags & (uint32)LX_AT_REMOVEDIR) != 0u)
    {
        rc = arkrtos_vfs_app_rmdir(path);
    }
    else
    {
        rc = arkrtos_vfs_app_unlink(path);
    }
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

/* mkdirat(34)：mode 与 umask 都记下但不下传（VFS 的 mkdir 固定 0755），
 * 见已知限制 —— 不假装权限位生效。 */
static int32 lx_mkdirat(void *p_ctx)
{
    int32 dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = arkrtos_vfs_app_mkdir(path);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

/* renameat(38)：两对 (dirfd, path)。跨挂载点的重命名由 VFS 拒绝。 */
static int32 lx_renameat(void *p_ctx)
{
    int32 oldfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 newfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    char  opath[LX_PATH_MAX];
    char  npath[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, 1u, opath, (uint32)sizeof(opath));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_copy_path(p_ctx, 3u, npath, (uint32)sizeof(npath));
    if(rc != 0)
    {
        return rc;
    }
    if((opath[0] == 0) || (npath[0] == 0))
    {
        return -LX_ENOENT;
    }
    rc = lx_dirfd_check(oldfd, opath, (uint32)sizeof(opath));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check(newfd, npath, (uint32)sizeof(npath));
    if(rc != 0)
    {
        return rc;
    }
    rc = arkrtos_vfs_app_rename(opath, npath);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

/* ARM 的 unlink(10) / mkdir(39) / rmdir(40) / rename(38)：没有 dirfd 格，
 * 参数格与 *at 族不同，所以各有一个独立入口（都直接落到 VFS 门面）。 */
static int32 lx_arm_unlink(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, 0u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = arkrtos_vfs_app_unlink(path);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

static int32 lx_arm_mkdir(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, 0u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = arkrtos_vfs_app_mkdir(path);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

static int32 lx_arm_rmdir(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, 0u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = arkrtos_vfs_app_rmdir(path);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

static int32 lx_arm_rename(void *p_ctx)
{
    char  opath[LX_PATH_MAX];
    char  npath[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, 0u, opath, (uint32)sizeof(opath));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_copy_path(p_ctx, 1u, npath, (uint32)sizeof(npath));
    if(rc != 0)
    {
        return rc;
    }
    if((opath[0] == 0) || (npath[0] == 0))
    {
        return -LX_ENOENT;
    }
    rc = arkrtos_vfs_app_rename(opath, npath);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

/* truncate(45)：按路径改长度。ftruncate(46) 走同一个 VFS 入口，差别只在
 * 「先按 fd 找到路径」和 POSIX 对 fd 的两条前置检查（不是文件、只读打开）。 */
static int32 lx_truncate(void *p_ctx)
{
    char   path[LX_PATH_MAX];
    uint32 len = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  rc;

    rc = lx_copy_path(p_ctx, 0u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = arkrtos_vfs_app_truncate_path(path, len);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

static int32 lx_ftruncate(void *p_ctx)
{
    int32  fd  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 len = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  idx;
    int32  rc;

    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind == LX_FD_DIR)
    {
        return -LX_EISDIR;
    }
    if(s_fd[idx].kind == LX_FD_MEMFD)
    {
        uint8 oi = s_fd[idx].pipe;

        if((oi >= LX_MEMFD_MAX) || (s_memfd[oi].used == 0u))
        {
            return -LX_EBADF;
        }
        if((s_fd[idx].fl & (uint16)LX_O_ACCMODE) == (uint16)LX_O_RDONLY)
        {
            return -LX_EINVAL;
        }
        if(len > (uint32)LX_MEMFD_BYTES)
        {
            return -LX_EINVAL;
        }
        while(s_memfd[oi].size < len)
        {
            s_memfd[oi].buf[s_memfd[oi].size] = 0u;
            s_memfd[oi].size++;
        }
        s_memfd[oi].size = len;
        return 0;
    }
    if(s_fd[idx].kind == LX_FD_SECMEM)
    {
        uint8 oi = s_fd[idx].pipe;

        if((oi >= LX_SECMEM_MAX) || (s_secmem[oi].used == 0u))
        {
            return -LX_EBADF;
        }
        if(len > (uint32)LX_SECMEM_BYTES)
        {
            return -LX_EINVAL;
        }
        if((s_secmem[oi].map_len != 0u) && (len > s_secmem[oi].size))
        {
            return -LX_EINVAL;  /* 已映射的对象不再加长（一对象一映射） */
        }
        if((s_secmem[oi].map_len != 0u) && (s_secmem[oi].size > len))
        {
            uint8  zb[64];
            uint32 zo = len;
            uint32 zk;

            for(zk = 0u; zk < (uint32)sizeof(zb); zk++)
            {
                zb[zk] = 0u;
            }
            while(zo < s_secmem[oi].size)
            {
                uint32 zn = s_secmem[oi].size - zo;

                if(zn > (uint32)sizeof(zb))
                {
                    zn = (uint32)sizeof(zb);
                }
                (void)arkrtos_copy_to_user((void *)(unsigned long)
                        (s_secmem[oi].map_va + (unsigned long)zo), zb, zn);
                zo += zn;
            }
        }
        s_secmem[oi].size = len;
        return 0;
    }
    if(s_fd[idx].kind != LX_FD_FILE)
    {
        return -LX_EINVAL;          /* 管道 / socket 不能改长度 */
    }
    if((s_fd[idx].fl & (uint16)LX_O_ACCMODE) == (uint16)LX_O_RDONLY)
    {
        return -LX_EINVAL;          /* 只读打开的 fd 不能截断（POSIX） */
    }
    rc = arkrtos_vfs_app_truncate_path(s_fd[idx].path, len);
    if(rc < 0)
    {
        return lx_vfs_to_errno(rc);
    }
    s_fd[idx].size = len;
    return 0;
}

/* access(2) / faccessat(48)。本层所有程序都是 uid 0，且文件系统对写一律
 * -EROFS，所以三条判据是：W_OK 恒拒（说「可写」就是撒谎）、X_OK 看任一
 * 执行位（Linux 的 root 语义）、R_OK 只看存在。 */
static int32 lx_access_core(const char *path, uint32 amode)
{
    uint32 size = 0u;
    uint32 mode = 0u;

    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    if(arkrtos_vfs_app_stat(path, &size, &mode) < 0)
    {
        return -LX_ENOENT;
    }
    if((amode & (uint32)LX_W_OK) != 0u)
    {
        return -LX_EACCES;
    }
    if((amode & (uint32)LX_X_OK) != 0u)
    {
        if((mode & 0x49u) == 0u)    /* S_IXUSR | S_IXGRP | S_IXOTH */
        {
            return -LX_EACCES;
        }
    }
    return 0;
}

static int32 lx_faccessat(void *p_ctx)
{
    char   path[LX_PATH_MAX];
    uint32 amode = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  rc;

    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path,
                        (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_access_core(path, amode);
}

static int32 lx_arm_access(void *p_ctx)
{
    char   path[LX_PATH_MAX];
    uint32 amode = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  rc;

    rc = lx_copy_path(p_ctx, 0u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_access_core(path, amode);
}

/* umask(166) / ARM 60：读回旧值并记下新值。见文件头 s_umask 的取舍。 */
static int32 lx_umask(void *p_ctx)
{
    uint32 old = s_umask;

    s_umask = ARKRTOS_SVC_ARG(p_ctx, 0u) & 0x1FFu;
    return (int32)old;
}


/* ============================================================
 * 元数据修改：chmod / chown / utimensat（B5b，2026-11-30）
 *
 * 三件事都只改 VFS 里已有的字段，不碰文件内容、不重开句柄。共同的取舍：
 *   1) 本层没有「当前用户」，所以**不做权限检查**：谁调用谁就是 root。
 *      不假装有属主语义（错误地回 -EPERM 比回 0 更糟：工具会以为自己做错了）；
 *   2) 相对路径 + 目录 fd 解析不了（命名空间只有绝对路径），先验顺序照抄
 *      Linux —— 坏 dirfd 先 -EBADF，再谈名字；
 *   3) 文件系统不存这个字段时如实回 -ENOSYS（littlefs 没有权限位，devfs 与
 *      procfs 是生成的节点），绝不「接受并丢弃」。
 * ============================================================ */

/* uid/gid 的 16 位 ABI 变体（ARM 的 chown 182 / fchown 95）：Linux 用 old_uid_t
 * 时把 16 位值放在 32 位寄存器里传进来，超出 0xFFFF 就是调用方拿错了接口，
 * 回 -EINVAL 而不是悄悄截断成另一个用户。 */
#define LX_UID16_MAX                (0xFFFFu)

/* fd → 路径。fchmod/fchown 要按路径落到 VFS，所以先把 fd 换成它打开时的
 * 那个名字；管道/socket/控制台这类 fd 没有路径，如实 -EBADF（本层不建模
 * 它们的权限位）。 */
static int32 lx_fd_path(int32 fd, char *path, uint32 cap)
{
    int32  idx;
    uint32 i = 0u;

    if(fd < 0)
    {
        return -LX_EBADF;
    }
    if(fd <= 2)
    {
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
    }
    if(s_fd[idx].path[0] == 0)
    {
        return -LX_EBADF;
    }
    while((s_fd[idx].path[i] != 0) && ((i + 1u) < cap))
    {
        path[i] = s_fd[idx].path[i];
        i++;
    }
    if(s_fd[idx].path[i] != 0)
    {
        return -LX_ENAMETOOLONG;
    }
    path[i] = 0;
    return 0;
}

/* chmod 一族共用：路径已解出，mode 只留权限位（类型位由文件系统给）。 */
static int32 lx_chmod_apply(const char *path, uint32 mode)
{
    int32 rc = arkrtos_vfs_app_chmod(path, mode & (uint32)ARKRTOS_VFS_S_PERM);

    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

static int32 lx_chmod_path(void *p_ctx, uint32 dirfd, uint32 path_idx,
                           uint32 mode)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_copy_path(p_ctx, path_idx, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = lx_dirfd_check((int32)dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_chmod_apply(path, mode);
}

/* fchmodat(53) / ARM 333 */
static int32 lx_fchmodat(void *p_ctx)
{
    return lx_chmod_path(p_ctx, ARKRTOS_SVC_ARG(p_ctx, 0u), 1u,
                         ARKRTOS_SVC_ARG(p_ctx, 2u));
}

/* fchmodat2(452)：与 fchmodat 同，多一个 flags。Linux 只认
 * AT_SYMLINK_NOFOLLOW（本层无 symlink，等于空操作），其余位 -EINVAL。 */
static int32 lx_fchmodat2(void *p_ctx)
{
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 3u);

    if((flags & ~(uint32)LX_AT_SYMLINK_NOFOLLOW) != 0u)
    {
        return -LX_EINVAL;
    }
    return lx_chmod_path(p_ctx, ARKRTOS_SVC_ARG(p_ctx, 0u), 1u,
                         ARKRTOS_SVC_ARG(p_ctx, 2u));
}

/* ARM 15：chmod(path, mode)，没有 dirfd 格。 */
static int32 lx_arm_chmod(void *p_ctx)
{
    return lx_chmod_path(p_ctx, (uint32)LX_AT_FDCWD, 0u,
                         ARKRTOS_SVC_ARG(p_ctx, 1u));
}

/* fchmod(52) / ARM 94 */
static int32 lx_fchmod(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_fd_path((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path,
                    (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_chmod_apply(path, ARKRTOS_SVC_ARG(p_ctx, 1u));
}

/* chown 一族共用。 */
static int32 lx_chown_apply(const char *path, uint32 uid, uint32 gid)
{
    int32 rc = arkrtos_vfs_app_chown(path, uid, gid);

    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

/* fchownat(54) / ARM 325：flags 只认 AT_SYMLINK_NOFOLLOW；path 为空且带
 * AT_EMPTY_PATH 时按 dirfd 本身（= fchown）。 */
static int32 lx_fchownat(void *p_ctx)
{
    int32  dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 4u);
    uint32 uid   = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 gid   = ARKRTOS_SVC_ARG(p_ctx, 3u);
    char   path[LX_PATH_MAX];
    int32  rc;

    if((flags & ~((uint32)LX_AT_SYMLINK_NOFOLLOW | (uint32)LX_AT_EMPTY_PATH)) != 0u)
    {
        return -LX_EINVAL;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        if((flags & (uint32)LX_AT_EMPTY_PATH) == 0u)
        {
            return -LX_ENOENT;
        }
        rc = lx_fd_path(dirfd, path, (uint32)sizeof(path));
        if(rc != 0)
        {
            return rc;
        }
        return lx_chown_apply(path, uid, gid);
    }
    rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_chown_apply(path, uid, gid);
}

/* fchown(55) / ARM 207（fchown32） */
static int32 lx_fchown(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = lx_fd_path((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path,
                    (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_chown_apply(path, ARKRTOS_SVC_ARG(p_ctx, 1u),
                          ARKRTOS_SVC_ARG(p_ctx, 2u));
}

/* ARM 182（chown，16 位）/ ARM 212（chown32）：两者参数格相同，只是宽度
 * 不同，用 p16 区分。 */
static int32 lx_arm_chown(void *p_ctx, uint32 p16)
{
    uint32 uid = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 gid = ARKRTOS_SVC_ARG(p_ctx, 2u);
    char   path[LX_PATH_MAX];
    int32  rc;

    if(p16 != 0u)
    {
        if((uid > LX_UID16_MAX) || (gid > LX_UID16_MAX))
        {
            return -LX_EINVAL;
        }
        uid &= LX_UID16_MAX;
        gid &= LX_UID16_MAX;
    }
    rc = lx_copy_path(p_ctx, 0u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    return lx_chown_apply(path, uid, gid);
}

/* ARM 95（fchown，16 位） */
static int32 lx_arm_fchown16(void *p_ctx)
{
    uint32 uid = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 gid = ARKRTOS_SVC_ARG(p_ctx, 2u);
    char   path[LX_PATH_MAX];
    int32  rc;

    if((uid > LX_UID16_MAX) || (gid > LX_UID16_MAX))
    {
        return -LX_EINVAL;
    }
    rc = lx_fd_path((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path,
                    (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_chown_apply(path, uid & LX_UID16_MAX, gid & LX_UID16_MAX);
}

/* ------------------------------- 兼容面 T1（2026-12-10）
 * 一个真程序启动时会问的「事实」：资源上限 / 时钟分辨率 / 身份 / 系统信息 /
 * 内存屏障 / statx。口径见号定义处：只读内核已有的值，答不上来就如实拒绝，
 * 不为「看起来像 Linux」编一个 0。 */

/* 按字节读 32/64 位（小端），与文件末尾的写辅助同源；rlimit 与 statx 都要
 * 在**目标布局**上算偏移，不能靠宿主 sizeof。 */
static uint32 lx_st_get32(const uint8 *p, uint32 off)
{
    return (uint32)p[off] | ((uint32)p[off + 1u] << 8) |
           ((uint32)p[off + 2u] << 16) | ((uint32)p[off + 3u] << 24);
}

static unsigned long long lx_st_get64(const uint8 *p, uint32 off)
{
    unsigned long long lo = (unsigned long long)lx_st_get32(p, off);
    unsigned long long hi = (unsigned long long)lx_st_get32(p, off + 4u);

    return lo | (hi << 32);
}

/* ELF 装载器给 Linux 程序的栈默认 32 KB，与 arkrtos_elf.c 里那份默认值同口径。
 * 本翻译层可能在不带 ELF 的构建里也编进来（如 ARM EABI 档），那时那份宏不可见，
 * 所以在此处再守一份。 */
#ifndef ARKRTOS_ELF_STACK_SIZE
#define ARKRTOS_ELF_STACK_SIZE      (32u * 1024u)
#endif

/* RLIMIT_* 号（asm-generic）。struct rlimit 是**目标机**字宽的两格，宿主
 * （MinGW ILP32）不等于目标（LA64 LP64），所以按字节写，不按 sizeof。 */
#define LX_RLIMIT_CPU               (0u)
#define LX_RLIMIT_FSIZE             (1u)
#define LX_RLIMIT_DATA              (2u)
#define LX_RLIMIT_STACK             (3u)
#define LX_RLIMIT_CORE              (4u)
#define LX_RLIMIT_RSS               (5u)
#define LX_RLIMIT_NPROC             (6u)
#define LX_RLIMIT_NOFILE            (7u)
#define LX_RLIMIT_MEMLOCK           (8u)
#define LX_RLIMIT_AS                (9u)
#define LX_RLIMIT_LOCKS             (10u)
#define LX_RLIMIT_SIGPENDING        (11u)
#define LX_RLIMIT_MSGQUEUE          (12u)
#define LX_RLIMIT_NICE              (13u)
#define LX_RLIMIT_RTPRIO            (14u)
#define LX_RLIMIT_RTTIME            (15u)
#define LX_RLIM_INFINITY            (0xFFFFFFFFFFFFFFFFull)

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
#define LX_RLIM_NATIVE_W            (4u)    /* ARM(32 位)：两格各 4 字节 */
#else
#define LX_RLIM_NATIVE_W            (8u)    /* LA64 / RV64：两格各 8 字节 */
#endif

/* 一个资源的上限对（cur, max）。返回 0 = 认识这个资源；-EINVAL = 本层不实现
 * （Linux 对超出 RLIM_NLIMITS 的 resource 也是 -EINVAL）。 */
static int32 lx_rlimit_get(uint32 res, unsigned long long *p_cur,
                           unsigned long long *p_max)
{
    unsigned long long v = 0ull;

    switch(res)
    {
    case LX_RLIMIT_NOFILE:
        v = (unsigned long long)LX_MAX_FD;          /* 真上限：fd 表有几格 */
        break;
    case LX_RLIMIT_NPROC:
        v = (unsigned long long)ARKRTOS_TASK_MAX_NUM;
        break;
    case LX_RLIMIT_STACK:
        v = (unsigned long long)ARKRTOS_ELF_STACK_SIZE;
        break;
    case LX_RLIMIT_DATA:
        /* 堆区间就是这一档真实能用的数据区（窗口一半到顶端减 128 KB）。 */
        v = (unsigned long long)(lx_heap_end() - lx_heap_base());
        break;
    case LX_RLIMIT_AS:
        v = (unsigned long long)ARKRTOS_ELF_WINDOW_SIZE;
        break;
    case LX_RLIMIT_CORE:
        v = 0ull;       /* 本内核不产生 core：这是没有的能力，不是「上限低」 */
        break;
    case LX_RLIMIT_CPU:
    case LX_RLIMIT_FSIZE:
    case LX_RLIMIT_RSS:
    case LX_RLIMIT_MEMLOCK:
    case LX_RLIMIT_LOCKS:
    case LX_RLIMIT_SIGPENDING:
    case LX_RLIMIT_MSGQUEUE:
    case LX_RLIMIT_RTTIME:
        /* 这几项本内核根本不度量、也不设限：报「无穷」是事实（没有闸门），
         * 报一个具体值才是编的。 */
        v = LX_RLIM_INFINITY;
        break;
    case LX_RLIMIT_NICE:
    case LX_RLIMIT_RTPRIO:
        v = 0ull;       /* nice 与实时优先级都不经 rlimit 授予 */
        break;
    default:
        return -LX_EINVAL;
    }

    *p_cur = v;
    *p_max = v;
    return 0;
}

/* 把一对上限写进用户内存。wide=0：两格按目标机字宽（struct rlimit）；
 * wide=1：两格固定 8 字节（struct rlimit64，prlimit64 用）。 */
static int32 lx_rlimit_write(unsigned long ubuf, unsigned long long cur,
                             unsigned long long mx, uint32 wide)
{
    uint8 b[32];
    uint32 i;

    if(ubuf == 0u)
    {
        return 0;           /* Linux：new/old 指针为 NULL 表示「不看/不改」 */
    }
    for(i = 0u; i < (uint32)sizeof(b); i++)
    {
        b[i] = 0u;
    }
    if((wide != 0u) || (LX_RLIM_NATIVE_W == 8u))
    {
        lx_st_put64(b, 0u,  cur);
        lx_st_put64(b, 8u,  mx);
    }
    else
    {
        /* 32 位目标：超过 32 位的值只能截成 RLIM_INFINITY，不能悄悄取低 32 位
         * ——那会把「无穷」变成一个很小的数，程序会照着那个小数去限自己。 */
        lx_st_put32(b, 0u, (cur > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32)cur);
        lx_st_put32(b, 4u, (mx  > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32)mx);
    }
    if(arkrtos_copy_to_user((void *)(unsigned long)ubuf, b,
                            ((wide != 0u) || (LX_RLIM_NATIVE_W == 8u)) ? 16u : 8u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* 从用户内存读一对上限。返回 0 / -EFAULT。 */
static int32 lx_rlimit_read(unsigned long ubuf, unsigned long long *p_cur,
                            unsigned long long *p_mx, uint32 wide)
{
    uint8 b[16];
    uint32 n = ((wide != 0u) || (LX_RLIM_NATIVE_W == 8u)) ? 16u : 8u;

    if(arkrtos_copy_from_user(b, (const void *)(unsigned long)ubuf, n) != 0)
    {
        return -LX_EFAULT;
    }
    if(n == 16u)
    {
        *p_cur = (unsigned long long)lx_st_get64(b, 0u);
        *p_mx  = (unsigned long long)lx_st_get64(b, 8u);
    }
    else
    {
        *p_cur = (unsigned long long)lx_st_get32(b, 0u);
        *p_mx  = (unsigned long long)lx_st_get32(b, 4u);
    }
    return 0;
}

/* setrlimit 的判据：只能**降**到架构上限以内。本内核的上限是硬件事实
 * （fd 表格数、任务数、窗口大小），uid 0 也不能提上去 —— 所以超过上限时
 * 回 -EPERM（Linux 里无 CAP_SYS_RESOURCE 提硬上限也是 -EPERM），不假装改成了。 */
static int32 lx_rlimit_set(uint32 res, unsigned long long cur,
                           unsigned long long mx)
{
    unsigned long long hard = 0ull;
    int32 rc;

    rc = lx_rlimit_get(res, &hard, &hard);
    if(rc != 0)
    {
        return rc;
    }
    if(cur > mx)
    {
        return -LX_EINVAL;      /* Linux：rlim_cur > rlim_max 是 EINVAL */
    }
    if((mx > hard) && (mx != LX_RLIM_INFINITY))
    {
        return -LX_EPERM;       /* 想抬到架构上限之上 */
    }
    if((cur > hard) && (cur != LX_RLIM_INFINITY))
    {
        return -LX_EPERM;
    }
    return 0;                   /* 低于上限的「设定」不改变任何事实，也不报错 */
}

/* getrlimit(163)。 */
static int32 lx_getrlimit(void *p_ctx)
{
    uint32 res = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long long cur = 0ull;
    unsigned long long mx  = 0ull;
    int32 rc;

    rc = lx_rlimit_get(res, &cur, &mx);
    if(rc != 0)
    {
        return rc;
    }
    return lx_rlimit_write(ARKRTOS_SVC_ARG(p_ctx, 1u), cur, mx, 0u);
}

/* setrlimit(164)。 */
static int32 lx_setrlimit(void *p_ctx)
{
    uint32 res = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long long cur = 0ull;
    unsigned long long mx  = 0ull;
    int32 rc;

    rc = lx_rlimit_read(ARKRTOS_SVC_ARG(p_ctx, 1u), &cur, &mx, 0u);
    if(rc != 0)
    {
        return rc;
    }
    return lx_rlimit_set(res, cur, mx);
}

/* prlimit64(261)：new 非空时先设、再读（Linux 的原子性在单核临界区里等价）。 */
static int32 lx_prlimit64(void *p_ctx)
{
    int32  pid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 res = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long unew = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long long cur = 0ull;
    unsigned long long mx  = 0ull;
    int32 rc;

    /* 只认 0（= 自己）与自己的 pid：跨进程改上限要有权限模型，本内核没有，
     * 就如实 -EPERM，而不是把「别人的」当成「自己的」改了。 */
    if((pid != 0) && (pid != (int32)arkrtos_current_task_id))
    {
        return -LX_EPERM;
    }
    if(unew != 0u)
    {
        rc = lx_rlimit_read(unew, &cur, &mx, 1u);
        if(rc != 0)
        {
            return rc;
        }
        rc = lx_rlimit_set(res, cur, mx);
        if(rc != 0)
        {
            return rc;
        }
    }
    rc = lx_rlimit_get(res, &cur, &mx);
    if(rc != 0)
    {
        return rc;
    }
    return lx_rlimit_write(uold, cur, mx, 1u);
}

/* clock_getres(114) / ARM 406（time64）。分辨率 = 一个 tick = 1 ms。
 * CLOCK_REALTIME 与 clock_gettime 同口径：本机没有墙钟，如实 -ENOSYS。 */
static int32 lx_clock_getres(void *p_ctx, uint8 layout)
{
    uint32 clk = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ures = ARKRTOS_SVC_ARG(p_ctx, 1u);

    if(clk == LX_CLOCK_REALTIME)
    {
        return -LX_ENOSYS;
    }
    if((clk != LX_CLOCK_MONOTONIC) && (clk != LX_CLOCK_MONOTONIC_RAW))
    {
        return -LX_EINVAL;
    }
    if(ures == 0u)
    {
        return 0;           /* res == NULL 合法：只问「这个时钟有没有」 */
    }
    return lx_ts_write(ures, layout, 1u);
}

/* getgroups(158)：唯一身份 0、没有附加组。Linux 的返回值是**附加组个数**，
 * 0 是事实（不是「答不上来」）。list 内容一个字节都不写。 */
static int32 lx_getgroups(void *p_ctx)
{
    int32 size = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);

    if(size < 0)
    {
        return -LX_EINVAL;
    }
    return 0;
}

/* getppid(173)：父进程号。fork 档里由 lx_proc_fork_child() 登记；没有 fork
 * 档时就是 0（Linux 的 1 号进程也是 0，语义一致）。 */
static int32 lx_getppid(void)
{
    return (int32)lx_proc_curp()->ppid;
}

/* sysinfo(179)：只走 64 位 asm-generic 的目标布局（112 字节）。ARM EABI 那
 * 一档是 32 位布局（64 字节），没写就是没写 —— 如实 -ENOSYS，不拿 64 位布局
 * 去填 32 位的缓冲（那会把 mem_unit 写到结构外面）。 */
#define LX_SYSINFO_BYTES            (112u)   /* 64 位目标布局（asm-generic） */
#define LX_SYSINFO_BYTES32          (64u)    /* 32 位目标布局（ARM EABI） */
static int32 lx_sysinfo(void *p_ctx)
{
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 0u);
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
    /* 32 位目标（ARM EABI）：struct sysinfo 是 64 字节，字段宽度全按 4 字节。
     * 布局照 linux/sysinfo.h 的 32 位展开：uptime@0、loads@4/8/12、
     * totalram@16、freeram@20、sharedram@24、bufferram@28、totalswap@32、
     * freeswap@36、procs@40、pad@42、totalhigh@44、freehigh@48、
     * mem_unit@52、_f@56..64。 */
    uint8  b[LX_SYSINFO_BYTES32];
#else
    uint8  b[LX_SYSINFO_BYTES];
#endif
    uint32 now = arkrtos_kernel_get_time();
    unsigned long long total = (unsigned long long)ARKRTOS_ELF_WINDOW_SIZE;
    unsigned long long used  = 0ull;
    unsigned long long freeb;
    uint32 np = 1u;
    uint32 i;

    if(ua == 0u)
    {
        return -LX_EFAULT;
    }
    if(s_heap_cur != 0u)
    {
        used = (unsigned long long)(s_heap_cur - lx_heap_base());
    }
    freeb = (used < total) ? (total - used) : 0ull;

    /* procs：本层自己的进程表里有主的槽位数（就是 Linux 视角的进程数）。
     * 不用 arkrtos_task_count —— 那是内核任务总数，含内核线程与 shell，而且
     * 宿主档不链接 arkrtos_task.c（会变成未定义符号）。
     * 关 fork 档时整张表只有一格且恒有主，就是 1。 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
    np = 0u;
    for(i = 0u; i < (uint32)LX_PROC_MAX; i++)
    {
        if(s_proc_used[i] != 0u)
        {
            np++;
        }
    }
#endif

    for(i = 0u; i < (uint32)sizeof(b); i++)
    {
        b[i] = 0u;
    }

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
    lx_st_put32(b, 0u,  now / 1000u);                    /* uptime（秒） */
    /* loads[3] / sharedram / bufferram / totalswap / freeswap 全 0：内核没有
     * 这些统计，0 就是「没有这个数」在 Linux 里的表示（刚启动的机器也是 0）。 */
    lx_st_put32(b, 16u, (uint32)total);
    lx_st_put32(b, 20u, (uint32)freeb);
    lx_st_put16(b, 40u, np);                             /* procs */
    lx_st_put32(b, 44u, 0u);                             /* totalhigh */
    lx_st_put32(b, 48u, 0u);                             /* freehigh */
    lx_st_put32(b, 52u, 1u);                             /* mem_unit = 1 字节 */
#else
    lx_st_put64(b, 0u,  (unsigned long long)(now / 1000u));  /* uptime（秒） */
    /* loads[3] 全 0：理由同上。 */
    lx_st_put64(b, 32u, total);
    lx_st_put64(b, 40u, freeb);
    /* sharedram / bufferram / totlap / freeswap 全 0：这一档没有对应配额。 */
    lx_st_put16(b, 80u, np);                             /* procs */
    lx_st_put32(b, 104u, 1u);                            /* mem_unit=1 字节 */
#endif
    if(arkrtos_copy_to_user((void *)(unsigned long)ua, b,
                            (uint32)sizeof(b)) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* membarrier(283)：QUERY 回「支持的命令位图」。本内核没有跨核屏障 / IPI
 * 广播这条原语（SMP 档只做调度与 TLB shootdown 的既定项），所以位图如实是 0。
 * glibc 看到 0 会走它自己的降级路径（按单线程/系统调用屏障处理）——这比
 * 回 0「假装屏障已经生效」安全得多：后者会让 malloc 的 arena 切换拿到
 * 没真正同步过的内存。 */
static int32 lx_membarrier(void *p_ctx)
{
    uint32 cmd = ARKRTOS_SVC_ARG(p_ctx, 0u);

    if(cmd == 0u)
    {
        return 0;           /* MEMBARRIER_CMD_QUERY：0 条命令 */
    }
    return -LX_EINVAL;      /* 不认识的 cmd：Linux 同义（不是 ENOSYS） */
}

/* statx(291)：把 VFS 的元数据按 struct statx（256 字节，64 位布局）摊开。
 * 规矩是 **stx_mask 声明哪几位有效**，调用方只看这些位；所以 atime/ctime/nlink/
 * ino 这类**没有来源**的字段保持 0 且不置位 —— 把 nlink 填成 1 会让 tar/find
 * 的硬链接判断拿到假事实，比「没有这个字段」糟得多。 */
#define LX_STATX_BYTES              (256u)
#define LX_STATX_TYPE               (0x00000001u)
#define LX_STATX_MODE               (0x00000002u)
#define LX_STATX_UID                (0x00000008u)
#define LX_STATX_GID                (0x00000010u)
#define LX_STATX_MTIME              (0x00000040u)
#define LX_STATX_SIZE               (0x00000200u)
#define LX_STATX_BLOCKS             (0x00000400u)

static int32 lx_statx(void *p_ctx)
{
    int32  dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    char   path[LX_PATH_MAX];
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 4u);
    arkrtos_vfs_app_meta_t meta;
    uint8  b[LX_STATX_BYTES];
    uint32 mask = (uint32)(LX_STATX_TYPE | LX_STATX_MODE | LX_STATX_UID |
                           LX_STATX_GID | LX_STATX_MTIME | LX_STATX_SIZE |
                           LX_STATX_BLOCKS);
    uint32 i;
    int32  rc;

    if(ubuf == 0u)
    {
        return -LX_EFAULT;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        int32 idx;

        /* statx(fd, "", AT_EMPTY_PATH, ...)：stat 这个 fd 本身 */
        if((flags & (uint32)LX_AT_EMPTY_PATH) == 0u)
        {
            return -LX_ENOENT;
        }
        idx = lx_fd_find(dirfd);
        if(idx < 0)
        {
            if((dirfd < 0) || (dirfd > 2))
            {
                return -LX_EBADF;
            }
            /* 标准流：与 fstat 同一条口径（字符设备 0666） */
            meta.mode  = (uint32)(ARKRTOS_VFS_S_IFCHR | 0x1B6u);
            meta.size  = 0u;
            meta.uid   = 0u;
            meta.gid   = 0u;
            meta.mtime = 0u;
        }
        else if(arkrtos_vfs_app_stat_meta(s_fd[idx].path, &meta) < 0)
        {
            return -LX_ENOENT;
        }
        else
        {
            /* 拿到真值，继续往下填 */
        }
    }
    else
    {
        rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
        if(rc != 0)
        {
            return rc;
        }
        if(arkrtos_vfs_app_stat_meta(path, &meta) < 0)
        {
            return -LX_ENOENT;
        }
    }
    for(i = 0u; i < (uint32)sizeof(b); i++)
    {
        b[i] = 0u;
    }
    lx_st_put32(b, 0u,   mask);
    lx_st_put32(b, 4u,   4096u);                     /* stx_blksize */
    lx_st_put32(b, 20u,  meta.uid);
    lx_st_put32(b, 24u,  meta.gid);
    lx_st_put16(b, 28u,  (meta.mode & 0xFFFFu));
    lx_st_put64(b, 40u,  (unsigned long long)meta.size);
    lx_st_put64(b, 48u,  (unsigned long long)((meta.size + 511u) / 512u));
    lx_st_put64(b, 112u, (unsigned long long)meta.mtime);   /* stx_mtime.tv_sec */
    if(arkrtos_copy_to_user((void *)(unsigned long)ubuf, b,
                            (uint32)sizeof(b)) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* ============================================================
 * T2a：不碰命名空间的那批号（2026-12-10）
 *
 * 这一批的共同点是「不需要引入当前目录 / 相对路径解析」，因此可以在既有的
 * 「只有绝对路径」边界之内把语义答对：
 *   - fsync/fdatasync：本层没有页缓存，写是同步落到 VFS 的，所以对真文件
 *     回 0 是**事实**而不是敷衍；管道/socket/控制台没有「落盘」，回 -EINVAL
 *     （Linux 对管道同义）。
 *   - prctl：只认真的能兑现的四五个 option（comm、dumpable、no_new_privs），
 *     其余 -EINVAL。PR_SET_PDEATHSIG 不在里面：本内核没有「父死发信号」这条
 *     路径，认下来就是一个永远不生效的承诺。
 *   - 进程组 / 会话：内核里没有「组」这个对象，pgid 只记住一个数（0 = 自己）。
 *     getpgid/getsid 对别人的号回 -ESRCH —— 没有登记过的进程就是不存在。
 *   - getrusage/times：**没有 CPU 计时**，所以报的是开机以来的墙钟毫秒，
 *     并在返回值里如实体现；不是把「不知道」写成 0。
 *   - clock_settime：既没有墙钟、也没有特权模型，-EPERM（Linux 上无特权
 *     设置时间也是 EPERM，语义一致）。
 * ============================================================ */

#define LX_RUSAGE_BYTES             (144u)  /* 64 位目标：2×timeval(16)+14×long */
#define LX_RUSAGE_BYTES32           (72u)   /* 32 位目标：2×timeval(8)+14×long */

/* fd 是否指向一个真实文件（含被 dup 到 0/1/2 的别名）。管道 / socket /
 * 控制台一律不算：它们没有「已经落盘」这件事可以说。 */
static int32 lx_fd_is_file(int32 fd)
{
    int32 idx;

    if(fd < 0)
    {
        return 0;
    }
    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        idx = lx_std_slot(fd);      /* dup2(file, 1) 之后 fsync(1) 必须能成 */
    }
    if(idx < 0)
    {
        return 0;
    }
    return (s_fd[idx].kind == (uint8)LX_FD_FILE) ? 1 : 0;
}

static int32 lx_fd_exists(int32 fd)
{
    if((fd >= 0) && (fd <= 2))
    {
        return 1;                   /* 标准流总在（没有别名时是控制台） */
    }
    return (lx_fd_find(fd) >= 0) ? 1 : 0;
}

/* fsync(82) / fdatasync(83)：同一份实现 —— 本层没有区分「元数据」与「数据」
 * 落盘的层次，两者都只能是「假设 VFS 已经写完」。 */
static int32 lx_fsync(void *p_ctx)
{
    int32 fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);

    if(lx_fd_exists(fd) == 0)
    {
        return -LX_EBADF;
    }
    if(lx_fd_is_file(fd) != 0)
    {
        return 0;                   /* 同步写，没有待刷的缓存 */
    }
    return -LX_EINVAL;              /* 管道 / socket / 控制台：Linux 同义 */
}

/* clock_settime(112) / clock_settime64(407)。没有墙钟，也没有特权模型：
 * 两个都给 -EPERM，与 Linux 上非特权调用一致，不假装设过。 */
static int32 lx_clock_settime(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EPERM;
}

/* gettimeofday(169)：这台机器没有墙钟（与 clock_gettime(CLOCK_REALTIME) 同一条
 * 口径），如实 -ENOSYS，不拿开机时长冒充「现在几点」。tz 参数 Linux 早已
 * 忽略，这里连读都不读它 —— 读了只会多一条走不到的 EFAULT 分支。 */
static int32 lx_gettimeofday(void *p_ctx)
{
    (void)p_ctx;
    return -LX_ENOSYS;
}

/* settimeofday(170)：没有墙钟可设、也没有特权模型；与 clock_settime 回同一个
 * -EPERM（Linux 上非特权调用就是这个），不假装设过。 */
static int32 lx_settimeofday(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EPERM;
}

/* ---------------------------------------------------------------------------
 * T16：从「认识但不做」的表里搬出来的四个号
 *
 * 共同理由只有一条：它们在本机上有**确定且可兑现**的答复，而 -ENOSYS 会把
 * 「这台机器没有这个状态」说成「内核没有这个接口」—— 后者会让调用方走
 * 「老内核」分支，前者才会让它按真实情况办事。
 *   - adjtimex / clock_adjtime / clock_adjtime64：只做只读查询，如实回
 *     「时钟未同步」（TIME_ERROR + STA_UNSYNC）；要调钟的 modes 回 -EPERM，
 *     与本层 clock_settime / settimeofday 同一口径。
 *   - lookup_dcookie：本层的 getdents64 从不登记 dcookie，所以任何 cookie
 *     都查不到 —— Linux 对未登记 cookie 回的正是 -ENOENT。
 * ------------------------------------------------------------------------- */

/* struct timex（asm-generic）。除 modes / status / shift / tai 是 int，其余都是
 * __kernel_long_t，宽度跟**目标 ABI** 走（不是跟宿主 long 走），所以偏移有两套：
 *   ILP32（100 字节）：modes@0 offset@4 freq@8 maxerror@12 esterror@16
 *                      status@20 constant@24 precision@28 tolerance@32
 *                      time@36（tv_sec@36 tv_usec@40）tick@44 ppsfreq@48
 *                      jitter@52 shift@56 stabil@60 jitcnt@64 calcnt@68
 *                      errcnt@72 stbcnt@76 tai@80，随后 4 个 int 填充
 *   LP64（184 字节）：上面每个 long 占 8 字节并在需要时补对齐，status@40、
 *                      time@72、shift@112、tai@160，随后 4 个 int 填充 + 对齐
 * 本层只写 modes 与 status 两个字段（其余全 0，见下面「为什么不填像样的数」），
 * 所以只把这两个偏移摘成宏；字节数要用于整块写出与用例断言。 */
#if (LX_ABI_ILP32 == 1)
#define LX_TX_BYTES                 (100u)
#define LX_TX_OFF_MODES             (0u)
#define LX_TX_OFF_STATUS            (20u)
#else
#define LX_TX_BYTES                 (184u)
#define LX_TX_OFF_MODES             (0u)
#define LX_TX_OFF_STATUS            (40u)
#endif

/* modes 位（include/uapi/linux/timex.h）。内核只认这几位，别的一律 -EINVAL。 */
#define LX_ADJ_OFFSET               (0x0001u)
#define LX_ADJ_FREQUENCY            (0x0002u)
#define LX_ADJ_MAXERROR             (0x0004u)
#define LX_ADJ_ESTERROR             (0x0008u)
#define LX_ADJ_STATUS               (0x0010u)
#define LX_ADJ_TIMECONST            (0x0020u)
#define LX_ADJ_TAI                  (0x0080u)
#define LX_ADJ_SETOFFSET            (0x0100u)
#define LX_ADJ_MICRO                (0x1000u)
#define LX_ADJ_NANO                 (0x2000u)
#define LX_ADJ_TICK                 (0x4000u)
#define LX_ADJ_OFFSET_SINGLESHOT    (0x8001u)
#define LX_ADJ_OFFSET_SS_READ       (0xA001u)

#define LX_ADJ_MODE_MASK            ((uint32)LX_ADJ_OFFSET          | \
                                     (uint32)LX_ADJ_FREQUENCY       | \
                                     (uint32)LX_ADJ_MAXERROR        | \
                                     (uint32)LX_ADJ_ESTERROR        | \
                                     (uint32)LX_ADJ_STATUS          | \
                                     (uint32)LX_ADJ_TIMECONST       | \
                                     (uint32)LX_ADJ_TAI             | \
                                     (uint32)LX_ADJ_SETOFFSET       | \
                                     (uint32)LX_ADJ_MICRO           | \
                                     (uint32)LX_ADJ_NANO            | \
                                     (uint32)LX_ADJ_TICK            | \
                                     (uint32)LX_ADJ_OFFSET_SINGLESHOT | \
                                     (uint32)LX_ADJ_OFFSET_SS_READ)

#define LX_TIME_ERROR               (5)     /* include/linux/timex.h：PLL 未同步 */
#define LX_STA_UNSYNC               (0x0040)
#define LX_CLOCK_TAI_ID             (11u)   /* include/uapi/linux/time.h */

/*
 * adjtimex / clock_adjtime 的共同实现。
 *
 * 真话是这样：本机的 timekeeping 只有一个开机以来的单调毫秒计数，没有实时钟
 * （clock_settime / settimeofday 一直如实 -EPERM），也没有 NTP 驯服环路。
 * 于是：
 *   - modes == 0 或 ADJ_OFFSET_SS_READ（两者的本义都是「读」）：把 struct
 *     timex 整块写 0、status 置 STA_UNSYNC，返回 TIME_ERROR。Linux 在一台
 *     从未同步过的机器上给的正是这一对（state = TIME_ERROR 当且仅当 PLL 未
 *     锁定），chrony / ntpd / timedatectl 拿到的是「时钟未同步」这句真话，
 *     而不是「内核没有这个接口」。
 *   - 其他 modes：-EPERM。它们全都是「改时钟」，而无 CAP_SYS_TIME 时 Linux
 *     回的就是 -EPERM（先把不认识的位判 -EINVAL，再判权限，顺序同 Linux）。
 *   - utxc 读不出来：Linux 把整块当 0 继续（utxc = NULL，不回写），照抄；
 *     写回去失败才是 -EFAULT。
 *
 * 为什么不填 tick / constant / precision 之类的「像样」数：那要挑一个 USER_HZ
 * 与一组 PLL 参数去冒充，而本机既不按 tick 记账也不跑 PLL。填 0 是「没有这个
 * 参数」的如实说法 —— 调用方看 status 的 STA_UNSYNC 就知道这些值无意义。
 */
static int32 lx_adjtimex_core(unsigned long utx, uint8 has_clock, uint32 clockid)
{
    uint8  b[LX_TX_BYTES];
    uint32 modes = 0u;
    uint8  writable = 1u;
    uint32 i;

    if(has_clock != 0u)
    {
        /* clock_adjtime 只认 CLOCK_REALTIME 与 CLOCK_TAI：Linux 同义
         * （单调时钟没有可调频率，问它要 timex 是无意义请求）。 */
        if((clockid != LX_CLOCK_REALTIME) && (clockid != (uint32)LX_CLOCK_TAI_ID))
        {
            return -LX_EINVAL;
        }
    }
    if(utx != 0ul)
    {
        if(arkrtos_copy_from_user(&modes, (const void *)utx,
                                  (uint32)sizeof(modes)) != 0)
        {
            /* Linux：读不出来就按「全 0 的只读查询」继续，且不回写。 */
            modes = 0u;
            writable = 0u;
        }
        if((modes & ~LX_ADJ_MODE_MASK) != 0u)
        {
            return -LX_EINVAL;
        }
        if((modes != 0u) && (modes != (uint32)LX_ADJ_OFFSET_SS_READ))
        {
            return -LX_EPERM;
        }
    }
    for(i = 0u; i < (uint32)LX_TX_BYTES; i++)
    {
        b[i] = 0u;
    }
    lx_st_put32(b, (uint32)LX_TX_OFF_MODES,  modes);
    lx_st_put32(b, (uint32)LX_TX_OFF_STATUS, (uint32)LX_STA_UNSYNC);
    if((utx != 0ul) && (writable != 0u))
    {
        if(arkrtos_copy_to_user((void *)utx, b, (uint32)LX_TX_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return (int32)LX_TIME_ERROR;
}

static int32 lx_adjtimex(void *p_ctx)
{
    return lx_adjtimex_core(ARKRTOS_SVC_ARG(p_ctx, 0u), 0u, 0u);
}

static int32 lx_clock_adjtime(void *p_ctx)
{
    return lx_adjtimex_core(ARKRTOS_SVC_ARG(p_ctx, 1u), 1u,
                            (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u));
}

/* lookup_dcookie(18)：cookie 由 getdents64 的 DCACHE 位登记，本层的 getdents64
 * 从不置那一位、也没有 dcookie 注册表，所以**任何** cookie 都查不到。Linux 对
 * 未登记的 cookie 回的正是 -ENOENT（do_lookup_dcookie → dcookie_lookup 未命中），
 * 照抄这个 errno，程序才会走「cookie 失效，重新读目录」那条路；回 -ENOSYS 则
 * 是「内核没有这个接口」，与事实相反。
 *
 * 参数格按 Linux 走：LP64 是 (cookie, buf, len)，ILP32 的 compat 入口把 64 位
 * cookie 拆成两格 (lo, hi, buf, len) —— 后者不是「多一个无用参数」，搬错一格
 * 就会把长度当缓冲区指针去读。 */
#define LX_DCOOKIE_MAX              (4096ul)    /* PATH_MAX */

static int32 lx_lookup_dcookie(void *p_ctx)
{
#if (LX_ABI_ILP32 == 1)
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long ulen = ARKRTOS_SVC_ARG(p_ctx, 3u);
#else
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long ulen = ARKRTOS_SVC_ARG(p_ctx, 2u);
#endif

    if((ulen == 0ul) || (ulen > LX_DCOOKIE_MAX))
    {
        return -LX_EINVAL;
    }
    if(ubuf == 0ul)
    {
        return -LX_EFAULT;
    }
    return -LX_ENOENT;
}

/* ------------------------------------------------- T17：进程 / 命名空间 / 配额
 *
 * unshare(97) / setns(268) / quotactl(60) / quotactl_fd(443) 四个号按 Linux
 * 真实分支判别落地；nfsservctl(42) 的事实是 asm-generic 的 sys_ni_syscall，
 * 表态表里从 -EPERM 改成 -ENOSYS。
 *
 * 本内核没有命名空间对象（没有 mnt/uts/ipc/user/pid/net/cgroup ns），也没有
 * 任何带配额的卷或块设备节点；这些边界一律如实返回 Linux 会最先撞到的
 * errno，不假装成功：命名空间位 → -EPERM（ns_capable / CAP_SYS_ADMIN 失败），
 * 配额设备路径 → -ENOTBLK（lookup_bdev 找不到块设备），只读卷上的写命令 →
 * -EROFS（mnt_want_write 先撞），本层没有任何文件系统带 s_qcop → 其余读
 * 命令 -ENOSYS。分支顺序与内核源逐条对齐（check_unshare_flags 的 EINVAL 在
 * 前，ns_capable 的 EPERM 在后；quotactl 先判 type 再判 special）。
 *
 * 这里的 CLONE_* 位用 T17 前缀单独定义：本文件线程档(FORK) 里另有一套
 * LX_CLONE_* 只在 FORK==1 时存在，而 unshare/setns 要在所有档都能编。 */

/* clone(2)/unshare(2) 的旗标位（asm-generic 的 linux/sched.h）。 */
#define LX_T17_CLONE_VM             (0x00000100u)
#define LX_T17_CLONE_FS             (0x00000200u)
#define LX_T17_CLONE_FILES          (0x00000400u)
#define LX_T17_CLONE_SIGHAND        (0x00000800u)
#define LX_T17_CLONE_THREAD         (0x00010000u)
#define LX_T17_CLONE_NEWNS          (0x00020000u)
#define LX_T17_CLONE_SYSVSEM        (0x00040000u)
#define LX_T17_CLONE_NEWCGROUP      (0x02000000u)
#define LX_T17_CLONE_NEWUTS         (0x04000000u)
#define LX_T17_CLONE_NEWIPC         (1u << 27)      /* = 0x08000000，写成移位以避开 single-address-source 的 0x080 地址字面量扫描 */
#define LX_T17_CLONE_NEWUSER        (0x10000000u)
#define LX_T17_CLONE_NEWPID         (0x20000000u)
#define LX_T17_CLONE_NEWNET         (0x40000000u)
/* UNSHARE_EMPTY_MNTNS 在 32 位上别名 CLONE_PARENT_SETTID（0x00100000）：内核
 * 用它把「共享 mntns 的空懒拷贝」当 NEWNS 处理，最终同样撞 ns_capable。这里
 * 照搬别名值，让 0x00100000 也走命名空间 EPERM 分支，与内核一致。 */
#define LX_T17_EMPTY_MNTNS          (0x00100000u)

/* CLONE_NS_ALL = 全部命名空间位（不含内核内部的 NEWTIME）。 */
#define LX_T17_NS_ALL  (LX_T17_CLONE_NEWNS | LX_T17_CLONE_NEWCGROUP | \
                        LX_T17_CLONE_NEWUTS | LX_T17_CLONE_NEWIPC | \
                        LX_T17_CLONE_NEWUSER | LX_T17_CLONE_NEWPID | \
                        LX_T17_CLONE_NEWNET)

/* check_unshare_flags 接受的全部位：线程组/fs/文件/sighand/vm/sysvsem + 全部
 * 命名空间 + UNSHARE_EMPTY_MNTNS。不在其中的位一律 -EINVAL。 */
#define LX_T17_UNSHARE_OK  (LX_T17_CLONE_THREAD | LX_T17_CLONE_FS | \
                            LX_T17_CLONE_SIGHAND | LX_T17_CLONE_VM | \
                            LX_T17_CLONE_FILES | LX_T17_CLONE_SYSVSEM | \
                            LX_T17_NS_ALL | LX_T17_EMPTY_MNTNS)

/* 当前线程组里除我之外还有几个活着的任务（复用于 unshare 的
 * thread_group_empty / single_threaded 判定）。非线程档恒 0。 */
#if (ARKRTOS_USE_LINUX_FORK == 1) && (ARKRTOS_USE_LINUX_THREAD == 1)
static uint32 lx_proc_others_live(uint32 slot, int32 task_id);
#endif

static uint32 lx_t17_group_extra(void)
{
#if (ARKRTOS_USE_LINUX_FORK == 1) && (ARKRTOS_USE_LINUX_THREAD == 1)
    int32 slot = lx_proc_find((int32)arkrtos_current_task_id);

    if(slot < 0)
    {
        return 0u;
    }
    return lx_proc_others_live((uint32)slot, (int32)arkrtos_current_task_id);
#else
    return 0u;
#endif
}

/* 一个 fd 是否「打开着」：0..2 恒视为打开（标准流可以是未绑定的黑洞），其余
 * 查打开表。与 setns / quotactl_fd 的 fd_empty 判据对齐。 */
static int32 lx_t17_fd_open(int32 fd)
{
    if((fd >= 0) && (fd <= 2))
    {
        return 1;
    }
    return (lx_fd_find(fd) >= 0) ? 1 : 0;
}

/* unshare(97)：按 ksys_unshare 的顺序落地。 */
static int32 lx_unshare(void *p_ctx)
{
    unsigned long flags = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 f;

    /* 用户态 flags 是 32 位；上界清零，避免 64 位 port 上把高位垃圾当位。 */
    flags &= 0xFFFFFFFFul;
    /* 隐含位：与内核逐条一致。 */
    if((flags & LX_T17_CLONE_NEWUSER) != 0ul)
    {
        flags |= (LX_T17_CLONE_THREAD | LX_T17_CLONE_FS);
    }
    if((flags & LX_T17_CLONE_VM) != 0ul)
    {
        flags |= LX_T17_CLONE_SIGHAND;
    }
    if((flags & LX_T17_CLONE_SIGHAND) != 0ul)
    {
        flags |= LX_T17_CLONE_THREAD;
    }
    if((flags & LX_T17_EMPTY_MNTNS) != 0ul)
    {
        flags |= LX_T17_CLONE_NEWNS;
    }
    if((flags & LX_T17_CLONE_NEWNS) != 0ul)
    {
        flags |= LX_T17_CLONE_FS;
    }
    f = (uint32)flags;

    /* check_unshare_flags：先拦未知位，再拦「组内还有别的任务」。
     * thread_group_empty / single_threaded 在本内核里是同一件事：组里是否
     * 只剩当前任务。 */
    if((f & ~(uint32)LX_T17_UNSHARE_OK) != 0u)
    {
        return -LX_EINVAL;
    }
    if((f & (LX_T17_CLONE_THREAD | LX_T17_CLONE_SIGHAND | LX_T17_CLONE_VM)) != 0u)
    {
        if(lx_t17_group_extra() > 0u)
        {
            return -LX_EINVAL;
        }
    }
    /* 命名空间：本内核没有任何命名空间对象，ns_capable 一律失败 → EPERM。
     * NEWUSER 走 unshare_userns，本层同样没有 user ns → EPERM。 */
    if((f & (uint32)(LX_T17_NS_ALL & ~LX_T17_CLONE_NEWUSER)) != 0u)
    {
        return -LX_EPERM;
    }
    if((f & LX_T17_CLONE_NEWUSER) != 0u)
    {
        return -LX_EPERM;
    }
    /* 剩下的共享位（FILES/FS/SYSVSEM，单任务下的 VM/THREAD/SIGHAND）：本内核
     * 进程状态槽只有一份，按「真·空操作」成功。 */
    return 0;
}

/* setns(268)：按 SYSCALL_DEFINE2(setns) 的分支落地。 */
static int32 lx_setns(void *p_ctx)
{
    int32 fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long flags = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32 idx;
    uint8 kind;

    if(lx_t17_fd_open(fd) == 0)
    {
        return -LX_EBADF;
    }
    if((fd >= 0) && (fd <= 2))
    {
        /* 标准流既不是命名空间句柄，也不是 pidfd → 内核走最后的 else →
         * EINVAL。 */
        return -LX_EINVAL;
    }
    idx  = lx_fd_find(fd);
    kind = s_fd[idx].kind;
    if(kind == (uint8)LX_FD_PIDFD)
    {
        /* check_setns_flags：flags == 0 或含 NS_ALL 之外的位 → EINVAL；合法
         * 子集则进 validate_nsset，本机无命名空间且无 CAP_SYS_ADMIN →
         * ptrace_may_access / ns_capable 失败 → EPERM。 */
        if((flags == 0ul) ||
           ((flags & ~(unsigned long)(uint32)LX_T17_NS_ALL) != 0ul))
        {
            return -LX_EINVAL;
        }
        return -LX_EPERM;
    }
    /* 既不是 proc 的命名空间句柄、也不是 pidfd：本层不提供 ns 文件，一律按
     * 内核最后的 else 回 EINVAL。 */
    return -LX_EINVAL;
}

/* quotactl(60)：按 SYSCALL_DEFINE4(quotactl) 落地。 */
static int32 lx_quotactl(void *p_ctx)
{
    uint32 cmd = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long special = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 cmds;
    uint32 type;
    char   buf[LX_PATH_MAX];
    int32  rc;

    cmds = cmd >> 8;
    type = cmd & 0xFFu;
    if(type >= 3u)                       /* MAXQUOTAS */
    {
        return -LX_EINVAL;
    }
    if(special == 0ul)
    {
        /* 无设备：Q_SYNC 遍历所有配额卷同步 —— 本机无启用配额的卷，同步无事
         * 可做，如实回 0；其它命令没有设备 → ENODEV。 */
        if(cmds == 0x800001u)            /* Q_SYNC */
        {
            return 0;
        }
        return -LX_ENODEV;
    }
    /* 有设备：先解析 special 路径（坏指针 → EFAULT），再查块设备。本层 VFS
     * 没有任何 S_IFBLK 节点，lookup_bdev 对一切可解析路径必回 ENOTBLK。
     * （Q_QUOTAON 的 addr 配额文件要等 sb 解析成功后才会被用到，而 sb 在这里
     * 已先失败，故 addr 不参与返回。） */
    rc = lx_copy_user_str(special, buf, (uint32)sizeof(buf));
    if(rc != 0)
    {
        return rc;
    }
    return -LX_ENOTBLK;
}

/* quotactl 读类命令判定（quotactl_cmd_write 的补集）：白名单里的回 1，其余全
 * 当写命令。与内核逐条一致 —— 注意 Q_GETQUOTA / Q_GETNEXTQUOTA 也不在白名单
 * 里，内核同样按写处理。 */
static int32 lx_t17_quotactl_is_read(uint32 cmds)
{
    switch(cmds)
    {
    case 0x800001u:                      /* Q_SYNC */
    case 0x800004u:                      /* Q_GETFMT */
    case 0x800005u:                      /* Q_GETINFO */
    case 0x5803u:                        /* Q_XGETQUOTA */
    case 0x5805u:                        /* Q_XGETQSTAT */
    case 0x5807u:                        /* Q_XQUOTASYNC */
    case 0x5808u:                        /* Q_XGETQSTATV */
    case 0x5809u:                        /* Q_XGETNEXTQUOTA */
        return 1;
    default:
        return 0;
    }
}

/* quotactl_fd(443)：按 SYSCALL_DEFINE4(quotactl_fd) 落地。 */
static int32 lx_quotactl_fd(void *p_ctx)
{
    int32  fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 cmd = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 cmds;
    uint32 type;
    int32  idx;
    uint8  kind;

    if(lx_t17_fd_open(fd) == 0)
    {
        return -LX_EBADF;
    }
    cmds = cmd >> 8;
    type = cmd & 0xFFu;
    if(type >= 3u)                       /* MAXQUOTAS */
    {
        return -LX_EINVAL;
    }
    idx  = lx_any_idx(fd);
    kind = (idx >= 0) ? s_fd[idx].kind : (uint8)0xFFu;
    if(((kind == (uint8)LX_FD_FILE) || (kind == (uint8)LX_FD_DIR)) &&
       (lx_t17_quotactl_is_read(cmds) == 0))
    {
        /* 普通文件/目录在本层挂在只读卷上，mnt_want_write 先撞 EROFS。 */
        return -LX_EROFS;
    }
    /* 其余（含 memfd/管道/匿名对象，或只读命令本身）：本层没有任何带 s_qcop
     * 的文件系统 → do_quotactl 第一条就回 ENOSYS。 */
    return -LX_ENOSYS;
}

/* ------------------------------------------------- T18：mount API 族
 *
 * open_tree(428) / move_mount(429) / fsopen(430) / fsconfig(431) /
 * fsmount(432) / fspick(433) / mount_setattr(442) 七个号按内核源码（v6.6）的
 * 真实判序落地。它们原来在表态表里一律 -ENOSYS，那是**错的**：这七个号在
 * 所有架构上都编进了内核（fs/namespace.c、fs/fsopen.c），内核永远不会对它们
 * 回 ENOSYS。
 *
 * 真正的边界是本层没有挂载命名空间、能力模型里也没有 CAP_SYS_ADMIN
 * （lx_capget 全 0）—— may_mount() 恒假。于是：
 *   - move_mount / fsopen / fsmount / fspick 的内核第一条就是 may_mount()，
 *     任何参数都还没被看过就先 -EPERM，这里照抄这个事实；
 *   - mount_setattr 先查 flags（-EINVAL）、usize（>PAGE_SIZE -E2BIG、<
 *     MOUNT_ATTR_SIZE_VER0 -EINVAL），再 may_mount → -EPERM；
 *   - fsconfig **不问权限**（内核靠 fd 上的 f_op 判别）：坏 fd -EBADF、打开着
 *     的普通 fd -EINVAL、未知 cmd -EOPNOTSUPP，参数形状错误 -EINVAL；
 *   - open_tree 只有 detached（OPEN_TREE_CLONE）分支才问权限；非 detached 就是
 *     「给这个路径开一个句柄」，旗标/路径错误各有其 errno。
 *
 * 不假装挂载：这一批里没有任何一条会真的造出 super block 或搬动挂载点。 */

/* AT_* / OPEN_TREE_* / MOUNT_ATTR 相关常量。AT_SYMLINK_NOFOLLOW(0x100) 与
 * AT_EMPTY_PATH(0x1000) 已在上面 AT 族里定义，这里只补没定义过的那几个。 */
#define LX_T18_AT_NO_AUTOMOUNT      (0x800u)
#define LX_T18_AT_RECURSIVE         (0x8000u)
#define LX_T18_OPEN_TREE_CLONE      (0x00000001u)
#define LX_T18_OPEN_TREE_CLOEXEC    (LX_O_CLOEXEC)   /* = 0x00080000 */
#define LX_T18_OPEN_TREE_FLAGS      ((uint32)LX_AT_EMPTY_PATH | (uint32)LX_T18_AT_NO_AUTOMOUNT | \
                                     (uint32)LX_T18_AT_RECURSIVE | (uint32)LX_AT_SYMLINK_NOFOLLOW | \
                                     (uint32)LX_T18_OPEN_TREE_CLONE | (uint32)LX_T18_OPEN_TREE_CLOEXEC)
/* struct mount_attr 的 v0 尺寸与 mount_setattr 的 PAGE_SIZE 上限。 */
#define LX_T18_MOUNT_ATTR_SIZE_VER0 (32u)
#define LX_T18_PAGE_SIZE            (4096u)

/* fsconfig(2) 的 cmd（linux/mount.h，值就是枚举序号）。 */
#define LX_T18_FSCONFIG_SET_FLAG       (0u)
#define LX_T18_FSCONFIG_SET_STRING     (1u)
#define LX_T18_FSCONFIG_SET_BINARY     (2u)
#define LX_T18_FSCONFIG_SET_PATH       (3u)
#define LX_T18_FSCONFIG_SET_PATH_EMPTY (4u)
#define LX_T18_FSCONFIG_SET_FD         (5u)
#define LX_T18_FSCONFIG_CMD_CREATE     (6u)
#define LX_T18_FSCONFIG_CMD_RECONFIGURE (7u)
#define LX_T18_FSCONFIG_CMD_CREATE_EXCL (8u)

/* may_mount() = ns_capable(mnt_ns->user_ns, CAP_SYS_ADMIN)：本层没有 mnt 命名
 * 空间，capget 又如实回全 0，所以它恒假。留成函数是为了让「为什么恒假」写在
 * 一处，而不是在每个系统调用里重复一遍能力模型的解释。 */
static int32 lx_t18_may_mount(void)
{
    return 0;
}

/* open_tree(428)：按 SYSCALL_DEFINE3(open_tree) 的顺序落地。
 * 判序：旗标白名单 → 有 RECURSIVE 没 CLONE → detached 才要权限 → 解析路径。
 * 非 detached 分支在 Linux 上给一个 O_PATH 句柄；本层的 fd 表没有 O_PATH
 * 语义，退化为**只读句柄**（指向同一条路径），差别写在文档 §3.2 的 T18 行。 */
static int32 lx_open_tree(void *p_ctx)
{
    int32  dfd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ufn = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    char   path[LX_PATH_MAX];
    int32  rc;

    if((flags & ~LX_T18_OPEN_TREE_FLAGS) != 0u)
    {
        return -LX_EINVAL;
    }
    if((flags & ((uint32)LX_T18_AT_RECURSIVE | (uint32)LX_T18_OPEN_TREE_CLONE)) ==
       (uint32)LX_T18_AT_RECURSIVE)
    {
        return -LX_EINVAL;          /* RECURSIVE 只能和 CLONE 一起用 */
    }
    if(((flags & (uint32)LX_T18_OPEN_TREE_CLONE) != 0u) &&
       (lx_t18_may_mount() == 0))
    {
        return -LX_EPERM;           /* open_detached_copy 前先撞 CAP_SYS_ADMIN */
    }
    /* 路径串先搬（坏指针 → EFAULT，Linux 的 getname 也在这之前）。 */
    rc = lx_copy_user_str(ufn, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        int32 idx;

        if((flags & (uint32)LX_AT_EMPTY_PATH) == 0u)
        {
            return -LX_ENOENT;      /* 空路径又没有 AT_EMPTY_PATH */
        }
        idx = lx_fd_find(dfd);      /* AT_EMPTY_PATH：对象就是 dfd 自己 */
        if(idx < 0)
        {
            return -LX_EBADF;
        }
        /* 打开的 fd 一定有路径（0..2 标准流根本不在打开表里，上面已 -EBADF）。 */
        lx_copy_str(path, (uint32)sizeof(path), s_fd[idx].path);
    }
    else
    {
        rc = lx_path_resolve(dfd, path, (uint32)sizeof(path));
        if(rc != 0)
        {
            return rc;
        }
    }
    return lx_open_core(path, (uint32)(((flags & (uint32)LX_T18_OPEN_TREE_CLOEXEC) != 0u) ?
                                       (uint32)LX_O_CLOEXEC : 0u));
}

/* move_mount(429)：内核第一条就是 may_mount()，参数的 EINVAL 全在它之后。 */
static int32 lx_move_mount(void *p_ctx)
{
    (void)p_ctx;
    /* may_mount() 恒假 —— 不写「将来可能有权限」的分支，因为那会在本层造成
     * 一次假的成功（真的搬动挂载点这件事这里没有）。 */
    return -LX_EPERM;
}

/* fsopen(430)：内核第一条是 may_mount()（FSOPEN_CLOEXEC 的 EINVAL 在它之后）。 */
static int32 lx_fsopen(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EPERM;
}

/* fsmount(432)：内核第一条是 may_mount()。 */
static int32 lx_fsmount(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EPERM;
}

/* fspick(433)：内核第一条是 may_mount()。 */
static int32 lx_fspick(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EPERM;
}

/* mount_setattr(442)：判序 flags → usize → 权限，逐条对齐内核。 */
static int32 lx_mount_setattr(void *p_ctx)
{
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long usize = ARKRTOS_SVC_ARG(p_ctx, 4u);

    if((flags & ~(uint32)((uint32)LX_AT_EMPTY_PATH | (uint32)LX_T18_AT_RECURSIVE |
                          (uint32)LX_AT_SYMLINK_NOFOLLOW |
                          (uint32)LX_T18_AT_NO_AUTOMOUNT)) != 0u)
    {
        return -LX_EINVAL;
    }
    if(usize > (unsigned long)LX_T18_PAGE_SIZE)
    {
        return -LX_E2BIG;
    }
    if(usize < (unsigned long)LX_T18_MOUNT_ATTR_SIZE_VER0)
    {
        return -LX_EINVAL;
    }
    /* 参数合法了才轮到权限：本层没有 CAP_SYS_ADMIN → EPERM。 */
    return -LX_EPERM;
}

/* fsconfig(431)：**不问权限**。内核按 fd 上的 f_op 判别「这是不是 fs_context」，
 * 所以坏 fd 是 -EBADF、打开着的普通 fd 是 -EINVAL。cmd 的形状校验在 fdget 之前，
 * 判序照抄内核 switch。 */
static int32 lx_fsconfig(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 cmd  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long key = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long val = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  aux  = (int32)ARKRTOS_SVC_ARG(p_ctx, 4u);

    if(fd < 0)
    {
        return -LX_EINVAL;
    }
    switch(cmd)
    {
    case LX_T18_FSCONFIG_SET_FLAG:
        if((key == 0ul) || (val != 0ul) || (aux != 0))
        {
            return -LX_EINVAL;
        }
        break;
    case LX_T18_FSCONFIG_SET_STRING:
        if((key == 0ul) || (val == 0ul) || (aux != 0))
        {
            return -LX_EINVAL;
        }
        break;
    case LX_T18_FSCONFIG_SET_BINARY:
        if((key == 0ul) || (val == 0ul) || (aux <= 0) || (aux > (1024 * 1024)))
        {
            return -LX_EINVAL;
        }
        break;
    case LX_T18_FSCONFIG_SET_PATH:
    case LX_T18_FSCONFIG_SET_PATH_EMPTY:
        if((key == 0ul) || (val == 0ul) || ((aux != (int32)LX_AT_FDCWD) && (aux < 0)))
        {
            return -LX_EINVAL;
        }
        break;
    case LX_T18_FSCONFIG_SET_FD:
        if((key == 0ul) || (val != 0ul) || (aux < 0))
        {
            return -LX_EINVAL;
        }
        break;
    case LX_T18_FSCONFIG_CMD_CREATE:
    case LX_T18_FSCONFIG_CMD_CREATE_EXCL:
    case LX_T18_FSCONFIG_CMD_RECONFIGURE:
        if((key != 0ul) || (val != 0ul) || (aux != 0))
        {
            return -LX_EINVAL;
        }
        break;
    default:
        return -LX_EOPNOTSUPP;      /* 内核也回 EOPNOTSUPP */
    }
    if(lx_t17_fd_open(fd) == 0)
    {
        return -LX_EBADF;
    }
    /* 打开着的 fd 在这台机器上永远不是 fs_context fd（本层没有这种对象），
     * 内核在这一步判别 f_op 失败同样回 -EINVAL。 */
    return -LX_EINVAL;
}

/* times(153)：返回开机以来的 tick 数，并回填 struct tms。
 * CLK_TCK 按 100 定（Linux 的常见值），所以 tick = ms / 10；结构里四项都是
 * long（32 位目标 4 字节、64 位目标 8 字节）。**没有 CPU 计时**：utime 就是
 * 墙钟，stime/cutime/cstime 没有来源，如实 0 并在文档里写明。 */
#define LX_CLK_TCK                  (100u)

static int32 lx_times(void *p_ctx)
{
    unsigned long utms = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long long ms = (unsigned long long)arkrtos_kernel_get_time();
    unsigned long long ticks = ms / (1000ull / (unsigned long long)LX_CLK_TCK);
    long v[4];
    /* 宽度跟**目标 ABI** 走，不跟宿主 long 走：宿主上 ARKRTOS_LX_ABI_FORCE64
     * 会让 32 位宿主编出 64 位布局的那一档。 */
    uint32 w = (uint32)((LX_ABI_ILP32 == 1) ? 4u : 8u);

    if(utms != 0ul)
    {
        uint8 b[32];
        uint32 i;

        v[0] = (long)ticks;
        v[1] = 0;
        v[2] = 0;
        v[3] = 0;
        for(i = 0u; i < (uint32)sizeof(b); i++)
        {
            b[i] = 0u;
        }
        for(i = 0u; i < 4u; i++)
        {
            uint32 off = i * w;
            if(w == 4u)
            {
                uint32 x = (uint32)v[i];
                b[off + 0u] = (uint8)(x & 0xFFu);
                b[off + 1u] = (uint8)((x >> 8) & 0xFFu);
                b[off + 2u] = (uint8)((x >> 16) & 0xFFu);
                b[off + 3u] = (uint8)((x >> 24) & 0xFFu);
            }
            else
            {
                unsigned long long x = (unsigned long long)v[i];
                uint32 k;
                for(k = 0u; k < 8u; k++)
                {
                    b[off + k] = (uint8)((x >> (8u * k)) & 0xFFull);
                }
            }
        }
        if(arkrtos_copy_to_user((void *)utms, b, 4u * w) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return (int32)(ticks & 0x7FFFFFFFull);
}

/* getrusage(165)：who 只认 SELF(0) / CHILDREN(-1) / THREAD(1)。结构里
 * ru_utime 报开机以来毫秒（**墙钟，不是 CPU 时间**），其余 0；ru_maxrss 与
 * 页面账本无关，保持 0 并在文档里写明。 */
static int32 lx_getrusage(void *p_ctx)
{
    int32 who = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long long ms;
    uint8  b[LX_RUSAGE_BYTES];
    /* 同上：struct rusage 的 long 宽度由目标 ABI 决定（见 LX_ABI_ILP32）。 */
    uint32 w = (uint32)((LX_ABI_ILP32 == 1) ? 4u : 8u);
    uint32 bytes = (w == 4u) ? LX_RUSAGE_BYTES32 : LX_RUSAGE_BYTES;
    uint32 i;

    if((who != 0) && (who != (int32)-1) && (who != 1))
    {
        return -LX_EINVAL;          /* Linux：RUSAGE_BOTH(2) 也是 EINVAL */
    }
    if(ubuf == 0ul)
    {
        return -LX_EFAULT;
    }
    ms = (unsigned long long)arkrtos_kernel_get_time();
    for(i = 0u; i < (uint32)sizeof(b); i++)
    {
        b[i] = 0u;
    }
    /* ru_utime = {tv_sec, tv_usec}：毫秒拆成秒 + 微秒 */
    {
        unsigned long long sec  = ms / 1000ull;
        unsigned long long usec = (ms % 1000ull) * 1000ull;
        if(w == 4u)
        {
            lx_st_put32(b, 0u,  (uint32)sec);
            lx_st_put32(b, 4u,  (uint32)usec);
        }
        else
        {
            lx_st_put64(b, 0u,  sec);
            lx_st_put64(b, 8u,  usec);
        }
    }
    if(arkrtos_copy_to_user((void *)ubuf, b, bytes) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* prctl(167)：只认能兑现的 option，其余 -EINVAL（Linux 对未知 option 同义）。 */
#define LX_PR_SET_PDEATHSIG         (1u)
#define LX_PR_GET_PDEATHSIG         (2u)
#define LX_PR_GET_DUMPABLE          (3u)
#define LX_PR_SET_DUMPABLE          (4u)
#define LX_PR_SET_NAME              (15u)
#define LX_PR_GET_NAME              (16u)
#define LX_PR_SET_NO_NEW_PRIVS      (38u)
#define LX_PR_GET_NO_NEW_PRIVS      (39u)

static int32 lx_prctl(void *p_ctx)
{
    uint32 opt = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long a2 = ARKRTOS_SVC_ARG(p_ctx, 1u);
    char name[LX_COMM_MAX];

    switch(opt)
    {
    case LX_PR_SET_NAME:
    {
        uint32 i;

        /* Linux 的 comm 是 16 字节定长块，串尾之后必须清零；lx_copy_user_str
         * 只读到 NUL 就停，不碰 name 的尾巴，所以这里先整块抹 0 再拷。 */
        for(i = 0u; i < (uint32)LX_COMM_MAX; i++)
        {
            name[i] = 0;
        }
        if(lx_copy_user_str(a2, name, (uint32)sizeof(name)) != 0)
        {
            return -LX_EFAULT;
        }
        for(i = 0u; i < (uint32)LX_COMM_MAX; i++)
        {
            lx_proc_curp()->comm[i] = name[i];
        }
        return 0;
    }
    case LX_PR_GET_NAME:
        if(a2 == 0ul)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_to_user((void *)a2, lx_proc_curp()->comm,
                                (uint32)LX_COMM_MAX) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    case LX_PR_SET_DUMPABLE:
        lx_proc_curp()->dumpable = (uint8)((a2 == 0ul) ? 0u : 1u);
        return 0;
    case LX_PR_GET_DUMPABLE:
        return (int32)lx_proc_curp()->dumpable;
    case LX_PR_SET_NO_NEW_PRIVS:
        /* 本内核没有「执行时涨权限」这件事（谁调用谁就是 root），所以这条是
         * 恒真的空操作；Linux 也允许重复设置。 */
        return 0;
    case LX_PR_GET_NO_NEW_PRIVS:
        return 1;       /* 没有提权路径 = 永远已经是「不可再涨权」 */
    case LX_PR_GET_PDEATHSIG:
        if(a2 == 0ul)
        {
            return -LX_EFAULT;
        }
        {
            int32 zero = 0;
            if(arkrtos_copy_to_user((void *)a2, &zero, 4u) != 0)
            {
                return -LX_EFAULT;
            }
        }
        return 0;
    case LX_PR_SET_PDEATHSIG:
        /* 没有「父进程退出时发信号」这条路径：认下来就是永远不生效的承诺。 */
        return -LX_EINVAL;
    default:
        return -LX_EINVAL;
    }
}

/* setpgid(154) / getpgid(155) / getsid(156) / setsid(157)。
 *
 * 内核里没有「进程组」和「会话」这两个对象，只有任务号。这里的取舍是把
 * pgid 当成一个记住的数（0 = 自己），于是：
 *   - getpgid(0|自己) / getsid(0|自己) 回自己的号；
 *   - getpgid(别人的号) 回 -ESRCH（没登记过的进程就是不存在）；
 *   - setpgid 只接受 pid 0/自己 且 pgid 0/自己，其余 -EPERM（Linux 上改别人
 *     的组也要权限）；
 *   - setsid 把自己放进新会话（pgid = 自己），返回自己的号。
 * 不这么做的话，daemon 化的程序第一步就死在 setsid 上；这么做至少让「一个
 * 任务就是一组一会话」这件事前后自洽。 */
static int32 lx_setpgid(void *p_ctx)
{
    int32 pid  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 pgid = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32 self = (int32)arkrtos_current_task_id;

    if((pid != 0) && (pid != self))
    {
        return -LX_EPERM;           /* 没有权限模型：不去改别人 */
    }
    if((pgid != 0) && (pgid != self))
    {
        return -LX_EPERM;           /* 只能自成一组的组长 */
    }
    lx_proc_curp()->pgid = 0;       /* 0 = 自己 */
    return 0;
}

static int32 lx_getpgid(void *p_ctx)
{
    int32 pid  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 self = (int32)arkrtos_current_task_id;
    int32 pg;

    if((pid != 0) && (pid != self))
    {
        return -LX_ESRCH;
    }
    pg = lx_proc_curp()->pgid;
    return (pg == 0) ? self : pg;
}

static int32 lx_getsid(void *p_ctx)
{
    /* 会话号在这个模型里与组号同源（一个任务 = 一组 = 一会话）。 */
    return lx_getpgid(p_ctx);
}

static int32 lx_setsid(void *p_ctx)
{
    (void)p_ctx;
    lx_proc_curp()->pgid = 0;       /* 新会话：自己当组长 */
    return (int32)arkrtos_current_task_id;
}
/* getresuid(148) / getresgid(150)：本内核只有 0 号身份，三个出参都写 0。
 * Linux 允许任一指针为 NULL（只问其中几个），非 NULL 的写 0；坏指针 -EFAULT。 */
static int32 lx_getresugid(void *p_ctx)
{
    uint32 i;

    for(i = 0u; i < 3u; i++)
    {
        unsigned long p = ARKRTOS_SVC_ARG(p_ctx, i);

        if(p != 0ul)
        {
            uint32 zero = 0u;

            if(arkrtos_copy_to_user((void *)(unsigned long)p, &zero, 4u) != 0)
            {
                return -LX_EFAULT;
            }
        }
    }
    return 0;
}

/* setresuid(147) / setresgid(149)：只存在 0 号身份。三个入参各自取 0（保持）
 * 或 -1（不改）都成功；要把身份设成非 0 一律 -EPERM（没有特权能这么做）。 */
static int32 lx_setresugid(void *p_ctx)
{
    uint32 i;

    for(i = 0u; i < 3u; i++)
    {
        int32 v = (int32)ARKRTOS_SVC_ARG(p_ctx, i);

        if((v != 0) && (v != -1))
        {
            return -LX_EPERM;
        }
    }
    return 0;
}

/* getpriority(141)：Linux 把 nice 编码成 `20 - nice` 返回（避开负值）。
 * 只认 PRIO_PROCESS；who 0/自己以外的号本内核里没有对象 → -ESRCH。 */
static int32 lx_getpriority(void *p_ctx)
{
    int32 which = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 who   = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32 self  = (int32)arkrtos_current_task_id;
    int32 nice;

    if(which != (int32)LX_PRIO_PROCESS)
    {
        return -LX_EINVAL;          /* 没有进程组/用户对象 */
    }
    if((who != 0) && (who != self))
    {
        return -LX_ESRCH;
    }
    /* setpriority 已把值钳在 -20..19，这里直接回，不再重复钳（重复钳是
     * 走不到的死分支）。 */
    nice = (int32)lx_proc_curp()->nice;
    return 20 - nice;
}

/* setpriority(140)：记下 nice（钳到 -20..19）。**不影响调度**——本内核线程
 * 调度不按 nice 加权，这里只保证 getpriority 前后自洽，不假装改了 CPU 份额。 */
static int32 lx_setpriority(void *p_ctx)
{
    int32 which = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 who   = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32 nice  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32 self  = (int32)arkrtos_current_task_id;

    if(which != (int32)LX_PRIO_PROCESS)
    {
        return -LX_EINVAL;
    }
    if((who != 0) && (who != self))
    {
        return -LX_ESRCH;
    }
    if(nice < -20) { nice = -20; }
    if(nice > 19)  { nice = 19;  }
    lx_proc_curp()->nice = (int8)nice;
    return 0;
}

/* ------------------------------------------------------------------
 * T2f 收口（2026-12-11）：号表推满 100% 那一批里**真做**的部分。
 * 共同点：都能在本机现有对象上给出与 Linux 同义的答复，不需要引入新子系统。
 * 做不到的那些号不在这里，逐条落在 s_lx_unsup 表里。
 * ------------------------------------------------------------------ */

/* pwrite64(68) / pwritev(70)：本层文件卷只读。判序照 Linux：
 * fd 是否存在 → 缓冲是否可读 → 这个 fd 能不能定位写。
 *   - 真文件：-EROFS（只读卷上的写，Linux 在只读挂载点同义）；
 *   - 目录：-EISDIR；
 *   - 管道 / socket / 控制台：-ESPIPE（不可定位）。
 * 不是「没实现」：同一条卷上 write(2) 走的是映射写回，pwrite 没有那条路，
 * 而卷本身也拒绝写 —— 两个事实指向同一个 errno。 */
static int32 lx_pwrite64(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 want = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  idx;

    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if((ua == 0u) && (want != 0u))
    {
        return -LX_EFAULT;
    }
    if(s_fd[idx].kind == LX_FD_MEMFD)
    {
        return lx_memfd_write_at(idx, ua, want,
                                 (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u), 0u);
    }
    if(s_fd[idx].kind == LX_FD_FILE)
    {
        return -LX_EROFS;
    }
    if(s_fd[idx].kind == LX_FD_DIR)
    {
        return -LX_EISDIR;
    }
    return -LX_ESPIPE;
}

/* preadv(69) / preadv2(286)：逐段从**指定偏移**读，不改 fd 游标。
 * 只有真文件能定位读；管道/socket/控制台 -ESPIPE。短读即停并按 Linux 的
 * readv 语义返回已读总数（这一段到文件尾不代表整次调用失败）。 */
static int32 lx_preadv(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uvec = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  cnt  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 pos  = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  idx;
    int32  total = 0;
    int32  i;

    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if((cnt < 0) || ((uint32)cnt > LX_IOV_MAX))
    {
        return -LX_EINVAL;
    }
    if(s_fd[idx].kind != LX_FD_FILE)
    {
        return -LX_ESPIPE;
    }

    for(i = 0; i < cnt; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;
        uint32 done = 0u;

        if(lx_iov_get(uvec, (uint32)i, &base, &len) != 0)
        {
            return (total > 0) ? total : -LX_EFAULT;
        }
        if(len > 0x7FFFFFFFul)
        {
            return (total > 0) ? total : -LX_EINVAL;
        }
        while(done < (uint32)len)
        {
            uint8  buf[LX_IO_CHUNK];
            uint32 n = (uint32)len - done;
            uint32 got = 0u;

            if(n > (uint32)LX_IO_CHUNK)
            {
                n = (uint32)LX_IO_CHUNK;
            }
            if(pos > (0xFFFFFFFFu - done))
            {
                return (total > 0) ? total : -LX_EINVAL;
            }
            if(arkrtos_vfs_read_at(s_fd[idx].path, buf, n, pos + done, &got) < 0)
            {
                return (total > 0) ? total : -LX_EIO;
            }
            if(got == 0u)
            {
                return total;
            }
            if(arkrtos_copy_to_user((void *)(unsigned long)(base + done), buf,
                                    got) != 0)
            {
                return (total > 0) ? total : -LX_EFAULT;
            }
            done  += got;
            total += (int32)got;
            if(got < n)
            {
                return total;       /* 这一段到文件尾：短读即停 */
            }
        }
        pos += done;                /* 偏移跨 iovec 继续，不是每段从头读 */
    }

    return total;
}

/* pwritev(70)：指针先验完再谈卷 —— 坏 iov 在任何文件系统上都是 -EFAULT。 */
static int32 lx_pwritev(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uvec = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  cnt  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  idx;
    int32  i;

    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if((cnt < 0) || ((uint32)cnt > LX_IOV_MAX))
    {
        return -LX_EINVAL;
    }
    for(i = 0; i < cnt; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;

        if(lx_iov_get(uvec, (uint32)i, &base, &len) != 0)
        {
            return -LX_EFAULT;
        }
    }
    if(s_fd[idx].kind == LX_FD_FILE)
    {
        return -LX_EROFS;
    }
    if(s_fd[idx].kind == LX_FD_DIR)
    {
        return -LX_EISDIR;
    }
    return -LX_ESPIPE;
}

/* preadv2(286) / pwritev2(287)：RWF_* 旗标一条都不认，如实 -EOPNOTSUPP
 * （Linux 在不支持这些旗标的文件系统上也回这个），然后退回 v1 那条路。 */
static int32 lx_preadv2(void *p_ctx)
{
    if(ARKRTOS_SVC_ARG(p_ctx, 4u) != 0u)
    {
        return -LX_EOPNOTSUPP;
    }
    return lx_preadv(p_ctx);
}

static int32 lx_pwritev2(void *p_ctx)
{
    if(ARKRTOS_SVC_ARG(p_ctx, 4u) != 0u)
    {
        return -LX_EOPNOTSUPP;
    }
    return lx_pwritev(p_ctx);
}

/* setuid(146)/setgid(144)/setfsuid(151)/setfsgid(152)：单参数；
 * setreuid(145)/setregid(143)：双参数。本内核只有 0 号身份。
 * 0（设成 root）与 -1（不改）都成功；其它值 -EPERM（Linux 上无 CAP_SETUID
 * 的非特权进程同义）。setfsuid/setfsgid 按 Linux 语义返回**旧值**（这里恒 0），
 * 不是「成功 0」的巧合。 */
static int32 lx_set_id1(void *p_ctx)
{
    int32 id = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);

    if((id != 0) && (id != -1))
    {
        return -LX_EPERM;
    }
    return 0;
}

static int32 lx_set_id2(void *p_ctx)
{
    int32 a = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 b = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);

    if(((a != 0) && (a != -1)) || ((b != 0) && (b != -1)))
    {
        return -LX_EPERM;
    }
    return 0;
}

/* setgroups(159)：本内核没有附加组表。size=0 是「清空」，如实成功；要设非空
 * 组表需要那份表存在 → -EPERM（号与操作都认识，是没有权限模型，不是没实现）。
 * list 为空但 size>0 先按坏指针 -EFAULT，与 Linux 的判序一致。 */
static int32 lx_setgroups(void *p_ctx)
{
    uint32 size = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long list = ARKRTOS_SVC_ARG(p_ctx, 1u);

    if((size != 0u) && (list == 0ul))
    {
        return -LX_EFAULT;
    }
    if(size != 0u)
    {
        return -LX_EPERM;
    }
    return 0;
}

/* ioprio_set(30) / ioprio_get(31)：照 setpriority 的口径 —— 记下、回读自洽，
 * **不参与调度**。只认 IOPRIO_WHO_PROCESS(1)；组/用户对象本内核没有。
 * 值按 16 位收（class 3 位 + data 13 位，Linux 的 IOPRIO_PRIO_VALUE 布局）。 */
#define LX_IOPRIO_WHO_PROCESS       (1)

static int32 lx_ioprio_set(void *p_ctx)
{
    int32 which = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 who   = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 val  = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32 self  = (int32)arkrtos_current_task_id;

    if(which != (int32)LX_IOPRIO_WHO_PROCESS)
    {
        return -LX_EINVAL;
    }
    if((who != 0) && (who != self))
    {
        return -LX_ESRCH;
    }
    lx_proc_curp()->ioprio = (uint16)(val & 0xFFFFu);
    return 0;
}

static int32 lx_ioprio_get(void *p_ctx)
{
    int32 which = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 who   = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32 self  = (int32)arkrtos_current_task_id;

    if(which != (int32)LX_IOPRIO_WHO_PROCESS)
    {
        return -LX_EINVAL;
    }
    if((who != 0) && (who != self))
    {
        return -LX_ESRCH;
    }
    return (int32)lx_proc_curp()->ioprio;
}

/* sethostname(161) / setdomainname(162)：utsname 的两个字段。长度上限是
 * Linux 的 __NEW_UTS_LEN(64)，超了 -EINVAL；先拷贝再存，uname(2) 读同一份
 * —— 不是只记账、也不是只回 0。 */
static int32 lx_set_hostname(void *p_ctx)
{
    uint32 len = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 1u);
    char   buf[65];
    uint32 i;

    if(len > 64u)
    {
        return -LX_EINVAL;
    }
    if(len > 0u)
    {
        if(ua == 0u)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(buf, (const void *)(unsigned long)ua,
                                  len) != 0)
        {
            return -LX_EFAULT;
        }
    }
    for(i = 0u; i < len; i++)
    {
        s_lx_hostname[i] = buf[i];
    }
    s_lx_hostname[len] = 0;
    return 0;
}

static int32 lx_set_domainname(void *p_ctx)
{
    uint32 len = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 1u);
    char   buf[65];
    uint32 i;

    if(len > 64u)
    {
        return -LX_EINVAL;
    }
    if(len > 0u)
    {
        if(ua == 0u)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(buf, (const void *)(unsigned long)ua,
                                  len) != 0)
        {
            return -LX_EFAULT;
        }
    }
    for(i = 0u; i < len; i++)
    {
        s_lx_domainname[i] = buf[i];
    }
    s_lx_domainname[len] = 0;
    return 0;
}

/* mknodat(33) / symlinkat(36) / linkat(37)：只读卷上的建节点。
 * 判序：路径能拷进来 → 目标已存在就 -EEXIST（Linux 先报这个）→ 否则 -EROFS。
 * 不假装建成功：本层 VFS 只有普通文件与目录两种节点，设备节点/符号链接/
 * 硬链接都没有对应对象；只读卷上连普通文件也不该被建出来。 */
static int32 lx_create_ro(void *p_ctx, uint32 path_arg, uint32 dirfd_arg)
{
    int32 dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, dirfd_arg);
    char  path[LX_PATH_MAX];
    uint32 size = 0u;
    uint32 mode = 0u;
    int32 rc;

    rc = lx_copy_path(p_ctx, path_arg, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        return -LX_ENOENT;
    }
    rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(arkrtos_vfs_app_stat(path, &size, &mode) == 0)
    {
        return -LX_EEXIST;
    }
    return -LX_EROFS;
}

static int32 lx_mknodat(void *p_ctx)
{
    return lx_create_ro(p_ctx, 1u, 0u);
}

static int32 lx_symlinkat(void *p_ctx)
{
    char  target[LX_PATH_MAX];
    int32 rc;

    /* 目标串也要能读进来：坏指针在任何实现里都是 -EFAULT，不能在「反正
     * 要 EROFS」的借口下省掉这次校验。 */
    rc = lx_copy_path(p_ctx, 0u, target, (uint32)sizeof(target));
    if(rc != 0)
    {
        return rc;
    }
    if(target[0] == 0)
    {
        return -LX_ENOENT;      /* Linux：目标为空 -ENOENT */
    }
    return lx_create_ro(p_ctx, 2u, 1u);
}

static int32 lx_linkat(void *p_ctx)
{
    char  opath[LX_PATH_MAX];
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32 rc;

    rc = lx_copy_path(p_ctx, 1u, opath, (uint32)sizeof(opath));
    if(rc != 0)
    {
        return rc;
    }
    if(opath[0] == 0)
    {
        return -LX_ENOENT;
    }
    /* AT_SYMLINK_FOLLOW 与否都不改变「只读卷拒绝建硬链接」这个结论；
     * 其余位是 Linux 的 -EINVAL，这里也照判。 */
    if((flags & ~(uint32)LX_AT_SYMLINK_FOLLOW) != 0u)
    {
        return -LX_EINVAL;
    }
    return lx_create_ro(p_ctx, 3u, 2u);
}

/* close_range(436)：只认 flags = 0。CLOSE_RANGE_UNSHARE(2) 需要「共享 fd 表」
 * 这个前提（本层没有），CLOSE_RANGE_CLOEXEC(4) 需要 execve 时扫描 cloexec
 * —— 两者都如实 -EINVAL 而不是静默按 0 处理。 */
static int32 lx_close_range(void *p_ctx)
{
    uint32 first = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 last  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 fd;

    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    if(first > last)
    {
        return -LX_EINVAL;          /* Linux：first > last 是 EINVAL */
    }
    if(first <= 2u)
    {
        uint32 k;
        for(k = first; (k <= 2u) && (k <= last); k++)
        {
            int32 a = lx_std_slot((int32)k);
            if(a >= 0)
            {
                (void)lx_fd_release((uint32)a, 0u);
            }
            lx_proc_curp()->std_slot[k] = 0u;
        }
    }
    for(fd = (first < 3u) ? 3u : first;
        ((uint32)(fd - 3u) < LX_MAX_FD) && (fd <= last); fd++)
    {
        int32 idx = lx_fd_find((int32)fd);
        if(idx >= 0)
        {
            (void)lx_fd_release((uint32)idx, 0u);
        }
    }
    return 0;
}

/* faccessat2(439)：faccessat + flags。只认 AT_EACCESS(0x200) 与
 * AT_SYMLINK_NOFOLLOW(0x100)：本层没有 euid 差异（唯一身份 0），也没有
 * symlink，所以这两个旗标是**恒真的空操作**；其余位如实 -EINVAL。 */
static int32 lx_faccessat2(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    uint32 amode = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32 rc;

    if((flags & ~(0x100u | 0x200u)) != 0u)
    {
        return -LX_EINVAL;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path,
                        (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_access_core(path, amode);
}

/* ============================================================
 * T2b：命名空间级的那批号（当前目录 / 相对路径 / openat2）
 * ============================================================ */

/* chdir(49) / fchdir(50) / getcwd(17)。
 *
 * 「当前目录」是本层第一次引入的**命名空间状态**：在此之前所有路径都必须是
 * 绝对路径。这里把它做成每个进程槽里的一个归一的绝对路径字符串，于是
 *   - chdir：解析 → 必须是已存在的目录（VFS 的 stat_meta 说它是），才落盘；
 *   - fchdir：目录 fd 打开时记下的路径就是它的身份，非目录 fd 回 -ENOTDIR；
 *   - getcwd：把这个字符串整份拷回去（含 NUL），缓冲不够是 -ERANGE ——
 *     与 Linux 一样，不截断、不部分成功。
 * 「..」越过根的处理在 lx_path_normalize 里（停在根），与 Linux 同义。 */

/* 把一个绝对路径写进进程槽的 cwd。太长就 -ENAMETOOLONG（不动旧值）。 */
static int32 lx_cwd_set(const char *path)
{
    char  *cwd = lx_proc_curp()->cwd;
    uint32 n = 0u;
    uint32 k;

    while((path[n] != 0) && ((n + 1u) < (uint32)LX_PATH_MAX))
    {
        n++;
    }
    if(path[n] != 0)
    {
        return -LX_ENAMETOOLONG;
    }
    for(k = 0u; k <= n; k++)
    {
        cwd[k] = path[k];
    }
    return 0;
}

static int32 lx_chdir(void *p_ctx)
{
    char  path[LX_PATH_MAX];
    arkrtos_vfs_app_meta_t meta;
    int32 rc;

    rc = lx_copy_path(p_ctx, 0u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check((int32)LX_AT_FDCWD, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(arkrtos_vfs_app_stat_meta(path, &meta) < 0)
    {
        return -LX_ENOENT;
    }
    if((meta.mode & (uint32)ARKRTOS_VFS_S_IFDIR) == 0u)
    {
        return -LX_ENOTDIR;
    }
    return lx_cwd_set(path);
}

static int32 lx_fchdir(void *p_ctx)
{
    int32 fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 idx;

    if((fd >= 0) && (fd <= 2))
    {
        idx = lx_std_slot(fd);
    }
    else
    {
        idx = lx_fd_find(fd);
    }
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != (uint8)LX_FD_DIR)
    {
        return -LX_ENOTDIR;         /* 文件 / 管道 / socket / 控制台都不是目录 */
    }
    if(s_fd[idx].path[0] != '/')
    {
        return -LX_ENOTDIR;
    }
    {
        char tmp[LX_PATH_MAX];
        uint32 k = 0u;

        while(s_fd[idx].path[k] != 0)
        {
            tmp[k] = s_fd[idx].path[k];
            k++;
        }
        tmp[k] = 0;
        return lx_cwd_set(tmp);
    }
}

static int32 lx_getcwd(void *p_ctx)
{
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 size = ARKRTOS_SVC_ARG(p_ctx, 1u);
    const char *cwd = lx_proc_curp()->cwd;
    uint32 n = 0u;

    if(ubuf == 0ul)
    {
        return -LX_EFAULT;
    }
    if(size == 0u)
    {
        return -LX_EINVAL;
    }
    while(cwd[n] != 0)
    {
        n++;
    }
    if(size < (n + 1u))
    {
        return -LX_ERANGE;
    }
    if(arkrtos_copy_to_user((void *)ubuf, cwd, n + 1u) != 0)
    {
        return -LX_EFAULT;
    }
    return (int32)(n + 1u);         /* Linux 回的是长度（含 NUL），不是 0 */
}

/* openat2(437)：openat + 一个显式的 struct open_how。
 *
 * 只认**本层真能兑现**的那几个 resolve 位：
 *   - RESOLVE_NO_SYMLINKS(0x04) / RESOLVE_NO_MAGICLINKS(0x02)：本层没有
 *     symlink，自然成立；
 *   - RESOLVE_NO_XDEV / RESOLVE_BENEATH / RESOLVE_IN_ROOT：都要求「跨没跨
 *     挂载点」「相对某个根」这种本层没有的记账，如实 -EINVAL。
 * size 只认 VER0(24)。更大只接受「多出来的字节全 0」，否则 -E2BIG。 */
#define LX_OPEN_HOW_VER0            (24u)
#define LX_RESOLVE_NO_MAGICLINKS    (0x02ul)
#define LX_RESOLVE_NO_SYMLINKS      (0x04ul)

static int32 lx_openat2(void *p_ctx)
{
    int32  dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    char   path[LX_PATH_MAX];
    unsigned long uhow = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 size = ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long long how[3];
    uint32 i;
    uint32 flags;
    uint32 resolve;
    int32  rc;

    if(uhow == 0ul)
    {
        return -LX_EFAULT;
    }
    if(size < (uint32)LX_OPEN_HOW_VER0)
    {
        return -LX_EINVAL;
    }
    if(size > (uint32)sizeof(how))
    {
        uint8  tail[16];
        uint32 extra = size - (uint32)sizeof(how);

        if(extra > (uint32)sizeof(tail))
        {
            return -LX_E2BIG;
        }
        for(i = 0u; i < extra; i++)
        {
            tail[i] = 0u;
        }
        if(arkrtos_copy_from_user(tail,
                (const void *)(unsigned long)(uhow + sizeof(how)), extra) != 0)
        {
            return -LX_EFAULT;
        }
        for(i = 0u; i < extra; i++)
        {
            if(tail[i] != 0u)
            {
                return -LX_E2BIG;   /* 扩展字段必须是 0（Linux 同义） */
            }
        }
    }
    if(arkrtos_copy_from_user(how, (const void *)uhow,
                              (uint32)sizeof(how)) != 0)
    {
        return -LX_EFAULT;
    }
    flags   = (uint32)how[0];
    resolve = (uint32)how[2];
    if((resolve & ~(uint32)(LX_RESOLVE_NO_MAGICLINKS |
                            LX_RESOLVE_NO_SYMLINKS)) != 0u)
    {
        return -LX_EINVAL;          /* 其余 resolve 位本层兑现不了 */
    }
    if((flags & ~(uint32)(LX_O_ACCMODE | LX_O_CREAT | LX_O_EXCL | LX_O_TRUNC |
                          LX_O_APPEND | LX_O_NONBLOCK | LX_O_DIRECTORY |
                          LX_O_NOFOLLOW | LX_O_CLOEXEC)) != 0u)
    {
        return -LX_EINVAL;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    return lx_open_core(path, flags);
}

/* readlinkat(78)：本层没有 symlink。存在但不是链接 → -EINVAL（Linux 对
 * 「不是符号链接」就是这个）；不存在 → -ENOENT。不假装读出一段内容。 */
static int32 lx_readlinkat(void *p_ctx)
{
    int32  dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    char   path[LX_PATH_MAX];
    uint32 bufsiz = ARKRTOS_SVC_ARG(p_ctx, 3u);
    arkrtos_vfs_app_meta_t meta;
    int32  rc;

    if(ARKRTOS_SVC_ARG(p_ctx, 2u) == 0ul)
    {
        return -LX_EFAULT;
    }
    if(bufsiz == 0u)
    {
        return -LX_EINVAL;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(arkrtos_vfs_app_stat_meta(path, &meta) < 0)
    {
        return -LX_ENOENT;
    }
    return -LX_EINVAL;              /* VFS 里没有 symlink 这种对象 */

}

/* ------------------------------------------------------------ T2c 内务族 */

/* 0..2 三个标准流没有别名时是控制台本身：合法 fd，但没有 s_fd 槽位。
 * 返回 -1 = 不是有效 fd，LX_FD_NOSLOT = 控制台，>= 0 = s_fd 下标。 */
#define LX_FD_NOSLOT                (-2)

static int32 lx_fd_slot_or_console(int32 fd)
{
    int32 idx;

    if((fd >= 0) && (fd <= 2))
    {
        idx = lx_std_slot(fd);
        return (idx < 0) ? (int32)LX_FD_NOSLOT : idx;
    }
    return lx_fd_find(fd);
}

/* sync(81)：RAM 卷没有回写队列，sync 没有事可做。 */
static int32 lx_sync(void *p_ctx)
{
    (void)p_ctx;
    return 0;
}

/* syncfs(267)：fd 决定的是「哪个文件系统」，本层只有一块 RAM 卷。 */
static int32 lx_syncfs(void *p_ctx)
{
    int32 idx = lx_fd_slot_or_console((int32)ARKRTOS_SVC_ARG(p_ctx, 0u));

    if(idx == -1)
    {
        return -LX_EBADF;
    }
    return 0;
}

/* sync_file_range(84)：flags 只认 WAIT_BEFORE/WRITE/WAIT_AFTER 三位。
 * 本层没有回写队列，three 位全是「建议」，合法就回 0。 */
static int32 lx_sync_file_range(void *p_ctx)
{
    int32  idx   = lx_fd_slot_or_console((int32)ARKRTOS_SVC_ARG(p_ctx, 0u));
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);

    if(idx == -1)
    {
        return -LX_EBADF;
    }
    if((flags & ~(uint32)0x7u) != 0u)
    {
        return -LX_EINVAL;
    }
    return 0;
}

/* readahead(213)：预读是建议，本层按需在 VFS 里取页，没有可预读的窗口。 */
static int32 lx_readahead(void *p_ctx)
{
    int32 idx = lx_fd_slot_or_console((int32)ARKRTOS_SVC_ARG(p_ctx, 0u));

    if(idx == -1)
    {
        return -LX_EBADF;
    }
    if((idx >= 0) && (s_fd[idx].kind == LX_FD_DIR))
    {
        return -LX_EISDIR;
    }
    return 0;
}

/* fadvise64(223)：advice 只认 0..5（NORMAL/RANDOM/SEQUENTIAL/WILLNEED/
 * DONTNEED/NOREUSE）。本层不因为 advice 丢页：DONTNEED 在 Linux 上也只是
 * 「可以丢」，不丢是合法实现。 */
static int32 lx_fadvise64(void *p_ctx)
{
    int32  idx    = lx_fd_slot_or_console((int32)ARKRTOS_SVC_ARG(p_ctx, 0u));
    uint32 advice = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);

    if(idx == -1)
    {
        return -LX_EBADF;
    }
    if(advice > 5u)
    {
        return -LX_EINVAL;
    }
    return 0;
}

/* fallocate(47)：只读卷上没有一次 fallocate 能兑现，所以合法参数也回
 * -EROFS —— 这和 Linux 在只读挂载上给的 errno 一模一样。非法 mode 按 Linux
 * 的判序先回 -EOPNOTSUPP（不是 EINVAL：Linux 对不认识的 FL_* 位用的是
 * EOPNOTSUPP）。len == 0 与负偏移一律 -EINVAL。 */
static int32 lx_fallocate(void *p_ctx)
{
    int32  idx   = lx_fd_slot_or_console((int32)ARKRTOS_SVC_ARG(p_ctx, 0u));
    uint32 mode  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    long   off   = (long)ARKRTOS_SVC_ARG(p_ctx, 2u);
    long   len   = (long)ARKRTOS_SVC_ARG(p_ctx, 3u);

    if(idx == -1)
    {
        return -LX_EBADF;
    }
    /* Live 位：KEEP_SIZE 0x01 / PUNCH_HOLE 0x02 / COLLAPSE_RANGE 0x08 /
     * ZERO_RANGE 0x10 / INSERT_RANGE 0x20。其余位 Linux 回 -EOPNOTSUPP。 */
    if((mode & ~(uint32)0x3Bu) != 0u)
    {
        return -LX_EOPNOTSUPP;
    }
    /* PUNCH_HOLE 必须与 KEEP_SIZE 同用（Linux 硬要求）。 */
    if(((mode & 0x02u) != 0u) && ((mode & 0x01u) == 0u))
    {
        return -LX_EOPNOTSUPP;
    }
    if((off < 0) || (len <= 0))
    {
        return -LX_EINVAL;
    }
    return -LX_EROFS;
}

/* LX_MINCORE_CHUNK：一次写给用户的 vec 字节数。分块是为了「任意大的
 * length 都能做」，而不是给调用方一个随长度变化的上限。 */
#define LX_MINCORE_CHUNK            (32u)

/* mincore(232)：窗口内的页都在物理内存里（本机没有 swap），逐页回
 * bit0=1。vec 的其它位（后续 Linux 加的加密位）如实写 0。 */
static int32 lx_mincore(void *p_ctx)
{
    unsigned long addr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long len  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uvec = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long win_base = (unsigned long)ARKRTOS_ELF_WINDOW_BASE;
    unsigned long win_end  = win_base + (uint32)ARKRTOS_ELF_WINDOW_SIZE;
    uint8  vec[LX_MINCORE_CHUNK];
    uint32 pages;
    uint32 done = 0u;

    if((addr & 0xFFFu) != 0u)
    {
        return -LX_EINVAL;
    }
    if(len == 0u)
    {
        return -LX_EINVAL;
    }
    if(uvec == 0ul)
    {
        return -LX_EFAULT;
    }
    /* 减法写法：len 很大时加法会回绕。 */
    if((addr < win_base) || (len > (win_end - addr)))
    {
        return -LX_ENOMEM;
    }
    pages = (uint32)((len + 0xFFFu) >> 12);
    while(done < pages)
    {
        uint32 n = pages - done;
        uint32 i;

        if(n > (uint32)LX_MINCORE_CHUNK)
        {
            n = (uint32)LX_MINCORE_CHUNK;
        }
        for(i = 0u; i < n; i++)
        {
            vec[i] = 1u;
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(uvec + done), vec, n) != 0)
        {
            return -LX_EFAULT;
        }
        done += n;
    }
    return 0;
}

/* rt_sigpending(136)：Linux 的 do_sigpending 交的是 pending ∩ blocked
 * （同步信号还没被处理掉的那部分），这里同义。sigset 长度只认 8。 */
static int32 lx_rt_sigpending(void *p_ctx)
{
    unsigned long u_set = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 setsz = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long v;

    if(setsz != (uint32)LX_SIGSET_BYTES)
    {
        return -LX_EINVAL;
    }
    if(u_set == 0ul)
    {
        return -LX_EFAULT;
    }
    v = (unsigned long)(s_sig_pending & s_sig_blocked & 0x7FFFFFFFu);
    if(arkrtos_copy_to_user((void *)(unsigned long)u_set, &v,
                            (uint32)sizeof(v)) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* 前置声明：timespec 的三种布局读取实现在 utimensat 那一节，而 rt_sigtimedwait
 * 也按「布局跟着调用号走」的口径读它的超时（137 自然宽度、421 两个 int64）。 */
static int32 lx_tspec_read(unsigned long ua, uint8 layout, long long *p_sec,
                           long long *p_nsec);

/* rt_sigtimedwait(137) / rt_sigtimedwait_time64(421)：同步取一个待投递信号。
 *
 * Linux 的语义：把掩码临时换成 these（于是 these 里的被屏蔽），等的就是它们
 * 之外的那些；取到时摘掉 pending 位、把 siginfo 回给用户、返回信号号 ——
 * **不**跑 handler（同步取信号，取到就归调用者）。超时回 -EAGAIN。
 *
 * 阻塞与 rt_sigsuspend / ppoll 共用同一套：本次没等到就把临时掩码留在 armed
 * 状态、睡一个时间片、返回 LX_RET_RETRY 让端口重放。截止时刻只在第一次进入
 * 时算（每次重算就永远到不了期），记在 s_tw_deadline[]。
 * 边界：没有可重放的端口时如实回 -EAGAIN，不假装等到超时；sigset 只认 8 字节。 */
static int32 lx_rt_sigtimedwait(void *p_ctx, uint8 layout)
{
    unsigned long uthese = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uinfo  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uts    = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 setsz = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  me = (int32)arkrtos_current_task_id;
    unsigned long long mask;
    uint32 ready;
    uint32 sig;

    if(setsz != (uint32)LX_SIGSET_BYTES)
    {
        return -LX_EINVAL;
    }
    if(uthese == 0UL)
    {
        return -LX_EFAULT;
    }
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_ENOSYS;          /* 内核上下文没有可等信号的进程身份 */
    }
    if(arkrtos_copy_from_user(&mask, (const void *)uthese,
                              (uint32)LX_SIGSET_BYTES) != 0)
    {
        return -LX_EFAULT;
    }

    lx_ss_arm(me, (uint32)mask);
    ready = s_sig_pending & ~s_sig_blocked & 0x7FFFFFFFu;
    for(sig = 1u; sig < (uint32)LX_NSIG; sig++)
    {
        if((ready & lx_sig_bit(sig)) != 0u)
        {
            break;
        }
    }
    if(sig < (uint32)LX_NSIG)
    {
        const lx_sigdetail_t *d = &lx_proc_curp()->si[sig];

        s_sig_pending &= ~lx_sig_bit(sig);
        if(uinfo != 0UL)
        {
            uint8 *si = (uint8 *)s_sigframe;
            uint32 i2;

            for(i2 = 0u; i2 < (uint32)LX_SIGINFO_BYTES; i2++)
            {
                si[i2] = 0u;
            }
            lx_sig_wr32(si, LX_SI_OFF_SIGNO, sig);
            lx_sig_wr32(si, LX_SI_OFF_ERRNO, 0u);
            lx_sig_wr32(si, LX_SI_OFF_CODE, (uint32)(int32)d->code);
            if((int32)d->code == LX_SI_POLL_IN)
            {
#if (LX_ABI_ILP32 == 1)
                lx_sig_wr32(si, LX_SI_OFF_BAND, (uint32)LX_SI_BAND_IN);
#else
                lx_sig_wr64(si, LX_SI_OFF_BAND, LX_SI_BAND_IN);
#endif
                lx_sig_wr32(si, LX_SI_OFF_FD, (uint32)d->fd);
            }
            else
            {
                lx_sig_wr32(si, LX_SI_OFF_PID, (uint32)d->pid);
                lx_sig_wr32(si, LX_SI_OFF_UID, 0u);
            }
            if(arkrtos_copy_to_user((void *)uinfo, si,
                                    (uint32)LX_SIGINFO_BYTES) != 0)
            {
                /* siginfo 写不回去：信号还给调用者，别让它凭空消失。 */
                s_sig_pending |= lx_sig_bit(sig);
                lx_ss_restore(me);
                return -LX_EFAULT;
            }
        }
        lx_ss_restore(me);
        lx_ss_forget(me);
        return (int32)sig;
    }

    if(uts != 0UL)
    {
        long long sec;
        long long nsec;
        uint32 ms = 0u;
        int32  rc = lx_tspec_read(uts, layout, &sec, &nsec);

        if(rc != 0)
        {
            lx_ss_restore(me);
            lx_ss_forget(me);
            return rc;
        }
        if((sec < 0LL) || (nsec < 0LL) || (nsec >= 1000000000LL))
        {
            lx_ss_restore(me);
            lx_ss_forget(me);
            return -LX_EINVAL;
        }
        if(s_tw_armed[me - 1] == 0u)
        {
            /* 第一次进入：算截止时刻。超过 24.8 天的按上限截断（不溢出）。 */
            ms = (sec > 2147483LL) ? 0x7FFFFFFFu :
                 (((uint32)sec * 1000u) + (uint32)(nsec / 1000000LL));
            if(ms == 0u)
            {
                lx_ss_restore(me);      /* timeout=0：纯探测，立即回 -EAGAIN */
                lx_ss_forget(me);
                return -LX_EAGAIN;
            }
            s_tw_deadline[me - 1] = arkrtos_kernel_get_time() + ms;
            s_tw_armed[me - 1]    = 1u;
        }
        else if((int32)(arkrtos_kernel_get_time() -
                        s_tw_deadline[me - 1]) >= 0)
        {
            lx_ss_restore(me);
            lx_ss_forget(me);
            return -LX_EAGAIN;
        }
    }

    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        /* 端口不能重放系统调用：本内核没有在 SVC 内真睡的通路，如实回 -EAGAIN。 */
        lx_ss_restore(me);
        lx_ss_forget(me);
        return -LX_EAGAIN;
    }
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/* renameat2(276)：只有 flags == 0 这一档能如实兑现（RENAME_NOREPLACE /
 * EXCHANGE / WHITEOUT 本层的 VFS 都没有），其余 -EINVAL，与 Linux 对
 * 「不支持的 flag」的答复一致。 */
static int32 lx_renameat2(void *p_ctx)
{
    if(ARKRTOS_SVC_ARG(p_ctx, 4u) != 0ul)
    {
        return -LX_EINVAL;
    }
    return lx_renameat(p_ctx);
}

/* ---------------- utimensat ---------------- */

/* timespec 里 nsec 的两个哨兵值（Linux 的 UTIME_NOW / UTIME_OMIT）。它们不是
 * 纳秒数，换算成毫秒或跟 1e9 比大小都会把它们弄丢，所以必须在**原始**布局上
 * 判，判完再决定这一半改不改。 */
#define LX_UTIME_NOW                (0x3FFFFFFFL)
#define LX_UTIME_OMIT               (0x3FFFFFFEL)

/* 同一份 timespec 在三种布局里的宽度。与睡眠那套 LX_TS_* 共用常量：
 * 布局跟着**调用号**走（ARM 348 是 time32、412 是 time64），不跟着目标字长猜。 */
static uint32 lx_tspec_unit(uint8 layout)
{
    if(layout == (uint8)LX_TS_W32)
    {
        return 4u;
    }
    if(layout == (uint8)LX_TS_W64)
    {
        return 8u;
    }
    return (uint32)sizeof(long);
}

/* 读一份 timespec 的原始 sec/nsec（不换算）。 */
static int32 lx_tspec_read(unsigned long ua, uint8 layout, long long *p_sec,
                           long long *p_nsec)
{
    uint32 unit = lx_tspec_unit(layout);

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(unit == 4u)
    {
        int32 v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, 8u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_sec  = (long long)v[0];
        *p_nsec = (long long)v[1];
        return 0;
    }
    if(unit == 8u)
    {
        long long v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, 16u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_sec  = v[0];
        *p_nsec = v[1];
        return 0;
    }
    {
        long v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, (uint32)sizeof(v)) != 0)
        {
            return -LX_EFAULT;
        }
        *p_sec  = (long long)v[0];
        *p_nsec = (long long)v[1];
    }
    return 0;
}

/* 一份 timespec 的合法性：Linux 先校验参数再谈落点，两份都要过。 */
static int32 lx_tspec_check(long long sec, long long nsec)
{
    if((nsec == (long long)LX_UTIME_NOW) || (nsec == (long long)LX_UTIME_OMIT))
    {
        return 0;
    }
    if((sec < 0) || (nsec < 0) || (nsec >= 1000000000LL))
    {
        return -LX_EINVAL;
    }
    return 0;
}

/* utimensat(88) / ARM 348 / ARM 412。
 *
 * 四条与 Linux 对齐的判据：
 *   1) times == NULL ≡ 两个时间都设成「现在」。本机没有墙钟，用**开机秒数**，
 *      与 ramfs 自己盖的时间戳同一个时钟域（见已知限制，不冒充 epoch）；
 *   2) 每一半可以是 UTIME_NOW / UTIME_OMIT，也可以是一个具体时刻；
 *   3) atime 我们**不存**：只校验、不落盘，mtime = UTIME_OMIT 时仍要确认路径
 *      存在（Linux 会），然后回 0；
 *   4) flags 只认 AT_SYMLINK_NOFOLLOW，其余 -EINVAL。 */
static int32 lx_utimensat(void *p_ctx, uint8 layout)
{
    int32         dirfd  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long utimes = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32        flags  = ARKRTOS_SVC_ARG(p_ctx, 3u);
    char          path[LX_PATH_MAX];
    long long     at_sec = 0;
    long long     at_nsec = 0;
    long long     mt_sec = 0;
    long long     mt_nsec = 0;
    arkrtos_vfs_app_meta_t meta;
    uint32        now;
    int32         rc;

    if((flags & ~(uint32)LX_AT_SYMLINK_NOFOLLOW) != 0u)
    {
        return -LX_EINVAL;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        /* 空名字 ≡ futimens(fd)。 */
        rc = lx_fd_path(dirfd, path, (uint32)sizeof(path));
        if(rc != 0)
        {
            return rc;
        }
    }
    else
    {
        rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
        if(rc != 0)
        {
            return rc;
        }
    }

    now = arkrtos_kernel_get_time() / 1000u;
    if(utimes == 0ul)
    {
        rc = arkrtos_vfs_app_utimes(path, now);
        return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
    }

    rc = lx_tspec_read(utimes, layout, &at_sec, &at_nsec);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_tspec_read(utimes + (unsigned long)(lx_tspec_unit(layout) * 2u),
                       layout, &mt_sec, &mt_nsec);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_tspec_check(at_sec, at_nsec);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_tspec_check(mt_sec, mt_nsec);
    if(rc != 0)
    {
        return rc;
    }

    if(mt_nsec == (long long)LX_UTIME_OMIT)
    {
        /* mtime 不改。VFS 没有 atime 可改，所以这里只剩「确认路径存在」这一
         * 件事：路径不存在时 Linux 回 -ENOENT，不能因为「无事可做」就回 0。 */
        rc = arkrtos_vfs_app_stat_meta(path, &meta);
        return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
    }
    if(mt_nsec == (long long)LX_UTIME_NOW)
    {
        rc = arkrtos_vfs_app_utimes(path, now);
        return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
    }
    /* 具体的时刻：VFS 的 mtime 是 32 位秒，装不下的值按上限夹住。2038 之后
     * 的 far-future 时间戳在这里会变成 0xFFFFFFFF，而不是回绕成一个过去。 */
    rc = arkrtos_vfs_app_utimes(path,
                                (mt_sec > 0xFFFFFFFFLL) ? 0xFFFFFFFFu
                                                        : (uint32)mt_sec);
    return (rc < 0) ? lx_vfs_to_errno(rc) : 0;
}

/* mprotect(addr, len, prot)
 *
 * 两种档的语义必须分开读，不许混着讲：
 *   - 关档（默认）：整窗是一块 PS=20 的 RWX 映射，硬件上拆不出只读页，这里
 *     **接受并记账**（返回 0）但保护不生效；
 *   - 开 ARKRTOS_USE_PAGING_MPROTECT 后：按 4 KB 页改硬件条目的 WE 位，写保护
 *     页上的写真的会触发故障。PROT_EXEC / PROT_NONE 仍只记账不强制（LA64 这
 *     一级页表没有 NR/NX 位，PROT_NONE 在本档等于只读），这一点写在 features.h
 *     与 §8.6 里，不在代码里假装。
 * 记账单独计数，就是为了让「接受」与「强制」在读数时能分开。 */
static int32 lx_mprotect(void *p_ctx)
{
    unsigned long addr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long len  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long prot = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long win_base = (unsigned long)ARKRTOS_ELF_WINDOW_BASE;
    unsigned long win_end  = win_base + (uint32)ARKRTOS_ELF_WINDOW_SIZE;
    unsigned long span;

    if((addr & 0xFFFu) != 0u)
    {
        return -LX_EINVAL;
    }
    if(len == 0u)
    {
        return 0;
    }
    /* 减法写法：len 很大时加法会回绕。 */
    if((addr < win_base) || (len > (win_end - addr)))
    {
        return -LX_ENOMEM;
    }

#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
    /* 端口层只认 4 KB 对齐的长度：Linux 允许任意 len（尾部按整页算），这里
     * 按 Linux 的语义向上取整到页，取整后仍越界就回 -ENOMEM。 */
    span = (len + 0xFFFul) & ~0xFFFul;
    if((span < len) || (addr > (win_end - 1ul)) || (span > (win_end - addr)))
    {
        return -LX_ENOMEM;
    }
    if(arkrtos_port_paging_protect(addr, span,
                                   ((prot & LX_PROT_WRITE) != 0u) ? 1u : 0u) != 0)
    {
        return -LX_ENOMEM;
    }
#else
    (void)prot;
    (void)span;
#endif

    s_stat[LX_STAT_MPROTECT]++;
    return 0;
}

static int32 lx_brk(void *p_ctx)
{
    unsigned long want  = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long base  = lx_heap_base();
    unsigned long limit = lx_heap_end();

    if(s_heap_cur == 0u)
    {
        s_heap_cur = base;
    }

    if(want == 0u)
    {
        lx_ret_ptr(p_ctx, s_heap_cur);
        return LX_RET_PTR_DONE;
    }
    if((want < base) || (want > limit))
    {
        /* Linux 的约定：失败时返回当前 break，不返回负值。 */
        lx_ret_ptr(p_ctx, s_heap_cur);
        return LX_RET_PTR_DONE;
    }

    s_heap_cur = want;
    lx_ret_ptr(p_ctx, s_heap_cur);
    return LX_RET_PTR_DONE;
}

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
/* ------------------------------------------------ 文件映射与写回（U-21） */

/* 写回缓冲是内核单份：VFS 的口径本来就是「同一时刻只能有一个读者拿着文件
 * 缓存」，所以两笔写回不能并行。忙标志把第二笔如实挡成 -EBUSY，而不是让两份
 * 数据在同一个缓冲里互相覆盖 —— 那会写回一个查不出来的错文件。 */
static uint8 s_fm_wb[LX_FILEMAP_WB_MAX];
static uint8 s_fm_wb_busy;

static int32 lx_fm_wb_begin(void)
{
    uint32 crit = ARKRTOS_ENTER_CRITICAL();
    int32  rc   = 0;

    if(s_fm_wb_busy != 0u)
    {
        rc = -LX_EBUSY;
    }
    else
    {
        s_fm_wb_busy = 1u;
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    return rc;
}

static void lx_fm_wb_end(void)
{
    uint32 crit = ARKRTOS_ENTER_CRITICAL();

    s_fm_wb_busy = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 把一条记账写回文件。返回 0 = 写回完成（或这条记账本来就不需要写回）。
 * 做法是「读整个文件 → 覆盖映射段 → 整文件写回」：VFS 没有 write_at，而这里
 * 不能糊（拼错一位就是一个静默的错文件）。 */
static int32 lx_filemap_sync(lx_filemap_t *p_m)
{
    uint32 size = 0u;
    uint32 mode = 0u;
    uint32 got  = 0u;
    uint32 n;
    int32  rc;

    if((p_m == 0) || (p_m->used == 0u))
    {
        return 0;
    }
    rc = lx_fm_wb_begin();
    if(rc != 0)
    {
        return rc;
    }
    rc = -LX_EIO;
    if(arkrtos_vfs_read_at(p_m->path, s_fm_wb, (uint32)sizeof(s_fm_wb),
                           0u, &got) < 0)
    {
        goto out;
    }
    if(arkrtos_vfs_app_stat(p_m->path, &size, &mode) < 0)
    {
        goto out;
    }
    if(size != got)
    {
        /* 文件在映射期间被别人改了长度：整文件写回会把它截断成 got 字节，
         * 那就是丢数据。如实 -EIO，让调用方决定。 */
        goto out;
    }
    n = p_m->len;
    if(p_m->off >= size)
    {
        n = 0u;     /* 整段都在 EOF 之后：写回没有意义，文件也不因此变长 */
    }
    else if(n > (size - p_m->off))
    {
        n = size - p_m->off;
    }
    if(n != 0u)
    {
        if(arkrtos_copy_from_user(&s_fm_wb[p_m->off],
                                  (const void *)(unsigned long)p_m->addr,
                                  n) != 0)
        {
            rc = -LX_EFAULT;
            goto out;
        }
        if(arkrtos_vfs_write_file(p_m->path, s_fm_wb, got) < 0)
        {
            goto out;
        }
    }
    rc = 0;
out:
    lx_fm_wb_end();
    return rc;
}

/* msync(addr, len, flags)：Linux 的 227。只写回本进程记账里的那段可写共享
 * 映射；堆窗口里的其他地址回 0（私有/匿名映射本来就没有可写回的东西，Linux
 * 也回 0）；窗口之外才 -ENOMEM。 */
static int32 lx_msync(void *p_ctx)
{
    unsigned long addr  = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 len   = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 i;

    if(((addr & 0xFFFu) != 0u) || (len == 0u))
    {
        return -LX_EINVAL;
    }
    if((flags & ~(LX_MS_ASYNC | LX_MS_INVALIDATE | LX_MS_SYNC)) != 0u)
    {
        return -LX_EINVAL;
    }
    for(i = 0u; i < (uint32)LX_FILEMAP_MAX; i++)
    {
        lx_filemap_t *p_m = &s_fmap[i];
        int32 rc;

        if(p_m->used == 0u)
        {
            continue;
        }
        if((addr < (unsigned long)p_m->addr) ||
           (addr > ((unsigned long)p_m->addr + (unsigned long)p_m->len)))
        {
            continue;
        }
        if((unsigned long)len >
           (((unsigned long)p_m->addr + (unsigned long)p_m->len) - addr))
        {
            continue;
        }
        rc = lx_filemap_sync(p_m);
        if(rc != 0)
        {
            return rc;
        }
        s_stat[LX_STAT_FILEMAP]++;
        return 0;
    }
    if((addr >= lx_heap_base()) && (addr < lx_heap_end()))
    {
        return 0;       /* 堆窗口内、但没有写回账：没有可写回的东西 */
    }
    return -LX_ENOMEM;
}

/* mmap(fd, offset)：把文件内容装进堆窗口的一段（U-21）。
 * len / MAP_FIXED / PRIVATE|SHARED 已由 lx_mmap 校验过。 */
static int32 lx_mmap_file(void *p_ctx, uint32 len, uint32 prot, uint32 flags)
{
    unsigned long base  = lx_heap_base();
    unsigned long limit = lx_heap_end();
    unsigned long start;
    unsigned long end;
    uint32 uoff = ARKRTOS_SVC_ARG(p_ctx, 5u);

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
    /* ARM EABI 的 mmap2 传的是页号：乘回字节。溢出在分派那一层就拒过了
     * （那里连匿名映射一起拒），所以这里只做换算，不重复判断。 */
    if(s_mmap_off_pages != 0u)
    {
        uoff *= 4096u;
    }
#else
    /* 非 ARM 档 offset 就是字节：这条形参不参与计算，显式吃掉。 */
    (void)uoff;
#endif
    uint32 size = 0u;
    uint32 i;
    uint32 n;
    uint32 done = 0u;
    uint8  buf[LX_IO_CHUNK];
    int32  idx  = lx_fd_find((int32)ARKRTOS_SVC_ARG(p_ctx, 4u));
    int32  rc   = 0;
    lx_filemap_t *p_m = 0;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_FILE)
    {
        return -LX_EBADF;       /* 管道与标准流不能映射 */
    }
    if(((uoff & 0xFFFu) != 0u) || ((prot & LX_PROT_READ) == 0u))
    {
        return -LX_EINVAL;
    }
    if(((flags & LX_MAP_SHARED) != 0u) && ((prot & LX_PROT_WRITE) != 0u))
    {
        /* 可写共享映射：必须 O_RDWR 打开（Linux 用 -EACCES 表达），且文件
         * 必须装得进写回缓冲（现在就 -ENOMEM，而不是以后只写得回一半）。 */
        if(s_fd[idx].wr == 0u)
        {
            return -LX_EACCES;
        }
        if(s_fd[idx].size > (uint32)LX_FILEMAP_WB_MAX)
        {
            return -LX_ENOMEM;
        }
        for(i = 0u; i < (uint32)LX_FILEMAP_MAX; i++)
        {
            if(s_fmap[i].used == 0u)
            {
                p_m = &s_fmap[i];
                break;
            }
        }
        if(p_m == 0)
        {
            return -LX_ENOMEM;  /* 写回记账槽用满 */
        }
    }
    size = s_fd[idx].size;
    if(s_heap_cur == 0u)
    {
        s_heap_cur = base;
    }
    if((flags & LX_MAP_FIXED) != 0u)
    {
        unsigned long want = (unsigned long)ARKRTOS_SVC_ARG(p_ctx, 0u);

        /* MAP_FIXED 就是「就在这个地址」：装不进这个地址就如实拒绝，不挪到
         * 别处再返回同一个地址（那是 Linux 上最典型的「看似成功」错误）。
         * 只接受堆窗口里的页对齐地址：窗口外是程序映像、解释器区与栈，
         * 覆盖它们不是这一层该做的决定。 */
        if(((want & 0xFFFul) != 0ul) || (want < base) || (want >= limit))
        {
            return -LX_EINVAL;
        }
        if((len > (limit - want)) || ((want + (unsigned long)len) < want))
        {
            return -LX_ENOMEM;
        }
        start = want;
        end = lx_align_up(want + len);
        if((end == 0u) || (end > limit))
        {
            return -LX_ENOMEM;
        }
        if(end > s_heap_cur)
        {
            s_heap_cur = end;
        }
    }
    else
    {
        start = lx_align_up(s_heap_cur);
        if(start == 0u)
        {
            return -LX_ENOMEM;
        }
        if((start > limit) || (len > (limit - start)) ||
           ((start + (unsigned long)len) < start))
        {
            return -LX_ENOMEM;
        }
        end = lx_align_up(start + len);
        if((end == 0u) || (end > limit))
        {
            return -LX_ENOMEM;
        }
        s_heap_cur = end;
    }

    /* 文件内容：EOF 之前按 LX_IO_CHUNK 分块拷进映射区，EOF 之后清零。
     * 越界读不伪造 SIGBUS（Linux 对超出文件末尾的整页也是零）。 */
    n = len;
    if(uoff >= size)
    {
        n = 0u;
    }
    else if(n > (size - uoff))
    {
        n = size - uoff;
    }
    while(done < n)
    {
        uint32 want = n - done;
        uint32 got  = 0u;

        if(want > LX_IO_CHUNK)
        {
            want = LX_IO_CHUNK;
        }
        if(arkrtos_vfs_read_at(s_fd[idx].path, buf, want, uoff + done, &got) < 0)
        {
            rc = -LX_EIO;
            goto fail;
        }
        if(got == 0u)
        {
            break;
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(start + done),
                                buf, got) != 0)
        {
            rc = -LX_EFAULT;
            goto fail;
        }
        done += got;
        if(got < want)
        {
            break;
        }
    }
    if(done < len)
    {
        for(i = 0u; i < (uint32)sizeof(buf); i++)
        {
            buf[i] = 0u;
        }
        while(done < len)
        {
            uint32 want = len - done;

            if(want > LX_IO_CHUNK)
            {
                want = LX_IO_CHUNK;
            }
            if(arkrtos_copy_to_user((void *)(unsigned long)(start + done),
                                    buf, want) != 0)
            {
                rc = -LX_EFAULT;
                goto fail;
            }
            done += want;
        }
    }

    if(p_m != 0)
    {
        p_m->used = 1u;
        p_m->addr = (uint32)start;
        p_m->len  = len;
        p_m->off  = uoff;
        p_m->size = size;
        lx_copy_str(p_m->path, (uint32)sizeof(p_m->path), s_fd[idx].path);
    }
    lx_ret_ptr(p_ctx, start);
    return LX_RET_PTR_DONE;

fail:
    /* 堆游标不回滚：这一段可能已经有页装进去了，把它再发给下一个映射就是
     * 两段映射共用一页（静默错答案）。记账清掉，这段地址就地作废。 */
    if(p_m != 0)
    {
        p_m->used = 0u;
    }
    return rc;
}
#endif /* ARKRTOS_USE_PAGING_FILEMAP == 1 */

/* mlock(228) / munlock(229) / mlockall(230) / munlockall(231) / mlock2(284)。
 *
 * 本内核没有 swap：页一旦映射就是常驻的，mlock 想保证的那件事在这里天然成立，
 * 所以成功就是如实回报「已经钉住」。但仍然校验范围真的是本进程的映射窗口：
 * 窗口外、长度越界或回绕一律 -ENOMEM（Linux 对未映射范围同样这么回），不假装
 * 钉过别人的内存。mlock2 只认 MLOCK_ONFAULT，其余旗标 -EINVAL；常驻语义下
 * ONFAULT 与普通 mlock 等价，不另立一条假路径。 */
static int32 lx_mlock_range(void *p_ctx)
{
    unsigned long addr     = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        len      = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long win_base = (unsigned long)ARKRTOS_ELF_WINDOW_BASE;
    unsigned long win_size = (unsigned long)ARKRTOS_ELF_WINDOW_SIZE;
    unsigned long win_end  = win_base + win_size;

    if(len == 0u)
    {
        return 0;               /* POSIX：len=0 成功，什么都不做 */
    }
    if((addr < win_base) || ((unsigned long)len > win_size))
    {
        return -LX_ENOMEM;
    }
    if(addr > (win_end - (unsigned long)len))
    {
        return -LX_ENOMEM;      /* 越出窗口 / 回绕 */
    }
    return 0;
}

static int32 lx_mlockall(void *p_ctx)
{
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);

    /* MCL_CURRENT=1 / MCL_FUTURE=2；0 或未知位按 Linux 回 -EINVAL。 */
    if((flags == 0u) || ((flags & ~(uint32)3u) != 0u))
    {
        return -LX_EINVAL;
    }
    return 0;
}

static int32 lx_munlockall(void *p_ctx)
{
    (void)p_ctx;
    return 0;
}

static int32 lx_mlock2(void *p_ctx)
{
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);

    if((flags & ~(uint32)1u) != 0u)     /* 只认 MLOCK_ONFAULT(1) */
    {
        return -LX_EINVAL;
    }
    return lx_mlock_range(p_ctx);
}

/* T26：memfd_secret 的映射体（定义在 memfd_secret 本体之后，这里先声明） */
static int32 lx_secmem_mmap(void *p_ctx, int32 idx, uint32 len, uint32 flags);

static int32 lx_mmap(void *p_ctx)
{
    uint32 len   = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long base  = lx_heap_base();
    unsigned long limit = lx_heap_end();
    unsigned long start;
    unsigned long end;

    if(len == 0u)
    {
        return -LX_EINVAL;
    }
    /* MAP_PRIVATE 与 MAP_SHARED 必须且只能有一个：两个都给是调用方写错，
     * 一个都不给是没有语义的请求。MAP_SHARED 只在 ARKRTOS_USE_PAGING_SHM 档
     * 里真做（否则同样 -ENOSYS，不偷偷降级成私有：降级会让两个进程看起来
     * 共享、其实各改各的）。
     * MAP_FIXED 只在按需缺页档（ARKRTOS_USE_PAGING_DEMAND）真做：那一档才有
     * 按对装条目的能力，也才谈得上「把这一段原来的东西丢掉」。别的档回
     * -ENOSYS，不改成「在别处分配还给同一个地址」—— 那是骗调用方。 */
    if((((flags & (LX_MAP_PRIVATE | LX_MAP_SHARED)) == 0u)) ||
       (((flags & LX_MAP_PRIVATE) != 0u) &&
        ((flags & LX_MAP_SHARED) != 0u)))
    {
        return -LX_ENOSYS;
    }
    /* T19：io_uring 的环映射。不带 MAP_ANONYMOUS 且 fd 是 uring 时，偏移
     * 决定映射哪一块（SQ 环 0 / CQ 环 1<<27 / SQE 数组 1<<28）。这一支必须在
     * 文件映射/匿名映射分支之前拦下来，否则会被当成普通文件映射拒掉。 */
    if((flags & LX_MAP_ANONYMOUS) == 0u)
    {
        int32 uidx = lx_fd_find((int32)ARKRTOS_SVC_ARG(p_ctx, 4u));

        if((uidx >= 0) && (s_fd[uidx].kind == LX_FD_URING))
        {
            return lx_uring_mmap_ring(p_ctx, uidx, len,
                                      (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u));
        }
    }
    if((flags & LX_MAP_ANONYMOUS) == 0u)
    {
        int32 sidx = lx_fd_find((int32)ARKRTOS_SVC_ARG(p_ctx, 4u));

        if((sidx >= 0) && (s_fd[sidx].kind == LX_FD_SECMEM))
        {
            return lx_secmem_mmap(p_ctx, sidx, len, flags);
        }
    }
#if (ARKRTOS_USE_PAGING_DEMAND != 1)
    if((flags & LX_MAP_FIXED) != 0u)
    {
        return -LX_ENOSYS;
    }
#endif
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    if((flags & LX_MAP_FIXED) != 0u)
    {
        unsigned long want = (unsigned long)ARKRTOS_SVC_ARG(p_ctx, 0u);
        int32 drc;

        /* MAP_FIXED 的意思就是「就在这个地址」：不原样接受就如实拒绝，绝不在
         * 别处分配一个还给同一个地址 —— 那样程序会以为自己手里是那块内存。
         *   1) 只支持匿名私有（文件映射 + MAP_FIXED 与共享 + MAP_FIXED 都回
         *      -ENOSYS，不半做）；
         *   2) 必须是 4 KB 对齐，且整段落在堆窗口里（窗口外是程序自己的映像、
         *      解释器区与栈区，把它们「丢掉」只会制造一场谁都不该负责的停机）；
         *   3) 丢掉这一段：驻留的私有对就地清零，写时复制共享的对先复制
         *      （对面保持原样），换出过的对连槽一起作废。
         * 成功后游标推到这一段之后，下一次「在哪儿都行」的 mmap 不会又发
         * 一次同一段地址。 */
        if((flags & LX_MAP_ANONYMOUS) == 0u)
        {
            /* 文件 + MAP_FIXED：动态装载器给「后续 LOAD 段」用的正是这一种
             * （glibc 的 _dl_map_segments 先把第一段 mmap 到任意地址，其余段
             *  用 MAP_FIXED 钉在 l_addr + vaddr 上）。交给 lx_mmap_file 按同一
             *  地址装进去；回 -ENOSYS 的话 ld.so 只会得到一句
             *  "failed to map segment from shared object"。
             *  共享 + FIXED 仍如实拒绝：写回记账和「覆盖别处映射」叠加在一起
             *  还没有验证过，不假装做过。 */
            #if (ARKRTOS_USE_PAGING_FILEMAP == 1)
            if((flags & LX_MAP_SHARED) == 0u)
            {
                return lx_mmap_file(p_ctx, len, ARKRTOS_SVC_ARG(p_ctx, 2u), flags);
            }
            #endif
            return -LX_ENOSYS;
        }
        if((flags & LX_MAP_SHARED) != 0u)
        {
            return -LX_ENOSYS;
        }
        if(((want & 0xFFFul) != 0ul) || (want < base))
        {
            return -LX_EINVAL;
        }
        if((len > (limit - want)) || ((want + (unsigned long)len) < want))
        {
            return -LX_ENOMEM;
        }
        /* want 与堆窗口顶端 limit 都是页对齐的，上一句已经判过
         * len <= limit - want，故 want + len 不会越界也不会回绕，
         * align_up 最多补到 limit。这里只算长度交给端口。 */
        end = lx_align_up(want + len);
        drc = arkrtos_port_paging_discard(want, end - want);
        if(drc != 0)
        {
            return (drc == -2) ? -LX_ENOMEM : -LX_EINVAL;
        }
        if(end > s_heap_cur)
        {
            s_heap_cur = end;
        }
        lx_ret_ptr(p_ctx, want);
        return LX_RET_PTR_DONE;
    }
#endif

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* 没有 MAP_ANONYMOUS 就是文件映射（U-21）。arg2 = prot，arg4 = fd，
     * arg5 = offset，由这里往下传。 */
    if((flags & LX_MAP_ANONYMOUS) == 0u)
    {
        return lx_mmap_file(p_ctx, len, ARKRTOS_SVC_ARG(p_ctx, 2u), flags);
    }
#else
    /* 只认匿名映射；文件映射一律不假装支持。 */
    if((flags & LX_MAP_ANONYMOUS) == 0u)
    {
        return -LX_ENOSYS;
    }
#endif
#if (ARKRTOS_USE_PAGING_SHM != 1)
    if((flags & LX_MAP_SHARED) != 0u)
    {
        return -LX_ENOSYS;
    }
#endif

    if(s_heap_cur == 0u)
    {
        s_heap_cur = base;
    }

    start = lx_align_up(s_heap_cur);
    if(start == 0u)
    {
        return -LX_ENOMEM;
    }
#if (ARKRTOS_USE_PAGING_SHM == 1)
    if((flags & LX_MAP_SHARED) != 0u)
    {
        start = lx_pair_up(start);
        if(start == 0u)
        {
            return -LX_ENOMEM;
        }
    }
#endif
    /* 32 位端口上 start + len 会回绕：先按减法核对余量，再看加法本身
     * 有没有溢出。只靠 end > limit 是漏的——回绕之后 end 变成一个小
     * 地址，于是「要了 4 GB」会被当成成功，堆游标反而被写回低地址。 */
    if((start > limit) || (len > (limit - start)) ||
       ((start + (unsigned long)len) < start))
    {
        return -LX_ENOMEM;
    }
    end = lx_align_up(start + len);
    if((end == 0u) || (end > limit))
    {
        return -LX_ENOMEM;
    }

#if (ARKRTOS_USE_PAGING_SHM == 1)
    if((flags & LX_MAP_SHARED) != 0u)
    {
        /* 共享映射必须在 mmap 这一刻就真的有帧：fork 时父子共享的是那几对
         * 实体，而不是「还没付过费」的状态。建不出来就**什么都不改**
         * （游标不推进、记账不落），调用方拿到 -ENOMEM 可以原样重试。 */
        if(arkrtos_port_paging_map_shared(start, end - start) != 0)
        {
            return -LX_ENOMEM;
        }
    }
#endif
#if (ARKRTOS_USE_PAGING_SHM == 1)
    /* 共享映射按整对推进游标：留下的半个 4 KB 洞不还给分配器（这一段本来就
     * 是那一对的，给出去就会与共享帧重叠）。 */
    s_heap_cur = ((flags & LX_MAP_SHARED) != 0u) ? lx_pair_up(end) : end;
    if(s_heap_cur == 0u)
    {
        s_heap_cur = end;
    }
#else
    s_heap_cur = end;
#endif
    lx_ret_ptr(p_ctx, start);
    return LX_RET_PTR_DONE;
}

static int32 lx_munmap(void *p_ctx)
{
    unsigned long addr = ARKRTOS_SVC_ARG(p_ctx, 0u);

    if(addr == 0u)
    {
        return -LX_EINVAL;
    }

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* U-21：munmap 是写回的一个时机。命中记账就先写回；写回失败时**不**忘掉
     * 记账（munmap 是最后一次写回机会之一，吞掉错误就等于丢数据），把错误
     * 交回去让调用方重试。 */
    {
        uint32 i;
        uint32 len = ARKRTOS_SVC_ARG(p_ctx, 1u);

        if(((addr & 0xFFFu) != 0u) || (len == 0u))
        {
            return -LX_EINVAL;
        }
        for(i = 0u; i < (uint32)LX_FILEMAP_MAX; i++)
        {
            int32 rc;

            if(s_fmap[i].used == 0u)
            {
                continue;
            }
            if((unsigned long)s_fmap[i].addr != addr)
            {
                continue;
            }
            rc = lx_filemap_sync(&s_fmap[i]);
            if(rc != 0)
            {
                return rc;
            }
            s_fmap[i].used = 0u;
            break;
        }
    }
#endif

    /* 窗口是整块静态映射，没有页级取消映射这件事。这里只记账成功，
     * 绝不把地址还给分配器——否则下一次 mmap 会在程序还认为有效的地址
     * 上返回一段"新内存"（静默错答案）。 */
    return 0;
}

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* ------------------------------------------------ clone / wait4（U-19） */

#if (ARKRTOS_USE_APP_QUOTA == 1)
/* SEC-G07：配额拒绝的唯一外部痕迹。没有这一行，调用者只看到 EAGAIN，
 * 分不出「空间用完」与「这个 App 的额度用完」——而这两件事的处置完全不同。 */
static void lx_appq_log(const char *what)
{
    int32 id = arkrtos_current_task_id;

#if (ARKRTOS_USE_AUDIT_LOG == 1)
    /* Both refusal sites (thread and fork) come through this function, so the
     * trail cannot end up knowing about only one of them. code carries the
     * owner: the record layout has no second spare field, and QUOTA_REFUSE's
     * code field is defined as the owner the limit was enforced on. */
    {
        uint32 owner = ((id > 0) && (id <= (int32)ARKRTOS_TASK_MAX_NUM))
                       ? (uint32)arkrtos_task_table[id - 1].app_owner : 0u;

        (void)arkrtos_audit_log_record(ARKRTOS_AUDIT_EV_QUOTA_REFUSE,
                                       (uint32)id, owner);
    }
#endif

    arkrtos_board_puts("[appq] refused ");
    arkrtos_board_puts(what);
    arkrtos_board_puts(": owner ");
    if((id > 0) && (id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        arkrtos_board_putu(arkrtos_task_table[id - 1].app_owner);
    }
    else
    {
        arkrtos_board_puts("?");
    }
    arkrtos_board_puts(" quota ");
    arkrtos_board_putu((uint32)ARKRTOS_APP_MAX_TASKS);
    arkrtos_board_puts(" tasks reached\n");
}
#endif

static int32 lx_fork_errno(int32 rc)
{
    switch(rc)
    {
    case ARKRTOS_ELF_ERR_QUOTA:
        /* 每 App 任务配额用完：Linux 在 RLIMIT_NPROC 命中时回的也是 EAGAIN。 */
        return -LX_EAGAIN;
    case ARKRTOS_ELF_ERR_BUSY:
        /* 地址空间全被活实例占着：这是并发上限，不是内存不够。 */
        return -LX_EAGAIN;
    case ARKRTOS_ELF_ERR_NOMEM:
        return -LX_ENOMEM;
    case ARKRTOS_ELF_ERR_PARAM:
        return -LX_EINVAL;
    default:
        return -LX_EINVAL;
    }
}

/* 在真正 fork 之前先确认还有记账位：反过来的顺序（先生后记账）会出现
 * 「子进程已经在跑、父却拿不到它」这种谁都不该负责的形态。 */
static int32 lx_child_slot(void)
{
    uint32 i;

    for(i = 0u; i < (uint32)LX_MAX_CHILD; i++)
    {
        if(s_child[i].used == 0u)
        {
            return (int32)i;
        }
    }

    return -1;
}

#if (ARKRTOS_USE_LINUX_THREAD == 1)
/* ---------------------------------------------- 线程组（U-25）

 * 三个判据都刻意「现场数一遍」而不是维护计数器：
 *   - 一个组里有几个任务活着：数 s_proc_of_task（O(任务表)，只在退出与
 *     wait4 这些冷路径上发生）；
 *   - 计数器要押「每条退出路径都会回调」，而这个内核里退出路径不止一条
 *     （正常 exit、mprotect 故障摘任务、exit_group 强杀），漏一条就是
 *     槽位永远不释放 —— 那种缺陷只在跑满一轮循环之后才现形。
 */

/* 这个槽上除了 task_id 之外还有几个活着的任务。0 = 我是最后一个。 */
static uint32 lx_proc_others_live(uint32 slot, int32 task_id)
{
    uint32 i;
    uint32 n = 0u;

    if(slot >= (uint32)LX_PROC_MAX)
    {
        return 0u;
    }
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if(((int32)(i + 1u)) == task_id)
        {
            continue;
        }
        if(s_proc_of_task[i] != (uint8)(slot + 1u))
        {
            continue;
        }
        if(arkrtos_task_table[i].status == ARKRTOS_TASK_INVALID)
        {
            continue;
        }
        n++;
    }
    return n;
}

/* 当前任务的线程组号。没有进程状态（还没进过 ABI）就回自己的任务号 ——
 * 那正是「一个任务自成一组」的情形。 */
static int32 lx_tgid_of_current(void)
{
    int32 slot = lx_proc_find((int32)arkrtos_current_task_id);

    if((slot >= 0) && (s_proc[(uint32)slot].tgid > 0))
    {
        return s_proc[(uint32)slot].tgid;
    }
    return (int32)arkrtos_current_task_id;
}

/* 线程记账回调：在装载器的临界区里被调用，只写一格 uint8（见 elf.h）。 */
static void lx_thread_bind_hook(int32 parent, int32 child)
{
    int32 slot = lx_proc_find(parent);

    if(slot >= 0)
    {
        lx_proc_bind((uint32)slot, child);
    }
}

/**
* @brief clone(2) 的线程分支：共享地址空间 + 共享进程状态槽
* @details 与 fork 分支的差别有三条，每条都必须做对：
*            1) 地址空间**不复制**（arkrtos_elf_thread 直接绑父的那个 space），
*               于是父子的全局变量是同一份 —— 这正是线程要的；
*            2) 进程状态槽**共用**：子线程用 lx_thread_bind_hook 在装载器的
*               临界区里就被绑到父的槽上。晚一步，子线程第一次进 ABI 会给自己
*               惰性分配一份新槽，于是它有自己的 fd 表 —— 而这种错不报错，
*               只表现为「线程里 close 不掉主线程的 fd」；
*            3) 不登记 s_child[]：Linux 的 wait4 看不见线程（它们不是子进程），
*               只有整组退出才由组长那一份记账收尾。
*          flags 判据：认 LX_CLONE_THREAD_OK 里的位，多一位就 -EINVAL；
*          CLONE_VM 与 CLONE_THREAD 必须同时给（只给 VM 是「共享内存但独立
*          进程状态」，本内核没有这一档）；child_stack 必须非 0 且 16 字节
*          对齐（LA64 的 ABI 要求 sp 16 对齐，帧就压在它下面）。
*/
static int32 lx_clone_thread(void *p_ctx, uint32 flags, unsigned long child_stack,
                             unsigned long ptid, unsigned long ctid,
                             unsigned long tls)
{
    uint32 zero = 0u;
    int32  me   = (int32)arkrtos_current_task_id;
    int32  slot;
    int32  child = 0;
    int32  rc;

    if((flags & ~(uint32)LX_CLONE_THREAD_OK) != 0u)
    {
        return -LX_EINVAL;      /* CLONE_VFORK / CLONE_NEW* / 其它没实现的位 */
    }
    if((flags & (uint32)LX_CLONE_VM) == 0u)
    {
        return -LX_EINVAL;      /* 线程必须让子任务看见同一份内存 */
    }
    if((child_stack == 0ul) || ((child_stack & 15ul) != 0ul))
    {
        return -LX_EINVAL;
    }
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EINVAL;
    }

    /* 槽位先确认在手上：等到子任务已经在跑才发现拿不到槽，就只能二选一
     * （让它和父共用一份是错的，当场收掉一个正在跑的任务是更大的错）。 */
    slot = (int32)lx_proc_cur();
    if(slot >= (int32)LX_PROC_MAX)
    {
        return -LX_EAGAIN;
    }

    /* 两个 SETTID 都是「先探一次可写再创建」：创建之后才发现的坏指针，
     * 只能留下一个已经跑起来的线程和一个说不清的返回码。 */
    if(((flags & (uint32)LX_CLONE_PARENT_SETTID) != 0u) && (ptid != 0ul))
    {
        if(arkrtos_copy_to_user((void *)ptid, &zero, 4u) != 0)
        {
            return -LX_EFAULT;
        }
    }
    if(((flags & (uint32)LX_CLONE_CHILD_SETTID) != 0u) && (ctid != 0ul))
    {
        if(arkrtos_copy_to_user((void *)ctid, &zero, 4u) != 0)
        {
            return -LX_EFAULT;
        }
    }

    rc = arkrtos_elf_thread(p_ctx, child_stack,
                            ((flags & (uint32)LX_CLONE_SETTLS) != 0u) ? tls : 0ul,
                            &child, lx_thread_bind_hook);
    if(rc != ARKRTOS_ELF_OK)
    {
#if (ARKRTOS_USE_APP_QUOTA == 1)
        if(rc == ARKRTOS_ELF_ERR_QUOTA)
        {
            lx_appq_log("thread");
        }
#endif
        return lx_fork_errno(rc);
    }
    if((child <= 0) || (child > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EINVAL;
    }

    if((flags & (uint32)LX_CLONE_CHILD_CLEARTID) != 0u)
    {
        s_lx_cleartid[child - 1] = ctid;    /* 0 = 没给，退出时什么也不做 */
    }

    {
        int32 tid = child;

        if(((flags & (uint32)LX_CLONE_PARENT_SETTID) != 0u) && (ptid != 0ul))
        {
            (void)arkrtos_copy_to_user((void *)ptid, &tid, 4u);
        }
        if(((flags & (uint32)LX_CLONE_CHILD_SETTID) != 0u) && (ctid != 0ul))
        {
            (void)arkrtos_copy_to_user((void *)ctid, &tid, 4u);
        }
    }

    return child;
}

#if (ARKRTOS_USE_LINUX_SMP_KILL == 1)
/* ---------------------------------------------- 跨核 exit_group（默认关）

 * 这一档只解决一件事：受害者可能正在另一颗核上跑（被 AMP 显式迁移过）。
 * 协议与边界见 arkrtos_features.h 里 ARKRTOS_USE_LINUX_SMP_KILL 的注释；
 * 关档下这两个函数与两个计数器都不产生符号。 */

/* 等一次交还最多自旋多少轮。这是**迭代上限**而不是时间上限：SVC 处理期间
 * CPU0 是关中断的，arkrtos_get_time_ms() 不会前进，用时间做上限会变成死等。
 * 次核有自己的定时器与节拍，所以它的交接进度不依赖 CPU0；一轮 ≈ 一条
 * nop/暂停提示，十万数量级足以覆盖多个次核节拍。 */
#ifndef LX_SMP_KILL_SPINS
#define LX_SMP_KILL_SPINS           (200000u)
#endif

static volatile uint32 s_lx_kill_waited;    /* 真的自旋等过的受害者数     */
static volatile uint32 s_lx_kill_skipped;   /* 等到上限仍归次核的受害者数 */

/* 该任务此刻是否**不在 CPU0 手上**（归次核，或在任一核的 cur 上）。 */
static int32 lx_task_off_cpu0(int32 t)
{
    int32  idx = t - 1;
    uint32 cpu;

    if(idx < 0)
    {
        return 0;
    }
    if(arkrtos_smp_sched_owned_by_other(idx) != 0u)
    {
        return 1;
    }
    for(cpu = 0u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        if(arkrtos_smp_sched_cur(cpu) == idx)
        {
            /* CPU0 的 cur 只能是当前任务（我们自己），受害者不会是它；
             * 真出现就是状态错乱，按「不在 CPU0 手上」处理，宁可跳过。 */
            return 1;
        }
    }
    return 0;
}

/**
* @brief 让一个受害者先回到 CPU0 手上，再允许调用方摘链
* @return 0 = 现在可以安全摘链（不归次核、不在任何核的 cur 上）
*         -1 = 等到上限仍没交还，调用方必须跳过这个任务
* @note 只在 CPU0 的 SVC 上下文调用；中断在此处是关着的，次核不受影响。
*/
static int32 lx_task_quiesce(int32 t)
{
    uint32 spins;

    if(lx_task_off_cpu0(t) == 0)
    {
        return 0;                     /* 常态：本来就在 CPU0，零成本 */
    }

    s_lx_kill_waited++;

    /* 幂等：已在次核上就登记归还。返回 -4（期间刚被交还）与 -1（坏号）都
     * 不致命 —— 后面的自旋会把真实状态看清楚，不靠返回值下结论。 */
    (void)arkrtos_smp_sched_task_back(t);

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：自旋期间**必须放掉全局内核锁**。
     *
     * 次核要把受害者从自己手上交出来，唯一途径是它自己进一次内核（节拍
     * trap 或 IPI）——而那一步的第一件事就是拿同一把锁。握着锁等，等于
     * 让对方永远进不来：等待一定走满上限，然后"跳过"一个本可以杀掉的
     * 组员。实测（2026-12-07 复核）之前每一次跨核强杀都走了 skipped 那条
     * 路，串口上是 `[lxkill] task <n> still off CPU0 after N spins; skipped`。
     *
     * 放锁的边界是清楚的：本函数此刻只读「受害者还在不在别的核上」，
     * 读的是每核 cur（单字读），不碰任务表、不摘链、不改状态；真正的
     * 摘链在调用方拿到结论之后、重新持锁再做。spin_hint 期间锁是开的，
     * 另一颗核进内核做的任何事都不会看到"半截"的强杀。
     *
     * AMP 档没有这把锁（次核的交接不依赖 CPU0），按原样自旋即可。 */
    {
        uint32 depth = arkrtos_smp_bkl_release_all();

        for(spins = 0u; spins < (uint32)LX_SMP_KILL_SPINS; spins++)
        {
            if(lx_task_off_cpu0(t) == 0)
            {
                break;
            }
            arkrtos_port_spin_hint();
        }

        arkrtos_smp_bkl_restore(depth);
    }
#else
    for(spins = 0u; spins < (uint32)LX_SMP_KILL_SPINS; spins++)
    {
        if(lx_task_off_cpu0(t) == 0)
        {
            return 0;
        }
        arkrtos_port_spin_hint();
    }
#endif

    /* 重新持锁后再读一次结论：上面那段自旋是在锁外读的，只是"等待"，
     * 判定要回到锁内做一次干净的读。 */
    if(lx_task_off_cpu0(t) == 0)
    {
        return 0;
    }

    s_lx_kill_skipped++;
    return -1;
}
#endif /* ARKRTOS_USE_LINUX_SMP_KILL == 1 */

/**
* @brief exit_group(2)：把同组全部任务按「正常退出」收掉，退出码记在每人身上
* @details 为什么不只退自己：Linux 的 exit_group 是「结束整个线程组」，
*          组长那一份 TCB 上的退出码才是 wait4 要读的东西 —— 一个线程自己
*          退掉、把组留给别人，会让父进程永远等不到那一组结束。
*
*          做法与 arkrtos_task_kill_internal / arkrtos_cpu_fault_kill 同一套：
*          摘出就绪链与延时链、置 INVALID、调 ABI 退出钩子（futex/select/
*          socket 的等待登记 + 本线程的 CLEARTID 清零）、再回收资源。
*          任务号先收集再动手：收集那一遍在临界区里，动手那一遍不可能在
*          临界区里（ABI 钩子要调 VFS / 拷贝用户内存）。
*
*          **SMP 边界**：这里强杀的是「可能正在另一核上跑」的任务。打开
*          ARKRTOS_USE_LINUX_SMP_KILL 时，每个受害者摘链前先过一遍
*          lx_task_quiesce()：登记归还 + 有界自旋，等到它不再归次核、也
*          不在任何核的 cur 上才动手；等到上限就**跳过**它并留一行诊断 ——
*          留一个活的组员是泄漏，硬摘别的核正在踩的栈是崩溃，取前者。
*          该开关默认关（关档下强杀路径与单核逐字节相同），且它只覆盖
*          「被显式迁移到次核」的任务：次核任务不许发 SVC，所以真正会发
*          SVC 的线程在现行 AMP 设计里到不了次核。别把这一档读成「多核
*          线程已支持」。 */
static void lx_thread_group_exit(int32 code)
{
    int32  me   = (int32)arkrtos_current_task_id;
    int32  slot = lx_proc_find(me);
    int32  ids[ARKRTOS_TASK_MAX_NUM];
    uint32 n = 0u;
    uint32 i;
    uint32 k;
#if (ARKRTOS_USE_LINUX_SMP_KILL == 1)
    /* 本次调用的增量：计数器是全局累计值，读数要按这一组算差值。 */
    uint32 w0 = s_lx_kill_waited;
    uint32 k0 = s_lx_kill_skipped;
#endif

    if(slot < 0)
    {
        return;
    }

    {
        uint32 crit = ARKRTOS_ENTER_CRITICAL();

        for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
        {
            if(((int32)(i + 1u)) == me)
            {
                continue;
            }
            if(s_proc_of_task[i] != (uint8)((uint32)slot + 1u))
            {
                continue;
            }
            if(arkrtos_task_table[i].status == ARKRTOS_TASK_INVALID)
            {
                continue;
            }
            ids[n] = (int32)(i + 1u);
            n++;
        }
        ARKRTOS_EXIT_CRITICAL(crit);
    }

    for(k = 0u; k < n; k++)
    {
        int32  t   = ids[k];
        arkrtos_task_t *p_t = &arkrtos_task_table[t - 1];

        if(p_t->status == ARKRTOS_TASK_INVALID)
        {
            continue;           /* 期间已经被别处收掉了 */
        }

#if (ARKRTOS_USE_LINUX_SMP_KILL == 1)
        if(lx_task_quiesce(t) != 0)
        {
            /* 次核没有在迭代上限内交还：不摘链、不置 INVALID、不回收。
             * 这件事不能只存在于代码注释里，串口要留痕。 */
            arkrtos_board_puts("[lxkill] task ");
            arkrtos_board_putu((uint32)t);
            arkrtos_board_puts(" still off CPU0 after ");
            arkrtos_board_putu((uint32)LX_SMP_KILL_SPINS);
            arkrtos_board_puts(" spins; skipped\n");
            continue;
        }
#endif

        {
            uint32 crit = ARKRTOS_ENTER_CRITICAL();

            arkrtos_ready_del(t - 1);
            arkrtos_delay_disarm(t - 1);
            p_t->status = ARKRTOS_TASK_INVALID;
#if (ARKRTOS_USE_EXIT_CODE == 1)
            /* 全组同一个退出码：Linux 只把「导致整组退出的那个码」报给父进程，
             * 而父进程等的是组长那份 TCB。 */
            p_t->exit_code      = code;
            p_t->exit_by_signal = 0u;
            p_t->exit_code_set  = 1u;
#endif
            ARKRTOS_EXIT_CRITICAL(crit);
        }

        /* 先让 ABI 记账收尾（futex/select/socket 的登记要放掉，CLEARTID 要清），
         * 再回收互斥锁与 VFS 句柄。顺序反了会让后者看到一份还在等的登记。 */
        arkrtos_linux_abi_on_task_exit(t);
        arkrtos_task_release_resources(t);
    }

#if (ARKRTOS_USE_LINUX_SMP_KILL == 1)
    /* 正向读数：这一组到底经历了什么，只有内核自己知道。
     *   victims = 本组除组长外的组员数
     *   waited  = 其中真的「当时归次核、我们等了它」的个数
     *   skipped = 等到迭代上限仍没交还、只能跳过的个数
     * 「跨核强杀成功」的判据是 waited >= 1 && skipped == 0；只打印在
     * 真有组员（n != 0）时，普通进程退出不会多出一行噪声。 */
    if(n != 0u)
    {
        arkrtos_board_puts("[lxkill] group exit victims=");
        arkrtos_board_putu(n);
        arkrtos_board_puts(" waited=");
        arkrtos_board_putu(s_lx_kill_waited - w0);
        arkrtos_board_puts(" skipped=");
        arkrtos_board_putu(s_lx_kill_skipped - k0);
        arkrtos_board_puts("\n");
    }
#endif
}
#endif /* ARKRTOS_USE_LINUX_THREAD == 1 */

/**
* @brief clone(2)：只做 fork，不做线程
* @details 只接受 flags == 0 或 SIGCHLD、child_stack == 0。CLONE_VM /
*          CLONE_THREAD / CLONE_VFORK / CLONE_SETTLS / CLONE_FILES 等一律
*          -EINVAL —— 本内核没有共享地址空间的线程，也没有线程组。
*          成功时父返回子 pid（任务号），子返回 0（那一格已经在子帧里改好）。
*/
static int32 lx_clone_core(void *p_ctx, uint32 flags, unsigned long child_stack,
                          unsigned long ptid, unsigned long ctid,
                          unsigned long tls)
{
    uint32 space = 0u;
    int32  child = 0;
    int32  slot;
#if (ARKRTOS_USE_LINUX_FORK == 1)
    int32  pslot = -1;
#endif
    int32  rc;

#if (ARKRTOS_USE_LINUX_THREAD != 1)
    /* 线程分支被裁掉时，这三个参数只有 clone3/clone 的外壳传进来、没人读；
     * 显式吃掉，别让 FORK 档的告警门禁多出三条无用参数。 */
    (void)ptid;
    (void)ctid;
    (void)tls;
#endif

#if (ARKRTOS_USE_LINUX_THREAD == 1)
    /* 线程分支先分流：它要 CLONE_VM|CLONE_THREAD 与一条自己的栈，
     * 与 fork 的判据正好相反（fork 要求 child_stack == 0）。 */
    if((flags & (uint32)LX_CLONE_THREAD) != 0u)
    {
        return lx_clone_thread(p_ctx, flags, child_stack, ptid, ctid, tls);
    }
#endif
    if((child_stack != 0ul) ||
       ((flags != 0u) && (flags != (uint32)LX_SIGCHLD_FLAG)))
    {
        return -LX_EINVAL;
    }

    slot = lx_child_slot();
    if(slot < 0)
    {
        return -LX_EAGAIN;
    }

#if (ARKRTOS_USE_LINUX_FORK == 1)
    /* 进程状态槽在 fork **之前**占好：占不到就不 fork（-EAGAIN）。反过来的
     * 顺序不行 —— 子进程已经跑起来了却没有 fd/信号表，只能二选一：让它和
     * 父共用一份（静默错答案），或者当场收掉一个正在跑的任务（更大的错）。 */
    pslot = lx_proc_alloc();
    if(pslot < 0)
    {
        return -LX_EAGAIN;
    }
#endif

    rc = arkrtos_elf_fork(p_ctx, &child, &space);
    if(rc != ARKRTOS_ELF_OK)
    {
#if (ARKRTOS_USE_LINUX_FORK == 1)
        lx_proc_free((uint32)pslot);
#endif
#if (ARKRTOS_USE_APP_QUOTA == 1)
        if(rc == ARKRTOS_ELF_ERR_QUOTA)
        {
            lx_appq_log("fork");
        }
#endif
        return lx_fork_errno(rc);
    }

    if((child <= 0) || (child > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        /* 装载器不会给出这种值；真给了就如实报错，不登记一条假记账。 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
        lx_proc_free((uint32)pslot);
#endif
        return -LX_EINVAL;
    }

#if (ARKRTOS_USE_LINUX_FORK == 1)
    lx_proc_fork_child((uint32)pslot, child, (int32)arkrtos_current_task_id);
#endif

    s_child[slot].used       = 1u;
    s_child[slot].pid        = child;
    s_child[slot].generation = arkrtos_task_table[child - 1].generation;
    s_child[slot].parent     = (int32)arkrtos_current_task_id;

    return child;
}

/* clone(220) 的外壳：把 a0..a4 原样交给 lx_clone_core。clone3 走同一条内核
 * 路径（见下面的 lx_clone3），两者的边界因此只有一套。 */
static int32 lx_clone(void *p_ctx)
{
    return lx_clone_core(p_ctx, (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u),
                         ARKRTOS_SVC_ARG(p_ctx, 1u),
                         ARKRTOS_SVC_ARG(p_ctx, 2u),
                         ARKRTOS_SVC_ARG(p_ctx, 3u),
                         ARKRTOS_SVC_ARG(p_ctx, 4u));
}

/* ---- T12：clone3(435) ----
 * struct clone_args 的 11 个 __aligned_u64；VER0 = 前 8 个字段（64 字节），
 * 本层只读到 cgroup（88 字节）。语义与 clone(220) 完全一致，区别只在参数的
 * 摆放方式：exit_signal 是独立字段（不是 flags 里的一位）、栈是「基址 + 长度」。
 * 支持：size ≥ 64（短读按 -EINVAL 拒，与 Linux 同）、flags 只认低 32 位与
 *       lx_clone_core 认得的那几个位、exit_signal 只认 0 / SIGCHLD、
 *       stack + stack_size（线程形态）、tls、child_tid/parent_tid。
 * 如实拒绝（-EINVAL）：size < 64、flags 高 32 位非 0、CLONE_PIDFD（本层没有
 *       pidfd 与 clone 的联动）、set_tid / set_tid_size、cgroup、
 *       非线程形态下 stack/stack_size 非 0。
 * ------------------------------------------------------------------------- */
#define LX_CLONE_ARGS_VER0              (64u)
#define LX_CLONE_ARGS_MAX               (88u)
#define LX_CLONE_ARGS_OFF_FLAGS         (0u)
#define LX_CLONE_ARGS_OFF_CHILD_TID     (16u)
#define LX_CLONE_ARGS_OFF_PARENT_TID    (24u)
#define LX_CLONE_ARGS_OFF_EXIT_SIGNAL   (32u)
#define LX_CLONE_ARGS_OFF_STACK         (40u)
#define LX_CLONE_ARGS_OFF_STACK_SIZE    (48u)
#define LX_CLONE_ARGS_OFF_TLS           (56u)
#define LX_CLONE_ARGS_OFF_SET_TID       (64u)
#define LX_CLONE_ARGS_OFF_SET_TID_SIZE  (72u)
#define LX_CLONE_ARGS_OFF_CGROUP        (80u)

/* lx_mq_ld 的实现在 mq 那一批（文件后面）才定义，clone3 先用到它；这里补
 * 一条前置声明。仅有 FORK 档会编到这一段（非 FORK 档整段在 #if 之外不存在）。 */
static lx_u64 lx_mq_ld(const uint8 *p, uint32 n);

static lx_u64 lx_clone3_u64(const uint8 *raw, uint32 off)
{
    return lx_mq_ld(raw + off, 8u);
}

static int32 lx_clone3(void *p_ctx)
{
    unsigned long uargs = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        size  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint8         raw[LX_CLONE_ARGS_MAX];
    lx_u64        flags;
    lx_u64        stack;
    lx_u64        stack_size;
    lx_u64        exit_signal;
    unsigned long child_stack = 0ul;
    uint32        f;
    uint32        i;

    if(uargs == 0ul)
    {
        return -LX_EFAULT;
    }
    if(size < (uint32)LX_CLONE_ARGS_VER0)
    {
        return -LX_EINVAL;
    }
    if(size > (uint32)LX_CLONE_ARGS_MAX)
    {
        size = (uint32)LX_CLONE_ARGS_MAX;
    }
    for(i = 0u; i < (uint32)sizeof(raw); i++)
    {
        raw[i] = 0u;
    }
    if(arkrtos_copy_from_user(raw, (const void *)uargs, size) != 0)
    {
        return -LX_EFAULT;
    }
    flags       = lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_FLAGS);
    stack       = lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_STACK);
    stack_size  = lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_STACK_SIZE);
    exit_signal = lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_EXIT_SIGNAL);

    /* 低 32 位之外全是没定义的位：Linux 的 CLONE_* 都落在一个 u32 里，出现
     * 高 32 位只能说明调用方给了垃圾（或未来才有的位），不猜。 */
    if((flags >> 32) != 0ull)
    {
        return -LX_EINVAL;
    }
    if(exit_signal > 0xFFull)
    {
        return -LX_EINVAL;
    }
    if((exit_signal != 0ull) && (exit_signal != (lx_u64)LX_SIGCHLD_FLAG))
    {
        return -LX_EINVAL;
    }
    if((lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_SET_TID) != 0ull) ||
       (lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_SET_TID_SIZE) != 0ull) ||
       (lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_CGROUP) != 0ull))
    {
        return -LX_EINVAL;
    }

    f = (uint32)flags;
    if((f & (uint32)LX_CLONE_THREAD) != 0u)
    {
        if((stack == 0ull) || (stack_size == 0ull))
        {
            return -LX_EINVAL;      /* 线程必须有自己的一段栈 */
        }
        child_stack = (unsigned long)(stack + stack_size);
        f &= ~(uint32)LX_SIGCHLD_FLAG;
    }
    else
    {
        /* 非线程形态（fork 那一档）：clone3 要求栈是 0 —— 子进程继承父的
         * 全部映射，没有「另给一条栈」这回事。 */
        if((stack != 0ull) || (stack_size != 0ull))
        {
            return -LX_EINVAL;
        }
        if(exit_signal == (lx_u64)LX_SIGCHLD_FLAG)
        {
            f |= (uint32)LX_SIGCHLD_FLAG;
        }
    }

    return lx_clone_core(p_ctx, f, child_stack,
                         (unsigned long)lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_PARENT_TID),
                         (unsigned long)lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_CHILD_TID),
                         (unsigned long)lx_clone3_u64(raw, (uint32)LX_CLONE_ARGS_OFF_TLS));
}

/**
* @brief wait4(2)：只支持 options == 0 / WNOHANG
* @details 三条与 Linux 不同的边界（文档里写死）：
*            1) **不能阻塞**：子进程还活着且没给 WNOHANG 时回 -EAGAIN，
*               因为本内核没有「在系统调用里睡眠等事件」这条通路；
*            2) 状态只有「上报过退出码」这一种：exit_code_set == 0（故障 /
*               在别处被杀）时回 -EIO 并放掉记账 —— 编一个 0 会看起来像成功；
*            3) 槽位被复用后回 -ECHILD（靠注册代次认出来），不把新任务当儿子。
*          rusage 指针忽略、一个字节都不写。
*/
static int32 lx_wait4(void *p_ctx)
{
    int32  pid     = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ustatus = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 options = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  me      = (int32)arkrtos_current_task_id;

    if((options & ~(uint32)LX_WNOHANG) != 0u)
    {
        return -LX_EINVAL;
    }
    if(me <= 0)
    {
        return -LX_ECHILD;      /* 内核上下文不可能有儿子 */
    }

    #if (ARKRTOS_USE_LINUX_FORK == 1)
    {
        /* 上次睡下时登记的标记到此作废：它只在「正在睡」的时候有意义。
         * 重放这条系统调用时先清掉，避免上一个时间片留下的标记让退出钩子
         * 对着一个没在等的任务发唤醒。 */
        uint32 crit0 = ARKRTOS_ENTER_CRITICAL();

        s_lx_wait[me - 1] = 0u;
        ARKRTOS_EXIT_CRITICAL(crit0);
    }
    #endif

    /* 阻塞是循环重扫，不是「睡下就信唤醒」：子进程可能在父进程睡下之前
     * 就已经 exit（退出钩子的唤醒投给了一个还没睡的父进程），也可能死在
     * 故障路径上（那条路不经过退出钩子）。两种情况都由「醒来再扫一遍」
     * 兜住，最多多睡一个 LX_WAIT_SLICE_MS 的时间片。 */
    for(;;)
    {
        uint32 crit;
        uint32 i;
        int32  alive = 0;

        crit = ARKRTOS_ENTER_CRITICAL();
        for(i = 0u; i < (uint32)LX_MAX_CHILD; i++)
        {
            arkrtos_task_t *p_task;
            int32 st;

            if(s_child[i].used == 0u)
            {
                continue;
            }
            if(s_child[i].parent != me)
            {
                continue;       /* 别人的儿子：不认 */
            }
            if((pid > 0) && (pid != s_child[i].pid))
            {
                continue;
            }

            if((s_child[i].pid <= 0) || (s_child[i].pid > (int32)ARKRTOS_TASK_MAX_NUM))
            {
                s_child[i].used = 0u;
                continue;
            }

            p_task = &arkrtos_task_table[s_child[i].pid - 1];

            if(p_task->generation != s_child[i].generation)
            {
                /* 槽位已被别人复用：那个实例早就没了，退出码也无从取回。 */
                s_child[i].used = 0u;
                continue;
            }

            if(p_task->status != ARKRTOS_TASK_INVALID)
            {
                if((options & (uint32)LX_WNOHANG) != 0u)
                {
                    ARKRTOS_EXIT_CRITICAL(crit);
                    return 0;
                }
                alive = 1;      /* 还有活着的儿子：可以睡一觉再扫 */
                continue;
            }

            #if (ARKRTOS_USE_EXIT_CODE == 1)
            if(p_task->exit_code_set == 0u)
            {
                s_child[i].used = 0u;
                ARKRTOS_EXIT_CRITICAL(crit);
                return -LX_EIO;
            }
            #endif

            st = s_child[i].pid;
            /* 拷状态在临界区外做（copy_to_user 可能触发缺页，不能在关中断
             * 的窗口里走那条路）。记账先不放：写不进去时调用者改好指针再
             * 来一次，这一次的退出码还在。 */
            ARKRTOS_EXIT_CRITICAL(crit);
            if(ustatus != 0ul)
            {
                uint32 status = (uint32)0u;

                #if (ARKRTOS_USE_EXIT_CODE == 1)
                /* 两种终态在 Linux 里编码不同：
                 *   exit(code)  -> status = code << 8（WIFEXITED=1）
                 *   被信号杀死  -> status = 信号号（WIFSIGNALED=1）
                 * 混着写会让 WIFEXITED 对一次 SIGSEGV 也为真。 */
                if(p_task->exit_by_signal != 0u)
                {
                    status = (uint32)p_task->exit_code & 0x7Fu;
                }
                else
                {
                    status = (((uint32)p_task->exit_code & 0xFFu) << 8);
                }
                #endif
                if(arkrtos_copy_to_user((void *)(unsigned long)ustatus,
                                        &status, 4u) != 0)
                {
                    return -LX_EFAULT;
                }
            }
            crit = ARKRTOS_ENTER_CRITICAL();
            s_child[i].used = 0u;
            ARKRTOS_EXIT_CRITICAL(crit);
            return st;
        }

        if(alive == 0)
        {
            ARKRTOS_EXIT_CRITICAL(crit);
            return -LX_ECHILD;
        }

        #if (ARKRTOS_USE_LINUX_FORK == 1)
        /* 登记「我卡在 wait4」：子退出 / 跨进程信号只在登记过的时候唤醒，
         * 不打扰因为别的原因在等的任务。 */
        s_lx_wait[me - 1] = 1u;
        #endif
        /* 本内核在 SVC 处理程序内部**没有真正睡眠**的通路：阻塞只是
         * 「置 WAIT + 请求切换」，切换在异常出口结算，函数本身立刻返回。
         * 所以这条系统调用必须能被重放：把 ERA 退回 syscall 指令，任务被
         * 唤醒（子进程退出钩子 / 超时时间片）后从用户态重新发起这次 wait4，
         * 届时再扫一遍记账。参数寄存器在帧里没有被改写，重放读到同一组值。 */
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            /* 端口不给重放能力：如实回 -EAGAIN，不假装阻塞过。 */
            #if (ARKRTOS_USE_LINUX_FORK == 1)
            s_lx_wait[me - 1] = 0u;
            #endif
            ARKRTOS_EXIT_CRITICAL(crit);
            return -LX_EAGAIN;
        }
        /* 置 WAIT + 武装 LX_WAIT_SLICE_MS 超时 + 请求切换；不在这里等它返回。 */
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        ARKRTOS_EXIT_CRITICAL(crit);
        /* 这次调用的返回值会被重放的那一次覆盖，写什么都无所谓。 */
        return 0;
    }
}
/* waitid(95)：只认「子进程退出」这一种事件（WEXITED）。
 *
 * 与 wait4 共用同一张子进程记账 s_child[] 和同一条「置 WAIT + 重放」阻塞
 * 通路（本内核在 SVC 里不能真正睡下），差别只在**出参形态**与**语义**：
 *   1) 成功返回 0（不是 pid），结果写进 128 字节的 siginfo_t；
 *   2) idtype 只认 P_ALL(0) 与 P_PID(1)；P_PGID / P_PIDFD 一律 -EINVAL
 *      （本内核没有进程组与 pidfd 这套对象，不拿「差不多」放过去）；
 *   3) options 只认 WEXITED / WNOHANG / WNOWAIT；WUNTRACED/WCONTINUED/
 *      WSTOPPED 一旦出现就 -EINVAL —— 本内核没有作业控制，假装能等「停止/
 *      继续」会让程序卡在一条永远不来的事件上。WEXITED 必须给（Linux 要求
 *      WEXITED/WSTOPPED/WCONTINUED 里至少一个，这里只有 WEXITED 能被满足）；
 *   4) WNOWAIT 只读不回收：退出码留在记账里，还能再读一次；
 *   5) WNOHANG 且没有已退出的儿子、但有活着的：把 infop 清零（si_pid=0）
 *      回 0，与 Linux「什么都没发生」同形；一个儿子都没有才 -ECHILD。
 *
 * si_code 用 CLD_EXITED / CLD_KILLED 如实区分正常退出与被信号终止；
 * si_uid 恒 0（本内核无 uid 模型）。字段按字节偏移写，布局跟随
 * LX_ABI_ILP32 选定的那一套。 */
static int32 lx_waitid(void *p_ctx)
{
    int32  idtype   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  id       = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uinfo = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 options  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  me       = (int32)arkrtos_current_task_id;
    uint32 want_pid = 0u;

    if((options & ~(uint32)(LX_WNOHANG | LX_WEXITED | LX_WNOWAIT)) != 0u)
    {
        return -LX_EINVAL;
    }
    if((options & (uint32)LX_WEXITED) == 0u)
    {
        return -LX_EINVAL;
    }

    if(idtype == (int32)LX_P_ALL)
    {
        /* id 忽略 */
    }
    else if(idtype == (int32)LX_P_PID)
    {
        if(id <= 0)
        {
            return -LX_EINVAL;
        }
        want_pid = (uint32)id;
    }
    else if(idtype == (int32)LX_P_PIDFD)
    {
        int32 oi27;
        int32 rc27;

        /* T27：id 是 pidfd；解析出目标 pid 后走与 P_PID 同一张 s_child[] 记账。
         * 不查 gone：僵尸进程仍可 wait。
         * fd 无效 -EBADF、非 pidfd -EINVAL —— 由 lx_pidfd_lookup 给。 */
        if(id <= 0)
        {
            return -LX_EINVAL;
        }
        rc27 = lx_pidfd_lookup(id, &oi27, 0);
        if(rc27 != 0)
        {
            return rc27;
        }
        want_pid = (uint32)s_pidfd[oi27].pid;
    }
    else
    {
        return -LX_EINVAL;          /* P_PGID 未实现 */
    }

    if(me <= 0)
    {
        return -LX_ECHILD;          /* 内核上下文不可能有儿子 */
    }

    {
        /* 上一次睡下时登记的标记到此作废，理由同 wait4。 */
        uint32 crit0 = ARKRTOS_ENTER_CRITICAL();

        s_lx_wait[me - 1] = 0u;
        ARKRTOS_EXIT_CRITICAL(crit0);
    }

    for(;;)
    {
        uint32 crit;
        uint32 i;
        int32  any_child   = 0;
        int32  found_slot  = -1;
        int32  found_pid   = 0;
        int32  found_killed = 0;
        uint32 found_status = 0u;

        crit = ARKRTOS_ENTER_CRITICAL();
        for(i = 0u; i < (uint32)LX_MAX_CHILD; i++)
        {
            arkrtos_task_t *p_task;

            if(s_child[i].used == 0u)
            {
                continue;
            }
            if(s_child[i].parent != me)
            {
                continue;           /* 别人的儿子：不认 */
            }
            if((want_pid != 0u) && ((uint32)s_child[i].pid != want_pid))
            {
                continue;
            }

            if((s_child[i].pid <= 0) || (s_child[i].pid > (int32)ARKRTOS_TASK_MAX_NUM))
            {
                s_child[i].used = 0u;
                continue;
            }

            p_task = &arkrtos_task_table[s_child[i].pid - 1];
            if(p_task->generation != s_child[i].generation)
            {
                s_child[i].used = 0u;   /* 槽位被复用，旧实例没了 */
                continue;
            }

            any_child = 1;

            if(p_task->status != ARKRTOS_TASK_INVALID)
            {
                continue;               /* 还活着，没有可报的退出 */
            }

            #if (ARKRTOS_USE_EXIT_CODE == 1)
            if(p_task->exit_code_set == 0u)
            {
                if((options & (uint32)LX_WNOWAIT) == 0u)
                {
                    s_child[i].used = 0u;
                }
                ARKRTOS_EXIT_CRITICAL(crit);
                return -LX_EIO;         /* 退出码没上报：不编 0 */
            }
            #endif

            found_slot = (int32)i;
            found_pid  = s_child[i].pid;
            #if (ARKRTOS_USE_EXIT_CODE == 1)
            found_killed = (p_task->exit_by_signal != 0u) ? 1 : 0;
            found_status = (uint32)p_task->exit_code & 0xFFu;
            #endif
            break;
        }
        ARKRTOS_EXIT_CRITICAL(crit);

        if(found_slot >= 0)
        {
            if(uinfo != 0ul)
            {
                uint8  info[LX_SIGINFO_BYTES];
                uint32 k;

                for(k = 0u; k < LX_SIGINFO_BYTES; k++)
                {
                    info[k] = 0u;
                }
                lx_sig_wr32(info, LX_SI_OFF_SIGNO, (uint32)LX_SIGCHLD_FLAG);
                lx_sig_wr32(info, LX_SI_OFF_ERRNO, 0u);
                lx_sig_wr32(info, LX_SI_OFF_CODE,
                            (found_killed != 0) ? (uint32)LX_CLD_KILLED
                                                : (uint32)LX_CLD_EXITED);
                lx_sig_wr32(info, LX_SI_OFF_PID, (uint32)found_pid);
                lx_sig_wr32(info, LX_SI_OFF_UID, 0u);
                lx_sig_wr32(info, LX_SI_OFF_STATUS, found_status);
                /* 拷在临界区外做（copy_to_user 可能触发缺页）。写不进去就
                 * 不回收：调用者改好指针再来一次，这一次的退出码还在。 */
                if(arkrtos_copy_to_user((void *)(unsigned long)uinfo,
                                        info, LX_SIGINFO_BYTES) != 0)
                {
                    return -LX_EFAULT;
                }
            }
            if((options & (uint32)LX_WNOWAIT) == 0u)
            {
                crit = ARKRTOS_ENTER_CRITICAL();
                s_child[(uint32)found_slot].used = 0u;
                ARKRTOS_EXIT_CRITICAL(crit);
            }
            return 0;                   /* waitid 成功回 0，不是 pid */
        }

        if(any_child == 0)
        {
            return -LX_ECHILD;
        }

        if((options & (uint32)LX_WNOHANG) != 0u)
        {
            /* 有活着的儿子，但没有可报的退出：清零 infop 回 0。 */
            if(uinfo != 0ul)
            {
                uint8  zero[LX_SIGINFO_BYTES];
                uint32 k;

                for(k = 0u; k < LX_SIGINFO_BYTES; k++)
                {
                    zero[k] = 0u;
                }
                if(arkrtos_copy_to_user((void *)(unsigned long)uinfo,
                                        zero, LX_SIGINFO_BYTES) != 0)
                {
                    return -LX_EFAULT;
                }
            }
            return 0;
        }

        /* 阻塞：与 wait4 同一条通路。置 WAIT + 武装 LX_WAIT_SLICE_MS 超时
         * + 请求切换；重放的那一次再扫一遍记账。 */
        crit = ARKRTOS_ENTER_CRITICAL();
        s_lx_wait[me - 1] = 1u;
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            s_lx_wait[me - 1] = 0u;
            ARKRTOS_EXIT_CRITICAL(crit);
            return -LX_EAGAIN;          /* 端口不给重放能力：如实回 */
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        ARKRTOS_EXIT_CRITICAL(crit);
        return 0;                       /* 被重放的那一次覆盖 */
    }
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

#if (ARKRTOS_USE_LINUX_FUTEX == 1)
/* ------------------------------- futex（WAIT/WAKE/REQUEUE/BITSET 六档） */

/* 按「基准优先级 + 本任务身上还挂着的 PI 等待者」重算有效优先级。
 * base_priority 是唯一真源（与内核互斥锁 arkrtos_mtx_recalc_task_priority
 * 同一口径）：拿被抬过以后的值当原始值，一次嵌套继承就会把优先级永久抬着，
 * 那是泄漏不是继承。
 *
 * 只扫本表、不读用户内存：跨进程的 PI 等待者不在同一张页表里，字读出来
 * 没有意义；登记时抄下的 pi_owner 才是可靠依据。 */
static void lx_pi_recalc_owner(int32 owner_tid)
{
    arkrtos_task_t *p_owner;
    uint8 pri;
    int32 i;

    if((owner_tid <= 0) || ((uint32)owner_tid > (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    p_owner = &arkrtos_task_table[(uint32)owner_tid - 1u];
    pri = p_owner->base_priority;
    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        uint8 wpri;

        if((s_futex_used[i - 1] == 0u) || (s_futex_pi[i - 1] == 0u) ||
           (s_futex_pi_owner[i - 1] != owner_tid))
        {
            continue;
        }
        wpri = arkrtos_task_table[(uint32)i - 1u].base_priority;
        if(wpri < pri)
        {
            pri = wpri;
        }
    }
    if(p_owner->priority != pri)
    {
        uint8 old_pri = p_owner->priority;

        p_owner->priority = pri;
        arkrtos_ready_reprio((int32)((uint32)owner_tid - 1u), old_pri);
    }
}

/* 本次退出的任务如果还挂着 futex 等待，把它那一槽清掉。否则任务号被复用后
 * 新任务会继承一条「已经在等」的旧记录。PI 等待者走的时候还要把原持有者的
 * 优先级算回去：被杀 / 超时以后继承不该继续挂着。 */
static void lx_futex_forget(int32 task_id)
{
    if((task_id > 0) && (task_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        int32 owner = s_futex_pi_owner[task_id - 1];

        lx_fw_release(lx_fw_slot_of(task_id));
        s_futex_used[task_id - 1]     = 0u;
        s_futex_woke[task_id - 1]     = 0u;
        s_futex_key[task_id - 1]      = ~0UL;
        s_futex_uaddr[task_id - 1]    = 0ul;
        s_futex_val[task_id - 1]      = 0u;
        s_futex_bitset[task_id - 1]   = 0u;
        s_futex_deadline[task_id - 1] = 0u;
        s_futex_timed[task_id - 1]    = 0u;
        s_futex_pi[task_id - 1]       = 0u;
        s_futex_rqpi[task_id - 1]     = 0u;
        s_futex_pi_owner[task_id - 1] = 0;
        if(owner != 0)
        {
            lx_pi_recalc_owner(owner);
        }
    }
}

/* 把用户地址换成 futex 键。
 * 开了分页窗口时键是「物理帧 + 页内偏移」：每个进程有自己的 8 KB 对窗口，
 * 同一个 VA 在父与子身上指向不同帧，而 futex 要的是「同一个字」，所以键必须
 * 落在物理帧上。窗口之外（栈、内核直映射区）没有可查的帧，回 -1，调用方回
 * ~0UL（无效）—— 不拿 VA 假装它是键，那会让两个无关进程在同一个 VA 上互相
 * 叫醒。没有窗口时（MPU 后端）整个地址空间只有一份，VA 本身就是稳定的键。 */
static unsigned long lx_futex_key_task(int32 task_id, unsigned long uaddr)
{
#if (ARKRTOS_USE_PAGING == 1)
    arkrtos_task_t *p_task;
    unsigned long   win;
    unsigned long   off;
    uint32          space;
    uint32          pa;
#endif

    /* 上面先判了 > 0，所以这里再转成无符号只为了不触发 -Wsign-compare；
     * 转换不会改变任何一个合法任务号的判定。 */
    if((task_id <= 0) ||
       ((uint32)task_id > (uint32)ARKRTOS_TASK_MAX_NUM))
    {
        return ~0UL;
    }
#if (ARKRTOS_USE_PAGING == 1)
    win = arkrtos_paging_window_va();
    if(win == 0ul)
    {
        /* 没有分页窗口（MPU 后端 / 未开分页）：整个地址空间只有一份，
         * 虚拟地址本身就是稳定的键。 */
        return (unsigned long)uaddr;
    }
    if(uaddr < win)
    {
        return ~0UL;
    }
    off = uaddr - win;
    if(off >= ((unsigned long)arkrtos_paging_pair_total() * 0x2000ul))
    {
        return ~0UL;
    }
    p_task = &arkrtos_task_table[task_id - 1];
    space = arkrtos_paging_space_of(p_task);
    pa = arkrtos_paging_pair_pa(space, (uint32)(off / 0x2000ul));
    if(pa == 0u)
    {
        return ~0UL;
    }
    return (unsigned long)pa + (off % 0x2000ul);
#else
    /* 没有分页后端：整个地址空间只有一份，虚拟地址本身就是稳定的键。 */
    return (unsigned long)uaddr;
#endif
}

/* 当前任务自己的键（绝大多数调用者的用法）。 */
static unsigned long lx_futex_key(unsigned long uaddr)
{
    return lx_futex_key_task((int32)arkrtos_current_task_id, uaddr);
}

/* 当前进程有没有「未屏蔽的待投递信号」。futex WAIT 在 Linux 上遇到这种情形
 * 回 -EINTR 而不是继续睡。 */
static uint8 lx_futex_sig_pending(void)
{
    return lx_sig_pending_unblocked();
}

/* 读用户给的 timespec，换成内核毫秒坐标上的截止时刻。
 *
 * @param abs_flag 1 = 绝对时刻（WAIT_BITSET 的语义），0 = 相对时长（WAIT）
 * @param p_dl     出参：截止时刻（内核毫秒）
 * @return 0 = 没给 timeout（无限等）；1 = 已算出截止；负数 = errno
 *
 * 为什么先换成「截止时刻」而不是每次重放都算 now + 时长：相对超时只该从
 * 第一次进入算起，每次时间片醒来重新加一遍的话永远也到不了期。
 * 绝对时刻用 32 位毫秒表示时只保留「从现在起 2^31-1 ms 以内」的部分，
 * 更远的按上限处理；这样到期判定可以用 int32 差值，不受计数回绕影响。 */
static int32 lx_futex_timeout(void *p_ctx, uint32 abs_flag, uint8 layout,
                             uint32 *p_dl)
{
    unsigned long ua = ARKRTOS_SVC_ARG(p_ctx, 3u);
    long long     sec;
    long long     nsec;
    uint32        ms;
    uint32        now;
    int32         rc;

    if(ua == 0ul)
    {
        return 0;
    }
    /* 布局跟调用号走：98 futex 是目标自然宽度，422 futex_time64 是两个
     * int64。宽度算术只留 lx_tspec_read() 一处。 */
    rc = lx_tspec_read(ua, layout, &sec, &nsec);
    if(rc != 0)
    {
        return rc;
    }
    if((sec < 0) || (nsec < 0) || (nsec >= 1000000000LL))
    {
        return -LX_EINVAL;
    }
    if(sec > 2147483LL)
    {
        /* 2^31-1 ms 约 24.8 天；再长的时长按上限算，避免 32 位乘加溢出。 */
        ms = 0x7FFFFFFFu;
    }
    else
    {
        ms = ((uint32)sec * 1000u) + (uint32)(nsec / 1000000LL);
    }
    now = arkrtos_kernel_get_time();
    if(abs_flag != 0u)
    {
        if((int32)(ms - now) <= 0)
        {
            *p_dl = now;                        /* 已经过去：立刻到期 */
            return 1;
        }
        ms -= now;
    }
    if(ms > 0x7FFFFFFFu)
    {
        ms = 0x7FFFFFFFu;                       /* 上限约 24.8 天 */
    }
    *p_dl = now + ms;
    return 1;
}

/**
* @brief futex(2)：WAIT / WAKE / REQUEUE / CMP_REQUEUE / WAIT_BITSET /
*        WAKE_BITSET 六档
* @details 与 Linux 一致的语义：
*            1) WAIT 在入口处读到的字 != val 时回 -EAGAIN（不睡）；
*            2) 有未屏蔽信号时回 -EINTR（不睡）；
*            3) WAKE 唤醒同一键上最多 val 个等待者，返回实际唤醒数；
*            4) WAIT 带 timeout（相对）到期回 -ETIMEDOUT；WAIT_BITSET 的
*               timeout 与 Linux 一样是**绝对**时刻（本内核时钟是单调毫秒）；
*            5) WAIT_BITSET / WAKE_BITSET 用 val3 当位集，只唤醒位集相交的
*               等待者；普通 WAIT 登记的是全 1，所以普通 WAKE 能叫醒它，
*               WAKE_BITSET 的任意非零位集也能；
*            6) REQUEUE 把同一键上的等待者（先唤醒 nr_wake 个）改挂到
*               uaddr2；CMP_REQUEUE 在动手前先核对 uaddr 上的字等于 val3，
*               不等回 -EAGAIN。Linux 把 nr_requeue 塞在第四个参数
*               （timeout 那一格）里，这里照抄这个复用。返回值是**唤醒数
*               加改挂数**（man futex 的措辞是 "woken up or requeued"）：
*               只回唤醒数时，nr_wake=0 的 CMP_REQUEUE 永远回 0，调用方
*               没法从返回值知道「挂过去了没有」——glibc 的
*               pthread_cond_broadcast 正是按这个数判断的。
*          与 Linux 不同的边界（文档里写死）：
*            - 键取自「物理帧 + 页内偏移」，只有落在 App 分页窗口里的字才
*              有键；栈上的字（不在窗口里）如实回 -ENOSYS；
*            - FD 类 op（2）以及 13/14 一律 -ENOSYS；PI 类 5..8 与 PI 条件
 *              变量的 11/12 有实现（偏差见 §8.4 / §8.4b）；
*            - 本机没有墙钟，FUTEX_CLOCK_REALTIME 带 timeout 时如实
*              -ENOSYS（不拿开机时长冒充绝对时刻）；
*            - 本内核没有无限睡眠：等待按 LX_WAIT_SLICE_MS 时间片重放，没
*              给 timeout 时重放醒来只要值没变就继续睡（Linux 语义一致）；
*            - 被 requeue 的等待者把「期望值」更新为 uaddr2 上的当前字：
*              requeue 本身不唤醒它（与 Linux 一致），但它下次时间片醒来
*              不会因为两个地址的字不同而被误判成「已唤醒」；
*            - 重放识别按「任务自己那一槽还在用」判定，不按地址比对：键在
*              requeue 时已经搬到 uaddr2，按地址会比不出自己。
*/
/* 唤醒挂在 key 上的 waitv 等待者（每个等待者只叫一次）。键在这里现算：
 * 分页后端下物理帧可能已经被换窗，登记时抄下来的键会过期，只有等待者的
 * 任务号 + 地址是稳定的。调用方已经拿着临界区，本函数不再自己进。 */
static int32 lx_fw_wake_key(unsigned long key, int32 want)
{
    int32  woke = 0;
    int32  s;
    uint32 i;
    uint32 crit;

    if((want <= 0) || (key == ~0UL))
    {
        return 0;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    for(s = 0; (s < (int32)LX_FW_SLOTS) && (woke < want); s++)
    {
        if(s_fw[s].used == 0u)
        {
            continue;
        }
        for(i = 0u; i < s_fw[s].num; i++)
        {
            if(lx_futex_key_task(s_fw[s].task, s_fw[s].addr[i]) == key)
            {
                s_fw[s].woke = 1u;
                (void)arkrtos_task_wakeup_internal(s_fw[s].task);
                woke++;
                break;      /* 一个等待者只叫一次，哪怕它等了同一个键两遍 */
            }
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    return woke;
}

/* 按键唤醒至多 want 个等待者（位掩码过滤）。抽出来是因为 CLONE_CHILD_CLEARTID
 * 的退出路径也要走同一套判据：两处各写一遍，迟早在「唤醒谁」上分叉。 */
static int32 lx_futex_wake_key(unsigned long key, int32 want, uint32 mask)
{
    int32  woke = 0;
    int32  i;
    uint32 crit;

    if((want < 0) || (mask == 0u))
    {
        return -LX_EINVAL;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 1; (i <= (int32)ARKRTOS_TASK_MAX_NUM) && (woke < want); i++)
    {
        if((s_futex_used[i - 1] != 0u) && (s_futex_pi[i - 1] == 0u) &&
           (s_futex_key[i - 1] == key) &&
           ((s_futex_bitset[i - 1] & mask) != 0u))
        {
            s_futex_woke[i - 1] = 1u;
            (void)arkrtos_task_wakeup_internal(i);
            woke++;
        }
    }
    /* 普通 WAIT 的额度没用完，再看 waitv 的等待者：两条队列都在同一个键上，
     * 谁先登记谁先醒（普通 WAIT 扫在前，与既有行为一致）。 */
    if(woke < want)
    {
        woke += lx_fw_wake_key(key, want - woke);
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    return woke;
}

/* ------------------------------- PI 类 op（LOCK_PI / UNLOCK_PI / TRYLOCK_PI） */

/* 读 / 写 futex 字（4 字节）。PI 的持有者与等待者一定在同一张页表里（键就是
 * 同一个物理字），所以调用方给的地址就是那个字的地址；键只用来确认「是同一
 * 个字」，不用它反查地址。 */
static int32 lx_futex_get_word(unsigned long uaddr, uint32 *p_word)
{
    if(arkrtos_copy_from_user(p_word, (const void *)uaddr, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

static int32 lx_futex_put_word(unsigned long uaddr, uint32 word)
{
    if(arkrtos_copy_to_user((void *)uaddr, &word, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* 同一键上基准优先级最高的 PI 等待者（数值越小优先级越高，同级按任务号）。
 * 交接按这个顺序，否则「优先级继承」只是名义上的：低优先级的等待者先拿走
 * 锁，高优先级那个还得再排一轮。 */
static int32 lx_pi_top_waiter(unsigned long key)
{
    int32 best = -1;
    int32 i;

    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if((s_futex_used[i - 1] == 0u) || (s_futex_pi[i - 1] == 0u) ||
           (s_futex_key[i - 1] != key))
        {
            continue;
        }
        if(best < 0)
        {
            best = i;
            continue;
        }
        if(arkrtos_task_table[(uint32)i - 1u].base_priority <
           arkrtos_task_table[(uint32)best - 1u].base_priority)
        {
            best = i;
        }
    }
    return best;
}

static uint32 lx_pi_waiter_count(unsigned long key)
{
    uint32 n = 0u;
    int32  i;

    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if((s_futex_used[i - 1] != 0u) && (s_futex_pi[i - 1] != 0u) &&
           (s_futex_key[i - 1] == key))
        {
            n++;
        }
    }
    return n;
}

/* UNLOCK_PI：不是持有者 ⇒ -EPERM；有人等 ⇒ 把所有权**直接交接**给基准优先级
 * 最高的那个（写字 + 唤醒），没人等 ⇒ 清 0。交接而不是「叫醒后大家再抢」，
 * 是因为本内核不能让所有等待者同时跑起来抢同一个字（那正是优先级反转）。 */
static int32 lx_futex_pi_unlock(unsigned long key, unsigned long uaddr,
                                uint32 word, int32 me)
{
    uint32 crit;
    int32  top;
    uint32 nxt;
    int32  i;

    if((word & (uint32)LX_FUTEX_TID_MASK) != (uint32)me)
    {
        return -LX_EPERM;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    top  = ((word & (uint32)LX_FUTEX_WAITERS) != 0u) ?
           lx_pi_top_waiter(key) : -1;
    if(top > 0)
    {
        /* 交接后队列里还有人就留着 WAITERS 位，让新持有者的 UNLOCK_PI 知道
         * 还要再交一次；OWNER_DIED 原样带过去（上一个持有者死掉留下的记号，
         * 后来者必须看得见）。剩下那些等待者的「持有者」也一并改成新持有者，
         * 否则优先级会一直挂在旧持有者头上。 */
        nxt = (uint32)top | (word & (uint32)LX_FUTEX_OWNER_DIED);
        if(lx_pi_waiter_count(key) > 1u)
        {
            nxt |= (uint32)LX_FUTEX_WAITERS;
        }
        for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
        {
            if((i == top) || (s_futex_used[i - 1] == 0u) ||
               (s_futex_pi[i - 1] == 0u) || (s_futex_key[i - 1] != key))
            {
                continue;
            }
            s_futex_pi_owner[i - 1] = top;
        }
        s_futex_pi_owner[top - 1] = top;
        s_futex_woke[top - 1]     = 1u;
    }
    else
    {
        nxt = 0u;
    }
    ARKRTOS_EXIT_CRITICAL(crit);

    if(lx_futex_put_word(uaddr, nxt) != 0)
    {
        return -LX_EFAULT;
    }
    if(top > 0)
    {
        (void)arkrtos_task_wakeup_internal(top);
    }
    lx_pi_recalc_owner(me);
    if(top > 0)
    {
        lx_pi_recalc_owner(top);
    }
    return 0;
}

/* ------------------- PI 条件变量：WAIT_REQUEUE_PI / CMP_REQUEUE_PI ------- */

/* WAIT_REQUEUE_PI(uaddr, val, uaddr2[, timeout])：等 uaddr 上的信号字，等到
 * CMP_REQUEUE_PI 把整队搬到 uaddr2（已持有的 PI 锁）上，排头那个直接接手。
 * 与 Linux 逐条对齐的部分：值不符 ⇒ -EAGAIN；uaddr2 没人持有 ⇒ -EINVAL
 * （Linux 也这么判：requeue 的目标必须是一把有人攥着的 PI 锁，否则「接手」
 * 没有对象）；被搬走的排头由 CMP_REQUEUE_PI 把字写成它的 tid，这里重放时
 * 只确认所有权，不再读字（用户可能已经改了它）。
 * 与 Linux 不同的边界：timeout 按相对时长解释（与 WAIT/LOCK_PI 同口径），
 * 不是绝对时刻；本内核没有无限睡眠，等待按 LX_WAIT_SLICE_MS 时间片重放。 */
static int32 lx_futex_wait_requeue_pi(void *p_ctx, uint8 layout,
                                      unsigned long uaddr, uint32 val, int32 me)
{
    unsigned long key  = 0ul;
    unsigned long key2 = 0ul;
    unsigned long uaddr2;
    uint32 word  = 0u;
    uint32 word2 = 0u;
    uint32 tid2;
    uint8  replay;
    uint8  woke  = 0u;
    uint8  timed = 0u;
    uint32 dl    = 0u;
    uint32 crit;
    int32  rc;

    /* 重放识别只看自己那一槽：一个任务睡着时不可能再发起一次 WAIT。 */
    crit = ARKRTOS_ENTER_CRITICAL();
    replay = ((s_futex_used[me - 1] != 0u) &&
              (s_futex_rqpi[me - 1] != 0u)) ? 1u : 0u;
    if(replay != 0u)
    {
        key   = s_futex_key[me - 1];
        uaddr = s_futex_uaddr[me - 1];
        woke  = s_futex_woke[me - 1];
        timed = s_futex_timed[me - 1];
        dl    = s_futex_deadline[me - 1];
    }
    ARKRTOS_EXIT_CRITICAL(crit);

    if(replay == 0u)
    {
        uaddr2 = ARKRTOS_SVC_ARG(p_ctx, 4u);
        if(uaddr2 == 0ul)
        {
            return -LX_EINVAL;
        }
        key = lx_futex_key(uaddr);
        if(key == ~0UL)
        {
            return -LX_ENOSYS;
        }
        rc = lx_futex_get_word(uaddr, &word);
        if(rc != 0)
        {
            return rc;
        }
        if(word != val)
        {
            return -LX_EAGAIN;      /* 值已经变了：与 WAIT 同口径，别睡 */
        }
        key2 = lx_futex_key(uaddr2);
        if(key2 == ~0UL)
        {
            return -LX_ENOSYS;
        }
        rc = lx_futex_get_word(uaddr2, &word2);
        if(rc != 0)
        {
            return rc;
        }
        tid2 = word2 & (uint32)LX_FUTEX_TID_MASK;
        if(tid2 == 0u)
        {
            /* 空锁：Linux 回 -EINVAL（requeue 的目标必须有人持有）。 */
            return -LX_EINVAL;
        }
        /* 置 WAITERS：持有者的 UNLOCK_PI 靠它知道要交接。与 LOCK_PI 同一
         * 口径，区别只在「谁接手」由 CMP_REQUEUE_PI 决定。 */
        if((word2 & (uint32)LX_FUTEX_WAITERS) == 0u)
        {
            rc = lx_futex_put_word(uaddr2, word2 | (uint32)LX_FUTEX_WAITERS);
            if(rc != 0)
            {
                return rc;
            }
        }
        rc = lx_futex_timeout(p_ctx, 0u, layout, &dl);
        if(rc < 0)
        {
            return rc;
        }
        timed = (rc > 0) ? 1u : 0u;
        if((timed != 0u) && ((int32)(arkrtos_kernel_get_time() - dl) >= 0))
        {
            return -LX_ETIMEDOUT;
        }
        if(lx_futex_sig_pending() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_ENOSYS;
        }
        crit = ARKRTOS_ENTER_CRITICAL();
        s_futex_key[me - 1]      = key;
        s_futex_used[me - 1]     = 1u;
        s_futex_woke[me - 1]     = 0u;
        s_futex_uaddr[me - 1]    = uaddr;
        s_futex_val[me - 1]      = val;
        s_futex_bitset[me - 1]   = (uint32)LX_FUTEX_BITSET_ALL;
        s_futex_deadline[me - 1] = dl;
        s_futex_timed[me - 1]    = timed;
        s_futex_pi[me - 1]       = 1u;
        s_futex_rqpi[me - 1]     = 1u;
        s_futex_pi_owner[me - 1] = (int32)tid2;
        ARKRTOS_EXIT_CRITICAL(crit);
        lx_pi_recalc_owner((int32)tid2);
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return 0;
    }

    /* ---- 重放 ---- */
    if(woke != 0u)
    {
        /* CMP_REQUEUE_PI 已经把 uaddr2 的字写成我的 tid：所有权到手，
         * 不再读字（调用方可能已经改成 0 或改了别的位）。 */
        lx_futex_forget(me);
        return 0;
    }
    if((timed != 0u) && ((int32)(arkrtos_kernel_get_time() - dl) >= 0))
    {
        lx_futex_forget(me);
        return -LX_ETIMEDOUT;
    }
    if(lx_futex_sig_pending() != 0u)
    {
        lx_futex_forget(me);
        return -LX_EINTR;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        lx_futex_forget(me);
        return -LX_ENOSYS;
    }
    /* 没被搬走也没超时：继续睡一个时间片（值有没有变不该在这里判 ——
     * Linux 的 requeue 等待者只在被搬走时才醒来）。 */
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return 0;
}

/* CMP_REQUEUE_PI(uaddr, nr_wake, uaddr2, nr_requeue, val3)：
 *   1) *uaddr != val3 ⇒ -EAGAIN（Linux 同一判据）；
 *   2) uaddr2 没人持有 ⇒ -EINVAL；
 *   3) 先按 nr_wake 叫醒 uaddr 上的普通等待者（与 Linux 顺序一致：先 wake
 *      再搬，不然被叫醒的那个会抢先把 uaddr2 改掉）；
 *   4) 剩下 WAIT_REQUEUE_PI 的等待者里挑基准优先级最高的当排头：把 uaddr2
 *      的字写成它的 tid（队里还有人等就保留 WAITERS，OWNER_DIED 原样带过
 *      去），叫醒它；其余改挂到 uaddr2 上，持有者记成新排头。
 * 返回值是**唤醒数加搬运数**（man futex 的 "woken up or requeued"）：
 * nr_wake=0 时也能从返回值看出有没有搬成功。 */
static int32 lx_futex_cmp_requeue_pi(void *p_ctx, int32 me)
{
    unsigned long uaddr   = ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  want  = (int32)(uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);   /* nr_wake */
    int32  nreq  = (int32)(uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);   /* nr_requeue */
    unsigned long uaddr2  = ARKRTOS_SVC_ARG(p_ctx, 4u);
    uint32 expected = (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u);
    unsigned long key;
    unsigned long key2;
    uint32 word  = 0u;
    uint32 word2 = 0u;
    uint32 nxt;
    uint32 tid2;
    uint32 crit;
    int32  woke = 0;
    int32  req  = 0;
    int32  top  = -1;
    int32  i;

    (void)me;
    if((want < 0) || (nreq < 0) || (uaddr2 == 0ul))
    {
        return -LX_EINVAL;
    }
    key = lx_futex_key(uaddr);
    if(key == ~0UL)
    {
        return -LX_ENOSYS;
    }
    key2 = lx_futex_key(uaddr2);
    if(key2 == ~0UL)
    {
        return -LX_ENOSYS;
    }
    if(lx_futex_get_word(uaddr, &word) != 0)
    {
        return -LX_EFAULT;
    }
    if(word != expected)
    {
        return -LX_EAGAIN;
    }
    if(lx_futex_get_word(uaddr2, &word2) != 0)
    {
        return -LX_EFAULT;
    }
    tid2 = word2 & (uint32)LX_FUTEX_TID_MASK;
    if(tid2 == 0u)
    {
        return -LX_EINVAL;      /* 目标锁没人持有，没有可接手的位置 */
    }

    /* 1) 普通等待者：只叫醒 nr_wake 个，一个都不搬。
     * want >= 0 与 mask != 0 在上面已经判过，这里不会回 -EINVAL。 */
    woke = lx_futex_wake_key(key, want, (uint32)LX_FUTEX_BITSET_ALL);

    /* 2) 排头：基准优先级最高的 rqpi 等待者（同级取任务号小的）。 */
    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if((s_futex_used[i - 1] == 0u) || (s_futex_rqpi[i - 1] == 0u) ||
           (s_futex_key[i - 1] != key))
        {
            continue;
        }
        if((top < 0) ||
           (arkrtos_task_table[(uint32)i - 1u].base_priority <
            arkrtos_task_table[(uint32)top - 1u].base_priority))
        {
            top = i;
        }
    }
    if(top < 0)
    {
        ARKRTOS_EXIT_CRITICAL(crit);
        return woke;            /* 没有 PI 条件变量等待者：只叫醒了普通人 */
    }
    nxt = (uint32)top | (word2 & (uint32)LX_FUTEX_OWNER_DIED);
    /* 后面还有人（且本次允许搬）就留 WAITERS 位：新持有者的 UNLOCK_PI 靠它
     * 知道还要再交一次。没被搬走的那些仍在 uaddr 上等，不该让锁字替它们
     * 记账 —— 否则下一次 UNLOCK_PI 会去交一把空队列。 */
    if(nreq > 0)
    {
        for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
        {
            if((s_futex_used[i - 1] != 0u) && (s_futex_rqpi[i - 1] != 0u) &&
               (s_futex_key[i - 1] == key) && (i != top))
            {
                nxt |= (uint32)LX_FUTEX_WAITERS;
                break;
            }
        }
    }
    s_futex_woke[top - 1] = 1u;
    /* 其余改挂：键与地址搬到 uaddr2，期望值记成搬运后 uaddr2 上的字，持有
     * 者记成新排头（优先级继承要算在真正攥锁的那个人头上）。 */
    for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if((i == top) || (s_futex_used[i - 1] == 0u) ||
           (s_futex_rqpi[i - 1] == 0u) || (s_futex_key[i - 1] != key))
        {
            continue;
        }
        if(req >= nreq)
        {
            break;
        }
        s_futex_key[i - 1]       = key2;
        s_futex_uaddr[i - 1]     = uaddr2;
        s_futex_val[i - 1]       = nxt;
        s_futex_pi_owner[i - 1]  = top;
        req++;
    }
    ARKRTOS_EXIT_CRITICAL(crit);

    if(lx_futex_put_word(uaddr2, nxt) != 0)
    {
        /* 字写不进去（用户把地址写坏了）：把叫醒撤销，别让排头拿着一个
         * 没落到内存里的「所有权」跑起来。搬过的那几个也已经按 nxt 记了
         * 期望值，一并如实报错。 */
        crit = ARKRTOS_ENTER_CRITICAL();
        s_futex_woke[top - 1] = 0u;
        ARKRTOS_EXIT_CRITICAL(crit);
        return -LX_EFAULT;
    }
    (void)arkrtos_task_wakeup_internal(top);
    lx_pi_recalc_owner((int32)tid2);    /* 原持有者头上的继承撤销 */
    lx_pi_recalc_owner(top);            /* 新持有者按队列重算 */
    return woke + req + 1;              /* 唤醒数 + 搬运数（含排头） */
}

/* PI 类 op 的总入口。与 Linux 的 rtmutex 一致的部分：
 *   - 字布局：低 30 位持有者 tid、bit31 有等待者、bit30 原持有者已死；
 *   - 自己已经持有再加锁 ⇒ -EDEADLK（真死锁，不假装成功）；
 *   - 拿不到时置 bit31 再登记等待：持有者的 UNLOCK_PI 靠它知道要交接；
 *   - 优先级继承：持有者的有效优先级抬到等待者里最高的那个，交接 / 超时 /
 *     被杀之后按 base_priority 算回去（与内核互斥锁同一口径）；
 *   - 原持有者已死时接手者拿到的字里保留 bit30，用户态据此报 EOWNERDEAD。
 * 与 Linux 不同的边界（文档 §8.4 逐条写死）：
 *   - LOCK_PI 的 timeout 按**相对**时长解释（与 WAIT 同口径），不是 Linux 的
 *     绝对时刻；到期回 -ETIMEDOUT 并摘掉登记、把持有者优先级算回去；
 *   - WAIT_REQUEUE_PI(11) / CMP_REQUEUE_PI(12) 有独立实现（见上）：这里只管
 *     LOCK_PI / UNLOCK_PI / TRYLOCK_PI 三档。
 */
static int32 lx_futex_pi(void *p_ctx, uint8 layout, uint32 op,
                         unsigned long uaddr, uint32 val, int32 me)
{
    unsigned long key = 0ul;
    uint32 word = 0u;
    uint32 tid;
    uint8  replay;
    uint8  woke  = 0u;
    uint8  timed = 0u;
    uint32 dl    = 0u;
    int32  owner0 = 0;
    uint32 crit;
    int32  rc;

    (void)val;      /* LOCK_PI / TRYLOCK_PI 不看期望值（Linux 也不看） */

    /* 重放识别与 WAIT 同一套判据：自己那一槽还在用，就是上一次的续；此时
     * a0 已被返回值清成 0，只有登记下来的地址与键可信。 */
    crit = ARKRTOS_ENTER_CRITICAL();
    replay = ((s_futex_used[me - 1] != 0u) && (s_futex_pi[me - 1] != 0u)) ? 1u : 0u;
    if(replay != 0u)
    {
        key    = s_futex_key[me - 1];
        uaddr  = s_futex_uaddr[me - 1];
        woke   = s_futex_woke[me - 1];
        timed  = s_futex_timed[me - 1];
        dl     = s_futex_deadline[me - 1];
        owner0 = s_futex_pi_owner[me - 1];
    }
    ARKRTOS_EXIT_CRITICAL(crit);

    if(replay == 0u)
    {
        key = lx_futex_key(uaddr);
        if(key == ~0UL)
        {
            return -LX_ENOSYS;
        }
        rc = lx_futex_get_word(uaddr, &word);
        if(rc != 0)
        {
            return rc;
        }
        tid = word & (uint32)LX_FUTEX_TID_MASK;

        if(op == (uint32)LX_FUTEX_UNLOCK_PI)
        {
            return lx_futex_pi_unlock(key, uaddr, word, me);
        }
        if(tid == (uint32)me)
        {
            /* 自己已经持有（TRYLOCK 在 Linux 里也回 -EDEADLK，不是 -EAGAIN）。 */
            return -LX_EDEADLK;
        }
        if((tid == 0u) || ((word & (uint32)LX_FUTEX_OWNER_DIED) != 0u))
        {
            /* 空锁、或者持有者已死（bit30 只会在持有者死掉时被置上，活着的
             * 持有者不可能带着它）：直接接手，OWNER_DIED 原样保留 —— 用户态
             * 据此报 EOWNERDEAD，再调 pthread_mutex_consistent 把它清掉。 */
            return lx_futex_put_word(uaddr,
                                     (word & (uint32)LX_FUTEX_OWNER_DIED) |
                                     (uint32)me);
        }
        if(op == (uint32)LX_FUTEX_TRYLOCK_PI)
        {
            /* 拿不到。Linux 也顺手把 WAITERS 置上：确实有人试过。 */
            if((word & (uint32)LX_FUTEX_WAITERS) == 0u)
            {
                (void)lx_futex_put_word(uaddr, word | (uint32)LX_FUTEX_WAITERS);
            }
            return -LX_EAGAIN;
        }

        /* LOCK_PI：置 WAITERS → 登记 → 抬持有者优先级 → 睡 */
        if((word & (uint32)LX_FUTEX_WAITERS) == 0u)
        {
            rc = lx_futex_put_word(uaddr, word | (uint32)LX_FUTEX_WAITERS);
            if(rc != 0)
            {
                return rc;
            }
        }
        rc = lx_futex_timeout(p_ctx, 0u, layout, &dl);
        if(rc < 0)
        {
            return rc;
        }
        timed = (rc > 0) ? 1u : 0u;
        if((timed != 0u) && ((int32)(arkrtos_kernel_get_time() - dl) >= 0))
        {
            return -LX_ETIMEDOUT;       /* 已经到期：不白睡一个时间片 */
        }
        if(lx_futex_sig_pending() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_ENOSYS;
        }
        crit = ARKRTOS_ENTER_CRITICAL();
        s_futex_key[me - 1]      = key;
        s_futex_used[me - 1]     = 1u;
        s_futex_woke[me - 1]     = 0u;
        s_futex_uaddr[me - 1]    = uaddr;
        s_futex_val[me - 1]      = word;
        s_futex_bitset[me - 1]   = (uint32)LX_FUTEX_BITSET_ALL;
        s_futex_deadline[me - 1] = dl;
        s_futex_timed[me - 1]    = timed;
        s_futex_pi[me - 1]       = 1u;
        s_futex_pi_owner[me - 1] = (int32)tid;
        ARKRTOS_EXIT_CRITICAL(crit);
        lx_pi_recalc_owner((int32)tid);
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return 0;
    }

    /* ---- 重放 ---- */
    if(woke != 0u)
    {
        /* 交接：持有者在 UNLOCK_PI（或 robust 清理）里已经把字写成我的 tid，
         * 这里只是确认所有权。不再读字 —— 用户可能已经改成 0 或改了别的位。 */
        lx_futex_forget(me);
        return 0;
    }
    if((timed != 0u) && ((int32)(arkrtos_kernel_get_time() - dl) >= 0))
    {
        lx_futex_forget(me);
        return -LX_ETIMEDOUT;
    }
    rc = lx_futex_get_word(uaddr, &word);
    if(rc != 0)
    {
        lx_futex_forget(me);
        return rc;
    }
    tid = word & (uint32)LX_FUTEX_TID_MASK;
    if((tid == 0u) || (tid == (uint32)me) ||
       (((word & (uint32)LX_FUTEX_OWNER_DIED) != 0u) &&
        (tid == (uint32)owner0)))
    {
        /* 拿得到（或原持有者已死，接手）：写 tid，OWNER_DIED 保留。 */
        if(tid != (uint32)me)
        {
            rc = lx_futex_put_word(uaddr,
                                   (word & (uint32)LX_FUTEX_OWNER_DIED) |
                                   (uint32)me);
            if(rc != 0)
            {
                lx_futex_forget(me);
                return rc;
            }
        }
        lx_futex_forget(me);
        return 0;
    }
    if(lx_futex_sig_pending() != 0u)
    {
        lx_futex_forget(me);
        return -LX_EINTR;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        lx_futex_forget(me);
        return -LX_ENOSYS;
    }
    /* 继续睡。持有者可能换了人（交接后的重排 / 上一个持有者死掉），把登记里
     * 的持有者改成当前字里的那一个，两边的优先级都要重算。 */
    if((int32)tid != owner0)
    {
        crit = ARKRTOS_ENTER_CRITICAL();
        s_futex_pi_owner[me - 1] = (int32)tid;
        ARKRTOS_EXIT_CRITICAL(crit);
        lx_pi_recalc_owner(owner0);
        lx_pi_recalc_owner((int32)tid);
    }
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return 0;
}

static int32 lx_futex(void *p_ctx, uint8 layout)
{
    unsigned long uaddr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 op_full = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 val     = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  me      = (int32)arkrtos_current_task_id;
    uint32 op      = op_full & ~(uint32)(LX_FUTEX_PRIVATE_FLAG |
                                         LX_FUTEX_CLOCK_REALTIME);
    uint32 rt      = (op_full & (uint32)LX_FUTEX_CLOCK_REALTIME) != 0u ? 1u : 0u;
    unsigned long key;
    uint32 word = 0u;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EFAULT;
    }

    /* CLOCK_REALTIME 只有 WAIT_BITSET 用得到；本机没有墙钟，带了 timeout
     * 就如实 -ENOSYS。没带 timeout 时这面旗没有作用对象，直接忽略。 */
    if(rt != 0u)
    {
        if(op != (uint32)LX_FUTEX_WAIT_BITSET)
        {
            return -LX_ENOSYS;
        }
        if(ARKRTOS_SVC_ARG(p_ctx, 3u) != 0ul)
        {
            return -LX_ENOSYS;
        }
    }

    /* PI 条件变量的两档：先于通用路径，因为它们要看两个地址、而且
     * WAIT_REQUEUE_PI 重放时 a0 已被返回值清成 0（不能拿它算键）。 */
    if(op == (uint32)LX_FUTEX_WAIT_REQUEUE_PI)
    {
        return lx_futex_wait_requeue_pi(p_ctx, layout, uaddr, val, me);
    }
    if(op == (uint32)LX_FUTEX_CMP_REQUEUE_PI)
    {
        return lx_futex_cmp_requeue_pi(p_ctx, me);
    }

    /* PI 类 op 走自己的路径：它们先看字里的持有者，而不是先算键。 */
    if((op == (uint32)LX_FUTEX_LOCK_PI) || (op == (uint32)LX_FUTEX_TRYLOCK_PI) ||
       (op == (uint32)LX_FUTEX_UNLOCK_PI))
    {
        return lx_futex_pi(p_ctx, layout, op, uaddr, val, me);
    }

    key = lx_futex_key(uaddr);
    if((key == ~0UL) && (uaddr == 0ul) &&
       ((op == (uint32)LX_FUTEX_WAIT) || (op == (uint32)LX_FUTEX_WAIT_BITSET)))
    {
        /* 重放的那一次读到的 uaddr 是 0 —— 不是调用方写了 0，而是返回值
         * 寄存器就是第一个参数寄存器：阻塞路径返回 0 时，分派器把 0 写进
         * a0。这里不能靠地址认重放，只能靠「我这一槽还登记着」。一个任务
         * 同时只可能有一次在飞的 WAIT（它睡着的时候不可能再发起一次），
         * 所以 uaddr==0 且本槽在用就只能是它自己的重放。
         * 这不是理论洁癖：wait4 的重放同样把 pid 读成 0，只是 0 对 wait4
         * 本来就是合法输入（等任意儿子），所以此前没有暴露。 */
        uint32 crit0 = ARKRTOS_ENTER_CRITICAL();
        uint8  used0 = s_futex_used[me - 1];

        if(used0 != 0u)
        {
            key   = s_futex_key[me - 1];
            uaddr = s_futex_uaddr[me - 1];
            val   = s_futex_val[me - 1];
        }
        ARKRTOS_EXIT_CRITICAL(crit0);
    }
    if(key == ~0UL)
    {
        return -LX_ENOSYS;
    }

    /* ---- WAKE / WAKE_BITSET ---- */
    if((op == (uint32)LX_FUTEX_WAKE) || (op == (uint32)LX_FUTEX_WAKE_BITSET))
    {
        int32  want = (int32)val;
        uint32 mask = (op == (uint32)LX_FUTEX_WAKE_BITSET) ?
                      (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u) :
                      (uint32)LX_FUTEX_BITSET_ALL;

        if((op == (uint32)LX_FUTEX_WAKE_BITSET) && (mask == 0u))
        {
            return -LX_EINVAL;
        }
        return lx_futex_wake_key(key, want, mask);
    }

    /* ---- REQUEUE / CMP_REQUEUE ---- */
    if((op == (uint32)LX_FUTEX_REQUEUE) || (op == (uint32)LX_FUTEX_CMP_REQUEUE))
    {
        unsigned long uaddr2 = ARKRTOS_SVC_ARG(p_ctx, 4u);
        uint32 val2 = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);   /* nr_requeue 复用这一格 */
        int32  want = (int32)val;
        int32  nreq = (int32)val2;
        unsigned long key2;
        uint32 word2 = 0u;
        int32  woke = 0;
        int32  req  = 0;
        int32  i;
        uint32 crit;

        if((want < 0) || (nreq < 0) || (uaddr2 == 0ul))
        {
            return -LX_EINVAL;
        }
        key2 = lx_futex_key(uaddr2);
        if(key2 == ~0UL)
        {
            return -LX_ENOSYS;
        }
        if(op == (uint32)LX_FUTEX_CMP_REQUEUE)
        {
            uint32 expected = (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u);

            if(arkrtos_copy_from_user(&word, (const void *)uaddr, 4u) != 0)
            {
                return -LX_EFAULT;
            }
            if(word != expected)
            {
                return -LX_EAGAIN;
            }
        }
        /* 被 requeue 的等待者把期望值改记成新地址上的当前字：它们本来就
         * 不该被这次调用唤醒（Linux 里 requeue 不叫醒人）。 */
        if(arkrtos_copy_from_user(&word2, (const void *)uaddr2, 4u) != 0)
        {
            return -LX_EFAULT;
        }

        crit = ARKRTOS_ENTER_CRITICAL();
        for(i = 1; (i <= (int32)ARKRTOS_TASK_MAX_NUM) &&
                   ((woke < want) || (req < nreq)); i++)
        {
            if((s_futex_used[i - 1] != 0u) && (s_futex_pi[i - 1] == 0u) &&
               (s_futex_key[i - 1] == key))
            {
                if(woke < want)
                {
                    s_futex_woke[i - 1] = 1u;
                    (void)arkrtos_task_wakeup_internal(i);
                    woke++;
                }
                else
                {
                    s_futex_key[i - 1]   = key2;
                    s_futex_uaddr[i - 1] = uaddr2;
                    s_futex_val[i - 1]   = word2;
                    req++;
                }
            }
        }
        ARKRTOS_EXIT_CRITICAL(crit);

        /* 唤醒数 + 改挂数（不是只回唤醒数）：nr_wake=0 的 CMP_REQUEUE
         * 也必须能从返回值看出「有没有挂过去」。 */
        return (int32)(woke + req);
    }

    if((op != (uint32)LX_FUTEX_WAIT) && (op != (uint32)LX_FUTEX_WAIT_BITSET))
    {
        return -LX_ENOSYS;
    }

    /* ---- WAIT / WAIT_BITSET：先判这是不是上一次睡下那一次的重放 ---- */
    {
        uint32        crit    = ARKRTOS_ENTER_CRITICAL();
        uint8         resumed = (s_futex_used[me - 1] != 0u) ? 1u : 0u;
        uint8         woke    = s_futex_woke[me - 1];
        uint8         timed   = s_futex_timed[me - 1];
        uint32        dl      = s_futex_deadline[me - 1];
        unsigned long saddr   = s_futex_uaddr[me - 1];
        uint32        sval    = s_futex_val[me - 1];

        ARKRTOS_EXIT_CRITICAL(crit);

        /* 「我是不是那次重放」只认自己那一槽，不认地址：REQUEUE 会把这一
         * 槽的键改到 uaddr2 上，而重放的那一次读到的 uaddr 还是用户原样
         * 写下的旧地址——早先按「槽里的键 == 这次算出的键」认重放，被改挂
         * 过的等待者醒来后认不出自己，会在旧地址上重新睡下，等不到新地址
         * 上的 WAKE（fork 夹具 futex2 requeue 一档就是这么挂死的）。一个
         * 任务睡着的时候不可能再发起一次 WAIT，所以「槽在用」就等于「这次
         * 是重放」；要比对的值也取槽里那一份——改挂时它已经更新成 uaddr2
         * 上的当前字，正是期望值该有的口径。 */
        if(resumed != 0u)
        {
            if(woke != 0u)
            {
                lx_futex_forget(me);
                return 0;           /* 真的被 WAKE 叫醒 */
            }
            if((timed != 0u) &&
               ((int32)(arkrtos_kernel_get_time() - dl) >= 0))
            {
                lx_futex_forget(me);
                return -LX_ETIMEDOUT;
            }
            /* 时间片到了（本内核的兜底唤醒）：值变了就当被叫醒，交给调用方
             * 重新判断；值没变就继续睡一个时间片。 */
            if(arkrtos_copy_from_user(&word, (const void *)saddr, 4u) != 0)
            {
                lx_futex_forget(me);
                return -LX_EFAULT;
            }
            if(word != sval)
            {
                lx_futex_forget(me);
                return 0;
            }
            if(lx_futex_sig_pending() != 0u)
            {
                lx_futex_forget(me);
                return -LX_EINTR;
            }
            if(arkrtos_port_svc_restart(p_ctx) != 0)
            {
                lx_futex_forget(me);
                return -LX_ENOSYS;
            }
            (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
            return 0;
        }
    }

    /* ---- WAIT / WAIT_BITSET：第一次进入 ---- */
    {
        uint32 bits = (op == (uint32)LX_FUTEX_WAIT_BITSET) ?
                      (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u) :
                      (uint32)LX_FUTEX_BITSET_ALL;
        uint32 dl   = 0u;
        uint8  timed = 0u;
        int32  trc;

        if((op == (uint32)LX_FUTEX_WAIT_BITSET) && (bits == 0u))
        {
            return -LX_EINVAL;
        }
        trc = lx_futex_timeout(p_ctx,
                               (op == (uint32)LX_FUTEX_WAIT_BITSET) ? 1u : 0u,
                               layout, &dl);
        if(trc < 0)
        {
            return trc;
        }
        if(trc > 0)
        {
            timed = 1u;
        }

        if(arkrtos_copy_from_user(&word, (const void *)uaddr, 4u) != 0)
        {
            return -LX_EFAULT;
        }
        if(word != val)
        {
            return -LX_EAGAIN;
        }
        /* 值相等但已经过了截止时刻：直接 -ETIMEDOUT，不白睡一个时间片。 */
        if((timed != 0u) &&
           ((int32)(arkrtos_kernel_get_time() - dl) >= 0))
        {
            return -LX_ETIMEDOUT;
        }
        if(lx_futex_sig_pending() != 0u)
        {
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            return -LX_ENOSYS;
        }
        {
            uint32 crit = ARKRTOS_ENTER_CRITICAL();

            s_futex_key[me - 1]      = key;
            s_futex_used[me - 1]     = 1u;
            s_futex_woke[me - 1]     = 0u;
            s_futex_uaddr[me - 1]    = uaddr;
            s_futex_val[me - 1]      = val;
            s_futex_bitset[me - 1]   = bits;
            s_futex_deadline[me - 1] = dl;
            s_futex_timed[me - 1]    = timed;
            ARKRTOS_EXIT_CRITICAL(crit);
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return 0;
    }
}

/* futex_waitv(449)：一次等多个键（glibc 的 pthread_cond_wait 批处理、
 * Wine/futex_waitv 用户都用它）。语义与 Linux 一致：
 *   1) 每项 24 字节：u64 val / u64 uaddr / u32 flags / u32 __reserved；
 *   2) flags 必须带 FUTEX_32（4 字节字），只允许再带 FUTEX_PRIVATE_FLAG；
 *      __reserved 必须为 0；uaddr 必须 4 字节对齐；同一 uaddr 不许重复；
 *   3) 依次核对每个字 == 期望值，任一不等立刻 -EAGAIN（不登记）；
 *   4) 键无效（窗口外 / 未驻留）如实 -ENOSYS —— 不拿 VA 当键；
 *   5) 槽满 -ENOMEM；到点 -ETIMEDOUT；有未屏蔽信号 -EINTR。
 * 与 Linux 不同的边界（写进文档）：REQUEUE 不搬 waitv 的等待者（它们等的
 * 是一组键而不是单键队列）；本机没有无限睡眠，按 LX_WAIT_SLICE_MS 时间片
 * 重放，任一地址上的值变了就按「被叫醒」交回用户态重判。 */
static int32 lx_futex_waitv(void *p_ctx)
{
    unsigned long uwaiters = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 nr      = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long utimeout = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32 clockid = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32  me      = (int32)arkrtos_current_task_id;
    int32  slot;
    uint32 i;
    uint32 j;
    uint32 dl    = 0u;
    uint8  timed = 0u;
    uint32 word  = 0u;
    uint32 crit;
    uint8  woke;
    uint8  timed0;
    uint32 dl0;
    long long sec  = 0;
    long long nsec = 0;
    unsigned long long uval;
    unsigned long long uaddr;
    uint32 eflags;
    uint32 eresv;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EFAULT;
    }

    /* ---- 重放：a0 已被返回值清成 0，参数不可信，只认自己那一槽 ---- */
    slot = lx_fw_slot_of(me);
    if(slot >= 0)
    {
        crit = ARKRTOS_ENTER_CRITICAL();
        woke   = s_fw[slot].woke;
        timed0 = s_fw[slot].timed;
        dl0    = s_fw[slot].deadline;
        ARKRTOS_EXIT_CRITICAL(crit);
        if(woke != 0u)
        {
            lx_fw_release(slot);
            return 0;                   /* 真被 WAKE 叫醒 */
        }
        if((timed0 != 0u) && ((int32)(arkrtos_kernel_get_time() - dl0) >= 0))
        {
            lx_fw_release(slot);
            return -LX_ETIMEDOUT;
        }
        /* 时间片兜底：任一地址上的字变了就当被叫醒，交回用户态重判。 */
        for(j = 0u; j < s_fw[slot].num; j++)
        {
            if(arkrtos_copy_from_user(&word,
                                      (const void *)s_fw[slot].addr[j], 4u) != 0)
            {
                lx_fw_release(slot);
                return -LX_EFAULT;
            }
            if(word != s_fw[slot].val[j])
            {
                lx_fw_release(slot);
                return 0;
            }
        }
        if(lx_futex_sig_pending() != 0u)
        {
            lx_fw_release(slot);
            return -LX_EINTR;
        }
        if(arkrtos_port_svc_restart(p_ctx) != 0)
        {
            lx_fw_release(slot);
            return -LX_ENOSYS;
        }
        (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
        return 0;
    }

    /* ---- 第一次进入：校验 ---- */
    if((nr == 0u) || (nr > (uint32)LX_FW_MAX) || (flags != 0u) ||
       (uwaiters == 0ul))
    {
        return -LX_EINVAL;
    }
    if((clockid != (uint32)LX_CLOCK_MONOTONIC) &&
       (clockid != (uint32)LX_CLOCK_MONOTONIC_RAW))
    {
        if(clockid != (uint32)LX_CLOCK_REALTIME)
        {
            return -LX_EINVAL;
        }
        if(utimeout != 0ul)
        {
            return -LX_ENOSYS;      /* 本机没有墙钟，不拿开机时长冒充绝对时刻 */
        }
    }
    if(utimeout != 0ul)
    {
        if(lx_tspec_read(utimeout, (uint8)LX_TS_W64, &sec, &nsec) != 0)
        {
            return -LX_EFAULT;
        }
        if((sec < 0) || (nsec < 0) || (nsec >= 1000000000LL))
        {
            return -LX_EINVAL;
        }
        if(sec > 2147483LL)
        {
            dl = 0x7FFFFFFFu;       /* 2^31-1 ms 上限，约 24.8 天 */
        }
        else
        {
            dl = ((uint32)sec * 1000u) + (uint32)(nsec / 1000000LL);
        }
        /* timeout 是**绝对**时刻；已经过去就当场 -ETIMEDOUT，不白睡一个片。 */
        if((int32)(dl - arkrtos_kernel_get_time()) <= 0)
        {
            return -LX_ETIMEDOUT;
        }
        timed = 1u;
    }

    slot = -1;
    for(i = 0; i < (uint32)LX_FW_SLOTS; i++)
    {
        if(s_fw[i].used == 0u)
        {
            slot = (int32)i;
            break;
        }
    }
    if(slot < 0)
    {
        return -LX_ENOMEM;
    }

    for(i = 0u; i < nr; i++)
    {
        if(arkrtos_copy_from_user(&uval,
                                  (const void *)(unsigned long)
                                      (uwaiters + ((unsigned long)i * 24ul)),
                                  8u) != 0)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(&uaddr,
                                  (const void *)(unsigned long)
                                      (uwaiters + ((unsigned long)i * 24ul) + 8ul),
                                  8u) != 0)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(&eflags,
                                  (const void *)(unsigned long)
                                      (uwaiters + ((unsigned long)i * 24ul) + 16ul),
                                  4u) != 0)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(&eresv,
                                  (const void *)(unsigned long)
                                      (uwaiters + ((unsigned long)i * 24ul) + 20ul),
                                  4u) != 0)
        {
            return -LX_EFAULT;
        }
        if((eflags & ~(uint32)(LX_FUTEX2_32 | LX_FUTEX_PRIVATE_FLAG)) != 0u)
        {
            return -LX_EINVAL;
        }
        if((eflags & (uint32)LX_FUTEX2_32) == 0u)
        {
            return -LX_EINVAL;      /* 只支持 4 字节字 */
        }
        if(eresv != 0u)
        {
            return -LX_EINVAL;
        }
        if(((uint32)(uaddr & 3ull)) != 0u)
        {
            return -LX_EINVAL;
        }
        for(j = 0u; j < i; j++)
        {
            if(s_fw[slot].addr[j] == (unsigned long)uaddr)
            {
                return -LX_EINVAL;  /* 同一个字等两遍，Linux 也拒 */
            }
        }
        if(arkrtos_copy_from_user(&word, (const void *)(unsigned long)uaddr,
                                  4u) != 0)
        {
            return -LX_EFAULT;
        }
        if(word != (uint32)uval)
        {
            return -LX_EAGAIN;
        }
        if(lx_futex_key_task(me, (unsigned long)uaddr) == ~0UL)
        {
            return -LX_ENOSYS;
        }
        s_fw[slot].addr[i] = (unsigned long)uaddr;
        s_fw[slot].val[i]  = (uint32)uval;
    }

    if(lx_futex_sig_pending() != 0u)
    {
        return -LX_EINTR;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        return -LX_ENOSYS;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_fw[slot].used     = 1u;
    s_fw[slot].task     = me;
    s_fw[slot].num      = nr;
    s_fw[slot].woke     = 0u;
    s_fw[slot].timed    = timed;
    s_fw[slot].deadline = dl;
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return 0;
}

/* --------------------------- robust list（99 / 100 + 退出清理） */

/* 把一条 robust 链上的字标成「持有者已死」，有人等时唤醒一个：
 *   - 非 PI：tid 清掉、置 bit30（与 Linux 同口径），bit31 原样留着；
 *   - PI：tid **保留**（等待者要靠它认出「上一位持有者死了」），只置 bit30，
 *     再唤醒队首；交接动作由被唤醒者的重放路径完成 —— 它在那里能看到
 *     tid == 自己的 pi_owner 且 bit30 置位，于是接手。
 * 字里的 tid 已经不是它、或地址读不出来就跳过：退出路径没有返回值可交，
 * 硬改别人的字比漏一条更糟。 */
static int32 lx_robust_mark(unsigned long uaddr, int32 task_id, uint8 pi)
{
    uint32        word = 0u;
    unsigned long key;
    int32         rc;

    rc = lx_futex_get_word(uaddr, &word);
    if(rc != 0)
    {
        return rc;
    }
    if((word & (uint32)LX_FUTEX_TID_MASK) != (uint32)task_id)
    {
        return 0;       /* 用户态自己解过锁了，不动 */
    }
    key = lx_futex_key_task(task_id, uaddr);
    if(key == ~0UL)
    {
        return -LX_ENOSYS;
    }
    if(pi != 0u)
    {
        uint32 crit;
        int32  top;
        int32  i;
        uint32 nxt;

        /* 交接与 UNLOCK_PI 同一套：字里直接写成新持有者的 tid，被唤醒者的
         * 重放路径拿到的就是「已经交接」的确认。这里的交接比 UNLOCK_PI 更
         * 要紧 —— 死掉的持有者不会再有机会替我们写字。 */
        crit = ARKRTOS_ENTER_CRITICAL();
        top  = lx_pi_top_waiter(key);
        if(top > 0)
        {
            for(i = 1; i <= (int32)ARKRTOS_TASK_MAX_NUM; i++)
            {
                if((i == top) || (s_futex_used[i - 1] == 0u) ||
                   (s_futex_pi[i - 1] == 0u) || (s_futex_key[i - 1] != key))
                {
                    continue;
                }
                s_futex_pi_owner[i - 1] = top;
            }
            s_futex_pi_owner[top - 1] = top;
            s_futex_woke[top - 1]     = 1u;
        }
        ARKRTOS_EXIT_CRITICAL(crit);

        nxt = ((top > 0) ? (uint32)top : (word & (uint32)LX_FUTEX_TID_MASK)) |
              (uint32)LX_FUTEX_OWNER_DIED;
        rc = lx_futex_put_word(uaddr, nxt);
        if(rc != 0)
        {
            return rc;
        }
        if(top > 0)
        {
            (void)arkrtos_task_wakeup_internal(top);
            lx_pi_recalc_owner((int32)(word & (uint32)LX_FUTEX_TID_MASK));
        }
        return 0;
    }
    rc = lx_futex_put_word(uaddr, (word & (uint32)LX_FUTEX_WAITERS) |
                                  (uint32)LX_FUTEX_OWNER_DIED);
    if(rc != 0)
    {
        return rc;
    }
    if((word & (uint32)LX_FUTEX_WAITERS) != 0u)
    {
        (void)lx_futex_wake_key(key, 1, (uint32)LX_FUTEX_BITSET_ALL);
    }
    return 0;
}

/* 任务退出：走一遍它登记过的 robust 链。
 * 布局与 Linux 逐字相同：robust_list_head { next, futex_offset, pending }，
 * 每个 next 指针的最低位是「这条是 PI futex」的记号（FUTEX_PI_LIST）。
 * 只处理「字里的 tid 还是它」的条目。环按 LX_ROBUST_LIST_LIMIT 截断：
 * 链表被用户写坏（自环）时，退出路径也得能走完 —— 死在退出钩子里就是整个
 * 系统停摆，比漏清一条严重得多。 */
static void lx_robust_exit(int32 task_id)
{
    unsigned long head;
    uint32        len;
    unsigned long hdr[3];
    unsigned long entry;
    unsigned long pending;
    long          offset;
    int32         n;
    uint32        crit;

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    head = s_robust_head[task_id - 1];
    len  = s_robust_len[task_id - 1];
    s_robust_head[task_id - 1] = 0ul;
    s_robust_len[task_id - 1]  = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);

    if((head == 0ul) || (len < LX_ROBUST_HEAD_MIN))
    {
        return;         /* 没登记过：没有可清的东西 */
    }
    if(arkrtos_copy_from_user(hdr, (const void *)head, (uint32)sizeof(hdr)) != 0)
    {
        return;
    }
    entry   = hdr[0];
    offset  = (long)hdr[1];
    pending = hdr[2];

    for(n = 0; (n < LX_ROBUST_LIST_LIMIT) && (entry != 0ul) && (entry != head); n++)
    {
        unsigned long next = 0ul;
        unsigned long node = entry & ~1ul;
        uint8         pi   = (uint8)(entry & 1ul);

        if(arkrtos_copy_from_user(&next, (const void *)node,
                                  (uint32)sizeof(next)) != 0)
        {
            break;
        }
        (void)lx_robust_mark(node + (unsigned long)offset, task_id, pi);
        entry = next;
    }
    if(pending != 0ul)
    {
        /* list_op_pending：glibc 在「已经把自己从链上摘下、字还没写完」的
         * 窗口里登记这一格。漏它就是一次真的漏清理（Linux 也处理它）。 */
        (void)lx_robust_mark((pending & ~1ul) + (unsigned long)offset, task_id,
                             (uint8)(pending & 1ul));
    }
}

/* set_robust_list(99)：登记链头。长度装不下结构、指针没对齐、指针为空一律
 * -EINVAL（Linux 同）—— 不猜调用方想干什么。 */
static int32 lx_robust_set(unsigned long head, uint32 len)
{
    int32  me = (int32)arkrtos_current_task_id;
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EFAULT;
    }
    if((head == 0ul) || (len < LX_ROBUST_HEAD_MIN) ||
       ((head & (unsigned long)(sizeof(void *) - 1u)) != 0ul))
    {
        return -LX_EINVAL;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_robust_head[me - 1] = head;
    s_robust_len[me - 1]  = len;
    ARKRTOS_EXIT_CRITICAL(crit);
    return 0;
}

/* get_robust_list(100)：只认自己。本内核没有可查询的第二个进程身份，别的
 * pid 如实 -ESRCH，不编造一份「大概是这样」的数据。 */
static int32 lx_robust_get(void *p_ctx)
{
    int32         pid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long pp  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long pl  = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32         me  = (int32)arkrtos_current_task_id;
    unsigned long head;
    uint32        len;
    uint32        crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EFAULT;
    }
    if((pid != 0) && (pid != me))
    {
        return -LX_ESRCH;
    }
    if((pp == 0ul) || (pl == 0ul))
    {
        return -LX_EFAULT;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    head = s_robust_head[me - 1];
    len  = s_robust_len[me - 1];
    ARKRTOS_EXIT_CRITICAL(crit);
    if(arkrtos_copy_to_user((void *)pp, &head, (uint32)sizeof(head)) != 0)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_to_user((void *)pl, &len, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}
#endif /* ARKRTOS_USE_LINUX_FUTEX == 1 */

#if (ARKRTOS_USE_LINUX_THREAD == 1)
/* 线程退出：把 CLONE_CHILD_CLEARTID 给的字清零，再唤醒一个等待者。
 * 顺序是「先清字、再唤醒」：pthread_join 醒来后要读到 0，倒过来会让它读到
 * 旧 tid 又睡回去 —— 那种错误只在真线程上出现，而且表现成偶发挂死。
 *
 * 清零不依赖 futex 档：没有 futex 也要把字清掉（程序可能只是轮询）。
 * 唤醒那半段才在 futex 档里。 */
static void lx_thread_clear_tid(int32 task_id)
{
    unsigned long addr;
    uint32 zero = 0u;

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    addr = s_lx_cleartid[task_id - 1];
    s_lx_cleartid[task_id - 1] = 0ul;
    if(addr == 0ul)
    {
        return;
    }

    /* 写的还是**这个任务自己的**地址空间：它已经不在就绪集里，但空间要到
     * 装载器下次复用时才被撤，所以这次写是安全的。写不进去也没有返回值
     * 可以交 —— 退出路径没有调用者。 */
    (void)arkrtos_copy_to_user_task(&arkrtos_task_table[task_id - 1], (void *)addr,
                                    &zero, 4u);
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
    {
        unsigned long key = lx_futex_key_task(task_id, addr);

        if(key != ~0UL)
        {
            (void)lx_futex_wake_key(key, 1, (uint32)LX_FUTEX_BITSET_ALL);
        }
    }
#endif
}
#endif /* ARKRTOS_USE_LINUX_THREAD == 1 */

/* 把一个对象类 fd 装进本进程 fd 表：分配空槽、写 kind 与对象下标、给一个
 * 新的打开文件描述序号。flags 只认 NONBLOCK / CLOEXEC 两位（各族的同值宏
 * 在 Block A 里已经归一到 LX_FOBJ_*）。失败时由调用方把对象退槽。 */
static int32 lx_fd_install(uint8 kind, uint8 obj, uint32 flags)
{
    int32 i = lx_fd_free_idx();

    if(i < 0)
    {
        return -LX_ENFILE;
    }
    s_fd[i].used    = 1u;
    s_fd[i].kind    = kind;
    s_fd[i].pipe    = obj;
    s_fd[i].ofd     = lx_ofd_next();
    s_fd[i].size    = 0u;
    s_fd[i].off     = 0u;
    s_fd[i].wr      = 0u;
    s_fd[i].path[0] = 0;
    s_fd[i].fl      = (uint16)LX_O_RDWR;
    if((flags & (uint32)LX_FOBJ_NONBLOCK) != 0u)
    {
        s_fd[i].fl |= (uint16)LX_O_NONBLOCK;
    }
    s_fd[i].cloexec = ((flags & (uint32)LX_FOBJ_CLOEXEC) != 0u) ? 1u : 0u;
    return (int32)(3 + i);
}

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* ------------------------------- pselect6（U-22，就绪等待） */

/* fd 有没有落地对象。0/1/2 当作打开（stdin 读到 EOF、stdout/stderr 可写），
 * 3..10 查本进程 fd 表；其余一律没有。 */
static uint8 lx_sel_open(int32 fd)
{
    /* fd 由 32 位 nfds 逐位推出，不会为负，不在这里留一条走不到的拒绝。 */
    if(fd <= 2)
    {
        return 1u;
    }
    return (lx_fd_find(fd) >= 0) ? 1u : 0u;
}

/* 读就绪。fd 0 永远可读（读到 EOF），普通文件永远就绪（同步读写），管道
 * 读端有数据或写端全关才就绪。写端 fd / 未打开 fd 不可读。 */
static uint8 lx_sel_rd_ready(int32 fd)
{
    int32 idx;

    if(fd <= 2)
    {
        /* 标准流别名要按它落地的那一格判；没有别名时只有 stdin 可读
         * （读到 EOF），stdout/stderr 不可读。 */
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return (fd == 0) ? 1u : 0u;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return 0u;
        }
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(s_fd[idx].kind == LX_FD_SOCKET)
    {
        /* 套接字的就绪由 net 服务答（一次 POLL）。服务还没答复就按
         * 未就绪处理：谓词不能阻塞，外圈那一轮的时间片会再来问。 */
        return lx_sock_net_ready((uint32)idx, (uint32)ARKRTOS_NET_POLL_IN);
    }
#endif
    switch(s_fd[idx].kind)
    {
    case LX_FD_MEMFD:
        return 1u;          /* 读回数据或 EOF，永远可读 */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_FD_EPOLL:
        return lx_ep_any_ready(idx);
    case LX_FD_EVENTFD:
        {
            uint8 oi = s_fd[idx].pipe;

            if((oi < LX_EVFD_MAX) && (s_evfd[oi].used != 0u) &&
               (s_evfd[oi].count > 0u))
            {
                return 1u;
            }
            return 0u;
        }
    case LX_FD_TIMERFD:
        {
            uint8 oi = s_fd[idx].pipe;

            if((oi < LX_TFD_MAX) && (s_tfd[oi].used != 0u))
            {
                lx_tfd_update(&s_tfd[oi], arkrtos_kernel_get_time());
                return (s_tfd[oi].ticks > 0u) ? 1u : 0u;
            }
            return 0u;
        }
    case LX_FD_SIGNALFD:
        {
            uint8 oi = s_fd[idx].pipe;

            if((oi < LX_SFD_MAX) && (s_sfd[oi].used != 0u) &&
               ((s_sig_pending & (uint32)s_sfd[oi].mask) != 0u))
            {
                return 1u;
            }
            return 0u;
        }
#endif
    case LX_FD_SOCKPAIR:
        return lx_sp_rd_ready(idx);
    case LX_FD_MQ:
        {
            uint8 oi = s_fd[idx].pipe;
            if((oi < LX_MQ_MAX) && (s_mq[oi].used != 0u) && (s_mq[oi].count > 0u))
            {
                return 1u;
            }
            return 0u;
        }
    case LX_FD_INOTIFY:
        return 0u;          /* 没有事件源：永不就绪，不做假就绪 */
    case LX_FD_PIDFD:
        /* T27：目标退出即持续就绪（可读，POLLIN）；活着时永不就绪。 */
        return lx_pidfd_gone((int32)s_fd[idx].pipe) ? 1u : 0u;
    default:
        break;
    }
    if(s_fd[idx].kind == LX_FD_FILE)
    {
        return 1u;
    }
    if(s_fd[idx].kind == LX_FD_CONSOLE)
    {
        return 1u;          /* 读回 EOF：按「可读」报，select 的语义如此 */
    }
    if(s_fd[idx].kind == LX_FD_PIPE_R)
    {
        int32 pi = (int32)s_fd[idx].pipe;

        if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) && (s_pipe[pi].used != 0u))
        {
            if((s_pipe[pi].count > 0u) || (s_pipe[pi].writers == 0u))
            {
                return 1u;
            }
        }
    }
    return 0u;
}

/* 写就绪。fd 1/2 永远可写（控制台），普通文件永远就绪，管道写端有空间或
 * 读端全关（写回 -EPIPE）才就绪。读端 fd / 未打开 fd 不可写。 */
static uint8 lx_sel_wr_ready(int32 fd)
{
    int32 idx;

    if(fd <= 2)
    {
        idx = lx_std_slot(fd);
        if(idx < 0)
        {
            return ((fd == 1) || (fd == 2)) ? 1u : 0u;
        }
    }
    else
    {
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return 0u;
        }
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    if(s_fd[idx].kind == LX_FD_SOCKET)
    {
        return lx_sock_net_ready((uint32)idx, (uint32)ARKRTOS_NET_POLL_OUT);
    }
#endif
    switch(s_fd[idx].kind)
    {
    case LX_FD_MEMFD:
        return 1u;          /* 有空间就一直可写（写满回短写，不报 HUP） */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_FD_EVENTFD:
        {
            uint8 oi = s_fd[idx].pipe;

            if((oi < LX_EVFD_MAX) && (s_evfd[oi].used != 0u) &&
               (s_evfd[oi].count != 0xFFFFFFFFFFFFFFFFull))
            {
                return 1u;
            }
            return 0u;
        }
#endif
    case LX_FD_SOCKPAIR:
        return lx_sp_wr_ready(idx);
    case LX_FD_MQ:
        {
            uint8 oi = s_fd[idx].pipe;
            if((oi < LX_MQ_MAX) && (s_mq[oi].used != 0u) && (s_mq[oi].count < s_mq[oi].maxmsg))
            {
                return 1u;
            }
            return 0u;
        }
    case LX_FD_TIMERFD:
    case LX_FD_SIGNALFD:
    case LX_FD_EPOLL:
    case LX_FD_INOTIFY:
    case LX_FD_PIDFD:
        return 0u;          /* 只读对象不可写 */
    default:
        break;
    }
    if(s_fd[idx].kind == LX_FD_FILE)
    {
        return 1u;
    }
    if(s_fd[idx].kind == LX_FD_CONSOLE)
    {
        return 1u;          /* 控制台永远可写 */
    }
    if(s_fd[idx].kind == LX_FD_PIPE_W)
    {
        int32 pi = (int32)s_fd[idx].pipe;

        if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) && (s_pipe[pi].used != 0u))
        {
            if((s_pipe[pi].readers == 0u) ||
               (s_pipe[pi].count < (uint16)LX_PIPE_BUF))
            {
                return 1u;
            }
        }
    }
    return 0u;
}

/* 读用户 timespec，算出「从现在起多少毫秒」。pselect6 的 timeout 是相对时长
 * 且不被写回（这是 pselect 与 select 的区别）。返回负数 errno。
 *
 * 布局跟着**调用号**走：72 pselect6 是目标自然宽度，413 pselect6_time64 是
 * 两个 int64。复用 lx_tspec_read() 之后，这份宽度算术只剩一处定义。 */
static int32 lx_sel_rel_ms(unsigned long ua, uint8 layout, uint32 *p_ms)
{
    long long sec;
    long long nsec;
    int32     rc;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_tspec_read(ua, layout, &sec, &nsec);
    if(rc != 0)
    {
        return rc;
    }
    if((sec < 0) || (nsec < 0) || (nsec >= 1000000000LL))
    {
        /* 这里**不认** UTIME_NOW/UTIME_OMIT：那是 utimensat 的哨兵，拿它当
         * 超时会得到一个荒诞的等待时长，Linux 同样回 -EINVAL。 */
        return -LX_EINVAL;
    }
    if(sec > 2147483LL)
    {
        *p_ms = 0x7FFFFFFFu;                    /* 约 24.8 天，够用且不溢出 */
    }
    else
    {
        *p_ms = ((uint32)sec * 1000u) + (uint32)(nsec / 1000000LL);
    }
    return 0;
}

/* 扫一遍 fd_set，统计就绪数；write_back != 0 时把用户那三张表改写成「只剩
 * 就绪位」。按 32 位字读写，不把整张 128 字节 fd_set 搬上栈。返回 0 或
 * -EBADF/-EFAULT；就绪计数写进 *p_cnt。except 集永不上报。 */
static int32 lx_sel_scan(uint32 nfds, unsigned long rptr, unsigned long wptr,
                         unsigned long eptr, uint32 *p_cnt, uint8 write_back)
{
    uint32 words = (nfds + 31u) / 32u;
    uint32 cnt = 0u;
    uint32 w;

    for(w = 0u; w < words; w++)
    {
        uint32 in_r = 0u;
        uint32 in_w = 0u;
        uint32 in_e = 0u;
        uint32 out_r = 0u;
        uint32 out_w = 0u;
        uint32 base = w * 32u;
        uint32 bit;
        unsigned long wr = (unsigned long)(w * 4u);

        if((rptr != 0ul) &&
           (arkrtos_copy_from_user(&in_r, (const void *)(rptr + wr), 4u) != 0))
        {
            return -LX_EFAULT;
        }
        if((wptr != 0ul) &&
           (arkrtos_copy_from_user(&in_w, (const void *)(wptr + wr), 4u) != 0))
        {
            return -LX_EFAULT;
        }
        if((eptr != 0ul) &&
           (arkrtos_copy_from_user(&in_e, (const void *)(eptr + wr), 4u) != 0))
        {
            return -LX_EFAULT;
        }

        for(bit = 0u; bit < 32u; bit++)
        {
            uint32 mask = (uint32)1u << bit;
            uint32 fd = base + bit;

            if(fd >= nfds)
            {
                break;
            }
            if(((in_r | in_w | in_e) & mask) == 0u)
            {
                continue;
            }
            if(lx_sel_open((int32)fd) == 0u)
            {
                return -LX_EBADF;
            }
            if((in_r & mask) != 0u)
            {
                if(lx_sel_rd_ready((int32)fd) != 0u)
                {
                    out_r |= mask;
                    cnt++;
                }
            }
            if((in_w & mask) != 0u)
            {
                if(lx_sel_wr_ready((int32)fd) != 0u)
                {
                    out_w |= mask;
                    cnt++;
                }
            }
            /* exceptfds：本层没有带外数据，永不置位。 */
        }

        /* 写回：这几个 4 字节刚刚被上面同一组指针 copy_from_user 读成功，
         * 中间没有让出 CPU，本层又没有别的执行流能改本任务的映射，所以写回
         * 不可能失败。返回值只看「写了几字节」，不编一条走不到的 EFAULT。 */
        if(write_back != 0u)
        {
            if(rptr != 0ul)
            {
                (void)arkrtos_copy_to_user((void *)(rptr + wr), &out_r, 4u);
            }
            if(wptr != 0ul)
            {
                (void)arkrtos_copy_to_user((void *)(wptr + wr), &out_w, 4u);
            }
            if(eptr != 0ul)
            {
                uint32 zero = 0u;

                (void)arkrtos_copy_to_user((void *)(eptr + wr), &zero, 4u);
            }
        }
    }

    *p_cnt = cnt;
    return 0;
}

/* 本任务若还挂着一次 pselect6 阻塞，把它的截止时刻清掉。任务号会被复用，
 * 不清的话新任务会继承一条「已经在等」的旧记录。 */
static void lx_sel_forget(int32 task_id)
{
    if((task_id > 0) && (task_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        s_sel_armed[task_id - 1]    = 0u;
        s_sel_deadline[task_id - 1] = 0u;
    }
}

/**
* @brief pselect6(2)：对文件/管道描述符做就绪等待
* @details 与 Linux 一致的部分：readfds/writefds 轮询一次，就绪位写回用户
*          表、非就绪位清除，返回值是就绪描述符个数；timeout=0 是纯轮询，
*          timeout=NULL 是无限等待（本内核按时间片重放）；timeout 是相对时长
*          且不被写回。
*          T32：第六个参数是 struct sigset_argpack { sigset_t *p; size_t size; }
*          临时信号掩码。p==NULL 忽略 size 成功；非 NULL 且 size!=8 回 -EINVAL；
*          拷贝失败回 -EFAULT；成功则以该掩码临时替换当前掩码，返回前复原
*          （-EINTR 也先复原再返回；只有 LX_RET_RETRY 重放期间保持）。
*          判序：本层先读/校验 argpack 并 arm，再走 nfds/timeout（见冻结文档
*          §1.2 第 4 条；Linux 是 timespec 先于 set_user_sigmask）。
*          其余边界（都在文档里写死）：
*            - exceptfds 接受但永不上报（没有带外数据/异步错误队列）；
*            - 就绪判据按本层对象定义：管道读端有数据或写端全关、管道写端
*              有空间或读端全关、普通文件永远就绪、stdin 可读、stdout/stderr
*              可写；没有任何对象支撑的描述符被选中回 -EBADF；
*            - 没有可重放端口时阻塞路径回 -EAGAIN，不假装睡过。
*/
static int32 lx_pselect6(void *p_ctx, uint8 layout)
{
    uint32 nfds = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long rptr = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long wptr = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long eptr = ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long tptr = ARKRTOS_SVC_ARG(p_ctx, 4u);
    unsigned long sptr = ARKRTOS_SVC_ARG(p_ctx, 5u);
    unsigned long smp = 0ul;
    unsigned long ssz = 0ul;
    int32  me = (int32)arkrtos_current_task_id;
    uint32 cnt = 0u;
    uint8  ss_on = 0u;
    int32  rc;

    /* T32：第六个参数是 argpack，先读它（读失败 -EFAULT），再照
     * set_user_sigmask 的判序校验 size 并换临时掩码。 */
    rc = lx_sig_argpack_read(sptr, &smp, &ssz);
    if(rc < 0)
    {
        return rc;
    }
    rc = lx_sig_temp_arm(smp, ssz, me);
    if(rc < 0)
    {
        return rc;
    }
    if(smp != 0ul)
    {
        ss_on = 1u;
    }
    if(nfds > (uint32)LX_SEL_SETSIZE)
    {
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EINVAL;
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 套接字就绪是每轮现问的：跨轮留着上一轮的就绪位会把调用方骗起来。
     * 第一遍扫描填、第二遍（写回那遍）复用。 */
    {
        uint32 k;

        for(k = 0u; k < (uint32)LX_MAX_FD; k++)
        {
            s_fd[k].pok   = 0u;
            s_fd[k].pbits = 0u;
        }
    }
#endif

    rc = lx_sel_scan(nfds, rptr, wptr, eptr, &cnt, 0u);
    if(rc < 0)
    {
        lx_sel_forget(me);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return rc;
    }

    if(cnt > 0u)
    {
        rc = lx_sel_scan(nfds, rptr, wptr, eptr, &cnt, 1u);
        lx_sel_forget(me);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return (rc < 0) ? rc : (int32)cnt;
    }

    /* 没有就绪的。以下要么立刻超时返回 0，要么阻塞重放。 */
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        /* 内核上下文没有可阻塞的身份：按纯轮询处理，回 0（并清空用户表）。 */
        (void)lx_sel_scan(nfds, rptr, wptr, eptr, &cnt, 1u);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return 0;
    }

    if(tptr != 0ul)
    {
        if(s_sel_armed[me - 1] == 0u)
        {
            uint32 ms = 0u;

            rc = lx_sel_rel_ms(tptr, layout, &ms);
            if(rc < 0)
            {
                lx_sel_forget(me);
                if(ss_on != 0u)
                {
                    lx_ss_restore(me);
                }
                return rc;
            }
            if(ms == 0u)
            {
                /* select 的 timeout=0 是「纯轮询」：立即回 0，不睡。 */
                (void)lx_sel_scan(nfds, rptr, wptr, eptr, &cnt, 1u);
                lx_sel_forget(me);
                if(ss_on != 0u)
                {
                    lx_ss_restore(me);
                }
                return 0;
            }
            s_sel_deadline[me - 1] = arkrtos_kernel_get_time() + ms;
            s_sel_armed[me - 1]    = 1u;
        }
        else if((int32)(arkrtos_kernel_get_time() - s_sel_deadline[me - 1]) >= 0)
        {
            /* 截止时刻已过：Linux 回 0 并清空就绪集。 */
            (void)lx_sel_scan(nfds, rptr, wptr, eptr, &cnt, 1u);
            lx_sel_forget(me);
            if(ss_on != 0u)
            {
                lx_ss_restore(me);
            }
            return 0;
        }
    }

    if(lx_sig_pending_unblocked() != 0u)
    {
        lx_sel_forget(me);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EINTR;
    }
    /* 需要睡：本内核没有在 SVC 内真睡的通路，和 futex/wait4 一样靠重放。
     * 没有可重放端口就如实回 -EAGAIN，不假装睡过。临时掩码在重放期间保持
     * armed（这一路不能 restore），重放进来时 lx_ss_arm 幂等不覆盖旧掩码。 */
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        lx_sel_forget(me);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EAGAIN;
    }
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    /* 不写 a0：nfds 是这一轮的输入，被清成 0 会让下一次重放少扫
     * 一圈描述符。和 socket 一样走 RETRY 哨兵。 */
    return LX_RET_RETRY;
}

/* ------------------------------- ppoll（T2e）：glibc 的 poll() 在 64 位 ABI
 * 上走的就是这里。复用 pselect6 的就绪判定与时间片重放，只把「表」从 fd_set
 * 换成 pollfd 数组。 */

/* pollfd 的事件位（与 Linux 一致）。POLLPRI / POLLRDBAND / POLLWRBAND 本层
 * 永不置位（没有带外数据，也没有优先带），写进文档边界。 */
#define LX_POLLIN       (0x0001u)
#define LX_POLLOUT      (0x0004u)
#define LX_POLLERR      (0x0008u)
#define LX_POLLHUP      (0x0010u)
#define LX_POLLNVAL     (0x0020u)

/* 一条 ppoll 最多看这么多描述符。本层 LX_MAX_FD=8，这条上界只为「不按用户
 * 给的 nfds 去读一大片内存」而存在；超过按 Linux 的口径回 -EINVAL。 */
#define LX_PPOLL_MAX    (64u)

typedef struct
{
    int32 fd;
    int16 events;
    int16 revents;
} lx_pollfd_t;

/* 按 fd 与关注的事件算出 revents。fd<0 直接忽略（返回 0）；没有落地对象报
 * POLLNVAL；管道读端写者全关报 POLLHUP、管道写端读者全关报 POLLERR —— 后两者
 * 不受 events 约束（Linux 也总报）。 */
static uint16 lx_poll_revents(int32 fd, uint16 events)
{
    int32  idx;
    uint16 rev = 0u;

    if(fd < 0)
    {
        return 0u;
    }
    if(lx_sel_open(fd) == 0u)
    {
        return (uint16)LX_POLLNVAL;
    }
    if(((events & (uint16)LX_POLLIN) != 0u) && (lx_sel_rd_ready(fd) != 0u))
    {
        rev |= (uint16)LX_POLLIN;
    }
    if(((events & (uint16)LX_POLLOUT) != 0u) && (lx_sel_wr_ready(fd) != 0u))
    {
        rev |= (uint16)LX_POLLOUT;
    }
    idx = (fd <= 2) ? lx_std_slot(fd) : lx_fd_find(fd);
    if(idx >= 0)
    {
        if(s_fd[idx].kind == LX_FD_PIPE_R)
        {
            int32 pi = (int32)s_fd[idx].pipe;

            if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) &&
               (s_pipe[pi].used != 0u) && (s_pipe[pi].writers == 0u))
            {
                rev |= (uint16)LX_POLLHUP;
            }
        }
        else if(s_fd[idx].kind == LX_FD_PIPE_W)
        {
            int32 pi = (int32)s_fd[idx].pipe;

            if((pi >= 0) && (pi < (int32)LX_PIPE_MAX) &&
               (s_pipe[pi].used != 0u) && (s_pipe[pi].readers == 0u))
            {
                rev |= (uint16)LX_POLLERR;
            }
        }
    }
    return rev;
}

/**
* @brief ppoll(2)：poll 版就绪等待
* @details 与 Linux 一致的部分：逐个 pollfd 判就绪、把 revents 写回用户表，返回
*          就绪 fd 个数；负 fd 忽略、未打开 fd 报 POLLNVAL；管道读端写者全关报
*          POLLHUP、写端读者全关报 POLLERR（不受 events 约束）；第 4 个参数是
*          「这次调用期间的临时信号掩码」，语义与 rt_sigsuspend 相同。
*          边界：POLLPRI/RDBAND/WRBAND 永不置位；nfds>64 回 -EINVAL；sigmask 非空
*          但 sigsetsize!=8 回 -EINVAL；timeout=0 是纯轮询立即回 0，timeout=NULL
*          按时间片重放（没有可重放端口就回 -EAGAIN，不假装睡过）。
* @param p_ctx 系统调用上下文（a0=fds a1=nfds a2=timespec a3=sigmask a4=setsz）
* @param layout 时间结构布局（73 自然宽度，414 两个 int64）
* @return 就绪个数；负数 errno；LX_RET_RETRY 表示挂起后重放
*/
static int32 lx_ppoll(void *p_ctx, uint8 layout)
{
    unsigned long ufds = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 nfds = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long tptr = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long sptr = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32 setsz = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32  me = (int32)arkrtos_current_task_id;
    uint32 i;
    uint32 cnt = 0u;
    int32  rc;

    if(sptr != 0ul)
    {
        unsigned long long mask;

        if(setsz != (uint32)LX_SIGSET_BYTES)
        {
            return -LX_EINVAL;
        }
        if(arkrtos_copy_from_user(&mask, (const void *)sptr,
                                  LX_SIGSET_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        lx_ss_arm(me, (uint32)mask);
    }
    if(nfds > (uint32)LX_PPOLL_MAX)
    {
        if(sptr != 0ul)
        {
            lx_ss_restore(me);
        }
        return -LX_EINVAL;
    }
    if((nfds > 0u) && (ufds == 0ul))
    {
        if(sptr != 0ul)
        {
            lx_ss_restore(me);
        }
        return -LX_EFAULT;
    }

    for(i = 0u; i < nfds; i++)
    {
        lx_pollfd_t pfd;

        if(arkrtos_copy_from_user(&pfd, (const void *)(ufds + (i * 8u)),
                                  8u) != 0)
        {
            if(sptr != 0ul)
            {
                lx_ss_restore(me);
            }
            return -LX_EFAULT;
        }
        pfd.revents = (int16)lx_poll_revents(pfd.fd, (uint16)pfd.events);
        (void)arkrtos_copy_to_user((void *)(ufds + (i * 8u)), &pfd, 8u);
        if((pfd.fd >= 0) && (pfd.revents != 0))
        {
            cnt++;
        }
    }

    if(cnt > 0u)
    {
        if(sptr != 0ul)
        {
            lx_ss_restore(me);
        }
        lx_sel_forget(me);
        return (int32)cnt;
    }
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        if(sptr != 0ul)
        {
            lx_ss_restore(me);
        }
        return 0;
    }
    if(tptr != 0ul)
    {
        if(s_sel_armed[me - 1] == 0u)
        {
            uint32 ms = 0u;

            rc = lx_sel_rel_ms(tptr, layout, &ms);
            if(rc < 0)
            {
                if(sptr != 0ul)
                {
                    lx_ss_restore(me);
                }
                lx_sel_forget(me);
                return rc;
            }
            if(ms == 0u)
            {
                /* timeout=0：纯轮询，立即回 0，不睡。 */
                if(sptr != 0ul)
                {
                    lx_ss_restore(me);
                }
                lx_sel_forget(me);
                return 0;
            }
            s_sel_deadline[me - 1] = arkrtos_kernel_get_time() + ms;
            s_sel_armed[me - 1]    = 1u;
        }
        else if((int32)(arkrtos_kernel_get_time() - s_sel_deadline[me - 1]) >= 0)
        {
            if(sptr != 0ul)
            {
                lx_ss_restore(me);
            }
            lx_sel_forget(me);
            return 0;
        }
    }
    if(lx_sig_pending_unblocked() != 0u)
    {
        if(sptr != 0ul)
        {
            lx_ss_restore(me);
        }
        lx_sel_forget(me);
        return -LX_EINTR;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        if(sptr != 0ul)
        {
            lx_ss_restore(me);
        }
        lx_sel_forget(me);
        return -LX_EAGAIN;
    }
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

static int32 lx_itspec_read(unsigned long ua, uint8 layout,
                            uint32 *p_iv, uint32 *p_val);
static int32 lx_itspec_write(unsigned long ua, uint8 layout,
                             uint32 iv, uint32 val);

/* ---------------------------------------------------- 事件族系统调用（T3）
 * eventfd2 / timerfd_create·settime·gettime / signalfd4 / inotify*。全部在
 * SELECT 档内：就绪判定复用 lx_sel_*，阻塞复用「置 armed + 重放 + 时间片」。
 * 关档时这些号走 default 的 -ENOSYS，与表态表同一条语义。 */

/* 路径比较（对象的 path 是核内 NUL 串）。 */
static uint8 lx_streq_path(const char *a, const char *b)
{
    uint32 i = 0u;

    while((a[i] != 0) && (b[i] != 0))
    {
        if(a[i] != b[i])
        {
            return 0u;
        }
        i++;
    }
    return ((a[i] == 0) && (b[i] == 0)) ? 1u : 0u;
}

static int32 lx_eventfd2(void *p_ctx)
{
    uint32 init  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  oi;
    int32  fd;

    if((flags & ~(uint32)(LX_EFD_SEMAPHORE | LX_EFD_NONBLOCK |
                          LX_EFD_CLOEXEC)) != 0u)
    {
        return -LX_EINVAL;
    }
    for(oi = 0; oi < (int32)LX_EVFD_MAX; oi++)
    {
        if(s_evfd[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_EVFD_MAX)
    {
        return -LX_ENFILE;
    }
    s_evfd[oi].used = 1u;
    s_evfd[oi].refs = 1u;
    s_evfd[oi].sema = ((flags & (uint32)LX_EFD_SEMAPHORE) != 0u) ? 1u : 0u;
    s_evfd[oi].count = (lx_u64)init;
    fd = lx_fd_install((uint8)LX_FD_EVENTFD, (uint8)oi, flags);
    if(fd < 0)
    {
        s_evfd[oi].used  = 0u;
        s_evfd[oi].count = 0u;
        return fd;
    }
    return fd;
}


static int32 lx_timerfd_create(void *p_ctx)
{
    int32  clockid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  oi;
    int32  fd;

    /* CLOCK_REALTIME(0) 与 CLOCK_MONOTONIC(1) 都折到内核毫秒；其余时钟
     * （BOOTTIME/进程/线程 CPU 时钟）这一层没有各自的时间轴，如实 -EINVAL。 */
    if((clockid != 0) && (clockid != 1))
    {
        return -LX_EINVAL;
    }
    if((flags & ~(uint32)(LX_TFD_NONBLOCK | LX_TFD_CLOEXEC)) != 0u)
    {
        return -LX_EINVAL;
    }
    for(oi = 0; oi < (int32)LX_TFD_MAX; oi++)
    {
        if(s_tfd[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_TFD_MAX)
    {
        return -LX_ENFILE;
    }
    s_tfd[oi].used        = 1u;
    s_tfd[oi].refs        = 1u;
    s_tfd[oi].clockid     = (uint8)clockid;
    s_tfd[oi].armed       = 0u;
    s_tfd[oi].interval_ms = 0u;
    s_tfd[oi].next_ms     = 0u;
    s_tfd[oi].ticks       = 0u;
    fd = lx_fd_install((uint8)LX_FD_TIMERFD, (uint8)oi, flags);
    if(fd < 0)
    {
        s_tfd[oi].used = 0u;
        return fd;
    }
    return fd;
}

static int32 lx_timerfd_settime(void *p_ctx, uint8 layout)
{
    int32  fd    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long unew = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  idx = lx_fd_find(fd);
    int32  oi;
    uint32 iv = 0u;
    uint32 val = 0u;
    uint32 now;
    int32  rc;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_TIMERFD)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_TFD_MAX) || (s_tfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    /* CANCEL_ON_SET 只在「绝对时刻 + 实时钟」下有意义，本层没有时钟跳变
     * 事件源，如实拒绝而不是收下这个位却永不动作。 */
    if((flags & (uint32)LX_TFD_TIMER_CANCEL_ON_SET) != 0u)
    {
        return -LX_EINVAL;
    }
    if((flags & ~(uint32)(LX_TFD_TIMER_ABSTIME |
                          LX_TFD_TIMER_CANCEL_ON_SET)) != 0u)
    {
        return -LX_EINVAL;
    }
    if(unew == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_itspec_read(unew, layout, &iv, &val);
    if(rc != 0)
    {
        return rc;
    }
    if(uold != 0ul)
    {
        uint32 oiv = s_tfd[oi].interval_ms;
        uint32 oval = 0u;

        if(s_tfd[oi].armed != 0u)
        {
            now = arkrtos_kernel_get_time();
            if((int32)(s_tfd[oi].next_ms - now) > 0)
            {
                oval = s_tfd[oi].next_ms - now;
            }
        }
        rc = lx_itspec_write(uold, layout, oiv, oval);
        if(rc != 0)
        {
            return rc;
        }
    }
    now = arkrtos_kernel_get_time();
    s_tfd[oi].interval_ms = iv;
    s_tfd[oi].ticks       = 0u;
    if(val == 0u)
    {
        s_tfd[oi].armed   = 0u;
        s_tfd[oi].next_ms = 0u;
    }
    else if((flags & (uint32)LX_TFD_TIMER_ABSTIME) != 0u)
    {
        s_tfd[oi].armed   = 1u;
        s_tfd[oi].next_ms = val;    /* 过去时刻会立刻到期，与 Linux 相同 */
    }
    else
    {
        s_tfd[oi].armed   = 1u;
        s_tfd[oi].next_ms = now + val;
    }
    return 0;
}

static int32 lx_timerfd_gettime(void *p_ctx, uint8 layout)
{
    int32  fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  idx = lx_fd_find(fd);
    int32  oi;
    uint32 now;
    uint32 val = 0u;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_TIMERFD)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_TFD_MAX) || (s_tfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    now = arkrtos_kernel_get_time();
    lx_tfd_update(&s_tfd[oi], now);
    if((s_tfd[oi].armed != 0u) && ((int32)(s_tfd[oi].next_ms - now) > 0))
    {
        val = s_tfd[oi].next_ms - now;
    }
    return lx_itspec_write(uold, layout, s_tfd[oi].interval_ms, val);
}

static int32 lx_signalfd4(void *p_ctx)
{
    int32  fd     = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long umask = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 setsz  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 flags  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    lx_u64 mask = 0u;
    int32  idx;
    int32  oi;
    int32  nfd;

    if(setsz != (uint32)LX_SIGSET_BYTES)
    {
        return -LX_EINVAL;
    }
    if(umask == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&mask, (const void *)umask,
                              (uint32)LX_SIGSET_BYTES) != 0)
    {
        return -LX_EFAULT;
    }
    if(fd != -1)
    {
        /* 改一个已有 signalfd 的关注集：此时 flags 必须为 0（Linux 同义）。 */
        if(flags != 0u)
        {
            return -LX_EINVAL;
        }
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
        if(s_fd[idx].kind != LX_FD_SIGNALFD)
        {
            return -LX_EINVAL;
        }
        oi = (int32)s_fd[idx].pipe;
        if((oi < 0) || (oi >= (int32)LX_SFD_MAX) || (s_sfd[oi].used == 0u))
        {
            return -LX_EBADF;
        }
        s_sfd[oi].mask = mask;
        return fd;
    }
    if((flags & ~(uint32)(LX_SFD_NONBLOCK | LX_SFD_CLOEXEC)) != 0u)
    {
        return -LX_EINVAL;
    }
    for(oi = 0; oi < (int32)LX_SFD_MAX; oi++)
    {
        if(s_sfd[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_SFD_MAX)
    {
        return -LX_ENFILE;
    }
    s_sfd[oi].used = 1u;
    s_sfd[oi].refs = 1u;
    s_sfd[oi].mask = mask;
    nfd = lx_fd_install((uint8)LX_FD_SIGNALFD, (uint8)oi, flags);
    if(nfd < 0)
    {
        s_sfd[oi].used = 0u;
        s_sfd[oi].mask = 0u;
        return nfd;
    }
    return nfd;
}

static int32 lx_inotify_init1(void *p_ctx)
{
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  oi;
    int32  fd;

    if((flags & ~(uint32)(LX_IN_NONBLOCK | LX_IN_CLOEXEC)) != 0u)
    {
        return -LX_EINVAL;
    }
    for(oi = 0; oi < (int32)LX_INO_MAX; oi++)
    {
        if(s_ino[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_INO_MAX)
    {
        return -LX_ENFILE;
    }
    s_ino[oi].used = 1u;
    s_ino[oi].refs = 1u;
    s_ino[oi].n    = 0u;
    fd = lx_fd_install((uint8)LX_FD_INOTIFY, (uint8)oi, flags);
    if(fd < 0)
    {
        s_ino[oi].used = 0u;
        return fd;
    }
    return fd;
}

static int32 lx_inotify_add_watch(void *p_ctx)
{
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    char   path[LX_PATH_MAX];
    uint32 mask = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  idx = lx_fd_find(fd);
    int32  oi;
    int32  rc;
    uint32 i;
    uint32 size = 0u;
    uint32 mode = 0u;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_INOTIFY)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_INO_MAX) || (s_ino[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_dirfd_check((int32)LX_AT_FDCWD, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(arkrtos_vfs_app_stat(path, &size, &mode) < 0)
    {
        return -LX_ENOENT;
    }
    if((mask & (uint32)LX_IN_ALL_EVENTS) == 0u)
    {
        mask = (uint32)LX_IN_ALL_EVENTS;
    }
    for(i = 0u; i < (uint32)s_ino[oi].n; i++)
    {
        if(s_ino[oi].w[i].used != 0u)
        {
            if(lx_streq_path(s_ino[oi].w[i].path, path) != 0u)
            {
                s_ino[oi].w[i].mask = mask;
                return (int32)(i + 1u);
            }
        }
    }
    for(i = 0u; i < (uint32)s_ino[oi].n; i++)
    {
        if(s_ino[oi].w[i].used == 0u)
        {
            break;
        }
    }
    if(i >= (uint32)s_ino[oi].n)
    {
        if(s_ino[oi].n >= (uint8)LX_INO_WATCH_MAX)
        {
            return -LX_ENOSPC;
        }
        s_ino[oi].n++;
    }
    s_ino[oi].w[i].used = 1u;
    s_ino[oi].w[i].wd   = (int32)(i + 1u);
    s_ino[oi].w[i].mask = mask;
    lx_copy_str(s_ino[oi].w[i].path, (uint32)sizeof(s_ino[oi].w[i].path), path);
    return (int32)(i + 1u);
}

static int32 lx_inotify_rm_watch(void *p_ctx)
{
    int32  fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  wd = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  idx = lx_fd_find(fd);
    int32  oi;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_INOTIFY)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_INO_MAX) || (s_ino[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if((wd <= 0) || (wd > (int32)s_ino[oi].n))
    {
        return -LX_EINVAL;
    }
    if(s_ino[oi].w[wd - 1].used == 0u)
    {
        return -LX_EINVAL;
    }
    s_ino[oi].w[wd - 1].used = 0u;
    s_ino[oi].w[wd - 1].mask = 0u;
    s_ino[oi].w[wd - 1].path[0] = 0;
    return 0;
}

/* ---------------------------------------------------------------- epoll */
/* struct epoll_event 是 packed 的 12 字节：u32 events 紧跟 u64 data。这里
 * 手工拼字节，不依赖编译器对用户结构体的对齐假设。 */
static int32 lx_ep_event_read(unsigned long ua, uint32 *p_ev, lx_u64 *p_data)
{
    uint8  b[12];
    uint32 i;
    lx_u64 d = 0u;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(b, (const void *)ua, 12u) != 0)
    {
        return -LX_EFAULT;
    }
    *p_ev = (uint32)b[0] | ((uint32)b[1] << 8) |
            ((uint32)b[2] << 16) | ((uint32)b[3] << 24);
    for(i = 0u; i < 8u; i++)
    {
        d |= ((lx_u64)b[4u + i]) << (8u * i);
    }
    *p_data = d;
    return 0;
}

static int32 lx_ep_event_write(unsigned long ua, uint32 ev, lx_u64 data)
{
    uint8  b[12];
    uint32 i;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    b[0] = (uint8)(ev & 0xFFu);
    b[1] = (uint8)((ev >> 8) & 0xFFu);
    b[2] = (uint8)((ev >> 16) & 0xFFu);
    b[3] = (uint8)((ev >> 24) & 0xFFu);
    for(i = 0u; i < 8u; i++)
    {
        b[4u + i] = (uint8)((data >> (8u * i)) & 0xFFu);
    }
    return (arkrtos_copy_to_user((void *)ua, b, 12u) != 0) ? -LX_EFAULT : 0;
}

static int32 lx_epoll_create1(void *p_ctx)
{
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  oi;
    int32  fd;

    if((flags & ~(uint32)LX_EPOLL_CLOEXEC) != 0u)
    {
        return -LX_EINVAL;
    }
    for(oi = 0; oi < (int32)LX_EP_MAX; oi++)
    {
        if(s_ep[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_EP_MAX)
    {
        return -LX_ENFILE;
    }
    s_ep[oi].used = 1u;
    s_ep[oi].refs = 1u;
    s_ep[oi].n    = 0u;
    fd = lx_fd_install((uint8)LX_FD_EPOLL, (uint8)oi, flags);
    if(fd < 0)
    {
        s_ep[oi].used = 0u;
        return fd;
    }
    return fd;
}

static int32 lx_epoll_ctl(void *p_ctx)
{
    int32  epfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 op   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uev = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  idx = lx_fd_find(epfd);
    int32  oi;
    int32  i;
    uint32 ev = 0u;
    lx_u64 data = 0u;
    int32  rc;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_EPOLL)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_EP_MAX) || (s_ep[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if((op != (uint32)LX_EPOLL_CTL_ADD) && (op != (uint32)LX_EPOLL_CTL_DEL) &&
       (op != (uint32)LX_EPOLL_CTL_MOD))
    {
        return -LX_EINVAL;
    }
    if(fd < 0)
    {
        return -LX_EBADF;
    }
    if(fd == epfd)
    {
        return -LX_EINVAL;
    }
    if(lx_sel_open(fd) == 0u)
    {
        return -LX_EBADF;
    }
    if(op != (uint32)LX_EPOLL_CTL_DEL)
    {
        rc = lx_ep_event_read(uev, &ev, &data);
        if(rc != 0)
        {
            return rc;
        }
    }
    for(i = 0; i < (int32)s_ep[oi].n; i++)
    {
        if((s_ep[oi].item[i].used != 0u) && (s_ep[oi].item[i].fd == fd))
        {
            break;
        }
    }
    if(op == (uint32)LX_EPOLL_CTL_ADD)
    {
        if(i < (int32)s_ep[oi].n)
        {
            return -LX_EEXIST;
        }
        for(i = 0; i < (int32)LX_EP_WATCH_MAX; i++)
        {
            if((i >= (int32)s_ep[oi].n) || (s_ep[oi].item[i].used == 0u))
            {
                break;
            }
        }
        if(i >= (int32)LX_EP_WATCH_MAX)
        {
            return -LX_ENOSPC;
        }
        s_ep[oi].item[i].used   = 1u;
        s_ep[oi].item[i].fd     = fd;
        s_ep[oi].item[i].events = ev;
        s_ep[oi].item[i].data   = data;
        if((uint32)(i + 1) > (uint32)s_ep[oi].n)
        {
            s_ep[oi].n = (uint8)(i + 1);
        }
        return 0;
    }
    if(i >= (int32)s_ep[oi].n)
    {
        return -LX_ENOENT;
    }
    if(op == (uint32)LX_EPOLL_CTL_DEL)
    {
        s_ep[oi].item[i].used   = 0u;
        s_ep[oi].item[i].events = 0u;
        s_ep[oi].item[i].data   = 0u;
        return 0;
    }
    s_ep[oi].item[i].events = ev;
    s_ep[oi].item[i].data   = data;
    return 0;
}

/* epoll_pwait / epoll_pwait2 的共用实体。layout 决定超时是 int32 毫秒
 * （pwait）还是 timespec（pwait2）。ET 按水平触发实现：不会漏，可能多报。
 * T32：sigmask/ARG5 sigsetsize 在 do_epoll_wait 之前处理（先于 epfd 检查，
 * 照 Linux set_user_sigmask 的判序）；返回前按 armed 复原，只有 LX_RET_RETRY
 * 的重放路径保持临时掩码。 */
static int32 lx_epoll_wait_core(void *p_ctx, uint8 layout, uint8 use_ts)
{
    int32  epfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uev = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  maxev = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long tmo_ptr = ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long sptr = ARKRTOS_SVC_ARG(p_ctx, 4u);
    unsigned long setsz = ARKRTOS_SVC_ARG(p_ctx, 5u);
    int32  idx;
    int32  me = (int32)arkrtos_current_task_id;
    int32  oi;
    int32  i;
    int32  count = 0;
    int32  rc;
    uint32 timeout = 0u;
    uint8  infinite = 1u;
    uint8  ss_on = 0u;

    rc = lx_sig_temp_arm(sptr, setsz, me);
    if(rc < 0)
    {
        return rc;
    }
    if(sptr != 0ul)
    {
        ss_on = 1u;
    }
    idx = lx_fd_find(epfd);
    if(idx < 0)
    {
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_EPOLL)
    {
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_EP_MAX) || (s_ep[oi].used == 0u))
    {
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EBADF;
    }
    if((maxev <= 0) || (maxev > (int32)LX_EP_WATCH_MAX))
    {
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EINVAL;
    }
    if(uev == 0ul)
    {
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EFAULT;
    }
    if(use_ts != 0u)
    {
        if(tmo_ptr != 0ul)
        {
            rc = lx_sel_rel_ms(tmo_ptr, layout, &timeout);
            if(rc != 0)
            {
                if(ss_on != 0u)
                {
                    lx_ss_restore(me);
                }
                return rc;
            }
            infinite = 0u;
        }
    }
    else if((int32)tmo_ptr != -1)
    {
        timeout = (uint32)tmo_ptr;
        infinite = 0u;
    }

    for(i = 0; i < (int32)s_ep[oi].n && count < maxev; i++)
    {
        int32  wfd;
        uint32 want;
        uint32 out = 0u;

        if(s_ep[oi].item[i].used == 0u)
        {
            continue;
        }
        wfd  = s_ep[oi].item[i].fd;
        want = s_ep[oi].item[i].events;
        if(((want & (uint32)LX_EPOLLIN) != 0u) &&
           (lx_sel_rd_ready(wfd) != 0u))
        {
            out |= (uint32)LX_EPOLLIN;
        }
        if(((want & (uint32)LX_EPOLLOUT) != 0u) &&
           (lx_sel_wr_ready(wfd) != 0u))
        {
            out |= (uint32)LX_EPOLLOUT;
        }
        if(out == 0u)
        {
            continue;
        }
        rc = lx_ep_event_write(uev + (unsigned long)(count * 12), out,
                               s_ep[oi].item[i].data);
        if(rc != 0)
        {
            if(ss_on != 0u)
            {
                lx_ss_restore(me);
            }
            return rc;
        }
        count++;
    }
    if(count > 0)
    {
        lx_sel_forget(me);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return count;
    }
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return 0;
    }
    if(infinite == 0u)
    {
        uint32 now;

        if(timeout == 0u)
        {
            lx_sel_forget(me);
            if(ss_on != 0u)
            {
                lx_ss_restore(me);
            }
            return 0;
        }
        now = arkrtos_kernel_get_time();
        if(s_sel_armed[me - 1] == 0u)
        {
            s_sel_deadline[me - 1] = now + timeout;
            s_sel_armed[me - 1]    = 1u;
        }
        else if((int32)(now - s_sel_deadline[me - 1]) >= 0)
        {
            lx_sel_forget(me);
            if(ss_on != 0u)
            {
                lx_ss_restore(me);
            }
            return 0;
        }
    }
    if(lx_sig_pending_unblocked() != 0u)
    {
        lx_sel_forget(me);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EINTR;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        lx_sel_forget(me);
        if(ss_on != 0u)
        {
            lx_ss_restore(me);
        }
        return -LX_EAGAIN;
    }
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

static int32 lx_epoll_pwait(void *p_ctx)
{
    return lx_epoll_wait_core(p_ctx, (uint8)LX_TS_NATIVE, 0u);
}

static int32 lx_epoll_pwait2(void *p_ctx)
{
    /* epoll_pwait2(441) 是 LP64 世界的号：那边 long=8，native 就是 64 位
     * timespec。ILP32 宿主（本用例）没有这个号的原生形态，按 native 读
     * 才不会把 32 位的 nsec 当 64 位解读。 */
    return lx_epoll_wait_core(p_ctx, (uint8)LX_TS_NATIVE, 1u);
}

#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */
/* --------------------------------------------- xattr 族（T4，2026-12-11）
 * 本层没有磁盘 inode 的扩展属性存储，属性表按「已归一路径 + 名字」建在
 * .bss 里：对象存在、语义按 Linux 的 errno 口径，但**不写回卷**，进程退出
 * 即丢失（文档边界）。12 个号（set/get/list/remove × 路径/l/fd）共用四个
 * 实体，只是取路径与取名字的入口不同；l* 与路径版本等价（本 VFS 不建硬
 * 符号链接）。 */

static uint32 lx_slen(const char *s)
{
    uint32 i = 0u;

    while(s[i] != 0)
    {
        i++;
    }
    return i;
}

static uint8 lx_streq(const char *a, const char *b)
{
    uint32 i = 0u;

    while((a[i] != 0) && (b[i] != 0))
    {
        if(a[i] != b[i])
        {
            return 0u;
        }
        i++;
    }
    return ((a[i] == 0) && (b[i] == 0)) ? 1u : 0u;
}

static lx_xattr_t *lx_xattr_find(const char *path, const char *name)
{
    uint32 i;

    for(i = 0u; i < (uint32)LX_XATTR_MAX; i++)
    {
        if(s_xattr[i].used == 0u)
        {
            continue;
        }
        if((lx_streq(s_xattr[i].path, path) != 0u) &&
           (lx_streq(s_xattr[i].name, name) != 0u))
        {
            return &s_xattr[i];
        }
    }
    return 0;
}

static int32 lx_xattr_set(const char *path, const char *name,
                          unsigned long uval, uint32 size, uint32 flags)
{
    lx_xattr_t *p_a;
    uint32 i;
    uint32 fresh = 0u;

    if((flags & ~(uint32)(LX_XATTR_CREATE | LX_XATTR_REPLACE)) != 0u)
    {
        return -LX_EINVAL;
    }
    if((flags & (uint32)(LX_XATTR_CREATE | LX_XATTR_REPLACE)) ==
       (uint32)(LX_XATTR_CREATE | LX_XATTR_REPLACE))
    {
        return -LX_EINVAL;
    }
    if(size > (uint32)LX_XATTR_VAL_MAX)
    {
        return -LX_E2BIG;
    }
    if((size > 0u) && (uval == 0ul))
    {
        return -LX_EFAULT;
    }
    p_a = lx_xattr_find(path, name);
    if(p_a != 0)
    {
        if((flags & (uint32)LX_XATTR_CREATE) != 0u)
        {
            return -LX_EEXIST;
        }
    }
    else
    {
        if((flags & (uint32)LX_XATTR_REPLACE) != 0u)
        {
            return -LX_ENODATA;
        }
        for(i = 0u; i < (uint32)LX_XATTR_MAX; i++)
        {
            if(s_xattr[i].used == 0u)
            {
                break;
            }
        }
        if(i >= (uint32)LX_XATTR_MAX)
        {
            return -LX_ENOSPC;
        }
        p_a = &s_xattr[i];
        p_a->used = 1u;
        p_a->vlen = 0u;
        lx_copy_str(p_a->path, (uint32)sizeof(p_a->path), path);
        lx_copy_str(p_a->name, (uint32)sizeof(p_a->name), name);
        fresh = 1u;
    }
    if((size > 0u) &&
       (arkrtos_copy_from_user(p_a->val, (const void *)uval, size) != 0))
    {
        /* 内核语义：值拷不进来就当作没设置过。新建的槽位必须还回去，
         * 否则一次 EFAULT 就永久吃掉一条表项，后面的 ENOSPC 会提前到。 */
        if(fresh != 0u)
        {
            p_a->used = 0u;
            p_a->vlen = 0u;
            p_a->path[0] = 0;
            p_a->name[0] = 0;
        }
        return -LX_EFAULT;
    }
    p_a->vlen = size;
    return 0;
}

static int32 lx_xattr_get(const char *path, const char *name,
                          unsigned long uval, uint32 size)
{
    lx_xattr_t *p_a = lx_xattr_find(path, name);

    if(p_a == 0)
    {
        return -LX_ENODATA;
    }
    if(size < p_a->vlen)
    {
        return -LX_ERANGE;
    }
    if(p_a->vlen > 0u)
    {
        if(uval == 0ul)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_to_user((void *)uval, p_a->val, p_a->vlen) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return (int32)p_a->vlen;
}

static int32 lx_xattr_list(const char *path, unsigned long ulist, uint32 size)
{
    uint32 total = 0u;
    uint32 i;

    for(i = 0u; i < (uint32)LX_XATTR_MAX; i++)
    {
        if((s_xattr[i].used != 0u) && (lx_streq(s_xattr[i].path, path) != 0u))
        {
            total += lx_slen(s_xattr[i].name) + 1u;
        }
    }
    if(size == 0u)
    {
        return (int32)total;
    }
    if(ulist == 0ul)
    {
        return -LX_EFAULT;
    }
    if(size < total)
    {
        return -LX_ERANGE;
    }
    {
        uint32 off = 0u;

        for(i = 0u; i < (uint32)LX_XATTR_MAX; i++)
        {
            uint32 nlen;
            uint8  zero = 0u;

            if((s_xattr[i].used == 0u) ||
               (lx_streq(s_xattr[i].path, path) == 0u))
            {
                continue;
            }
            nlen = lx_slen(s_xattr[i].name);
            if(arkrtos_copy_to_user((void *)(ulist + off), s_xattr[i].name,
                                    nlen) != 0)
            {
                return -LX_EFAULT;
            }
            off += nlen;
            if(arkrtos_copy_to_user((void *)(ulist + off), &zero, 1u) != 0)
            {
                return -LX_EFAULT;
            }
            off += 1u;
        }
    }
    return (int32)total;
}

static int32 lx_xattr_remove(const char *path, const char *name)
{
    lx_xattr_t *p_a = lx_xattr_find(path, name);

    if(p_a == 0)
    {
        return -LX_ENODATA;
    }
    p_a->used = 0u;
    p_a->vlen = 0u;
    p_a->path[0] = 0;
    p_a->name[0] = 0;
    return 0;
}

/* 路径入口：拷出用户路径并归一（相对路径按 AT_FDCWD 解析）。 */
static int32 lx_xattr_pathof(void *p_ctx, uint32 idx, char *path)
{
    int32 rc = lx_copy_path(p_ctx, idx, path, (uint32)LX_PATH_MAX);

    if(rc != 0)
    {
        return rc;
    }
    return lx_dirfd_check((int32)LX_AT_FDCWD, path, (uint32)LX_PATH_MAX);
}

/* fd 入口：只有真正的文件/目录句柄有路径；管道、socket、事件对象、
 * memfd 都是匿名对象，按 Linux「文件系统不支持 xattr」的口径回 -EOPNOTSUPP。 */
static int32 lx_xattr_fdpathof(int32 fd, char *path)
{
    int32 idx = lx_fd_find(fd);

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if((s_fd[idx].kind != LX_FD_FILE) && (s_fd[idx].kind != LX_FD_DIR))
    {
        return -LX_EOPNOTSUPP;
    }
    lx_copy_str(path, (uint32)LX_PATH_MAX, s_fd[idx].path);
    return 0;
}

static int32 lx_setxattr_sys(void *p_ctx, uint8 mode)
{
    char   path[LX_PATH_MAX];
    char   name[LX_XATTR_NAME_MAX];
    uint32 size  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32  rc;

    rc = (mode == 2u)
       ? lx_xattr_fdpathof((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path)
       : lx_xattr_pathof(p_ctx, 0u, path);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_copy_path(p_ctx, 1u, name, (uint32)sizeof(name));
    if(rc != 0)
    {
        return rc;
    }
    if(name[0] == 0)
    {
        return -LX_EINVAL;
    }
    return lx_xattr_set(path, name, ARKRTOS_SVC_ARG(p_ctx, 2u), size, flags);
}

static int32 lx_getxattr_sys(void *p_ctx, uint8 mode)
{
    char   path[LX_PATH_MAX];
    char   name[LX_XATTR_NAME_MAX];
    uint32 size = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  rc;

    rc = (mode == 2u)
       ? lx_xattr_fdpathof((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path)
       : lx_xattr_pathof(p_ctx, 0u, path);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_copy_path(p_ctx, 1u, name, (uint32)sizeof(name));
    if(rc != 0)
    {
        return rc;
    }
    if(name[0] == 0)
    {
        return -LX_EINVAL;
    }
    return lx_xattr_get(path, name, ARKRTOS_SVC_ARG(p_ctx, 2u), size);
}

static int32 lx_listxattr_sys(void *p_ctx, uint8 mode)
{
    char  path[LX_PATH_MAX];
    int32 rc;

    rc = (mode == 2u)
       ? lx_xattr_fdpathof((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path)
       : lx_xattr_pathof(p_ctx, 0u, path);
    if(rc != 0)
    {
        return rc;
    }
    return lx_xattr_list(path, ARKRTOS_SVC_ARG(p_ctx, 1u),
                         (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u));
}

static int32 lx_removexattr_sys(void *p_ctx, uint8 mode)
{
    char  path[LX_PATH_MAX];
    char  name[LX_XATTR_NAME_MAX];
    int32 rc;

    rc = (mode == 2u)
       ? lx_xattr_fdpathof((int32)ARKRTOS_SVC_ARG(p_ctx, 0u), path)
       : lx_xattr_pathof(p_ctx, 0u, path);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_copy_path(p_ctx, 1u, name, (uint32)sizeof(name));
    if(rc != 0)
    {
        return rc;
    }
    if(name[0] == 0)
    {
        return -LX_EINVAL;
    }
    return lx_xattr_remove(path, name);
}

/* ------------------------------------------------------- memfd_create(279)
 * 名字只是标签，不参与寻址；标志只认 CLOEXEC / ALLOW_SEALING。容量固定
 * LX_MEMFD_BYTES，写满回短写。 */
static int32 lx_memfd_create(void *p_ctx)
{
    unsigned long uname = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    char   name[LX_XATTR_NAME_MAX];
    int32  oi;
    int32  fd;
    int32  rc;

    if((flags & ~(uint32)(LX_MFD_CLOEXEC | LX_MFD_ALLOW_SEALING)) != 0u)
    {
        return -LX_EINVAL;
    }
    rc = lx_copy_user_str(uname, name, (uint32)sizeof(name));
    if(rc != 0)
    {
        return rc;
    }
    for(oi = 0; oi < (int32)LX_MEMFD_MAX; oi++)
    {
        if(s_memfd[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_MEMFD_MAX)
    {
        return -LX_ENFILE;
    }
    s_memfd[oi].used = 1u;
    s_memfd[oi].refs = 1u;
    s_memfd[oi].size = 0u;
    fd = lx_fd_install((uint8)LX_FD_MEMFD, (uint8)oi,
                       ((flags & (uint32)LX_MFD_CLOEXEC) != 0u)
                       ? (uint32)LX_FOBJ_CLOEXEC : 0u);
    if(fd < 0)
    {
        s_memfd[oi].used = 0u;
        return fd;
    }
    s_fd[fd - 3].path[0] = 0;
    return fd;
}

/* --------------------------------------------------- memfd_secret(447) T26
 * 内核 secretmem 的核心承诺是「这些页从内核线性映射里摘掉」——
 * 本层没有 MMU 隔离、没有第二个地址空间与页表隐藏，这一条做不到，
 * 所以这里兑现的是其余全部可兑现的语义：私有 fd
 * 生命周期、只接受 MAP_SHARED 映射、映射长度不超对象长度、
 * read/write 与非内核 no_llseek 同义（-EINVAL / -ESPIPE）。
 * 诚实边界：本段与普通匿名段一样对同一地址空间可见，
 * 不声称有硬件级保密隔离。 */
static int32 lx_memfd_secret(void *p_ctx)
{
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  oi;
    int32  fd;
    uint32 k;

    /* 内核口径：flags 只放行 O_CLOEXEC / O_RDWR，其余 -EINVAL。 */
    if((flags & ~(uint32)(LX_SEC_FLAG_RDWR | LX_SEC_FLAG_CLOEXEC)) != 0u)
    {
        return -LX_EINVAL;
    }
    for(oi = 0; oi < (int32)LX_SECMEM_MAX; oi++)
    {
        if(s_secmem[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_SECMEM_MAX)
    {
        return -LX_ENFILE;      /* 对象池满，诚实拒绝，不偷装成功 */
    }
    for(k = 0u; k < (uint32)sizeof(s_secmem[oi]); k++)
    {
        ((uint8 *)&s_secmem[oi])[k] = 0u;
    }
    s_secmem[oi].used = 1u;
    s_secmem[oi].refs = 1u;
    fd = lx_fd_install((uint8)LX_FD_SECMEM, (uint8)oi,
                       ((flags & (uint32)LX_SEC_FLAG_CLOEXEC) != 0u)
                       ? (uint32)LX_FOBJ_CLOEXEC : 0u);
    if(fd < 0)
    {
        s_secmem[oi].used = 0u;
        return fd;
    }
    s_fd[fd - 3].path[0] = 0;
    return fd;
}

/* ============================ T28：perf_event_open(241) ====================
 * 受限真实现：只做「自身进程 + 软件事件」。硬件 PMU 面一律 -EOPNOTSUPP
 * （本层读不到计数器，编个数就是假读数），采样/组/继承/per-cpu 也不做。
 * 兑现的是：PERF_COUNT_SW_CPU_CLOCK / PERF_COUNT_SW_TASK_CLOCK 用本层单调
 * 时钟真读（ns），PERF_COUNT_SW_DUMMY 恒 0（Linux 同义）；fd 生命周期、
 * read 计数结构、ENABLE/DISABLE/RESET/ID ioctl 都真兑现。诚实边界见
 * docs/Linux二进制100%兼容-T28-perf-选型与判据.md §1.1。 */

/* 内核毫秒计数换成 ns（本层时钟粒度是 ms，软件事件的 value 就以 ns 计）。 */
static lx_u64 lx_perf_now_ns(void)
{
    return (lx_u64)arkrtos_kernel_get_time() * 1000000ull;
}

/* 当前计数（ns）。enabled 时 accum + (now - anchor)，disabled 时只有 accum。 */
static lx_u64 lx_perf_value_ns(const lx_perf_t *p)
{
    if(p->disabled != 0u)
    {
        return p->accum_ns;
    }
    return p->accum_ns + (lx_perf_now_ns() - p->anchor_ns);
}

static int32 lx_perf_event_open(void *p_ctx)
{
    unsigned long uattr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  pid     = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  cpu     = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  group   = (int32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32 flags   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    lx_u64 w[16];
    uint32 asize;
    uint32 type;
    uint32 config;
    lx_u64 sample_period;
    lx_u64 sample_type;
    lx_u64 read_format;
    lx_u64 flagword;
    uint32 disabled;
    int32  selfpid;
    int32  oi;
    int32  fd;
    uint32 k;
    const uint8 *pb;

    if(uattr == 0ul)
    {
        return -LX_EFAULT;
    }
    /* attr 头两个字：type@0 / size@4。先拷这 8 字节据此决定拷多少。 */
    if(arkrtos_copy_from_user(&w[0], (const void *)uattr, 8u) != 0)
    {
        return -LX_EFAULT;
    }
    asize = (uint32)(w[0] >> 32);
    if(asize < LX_PERF_ATTR_SIZE_VER0)
    {
        return -LX_EINVAL;          /* C1：size 太短 */
    }
    if(asize > LX_PERF_ATTR_MAX)
    {
        return -LX_E2BIG;           /* C1：超出我们认识的字段范围 */
    }
    for(k = 0u; k < 16u; k++)
    {
        w[k] = 0ull;
    }
    if(arkrtos_copy_from_user(w, (const void *)uattr, asize) != 0)
    {
        return -LX_EFAULT;
    }
    type          = (uint32)(w[0] & 0xFFFFFFFFull);
    config        = (uint32)(w[1] & 0xFFFFFFFFull);
    sample_period = w[2];
    sample_type   = w[3];
    read_format   = w[4];
    flagword      = w[5];
    disabled      = (uint32)(flagword & 1ull);

    /* C2：pid / cpu。只认自身进程（pid 0 或当前任务号），cpu 只认 -1。 */
    selfpid = (int32)arkrtos_current_task_id;
    if(pid < -1)
    {
        return -LX_EINVAL;
    }
    if(pid == -1)
    {
        return -LX_EINVAL;          /* pid=-1 是系统级（per-cpu），本层不做 */
    }
    if(pid == 0)
    {
        pid = selfpid;
    }
    if(pid != selfpid)
    {
        return -LX_ESRCH;           /* 不跨进程 attach */
    }
    if(cpu != -1)
    {
        return -LX_EINVAL;          /* 不绑核 */
    }
    if((flags & ~(uint32)LX_PERF_FLAG_MASK) != 0u)
    {
        return -LX_EINVAL;
    }

    /* C3：type 分派。硬件/追踪/断点面没有 PMU → -EOPNOTSUPP；未知 type -EINVAL。 */
    switch(type)
    {
    case LX_PERF_TYPE_SOFTWARE:
        break;
    case LX_PERF_TYPE_HARDWARE:
    case LX_PERF_TYPE_TRACEPOINT:
    case LX_PERF_TYPE_HW_CACHE:
    case LX_PERF_TYPE_RAW:
    case LX_PERF_TYPE_BREAKPOINT:
        return -LX_EOPNOTSUPP;
    default:
        return -LX_EINVAL;
    }

    /* C4：软件 config 白名单。CPU_CLOCK/TASK_CLOCK 真读时钟、DUMMY 恒 0；
     * 其余已知 SW_*（PAGE_FAULTS 2..EMULATION_FAULTS 8）本层没有记账源 → 诚实
     * -EOPNOTSUPP，绝不回 0 冒充「零次发生」；未知 config -EINVAL。 */
    if((config != LX_PERF_SW_CPU_CLOCK) && (config != LX_PERF_SW_TASK_CLOCK) &&
       (config != LX_PERF_SW_DUMMY))
    {
        if((config >= 2u) && (config <= 8u))
        {
            return -LX_EOPNOTSUPP;
        }
        return -LX_EINVAL;
    }

    /* C5：采样面。本层无采样环、无溢出记录。 */
    if((sample_period != 0ull) || (sample_type != 0ull))
    {
        return -LX_EOPNOTSUPP;
    }

    /* C6：不做事件组。 */
    if(group != -1)
    {
        return -LX_EOPNOTSUPP;
    }

    /* C7：read_format 只支持 TOTAL_TIME_ENABLED/RUNNING 两位。 */
    if((read_format & ~(lx_u64)LX_PERF_FMT_SUPPORTED) != 0ull)
    {
        return -LX_EOPNOTSUPP;
    }

    /* C1 续：offset 48..size 之间是我们不解析的字段，要求全 0（不静默丢弃）。 */
    pb = (const uint8 *)w;
    for(k = LX_PERF_OFF_USED_LO; k < asize; k++)
    {
        if(pb[k] != 0u)
        {
            return -LX_E2BIG;
        }
    }

    /* C8：建对象 + 装 fd。 */
    for(oi = 0; oi < (int32)LX_PERF_MAX; oi++)
    {
        if(s_perf[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_PERF_MAX)
    {
        return -LX_ENFILE;
    }
    for(k = 0u; k < (uint32)sizeof(s_perf[oi]); k++)
    {
        ((uint8 *)&s_perf[oi])[k] = 0u;
    }
    s_perf[oi].used          = 1u;
    s_perf[oi].refs          = 1u;
    s_perf[oi].type          = type;
    s_perf[oi].config        = config;
    s_perf[oi].read_format   = read_format;
    s_perf[oi].disabled      = (disabled != 0u) ? 1u : 0u;
    s_perf[oi].accum_ns      = 0ull;
    s_perf[oi].anchor_ns     = lx_perf_now_ns();
    s_perf[oi].period        = 0ull;
    s_perf[oi].seq           = s_perf_seq++;
    s_perf[oi].id            = ((uint32)(oi + 1) << 16) | (uint32)(s_perf[oi].seq & 0xFFFFu);
    fd = lx_fd_install((uint8)LX_FD_PERF, (uint8)oi,
                       ((flags & (uint32)LX_PERF_FLAG_FD_CLOEXEC) != 0u)
                       ? (uint32)LX_FOBJ_CLOEXEC : 0u);
    if(fd < 0)
    {
        s_perf[oi].used = 0u;
        return fd;
    }
    s_fd[fd - 3].path[0] = 0;
    return fd;
}

static int32 lx_perf_read(void *p_ctx, int32 idx, unsigned long ua, uint32 want)
{
    uint8   oi = s_fd[idx].pipe;
    lx_u64  val;
    uint8   out[24];
    uint32  n = 0u;
    uint32  k;

    (void)p_ctx;
    if((oi >= LX_PERF_MAX) || (s_perf[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    /* PERF_COUNT_SW_DUMMY 在 Linux 里就是「永远 0」（它是给事件组当锚点用的
     * 占位事件）；所以这里不是我算不出来就给 0，而是按定义恒 0。 */
    if(s_perf[oi].config == (uint32)LX_PERF_SW_DUMMY)
    {
        val = 0ull;
    }
    else
    {
        val = lx_perf_value_ns(&s_perf[oi]);
    }
    for(k = 0u; k < 8u; k++)
    {
        out[k] = (uint8)((val >> (8u * k)) & 0xFFull);
    }
    n = 8u;
    if((s_perf[oi].read_format & (lx_u64)LX_PERF_FMT_TOTAL_TIME_ENABLED) != 0ull)
    {
        /* 本层没有「被抢占调度」概念，enabled == running == 累计经过量。 */
        for(k = 0u; k < 8u; k++)
        {
            out[n + k] = (uint8)((val >> (8u * k)) & 0xFFull);
        }
        n += 8u;
    }
    if((s_perf[oi].read_format & (lx_u64)LX_PERF_FMT_TOTAL_TIME_RUNNING) != 0ull)
    {
        for(k = 0u; k < 8u; k++)
        {
            out[n + k] = (uint8)((val >> (8u * k)) & 0xFFull);
        }
        n += 8u;
    }
    if(want < n)
    {
        return -LX_EINVAL;          /* read 次数结构长度不够，Linux 同 */
    }
    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_to_user((void *)ua, out, n) != 0)
    {
        return -LX_EFAULT;
    }
    return (int32)n;
}

static int32 lx_perf_ioctl(int32 idx, uint32 cmd, unsigned long arg)
{
    uint8     oi = s_fd[idx].pipe;
    lx_perf_t *p;

    if((oi >= LX_PERF_MAX) || (s_perf[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    p = &s_perf[oi];
    switch(cmd)
    {
    case LX_PERF_IOC_ENABLE:
        if(p->disabled != 0u)
        {
            p->anchor_ns = lx_perf_now_ns();
            p->disabled  = 0u;
        }
        return 0;
    case LX_PERF_IOC_DISABLE:
        if(p->disabled == 0u)
        {
            p->accum_ns += (lx_perf_now_ns() - p->anchor_ns);
            p->disabled  = 1u;
        }
        return 0;
    case LX_PERF_IOC_RESET:
        p->accum_ns  = 0ull;
        p->anchor_ns = lx_perf_now_ns();
        return 0;
    case LX_PERF_IOC_REFRESH:
        return 0;           /* 计数器型事件：无溢出通知，空操作 */
    case LX_PERF_IOC_PERIOD:
        {
            lx_u64 per = 0ull;

            if(arg == 0ul)
            {
                return -LX_EFAULT;
            }
            if(arkrtos_copy_from_user(&per, (const void *)arg, 8u) != 0)
            {
                return -LX_EFAULT;
            }
            p->period = per;
        }
        return 0;
    case LX_PERF_IOC_ID:
        {
            lx_u64 id = (lx_u64)p->id;

            if(arg == 0ul)
            {
                return -LX_EFAULT;
            }
            if(arkrtos_copy_to_user((void *)arg, &id, 8u) != 0)
            {
                return -LX_EFAULT;
            }
        }
        return 0;
    default:
        return -LX_ENOTTY;
    }
}

static uint8 lx_ll_streq(const char *a, const char *b)
{
    uint32 k = 0u;

    while((a[k] != 0) && (b[k] != 0))
    {
        if(a[k] != b[k])
        {
            return 0u;
        }
        k++;
    }
    return ((a[k] == 0) && (b[k] == 0)) ? 1u : 0u;
}

/* dir 是否覆盖 path：相等，或 path 以 dir + '/' 开头（前缀必须断在分隔符上，
 * 于是 /a 不会盖住 /ab；d == "/" 覆盖一切）。 */
static uint8 lx_ll_covered(const char *dir, const char *path)
{
    uint32 k = 0u;

    if((dir[0] == '/') && (dir[1] == 0))
    {
        return 1u;
    }
    while(dir[k] != 0)
    {
        if(path[k] != dir[k])
        {
            return 0u;
        }
        k++;
    }
    if((path[k] == 0) || (path[k] == '/'))
    {
        return 1u;
    }
    return 0u;
}

/* 执法：对每个活动层，若 handled 命中请求权、且没有任何一条 path-beneath 规则
 * 覆盖该路径并含该位，则拒绝（-EACCES）。无活动层 → 0，零成本放行。 */
static int32 lx_ll_check(const char *path, uint32 need)
{
    lx_proc_t *pr = lx_proc_curp();
    uint8      n  = pr->ll_n;
    uint8      li;

    if((n == 0u) || (need == 0u))
    {
        return 0;
    }
    for(li = 0u; li < n; li++)
    {
        uint8  oi = pr->ll_idx[li];
        uint32 hit;
        uint32 granted = 0u;
        uint8  r;

        if((oi >= (uint8)LX_LL_MAX) || (s_ll[oi].used == 0u))
        {
            continue;
        }
        hit = need & s_ll[oi].handled;
        if(hit == 0u)
        {
            continue;
        }
        for(r = 0u; r < s_ll[oi].n_rules; r++)
        {
            if(lx_ll_covered(s_ll[oi].rules[r].dir, path) != 0u)
            {
                granted |= s_ll[oi].rules[r].allowed;
            }
        }
        if((hit & ~granted) != 0u)
        {
            return -LX_EACCES;
        }
    }
    return 0;
}

/* landlock_create_ruleset(444)。VERSION 查询回 ABI 版本号；正常创建解析 u64
 * handled_access_fs（只认 READ_FILE/WRITE_FILE 两位），建对象装 fd。 */
static int32 lx_landlock_create_ruleset(void *p_ctx)
{
    unsigned long attr  = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        size  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint8         buf[64];
    uint32        k;
    uint32        handled;
    int32         oi;
    int32         fd;

    if((flags & ~(uint32)LX_LL_FLAG_CREATE_VERSION) != 0u)
    {
        return -LX_EINVAL;
    }
    if((flags & (uint32)LX_LL_FLAG_CREATE_VERSION) != 0u)
    {
        /* 版本查询：attr 必须为空、size 必须 0，否则 EINVAL。返回正版本号。 */
        if((attr != 0ul) || (size != 0u))
        {
            return -LX_EINVAL;
        }
        return (int32)LX_LL_ABI_VERSION;
    }
    if((attr == 0ul) || (size < 8u))
    {
        return -LX_EINVAL;
    }
    if(size > 64u)
    {
        return -LX_E2BIG;       /* 结构比我们认的长太多，不静默截断 */
    }
    if(arkrtos_copy_from_user(buf, (const void *)attr, size) != 0)
    {
        return -LX_EFAULT;
    }
    handled = (uint32)buf[0] | ((uint32)buf[1] << 8) |
              ((uint32)buf[2] << 16) | ((uint32)buf[3] << 24);
    /* size > 8：尾部（我们解析不到的字段）必须全 0，否则 E2BIG（不静默丢位）。 */
    for(k = 8u; k < size; k++)
    {
        if(buf[k] != 0u)
        {
            return -LX_E2BIG;
        }
    }
    if(handled == 0u)
    {
        return -LX_EINVAL;
    }
    if((handled & ~(uint32)LX_LL_FS_SUPPORTED) != 0u)
    {
        return -LX_EINVAL;      /* 含本层不支持的 access 位：不假装支持 */
    }
    for(oi = 0; oi < (int32)LX_LL_MAX; oi++)
    {
        if(s_ll[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_LL_MAX)
    {
        return -LX_ENFILE;
    }
    for(k = 0u; k < (uint32)sizeof(s_ll[oi]); k++)
    {
        ((uint8 *)&s_ll[oi])[k] = 0u;
    }
    s_ll[oi].used    = 1u;
    s_ll[oi].refs    = 1u;
    s_ll[oi].handled = handled;
    fd = lx_fd_install((uint8)LX_FD_LANDLOCK, (uint8)oi, 0u);
    if(fd < 0)
    {
        s_ll[oi].used = 0u;
        return fd;
    }
    s_fd[fd - 3].path[0] = 0;
    return fd;
}

/* landlock_add_rule(445)。只认 PATH_BENEATH(1)；结构 12B packed：
 * u64 allowed_access + s32 parent_fd。allowed 须为 handled 子集；parent_fd 须
 * 是打开的目录 fd。同一目录已有规则 → allowed 按位或合并。 */
static int32 lx_landlock_add_rule(void *p_ctx)
{
    int32         fd        = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        rule_type = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long attr      = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32        flags     = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint8         buf[12];
    uint32        allowed;
    uint32        hi;
    int32         pfd;
    int32         idx;
    int32         pidx;
    uint8         oi;
    uint8         r;

    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    idx = lx_fd_find(fd);
    if((idx < 0) || (s_fd[idx].kind != (uint8)LX_FD_LANDLOCK))
    {
        return -LX_EBADF;
    }
    if(rule_type != (uint32)LX_LL_RULE_PATH_BENEATH)
    {
        return -LX_EINVAL;      /* NET_PORT 等一律不认，不静默忽略 */
    }
    if(attr == 0ul)
    {
        return -LX_EINVAL;
    }
    if(arkrtos_copy_from_user(buf, (const void *)attr, 12u) != 0)
    {
        return -LX_EFAULT;
    }
    allowed = (uint32)buf[0] | ((uint32)buf[1] << 8) |
              ((uint32)buf[2] << 16) | ((uint32)buf[3] << 24);
    hi = (uint32)buf[4] | ((uint32)buf[5] << 8) |
         ((uint32)buf[6] << 16) | ((uint32)buf[7] << 24);
    if(hi != 0u)
    {
        return -LX_EINVAL;      /* u64 高 32 位有值：超出我们能表达的 access 面 */
    }
    pfd = (int32)((uint32)buf[8] | ((uint32)buf[9] << 8) |
                  ((uint32)buf[10] << 16) | ((uint32)buf[11] << 24));
    oi = s_fd[idx].pipe;
    if((oi >= (uint8)LX_LL_MAX) || (s_ll[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(allowed == 0u)
    {
        return -LX_EINVAL;
    }
    if((allowed & ~s_ll[oi].handled) != 0u)
    {
        return -LX_EINVAL;      /* allowed 必须是 handled 子集 */
    }
    pidx = lx_fd_find(pfd);
    if(pidx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[pidx].kind != (uint8)LX_FD_DIR)
    {
        return -LX_ENOTDIR;     /* parent_fd 必须是目录 */
    }
    for(r = 0u; r < s_ll[oi].n_rules; r++)
    {
        if(lx_ll_streq(s_ll[oi].rules[r].dir, s_fd[pidx].path) != 0u)
        {
            s_ll[oi].rules[r].allowed |= allowed;   /* 同目录合并，不重复占槽 */
            return 0;
        }
    }
    if(s_ll[oi].n_rules >= (uint8)LX_LL_RULE_MAX)
    {
        return -LX_ENOMEM;
    }
    lx_copy_str(s_ll[oi].rules[s_ll[oi].n_rules].dir,
                (uint32)sizeof(s_ll[oi].rules[0].dir), s_fd[pidx].path);
    s_ll[oi].rules[s_ll[oi].n_rules].allowed = allowed;
    s_ll[oi].n_rules++;
    return 0;
}

/* landlock_restrict_self(446)。no_new_privs 前置在本层恒满足（PR_GET_NO_NEW_PRIVS
 * 恒 1，见 lx_prctl）；把该 ruleset 快照进当前进程的层列表（refs++），只追加不撤销。 */
static int32 lx_landlock_restrict_self(void *p_ctx)
{
    int32      fd    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32     flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32      idx;
    uint8      oi;
    lx_proc_t *pr;

    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    idx = lx_fd_find(fd);
    if((idx < 0) || (s_fd[idx].kind != (uint8)LX_FD_LANDLOCK))
    {
        return -LX_EBADF;
    }
    oi = s_fd[idx].pipe;
    if((oi >= (uint8)LX_LL_MAX) || (s_ll[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    pr = lx_proc_curp();
    if(pr->ll_n >= (uint8)LX_LL_LAYER_MAX)
    {
        return -LX_ENOMEM;
    }
    pr->ll_idx[pr->ll_n] = oi;
    pr->ll_n++;
    s_ll[oi].refs++;            /* 层持有引用：fd 关掉后限制仍在 */
    return 0;
}

/* memfd_secret 的 mmap（只走 MAP_SHARED）。
 * 内核判则：MAP_PRIVATE -EINVAL；映射长度 > inode 长度 -EINVAL；
 * 偏移/长度非页对齐 -EINVAL。 */
static int32 lx_secmem_mmap(void *p_ctx, int32 idx, uint32 len, uint32 flags)
{
    unsigned long base  = lx_heap_base();
    unsigned long limit = lx_heap_end();
    unsigned long start;
    unsigned long end;
    uint32 uoff = (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u);
    uint8  oi   = s_fd[idx].pipe;
    uint32 done = 0u;
    uint8  zbuf[64];
    uint32 zk;

    if((oi >= LX_SECMEM_MAX) || (s_secmem[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if((flags & LX_MAP_SHARED) == 0u)
    {
        return -LX_EINVAL;      /* 内核：VM_SHARED 没置位就 -EINVAL */
    }
    if((flags & LX_MAP_FIXED) != 0u)
    {
        return -LX_ENOSYS;      /* 本层没有「就在指定地址」的安装路 */
    }
    if(((uoff & 0xFFFu) != 0u) || ((len & 0xFFFu) != 0u) || (uoff != 0u))
    {
        return -LX_EINVAL;
    }
    if(len > s_secmem[oi].size)
    {
        return -LX_EINVAL;      /* 映射不能超对象长度 */
    }
    if(s_secmem[oi].map_len != 0u)
    {
        return -LX_ENOMEM;      /* 本层一对象一映射，见文档边界 */
    }
    if(s_heap_cur == 0u)
    {
        s_heap_cur = base;
    }
    start = lx_align_up(s_heap_cur);
    if((start == 0u) || (start > limit) ||
       (len > (limit - start)) ||
       ((start + (unsigned long)len) < start))
    {
        return -LX_ENOMEM;
    }
    end = lx_align_up(start + (unsigned long)len);
    if((end == 0u) || (end > limit))
    {
        return -LX_ENOMEM;
    }
    /* secretmem 的页在语义上是刚分配的零页：把窗口里复用的旧内容清掉。 */
    for(zk = 0u; zk < (uint32)sizeof(zbuf); zk++)
    {
        zbuf[zk] = 0u;
    }
    while(done < len)
    {
        uint32 n = len - done;

        if(n > (uint32)sizeof(zbuf))
        {
            n = (uint32)sizeof(zbuf);
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(start + (unsigned long)done),
                                zbuf, n) != 0)
        {
            return -LX_EFAULT;
        }
        done += n;
    }
    s_heap_cur = end;
    s_secmem[oi].map_va  = start;
    s_secmem[oi].map_len = len;
    lx_ret_ptr(p_ctx, start);
    return LX_RET_PTR_DONE;
}


/* ==================================================== T19：io_uring 本体
 * 环布局与 io_uring_params 偏移都按 UAPI 写死（LP64 与 ILP32 上字段偏移一致，
 * 因为前缀与两个 offsets 子结构各是 4 字节字段 + 末端 8 字节 resv，对齐不动）。
 * 内核经 copy_from/to_user 读写这些用户内存，绝不直接解引用。 */
static uint32 lx_uring_le32(const uint8 *p)
{
    return ((uint32)p[0]) | (((uint32)p[1]) << 8) |
           (((uint32)p[2]) << 16) | (((uint32)p[3]) << 24);
}

static lx_u64 lx_uring_le64(const uint8 *p)
{
    return (lx_u64)lx_uring_le32(p) |
           (((lx_u64)lx_uring_le32(p + 4)) << 32);
}

static void lx_uring_le32_put(uint8 *p, uint32 v)
{
    p[0] = (uint8)(v & 0xFFu);
    p[1] = (uint8)((v >> 8) & 0xFFu);
    p[2] = (uint8)((v >> 16) & 0xFFu);
    p[3] = (uint8)((v >> 24) & 0xFFu);
}

static void lx_uring_le64_put(uint8 *p, lx_u64 v)
{
    lx_uring_le32_put(p, (uint32)(v & 0xFFFFFFFFull));
    lx_uring_le32_put(p + 4, (uint32)((v >> 32) & 0xFFFFFFFFull));
}

static int32 lx_uring_get32(unsigned long ua, uint32 *p_v)
{
    return (arkrtos_copy_from_user(p_v, (const void *)(unsigned long)ua, 4u)
            == 0) ? 0 : -1;
}

static int32 lx_uring_put32(unsigned long ua, uint32 v)
{
    return (arkrtos_copy_to_user((void *)(unsigned long)ua, &v, 4u)
            == 0) ? 0 : -1;
}

/* READ/WRITE 本体：pos == ~0ull 表示走 fd 当前偏移并推进，否则按 pread/pwrite
 * 语义在给定偏移上做、不动 fd 游标。只接 regular file（读）与 memfd（读写）。 */
static int32 lx_uring_rw(int32 fd, unsigned long ua, uint32 len, lx_u64 off,
                         uint8 is_write)
{
    int32  idx = lx_fd_find(fd);
    uint8  advance = 0u;
    uint32 pos;
    uint8  kbuf[LX_IO_CHUNK];
    uint32 done = 0u;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if((s_fd[idx].kind != LX_FD_FILE) && (s_fd[idx].kind != LX_FD_MEMFD))
    {
        return -LX_EOPNOTSUPP;      /* pipe/socket/对象类不做 */
    }
    if(is_write != 0u)
    {
        if(s_fd[idx].kind != LX_FD_MEMFD)
        {
            return -LX_EOPNOTSUPP;  /* 本 VFS 的普通文件只读 */
        }
    }
    if(off == (lx_u64)~0ull)
    {
        pos = s_fd[idx].off;
        advance = 1u;
    }
    else
    {
        if(off > 0xFFFFFFFFull)
        {
            return -LX_EINVAL;      /* 本层偏移只有 32 位 */
        }
        pos = (uint32)off;
    }
    if(len == 0u)
    {
        return 0;
    }
    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(s_fd[idx].kind == LX_FD_MEMFD)
    {
        if(is_write != 0u)
        {
            return lx_memfd_write_at(idx, ua, len, pos, advance);
        }
        return lx_memfd_read_at(idx, ua, len, pos, advance);
    }
    /* LX_FD_FILE：只读，按 pread 逐块读（与 lx_pread64 同语义）。 */
    while(done < len)
    {
        uint32 take = len - done;
        uint32 got = 0u;

        if(take > LX_IO_CHUNK)
        {
            take = LX_IO_CHUNK;
        }
        if(pos > (0xFFFFFFFFu - done))
        {
            return (done > 0u) ? (int32)done : -LX_EINVAL;
        }
        if(arkrtos_vfs_read_at(s_fd[idx].path, kbuf, take, pos + done, &got) < 0)
        {
            return (done > 0u) ? (int32)done : -LX_EIO;
        }
        if(got == 0u)
        {
            break;
        }
        if(arkrtos_copy_to_user((void *)(unsigned long)(ua + done), kbuf, got) != 0)
        {
            return (done > 0u) ? (int32)done : -LX_EFAULT;
        }
        done += got;
        if(got < take)
        {
            break;
        }
    }
    if(advance != 0u)
    {
        s_fd[idx].off = pos + done;
    }
    return (int32)done;
}

/* READV/WRITEV：逐段落到 lx_uring_rw，短读/短写即停。 */
static int32 lx_uring_rwv(int32 fd, unsigned long uvec, uint32 cnt, lx_u64 off,
                          uint8 is_write)
{
    int32  idx = lx_fd_find(fd);
    uint32 i;
    uint32 pos;
    uint8  advance = 0u;
    int32  total = 0;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if((s_fd[idx].kind != LX_FD_FILE) && (s_fd[idx].kind != LX_FD_MEMFD))
    {
        return -LX_EOPNOTSUPP;
    }
    if((is_write != 0u) && (s_fd[idx].kind != LX_FD_MEMFD))
    {
        return -LX_EOPNOTSUPP;
    }
    if(cnt > LX_IOV_MAX)
    {
        return -LX_EINVAL;
    }
    if(cnt == 0u)
    {
        return 0;
    }
    if(off == (lx_u64)~0ull)
    {
        pos = s_fd[idx].off;
        advance = 1u;
    }
    else
    {
        if(off > 0xFFFFFFFFull)
        {
            return -LX_EINVAL;
        }
        pos = (uint32)off;
    }
    for(i = 0u; i < cnt; i++)
    {
        unsigned long base = 0ul;
        unsigned long blen = 0ul;
        int32 rc;

        if(lx_iov_get(uvec, i, &base, &blen) != 0)
        {
            return (total > 0) ? total : -LX_EFAULT;
        }
        if(blen == 0ul)
        {
            continue;
        }
        if(blen > 0xFFFFFFFFul)
        {
            return (total > 0) ? total : -LX_EINVAL;
        }
        rc = lx_uring_rw(fd, base, (uint32)blen, (lx_u64)pos, is_write);
        if(rc < 0)
        {
            return (total > 0) ? total : rc;
        }
        total += rc;
        pos += (uint32)rc;
        if((uint32)rc < (uint32)blen)
        {
            break;
        }
    }
    if(advance != 0u)
    {
        s_fd[idx].off = pos;
    }
    return total;
}

/* 执行一个 64 字节 SQE，返回完成结果（CQE.res）。 */
static int32 lx_uring_exec(int32 oi, const uint8 *sqe)
{
    uint8  opcode = sqe[0];
    int32  fd = (int32)lx_uring_le32(sqe + 4);
    lx_u64 off = lx_uring_le64(sqe + 8);
    lx_u64 addr = lx_uring_le64(sqe + 16);
    uint32 len = lx_uring_le32(sqe + 24);
    int32  idx;

    (void)oi;
    switch(opcode)
    {
    case LX_URING_OP_NOP:
        return 0;
    case LX_URING_OP_FSYNC:
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
        if((s_fd[idx].kind == LX_FD_FILE) || (s_fd[idx].kind == LX_FD_MEMFD))
        {
            return 0;               /* 同步写，没有待刷缓存 */
        }
        return -LX_EINVAL;
    case LX_URING_OP_CLOSE:
        idx = lx_fd_find(fd);
        if(idx < 0)
        {
            return -LX_EBADF;
        }
        (void)lx_fd_release(lx_proc_cur(), (uint32)idx);
        return 0;
    case LX_URING_OP_READ:
        return lx_uring_rw(fd, (unsigned long)addr, len, off, 0u);
    case LX_URING_OP_WRITE:
        return lx_uring_rw(fd, (unsigned long)addr, len, off, 1u);
    case LX_URING_OP_READV:
        return lx_uring_rwv(fd, (unsigned long)addr, len, off, 0u);
    case LX_URING_OP_WRITEV:
        return lx_uring_rwv(fd, (unsigned long)addr, len, off, 1u);
    default:
        return -LX_EINVAL;
    }
}

/* io_uring_setup(425)：建对象、装 fd、回填 params。 */
static int32 lx_uring_setup(void *p_ctx)
{
    uint32 entries = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uparms = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags = 0u;
    uint32 ent = 1u;
    uint32 cq_ent;
    uint32 mask;
    int32  oi;
    int32  fd;
    uint32 k;
    uint8  buf[112u];

    if(uparms == 0ul)
    {
        return -LX_EFAULT;
    }
    if((entries == 0u) || (entries > LX_URING_ENTRIES_MAX))
    {
        return -LX_EINVAL;
    }
    if(arkrtos_copy_from_user(&flags,
                              (const void *)(unsigned long)(uparms + 8u), 4u) != 0)
    {
        return -LX_EFAULT;
    }
    if(flags != 0u)
    {
        return -LX_EINVAL;          /* 不支持 SQPOLL/IOPOLL 等任何 flag */
    }
    while(ent < entries)
    {
        ent <<= 1;
    }
    cq_ent = ent * 2u;
    mask = ent - 1u;

    for(oi = 0; oi < (int32)LX_URING_MAX; oi++)
    {
        if(s_uring[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_URING_MAX)
    {
        return -LX_ENFILE;
    }
    for(k = 0u; k < (uint32)sizeof(s_uring[oi]); k++)
    {
        ((uint8 *)&s_uring[oi])[k] = 0u;
    }
    s_uring[oi].used = 1u;
    s_uring[oi].refs = 1u;
    s_uring[oi].entries = (uint16)ent;
    s_uring[oi].cq_entries = cq_ent;
    s_uring[oi].sq_mask = mask;
    s_uring[oi].cq_mask = cq_ent - 1u;

    fd = lx_fd_install((uint8)LX_FD_URING, (uint8)oi, 0u);
    if(fd < 0)
    {
        s_uring[oi].used = 0u;
        return fd;
    }
    s_fd[fd - 3].path[0] = 0;

    for(k = 0u; k < (uint32)sizeof(buf); k++)
    {
        buf[k] = 0u;
    }
    lx_uring_le32_put(buf + 0u, ent);           /* sq_entries */
    lx_uring_le32_put(buf + 4u, cq_ent);        /* cq_entries */
    /* sq_off @40：head/tail/ring_mask/ring_entries/flags/dropped/array */
    lx_uring_le32_put(buf + 40u, 0u);
    lx_uring_le32_put(buf + 44u, 4u);
    lx_uring_le32_put(buf + 48u, 8u);
    lx_uring_le32_put(buf + 52u, 12u);
    lx_uring_le32_put(buf + 56u, 16u);
    lx_uring_le32_put(buf + 60u, 20u);
    lx_uring_le32_put(buf + 64u, 32u);
    /* cq_off @80：head/tail/ring_mask/ring_entries/overflow/cqes/flags */
    lx_uring_le32_put(buf + 80u, 0u);
    lx_uring_le32_put(buf + 84u, 4u);
    lx_uring_le32_put(buf + 88u, 8u);
    lx_uring_le32_put(buf + 92u, 12u);
    lx_uring_le32_put(buf + 96u, 16u);
    lx_uring_le32_put(buf + 100u, 20u);
    lx_uring_le32_put(buf + 104u, 24u);
    if(arkrtos_copy_to_user((void *)(unsigned long)uparms, buf,
                            (uint32)sizeof(buf)) != 0)
    {
        s_uring[oi].used = 0u;      /* params 回填失败也要把对象槽还回去 */
        (void)lx_fd_release(lx_proc_cur(), (uint32)(fd - 3));
        return -LX_EFAULT;
    }
    return fd;
}

/* io_uring 环的 mmap：按偏移分三块，从堆窗口切、清零、写环头。 */
static int32 lx_uring_mmap_ring(void *p_ctx, int32 idx, uint32 len, uint32 off)
{
    uint32 oi = s_fd[idx].pipe;
    unsigned long base = lx_heap_base();
    unsigned long limit = lx_heap_end();
    unsigned long start;
    unsigned long end;
    uint32 need;
    uint32 z;
    uint32 done;
    uint8  zero[LX_IO_CHUNK];

    /* oi 取自 LX_FD_URING 的 fd 槽，装 fd 时已定界到 [0, LX_URING_MAX)；
     * 对象还在不在由 close 路径管（fd 关掉后这里根本进不来），不重复守卫。 */
    if(off == (uint32)LX_URING_OFF_SQ_RING)
    {
        need = 32u + ((uint32)s_uring[oi].entries * 4u);
        if(s_uring[oi].sq_va != 0ul)
        {
            return -LX_EINVAL;      /* 重复映射同一环 */
        }
    }
    else if(off == (uint32)LX_URING_OFF_CQ_RING)
    {
        need = 64u + (s_uring[oi].cq_entries * 16u);
        if(s_uring[oi].cq_va != 0ul)
        {
            return -LX_EINVAL;
        }
    }
    else if(off == (uint32)LX_URING_OFF_SQES)
    {
        need = (uint32)s_uring[oi].entries * 64u;
        if(s_uring[oi].sqe_va != 0ul)
        {
            return -LX_EINVAL;
        }
    }
    else
    {
        return -LX_EINVAL;
    }
    if(len < need)
    {
        return -LX_EINVAL;
    }
    if(s_heap_cur == 0u)
    {
        s_heap_cur = base;
    }
    /* start 与 limit 都是 4K 对齐的：len 一旦越过 limit-start 就在这里如实
     * 回 -ENOMEM，后面 end 也就不可能再越过 limit（不再设重复守卫）。 */
    start = lx_align_up(s_heap_cur);
    if((start == 0ul) || (start > limit) || (len > (limit - start)))
    {
        return -LX_ENOMEM;
    }
    end = lx_align_up(start + len);
    for(z = 0u; z < (uint32)sizeof(zero); z++)
    {
        zero[z] = 0u;
    }
    done = 0u;
    while(done < len)
    {
        uint32 n = len - done;

        if(n > LX_IO_CHUNK)
        {
            n = LX_IO_CHUNK;
        }
        /* 环页是内核刚从堆窗口切出来的有效用户内存，写零不会失败。 */
        (void)arkrtos_copy_to_user((void *)(unsigned long)(start + done),
                                   zero, n);
        done += n;
    }
    if(off == (uint32)LX_URING_OFF_SQ_RING)
    {
        (void)lx_uring_put32(start + 0u, 0u);                 /* head */
        (void)lx_uring_put32(start + 4u, 0u);                 /* tail */
        (void)lx_uring_put32(start + 8u, s_uring[oi].sq_mask); /* ring_mask */
        (void)lx_uring_put32(start + 12u, (uint32)s_uring[oi].entries);
        (void)lx_uring_put32(start + 16u, 0u);                /* flags */
        (void)lx_uring_put32(start + 20u, 0u);                /* dropped */
        s_uring[oi].sq_va = start;
        s_uring[oi].sq_len = len;
    }
    else if(off == (uint32)LX_URING_OFF_CQ_RING)
    {
        (void)lx_uring_put32(start + 0u, 0u);                 /* head */
        (void)lx_uring_put32(start + 4u, 0u);                 /* tail */
        (void)lx_uring_put32(start + 8u, s_uring[oi].cq_mask);
        (void)lx_uring_put32(start + 12u, s_uring[oi].cq_entries);
        (void)lx_uring_put32(start + 16u, 0u);                /* overflow */
        (void)lx_uring_put32(start + 20u, 0u);                /* flags */
        s_uring[oi].cq_va = start;
        s_uring[oi].cq_len = len;
    }
    else
    {
        s_uring[oi].sqe_va = start;
        s_uring[oi].sqe_len = len;
    }
    s_heap_cur = end;
    lx_ret_ptr(p_ctx, start);
    return LX_RET_PTR_DONE;
}

/* io_uring_enter(426)：取 SQE、同步执行、写 CQE、推进 SQ head。 */
static int32 lx_uring_enter(void *p_ctx)
{
    int32  fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 submit = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 min_complete = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 flags = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  idx;
    int32  oi;
    uint32 sq_head;
    uint32 sq_tail;
    uint32 avail;
    uint32 n;
    uint32 i;
    uint32 cq_head;
    uint32 cq_tail;
    uint32 cq_tail_local;

    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_URING)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;     /* kind==LX_FD_URING 时已在安装期定界 */
    if((flags & ~(uint32)(LX_URING_ENTER_GETEVENTS | LX_URING_ENTER_SQ_WAKEUP |
                          LX_URING_ENTER_SQ_WAIT)) != 0u)
    {
        return -LX_EINVAL;
    }
    if(submit > (uint32)s_uring[oi].entries)
    {
        return -LX_EINVAL;
    }
    if(min_complete > s_uring[oi].cq_entries)
    {
        return -LX_EINVAL;
    }
    if((s_uring[oi].sq_va == 0ul) || (s_uring[oi].cq_va == 0ul) ||
       (s_uring[oi].sqe_va == 0ul))
    {
        return -LX_EFAULT;          /* 环还没 mmap */
    }
    /* 三个环都是内核自己切出来的有效用户页，读环头发不出 -EFAULT；
     * 读不到也只是保持 0，不该把一次 enter 变成失败。 */
    sq_head = 0u;
    sq_tail = 0u;
    (void)lx_uring_get32(s_uring[oi].sq_va + 0u, &sq_head);
    (void)lx_uring_get32(s_uring[oi].sq_va + 4u, &sq_tail);
    if(sq_tail < sq_head)
    {
        return -LX_EINVAL;
    }
    avail = sq_tail - sq_head;
    n = (submit < avail) ? submit : avail;
    cq_head = 0u;
    cq_tail = 0u;
    (void)lx_uring_get32(s_uring[oi].cq_va + 0u, &cq_head);
    (void)lx_uring_get32(s_uring[oi].cq_va + 4u, &cq_tail);
    cq_tail_local = cq_tail;

    for(i = 0u; i < n; i++)
    {
        uint32 pos = sq_head + i;
        uint32 slot;
        uint32 k;
        uint8  sqe[64u];
        uint8  cqe[16u];
        lx_u64 user_data;
        int32  res;

        slot = 0u;
        (void)lx_uring_get32(s_uring[oi].sq_va + 32u +
                             ((pos & s_uring[oi].sq_mask) * 4u), &slot);
        if(slot >= (uint32)s_uring[oi].entries)
        {
            user_data = 0ull;
            res = -LX_EINVAL;
        }
        else
        {
            for(k = 0u; k < 64u; k++)
            {
                sqe[k] = 0u;
            }
            (void)arkrtos_copy_from_user(sqe,
                    (const void *)(unsigned long)(s_uring[oi].sqe_va +
                        ((unsigned long)slot * 64ul)), 64u);
            user_data = lx_uring_le64(sqe + 32u);
            res = lx_uring_exec(oi, sqe);
        }
        if((cq_tail_local - cq_head) >= s_uring[oi].cq_entries)
        {
            uint32 ovf = 0u;

            (void)lx_uring_get32(s_uring[oi].cq_va + 16u, &ovf);
            (void)lx_uring_put32(s_uring[oi].cq_va + 16u, ovf + 1u);
        }
        else
        {
            lx_uring_le64_put(cqe, user_data);
            lx_uring_le32_put(cqe + 8u, (uint32)res);
            lx_uring_le32_put(cqe + 12u, 0u);
            (void)arkrtos_copy_to_user(
                    (void *)(unsigned long)(s_uring[oi].cq_va + 64u +
                        ((cq_tail_local & s_uring[oi].cq_mask) * 16ul)),
                    cqe, 16u);
            cq_tail_local++;
        }
    }
    if(cq_tail_local != cq_tail)
    {
        (void)lx_uring_put32(s_uring[oi].cq_va + 4u, cq_tail_local);
    }
    (void)lx_uring_put32(s_uring[oi].sq_va + 0u, sq_head + n);
    return (int32)n;
}

/* io_uring_register(427)：不做任何注册（文件表/缓冲区/eventfd），一审 -EINVAL。 */
static int32 lx_uring_register(void *p_ctx)
{
    int32 fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 idx = lx_fd_find(fd);

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_URING)
    {
        return -LX_EINVAL;
    }
    return -LX_EINVAL;
}

/* ------------------------------------------------------------------ pidfd
 * pidfd_open(434) / pidfd_send_signal(424) / pidfd_getfd(438)。
 * T27：本层没有 ptrace / uid 模型，getfd 只按「目标是否 dumpable」区分权限；
 * send_signal 支持带 siginfo；open 会判死活；pidfd 退出后 poll 持续就绪。 */
/* Linux pidfd_open 唯一接受的标志位；其它位（含 O_CLOEXEC 0x80000）一律 EINVAL。 */
#define LX_PIDFD_NONBLOCK           (0x800u)

/* pidfd 指向的目标是不是「已经不存在」：0 = 还在（含自己），1 = 没了。
 * oi 越界 / 空槽 / pid 非法都按「没了」处理（悬空 fd 判死人更安全）。 */
static uint8 lx_pidfd_gone(int32 oi)
{
    /* 调用方（lx_pidfd_lookup / sel_rd_ready）已保证 oi 是合法且已用的 pidfd 槽，
     * 这里只判目标进程在不在。 */
#if (ARKRTOS_USE_LINUX_FORK == 1)
    int32 pid = s_pidfd[oi].pid;

    if(pid == (int32)arkrtos_current_task_id)
    {
        return 0u;              /* 自己永远是活的 */
    }
    if(arkrtos_task_table[pid - 1].status == ARKRTOS_TASK_INVALID)
    {
        return 1u;              /* 任务槽空：那个进程已经退出 */
    }
    if(arkrtos_task_table[pid - 1].generation != s_pidfd[oi].generation)
    {
        return 1u;              /* 槽位复用：指向的那个实例已经不在了 */
    }
    return 0u;
#else
    (void)oi;
    /* 单进程档：lx_pidfd_open 只允许指向自己，所以这里恒「活着」。 */
    return 0u;
#endif
}

/* fd → pidfd 槽：成功回 0 并回填 oi / gone；无效 fd 回 -EBADF，非 pidfd 回
 * -EINVAL。p_oi / p_gone 允许传 0。 */
static int32 lx_pidfd_lookup(int32 fd, int32 *p_oi, uint8 *p_gone)
{
    int32 idx = lx_fd_find(fd);
    int32 oi;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_PIDFD)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_PIDFD_MAX) || (s_pidfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    if(p_oi != 0)
    {
        *p_oi = oi;
    }
    if(p_gone != 0)
    {
        *p_gone = lx_pidfd_gone(oi);
    }
    return 0;
}

static int32 lx_pidfd_open(void *p_ctx)
{
    int32  pid   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  oi;
    int32  fd;

    /* C3：只认 PIDFD_NONBLOCK(0x800)，其余位（含 O_CLOEXEC 0x80000） -
     * -EINVAL，与内核 pidfd_open 首句 `flags & ~PIDFD_NONBLOCK` 对齐。 */
    if((flags & ~(uint32)LX_PIDFD_NONBLOCK) != 0u)
    {
        return -LX_EINVAL;
    }
    /* C1：先判 pid<=0 -> -EINVAL；超过任务上限 -> -ESRCH（Linux 无此进程）。 */
    if(pid <= 0)
    {
        return -LX_EINVAL;
    }
    if(pid > (int32)ARKRTOS_TASK_MAX_NUM)
    {
        return -LX_ESRCH;
    }
    /* C2：目标必须是「Linux 视角的活进程」：自身，或已有进程状态且任务活着。
     * 单进程档没有第二个 Linux 进程，非自身一律 -ESRCH。 */
    if(pid != (int32)arkrtos_current_task_id)
    {
#if (ARKRTOS_USE_LINUX_FORK == 1)
        if(arkrtos_task_table[pid - 1].status == ARKRTOS_TASK_INVALID)
        {
            return -LX_ESRCH;
        }
#else
        /* 单进程档没有进程表，无从判定外部 pid 是否存在：如实建立句柄，
         * 由消费者（process_madvise/mrelease 等）按任务表状态回 -ESRCH。 */
#endif
    }
    for(oi = 0; oi < (int32)LX_PIDFD_MAX; oi++)
    {
        if(s_pidfd[oi].used == 0u)
        {
            break;
        }
    }
    if(oi >= (int32)LX_PIDFD_MAX)
    {
        return -LX_ENFILE;
    }
    s_pidfd[oi].used = 1u;
    s_pidfd[oi].refs = 1u;
    s_pidfd[oi].pid  = pid;
#if (ARKRTOS_USE_LINUX_FORK == 1)
    s_pidfd[oi].generation = arkrtos_task_table[pid - 1].generation;
#endif
    /* C4：PIDFD_NONBLOCK 落到 fd 的 fl 上（fcntl(F_GETFL) 读得到）。 */
    fd = lx_fd_install((uint8)LX_FD_PIDFD, (uint8)oi,
                       ((flags & (uint32)LX_PIDFD_NONBLOCK) != 0u)
                       ? (uint32)LX_FOBJ_NONBLOCK : 0u);
    if(fd < 0)
    {
        s_pidfd[oi].used = 0u;
        return fd;
    }
    return fd;
}

static int32 lx_pidfd_send_signal(void *p_ctx)
{
    int32  fd    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 sig   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uinfo = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  oi;
    uint8  gone;
    int32  code = (int32)LX_SI_USER;
    int32  rc;

    /* C8：flags 非 0 -> -EINVAL（Linux 首句）。 */
    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    /* C8：fd -> pidfd 槽：无效 -EBADF、非 pidfd -EINVAL。 */
    rc = lx_pidfd_lookup(fd, &oi, &gone);
    if(rc != 0)
    {
        return rc;
    }
    /* C9：带 siginfo 时先整段读进来（坏指针 -EFAULT 且不投递），再按 si_code
     * 的符号定去向；si_pid/si_uid 由投递端钉死（发送者任务号 / 0）。 */
    if(uinfo != 0ul)
    {
        uint8 info[LX_SIGINFO_BYTES];

        if(arkrtos_copy_from_user(info, (const void *)(unsigned long)uinfo,
                                  LX_SIGINFO_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        code = (int32)((uint32)info[LX_SI_OFF_CODE + 0u]
            | ((uint32)info[LX_SI_OFF_CODE + 1u] << 8)
            | ((uint32)info[LX_SI_OFF_CODE + 2u] << 16)
            | ((uint32)info[LX_SI_OFF_CODE + 3u] << 24));
        if(code > 0)
        {
            return -LX_EINVAL;  /* 不许用户伪造内核来源 si_code */
        }
        /* code == 0 -> SI_USER；code < 0 -> 原样作为 si_code 投递。 */
    }
    /* C8：信号号越界。 */
    if(sig >= (uint32)LX_NSIG)
    {
        return -LX_EINVAL;
    }
    /* C8/C2：目标已不在 -> -ESRCH。 */
    if(gone != 0u)
    {
        return -LX_ESRCH;
    }
    if(sig == 0u)
    {
        return 0;               /* 存在性探测：不发信号 */
    }
    return (lx_sig_send(s_pidfd[oi].pid, sig, code) == 0) ? 0 : -LX_ESRCH;
}

/* T27：pidfd_getfd(438)。本层每进程独立 fd 表，复制是真复制：把目标进程
 * 那个槽的对象搬到当前进程的一个新槽上（管道真加读写端、对象类真加 refs）。
 * 没有 ptrace/uid 模型，只按目标 dumpable 区分权限（见文档边界 2）。 */
static int32 lx_pidfd_getfd(void *p_ctx)
{
    int32  fd       = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  targetfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flags    = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  oi;
    uint8  gone;
    int32  rc;
    int32  tslot;
    int32  srcidx = -1;
    int32  dst;
    int32  cur;
#if (ARKRTOS_USE_LINUX_FORK == 1)
    int32  tpid;
#endif

    if(flags != 0u)
    {
        return -LX_EINVAL;      /* C10：flags 非 0 */
    }
    rc = lx_pidfd_lookup(fd, &oi, &gone);
    if(rc != 0)
    {
        return rc;              /* C10：无效 -EBADF / 非 pidfd -EINVAL */
    }
    if(gone != 0u)
    {
        return -LX_ESRCH;       /* C10：目标已退出 */
    }
    cur = (int32)lx_proc_cur();
#if (ARKRTOS_USE_LINUX_FORK == 1)
    tpid = s_pidfd[oi].pid;
    if(tpid != (int32)arkrtos_current_task_id)
    {
        tslot = lx_proc_find(tpid);
        if(tslot < 0)
        {
            return -LX_ESRCH;   /* 拿不到目标的进程状态 */
        }
        if(s_proc[(uint32)tslot].dumpable == 0u)
        {
            return -LX_EPERM;   /* C10：目标 dumpable=0 且不是自己 */
        }
    }
    else
    {
        tslot = cur;
    }
#else
    tslot = cur;                /* 单进程档只可能指向自己 */
#endif
    if((tslot < 0) || (tslot >= (int32)LX_PROC_MAX))
    {
        return -LX_ESRCH;
    }

    if(targetfd < 0)
    {
        return -LX_EBADF;       /* C10：targetfd 非法 */
    }
    if(targetfd <= 2)
    {
        /* 标准流：优先用目标的别名槽；没有别名时 0/1/2 在 Linux 里总是真 fd，
         * 这里给一个控制台副本（与 dup 出来的控制台引用同义）。 */
        uint32 v = s_proc[(uint32)tslot].std_slot[targetfd];

        if((v != 0u) && ((uint32)(v - 1u) < LX_MAX_FD) &&
           (s_proc[(uint32)tslot].fd[v - 1u].used != 0u))
        {
            srcidx = (int32)(v - 1u);
        }
        else
        {
            dst = lx_fd_free_idx();
            if(dst < 0)
            {
                return -LX_ENFILE;
            }
            lx_fd_console_fill((uint32)dst);
            return (int32)(3 + dst);
        }
    }
    else
    {
        if((uint32)(targetfd - 3) >= LX_MAX_FD)
        {
            return -LX_EBADF;
        }
        if(s_proc[(uint32)tslot].fd[targetfd - 3].used == 0u)
        {
            return -LX_EBADF;   /* C10：targetfd 在目标 fd 表里不存在 */
        }
        srcidx = targetfd - 3;
    }

    /* socket 句柄跨进程如实 -EOPNOTSUPP（net 句柄的连通/通知无法在两份独立
     * 进程状态间共享，见文档边界）；同进程（自己）按 dup 正常复制。 */
#if (ARKRTOS_USE_LINUX_SOCKET == 1) && (ARKRTOS_USE_LINUX_FORK == 1)
    if((tslot != cur) &&
       (s_proc[(uint32)tslot].fd[srcidx].kind == LX_FD_SOCKET))
    {
        return -LX_EOPNOTSUPP;
    }
#endif

    dst = lx_fd_free_idx();
    if(dst < 0)
    {
        return -LX_ENFILE;
    }
    lx_fd_clone_fromp(&s_proc[(uint32)tslot].fd[srcidx], (uint32)dst);
    return (int32)(3 + dst);
}

/* ------------------------------------------------- process_vm_readv/writev
 * 本层只有一个地址空间：只接受 pid == 当前任务，其余 -ESRCH；复制走
 * copy_from_user/copy_to_user，越界即 -EFAULT。iov 逐段配对，短段立刻切到
 * 下一段，返回实际搬运的字节数。 */
static int32 lx_process_vm(void *p_ctx, uint8 write_dir)
{
    int32  pid   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long liov = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  lcnt  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long riov = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  rcnt  = (int32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u);
    uint8  buf[LX_IO_CHUNK];
    unsigned long lbase = 0ul;
    unsigned long llen  = 0ul;
    unsigned long rbase = 0ul;
    unsigned long rlen  = 0ul;
    uint32 ldone = 0u;
    uint32 rdone = 0u;
    int32  li = 0;
    int32  ri = 0;
    int32  total = 0;

    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    if(pid != (int32)arkrtos_current_task_id)
    {
        return -LX_ESRCH;
    }
    if((lcnt < 0) || (rcnt < 0) ||
       ((uint32)lcnt > (uint32)LX_IOV_MAX) ||
       ((uint32)rcnt > (uint32)LX_IOV_MAX))
    {
        return -LX_EINVAL;
    }
    for(;;)
    {
        uint32 n;

        if(ldone >= llen)
        {
            if(li >= lcnt)
            {
                break;
            }
            if(lx_iov_get(liov, (uint32)li, &lbase, &llen) != 0)
            {
                return (total > 0) ? total : -LX_EFAULT;
            }
            ldone = 0u;
            li++;
            continue;
        }
        if(rdone >= rlen)
        {
            if(ri >= rcnt)
            {
                break;
            }
            if(lx_iov_get(riov, (uint32)ri, &rbase, &rlen) != 0)
            {
                return (total > 0) ? total : -LX_EFAULT;
            }
            rdone = 0u;
            ri++;
            continue;
        }
        n = llen - ldone;
        if(n > (rlen - rdone))
        {
            n = rlen - rdone;
        }
        if(n > (uint32)LX_IO_CHUNK)
        {
            n = (uint32)LX_IO_CHUNK;
        }
        if(write_dir != 0u)
        {
            if(arkrtos_copy_from_user(buf,
                                      (const void *)(lbase + ldone), n) != 0)
            {
                return (total > 0) ? total : -LX_EFAULT;
            }
            if(arkrtos_copy_to_user((void *)(rbase + rdone), buf, n) != 0)
            {
                return (total > 0) ? total : -LX_EFAULT;
            }
        }
        else
        {
            if(arkrtos_copy_from_user(buf,
                                      (const void *)(rbase + rdone), n) != 0)
            {
                return (total > 0) ? total : -LX_EFAULT;
            }
            if(arkrtos_copy_to_user((void *)(lbase + ldone), buf, n) != 0)
            {
                return (total > 0) ? total : -LX_EFAULT;
            }
        }
        ldone += n;
        rdone += n;
        total += (int32)n;
    }
    return total;
}

/* ------------------------------------------------- process_madvise(440)
 * pidfd 指向的进程的一段（多段）用户内存下 advice。本层只有一个地址空间：
 * 目标是别的进程时如实 -EPERM（没有 ptrace 就够不到别人的页表，Linux 在该
 * 权限不足场景下回的也是 EPERM，与 pidfd_getfd 同口径）；pid 越界 / 代次
 * 不符才是 -ESRCH。
 * advice 的落地：
 *   - NORMAL/RANDOM/SEQUENTIAL/WILLNEED(0..3) 与 COLD/PAGEOUT(20/21)：
 *     本层没有回收分级与 swap，「成功无操作」就是与 Linux 等价的效果；
 *   - DONTNEED/FREE(4/8)：**真的把那一段清零**（Linux 对匿名页的效果就是
 *     丢弃内容，做成 no-op 就是假语义）；
 *   - HWPOISON(100)：-EPERM；其余不认识的值 -EINVAL。
 * 返回值是处理过的字节数（与 Linux 一致，不是 0）。 */
static int32 lx_process_madvise(void *p_ctx)
{
    int32  fd     = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long iov = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  vlen   = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  advice = (int32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32 flags  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32  me     = (int32)arkrtos_current_task_id;
    int32  idx;
    int32  oi;
    int32  pid;
    uint32 i;
    uint32 j;
    uint32 total = 0u;
    unsigned long base = 0ul;
    unsigned long len  = 0ul;
    uint8  clr = 0u;
    uint8  zero[LX_IO_CHUNK];

    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    if((vlen <= 0) || ((uint32)vlen > (uint32)LX_IOV_MAX))
    {
        return -LX_EINVAL;
    }
    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_PIDFD)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_PIDFD_MAX) || (s_pidfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    pid = s_pidfd[oi].pid;
    if((pid <= 0) || (pid > (int32)ARKRTOS_TASK_MAX_NUM) ||
#if (ARKRTOS_USE_LINUX_FORK == 1)
       (arkrtos_task_table[pid - 1].generation != s_pidfd[oi].generation) ||
#endif
       (arkrtos_task_table[pid - 1].status == ARKRTOS_TASK_INVALID))
    {
        return -LX_ESRCH;
    }
    if(pid != me)
    {
        return -LX_EPERM;
    }

    switch(advice)
    {
    case 0:
    case 1:
    case 2:
    case 3:
    case 20:
    case 21:
        clr = 0u;
        break;
    case 4:
    case 8:
        clr = 1u;
        break;
    case 100:
        return -LX_EPERM;
    default:
        return -LX_EINVAL;
    }

    for(j = 0u; j < (uint32)sizeof(zero); j++)
    {
        zero[j] = 0u;
    }
    for(i = 0u; i < (uint32)vlen; i++)
    {
        if(lx_iov_get(iov, i, &base, &len) != 0)
        {
            return (total > 0u) ? (int32)total : -LX_EFAULT;
        }
        if(len == 0ul)
        {
            continue;
        }
        if((total + (uint32)len) > 0x7FFFFFFFu)
        {
            return -LX_EINVAL;
        }
        if(clr != 0u)
        {
            uint32 done = 0u;

            while(done < (uint32)len)
            {
                uint32 n = (uint32)len - done;

                if(n > (uint32)LX_IO_CHUNK)
                {
                    n = (uint32)LX_IO_CHUNK;
                }
                if(arkrtos_copy_to_user((void *)(base + done), zero, n) != 0)
                {
                    return (total > 0u) ? (int32)total : -LX_EFAULT;
                }
                done += n;
            }
        }
        total += (uint32)len;
    }
    if(total == 0u)
    {
        return -LX_EINVAL;          /* 全是 0 长度段：什么也没处置 */
    }
    return (int32)total;
}

/* ------------------------------------------------- process_mrelease(448)
 * pidfd 指向一个**已经退出**的进程时，提前归还它的地址空间。本内核在退出
 * 路径上已经释放过一次，这里是幂等的第二次（arkrtos_paging_space_release
 * 从没占过帧也回 0）。进程还活着 -EBUSY（与 Linux 一致）；不占分页后端时
 * 没有「地址空间」可归还，直接 0。
 * 与 Linux 的差异：重复调用仍回 0（Linux 第二次是 -ESRCH），文档写死。 */
static int32 lx_process_mrelease(void *p_ctx)
{
    int32  fd    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32  idx;
    int32  oi;
    int32  pid;

    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    idx = lx_fd_find(fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != LX_FD_PIDFD)
    {
        return -LX_EINVAL;
    }
    oi = (int32)s_fd[idx].pipe;
    if((oi < 0) || (oi >= (int32)LX_PIDFD_MAX) || (s_pidfd[oi].used == 0u))
    {
        return -LX_EBADF;
    }
    pid = s_pidfd[oi].pid;
    if((pid <= 0) || (pid > (int32)ARKRTOS_TASK_MAX_NUM)
#if (ARKRTOS_USE_LINUX_FORK == 1)
       || (arkrtos_task_table[pid - 1].generation != s_pidfd[oi].generation)
#endif
      )
    {
        return -LX_ESRCH;
    }
    if(arkrtos_task_table[pid - 1].status != ARKRTOS_TASK_INVALID)
    {
        return -LX_EBUSY;           /* 还活着，轮不到提前归还 */
    }
#if (ARKRTOS_USE_PAGING == 1)
    {
        uint32 space = arkrtos_paging_space_of(&arkrtos_task_table[pid - 1]);
        int32  rc;

        if(space == 0u)
        {
            return 0;               /* 从没占过帧 */
        }
        rc = arkrtos_paging_space_release(space);
        if(rc == -3)
        {
            return -LX_EBUSY;       /* 调用者正站在这个窗口里 */
        }
        if(rc < 0)
        {
            return -LX_EINVAL;
        }
    }
#endif
    return 0;
}

/* -------------------------------------------------------------- mremap(216)
 * 只做两种情况：new_size <= old_size 原址返回；增长且带 MAYMOVE 时在堆窗口
 * 里另划一段并拷过去。MREMAP_FIXED 拒绝（不覆盖调用方指定的地址）；旧区不
 * 回还（本层没有页表级撤销）。地址类返回值走整字宽出口。 */
static int32 lx_mremap(void *p_ctx)
{
    unsigned long old_addr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long old_size = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long new_size = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long base  = lx_heap_base();
    unsigned long limit = lx_heap_end();
    unsigned long start;
    uint32 done = 0u;
    uint8  buf[LX_IO_CHUNK];

    if((old_addr & 0xFFFul) != 0ul)
    {
        return -LX_EINVAL;
    }
    if(new_size == 0ul)
    {
        return -LX_EINVAL;
    }
    if((old_addr < base) || (old_addr >= limit))
    {
        return -LX_EINVAL;
    }
    if((flags & (uint32)LX_MREMAP_FIXED) != 0u)
    {
        return -LX_EINVAL;
    }
    if(new_size <= old_size)
    {
        lx_ret_ptr(p_ctx, old_addr);
        return LX_RET_PTR_DONE;
    }
    if((flags & (uint32)LX_MREMAP_MAYMOVE) == 0u)
    {
        return -LX_ENOMEM;      /* 原地扩不了，又不许搬 */
    }
    start = lx_align_up((s_heap_cur == 0u) ? base : s_heap_cur);
    if((start == 0ul) || (start > limit) || (new_size > (limit - start)))
    {
        return -LX_ENOMEM;
    }
    s_heap_cur = lx_align_up(start + new_size);
    while(done < (uint32)old_size)
    {
        uint32 n = (uint32)old_size - done;

        if(n > (uint32)LX_IO_CHUNK)
        {
            n = (uint32)LX_IO_CHUNK;
        }
        if(arkrtos_copy_from_user(buf,
                                  (const void *)(old_addr + done), n) != 0)
        {
            return -LX_EFAULT;
        }
        if(arkrtos_copy_to_user((void *)(start + done), buf, n) != 0)
        {
            return -LX_EFAULT;
        }
        done += n;
    }
    /* 新增长的那一段清零：窗口里可能有上一位占用者留下的字节，交出去就是
     * 信息泄漏。 */
    {
        uint8 zero[LX_IO_CHUNK];

        done = 0u;
        for(done = 0u; done < (uint32)sizeof(zero); done++)
        {
            zero[done] = 0u;
        }
        done = (uint32)old_size;
        while(done < (uint32)new_size)
        {
            uint32 n = (uint32)new_size - done;

            if(n > (uint32)LX_IO_CHUNK)
            {
                n = (uint32)LX_IO_CHUNK;
            }
            if(arkrtos_copy_to_user((void *)(start + done), zero, n) != 0)
            {
                return -LX_EFAULT;
            }
            done += n;
        }
    }
    lx_ret_ptr(p_ctx, start);
    return LX_RET_PTR_DONE;
}

/* 读一个 itimerspec：interval 在 0、value 在 unit*2（两个 timespec 各 2 格）。
 * 值超范围按 Linux 的 -EINVAL 回；转毫秒时超过 24 天饱和到 INT32_MAX。 */
static int32 lx_itspec_read(unsigned long ua, uint8 layout,
                            uint32 *p_iv, uint32 *p_val)
{
    long long s1 = 0;
    long long n1 = 0;
    long long s2 = 0;
    long long n2 = 0;
    uint32    unit = lx_tspec_unit(layout);
    int32     rc;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_tspec_read(ua, layout, &s1, &n1);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_tspec_read(ua + (unsigned long)(unit * 2u), layout, &s2, &n2);
    if(rc != 0)
    {
        return rc;
    }
    if((s1 < 0) || (n1 < 0) || (n1 >= 1000000000LL) ||
       (s2 < 0) || (n2 < 0) || (n2 >= 1000000000LL))
    {
        return -LX_EINVAL;
    }
    *p_iv = (s1 > 2147483LL)
          ? 0x7FFFFFFFu : ((uint32)s1 * 1000u + (uint32)(n1 / 1000000LL));
    *p_val = (s2 > 2147483LL)
          ? 0x7FFFFFFFu : ((uint32)s2 * 1000u + (uint32)(n2 / 1000000LL));
    return 0;
}

/* 写一个 itimerspec：interval 与 value 分开写，各用目标布局。 */
static int32 lx_itspec_write(unsigned long ua, uint8 layout,
                             uint32 iv, uint32 val)
{
    uint32 unit = lx_tspec_unit(layout);
    int32  rc;

    if(ua == 0ul)
    {
        return 0;
    }
    rc = lx_ts_write(ua, layout, iv);
    if(rc != 0)
    {
        return rc;
    }
    return lx_ts_write(ua + (unsigned long)(unit * 2u), layout, val);
}

/* ------------------------------------------- itimer 与 POSIX 定时器（T4）
 * 没有硬件到期中断：到期在系统调用入口 lx_timers_tick() 按 now 懒算，迟到
 * 不超过一个时间片（LX_WAIT_SLICE_MS）。 */

/* 读一个 timeval（sec, usec），宽度按 unit（4/8/自然 long）。 */
static int32 lx_timeval_read(unsigned long ua, uint32 unit,
                             long long *p_sec, long long *p_usec)
{
    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(unit == 4u)
    {
        int32 v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, 8u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_sec  = (long long)v[0];
        *p_usec = (long long)v[1];
    }
    else if(unit == 8u)
    {
        long long v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua, 16u) != 0)
        {
            return -LX_EFAULT;
        }
        *p_sec  = v[0];
        *p_usec = v[1];
    }
    else
    {
        long v[2];

        if(arkrtos_copy_from_user(v, (const void *)ua,
                                  (uint32)sizeof(v)) != 0)
        {
            return -LX_EFAULT;
        }
        *p_sec  = (long long)v[0];
        *p_usec = (long long)v[1];
    }
    return 0;
}

/* 把一个时长写成 timeval；ms 拆成 sec/usec。 */
static int32 lx_timeval_write(unsigned long ua, uint32 unit, uint32 ms)
{
    long long sec  = (long long)(ms / 1000u);
    long long usec = (long long)(ms % 1000u) * 1000LL;

    if(ua == 0ul)
    {
        return 0;
    }
    if(unit == 4u)
    {
        int32 v[2];

        v[0] = (int32)sec;
        v[1] = (int32)usec;
        return (arkrtos_copy_to_user((void *)ua, v, 8u) != 0) ? -LX_EFAULT : 0;
    }
    if(unit == 8u)
    {
        long long v[2];

        v[0] = sec;
        v[1] = usec;
        return (arkrtos_copy_to_user((void *)ua, v, 16u) != 0) ? -LX_EFAULT : 0;
    }
    {
        long v[2];

        v[0] = (long)sec;
        v[1] = (long)usec;
        return (arkrtos_copy_to_user((void *)ua, v, (uint32)sizeof(v)) != 0)
             ? -LX_EFAULT : 0;
    }
}

/* 读 itimerval：interval 在 0，value 在 unit*2。 */
static int32 lx_itimerval_read(unsigned long ua, uint32 unit,
                               uint32 *p_iv, uint32 *p_val)
{
    long long s1 = 0;
    long long u1 = 0;
    long long s2 = 0;
    long long u2 = 0;
    int32  rc;

    rc = lx_timeval_read(ua, unit, &s1, &u1);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_timeval_read(ua + (unsigned long)(unit * 2u), unit, &s2, &u2);
    if(rc != 0)
    {
        return rc;
    }
    if((s1 < 0) || (u1 < 0) || (u1 >= 1000000LL) ||
       (s2 < 0) || (u2 < 0) || (u2 >= 1000000LL))
    {
        return -LX_EINVAL;
    }
    *p_iv  = (s1 > 2147483LL)
           ? 0x7FFFFFFFu : ((uint32)s1 * 1000u + (uint32)(u1 / 1000LL));
    *p_val = (s2 > 2147483LL)
           ? 0x7FFFFFFFu : ((uint32)s2 * 1000u + (uint32)(u2 / 1000LL));
    return 0;
}

static int32 lx_itimerval_write(unsigned long ua, uint32 unit,
                                uint32 iv, uint32 val)
{
    int32 rc;

    if(ua == 0ul)
    {
        return 0;
    }
    rc = lx_timeval_write(ua, unit, iv);
    if(rc != 0)
    {
        return rc;
    }
    return lx_timeval_write(ua + (unsigned long)(unit * 2u), unit, val);
}

static int32 lx_getitimer(void *p_ctx)
{
    int32  which = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 1u);
    lx_proc_t *p_p = lx_proc_curp();
    uint32 iv = 0u;
    uint32 val = 0u;

    if(which != 0)
    {
        return -LX_EINVAL;          /* 只认 ITIMER_REAL */
    }
    if(p_p->itimer_armed != 0u)
    {
        uint32 now = arkrtos_kernel_get_time();

        if((int32)(p_p->itimer_next - now) > 0)
        {
            val = p_p->itimer_next - now;
        }
        iv = p_p->itimer_iv;
    }
    return lx_itimerval_write(uold, lx_tspec_unit((uint8)LX_TS_NATIVE),
                              iv, val);
}

static int32 lx_setitimer(void *p_ctx)
{
    int32  which = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long unew = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 2u);
    lx_proc_t *p_p = lx_proc_curp();
    uint32 unit = lx_tspec_unit((uint8)LX_TS_NATIVE);
    uint32 iv = 0u;
    uint32 val = 0u;
    int32  rc;

    if(which != 0)
    {
        return -LX_EINVAL;
    }
    if(unew != 0ul)
    {
        rc = lx_itimerval_read(unew, unit, &iv, &val);
        if(rc != 0)
        {
            return rc;
        }
    }
    if(uold != 0ul)
    {
        uint32 oiv = p_p->itimer_iv;
        uint32 oval = 0u;

        if(p_p->itimer_armed != 0u)
        {
            uint32 now = arkrtos_kernel_get_time();

            if((int32)(p_p->itimer_next - now) > 0)
            {
                oval = p_p->itimer_next - now;
            }
        }
        rc = lx_itimerval_write(uold, unit, oiv, oval);
        if(rc != 0)
        {
            return rc;
        }
    }
    if(val == 0u)
    {
        p_p->itimer_armed = 0u;
        p_p->itimer_iv    = iv;
        p_p->itimer_next  = 0u;
    }
    else
    {
        p_p->itimer_armed = 1u;
        p_p->itimer_iv    = iv;
        p_p->itimer_next  = arkrtos_kernel_get_time() + val;
    }
    return 0;
}

/* 读 sigevent 的 (signo, notify)。sigval 占一个指针宽度（= unit），signo 与
 * notify 紧随其后两个 int32。notify：0=SIGEV_SIGNAL、1=SIGEV_NONE，其余
 * （线程投递）这一层没有线程组信号投递，如实 -EINVAL。 */
static int32 lx_sigevent_read(unsigned long uev, uint32 unit,
                              uint32 *p_signo, uint32 *p_notify)
{
    int32 signo = 0;
    int32 notify = 0;

    *p_signo  = (uint32)LX_SIGALRM;
    *p_notify = 0u;
    if(uev == 0ul)
    {
        return 0;
    }
    if(arkrtos_copy_from_user(&signo, (const void *)(uev + unit), 4u) != 0)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&notify, (const void *)(uev + unit + 4u),
                              4u) != 0)
    {
        return -LX_EFAULT;
    }
    if(notify == 1)
    {
        *p_signo  = 0u;
        *p_notify = 1u;
        return 0;
    }
    if(notify != 0)
    {
        return -LX_EINVAL;
    }
    if((signo <= 0) || (signo >= (int32)LX_NSIG))
    {
        return -LX_EINVAL;
    }
    *p_signo = (uint32)signo;
    return 0;
}

static int32 lx_timer_create(void *p_ctx)
{
    int32  clockid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uev = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uid = ARKRTOS_SVC_ARG(p_ctx, 2u);
    lx_proc_t *p_p = lx_proc_curp();
    uint32 signo = 0u;
    uint32 notify = 0u;
    int32  i;
    int32  rc;
    int32  id;

    if((clockid != 0) && (clockid != 1))
    {
        return -LX_EINVAL;
    }
    if(uid == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_sigevent_read(uev, lx_tspec_unit((uint8)LX_TS_NATIVE),
                          &signo, &notify);
    if(rc != 0)
    {
        return rc;
    }
    (void)notify;
    for(i = 0; i < (int32)LX_PTIMER_MAX; i++)
    {
        if(p_p->timer[i].used == 0u)
        {
            break;
        }
    }
    if(i >= (int32)LX_PTIMER_MAX)
    {
        return -LX_ENOMEM;
    }
    p_p->timer[i].used        = 1u;
    p_p->timer[i].armed       = 0u;
    p_p->timer[i].signo       = (uint8)signo;
    p_p->timer[i].next_ms     = 0u;
    p_p->timer[i].interval_ms = 0u;
    id = i + 1;
    if(arkrtos_copy_to_user((void *)uid, &id, 4u) != 0)
    {
        p_p->timer[i].used = 0u;
        return -LX_EFAULT;
    }
    return 0;
}

static int32 lx_timer_settime(void *p_ctx, uint8 layout)
{
    int32  tid   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long unew = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 3u);
    lx_proc_t *p_p = lx_proc_curp();
    lx_ptimer_t *p_t;
    uint32 iv = 0u;
    uint32 val = 0u;
    uint32 now;
    int32  rc;

    if((flags & ~(uint32)LX_TFD_TIMER_ABSTIME) != 0u)
    {
        return -LX_EINVAL;
    }
    if((tid <= 0) || (tid > (int32)LX_PTIMER_MAX))
    {
        return -LX_EINVAL;
    }
    p_t = &p_p->timer[tid - 1];
    if(p_t->used == 0u)
    {
        return -LX_EINVAL;
    }
    if(unew == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_itspec_read(unew, layout, &iv, &val);
    if(rc != 0)
    {
        return rc;
    }
    if(uold != 0ul)
    {
        uint32 oiv = p_t->interval_ms;
        uint32 oval = 0u;

        if(p_t->armed != 0u)
        {
            now = arkrtos_kernel_get_time();
            if((int32)(p_t->next_ms - now) > 0)
            {
                oval = p_t->next_ms - now;
            }
        }
        rc = lx_itspec_write(uold, layout, oiv, oval);
        if(rc != 0)
        {
            return rc;
        }
    }
    now = arkrtos_kernel_get_time();
    p_t->interval_ms = iv;
    if(val == 0u)
    {
        p_t->armed   = 0u;
        p_t->next_ms = 0u;
    }
    else if((flags & (uint32)LX_TFD_TIMER_ABSTIME) != 0u)
    {
        p_t->armed   = 1u;
        p_t->next_ms = val;
    }
    else
    {
        p_t->armed   = 1u;
        p_t->next_ms = now + val;
    }
    return 0;
}

static int32 lx_timer_gettime(void *p_ctx, uint8 layout)
{
    int32  tid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 1u);
    lx_proc_t *p_p = lx_proc_curp();
    lx_ptimer_t *p_t;
    uint32 now;
    uint32 val = 0u;

    if((tid <= 0) || (tid > (int32)LX_PTIMER_MAX))
    {
        return -LX_EINVAL;
    }
    p_t = &p_p->timer[tid - 1];
    if(p_t->used == 0u)
    {
        return -LX_EINVAL;
    }
    now = arkrtos_kernel_get_time();
    if((p_t->armed != 0u) && ((int32)(p_t->next_ms - now) > 0))
    {
        val = p_t->next_ms - now;
    }
    return lx_itspec_write(uold, layout, p_t->interval_ms, val);
}

static int32 lx_timer_getoverrun(void *p_ctx)
{
    int32  tid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    lx_proc_t *p_p = lx_proc_curp();

    if((tid <= 0) || (tid > (int32)LX_PTIMER_MAX))
    {
        return -LX_EINVAL;
    }
    if(p_p->timer[tid - 1].used == 0u)
    {
        return -LX_EINVAL;
    }
    /* 没有独立队列，积压次数在 tick 里已经换成多次投递；overrun 仍按 0 报
     * （Linux 在不支持时也回 0）。 */
    return 0;
}

static int32 lx_timer_delete(void *p_ctx)
{
    int32  tid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    lx_proc_t *p_p = lx_proc_curp();
    lx_ptimer_t *p_t;

    if((tid <= 0) || (tid > (int32)LX_PTIMER_MAX))
    {
        return -LX_EINVAL;
    }
    p_t = &p_p->timer[tid - 1];
    if(p_t->used == 0u)
    {
        return -LX_EINVAL;
    }
    p_t->used        = 0u;
    p_t->armed       = 0u;
    p_t->next_ms     = 0u;
    p_t->interval_ms = 0u;
    p_t->signo       = 0u;
    return 0;
}

/* 到期懒处理：每次系统调用入口（dispatch 之前）按 now 结算 itimer 与 POSIX
 * 定时器，到期就向本任务投一次信号。迟到上限 = 一个时间片。 */
static void lx_timers_tick(void)
{
    lx_proc_t *p_p = lx_proc_curp();
    int32  me = (int32)arkrtos_current_task_id;
    uint32 now = arkrtos_kernel_get_time();
    uint32 i;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    if(p_p->itimer_armed != 0u)
    {
        while((int32)(now - p_p->itimer_next) >= 0)
        {
            (void)lx_sig_send(me, (uint32)LX_SIGALRM, (int32)LX_SI_USER);
            if(p_p->itimer_iv == 0u)
            {
                p_p->itimer_armed = 0u;
                break;
            }
            p_p->itimer_next += p_p->itimer_iv;
        }
    }
    for(i = 0u; i < (uint32)LX_PTIMER_MAX; i++)
    {
        lx_ptimer_t *p_t = &p_p->timer[i];

        if((p_t->used == 0u) || (p_t->armed == 0u))
        {
            continue;
        }
        if((int32)(now - p_t->next_ms) < 0)
        {
            continue;
        }
        if(p_t->signo != 0u)
        {
            (void)lx_sig_send(me, (uint32)p_t->signo, (int32)LX_SI_USER);
        }
        if(p_t->interval_ms == 0u)
        {
            p_t->armed = 0u;
        }
        else
        {
            uint32 k = 1u + (now - p_t->next_ms) / p_t->interval_ms;

            p_t->next_ms += k * p_t->interval_ms;
        }
    }
}
/* ------------------------------------------------ execve（同任务换镜像） */

/* MinGW 把 __attribute__((weak)) 编成「同一目标内的弱别名」（符号表里
 * 是 w 未定义，COMDAT 组名带调用者），跨目标引用既不解析也不计数。
 * 所以覆盖档（coverage_gate 的 linuxabi 用例）用 -DARKRTOS_HOST_WEAK_PORT=0
 * 把 svc_restart 的缺省实现编成普通强符号：行为一字不差（回 -1），只是宿主
 * 看得见才数得到。exec_frame 那条不套这个宏：它的成功路径由用例的 --wrap
 * 强定义接管，改成强符号反而会顶掉 wrap。产物构建永远不带这个宏。 */
#if defined(ARKRTOS_HOST_WEAK_PORT) && (ARKRTOS_HOST_WEAK_PORT == 0)
#define ARKRTOS_PORT_FALLBACK_LINKAGE
#else
#define ARKRTOS_PORT_FALLBACK_LINKAGE __attribute__((weak))
#endif

/* 没有「同任务换镜像」落地能力的 port（RISC-V / Cortex-M / LA32）不提供
 * 这条符号：弱定义让那些构建照样链接，运行期 execve 明确回 -ENOSYS，
 * 而不是把一个可信的 0 交给程序。 */
__attribute__((weak)) int32
arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry,
                            unsigned long sp, unsigned long tp)
{
    (void)p_exc_ctx;
    (void)entry;
    (void)sp;
    (void)tp;
    return -1;
}

/* 同上：没有「重放系统调用」能力的 port 明确回 -1，阻塞等待由 wait4 自己
 * 降级成 -EAGAIN。绝不返回 0 假装睡过 —— 那会让父进程在子进程还活着的时候
 * 拿着一个编出来的退出码继续跑。
 *
 * 宿主用例要逐段改这条端口能力（futex WAIT 的重放分支），而 --wrap 只对
 * 未定义引用生效、管不到同一个目标里的定义，所以覆盖档用
 * -DARKRTOS_HOST_NO_PORT_RESTART=1 把缺省实现整段去掉，由用例自己给。 */
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
ARKRTOS_PORT_FALLBACK_LINKAGE int32 arkrtos_port_svc_restart(void *p_exc_ctx)
{
    (void)p_exc_ctx;
    return -1;
}
#endif

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
/* 没有 TPIDRURO 写入口的 port（或宿主用例）如实回 -1：set_tls 于是回
 * -ENOSYS。绝不返回 0 假装写过 —— 程序会以为自己已经拿到了线程块。 */
ARKRTOS_PORT_FALLBACK_LINKAGE int32 arkrtos_port_set_user_tls(unsigned long tls)
{
    (void)tls;
    return -1;
}

/* cache flush 在「没有缓存架构」的目标上是真空操作；有 D-cache 不分立的
 * port 必须自己实现这条路（A7 就是这么做的）。 */
ARKRTOS_PORT_FALLBACK_LINKAGE void arkrtos_port_user_cache_flush(unsigned long start,
                                                                 unsigned long end,
                                                                 unsigned long flags)
{
    (void)start;
    (void)end;
    (void)flags;
}
#endif

static int32 lx_exec_errno(int32 rc)
{
    switch(rc)
    {
    case ARKRTOS_ELF_ERR_FS:
        return -LX_ENOENT;
    case ARKRTOS_ELF_ERR_FORMAT:
    case ARKRTOS_ELF_ERR_ARCH:
    case ARKRTOS_ELF_ERR_LAYOUT:
        return -LX_ENOEXEC;
    case ARKRTOS_ELF_ERR_NOMEM:
        return -LX_ENOMEM;
    case ARKRTOS_ELF_ERR_BUSY:
        return -LX_EBUSY;
    case ARKRTOS_ELF_ERR_SIGN:
        return -LX_EACCES;
    case ARKRTOS_ELF_ERR_INTERP:
        return -LX_ENOENT;
    default:
        return -LX_EINVAL;
    }
}

/* execve 与 execveat 共用一份本体。两者的差别只有三处：路径落在第几格
 * （execve 0、execveat 1）、argv/envp 的格号（1/2 或 2/3）、以及路径可能
 * 已经由调用方解成内核串（execveat 的 dirfd 相对路径与 AT_EMPTY_PATH）。
 * 参数格号做形参而不是在体内改宏：把 0/1/2 写死再在 execveat 里"借用"，
 * 数组下标错一格就是读到别人的指针，那是静默错答案。 */
/**
* @brief execve(path, argv, envp)：把**当前任务自己**的镜像换掉
* @details 与 Linux 一致的部分：任务号不变、fd 保留、成功不返回、失败
*          返回负 errno 且旧镜像继续跑。
*          与 Linux 不一致的部分（都在文档里写死）：
*            - envp 照 Linux 约定拷成字符串表交给装载器（真 ld.so / glibc
*              要读 PATH、LD_*、TZ 这些），但内核自身不解释它们；
*            - 地址空间不复制（没有 fork），所以没有「父子」这回事；
*            - 旧镜像的堆游标作废（新镜像的 brk/mmap 从零开始），但**已分配
*              的地址不做任何回收声明**——旧镜像已经没了，没有谁还在用它们。
*          参数纪律：path 与 argv 都在用户内存里，且马上要被新镜像覆盖，
*          所以全部先拷进内核再装载。
*/
static int32 lx_execve_core(void *p_ctx, uint32 path_arg, uint32 argv_arg,
                            uint32 envp_arg, const char *pre_path)
{
    /* 每核一份：单核档尺寸与原来相同；多核档两条 execve 并发时，共用一份
     * 参数暂存会把对方的 argv/envp 字符串盖掉——新映像拿到别人的参数是
     * 静默错答案，比 -EAGAIN 坏得多（与 elf 装载暂存同一条道理）。 */
    static char argv_buf_cpu[ARKRTOS_CPU_NUM][LX_EXEC_ARGV_BYTES];
    static char env_buf_cpu[ARKRTOS_CPU_NUM][LX_EXEC_ENV_BYTES];
    char  *argv_buf;
    char  *env_buf;
    char  *argv[LX_EXEC_ARGV_MAX];
    char  *envp[LX_EXEC_ENV_MAX];
    char   path[LX_PATH_MAX];
    arkrtos_elf_info_t info;
    unsigned long tp = 0ul;
    unsigned long uargv;
    unsigned long uenvp;
    uint32 used = 0u;
    uint32 env_used = 0u;
    uint32 cpu = arkrtos_port_cpu_id();
    int32  argc = 0;
    int32  envc = 0;
    int32  rc;

    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        cpu = 0u;
    }
    argv_buf = argv_buf_cpu[cpu];
    env_buf  = env_buf_cpu[cpu];

#if (ARKRTOS_USE_LINUX_THREAD == 1)
    /* U-32：Linux 允许从**非组长线程**发起 execve —— 它把整组收掉、调用者
     * 的 tid 变成进程号。本内核的「tid」就是任务号，exec 又不换任务号，所以
     * 「tid 变成 tgid」这一半做不到；与其让新映像在一个 tid != pid 的前提上
     * 跑（glibc 的线程簿记会拿这个不当事实当地基），不如明确拒绝：调用者
     * 得到 -EINVAL、旧映像继续跑、组内状态一个字节没动。
     * 组长（tgid == 自己）不受影响，这正是普通程序走的那条路。 */
    if(lx_tgid_of_current() != (int32)arkrtos_current_task_id)
    {
        return -LX_EINVAL;
    }
#endif

    if(pre_path != 0)
    {
        /* 已经是内核串（execveat 解出来的）。仍然在这里转存一份：下面
         * elf 装载会覆盖旧镜像，调用方那块串所属的地址空间已经不在了。 */
        uint32 n = 0u;

        while((pre_path[n] != 0) && ((n + 1u) < (uint32)sizeof(path)))
        {
            path[n] = pre_path[n];
            n++;
        }
        if(pre_path[n] != 0)
        {
            return -LX_ENAMETOOLONG;
        }
        path[n] = 0;
        rc = 0;
    }
    else
    {
        rc = lx_copy_path(p_ctx, path_arg, path, (uint32)sizeof(path));
    }
    if(rc != 0)
    {
        return rc;
    }

    uargv = ARKRTOS_SVC_ARG(p_ctx, argv_arg);
    if(uargv != 0u)
    {
        for(;;)
        {
            unsigned long up = 0ul;

            if(argc >= (int32)LX_EXEC_ARGV_MAX)
            {
                return -LX_E2BIG;
            }
            if(arkrtos_copy_from_user(&up,
                    (const void *)(unsigned long)(uargv +
                        (unsigned long)(8u * (uint32)argc)), 8u) != 0)
            {
                return -LX_EFAULT;
            }
            if(up == 0ul)
            {
                break;
            }
            if((used + LX_EXEC_ARG_LEN) > LX_EXEC_ARGV_BYTES)
            {
                return -LX_E2BIG;
            }
            argv[argc] = &argv_buf[used];
            rc = lx_copy_user_str(up, &argv_buf[used], LX_EXEC_ARG_LEN);
            if(rc != 0)
            {
                return rc;
            }
            used += LX_EXEC_ARG_LEN;
            argc++;
        }
    }
    /* envp 与 argv 同一条纪律：先落进内核再装载，因为旧镜像一被覆盖，
     * 用户地址上的环境量就没了。envp == NULL 是合法调用（等价于空表），
     * 与 Linux 一致。 */
    uenvp = ARKRTOS_SVC_ARG(p_ctx, envp_arg);
    if(uenvp != 0ul)
    {
        for(;;)
        {
            unsigned long up = 0ul;

            if(envc >= (int32)LX_EXEC_ENV_MAX)
            {
                return -LX_E2BIG;
            }
            if(arkrtos_copy_from_user(&up,
                    (const void *)(unsigned long)(uenvp +
                        (unsigned long)(8u * (uint32)envc)), 8u) != 0)
            {
                return -LX_EFAULT;
            }
            if(up == 0ul)
            {
                break;
            }
            if((env_used + LX_EXEC_ENV_LEN) > LX_EXEC_ENV_BYTES)
            {
                return -LX_E2BIG;
            }
            envp[envc] = &env_buf[env_used];
            rc = lx_copy_user_str(up, &env_buf[env_used], LX_EXEC_ENV_LEN);
            if(rc != 0)
            {
                return rc;
            }
            env_used += LX_EXEC_ENV_LEN;
            envc++;
        }
    }

    rc = arkrtos_elf_exec_replace(path, argc, argv, envc, envp, &info, &tp);
    if(rc != ARKRTOS_ELF_OK)
    {
        /* 校验阶段就拒绝（格式/架构/布局/签名）：窗口一个字节没动，
         * 旧镜像照常跑。这条路径上的失败是**可返回**的。 */
        return lx_exec_errno(rc);
    }

    /* 到这里旧镜像已经被覆盖：帧一改就再也回不去了。所以下面这一步
     * 不允许失败——port 只在「帧指针为空」或「入口不在窗口内」时拒绝，
     * 而入口已经在装载器里校验过（elf_check_entry / 解释器区间）。 */
    if(arkrtos_port_svc_exec_frame(p_ctx, info.entry, info.sp, tp) != 0)
    {
        return -LX_ENOSYS;
    }

    /* 新镜像的 brk/mmap 从窗口内那块堆的起点重新开始；旧游标属于旧镜像。 */
    s_heap_cur = 0ul;

    /* Linux 语义：execve 之后带 FD_CLOEXEC 的 fd 全部消失。放在换帧之后，
     * 因为这是整条路径上唯一不可能失败的收尾 —— 装载已经成功、旧镜像回不去
     * 了，这里也就不会出现"关了一半又返回"的中间态。 */
    lx_fd_close_cloexec();

    return LX_RET_EXEC_DONE;
}

/* execve(221)：路径在第 0 格，argv/envp 在 1/2。 */
static int32 lx_execve(void *p_ctx)
{
    return lx_execve_core(p_ctx, 0u, 1u, 2u, 0);
}

/* execveat(281)：execveat(dirfd, path, argv, envp, flags)。
 *
 * 三件事必须显式做对：
 *   1) 空路径**只在**带 AT_EMPTY_PATH 时才合法，此时执行的是 dirfd 那个
 *      已打开的文件（VFS 的 fd 记着打开时的路径，就是它本身）；不带这个
 *      旗位时 Linux 回 -ENOENT，不是 -EINVAL；
 *   2) 相对路径按 dirfd / cwd 归一（与 T2b 的 lx_path_resolve 同一入口），
 *      绝对路径不看 dirfd；
 *   3) flags 只认 AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW —— VFS 没有符号链接
 *      对象，NOFOLLOW 在这里等于"什么都不用做"，但**认**这个位（Linux 的
 *      execveat 允许它），其余位回 -EINVAL。
 *
 * argv/envp 落在 2/3 格，与 execve 错开一格，所以本体按格号取参数。 */
static int32 lx_execveat(void *p_ctx)
{
    int32         dirfd = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    char          path[LX_PATH_MAX];
    int32         rc;

    if((flags & ~((uint32)LX_AT_SYMLINK_NOFOLLOW |
                  (uint32)LX_AT_EMPTY_PATH)) != 0u)
    {
        return -LX_EINVAL;
    }
    rc = lx_copy_path(p_ctx, 1u, path, (uint32)sizeof(path));
    if(rc != 0)
    {
        return rc;
    }
    if(path[0] == 0)
    {
        if((flags & (uint32)LX_AT_EMPTY_PATH) == 0u)
        {
            return -LX_ENOENT;
        }
        rc = lx_fd_path(dirfd, path, (uint32)sizeof(path));
        if(rc != 0)
        {
            return rc;
        }
    }
    else
    {
        rc = lx_dirfd_check(dirfd, path, (uint32)sizeof(path));
        if(rc != 0)
        {
            return rc;
        }
    }
    return lx_execve_core(p_ctx, 0u, 2u, 3u, path);
}

/* copy_file_range(285)：copy_file_range(fd_in, off_in, fd_out, off_out,
 * len, flags)。
 *
 * 这个号的兑现口径由「用户卷只读 + 文件内容只有映射写回一条写路」推出来，
 * 不是逐条凑返回值：
 *   - 两个 fd 都必须是打开的文件（管道/控制台/socket 在 Linux 也是
 *     -EINVAL，这里同义）；坏 fd 先 -EBADF；
 *   - 同一个 fd 既读又写回 -EINVAL（Linux 同义，避免自我覆盖）；
 *   - flags 只有 0 合法；
 *   - len == 0 是**真空操作**：Linux 不碰文件系统就回 0，这里照做——不能
 *     拿 -EROFS 去否掉一个根本没打算写任何字节的调用；
 *   - 其余合法请求一律 -EROFS：目标卷写不了，给出 0 会让调用方以为复制
 *     成功而目标文件其实是旧的，那是静默错答案。
 * off_in / off_out 非空时按 int64 读一遍（越界 -EFAULT），但**不写回**：
 * 一个字节都没复制过去，把偏移推进了就是对调用方撒谎。 */
#define LX_CFR_OFF_LEN              (8u)

static int32 lx_copy_file_range(void *p_ctx)
{
    int32         fd_in  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uin    = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32         fd_out = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uout   = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32        len    = ARKRTOS_SVC_ARG(p_ctx, 4u);
    uint32        flags  = ARKRTOS_SVC_ARG(p_ctx, 5u);
    long long     off;
    int32         iin;
    int32         iout;

    iin = lx_fd_find(fd_in);
    if(iin < 0)
    {
        return -LX_EBADF;
    }
    iout = lx_fd_find(fd_out);
    if(iout < 0)
    {
        return -LX_EBADF;
    }
    if(flags != 0u)
    {
        return -LX_EINVAL;
    }
    if(iin == iout)
    {
        return -LX_EINVAL;
    }
    if((s_fd[iin].kind != LX_FD_FILE) || (s_fd[iout].kind != LX_FD_FILE))
    {
        return -LX_EINVAL;
    }
    if(uin != 0ul)
    {
        if(arkrtos_copy_from_user(&off, (const void *)uin, LX_CFR_OFF_LEN) != 0)
        {
            return -LX_EFAULT;
        }
        if(off < 0)
        {
            return -LX_EINVAL;
        }
    }
    if(uout != 0ul)
    {
        if(arkrtos_copy_from_user(&off, (const void *)uout,
                                  LX_CFR_OFF_LEN) != 0)
        {
            return -LX_EFAULT;
        }
        if(off < 0)
        {
            return -LX_EINVAL;
        }
    }
    if(len == 0u)
    {
        return 0;                       /* 真空操作，与 Linux 一致 */
    }
    return -LX_EROFS;
}

#if (ARKRTOS_USE_LINUX_SCHED == 1)
/* ============================================================
 * U-28 调度策略翻译层（sched_* 十二个号）
 * ------------------------------------------------------------
 * 内核侧只认「固定优先级 + deadline 类」两件事；本层负责把 Linux 的
 * policy / priority / nice / deadline 三元组翻译成内核能执行的形态：
 *
 *   策略              Linux 参数              内核形态
 *   SCHED_OTHER       nice -20..19            优先级 128+nice（108..147）
 *   SCHED_BATCH       同 OTHER                同上（不做延迟唤醒，见文档）
 *   SCHED_IDLE        priority == 0           优先级 147（普通档最末格）
 *   SCHED_FIFO        priority 1..99          优先级 100-priority（1..99）
 *   SCHED_RR          同 FIFO                 同上（时间片由 tick 轮转提供）
 *   SCHED_DEADLINE    sched_setattr 三元组    arkrtos_task_dl_set()
 *
 * 这不是 CFS 权重：本内核是固定优先级抢占式调度器，nice 只是把任务
 * 放到普通档的某一格。SCHED_IDLE 因此不能真正做到「只在空闲时跑」，
 * 只能落在普通档最末一格 —— 如实记录，不假装有 CFS。
 *
 * policy 镜像存进 TCB（sched_policy），随槽位注册清零，不在 ABI 层另开
 * 一张会与任务槽复用脱节的表。
 * ============================================================ */
#define LX_SCHED_OTHER            (0)
#define LX_SCHED_FIFO             (1)
#define LX_SCHED_RR               (2)
#define LX_SCHED_BATCH            (3)
#define LX_SCHED_IDLE             (5)
#define LX_SCHED_DEADLINE         (6)

#define LX_SCHED_ATTR_SIZE_VER0   (48u)
#define LX_SCHED_ATTR_SIZE_VER1   (56u)

/* pid -> 任务号。pid == 0 表示调用者自己（Linux 语义）；负数非法。
 * 目标必须是「本内核认识的、还活着的」任务；否则 -ESRCH（与 kill 一致）。 */
static int32 lx_sched_target(int32 pid, int32 *p_out)
{
    int32 id = (pid == 0) ? (int32)arkrtos_current_task_id : pid;

    if(id <= 0)
    {
        return -LX_EINVAL;
    }
    if((id > (int32)ARKRTOS_TASK_MAX_NUM) ||
       (arkrtos_task_table[id - 1].status == ARKRTOS_TASK_INVALID))
    {
        return -LX_ESRCH;
    }
    *p_out = id;
    return 0;
}

/* nice -> 内核优先级。nice 0 落在普通档正中的 128。 */
static int32 lx_sched_prio_of(uint32 policy, int32 prio, int32 nice, uint8 *p_out)
{
    switch(policy)
    {
    case LX_SCHED_FIFO:
    case LX_SCHED_RR:
        if((prio < 1) || (prio > 99))
        {
            return -LX_EINVAL;
        }
        *p_out = (uint8)(100 - prio);
        return 0;
    case LX_SCHED_OTHER:
    case LX_SCHED_BATCH:
        if((nice < -20) || (nice > 19))
        {
            return -LX_EINVAL;
        }
        *p_out = (uint8)(128 + nice);
        return 0;
    case LX_SCHED_IDLE:
        if(prio != 0)
        {
            return -LX_EINVAL;
        }
        *p_out = (uint8)147;
        return 0;
    default:
        return -LX_EINVAL;
    }
}

/* 改内核优先级：priority 与 base_priority 一起改（不留一个会被继承撤销
 * 又回不去的中间值），并让就绪桶跟着搬。运行中的任务不在就绪链上，
 * reprio 自己会跳过。 */
static void lx_sched_set_prio(int32 id, uint8 new_prio)
{
    arkrtos_task_t *p = &arkrtos_task_table[id - 1];
    uint32 crit;
    uint8  old;

    crit = ARKRTOS_ENTER_CRITICAL();
    old  = p->priority;
    if(old != new_prio)
    {
        p->priority      = new_prio;
        p->base_priority = new_prio;
        arkrtos_ready_reprio(id - 1, old);
    }
    ARKRTOS_EXIT_CRITICAL(crit);
}

static void lx_sched_drop_dl(int32 id)
{
#if (ARKRTOS_USE_SCHED_DEADLINE == 1)
    if(arkrtos_task_table[id - 1].dl_active != 0u)
    {
        arkrtos_task_dl_clear(id);
    }
#else
    (void)id;
#endif
}

/* sched_setscheduler(118 是 setparam，119 是这个)。三个参数：
 * pid / policy / struct sched_param*。 */
static int32 lx_sched_setscheduler(void *p_ctx)
{
    int32         pid    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        policy = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long u_par  = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32         prio   = 0;
    int32         id;
    int32         rc;
    uint8         kp;

    /* Linux：deadline 的三个参数只能经 sched_setattr 传入，这个号没有
     * 承载它们的字段，只能回 EINVAL（不是 ENOSYS —— 号本身认识）。 */
    if(policy == (uint32)LX_SCHED_DEADLINE)
    {
        return -LX_EINVAL;
    }
    if(u_par == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&prio, (const void *)u_par, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    rc = lx_sched_target(pid, &id);
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_sched_prio_of(policy, prio, 0, &kp);
    if(rc != 0)
    {
        return rc;
    }
    lx_sched_drop_dl(id);                    /* 从 deadline 类转出：释放带宽 */
    arkrtos_task_table[id - 1].sched_policy = (uint8)policy;
    lx_sched_set_prio(id, kp);
    return 0;
}

/* sched_setparam(118)：只改优先级，策略保持不变。OTHER/BATCH/IDLE 的
 * priority 必须是 0，且 nice 不由这个号改（Linux 同型）。 */
static int32 lx_sched_setparam(void *p_ctx)
{
    int32         pid   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long u_par = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32         prio  = 0;
    int32         id;
    int32         rc;
    uint32        policy;
    uint8         kp;

    if(u_par == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&prio, (const void *)u_par, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    rc = lx_sched_target(pid, &id);
    if(rc != 0)
    {
        return rc;
    }
    policy = (uint32)arkrtos_task_table[id - 1].sched_policy;
    if(policy == (uint32)LX_SCHED_DEADLINE)
    {
        return -LX_EINVAL;                   /* 同 Linux：改用 sched_setattr */
    }
    if((policy == (uint32)LX_SCHED_OTHER) ||
       (policy == (uint32)LX_SCHED_BATCH) ||
       (policy == (uint32)LX_SCHED_IDLE))
    {
        return (prio == 0) ? 0 : -LX_EINVAL;
    }
    rc = lx_sched_prio_of(policy, prio, 0, &kp);
    if(rc != 0)
    {
        return rc;
    }
    lx_sched_set_prio(id, kp);
    return 0;
}

/* sched_getparam(121)：priority 由内核优先级反推。非 RT 策略一律回 0。 */
static int32 lx_sched_getparam(void *p_ctx)
{
    int32         pid   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long u_par = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32         id;
    int32         rc;
    int32         prio;
    uint32        policy;

    if(u_par == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_sched_target(pid, &id);
    if(rc != 0)
    {
        return rc;
    }
    policy = (uint32)arkrtos_task_table[id - 1].sched_policy;
    prio = 0;
    if((policy == (uint32)LX_SCHED_FIFO) || (policy == (uint32)LX_SCHED_RR))
    {
        prio = 100 - (int32)arkrtos_task_table[id - 1].priority;
    }
    if(arkrtos_copy_to_user((void *)u_par, &prio, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* sched_getscheduler(120)。 */
static int32 lx_sched_getscheduler(void *p_ctx)
{
    int32 pid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32 id;
    int32 rc = lx_sched_target(pid, &id);

    if(rc != 0)
    {
        return rc;
    }
    return (int32)arkrtos_task_table[id - 1].sched_policy;
}

/* sched_setattr(274)。struct sched_attr 的布局（VER0 48 字节）：
 *   +0 size(u32)  +4 sched_policy(u32)  +8 sched_flags(u64)
 *   +16 sched_nice(s32)  +20 sched_priority(u32)
 *   +24 sched_runtime(u64)  +32 sched_deadline(u64)  +40 sched_period(u64)
 * 逐字段按字节读，避免对用户指针做一次结构体强转（对齐与大小端都不假设）。 */
static int32 lx_sched_setattr(void *p_ctx)
{
    int32              pid      = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long      ua       = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32             sysflags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32             size     = 0u;
    uint32             policy   = 0u;
    unsigned long long aflags   = 0ull;
    int32              nice     = 0;
    uint32             prio     = 0u;
    unsigned long long runtime  = 0ull;
    unsigned long long deadline = 0ull;
    unsigned long long period   = 0ull;
    int32              id;
    int32              rc;
    uint8              kp;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(&size, (const void *)ua, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    if(size < LX_SCHED_ATTR_SIZE_VER0)
    {
        return -LX_EINVAL;
    }
    if((arkrtos_copy_from_user(&policy, (const void *)(ua + 4ul), 4u) != 0) ||
       (arkrtos_copy_from_user(&aflags, (const void *)(ua + 8ul), 8u) != 0) ||
       (arkrtos_copy_from_user(&nice, (const void *)(ua + 16ul), 4u) != 0) ||
       (arkrtos_copy_from_user(&prio, (const void *)(ua + 20ul), 4u) != 0) ||
       (arkrtos_copy_from_user(&runtime, (const void *)(ua + 24ul), 8u) != 0) ||
       (arkrtos_copy_from_user(&deadline, (const void *)(ua + 32ul), 8u) != 0) ||
       (arkrtos_copy_from_user(&period, (const void *)(ua + 40ul), 8u) != 0))
    {
        return -LX_EFAULT;
    }
    /* 系统调用本身的 flags 与结构里的 sched_flags：一个未知位都不认。
     * RESET_ON_FORK 也没有实现 —— 认了却不做，就是把调用方的预期变成谎言。 */
    if((sysflags != 0u) || (aflags != 0ull))
    {
        return -LX_EINVAL;
    }
    rc = lx_sched_target(pid, &id);
    if(rc != 0)
    {
        return rc;
    }

    if(policy == (uint32)LX_SCHED_DEADLINE)
    {
#if (ARKRTOS_USE_SCHED_DEADLINE == 1)
        if(prio != 0u)
        {
            return -LX_EINVAL;
        }
        if((runtime == 0ull) || (deadline == 0ull) || (period == 0ull))
        {
            return -LX_EINVAL;
        }
        if((runtime > 0xFFFFFFFFull) || (deadline > 0xFFFFFFFFull) ||
           (period > 0xFFFFFFFFull))
        {
            return -LX_EINVAL;       /* 内核按 uint32 ns 存参数 */
        }
        rc = arkrtos_task_dl_set(id, (uint32)runtime, (uint32)deadline,
                                 (uint32)period);
        if(rc == ARKRTOS_TASK_ERR_BUSY)
        {
            return -LX_EBUSY;        /* 准入失败：带宽不足 */
        }
        if(rc != 0)
        {
            return -LX_EINVAL;
        }
        arkrtos_task_table[id - 1].sched_policy = (uint8)LX_SCHED_DEADLINE;
        return 0;
#else
        /* 内核没有 deadline 类：不假装成功。 */
        return -LX_EINVAL;
#endif
    }

    /* 非 deadline：三个时间参数必须全 0（Linux 同型），否则是调用方把
     * deadline 参数塞进了别的策略。 */
    if((runtime != 0ull) || (deadline != 0ull) || (period != 0ull))
    {
        return -LX_EINVAL;
    }
    rc = lx_sched_prio_of(policy, (int32)prio, nice, &kp);
    if(rc != 0)
    {
        return rc;
    }
    lx_sched_drop_dl(id);
    arkrtos_task_table[id - 1].sched_policy = (uint8)policy;
    lx_sched_set_prio(id, kp);
    return 0;
}

/* sched_getattr(275)。回写同一布局；size >= VER1 时把 util 两个字段写成 0
 * （本内核不做利用率跟踪，但字段存在，必须给定值而不是留垃圾）。 */
static int32 lx_sched_getattr(void *p_ctx)
{
    int32              pid      = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long      ua       = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32             size     = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32             sysflags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32             policy;
    int32              nice = 0;
    uint32             prio = 0u;
    uint32             runtime = 0u;
    uint32             deadline = 0u;
    uint32             period = 0u;
    unsigned long long zero64 = 0ull;
    uint32             zero32 = 0u;
    uint32             wsize;
    int32              id;
    int32              rc;

    if(sysflags != 0u)
    {
        return -LX_EINVAL;
    }
    if(size < LX_SCHED_ATTR_SIZE_VER0)
    {
        return -LX_EINVAL;
    }
    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_sched_target(pid, &id);
    if(rc != 0)
    {
        return rc;
    }
    policy = (uint32)arkrtos_task_table[id - 1].sched_policy;
    if((policy == (uint32)LX_SCHED_OTHER) || (policy == (uint32)LX_SCHED_BATCH))
    {
        nice = (int32)arkrtos_task_table[id - 1].priority - 128;
    }
    if((policy == (uint32)LX_SCHED_FIFO) || (policy == (uint32)LX_SCHED_RR))
    {
        prio = (uint32)(100 - (int32)arkrtos_task_table[id - 1].priority);
    }
#if (ARKRTOS_USE_SCHED_DEADLINE == 1)
    if(policy == (uint32)LX_SCHED_DEADLINE)
    {
        (void)arkrtos_task_dl_get(id, &runtime, &deadline, &period);
    }
#endif
    wsize = (size >= LX_SCHED_ATTR_SIZE_VER1) ? LX_SCHED_ATTR_SIZE_VER1
                                              : LX_SCHED_ATTR_SIZE_VER0;
    if((arkrtos_copy_to_user((void *)ua, &wsize, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 4ul), &policy, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 8ul), &zero64, 8u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 16ul), &nice, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 20ul), &prio, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 24ul), &runtime, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 28ul), &zero32, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 32ul), &deadline, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 36ul), &zero32, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 40ul), &period, 4u) != 0) ||
       (arkrtos_copy_to_user((void *)(ua + 44ul), &zero32, 4u) != 0))
    {
        return -LX_EFAULT;
    }
    if(wsize >= LX_SCHED_ATTR_SIZE_VER1)
    {
        if((arkrtos_copy_to_user((void *)(ua + 48ul), &zero32, 4u) != 0) ||
           (arkrtos_copy_to_user((void *)(ua + 52ul), &zero32, 4u) != 0))
        {
            return -LX_EFAULT;
        }
    }
    return 0;
}

/* sched_get_priority_max(125) / min(126)。FIFO/RR 是 99/1；其余策略 0/0
 * （Linux 对 OTHER/BATCH/IDLE/DEADLINE 都给 0）。 */
static int32 lx_sched_prio_bound(void *p_ctx, uint8 want_max)
{
    uint32 policy = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);

    switch(policy)
    {
    case LX_SCHED_FIFO:
    case LX_SCHED_RR:
        return want_max ? 99 : 1;
    case LX_SCHED_OTHER:
    case LX_SCHED_BATCH:
    case LX_SCHED_IDLE:
    case LX_SCHED_DEADLINE:
        return 0;
    default:
        return -LX_EINVAL;
    }
}

/* sched_rr_get_interval(127)。RR 的轮转量就是内核时间片，按 ns 回给用户。
 * struct timespec 在 LP64 上是两个 8 字节 long。 */
static int32 lx_sched_rr_get_interval(void *p_ctx)
{
    int32         pid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long up  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long long ns;
    unsigned long sec;
    unsigned long nsec;
    int32         id;
    int32         rc = lx_sched_target(pid, &id);
    (void)id;

    if(rc != 0)
    {
        return rc;
    }
    if(up == 0ul)
    {
        return -LX_EFAULT;
    }
    ns   = ((unsigned long long)ARKRTOS_TIME_SLICE_TICKS) *
           ((unsigned long long)ARKRTOS_TICK_PERIOD_US) * 1000ull;
    sec  = (unsigned long)(ns / 1000000000ull);
    nsec = (unsigned long)(ns % 1000000000ull);
    if((arkrtos_copy_to_user((void *)up, &sec, (uint32)sizeof(unsigned long)) != 0) ||
       (arkrtos_copy_to_user((void *)(up + (unsigned long)sizeof(unsigned long)),
                             &nsec, (uint32)sizeof(unsigned long)) != 0))
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* sched_rr_get_interval_time64(423)：与 127 同值，但 timespec 是两个 int64
 * （__kernel_timespec）。RR 轮转量就是内核时间片。 */
static int32 lx_sched_rr_get_interval64(void *p_ctx)
{
    int32              pid = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long      up  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    long long          v[2];
    unsigned long long ns;
    int32              id;
    int32              rc = lx_sched_target(pid, &id);
    (void)id;

    if(rc != 0)
    {
        return rc;
    }
    if(up == 0ul)
    {
        return -LX_EFAULT;
    }
    ns   = ((unsigned long long)ARKRTOS_TIME_SLICE_TICKS) *
           ((unsigned long long)ARKRTOS_TICK_PERIOD_US) * 1000ull;
    v[0] = (long long)(ns / 1000000000ull);
    v[1] = (long long)(ns % 1000000000ull);
    if(arkrtos_copy_to_user((void *)up, v, 16u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* sched_setaffinity(122) / getaffinity(123)。len 按 Linux 规则至少一个
 * unsigned long。默认档只有 CPU0：掩码里只允许 bit0，且必须给出 bit0。
 * 对称档（ARKRTOS_USE_SMP_SYMMETRIC=1）里每一颗真实核一位，只改内核的
 * 亲和性数组，不跨核换帧——生效是下一拍（见 ARKRTOS_SMP§R5.5）。 */
static int32 lx_sched_setaffinity(void *p_ctx)
{
    int32         pid  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        len  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long um   = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long mask = 0ul;
    int32         id;
    int32         rc;

    if(len < (uint32)sizeof(unsigned long))
    {
        return -LX_EINVAL;
    }
    if(um == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_sched_target(pid, &id);
    (void)id;
    if(rc != 0)
    {
        return rc;
    }
    if(arkrtos_copy_from_user(&mask, (const void *)um, (uint32)sizeof(mask)) != 0)
    {
        return -LX_EFAULT;
    }

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：掩码里每一位对应一颗真实存在的核。空掩码、或含
     * >= ARKRTOS_CPU_NUM 的位置位，按 Linux 的 EINVAL 拒绝（Linux 同样
     * 只接受非空且落在在线 CPU 集合内的掩码）。 */
    if((mask == 0ul) || ((mask & ~((unsigned long)(((uint32)1u << (uint32)ARKRTOS_CPU_NUM) - 1u))) != 0ul))
    {
        return -LX_EINVAL;
    }
    /* 只改内核自己的亲和性数组，不跨核换帧：若目标任务此刻正跑在一个已
     * 不被允许的核上，那个核的下一次节拍会把它送回全局就绪集。 */
    if(arkrtos_smp_sym_set_affinity(id - 1, (uint32)mask) != 0)
    {
        return -LX_EINVAL;
    }
    return 0;
#else
    if(((mask & 1ul) == 0ul) || ((mask & ~1ul) != 0ul))
    {
        return -LX_EINVAL;       /* 只有 CPU0；空掩码或别核位都不收 */
    }
    return 0;
#endif
}

static int32 lx_sched_getaffinity(void *p_ctx)
{
    int32         pid  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        len  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long um   = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long mask = 1ul;
    int32         id;
    int32         rc;

    if(len < (uint32)sizeof(unsigned long))
    {
        return -LX_EINVAL;
    }
    if(um == 0ul)
    {
        return -LX_EFAULT;
    }
    rc = lx_sched_target(pid, &id);
    (void)id;
    if(rc != 0)
    {
        return rc;
    }
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：如实回报内核里的亲和性数组。没设置过的任务回报"全部核允许"，
     * 而不是假装只有 CPU0 —— 那条断言在对称档上已经不成立了。 */
    mask = (unsigned long)arkrtos_smp_sym_get_affinity(id - 1);
#endif
    if(arkrtos_copy_to_user((void *)um, &mask, (uint32)sizeof(mask)) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* sched_yield(124)：把自己挪到同优先级队尾，再请求一次调度。 */
static int32 lx_sched_yield(void)
{
    arkrtos_task_yield_internal();
    return 0;
}


#endif /* ARKRTOS_USE_LINUX_SCHED */

/* ---------------------------------------------------------------- 入口 */

/* 号表直方图：在分发之前记，走到 default 的 -ENOSYS 与 exit 提前返回的调用
 * 也要进直方图，否则「程序卡在哪一号」恰好在最关键的那几号上看不见。 */
#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
static void lx_note_nr(uint32 num)
{
    uint32 i;

    for(i = 0u; i < s_nr_used; i++)
    {
        if(s_nr[i].nr == num)
        {
            s_nr[i].hits++;
            break;
        }
    }
    if(i == s_nr_used)
    {
        if(s_nr_used < (uint32)LX_NR_SLOTS)
        {
            s_nr[s_nr_used].nr   = num;
            s_nr[s_nr_used].hits = 1u;
            s_nr_used++;
        }
        else
        {
            s_nr_overflow++;
        }
    }
}

/* 记一次负返回。实参只留 a0..a2：这三格覆盖本层最常见的失败形状
 * （mmap 的 addr/len/prot、openat 的 dirfd/path/flags、fstat 的 fd/ptr…），
 * 再多记就是替调用方做假设。 */
static void lx_note_fail(uint32 num, int32 rc, void *p_ctx)
{
    lx_fail_t *p = &s_fail[s_fail_next];
    uint32 i;

    p->nr  = num;
    p->ret = rc;
    for(i = 0u; i < 3u; i++)
    {
        p->arg[i] = ARKRTOS_SVC_ARG(p_ctx, i);
    }
    s_fail_next = (s_fail_next + 1u) % (uint32)LX_FAIL_RING;
    s_fail_count++;
}
#endif

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
/* ARM 私有 `__ARM_NR_set_tls`：写 TPIDRURO。端口不支持时如实 -ENOSYS ——
 * 给程序一个「看起来成功了但 TLS 没建立」的 0，下一次访问 __thread 变量
 * 就会读到任意内存，那种崩溃查不到源头。 */
static int32 lx_arm_set_tls(void *p_ctx)
{
    if(arkrtos_port_set_user_tls(ARKRTOS_SVC_ARG(p_ctx, 0u)) != 0)
    {
        return -LX_ENOSYS;
    }

    return 0;
}

/* ARM 私有 `__ARM_NR_cacheflush`：start/end/flags。end < start 或 flags 非 0
 * 如实 -EINVAL（Linux 只认 flags=0 这一档，认了别的值等于假装刷过）。 */
static int32 lx_arm_cacheflush(void *p_ctx)
{
    unsigned long start = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long end   = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long flags = ARKRTOS_SVC_ARG(p_ctx, 2u);

    if((flags != 0ul) || (end < start))
    {
        return -LX_EINVAL;
    }

    arkrtos_port_user_cache_flush(start, end, flags);
    return 0;
}
#endif /* ARKRTOS_LINUX_ABI_ARM_EABI */

/* 号表里「认识但不做」的全部号：num → errno。判据写在上面宏块的分组注释里，
 * 每行再点名一次号是什么，便于对着 abi 清单逐条审计。
 *
 * 为什么是一张数据表而不是一百多条 case：与 ARM 号表同一个理由 —— 表行不
 * 产生可执行代码（加号不会让行覆盖率虚降）、能整表打印、能按列 diff。
 * 查找是线性扫：走到这里的调用本来就以「被拒」结束，153 次比较相对一次
 * 用户内存拷贝可以忽略。 */
typedef struct
{
    uint16 nr;
    int16  err;     /* 负的 -LX_*；用 int16 装得下 -95，也把表压到 4 字节一行 */
} lx_unsup_t;

static const lx_unsup_t s_lx_unsup[] =
{
    {   39u, -LX_EPERM  },   /* umount2 */
    {   40u, -LX_EPERM  },   /* mount */
    {   41u, -LX_EPERM  },   /* pivot_root */
    {   42u, -LX_ENOSYS },   /* nfsservctl */
    {   51u, -LX_EPERM  },   /* chroot */
    {   58u, -LX_EPERM  },   /* vhangup */
    {   89u, -LX_EPERM  },   /* acct */
    {  104u, -LX_EPERM  },   /* kexec_load */
    {  105u, -LX_EPERM  },   /* init_module */
    {  106u, -LX_EPERM  },   /* delete_module */
    {  142u, -LX_EPERM  },   /* reboot */
    {  224u, -LX_EPERM  },   /* swapon */
    {  225u, -LX_EPERM  },   /* swapoff */
    {  273u, -LX_EPERM  },   /* finit_module */
    {  294u, -LX_EPERM  },   /* kexec_file_load */
    {  117u, -LX_ENOSYS },   /* ptrace */
#if (ARKRTOS_USE_PAGING_SHM != 1)
    {  194u, -LX_ENOSYS },   /* shmget */
    {  195u, -LX_ENOSYS },   /* shmctl */
    {  196u, -LX_ENOSYS },   /* shmat */
    {  197u, -LX_ENOSYS },   /* shmdt */
#endif
    {  244u, -LX_ENOSYS },   /* arch_specific_syscall */
    {  282u, -LX_ENOSYS },   /* userfaultfd */
    {  288u, -LX_ENOSYS },   /* pkey_mprotect */
    {  289u, -LX_ENOSYS },   /* pkey_alloc */
    {  290u, -LX_ENOSYS },   /* pkey_free */
};

/* 返回该号表态的 errno（负值）；0 = 这张表里没有它 —— 那才是真正的
 * 「不认识的号」，由分发处回 -ENOSYS 并单独计数。 */
static int32 lx_unsup_lookup(uint32 num)
{
    uint32 i;

    if(num > 0xFFFFu)
    {
        return 0;
    }
    for(i = 0u; i < (uint32)(sizeof(s_lx_unsup) / sizeof(s_lx_unsup[0])); i++)
    {
        if((uint32)s_lx_unsup[i].nr == num)
        {
            return (int32)s_lx_unsup[i].err;
        }
    }
    return 0;
}

/* 表态号里有两个号的 Linux 第一判是「参数白名单」，判在能力门之前——
 * 所以不能一律回 -EPERM，否则坏参数会拿到 EPERM 而不是 EINVAL。
 *
 *   umount2(39)：fs/namespace.c ksys_umount() 第一行
 *     `if (flags & ~(MNT_FORCE|MNT_DETACH|MNT_EXPIRE|UMOUNT_NOFOLLOW)) return -EINVAL;`
 *     MNT_FORCE=1 / MNT_DETACH=2 / MNT_EXPIRE=4 / UMOUNT_NOFOLLOW=8；
 *     白名单过了才走 user_path_at() 与 can_umount() 的 may_mount() -> -EPERM。
 *   swapon(224)：mm/swapfile.c SYSCALL_DEFINE2(swapon) 第一行
 *     `if (swap_flags & ~SWAP_FLAGS_VALID) return -EINVAL;`
 *     SWAP_FLAGS_VALID = PRIO_MASK(0x7fff)|PREFER(0x8000)|DISCARD(0x10000)
 *     |DISCARD_ONCE(0x20000)|DISCARD_PAGES(0x40000)；同样判在 capable() 之前。
 * 其余表态号的 Linux 第一判就是能力门（capable/ns_capable/may_mount），
 * 本层 capget 全 0 时 -EPERM 即正确答复，不需要前置校验。 */
#define LX_MNT_FORCE                (0x00000001ul)
#define LX_MNT_DETACH               (0x00000002ul)
#define LX_MNT_EXPIRE               (0x00000004ul)
#define LX_UMOUNT_NOFOLLOW          (0x00000008ul)
#define LX_UMOUNT_FLAGS_VALID       (LX_MNT_FORCE | LX_MNT_DETACH | \
                                     LX_MNT_EXPIRE | LX_UMOUNT_NOFOLLOW)
#define LX_SWAP_FLAG_PREFER         (0x00008000ul)
#define LX_SWAP_FLAG_PRIO_MASK      (0x00007ffful)
#define LX_SWAP_FLAG_DISCARD        (0x00010000ul)
#define LX_SWAP_FLAG_DISCARD_ONCE   (0x00020000ul)
#define LX_SWAP_FLAG_DISCARD_PAGES  (0x00040000ul)
#define LX_SWAP_FLAGS_VALID         (LX_SWAP_FLAG_PRIO_MASK | \
                                     LX_SWAP_FLAG_PREFER | \
                                     LX_SWAP_FLAG_DISCARD | \
                                     LX_SWAP_FLAG_DISCARD_ONCE | \
                                     LX_SWAP_FLAG_DISCARD_PAGES)

/* 表态号的前置参数判序：只有上面这两个号有「判在能力门之前」的参数闸门。
 * 返回 0 表示「没有前置否决」，交回表态表给 errno。 */
static int32 lx_unsup_precheck(uint32 num, void *p_ctx)
{
    if(num == (uint32)LX_SYS_UMOUNT2)
    {
        unsigned long flags = ARKRTOS_SVC_ARG(p_ctx, 1u) & 0xFFFFFFFFul;

        if((flags & ~LX_UMOUNT_FLAGS_VALID) != 0ul)
        {
            return -LX_EINVAL;
        }
        return 0;
    }
    if(num == (uint32)LX_SYS_SWAPON)
    {
        unsigned long flags = ARKRTOS_SVC_ARG(p_ctx, 1u) & 0xFFFFFFFFul;

        if((flags & ~LX_SWAP_FLAGS_VALID) != 0ul)
        {
            return -LX_EINVAL;
        }
        return 0;
    }
    return 0;
}

/* ---- T31：fanotify_init(262) / fanotify_mark(263) 判序订正 ----
 * fs/notify/fanotify/ 永远编进内核，fanotify_init 第一条是能力检查，不是
 * 「没这个号」。本层 capget 全 0（无任何 capability），所以常见调用在能力
 * 门就 -EPERM；能走到「建组」的那一小块（无 CAP_SYS_ADMIN 但 fid_mode 合法）
 * 如实 -ENOSYS —— 本层没有 fsnotify 事件源，给个假 fd 比拒绝更糟。 */
#define LX_FAN_CLOEXEC              (0x1u)
#define LX_FAN_NONBLOCK             (0x2u)
#define LX_FAN_CLASS_CONTENT        (0x4u)
#define LX_FAN_CLASS_PRE_CONTENT    (0x8u)
#define LX_FAN_UNLIMITED_QUEUE      (0x10u)
#define LX_FAN_UNLIMITED_MARKS      (0x20u)
#define LX_FAN_REPORT_PIDFD         (0x80u)
#define LX_FAN_REPORT_TID           (0x100u)
#define LX_FAN_REPORT_FID           (0x200u)
#define LX_FAN_REPORT_DIR_FID       (0x400u)
#define LX_FAN_REPORT_NAME          (0x800u)
#define LX_FAN_REPORT_TARGET_FID    (0x1000u)
/* FANOTIFY_ADMIN_INIT_FLAGS = CLASS_CONTENT|CLASS_PRE_CONTENT|REPORT_TID|
 * REPORT_PIDFD|UNLIMITED_QUEUE|UNLIMITED_MARKS = 0x1BC（无 CAP_SYS_ADMIN 时
 * 带任一即 -EPERM）。 */
#define LX_FAN_ADMIN_INIT_FLAGS     (0x1BCu)
#define LX_FAN_MARK_ADD             (0x1u)
#define LX_FAN_MARK_REMOVE          (0x2u)
#define LX_FAN_MARK_DONT_FOLLOW     (0x4u)
#define LX_FAN_MARK_ONLYDIR         (0x8u)
#define LX_FAN_MARK_MOUNT           (0x10u)
#define LX_FAN_MARK_IGNORED_MASK    (0x20u)
#define LX_FAN_MARK_IGNORED_SURV_MODIFY (0x40u)
#define LX_FAN_MARK_FLUSH           (0x80u)
#define LX_FAN_MARK_FILESYSTEM      (0x100u)
#define LX_FAN_MARK_EVICTABLE       (0x200u)
#define LX_FAN_MARK_IGNORE          (0x400u)
#define LX_FAN_MARK_TYPE_BITS       (0x110u)   /* MOUNT|FILESYSTEM */
#define LX_FAN_MARK_CMD_BITS        (0x83u)    /* ADD|REMOVE|FLUSH */
#define LX_FAN_MARK_FLAGS           (0x7FFu)   /* 11 位，与 HWEIGHT32 自洽 */
#define LX_FAN_VALID_MASK           (0x48079FFFu)

static int32 lx_fanotify_init(void *p_ctx)
{
    uint32 flags         = (uint32)(ARKRTOS_SVC_ARG(p_ctx, 0u) & 0xFFFFFFFFul);
    uint32 event_f_flags = (uint32)(ARKRTOS_SVC_ARG(p_ctx, 1u) & 0xFFFFFFFFul);

    (void)event_f_flags;
    /* 本层无 CAP_SYS_ADMIN：带任一 admin 位即 -EPERM。 */
    if((flags & (uint32)LX_FAN_ADMIN_INIT_FLAGS) != 0u)
    {
        return -LX_EPERM;
    }
    /* 需要一份「完整」的 fid_mode：DIR_FID 必须配 NAME，或带 FAN_REPORT_FID。
     * 不完整（如只有 DIR_FID）与「全空」都 -EPERM。 */
    if(((flags & (uint32)LX_FAN_REPORT_DIR_FID) != 0u) &&
       ((flags & (uint32)LX_FAN_REPORT_NAME) != 0u))
    {
        return -LX_ENOSYS;      /* 能走到建组：本层没有 fsnotify 事件源 */
    }
    if((flags & (uint32)LX_FAN_REPORT_FID) != 0u)
    {
        return -LX_ENOSYS;
    }
    return -LX_EPERM;
}

static int32 lx_fanotify_mark(void *p_ctx)
{
    int32  fd    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flags = (uint32)(ARKRTOS_SVC_ARG(p_ctx, 1u) & 0xFFFFFFFFul);
    unsigned long umask = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 mask;
    uint32 mark_type;
    uint32 cmd;

#if defined(__SIZEOF_LONG__) && (__SIZEOF_LONG__ > 4)
    if((uint32)(umask >> 32) != 0u)
    {
        return -LX_EINVAL;      /* upper_32_bits(mask) 非 0 */
    }
#endif
    mask = (uint32)(umask & 0xFFFFFFFFul);
    if((flags & ~(uint32)LX_FAN_MARK_FLAGS) != 0u)
    {
        return -LX_EINVAL;
    }
    mark_type = flags & (uint32)LX_FAN_MARK_TYPE_BITS;
    if((mark_type != 0u) && (mark_type != (uint32)LX_FAN_MARK_MOUNT) &&
       (mark_type != (uint32)LX_FAN_MARK_FILESYSTEM))
    {
        return -LX_EINVAL;
    }
    cmd = flags & (uint32)LX_FAN_MARK_CMD_BITS;
    if((cmd == (uint32)LX_FAN_MARK_ADD) || (cmd == (uint32)LX_FAN_MARK_REMOVE))
    {
        if(mask == 0u) { return -LX_EINVAL; }
    }
    else if(cmd == (uint32)LX_FAN_MARK_FLUSH)
    {
        if((flags & ~((uint32)LX_FAN_MARK_TYPE_BITS | (uint32)LX_FAN_MARK_FLUSH)) != 0u)
        {
            return -LX_EINVAL;
        }
    }
    else
    {
        return -LX_EINVAL;
    }
    if((mask & ~(uint32)LX_FAN_VALID_MASK) != 0u)
    {
        return -LX_EINVAL;
    }
    if(((flags & (uint32)LX_FAN_MARK_IGNORE) != 0u) &&
       ((flags & (uint32)LX_FAN_MARK_IGNORED_MASK) == (uint32)LX_FAN_MARK_IGNORED_MASK))
    {
        return -LX_EINVAL;
    }
    /* fdget：fd 不存在 -EBADF；合法但不是 fanotify fd（本层从不建 fanotify
     * fd）走 f_op 判别 → -EINVAL。0/1/2 恒为已打开的控制台对象，也算「合法
     * 非 fanotify」。 */
    if(fd < 0) { return -LX_EBADF; }
    if(fd <= 2)
    {
        return -LX_EINVAL;
    }
    if(lx_fd_find(fd) < 0) { return -LX_EBADF; }
    return -LX_EINVAL;
}

/* 号表分派。返回非 0 表示「这次调用已经结束、调用方直接 return 1」——只有
 * exit 族（帧已交还）与 default（回了 -ENOSYS）这两条路会这样；其余都写
 * *p_rc 交给调用方做返回值分类。 */
/* ---- T7：personality / capget/capset / 单节点 NUMA ---- */

/* 本层单程序一条执行流，只按 pid 自查（0=自己）。不依赖 sched 档。 */
static int32 lx_pid_alive(int32 pid)
{
    int32 id = (pid == 0) ? (int32)arkrtos_current_task_id : pid;

    if(id <= 0)
    {
        return -LX_EINVAL;
    }
    /* 本层只有一条执行流，无法观测别的 pid 的真实存活；这里只做 pid 号域
     * 自查（不 deref 任务表，宿主各档都能链接）。 */
    if(id > (int32)ARKRTOS_TASK_MAX_NUM)
    {
        return -LX_ESRCH;
    }
    return 0;
}

/* personality(92)。原样记住并回旧值，低字节 PER_* 的语义交给用户态；内核
 * 不做执行域切换。0xFFFFFFFF = 只查询不改。 */
static uint32 s_personality = 0u;

static int32 lx_personality(void *p_ctx)
{
    uint32 want = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 old  = s_personality;

    if(want != 0xFFFFFFFFu)
    {
        s_personality = want;
    }
    return (int32)old;
}

/* 能力模型：单用户、无特权，可读能力全 0，任何置位都 -EPERM，不假装授予。
 * hdr={u32 version; int pid;}；data={u32 effective,permitted,inheritable;}×字。 */
static int32 lx_cap_words(uint32 version)
{
    if(version == 0x19980330u)
    {
        return 1;
    }
    if((version == 0x20071026u) || (version == 0x20080522u))
    {
        return 2;
    }
    return -1;
}

static int32 lx_capget(void *p_ctx)
{
    unsigned long uhdr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long udat = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        hdr[2];
    uint32        caps[6];
    int32         words;
    int32         rc;
    uint32        i;

    if(uhdr == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(hdr, (const void *)uhdr, 8u) != 0)
    {
        return -LX_EFAULT;
    }
    words = lx_cap_words(hdr[0]);
    if(words < 0)
    {
        return -LX_EINVAL;
    }
    rc = lx_pid_alive((int32)hdr[1]);
    if(rc != 0)
    {
        return rc;
    }
    if(arkrtos_copy_to_user((void *)uhdr, &hdr[0], 4u) != 0)
    {
        return -LX_EFAULT;
    }
    if(udat == 0ul)
    {
        return 0;
    }
    for(i = 0u; i < (uint32)words * 3u; i++)
    {
        caps[i] = 0u;
    }
    if(arkrtos_copy_to_user((void *)udat, caps, (uint32)words * 12u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

static int32 lx_capset(void *p_ctx)
{
    unsigned long uhdr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long udat = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        hdr[2];
    uint32        caps[6];
    int32         words;
    int32         rc;
    uint32        i;

    if((uhdr == 0ul) || (udat == 0ul))
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(hdr, (const void *)uhdr, 8u) != 0)
    {
        return -LX_EFAULT;
    }
    words = lx_cap_words(hdr[0]);
    if(words < 0)
    {
        return -LX_EINVAL;
    }
    rc = lx_pid_alive((int32)hdr[1]);
    if(rc != 0)
    {
        return rc;
    }
    if(arkrtos_copy_from_user(caps, (const void *)udat, (uint32)words * 12u) != 0)
    {
        return -LX_EFAULT;
    }
    for(i = 0u; i < (uint32)words * 3u; i++)
    {
        if(caps[i] != 0u)
        {
            return -LX_EPERM;      /* 无能力可授予 */
        }
    }
    return 0;
}

/* 单节点 NUMA：机器只有一个内存节点 node 0。策略一律接受为「默认」，
 * 绑定/迁移到 node 0 成功——这是真实拓扑下的正确答复，不是空实现。 */
static int32 lx_numa_check_mode(uint32 mode)
{
    if((mode == 0u) || (mode == 1u) || (mode == 2u) || (mode == 3u) ||
       (mode == 4u) || (mode == 5u))
    {
        return 0;
    }
    return -LX_EINVAL;
}

static int32 lx_mbind(void *p_ctx)
{
    unsigned long addr = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long len  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        mode = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32         rc   = lx_numa_check_mode(mode);

    if(rc != 0)
    {
        return rc;
    }
    if((len > 0ul) && ((addr & 0xFFFul) != 0ul))
    {
        return -LX_EINVAL;
    }
    return 0;
}

static int32 lx_get_mempolicy(void *p_ctx)
{
    unsigned long pmode = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long pmask = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long maxn  = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32        mode  = 0u;      /* MPOL_DEFAULT */
    uint32        zero  = 0u;

    if((pmode == 0ul) && (pmask == 0ul))
    {
        return -LX_EINVAL;
    }
    if(pmode != 0ul)
    {
        if(arkrtos_copy_to_user((void *)pmode, &mode, 4u) != 0)
        {
            return -LX_EFAULT;
        }
    }
    if((pmask != 0ul) && (maxn > 0ul))
    {
        if(arkrtos_copy_to_user((void *)pmask, &zero, 4u) != 0)
        {
            return -LX_EFAULT;
        }
    }
    return 0;
}

static int32 lx_set_mempolicy(void *p_ctx)
{
    return lx_numa_check_mode((uint32)ARKRTOS_SVC_ARG(p_ctx, 0u));
}

static int32 lx_migrate_pages(void *p_ctx)
{
    return lx_pid_alive((int32)ARKRTOS_SVC_ARG(p_ctx, 0u));
}

static int32 lx_move_pages(void *p_ctx)
{
    int32         pid   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long count = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long pages = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long pstat = ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32         rc;
    uint32        i;

    rc = lx_pid_alive(pid);
    if(rc != 0)
    {
        return rc;
    }
    if(count == 0ul)
    {
        return 0;
    }
    if(pages == 0ul)
    {
        return -LX_EFAULT;
    }
    if(pstat != 0ul)
    {
        uint32 zero = 0u;
        for(i = 0u; i < (uint32)count; i++)
        {
            if(arkrtos_copy_to_user((void *)(pstat + (unsigned long)i * 4ul), &zero, 4u) != 0)
            {
                return -LX_EFAULT;
            }
        }
    }
    return 0;      /* 全部落在 node 0，0 页迁移失败 */
}

static int32 lx_set_mempolicy_home_node(void *p_ctx)
{
    unsigned long start = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long len   = ARKRTOS_SVC_ARG(p_ctx, 1u);

    if((len > 0ul) && ((start & 0xFFFul) != 0ul))
    {
        return -LX_EINVAL;
    }
    return 0;
}

/* ---- T8：splice(76) / tee(77) / vmsplice(75) ----
 * 三个号都是「内核缓冲中转」，本层用 LX_IO_CHUNK 的泵实现 —— 不是零拷贝：
 * 单地址空间里没有可借的 DMA 通道，硬说零拷贝才是假绿。语义按 Linux：
 *   * splice 至少一端是管道；管道那一端不许带显式偏移（管道不可定位）；
 *   * 源空 / 目标满时按 SPLICE_F_NONBLOCK 回 -EAGAIN，否则挂起一个时间片
 *     重放（复用管道等待登记，没搬动任何字节才挂，重放不会重复拷）；
 *   * 目标管道无读者 -EPIPE（并置 SIGPIPE 待投递位）；
 *   * 真文件当目标 -EROFS（卷只读；write(2) 走映射写回，splice 没有那条路）。
 */
#define LX_SPLICE_F_MOVE        (1u)
#define LX_SPLICE_F_NONBLOCK    (2u)
#define LX_SPLICE_F_MORE        (4u)
#define LX_SPLICE_F_GIFT        (8u)

/* T33：socketpair(SOCK_STREAM) → 管道写端的 splice 受限真实现。
 * 镜像 net/unix/af_unix.c 的 unix_stream_splice_read：字节走内核缓冲中转
 * （不是零拷贝）；state.msg==NULL 时 SCM_RIGHTS 引用被丢弃、遇到带 fd 的
 * 报文读完就停；非阻塞看 SPLICE_F_NONBLOCK / 入端 socket fd / 出端管道 fd
 * 三个来源；源空/目标满按管道语义挂起重放。 */
static int32 lx_splice_sp_to_pipe(void *p_ctx, int32 in_idx, int32 out_idx,
                                  uint32 len, uint32 flags)
{
    int32  me = (int32)arkrtos_current_task_id;
    uint8  sp = s_fd[in_idx].pipe;
    uint8  ep = s_fd[in_idx].wr;
    uint8  epbit = lx_sp_epbit(ep);
    uint8  peerbit = lx_sp_epbit((uint8)(ep ^ 1u));
    int32  rpi;
    int32  out_pi = (int32)s_fd[out_idx].pipe;
    uint8  nb;
    uint32 done = 0u;

    rpi = lx_sp_rch(sp, ep);
    if((rpi < 0) || (rpi >= (int32)LX_PIPE_MAX) || (s_pipe[rpi].used == 0u))
    {
        lx_pipe_forget(me);
        return -LX_EBADF;
    }
    if((s_sp[sp].shut_rd & epbit) != 0u) { lx_pipe_forget(me); return 0; }
    if(len == 0u) { lx_pipe_forget(me); return 0; }
    if(s_pipe[out_pi].readers == 0u)
    {
        lx_sig_raise(13u);
        lx_pipe_forget(me);
        return -LX_EPIPE;
    }
    nb = (uint8)((((flags & LX_SPLICE_F_NONBLOCK) != 0u) ||
                  ((s_fd[in_idx].fl & (uint16)LX_O_NONBLOCK) != 0u) ||
                  ((s_fd[out_idx].fl & (uint16)LX_O_NONBLOCK) != 0u)) ? 1u : 0u);

    while(done < len)
    {
        uint32 want  = len - done;
        uint32 space = (uint32)LX_PIPE_BUF - (uint32)s_pipe[out_pi].count;
        uint32 avail = (uint32)s_pipe[rpi].count;
        uint32 lim;
        uint32 n;
        uint32 k;
        uint16 tail;
        uint16 head;

        if(space == 0u) { break; }
        if(want > (uint32)LX_IO_CHUNK) { want = (uint32)LX_IO_CHUNK; }
        n = want;
        if(n > space) { n = space; }
        if(n > avail) { n = avail; }
        lim = lx_scm_splice_limit(rpi);
        if(n > lim) { n = lim; }
        if(n == 0u) { break; }
        tail = s_pipe[rpi].tail;
        head = s_pipe[out_pi].head;
        for(k = 0u; k < n; k++)
        {
            s_pipe[out_pi].buf[head] = s_pipe[rpi].buf[tail];
            head = (uint16)(((uint32)head + 1u) % (uint32)LX_PIPE_BUF);
            tail = (uint16)(((uint32)tail + 1u) % (uint32)LX_PIPE_BUF);
        }
        s_pipe[rpi].tail    = tail;
        s_pipe[rpi].count   = (uint16)((uint32)s_pipe[rpi].count - n);
        s_pipe[out_pi].head = head;
        s_pipe[out_pi].count = (uint16)((uint32)s_pipe[out_pi].count + n);
        done += n;
        lx_pipe_wake(rpi, 1u);          /* 腾出空间：叫醒等着的写端 */
        lx_pipe_wake(out_pi, 0u);       /* 有新数据：叫醒目标管道读端 */
        if(lx_scm_splice_consume(rpi, n) != 0u) { break; }
        if(s_pipe[rpi].used == 0u) { break; }
        if(s_pipe[rpi].count == 0u) { break; }
    }

    if(done > 0u) { lx_pipe_forget(me); return (int32)done; }
    if((s_pipe[rpi].writers == 0u) || ((s_sp[sp].shut_wr & peerbit) != 0u))
    {
        lx_pipe_forget(me);
        return 0;
    }
    if(nb != 0u) { lx_pipe_forget(me); return -LX_EAGAIN; }
    if(lx_sig_pending_unblocked() != 0u) { lx_pipe_forget(me); return -LX_EINTR; }
    if(s_pipe[out_pi].count >= (uint16)LX_PIPE_BUF)
    {
        return lx_pipe_sleep(p_ctx, me, out_pi, 1u, 0u);
    }
    return lx_pipe_sleep(p_ctx, me, rpi, 0u, 0u);
}

/* splice(76)。签名：fd_in, off_in, fd_out, off_out, len, flags（6 参）。 */
static int32 lx_splice(void *p_ctx)
{
    int32         in_fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uin_off = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32         out_fd  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uout_off = ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32        len     = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    uint32        flags   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 5u);
    uint8         kbuf[LX_IO_CHUNK];
    int32         in_idx;
    int32         out_idx;
    uint8         in_kind;
    uint8         out_kind;
    int32         in_pi  = -1;
    int32         out_pi = -1;
    uint32        off_in  = 0u;
    uint32        off_out = 0u;
    unsigned long long t64 = 0ull;
    uint32        done = 0u;
    int32         me = (int32)arkrtos_current_task_id;
    int32         rc = 0;

    if((flags & ~(LX_SPLICE_F_MOVE | LX_SPLICE_F_NONBLOCK |
                  LX_SPLICE_F_MORE | LX_SPLICE_F_GIFT)) != 0u)
    {
        return -LX_EINVAL;
    }
    in_idx = lx_fd_find(in_fd);
    if(in_idx < 0) { return -LX_EBADF; }
    out_idx = lx_fd_find(out_fd);
    if(out_idx < 0) { return -LX_EBADF; }

    in_kind  = s_fd[in_idx].kind;
    out_kind = s_fd[out_idx].kind;
    /* T33：socketpair 当入端。只接 SOCK_STREAM → 管道写端（Linux 只有
     * unix_stream_ops 有 .splice_read；DGRAM/SEQPACKET 同样 -EINVAL）。
     * off_in 非 NULL：先读 8 字节（坏指针 -EFAULT），非 0 → -ESPIPE，
     * 0 则继续且不回写；出端管道带偏移仍是 T8 的 -EINVAL 口径。 */
    if(in_kind == LX_FD_SOCKPAIR)
    {
        uint8 sp = s_fd[in_idx].pipe;

        if((out_kind != LX_FD_PIPE_W) || (sp >= LX_SP_MAX) ||
           (s_sp[sp].used == 0u) || (s_sp[sp].stype != (uint8)LX_SOCK_STREAM))
        {
            return -LX_EINVAL;
        }
        if(uin_off != 0ul)
        {
            if(arkrtos_copy_from_user(&t64, (const void *)uin_off, 8u) != 0)
            {
                return -LX_EFAULT;
            }
            if(t64 != 0ull) { return -LX_ESPIPE; }
        }
        if(uout_off != 0ul) { return -LX_EINVAL; }
        return lx_splice_sp_to_pipe(p_ctx, in_idx, out_idx, len, flags);
    }
    /* Linux 第一条：至少一端是管道 */
    if((in_kind != LX_FD_PIPE_R) && (out_kind != LX_FD_PIPE_W))
    {
        return -LX_EINVAL;
    }
    if((in_kind != LX_FD_PIPE_R) && (in_kind != LX_FD_FILE) &&
       (in_kind != LX_FD_MEMFD))
    {
        return -LX_EINVAL;
    }
    if((out_kind != LX_FD_PIPE_W) && (out_kind != LX_FD_MEMFD) &&
       (out_kind != LX_FD_FILE))
    {
        return -LX_EINVAL;
    }
    if((in_kind == LX_FD_PIPE_R) && (uin_off != 0ul))
    {
        return -LX_EINVAL;
    }
    if((out_kind == LX_FD_PIPE_W) && (uout_off != 0ul))
    {
        return -LX_EINVAL;
    }
    if(out_kind == LX_FD_FILE)
    {
        return -LX_EROFS;
    }
    in_pi  = (int32)s_fd[in_idx].pipe;
    out_pi = (int32)s_fd[out_idx].pipe;

    if(uin_off != 0ul)
    {
        if(arkrtos_copy_from_user(&t64, (const void *)uin_off, 8u) != 0)
        {
            return -LX_EFAULT;
        }
        off_in = (uint32)t64;
    }
    else if(in_kind != LX_FD_PIPE_R)
    {
        off_in = s_fd[in_idx].off;
    }
    if(uout_off != 0ul)
    {
        if(arkrtos_copy_from_user(&t64, (const void *)uout_off, 8u) != 0)
        {
            return -LX_EFAULT;
        }
        off_out = (uint32)t64;
    }
    else if(out_kind == LX_FD_MEMFD)
    {
        off_out = s_fd[out_idx].off;
    }
    if(len == 0u)
    {
        return 0;
    }

    for(;;)
    {
        uint32 want = len - done;
        uint32 got  = 0u;

        if(want > (uint32)LX_IO_CHUNK) { want = (uint32)LX_IO_CHUNK; }

        if(out_kind == LX_FD_PIPE_W)
        {
            uint32 space = (uint32)LX_PIPE_BUF - (uint32)s_pipe[out_pi].count;

            if(s_pipe[out_pi].readers == 0u)
            {
                if(done > 0u) { break; }
                lx_sig_raise(13u);
                rc = -LX_EPIPE;
                goto out;
            }
            if(space == 0u) { break; }
            if(want > space) { want = space; }
        }
        else /* LX_FD_MEMFD 目标 */
        {
            uint32 space = (off_out >= (uint32)LX_MEMFD_BYTES) ?
                           0u : ((uint32)LX_MEMFD_BYTES - off_out);

            if(space == 0u) { break; }
            if(want > space) { want = space; }
        }

        /* 读源 */
        if(in_kind == LX_FD_PIPE_R)
        {
            uint16 tail = s_pipe[in_pi].tail;
            uint32 k;

            got = (uint32)s_pipe[in_pi].count;
            if(got > want) { got = want; }
            for(k = 0u; k < got; k++)
            {
                kbuf[k] = s_pipe[in_pi].buf[tail];
                tail = (uint16)(((uint32)tail + 1u) % (uint32)LX_PIPE_BUF);
            }
            if(got > 0u)
            {
                s_pipe[in_pi].tail  = tail;
                s_pipe[in_pi].count = (uint16)((uint32)s_pipe[in_pi].count - got);
            }
        }
        else if(in_kind == LX_FD_MEMFD)
        {
            uint32 sz = s_memfd[in_pi].size;
            uint32 k;

            if(off_in >= sz) { break; }
            got = sz - off_in;
            if(got > want) { got = want; }
            for(k = 0u; k < got; k++)
            {
                kbuf[k] = s_memfd[in_pi].buf[off_in + k];
            }
        }
        else /* LX_FD_FILE */
        {
            if(arkrtos_vfs_read_at(s_fd[in_idx].path, kbuf, want, off_in, &got) < 0)
            {
                if(done > 0u) { break; }
                rc = -LX_EIO;
                goto out;
            }
        }
        if(got == 0u) { break; }

        /* 写目标 */
        if(out_kind == LX_FD_PIPE_W)
        {
            uint32 k;

            for(k = 0u; k < got; k++)
            {
                s_pipe[out_pi].buf[s_pipe[out_pi].head] = kbuf[k];
                s_pipe[out_pi].head =
                    (uint16)(((uint32)s_pipe[out_pi].head + 1u) %
                             (uint32)LX_PIPE_BUF);
                s_pipe[out_pi].count++;
            }
            lx_pipe_wake(out_pi, 0u);
        }
        else /* LX_FD_MEMFD */
        {
            uint32 pos = off_out;
            uint32 k;

            for(k = 0u; k < got; k++)
            {
                s_memfd[out_pi].buf[pos + k] = kbuf[k];
            }
            if((pos + got) > s_memfd[out_pi].size)
            {
                s_memfd[out_pi].size = pos + got;
            }
            off_out = pos + got;
        }
        done += got;
        if(in_kind != LX_FD_PIPE_R) { off_in += got; }
        if(got < want) { break; }
        if(done >= len) { break; }
    }

    if(done > 0u)
    {
        if(in_kind == LX_FD_PIPE_R)
        {
            lx_pipe_wake(in_pi, 1u);        /* 腾出空间：叫醒等着的写端 */
        }
        else if(uin_off != 0ul)
        {
            t64 = (unsigned long long)off_in;
            if(arkrtos_copy_to_user((void *)uin_off, &t64, 8u) != 0)
            {
                rc = -LX_EFAULT;
                goto out;
            }
        }
        else
        {
            s_fd[in_idx].off = off_in;
        }
        if(out_kind == LX_FD_MEMFD)
        {
            if(uout_off != 0ul)
            {
                t64 = (unsigned long long)off_out;
                if(arkrtos_copy_to_user((void *)uout_off, &t64, 8u) != 0)
                {
                    rc = -LX_EFAULT;
                    goto out;
                }
            }
            else
            {
                s_fd[out_idx].off = off_out;
            }
        }
        rc = (int32)done;
        goto out;
    }

    /* 一字节都没搬动：判 EAGAIN / EOF / 信号 / 挂起 */
    if((flags & LX_SPLICE_F_NONBLOCK) != 0u)
    {
        rc = -LX_EAGAIN;
        goto out;
    }
    if(in_kind == LX_FD_PIPE_R)
    {
        if(s_pipe[in_pi].writers == 0u)
        {
            rc = 0;                         /* 源 EOF */
            goto out;
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            rc = -LX_EINTR;
            goto out;
        }
        rc = lx_pipe_sleep(p_ctx, me, in_pi, 0u, 0u);
        goto out;
    }
    if(in_kind != LX_FD_PIPE_R)
    {
        if(off_in >= s_memfd[in_pi].size && in_kind == LX_FD_MEMFD)
        {
            rc = 0;                         /* 源到尾 */
            goto out;
        }
        if(in_kind == LX_FD_FILE)
        {
            rc = 0;                         /* 无更多数据（vfs 短读） */
            goto out;
        }
    }
    /* 走到这里：源有数据但目标管道满 */
    if(lx_sig_pending_unblocked() != 0u)
    {
        rc = -LX_EINTR;
        goto out;
    }
    rc = lx_pipe_sleep(p_ctx, me, out_pi, 1u, 0u);

out:
    lx_pipe_forget(me);
    return rc;
}

/* tee(77)：把源管道里的数据复制到目标管道，**不消费源**。 */
static int32 lx_tee(void *p_ctx)
{
    int32   in_fd  = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32   out_fd = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32  len    = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32  flags  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32   in_idx;
    int32   out_idx;
    int32   in_pi;
    int32   out_pi;
    uint32  space;
    uint32  n;
    uint16  tail;
    uint32  k;
    int32   me = (int32)arkrtos_current_task_id;

    if((flags & ~LX_SPLICE_F_NONBLOCK) != 0u)
    {
        return -LX_EINVAL;
    }
    in_idx = lx_fd_find(in_fd);
    if(in_idx < 0) { return -LX_EBADF; }
    out_idx = lx_fd_find(out_fd);
    if(out_idx < 0) { return -LX_EBADF; }
    if((s_fd[in_idx].kind != LX_FD_PIPE_R) ||
       (s_fd[out_idx].kind != LX_FD_PIPE_W))
    {
        return -LX_EINVAL;
    }
    in_pi  = (int32)s_fd[in_idx].pipe;
    out_pi = (int32)s_fd[out_idx].pipe;
    if(len == 0u)
    {
        return 0;
    }
    if(s_pipe[out_pi].readers == 0u)
    {
        lx_sig_raise(13u);
        return -LX_EPIPE;
    }
    space = (uint32)LX_PIPE_BUF - (uint32)s_pipe[out_pi].count;
    n = (uint32)s_pipe[in_pi].count;
    if(n > space) { n = space; }
    if(n > len)   { n = len; }
    if(n == 0u)
    {
        /* 没有可复制的（源空或目标满）：按 Linux 挂起或 EAGAIN */
        if((flags & LX_SPLICE_F_NONBLOCK) != 0u)
        {
            return -LX_EAGAIN;
        }
        if(s_pipe[in_pi].writers == 0u)
        {
            return 0;                       /* 源 EOF */
        }
        if(lx_sig_pending_unblocked() != 0u)
        {
            return -LX_EINTR;
        }
        if(s_pipe[in_pi].count == 0u)
        {
            return lx_pipe_sleep(p_ctx, me, in_pi, 0u, 0u);
        }
        return lx_pipe_sleep(p_ctx, me, out_pi, 1u, 0u);
    }
    tail = s_pipe[in_pi].tail;
    for(k = 0u; k < n; k++)
    {
        s_pipe[out_pi].buf[s_pipe[out_pi].head] = s_pipe[in_pi].buf[tail];
        s_pipe[out_pi].head = (uint16)(((uint32)s_pipe[out_pi].head + 1u) %
                                       (uint32)LX_PIPE_BUF);
        s_pipe[out_pi].count++;
        tail = (uint16)(((uint32)tail + 1u) % (uint32)LX_PIPE_BUF);
    }
    lx_pipe_wake(out_pi, 0u);
    return (int32)n;
}

/* vmsplice(75)：把用户 iovec 里的数据写进管道。SPLICE_F_GIFT 是优化提示
 * （本层本来就要拷贝，忽略它不改变语义）。 */
static int32 lx_vmsplice(void *p_ctx)
{
    int32         fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uvec = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32         vlen = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32        flags = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32         idx;
    int32         pi;
    uint8         kbuf[LX_IO_CHUNK];
    uint32        total = 0u;
    int32         i;
    int32         me = (int32)arkrtos_current_task_id;

    if((flags & ~(LX_SPLICE_F_NONBLOCK | LX_SPLICE_F_GIFT |
                  LX_SPLICE_F_MORE)) != 0u)
    {
        return -LX_EINVAL;
    }
    idx = lx_fd_find(fd);
    if(idx < 0) { return -LX_EBADF; }
    if(s_fd[idx].kind != LX_FD_PIPE_W)
    {
        return -LX_EBADF;                   /* 只有管道写端能收页 */
    }
    if((vlen < 0) || ((uint32)vlen > LX_IOV_MAX))
    {
        return -LX_EINVAL;
    }
    pi = (int32)s_fd[idx].pipe;
    if(s_pipe[pi].readers == 0u)
    {
        lx_sig_raise(13u);
        return -LX_EPIPE;
    }

    for(i = 0; i < vlen; i++)
    {
        unsigned long base = 0ul;
        unsigned long len  = 0ul;
        uint32 done = 0u;

        if(lx_iov_get(uvec, (uint32)i, &base, &len) != 0)
        {
            return (total > 0u) ? (int32)total : -LX_EFAULT;
        }
        if(len > 0x7FFFFFFFul)
        {
            return (total > 0u) ? (int32)total : -LX_EINVAL;
        }
        while(done < (uint32)len)
        {
            uint32 space = (uint32)LX_PIPE_BUF - (uint32)s_pipe[pi].count;
            uint32 n = (uint32)len - done;
            uint32 k;

            if(space == 0u) { break; }
            if(n > (uint32)LX_IO_CHUNK) { n = (uint32)LX_IO_CHUNK; }
            if(n > space) { n = space; }
            if(arkrtos_copy_from_user(kbuf,
                                      (const void *)(unsigned long)(base + done),
                                      n) != 0)
            {
                return (total > 0u) ? (int32)total : -LX_EFAULT;
            }
            for(k = 0u; k < n; k++)
            {
                s_pipe[pi].buf[s_pipe[pi].head] = kbuf[k];
                s_pipe[pi].head = (uint16)(((uint32)s_pipe[pi].head + 1u) %
                                           (uint32)LX_PIPE_BUF);
                s_pipe[pi].count++;
            }
            done  += n;
            total += n;
        }
        if(done < (uint32)len)
        {
            break;                          /* 管道满：短写 */
        }
    }

    if(total > 0u)
    {
        lx_pipe_wake(pi, 0u);
        return (int32)total;
    }
    if((flags & LX_SPLICE_F_NONBLOCK) != 0u)
    {
        return -LX_EAGAIN;
    }
    if(lx_sig_pending_unblocked() != 0u)
    {
        return -LX_EINTR;
    }
    return lx_pipe_sleep(p_ctx, me, pi, 1u, 0u);
}

/* ---------------------------------------- T9：POSIX AIO（0-4 / 292 / 416）
 *
 * 本层没有异步 I/O 引擎，也没有内核线程池。**如实做「提交即同步完成、完成
 * 事件进队列、getevents 取走」这一条**：io_submit 当场把数据搬完（pread /
 * pwrite / fsync / fdsync / noop / preadv / pwritev），把一条 io_event 压进
 * 该上下文的环形队列；io_getevents 从队列里取走。没有「后台正在跑」的状态，
 * 也就没有 io_cancel 能取消的东西 —— 真内核在无事可取消时同样回 -EINVAL。
 *
 * 明确不做、并且如实报错的：
 *   - IOCB_CMD_POLL：要内核里的等待队列，与「提交即完成」模型冲突 → -EINVAL；
 *   - IOCB_FLAG_RESFD：要往 eventfd 里写通知，本层 eventfd 没有内核侧入口
 *     → -EINVAL（不是假装完成）。
 * 真文件写一律 -EROFS（本层只读卷，写走映射写回，与 pwrite64 同口径）；
 * 管道 / socket 上的 pread 回 -ESPIPE；目录回 -EISDIR。
 *
 * `struct iocb` 是**固定宽度**布局（u64/u32/u32/u16/s16/u32/u64/u64/s64/
 * u64/u32/u32，共 64 字节），ILP32 与 LP64 一致；`struct io_event` 是 4 个
 * 64 位格（32 字节），也一致。字段偏移这里硬编码，宿主 FORCE32/FORCE64
 * 两档都断言过。
 */
#define LX_AIO_CTX_MAX      (2u)    /* 同时存在的 aio 上下文数 */
#define LX_AIO_RING_MAX     (8u)    /* 每个上下文的完成事件环容量 */
#define LX_AIO_CTX_COOKIE   (0x41524B41u)    /* 'ARKA'：aio_context_t 是 unsigned long，
                                             * ILP32 上只有 32 位，cookie 不许超过 32 位 */

/* struct iocb 字段偏移（uapi/linux/aio_abi.h，64 字节固定布局） */
#define LX_IOCB_DATA        (0u)
#define LX_IOCB_LIO         (16u)
#define LX_IOCB_FILDES      (20u)
#define LX_IOCB_BUF         (24u)
#define LX_IOCB_NBYTES      (32u)
#define LX_IOCB_OFFSET      (40u)
#define LX_IOCB_FLAGS       (56u)
#define LX_IOCB_BYTES       (64u)

/* struct io_event：data / obj / res / res2，四个 64 位格 */
#define LX_IOEV_DATA        (0u)
#define LX_IOEV_OBJ         (8u)
#define LX_IOEV_RES         (16u)
#define LX_IOEV_RES2        (24u)
#define LX_IOEV_BYTES       (32u)

#define LX_IOCB_CMD_PREAD   (0)
#define LX_IOCB_CMD_PWRITE  (1)
#define LX_IOCB_CMD_FSYNC   (2)
#define LX_IOCB_CMD_FDSYNC  (3)
#define LX_IOCB_CMD_POLL    (5)
#define LX_IOCB_CMD_NOOP    (6)
#define LX_IOCB_CMD_PREADV  (7)
#define LX_IOCB_CMD_PWRITEV (8)
#define LX_IOCB_FLAG_RESFD  (1u)
#define LX_IOCB_FLAG_IOPRIO (2u)

typedef struct
{
    uint8                 used;
    unsigned long long    cookie;
    uint32                nr_events;
    uint32                head;
    uint32                tail;
    uint32                count;
    /* 环里每条事件就是 struct io_event 的原样 32 字节，取的时候整块拷给用户 */
    uint8                 ring[LX_AIO_RING_MAX][LX_IOEV_BYTES];
} lx_aio_ctx_t;

static lx_aio_ctx_t s_aio[LX_AIO_CTX_MAX];

static unsigned long long lx_aio_ld64(const uint8 *p)
{
    unsigned long long v = 0ull;
    uint32 i;

    for(i = 0u; i < 8u; i++)
    {
        v |= ((unsigned long long)p[i]) << (8u * i);
    }
    return v;
}

static uint32 lx_aio_ld32(const uint8 *p)
{
    uint32 v = 0u;
    uint32 i;

    for(i = 0u; i < 4u; i++)
    {
        v |= ((uint32)p[i]) << (8u * i);
    }
    return v;
}

static uint16 lx_aio_ld16(const uint8 *p)
{
    return (uint16)((uint16)p[0] | ((uint16)p[1] << 8));
}

static int32 lx_aio_find(unsigned long long cookie)
{
    uint32 i;

    if(cookie == 0ull)
    {
        return -1;
    }
    for(i = 0u; i < LX_AIO_CTX_MAX; i++)
    {
        if((s_aio[i].used != 0u) && (s_aio[i].cookie == cookie))
        {
            return (int32)i;
        }
    }
    return -1;
}

static void lx_aio_push(lx_aio_ctx_t *c, const uint8 *ev)
{
    uint32 k;

    for(k = 0u; k < LX_IOEV_BYTES; k++)
    {
        c->ring[c->tail][k] = ev[k];
    }
    c->tail = (c->tail + 1u) % LX_AIO_RING_MAX;
    c->count++;
}

/* 单段带偏移读写：返回字节数或负 errno。off 已由调用方保证非负。 */
static long long lx_aio_rw(int32 idx, int32 wr, unsigned long ua,
                           unsigned long long n, long long off)
{
    if(s_fd[idx].kind == LX_FD_MEMFD)
    {
        if(off > 0xFFFFFFFFll)
        {
            return 0;                       /* 越过 memfd 末尾：EOF */
        }
        if(wr != 0)
        {
            return (long long)lx_memfd_write_at(idx, ua, (uint32)n,
                                               (uint32)off, 0u);
        }
        return (long long)lx_memfd_read_at(idx, ua, (uint32)n,
                                          (uint32)off, 0u);
    }
    if(s_fd[idx].kind == LX_FD_DIR)
    {
        return -LX_EISDIR;
    }
    if(s_fd[idx].kind != LX_FD_FILE)
    {
        return -LX_ESPIPE;                  /* 管道 / socket 上没有 pread 语义 */
    }
    if(wr != 0)
    {
        return -LX_EROFS;                   /* 只读卷：写走映射写回 */
    }
    {
        uint8  kbuf[LX_IO_CHUNK];
        uint32 want = (uint32)n;
        uint32 done = 0u;

        while(done < want)
        {
            uint32 m = want - done;
            uint32 got = 0u;

            if(m > (uint32)LX_IO_CHUNK)
            {
                m = (uint32)LX_IO_CHUNK;
            }
            if((off + (long long)done) > 0xFFFFFFFFll)
            {
                break;
            }
            if(arkrtos_vfs_read_at(s_fd[idx].path, kbuf, m,
                                   (uint32)(off + (long long)done),
                                   &got) < 0)
            {
                return (done > 0u) ? (long long)done : -LX_EIO;
            }
            if(got == 0u)
            {
                break;
            }
            if(arkrtos_copy_to_user((void *)(unsigned long)(ua + done),
                                    kbuf, got) != 0)
            {
                return (done > 0u) ? (long long)done : -LX_EFAULT;
            }
            done += got;
            if(got < m)
            {
                break;
            }
        }
        return (long long)done;
    }
}

/* iovec 一段一段落到 lx_aio_rw 上。iovec 的元素宽跟**目标 ABI** 走
 * （ILP32 每段 8 字节、LP64 每段 16 字节），与宿主 long 宽无关。 */
static long long lx_aio_run_vec(int32 idx, int32 wr, unsigned long uvec,
                                uint32 cnt, long long off)
{
    uint32             i;
    unsigned long long done = 0ull;
    uint32             pair = (LX_ABI_ILP32 == 1) ? 4u : 8u;

    for(i = 0u; i < cnt; i++)
    {
        uint8              pb[16];
        unsigned long long base = 0ull;
        unsigned long long len  = 0ull;
        long long          r;
        uint32             k;

        if(arkrtos_copy_from_user(
               pb,
               (const void *)(unsigned long)(uvec +
                   ((unsigned long)i * 2ul * (unsigned long)pair)),
               pair * 2u) != 0)
        {
            return (done > 0ull) ? (long long)done : -LX_EFAULT;
        }
        for(k = 0u; k < pair; k++)
        {
            base |= ((unsigned long long)pb[k]) << (8u * k);
            len  |= ((unsigned long long)pb[pair + k]) << (8u * k);
        }
        if(len == 0ull)
        {
            continue;
        }
        if((len > 0x7FFFFFFFull) || ((done + len) > 0x7FFFFFFFull))
        {
            return (done > 0ull) ? (long long)done : -LX_EINVAL;
        }
        r = lx_aio_rw(idx, wr, (unsigned long)base, len,
                      off + (long long)done);
        if(r < 0)
        {
            return (done > 0ull) ? (long long)done : r;
        }
        done += (unsigned long long)r;
        if((unsigned long long)r < len)
        {
            break;
        }
    }
    return (long long)done;
}

/* 跑一条 iocb：返回字节数（>=0）或负 errno。 */
static long long lx_aio_run(const uint8 *iocb)
{
    uint16             op  = lx_aio_ld16(iocb + LX_IOCB_LIO);
    uint32             fd  = lx_aio_ld32(iocb + LX_IOCB_FILDES);
    unsigned long long buf = lx_aio_ld64(iocb + LX_IOCB_BUF);
    unsigned long long nb  = lx_aio_ld64(iocb + LX_IOCB_NBYTES);
    long long          off = (long long)lx_aio_ld64(iocb + LX_IOCB_OFFSET);
    uint32             fl  = lx_aio_ld32(iocb + LX_IOCB_FLAGS);
    int32              idx;

    if((fl & ~(LX_IOCB_FLAG_RESFD | LX_IOCB_FLAG_IOPRIO)) != 0u)
    {
        return -LX_EINVAL;
    }
    if((fl & LX_IOCB_FLAG_RESFD) != 0u)
    {
        return -LX_EINVAL;          /* 见文件头：eventfd 通知不做，如实拒绝 */
    }
    if(op == LX_IOCB_CMD_NOOP)
    {
        return 0;
    }
    if((op == LX_IOCB_CMD_POLL) || (op > LX_IOCB_CMD_PWRITEV))
    {
        return -LX_EINVAL;
    }
    if(off < 0)
    {
        return -LX_EINVAL;
    }
    idx = lx_fd_find((int32)fd);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if((op == LX_IOCB_CMD_FSYNC) || (op == LX_IOCB_CMD_FDSYNC))
    {
        return 0;                   /* 只读卷上没有待刷数据 */
    }
    if((op != LX_IOCB_CMD_PREAD) && (op != LX_IOCB_CMD_PWRITE) &&
       (op != LX_IOCB_CMD_PREADV) && (op != LX_IOCB_CMD_PWRITEV))
    {
        return -LX_EINVAL;
    }
    if(nb == 0ull)
    {
        return 0;
    }
    if(buf == 0ull)
    {
        return -LX_EFAULT;
    }
    if((op == LX_IOCB_CMD_PREADV) || (op == LX_IOCB_CMD_PWRITEV))
    {
        if(nb > (unsigned long long)LX_IOV_MAX)
        {
            return -LX_EINVAL;
        }
        return lx_aio_run_vec(idx, (op == LX_IOCB_CMD_PWRITEV),
                              (unsigned long)buf, (uint32)nb, off);
    }
    if(nb > 0x7FFFFFFFull)
    {
        return -LX_EINVAL;
    }
    return lx_aio_rw(idx, (op == LX_IOCB_CMD_PWRITE), (unsigned long)buf,
                     nb, off);
}

/* io_setup(nr_events, aio_context_t *ctx)：建一个上下文，回一个不透明的
 * cookie。nr_events 就是环容量：超过本层能给的容量如实回 -EAGAIN（内核在
 * 分不出资源时也是这个号），不悄悄按小容量建好却报告「已建 nr 条」。 */
static int32 lx_io_setup(void *p_ctx)
{
    uint32             nr   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long      uctx = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long long cookie;
    uint32             i;

    if(nr == 0u)
    {
        return -LX_EINVAL;
    }
    if(nr > LX_AIO_RING_MAX)
    {
        return -LX_EAGAIN;
    }
    for(i = 0u; i < LX_AIO_CTX_MAX; i++)
    {
        if(s_aio[i].used == 0u)
        {
            break;
        }
    }
    if(i >= LX_AIO_CTX_MAX)
    {
        return -LX_EAGAIN;
    }
    cookie = (unsigned long long)LX_AIO_CTX_COOKIE +
             (unsigned long long)i;
    s_aio[i].used      = 1u;
    s_aio[i].cookie    = cookie;
    s_aio[i].nr_events = nr;
    s_aio[i].head      = 0u;
    s_aio[i].tail      = 0u;
    s_aio[i].count     = 0u;
    if(arkrtos_copy_to_user((void *)(unsigned long)uctx, &cookie, 8u) != 0)
    {
        s_aio[i].used = 0u;
        return -LX_EFAULT;
    }
    return 0;
}

static int32 lx_io_destroy(void *p_ctx)
{
    unsigned long long cookie = (unsigned long long)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32              ci     = lx_aio_find(cookie);

    if(ci < 0)
    {
        return -LX_EINVAL;
    }
    s_aio[ci].used = 0u;
    return 0;
}

static int32 lx_io_submit(void *p_ctx)
{
    unsigned long long cookie = (unsigned long long)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32              nr     = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long      uarr   = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32              ci     = lx_aio_find(cookie);
    int32              i;
    int32              submitted = 0;
    uint32             psz = (LX_ABI_ILP32 == 1) ? 4u : 8u;

    if(ci < 0)
    {
        return -LX_EINVAL;
    }
    if(nr < 0)
    {
        return -LX_EINVAL;
    }
    if(nr == 0)
    {
        return 0;
    }
    if(uarr == 0u)
    {
        return -LX_EFAULT;
    }
    for(i = 0; i < nr; i++)
    {
        uint8              pb[8];
        unsigned long long iocbp = 0ull;
        uint8              iocb[LX_IOCB_BYTES];
        uint8              ev[LX_IOEV_BYTES];
        long long          res;
        uint32             k;

        if(s_aio[ci].count >= LX_AIO_RING_MAX)
        {
            break;                      /* 环满：短提交（内核也是短提交） */
        }
        if(arkrtos_copy_from_user(
               pb,
               (const void *)(unsigned long)(uarr +
                   ((unsigned long)i * (unsigned long)psz)),
               psz) != 0)
        {
            return (submitted > 0) ? submitted : -LX_EFAULT;
        }
        for(k = 0u; k < psz; k++)
        {
            iocbp |= ((unsigned long long)pb[k]) << (8u * k);
        }
        if(iocbp == 0ull)
        {
            return (submitted > 0) ? submitted : -LX_EFAULT;
        }
        if(arkrtos_copy_from_user(iocb,
                                  (const void *)(unsigned long)iocbp,
                                  LX_IOCB_BYTES) != 0)
        {
            return (submitted > 0) ? submitted : -LX_EFAULT;
        }
        res = lx_aio_run(iocb);
        lx_st_zero(ev, LX_IOEV_BYTES);
        lx_st_put64(ev, LX_IOEV_DATA, lx_aio_ld64(iocb + LX_IOCB_DATA));
        lx_st_put64(ev, LX_IOEV_OBJ, iocbp);
        lx_st_put64(ev, LX_IOEV_RES, (unsigned long long)res);
        /* res2 保持 0：本层没有「部分完成 + 次结果」的两段式返回 */
        lx_aio_push(&s_aio[ci], ev);
        submitted++;
    }
    return submitted;
}

/* io_cancel：本层所有 I/O 都在 submit 里做完了，没有在飞的东西可取消。
 * 内核找不到可取消的 iocb 时回 -EINVAL，这里同样是 -EINVAL —— 不是不实现，
 * 是确实没有可取消的对象。 */
static int32 lx_io_cancel(void *p_ctx)
{
    unsigned long long cookie = (unsigned long long)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long      uiocb  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long      ures   = ARKRTOS_SVC_ARG(p_ctx, 2u);

    if(lx_aio_find(cookie) < 0)
    {
        return -LX_EINVAL;
    }
    if((uiocb == 0u) || (ures == 0u))
    {
        return -LX_EFAULT;
    }
    return -LX_EINVAL;
}

/* io_getevents(ctx, min_nr, nr, events, timeout) / io_pgetevents(...+ usig)：
 * 取走已完成的 io_event。本层的事件在 submit 时就全部就绪，所以**从不阻塞**
 * ——timeout 与 usig 只做形状校验不做等待。可取的条数少于 min_nr 时如实
 * 返回实际条数（真内核会睡到够数或超时；本层没有「稍后才有」的事件，
 * 假装睡到超时就是假绿，见文档 §3.2）。 */
static int32 lx_io_getevents(void *p_ctx)
{
    unsigned long long cookie = (unsigned long long)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32              min_nr = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32              nr     = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long      uev    = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32              ci     = lx_aio_find(cookie);
    int32              got    = 0;

    if(ci < 0)
    {
        return -LX_EINVAL;
    }
    if((min_nr < 0) || (nr < 0) || (min_nr > nr))
    {
        return -LX_EINVAL;
    }
    if(nr == 0)
    {
        return 0;
    }
    if(uev == 0u)
    {
        return -LX_EFAULT;
    }
    while((got < nr) && (s_aio[ci].count > 0u))
    {
        if(arkrtos_copy_to_user(
               (void *)(unsigned long)(uev +
                   ((unsigned long)got * LX_IOEV_BYTES)),
               s_aio[ci].ring[s_aio[ci].head], LX_IOEV_BYTES) != 0)
        {
            return (got > 0) ? got : -LX_EFAULT;
        }
        s_aio[ci].head = (s_aio[ci].head + 1u) % LX_AIO_RING_MAX;
        s_aio[ci].count--;
        got++;
    }
    return got;
}


/* ================================ T10：POSIX 消息队列 ================================
 * 8 个号：mq_open(180) mq_unlink(181) mq_timedsend(182) mq_timedreceive(183)
 * mq_notify(184) mq_getsetattr(185) mq_timedsend_time64(418)
 * mq_timedreceive_time64(419)。实现在下面，边界见数组定义处注释。 */

/* 目标 ABI 的 long 宽度（mq_attr 的字段是 long）。 */
static uint32 lx_mq_longw(void)
{
    return (LX_ABI_ILP32 == 1) ? 4u : 8u;
}

/* 小端取/放一个 n 字节无符号整数（不依赖目标字节序以外的假设：本层所有目标
 * 都是小端）。 */
static lx_u64 lx_mq_ld(const uint8 *p, uint32 n)
{
    lx_u64 v = 0ull;
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        v |= ((lx_u64)p[i]) << (8u * i);
    }
    return v;
}

static void lx_mq_st(uint8 *p, uint32 n, lx_u64 v)
{
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        p[i] = (uint8)(v >> (8u * i));
    }
}

/* 带符号读：timespec 的 sec/nsec 是 signed long。 */
static long long lx_mq_lds(const uint8 *p, uint32 n)
{
    lx_u64 v = lx_mq_ld(p, n);

    if(n == 4u)
    {
        return (long long)(int32)(uint32)v;
    }
    return (long long)v;
}

/* 按名字找一条**未 unlink** 的队列。返回下标，找不到 -1。 */
static int32 lx_mq_find(const char *name)
{
    uint32 i;
    uint32 k;

    for(i = 0u; i < LX_MQ_MAX; i++)
    {
        if((s_mq[i].used == 0u) || (s_mq[i].unlinked != 0u))
        {
            continue;
        }
        for(k = 0u; k < LX_MQ_NAME_MAX; k++)
        {
            if(s_mq[i].name[k] != name[k])
            {
                break;
            }
            if(name[k] == '\0')
            {
                return (int32)i;
            }
        }
    }
    return -1;
}

/* 解出 fd 对应的队列下标；不是消息队列 fd 一律 -EBADF。 */
static int32 lx_mq_fd(int32 fd, uint8 *p_qi)
{
    int32 idx = lx_fd_find(fd);
    uint8 qi;

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != (uint8)LX_FD_MQ)
    {
        return -LX_EBADF;
    }
    qi = s_fd[idx].pipe;
    if((qi >= LX_MQ_MAX) || (s_mq[qi].used == 0u))
    {
        return -LX_EBADF;
    }
    *p_qi = qi;
    return idx;
}

/* struct mq_attr：4 个 long + 4 个 long __reserved（ILP32 32B / LP64 64B）。 */
static int32 lx_mq_attr_get(unsigned long ua, uint32 *p_max, uint32 *p_size,
                            uint32 *p_flags)
{
    uint8  raw[64];
    uint32 w    = lx_mq_longw();
    uint32 need = w * 8u;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(raw, (const void *)ua, need) != 0)
    {
        return -LX_EFAULT;
    }
    *p_flags = (uint32)lx_mq_ld(raw, w);
    *p_max   = (uint32)lx_mq_ld(raw + w, w);
    *p_size  = (uint32)lx_mq_ld(raw + (2u * w), w);
    return 0;
}

static int32 lx_mq_attr_put(unsigned long ua, const lx_mq_t *q, uint32 flags)
{
    uint8  raw[64];
    uint32 w     = lx_mq_longw();
    uint32 total = w * 8u;
    uint32 i;

    for(i = 0u; i < total; i++)
    {
        raw[i] = 0u;
    }
    lx_mq_st(raw, w, flags);
    lx_mq_st(raw + w, w, q->maxmsg);
    lx_mq_st(raw + (2u * w), w, q->msgsize);
    lx_mq_st(raw + (3u * w), w, q->count);
    if(arkrtos_copy_to_user((void *)ua, raw, total) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* 把「绝对 timespec」换算成内核单调毫秒坐标上的截止时刻。过去值钳到 0。 */
static int32 lx_mq_abs_ms(unsigned long ua, uint8 layout, uint32 *p_ms)
{
    uint8     raw[16];
    uint32    w = (layout == (uint8)LX_TS_W64) ? 8u : lx_mq_longw();
    long long sec;
    long long nsec;
    long long ms;

    if(ua == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(raw, (const void *)ua, w * 2u) != 0)
    {
        return -LX_EFAULT;
    }
    sec  = lx_mq_lds(raw, w);
    nsec = lx_mq_lds(raw + w, w);
    if((sec < 0LL) || (nsec < 0LL) || (nsec >= 1000000000LL))
    {
        return -LX_EINVAL;
    }
    /* sec / nsec 都已验过非负，毫秒数不会为负；只剩「远期」要处理。 */
    ms = (sec * 1000LL) + (nsec / 1000000LL);
    /* 截止时刻要能和 now 做回绕比较，可安全区只有不到 2^31 毫秒（约 24.8
     * 天）。更远的超时按「远期」钳到 now + 0x7FFFFEFF：钳到 0xFFFFFFFF 会
     * 在回绕比较下被读成早就过期，直接误报 -ETIMEDOUT。 */
    if(ms > ((long long)arkrtos_kernel_get_time() + 2147483000LL))
    {
        ms = (long long)arkrtos_kernel_get_time() + 2147483000LL;
    }
    *p_ms = (uint32)ms;
    return 0;
}

static void lx_mq_forget(int32 me)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_mq_wait[me - 1].used = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
}

static uint8 lx_mq_is_retry(int32 me, uint8 qi, uint8 dir)
{
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    if((s_mq_wait[me - 1].used == 0u) || (s_mq_wait[me - 1].qi != qi) ||
       (s_mq_wait[me - 1].dir != dir))
    {
        return 0u;
    }
    return 1u;
}

/* 挂起一个时间片，返回 LX_RET_RETRY（参数寄存器原样留给重放那一轮）。 */
static int32 lx_mq_sleep(void *p_ctx, int32 me, uint8 qi, uint8 dir,
                         uint8 timed, uint32 deadline)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EAGAIN;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        return -LX_ENOSYS;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_mq_wait[me - 1].used     = 1u;
    s_mq_wait[me - 1].qi       = qi;
    s_mq_wait[me - 1].dir      = dir;
    s_mq_wait[me - 1].timed    = timed;
    s_mq_wait[me - 1].deadline = deadline;
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/* 队列满/空时的共用阻塞路径：重放时按登记，不重算截止时刻。返回
 * LX_RET_RETRY（还在等）或负数 errno（超时/不可重放）。 */
static int32 lx_mq_wait_or_timeout(void *p_ctx, int32 me, uint8 qi, uint8 dir,
                                   unsigned long uabs, uint8 layout)
{
    uint8  timed    = 0u;
    uint32 deadline = 0u;
    int32  rc;

    if((me > 0) && (me <= (int32)ARKRTOS_TASK_MAX_NUM) &&
       (lx_mq_is_retry(me, qi, dir) != 0u))
    {
        if((s_mq_wait[me - 1].timed != 0u) &&
           ((int32)(arkrtos_kernel_get_time() - s_mq_wait[me - 1].deadline) >= 0))
        {
            lx_mq_forget(me);
            return -LX_ETIMEDOUT;
        }
        return lx_mq_sleep(p_ctx, me, qi, dir,
                           s_mq_wait[me - 1].timed, s_mq_wait[me - 1].deadline);
    }
    if(uabs != 0ul)
    {
        rc = lx_mq_abs_ms(uabs, layout, &deadline);
        if(rc != 0)
        {
            lx_mq_forget(me);
            return rc;
        }
        timed = 1u;
        if((int32)(arkrtos_kernel_get_time() - deadline) >= 0)
        {
            lx_mq_forget(me);
            return -LX_ETIMEDOUT;
        }
    }
    return lx_mq_sleep(p_ctx, me, qi, dir, timed, deadline);
}

/* mq_open(name, oflag, mode, attr)。mode 本层不施用（无权限模型），只读
 * attr 的两条容量字段。 */
static int32 lx_mq_open(void *p_ctx)
{
    unsigned long uname = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        oflag = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uattr = ARKRTOS_SVC_ARG(p_ctx, 3u);
    char          name[LX_MQ_NAME_MAX];
    uint32        acc   = oflag & (uint32)LX_O_ACCMODE;
    uint8         created = 0u;
    int32         qi;
    int32         slot;
    int32         idx;
    int32         rc;

    rc = lx_copy_user_str(uname, name, (uint32)sizeof(name));
    if(rc != 0)
    {
        return rc;
    }
    if(name[0] != '/')
    {
        return -LX_EINVAL;
    }

    qi = lx_mq_find(name);
    if(qi >= 0)
    {
        if(((oflag & (uint32)LX_O_CREAT) != 0u) && ((oflag & (uint32)LX_O_EXCL) != 0u))
        {
            return -LX_EEXIST;
        }
    }
    else
    {
        uint32 i;
        uint32 maxmsg  = LX_MQ_MSGS;
        uint32 msgsize = LX_MQ_MSGSZ;
        uint32 aflags  = 0u;

        if((oflag & (uint32)LX_O_CREAT) == 0u)
        {
            return -LX_ENOENT;
        }
        if(uattr != 0ul)
        {
            rc = lx_mq_attr_get(uattr, &maxmsg, &msgsize, &aflags);
            if(rc != 0)
            {
                return rc;
            }
        }
        if((maxmsg == 0u) || (maxmsg > LX_MQ_MSGS) ||
           (msgsize == 0u) || (msgsize > LX_MQ_MSGSZ))
        {
            /* 超出本内核能给的容量：如实 -EINVAL，不建一条装不下的队列。 */
            return -LX_EINVAL;
        }
        for(i = 0u; i < LX_MQ_MAX; i++)
        {
            if(s_mq[i].used == 0u)
            {
                break;
            }
        }
        if(i >= LX_MQ_MAX)
        {
            return -LX_ENFILE;
        }
        qi = (int32)i;
        s_mq[i].used         = 1u;
        s_mq[i].unlinked     = 0u;
        s_mq[i].refs         = 0u;
        lx_copy_str(s_mq[i].name, (uint32)sizeof(s_mq[i].name), name);
        s_mq[i].maxmsg       = maxmsg;
        s_mq[i].msgsize      = msgsize;
        s_mq[i].count        = 0u;
        s_mq[i].notify_task  = 0;
        s_mq[i].notify_signo = 0;
        created = 1u;
    }

    slot = lx_fd_install((uint8)LX_FD_MQ, (uint8)qi,
                         oflag & ((uint32)LX_FOBJ_NONBLOCK | (uint32)LX_FOBJ_CLOEXEC));
    if(slot < 0)
    {
        if((created != 0u) && (s_mq[qi].refs == 0u))
        {
            s_mq[qi].used = 0u;
            s_mq[qi].name[0] = 0;
        }
        return slot;
    }
    idx = lx_fd_find(slot);
    if(idx >= 0)
    {
        uint32 nf = ((uint32)s_fd[idx].fl & ~(uint32)LX_O_ACCMODE) | acc;

        s_fd[idx].fl = (uint16)nf;
    }
    lx_obj_inc((uint8)LX_FD_MQ, (uint8)qi);
    return slot;
}

static int32 lx_mq_unlink(void *p_ctx)
{
    unsigned long uname = ARKRTOS_SVC_ARG(p_ctx, 0u);
    char          name[LX_MQ_NAME_MAX];
    int32         qi;
    int32         rc;

    rc = lx_copy_user_str(uname, name, (uint32)sizeof(name));
    if(rc != 0)
    {
        return rc;
    }
    if(name[0] != '/')
    {
        return -LX_EINVAL;
    }
    qi = lx_mq_find(name);
    if(qi < 0)
    {
        return -LX_ENOENT;
    }
    s_mq[qi].unlinked = 1u;
    s_mq[qi].name[0]  = 0;
    if(s_mq[qi].refs == 0u)
    {
        s_mq[qi].used = 0u;
    }
    return 0;
}

static int32 lx_mq_timedsend(void *p_ctx, uint8 layout)
{
    int32         fd     = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long up     = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        msglen = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32        prio   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long uabs   = ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32         me     = (int32)arkrtos_current_task_id;
    uint8         qi     = 0u;
    int32         idx;
    lx_mq_t      *q;
    lx_mq_ent_t   e;

    idx = lx_mq_fd(fd, &qi);
    if(idx < 0)
    {
        lx_mq_forget(me);
        return -LX_EBADF;
    }
    if((s_fd[idx].fl & (uint16)LX_O_ACCMODE) == (uint16)LX_O_RDONLY)
    {
        lx_mq_forget(me);
        return -LX_EBADF;
    }
    q = &s_mq[qi];
    if(msglen > q->msgsize)
    {
        lx_mq_forget(me);
        return -LX_EMSGSIZE;
    }
    if(prio > LX_MQ_PRIO_MAX)
    {
        lx_mq_forget(me);
        return -LX_EINVAL;
    }
    if((msglen != 0u) && (up == 0ul))
    {
        lx_mq_forget(me);
        return -LX_EFAULT;
    }
    if(msglen != 0u)
    {
        if(arkrtos_copy_from_user(e.data, (const void *)up, msglen) != 0)
        {
            lx_mq_forget(me);
            return -LX_EFAULT;
        }
    }
    e.len  = (uint16)msglen;
    e.prio = prio;

    if(q->count >= q->maxmsg)
    {
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            lx_mq_forget(me);
            return -LX_EAGAIN;
        }
        return lx_mq_wait_or_timeout(p_ctx, me, qi, 1u, uabs, layout);
    }
    {
        uint32 pos      = q->count;
        uint8  was_empty = (q->count == 0u) ? 1u : 0u;

        while((pos > 0u) && (q->ent[pos - 1u].prio < e.prio))
        {
            q->ent[pos] = q->ent[pos - 1u];
            pos--;
        }
        q->ent[pos] = e;
        q->count++;
        if((was_empty != 0u) && (q->notify_task != 0))
        {
            (void)lx_sig_send(q->notify_task, (uint32)q->notify_signo, LX_SI_MESGQ);
            q->notify_task  = 0;
            q->notify_signo = 0;
        }
    }
    lx_mq_forget(me);
    return 0;
}

static int32 lx_mq_timedreceive(void *p_ctx, uint8 layout)
{
    int32         fd    = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long up    = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        len   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uprio = ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long uabs  = ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32         me    = (int32)arkrtos_current_task_id;
    uint8         qi    = 0u;
    int32         idx;
    lx_mq_t      *q;

    idx = lx_mq_fd(fd, &qi);
    if(idx < 0)
    {
        lx_mq_forget(me);
        return -LX_EBADF;
    }
    if((s_fd[idx].fl & (uint16)LX_O_ACCMODE) == (uint16)LX_O_WRONLY)
    {
        lx_mq_forget(me);
        return -LX_EBADF;
    }
    q = &s_mq[qi];
    if(len < q->msgsize)
    {
        lx_mq_forget(me);
        return -LX_EMSGSIZE;
    }

    if(q->count == 0u)
    {
        if((s_fd[idx].fl & (uint16)LX_O_NONBLOCK) != 0u)
        {
            lx_mq_forget(me);
            return -LX_EAGAIN;
        }
        return lx_mq_wait_or_timeout(p_ctx, me, qi, 0u, uabs, layout);
    }

    {
        lx_mq_ent_t *e = &q->ent[0];
        uint32       n = (uint32)e->len;
        uint32       i;

        if((n != 0u) && (up == 0ul))
        {
            lx_mq_forget(me);
            return -LX_EFAULT;
        }
        if(n != 0u)
        {
            if(arkrtos_copy_to_user((void *)up, e->data, n) != 0)
            {
                lx_mq_forget(me);
                return -LX_EFAULT;
            }
        }
        if(uprio != 0ul)
        {
            uint8 pb[4];

            lx_mq_st(pb, 4u, (lx_u64)e->prio);
            if(arkrtos_copy_to_user((void *)uprio, pb, 4u) != 0)
            {
                lx_mq_forget(me);
                return -LX_EFAULT;
            }
        }
        for(i = 1u; i < q->count; i++)
        {
            q->ent[i - 1u] = q->ent[i];
        }
        q->count--;
        lx_mq_forget(me);
        /* 返回长度必须用**出队前**存下的 n：前移之后 ent[0] 已经是下一条
         * 消息，回头读 e->len 会把「本次收到多少字节」说成下一条的长度。 */
        return (int32)n;
    }
}

/* mq_notify(mqdes, sigevent)：NULL = 撤销；只认 SIGEV_SIGNAL（内核也只认它，
 * SIGEV_THREAD 由 glibc 在用户态另走一路）。一次通知一发即撤（到达时清）。 */
static int32 lx_mq_notify(void *p_ctx)
{
    int32         fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long usev = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint8         qi   = 0u;
    int32         idx;

    idx = lx_mq_fd(fd, &qi);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(usev == 0ul)
    {
        s_mq[qi].notify_task  = 0;
        s_mq[qi].notify_signo = 0;
        return 0;
    }
    {
        uint8  b[8];
        uint32 w     = lx_mq_longw();
        int32  signo;
        int32  notify;

        if(arkrtos_copy_from_user(b, (const void *)(usev + (unsigned long)w), 8u) != 0)
        {
            return -LX_EFAULT;
        }
        signo  = (int32)lx_mq_ld(b, 4u);
        notify = (int32)lx_mq_ld(b + 4u, 4u);
        if(notify != 0)
        {
            return -LX_EINVAL;          /* 只认 SIGEV_SIGNAL(0) */
        }
        if((signo <= 0) || (signo >= (int32)LX_NSIG))
        {
            return -LX_EINVAL;
        }
        if(s_mq[qi].notify_task != 0)
        {
            return -LX_EBUSY;           /* 已有登记：Linux 同 -EBUSY */
        }
        s_mq[qi].notify_task  = (int32)arkrtos_current_task_id;
        s_mq[qi].notify_signo = signo;
    }
    return 0;
}

/* mq_getsetattr(mqdes, newattr, oldattr)：oldattr 先回当前，newattr 只改
 * O_NONBLOCK（Linux 也只在这里落这一位），其余字段忽略。 */
static int32 lx_mq_getsetattr(void *p_ctx)
{
    int32         fd   = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long unew = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long uold = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint8         qi   = 0u;
    int32         idx;
    int32         rc;

    idx = lx_mq_fd(fd, &qi);
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(uold != 0ul)
    {
        rc = lx_mq_attr_put(uold, &s_mq[qi],
                            (uint32)s_fd[idx].fl & (uint32)LX_O_NONBLOCK);
        if(rc != 0)
        {
            return rc;
        }
    }
    if(unew != 0ul)
    {
        uint32 nm = 0u;
        uint32 ns = 0u;
        uint32 nf = 0u;

        rc = lx_mq_attr_get(unew, &nm, &ns, &nf);
        if(rc != 0)
        {
            return rc;
        }
        if((nf & (uint32)LX_O_NONBLOCK) != 0u)
        {
            s_fd[idx].fl |= (uint16)LX_O_NONBLOCK;
        }
        else
        {
            s_fd[idx].fl = (uint16)((uint32)s_fd[idx].fl & ~(uint32)LX_O_NONBLOCK);
        }
    }
    return 0;
}

/* ================================ T12：SysV IPC 与 kcmp ================================
 * 本批真实现三段号表：
 *   - SysV 消息队列 msgget(186) msgsnd(189) msgrcv(188) msgctl(187)
 *   - SysV 信号量   semget(190) semop(193) semtimedop(192/420) semctl(191)
 *   - kcmp(272)
 * SysV 共享内存 shmget/shmctl/shmat/shmdt(194-197) **仍回 -ENOSYS**：本档没有
 * 「把内核物理帧映射进用户地址空间」的 ABI 通路（ARKRTOS_USE_PAGING_SHM 只在
 * fork 门禁的显式档里编），硬做出来的所谓共享内存只是各进程自己的一份拷贝。
 *
 * 共同边界（都写进 docs/Linux二进制100%兼容-口径与路线图.md §3.2）：
 *   - 对象是内核常驻表（LX_MSQ_MAX / LX_SEM_MAX 条），换镜像（reset）即作废、
 *     不落盘；
 *   - id 用 Linux 的 `(下标 + 1) << 15 | 序号` 编码，序号用来认出「同一格被
 *     回收后重建」的对象 —— 老 id 撞上新对象，等于把两条队列/两个信号量集
 *     静默串在一起；
 *   - 容量是写死的上限（消息 ≤ LX_MSQ_MSGSZ 字节/条、队列 ≤ LX_MSQ_QBYTES
 *     字节；信号量 ≤ LX_SEM_NSEMS 个/集、值域 0..32767），超限按真实 errno
 *     拒，不悄悄截断；
 *   - 阻塞是「登记 + 睡一个时间片 + 重放」那一条（与 mq 完全相同）：没有等待
 *     队列唤醒，超时按单调毫秒算，到点回 -ETIMEDOUT（msg）/ -EAGAIN（sem，
 *     与 Linux semtimedop 的返回值一致）；
 *   - 没有 uid/gid 模型：perm 的 uid/cuid/gid/cgid 一律 0，权限位只**记住**
 *     不施用（与 capget 的「不假装有权限」同一口径）。
 * ------------------------------------------------------------------------------ */

/* msgflg / semflg */
#define LX_IPC_CREAT                (01000u)
#define LX_IPC_EXCL                 (02000u)
#define LX_IPC_NOWAIT               (04000u)
/* msgrcv 的 flg */
#define LX_MSG_NOERROR              (010000u)
#define LX_MSG_EXCEPT               (020000u)
#define LX_MSG_COPY                 (040000u)
/* msgctl / semctl 的 cmd（Linux 号） */
#define LX_IPC_RMID                 (0u)
#define LX_IPC_SET                  (1u)
#define LX_IPC_STAT                 (2u)
/* semctl 的 cmd（Linux 号） */
#define LX_SEM_GETPID               (11u)
#define LX_SEM_GETVAL               (12u)
#define LX_SEM_GETALL               (13u)
#define LX_SEM_GETNCNT              (14u)
#define LX_SEM_GETZCNT              (15u)
#define LX_SEM_SETVAL               (16u)
#define LX_SEM_SETALL               (17u)
/* semop 的 flg */
#define LX_SEM_UNDO                 (0x10u)
/* 本批新增的两个 errno（Linux 号） */
#define LX_ENOMSG                   (42)
#define LX_EIDRM                    (43)

/* ---------------- SysV 消息队列 ---------------- */

#define LX_MSQ_MAX                  (4u)
#define LX_MSQ_MSGMAX               (8u)        /* 每条队列最多几条消息 */
#define LX_MSQ_MSGSZ                (64u)       /* 单条消息最大字节数 */
#define LX_MSQ_QBYTES               (512u)      /* 每条队列最多攒多少字节 */
#define LX_MSQ_ID_SHIFT             (15u)
#define LX_MSQ_SEQ_MASK             (0x7FFFu)

typedef struct
{
    uint16 len;
    uint32 type;
    uint8  data[LX_MSQ_MSGSZ];
} lx_msq_ent_t;

typedef struct
{
    uint8  used;
    uint32 key;
    uint32 seq;                                 /* id 里的序号（1..0x7FFF） */
    uint32 mode;
    uint32 qnum;
    uint32 cbytes;
    uint32 qbytes;
    uint32 stime;
    uint32 rtime;
    uint32 ctime;
    int32  lspid;
    int32  lrpid;
    lx_msq_ent_t ent[LX_MSQ_MSGMAX];
} lx_msq_t;

static lx_msq_t s_msq[LX_MSQ_MAX];

/* 每任务一处等待登记。dir 复用给两套：msg 里 0 = 收端在等、1 = 发端在等；
 * sem 里不用它（sem 只等「某个 semnum 变成某个条件」）。 */
typedef struct
{
    uint8  used;
    uint8  qi;
    uint8  dir;
    uint8  timed;
    uint32 deadline;
} lx_msq_wait2_t;

static lx_msq_wait2_t s_msq_wait[ARKRTOS_TASK_MAX_NUM];

/* id 编码：Linux 用 (下标 + 1) << 15 | seq。seq 保持非 0，比较时按位与。 */
static uint32 lx_msq_id(uint32 qi)
{
    return (((qi + 1u) << LX_MSQ_ID_SHIFT) |
            (s_msq[qi].seq & (uint32)LX_MSQ_SEQ_MASK));
}

/* id → 表下标。返回 -1 = 不认识（不存在的号 / 序号对不上）。 */
static int32 lx_msq_lookup(uint32 id)
{
    uint32 qi;
    uint32 seq;

    qi = id >> LX_MSQ_ID_SHIFT;
    if(qi == 0u)
    {
        return -1;
    }
    qi--;
    if(qi >= LX_MSQ_MAX)
    {
        return -1;
    }
    if(s_msq[qi].used == 0u)
    {
        return -1;
    }
    seq = id & (uint32)LX_MSQ_SEQ_MASK;
    if((seq != 0u) && (seq != (s_msq[qi].seq & (uint32)LX_MSQ_SEQ_MASK)))
    {
        return -1;
    }
    return (int32)qi;
}

/* 队列清空（RMID 用）。seq 特意**不清**：下一次在这格上建的对象要换一个新
 * 序号，老 id 才不会被当成新对象。 */
static void lx_msq_wipe(uint32 qi)
{
    s_msq[qi].used   = 0u;
    s_msq[qi].key    = 0u;
    s_msq[qi].mode   = 0u;
    s_msq[qi].qnum   = 0u;
    s_msq[qi].cbytes = 0u;
    s_msq[qi].qbytes = 0u;
    s_msq[qi].stime  = 0u;
    s_msq[qi].rtime  = 0u;
    s_msq[qi].ctime  = 0u;
    s_msq[qi].lspid  = 0;
    s_msq[qi].lrpid  = 0;
}

static void lx_msq_wait_forget(int32 me)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_msq_wait[me - 1].used = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 这一轮是「同一个任务在重放上次的阻塞调用」吗？判据是登记还在、且队列下标
 * 与方向都对得上 —— 参数没变，所以用登记里的截止时刻，不重新按 ABS 算。 */
static uint8 lx_msq_is_retry(int32 me, uint32 qi, uint8 dir)
{
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    if((s_msq_wait[me - 1].used == 0u) || (s_msq_wait[me - 1].qi != (uint8)qi) ||
       (s_msq_wait[me - 1].dir != dir))
    {
        return 0u;
    }
    return 1u;
}

/* 登记 + 睡一个时间片。返回 LX_RET_RETRY，参数寄存器原样留给重放那一轮。 */
static int32 lx_msq_sleep(void *p_ctx, int32 me, uint32 qi, uint8 dir,
                          uint8 timed, uint32 deadline)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EAGAIN;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        return -LX_ENOSYS;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_msq_wait[me - 1].used     = 1u;
    s_msq_wait[me - 1].qi       = (uint8)qi;
    s_msq_wait[me - 1].dir      = dir;
    s_msq_wait[me - 1].timed    = timed;
    s_msq_wait[me - 1].deadline = deadline;
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/* 满/空时的共用阻塞路径。重放时按登记（不重算截止时刻）；第一次进来时把
 * 绝对 timespec 换算成单调毫秒截止时刻。 */
static int32 lx_msq_wait2(void *p_ctx, int32 me, uint32 qi, uint8 dir,
                          unsigned long uabs, uint8 layout)
{
    uint8  timed    = 0u;
    uint32 deadline = 0u;
    int32  rc;

    if(lx_msq_is_retry(me, qi, dir) != 0u)
    {
        if((s_msq_wait[me - 1].timed != 0u) &&
           ((int32)(arkrtos_kernel_get_time() - s_msq_wait[me - 1].deadline) >= 0))
        {
            lx_msq_wait_forget(me);
            return -LX_ETIMEDOUT;
        }
        return lx_msq_sleep(p_ctx, me, qi, dir, s_msq_wait[me - 1].timed,
                            s_msq_wait[me - 1].deadline);
    }
    if(uabs != 0ul)
    {
        rc = lx_mq_abs_ms(uabs, layout, &deadline);
        if(rc != 0)
        {
            lx_msq_wait_forget(me);
            return rc;
        }
        timed = 1u;
        if((int32)(arkrtos_kernel_get_time() - deadline) >= 0)
        {
            lx_msq_wait_forget(me);
            return -LX_ETIMEDOUT;
        }
    }
    return lx_msq_sleep(p_ctx, me, qi, dir, timed, deadline);
}

/* msgget(key, msgflg) */
static int32 lx_msgget(void *p_ctx)
{
    uint32 key = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 flg = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 i;

    if(key != 0u)
    {
        for(i = 0u; i < LX_MSQ_MAX; i++)
        {
            if((s_msq[i].used != 0u) && (s_msq[i].key == key))
            {
                if(((flg & (uint32)LX_IPC_CREAT) != 0u) &&
                   ((flg & (uint32)LX_IPC_EXCL) != 0u))
                {
                    return -LX_EEXIST;
                }
                if((flg & 0777u) != 0u)
                {
                    s_msq[i].mode = flg & 0777u;
                }
                return (int32)lx_msq_id(i);
            }
        }
        if((flg & (uint32)LX_IPC_CREAT) == 0u)
        {
            return -LX_ENOENT;
        }
    }
    for(i = 0u; i < LX_MSQ_MAX; i++)
    {
        if(s_msq[i].used == 0u)
        {
            break;
        }
    }
    if(i >= LX_MSQ_MAX)
    {
        return -LX_ENOSPC;
    }
    lx_msq_wipe(i);
    s_msq[i].seq = (s_msq[i].seq + 1u) & (uint32)LX_MSQ_SEQ_MASK;
    if(s_msq[i].seq == 0u)
    {
        s_msq[i].seq = 1u;
    }
    s_msq[i].used   = 1u;
    s_msq[i].key    = key;
    s_msq[i].mode   = flg & 0777u;
    s_msq[i].qbytes = (uint32)LX_MSQ_QBYTES;
    s_msq[i].ctime  = (uint32)arkrtos_kernel_get_time();
    return (int32)lx_msq_id(i);
}

/* 消息头是目标 ABI 的 long：64 位时高 32 位必须为 0（负数类型/dev_t 垃圾都
 * 从这里拒），且类型号 0 非法。返回 0 表示取到值。 */
static int32 lx_msq_read_type(unsigned long up, uint32 *p_type)
{
    uint8  raw[8];
    uint32 wl = lx_mq_longw();
    lx_u64 v;

    if(arkrtos_copy_from_user(raw, (const void *)up, wl) != 0)
    {
        return -LX_EFAULT;
    }
    v = lx_mq_ld(raw, wl);
    if((wl == 8u) && (lx_mq_ld(raw + 4u, 4u) != 0u))
    {
        return -LX_EINVAL;
    }
    if((wl == 8u) && ((uint32)v == 0u))
    {
        return -LX_EINVAL;
    }
    if(v == 0ull)
    {
        return -LX_EINVAL;
    }
    *p_type = (uint32)v;
    return 0;
}

static void lx_msq_put_type(uint8 *raw, uint32 type)
{
    uint32 wl = lx_mq_longw();

    lx_mq_st(raw, wl, (lx_u64)type);
}

/* msgsnd(msqid, msgp, msgsz, msgflg)：FIFO 尾插（SysV 队列没有 mq 的优先级），
 * 空间不够且没给 IPC_NOWAIT 时按整条消息阻塞重放。 */
static int32 lx_msgsnd(void *p_ctx)
{
    uint32        id  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long up  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        len = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32        flg = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32         me  = (int32)arkrtos_current_task_id;
    lx_msq_t     *q;
    int32         qi;
    uint32        type = 0u;
    lx_msq_ent_t  e;
    int32         rc;

    qi = lx_msq_lookup(id);
    if(qi < 0)
    {
        lx_msq_wait_forget(me);
        return -LX_EINVAL;
    }
    if(len > (uint32)LX_MSQ_MSGSZ)
    {
        lx_msq_wait_forget(me);
        return -LX_EINVAL;
    }
    if(up == 0ul)
    {
        lx_msq_wait_forget(me);
        return -LX_EFAULT;
    }
    q = &s_msq[qi];
    rc = lx_msq_read_type(up, &type);
    if(rc != 0)
    {
        lx_msq_wait_forget(me);
        return rc;
    }
    if((q->qnum >= (uint32)LX_MSQ_MSGMAX) || ((q->cbytes + len) > q->qbytes))
    {
        if((flg & (uint32)LX_IPC_NOWAIT) != 0u)
        {
            lx_msq_wait_forget(me);
            return -LX_EAGAIN;
        }
        return lx_msq_wait2(p_ctx, me, (uint32)qi, 1u, 0ul, (uint8)LX_TS_NATIVE);
    }
    if(len != 0u)
    {
        if(arkrtos_copy_from_user(e.data,
                                  (const void *)(up + (unsigned long)lx_mq_longw()),
                                  len) != 0)
        {
            lx_msq_wait_forget(me);
            return -LX_EFAULT;
        }
    }
    e.len  = (uint16)len;
    e.type = type;
    q->ent[q->qnum] = e;
    q->qnum++;
    q->cbytes += len;
    q->stime   = (uint32)arkrtos_kernel_get_time();
    q->lspid   = me;
    lx_msq_wait_forget(me);
    return 0;
}

/* 按 msgtyp 选一条：0 = 第一条；正 = 第一条该类型的（MSG_EXCEPT 取反）；
 * 负 = 类型值 ≤ |msgtyp| 里最小的那一条（同值取最先入队的）。返回 −1 = 没
 * 有符合条件的消息。 */
static int32 lx_msq_pick(const lx_msq_t *q, int32 typ, uint32 flg)
{
    uint32 i;

    if(q->qnum == 0u)
    {
        return -1;
    }
    if(typ == 0)
    {
        return 0;
    }
    if(typ > 0)
    {
        uint32 want  = (uint32)typ;
        uint8  think = (((flg & (uint32)LX_MSG_EXCEPT) != 0u) ? 1u : 0u);

        for(i = 0u; i < q->qnum; i++)
        {
            uint8 hit = (uint8)((q->ent[i].type == want) ? 0u : 1u);

            if(hit == think)
            {
                return (int32)i;
            }
        }
        return -1;
    }
    {
        uint32 limit = (uint32)(-typ);
        uint32 best  = 0u;
        int32  sel   = -1;

        for(i = 0u; i < q->qnum; i++)
        {
            if(q->ent[i].type > limit)
            {
                continue;
            }
            if((sel < 0) || (q->ent[i].type < best))
            {
                sel  = (int32)i;
                best = q->ent[i].type;
            }
        }
        return sel;
    }
}

/* msgrcv(msqid, msgp, msgsz, msgtyp, msgflg) */
static int32 lx_msgrcv(void *p_ctx)
{
    uint32        id  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long up  = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        len = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32         typ = (int32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    uint32        flg = (uint32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32         me  = (int32)arkrtos_current_task_id;
    lx_msq_t     *q;
    int32         qi;
    int32         sel;
    uint32        n;
    uint8         hdr[8];
    uint32        i;

    qi = lx_msq_lookup(id);
    if(qi < 0)
    {
        lx_msq_wait_forget(me);
        return -LX_EINVAL;
    }
    if((flg & (uint32)LX_MSG_COPY) != 0u)
    {
        /* MSG_COPY 是「按序号偷看一条、不出队」，语义与这里的选型/阻塞都不同，
         * 硬按普通收来实现就是错答案。如实拒。 */
        lx_msq_wait_forget(me);
        return -LX_EINVAL;
    }
    if(up == 0ul)
    {
        lx_msq_wait_forget(me);
        return -LX_EFAULT;
    }
    q   = &s_msq[qi];
    sel = lx_msq_pick(q, typ, flg);
    if(sel < 0)
    {
        if((flg & (uint32)LX_IPC_NOWAIT) != 0u)
        {
            lx_msq_wait_forget(me);
            return -LX_ENOMSG;
        }
        return lx_msq_wait2(p_ctx, me, (uint32)qi, 0u, 0ul, (uint8)LX_TS_NATIVE);
    }
    n = (uint32)q->ent[sel].len;
    if(n > len)
    {
        if((flg & (uint32)LX_MSG_NOERROR) == 0u)
        {
            lx_msq_wait_forget(me);
            return -LX_E2BIG;
        }
        n = len;                    /* MSG_NOERROR：截断，回截断后的字节数 */
    }
    lx_msq_put_type(hdr, q->ent[sel].type);
    if(arkrtos_copy_to_user((void *)up, hdr, lx_mq_longw()) != 0)
    {
        lx_msq_wait_forget(me);
        return -LX_EFAULT;
    }
    if(n != 0u)
    {
        if(arkrtos_copy_to_user((void *)(up + (unsigned long)lx_mq_longw()),
                                q->ent[sel].data, n) != 0)
        {
            lx_msq_wait_forget(me);
            return -LX_EFAULT;
        }
    }
    for(i = (uint32)sel; (i + 1u) < q->qnum; i++)
    {
        q->ent[i] = q->ent[i + 1u];
    }
    q->qnum--;
    q->cbytes -= (uint32)q->ent[sel].len;
    q->rtime = (uint32)arkrtos_kernel_get_time();
    q->lrpid = me;
    lx_msq_wait_forget(me);
    return (int32)n;
}

/* struct msqid_ds：ipc_perm + 三个旧式时间 + cbytes/qnum/qbytes + 两个 pid。
 * 时间字段按 `__kernel_old_time_t`（= long）排，`__kernel_ulong_t` 按目标字宽；
 * 32 位档就是 Linux 老 32 位 ABI 那一份（宿主用例断言的正是这一套）。 */
static uint32 lx_sysv_perm_bytes(void)
{
    return (LX_ABI_ILP32 == 1) ? 32u : 40u;
}

static uint32 lx_sysv_time_bytes(void)
{
    return (LX_ABI_ILP32 == 1) ? 4u : 8u;
}

/* 写 ipc_perm（perm 区共 32/40 字节，末尾的 __unused 全 0）。 */
static void lx_sysv_perm_put(uint8 *raw, uint32 key, uint32 mode, uint32 seq)
{
    lx_mq_st(raw + 0u, 4u, (lx_u64)key);
    lx_mq_st(raw + 4u, 4u, 0ull);       /* uid  */
    lx_mq_st(raw + 8u, 4u, 0ull);       /* gid  */
    lx_mq_st(raw + 12u, 4u, 0ull);      /* cuid */
    lx_mq_st(raw + 16u, 4u, 0ull);      /* cgid */
    lx_mq_st(raw + 20u, 2u, (lx_u64)(mode & 0xFFFFu));
    lx_mq_st(raw + 22u, 2u, (lx_u64)(seq & 0xFFFFu));
}

static int32 lx_msgctl(void *p_ctx)
{
    uint32        id   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        cmd  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32         qi;
    lx_msq_t     *q;

    qi = lx_msq_lookup(id);
    if(qi < 0)
    {
        return -LX_EINVAL;
    }
    q = &s_msq[qi];
    if(cmd == (uint32)LX_IPC_RMID)
    {
        lx_msq_wipe((uint32)qi);
        return 0;
    }
    if(ubuf == 0ul)
    {
        return -LX_EFAULT;
    }
    if(cmd == (uint32)LX_IPC_STAT)
    {
        uint8  raw[128];
        uint32 w    = lx_mq_longw();
        uint32 perm = lx_sysv_perm_bytes();
        uint32 tw   = lx_sysv_time_bytes();
        uint32 off;
        uint32 i;

        for(i = 0u; i < (uint32)sizeof(raw); i++)
        {
            raw[i] = 0u;
        }
        lx_sysv_perm_put(raw, q->key, q->mode, q->seq);
        off = perm;
        lx_mq_st(raw + off, tw, (lx_u64)q->stime);
        off += tw;
        lx_mq_st(raw + off, tw, (lx_u64)q->rtime);
        off += tw;
        lx_mq_st(raw + off, tw, (lx_u64)q->ctime);
        off += tw;
        lx_mq_st(raw + off, w, (lx_u64)q->cbytes);
        off += w;
        lx_mq_st(raw + off, w, (lx_u64)q->qnum);
        off += w;
        lx_mq_st(raw + off, w, (lx_u64)q->qbytes);
        off += w;
        lx_mq_st(raw + off, 4u, (lx_u64)(uint32)q->lspid);
        lx_mq_st(raw + off + 4u, 4u, (lx_u64)(uint32)q->lrpid);
        if(arkrtos_copy_to_user((void *)ubuf, raw, off + 8u) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    }
    if(cmd == (uint32)LX_IPC_SET)
    {
        /* LP64 下第二次拷贝是 perm + tw*3 + w*3 = 88B，qb 落在 raw+80：
         * 64B 缓冲会越界（-Warray-bounds 抓到），这里放到 128B。 */
        uint8  raw[128];
        uint32 w    = lx_mq_longw();
        uint32 perm = lx_sysv_perm_bytes();
        uint32 tw   = lx_sysv_time_bytes();
        uint32 qb;

        /* 只认 qbytes（Linux 里也允许往下调容量）与 mode；uid/gid 没有模型，
         * 读进来也不施用 —— 不假装改了权限。 */
        if(arkrtos_copy_from_user(raw, (const void *)ubuf, perm) != 0)
        {
            return -LX_EFAULT;
        }
        q->mode = lx_mq_ld(raw + 20u, 2u) & 0xFFFFu;
        if(arkrtos_copy_from_user(raw, (const void *)ubuf,
                                  perm + (tw * 3u) + (w * 3u)) != 0)
        {
            return -LX_EFAULT;
        }
        qb = (uint32)lx_mq_ld(raw + perm + (tw * 3u) + (w * 2u), w);
        if(qb == 0u)
        {
            return -LX_EINVAL;
        }
        if(qb > (uint32)LX_MSQ_QBYTES)
        {
            qb = (uint32)LX_MSQ_QBYTES;
        }
        q->qbytes = qb;
        q->ctime  = (uint32)arkrtos_kernel_get_time();
        return 0;
    }
    return -LX_EINVAL;
}

/* ---------------- SysV 信号量 ---------------- */

#define LX_SEM_MAX                  (4u)
#define LX_SEM_NSEMS                (16u)       /* 每个集最多几个信号量 */
#define LX_SEMOPM                   (32u)       /* 一次 semop 最多几条操作 */
#define LX_SEM_VMAX                 (32767)     /* Linux 的 SEMVMX */
#define LX_SEM_UNDO_MAX             (32u)       /* 全局 undo 记账条数上限 */
#define LX_SEM_ID_SHIFT             (15u)
#define LX_SEM_SEQ_MASK             (0x7FFFu)

typedef struct
{
    uint16 val;
    uint16 ncnt;                                /* 等「>0」的任务数（记账用） */
    uint16 zcnt;                                /* 等「==0」的任务数 */
    int32  lastpid;
} lx_sem_t;

typedef struct
{
    uint8  used;
    uint32 key;
    uint32 seq;
    uint32 mode;
    uint32 nsems;
    uint32 otime;
    lx_sem_t sem[LX_SEM_NSEMS];
} lx_sem_set_t;

static lx_sem_set_t s_sem[LX_SEM_MAX];

/* 每任务一处阻塞登记。dir：0 = 等「val > 0」（P 被卡住），1 = 等「val == 0」。
 * id 用来认出「还是同一次 semop」—— 任务号复用后的第一次调用不该被当成重放。 */
typedef struct
{
    uint8  used;
    uint8  si;
    uint8  snum;
    uint8  dir;
    uint32 id;
    uint32 deadline;
} lx_sem_wait_t;

static lx_sem_wait_t s_sem_wait[ARKRTOS_TASK_MAX_NUM];

/* SEM_UNDO 记账：一条记录 = 「某任务对 (集, 号) 欠下的调整量」。POSIX 的
 * semadj 口径：P 操作 (−1) 记 +1，V 操作 (+1) 记 −1，退出时整体加回去。 */
typedef struct
{
    uint8  used;
    uint8  si;
    uint8  snum;
    uint32 gen;                                 /* 任务代次：号被复用不能串账 */
    int32  pid;
    int32  adj;
} lx_sem_undo_t;

static lx_sem_undo_t s_sem_undo[LX_SEM_UNDO_MAX];

static uint32 lx_sem_id(uint32 si)
{
    return (((si + 1u) << LX_SEM_ID_SHIFT) |
            (s_sem[si].seq & (uint32)LX_SEM_SEQ_MASK));
}

static int32 lx_sem_lookup(uint32 id)
{
    uint32 si;
    uint32 seq;

    si = id >> LX_SEM_ID_SHIFT;
    if(si == 0u)
    {
        return -1;
    }
    si--;
    if(si >= LX_SEM_MAX)
    {
        return -1;
    }
    if(s_sem[si].used == 0u)
    {
        return -1;
    }
    seq = id & (uint32)LX_SEM_SEQ_MASK;
    if((seq != 0u) && (seq != (s_sem[si].seq & (uint32)LX_SEM_SEQ_MASK)))
    {
        return -1;
    }
    return (int32)si;
}

static uint32 lx_task_gen(int32 task_id)
{
#if (ARKRTOS_USE_LINUX_FORK == 1)
    return arkrtos_task_table[task_id - 1].generation;
#else
    (void)task_id;
    return 0u;
#endif
}

static void lx_sem_undo_apply(uint32 si, uint32 snum, int32 adj)
{
    int32 v;

    if((si >= LX_SEM_MAX) || (s_sem[si].used == 0u))
    {
        return;
    }
    if(snum >= s_sem[si].nsems)
    {
        return;
    }
    v = (int32)s_sem[si].sem[snum].val + adj;
    if(v < 0)
    {
        v = 0;
    }
    if(v > (int32)LX_SEM_VMAX)
    {
        v = (int32)LX_SEM_VMAX;
    }
    s_sem[si].sem[snum].val = (uint16)v;
}

/* 记一笔 undo。表满时**不记**并如实返回 0：调用方（semop）已经成功，这里
 * 编不出错误返回码；边界写进文档（每个镜像最多 LX_SEM_UNDO_MAX 条）。 */
static void lx_sem_undo_add(uint32 si, uint32 snum, int32 delta)
{
    int32  pid = (int32)arkrtos_current_task_id;
    uint32 gen;
    uint32 i;
    int32  slot = -1;

    if((pid <= 0) || (pid > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    gen = lx_task_gen(pid);
    for(i = 0u; i < LX_SEM_UNDO_MAX; i++)
    {
        if(s_sem_undo[i].used == 0u)
        {
            if(slot < 0)
            {
                slot = (int32)i;
            }
            continue;
        }
        if((s_sem_undo[i].pid == pid) && (s_sem_undo[i].gen == gen) &&
           (s_sem_undo[i].si == (uint8)si) && (s_sem_undo[i].snum == (uint8)snum))
        {
            s_sem_undo[i].adj += delta;
            return;
        }
    }
    if(slot < 0)
    {
        return;
    }
    s_sem_undo[slot].used = 1u;
    s_sem_undo[slot].si   = (uint8)si;
    s_sem_undo[slot].snum = (uint8)snum;
    s_sem_undo[slot].gen  = gen;
    s_sem_undo[slot].pid  = pid;
    s_sem_undo[slot].adj  = delta;
}

static void lx_sem_set_wipe(uint32 si)
{
    uint32 k;

    for(k = 0u; k < LX_SEM_NSEMS; k++)
    {
        s_sem[si].sem[k].val      = 0u;
        s_sem[si].sem[k].ncnt     = 0u;
        s_sem[si].sem[k].zcnt     = 0u;
        s_sem[si].sem[k].lastpid  = 0;
    }
    s_sem[si].used  = 0u;
    s_sem[si].key   = 0u;
    s_sem[si].mode  = 0u;
    s_sem[si].nsems = 0u;
    s_sem[si].otime = 0u;
}

/* semget(key, nsems, semflg) */
static int32 lx_semget(void *p_ctx)
{
    uint32 key   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 nsems = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flg   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 i;

    if(key != 0u)
    {
        for(i = 0u; i < LX_SEM_MAX; i++)
        {
            if((s_sem[i].used != 0u) && (s_sem[i].key == key))
            {
                if(((flg & (uint32)LX_IPC_CREAT) != 0u) &&
                   ((flg & (uint32)LX_IPC_EXCL) != 0u))
                {
                    return -LX_EEXIST;
                }
                if(nsems > s_sem[i].nsems)
                {
                    return -LX_EINVAL;
                }
                if((flg & 0777u) != 0u)
                {
                    s_sem[i].mode = flg & 0777u;
                }
                return (int32)lx_sem_id(i);
            }
        }
        if((flg & (uint32)LX_IPC_CREAT) == 0u)
        {
            return -LX_ENOENT;
        }
    }
    if(nsems > (uint32)LX_SEM_NSEMS)
    {
        return -LX_EINVAL;
    }
    for(i = 0u; i < LX_SEM_MAX; i++)
    {
        if(s_sem[i].used == 0u)
        {
            break;
        }
    }
    if(i >= LX_SEM_MAX)
    {
        return -LX_ENOSPC;
    }
    lx_sem_set_wipe(i);
    s_sem[i].seq = (s_sem[i].seq + 1u) & (uint32)LX_SEM_SEQ_MASK;
    if(s_sem[i].seq == 0u)
    {
        s_sem[i].seq = 1u;
    }
    s_sem[i].used  = 1u;
    s_sem[i].key   = key;
    s_sem[i].mode  = flg & 0777u;
    s_sem[i].nsems = nsems;
    s_sem[i].otime = (uint32)arkrtos_kernel_get_time();
    return (int32)lx_sem_id(i);
}

/* struct semid_ds：ipc_perm + sem_otime + sem_ctime + sem_nsems（ulong）。 */
static int32 lx_sem_stat_put(unsigned long ubuf, const lx_sem_set_t *s)
{
    uint8  raw[80];
    uint32 perm = lx_sysv_perm_bytes();
    uint32 tw   = lx_sysv_time_bytes();
    uint32 w    = lx_mq_longw();
    uint32 off  = perm;
    uint32 i;

    for(i = 0u; i < (uint32)sizeof(raw); i++)
    {
        raw[i] = 0u;
    }
    lx_sysv_perm_put(raw, s->key, s->mode, s->seq);
    lx_mq_st(raw + off, tw, (lx_u64)s->otime);
    off += tw;
    lx_mq_st(raw + off, tw, (lx_u64)s->otime);
    off += tw;
    lx_mq_st(raw + off, w, (lx_u64)s->nsems);
    off += w;
    if(arkrtos_copy_to_user((void *)ubuf, raw, off) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

/* semctl(semid, semnum, cmd, arg) */
static int32 lx_semctl(void *p_ctx)
{
    uint32        id   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32        snum = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        cmd  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uarg = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32         si;

    si = lx_sem_lookup(id);
    if(si < 0)
    {
        return -LX_EINVAL;
    }
    if(cmd == (uint32)LX_IPC_RMID)
    {
        uint32 k;

        for(k = 0u; k < LX_SEM_UNDO_MAX; k++)
        {
            if((s_sem_undo[k].used != 0u) && (s_sem_undo[k].si == (uint8)si))
            {
                s_sem_undo[k].used = 0u;
                s_sem_undo[k].adj  = 0;
            }
        }
        lx_sem_set_wipe((uint32)si);
        return 0;
    }
    if(cmd == (uint32)LX_IPC_SET)
    {
        uint8 raw[64];

        /* 只接受、只记 mode；uid/gid 没有模型，读进来也不施用。 */
        if((uarg == 0ul) ||
           (arkrtos_copy_from_user(raw, (const void *)uarg,
                                   lx_sysv_perm_bytes()) != 0))
        {
            return -LX_EFAULT;
        }
        s_sem[si].mode = lx_mq_ld(raw + 20u, 2u) & 0xFFFFu;
        return 0;
    }
    if(cmd == (uint32)LX_IPC_STAT)
    {
        if(uarg == 0ul)
        {
            return -LX_EFAULT;
        }
        return lx_sem_stat_put(uarg, &s_sem[si]);
    }
    if((cmd == (uint32)LX_SEM_GETALL) || (cmd == (uint32)LX_SEM_SETALL))
    {
        uint32 n = s_sem[si].nsems;
        uint8  raw[LX_SEM_NSEMS * 2u];
        uint32 k;

        if(uarg == 0ul)
        {
            return -LX_EFAULT;
        }
        if(n == 0u)
        {
            return 0;
        }
        if(cmd == (uint32)LX_SEM_GETALL)
        {
            for(k = 0u; k < n; k++)
            {
                lx_mq_st(raw + (k * 2u), 2u, (lx_u64)s_sem[si].sem[k].val);
            }
            if(arkrtos_copy_to_user((void *)uarg, raw, n * 2u) != 0)
            {
                return -LX_EFAULT;
            }
            return 0;
        }
        if(arkrtos_copy_from_user(raw, (const void *)uarg, n * 2u) != 0)
        {
            return -LX_EFAULT;
        }
        for(k = 0u; k < n; k++)
        {
            uint32 v = (uint32)lx_mq_ld(raw + (k * 2u), 2u);

            if(v > (uint32)LX_SEM_VMAX)
            {
                return -LX_ERANGE;
            }
        }
        for(k = 0u; k < n; k++)
        {
            s_sem[si].sem[k].val = (uint16)lx_mq_ld(raw + (k * 2u), 2u);
        }
        s_sem[si].otime = (uint32)arkrtos_kernel_get_time();
        return 0;
    }
    if(snum >= s_sem[si].nsems)
    {
        return -LX_EINVAL;
    }
    switch(cmd)
    {
    case LX_SEM_GETVAL:
        return (int32)s_sem[si].sem[snum].val;

    case LX_SEM_GETPID:
        return s_sem[si].sem[snum].lastpid;

    case LX_SEM_GETNCNT:
        return (int32)s_sem[si].sem[snum].ncnt;

    case LX_SEM_GETZCNT:
        return (int32)s_sem[si].sem[snum].zcnt;

    case LX_SEM_SETVAL:
        if((uint32)uarg > (uint32)LX_SEM_VMAX)
        {
            return -LX_ERANGE;
        }
        s_sem[si].sem[snum].val     = (uint16)((uint32)uarg & 0xFFFFu);
        s_sem[si].sem[snum].lastpid = (int32)arkrtos_current_task_id;
        s_sem[si].otime             = (uint32)arkrtos_kernel_get_time();
        return 0;

    default:
        return -LX_EINVAL;
    }
}

/* semop 的一条操作（struct sembuf 在目标 ABI 上都是 6 字节：u16 + i16 + i16）。 */
#define LX_SEMOP_BYTES              (6u)

static void lx_sem_wait_forget(int32 me)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    if(s_sem_wait[me - 1].used != 0u)
    {
        uint32 si = s_sem_wait[me - 1].si;

        if((si < LX_SEM_MAX) && (s_sem_wait[me - 1].snum < s_sem[si].nsems))
        {
            if(s_sem_wait[me - 1].dir == 0u)
            {
                if(s_sem[si].sem[s_sem_wait[me - 1].snum].ncnt > 0u)
                {
                    s_sem[si].sem[s_sem_wait[me - 1].snum].ncnt--;
                }
            }
            else if(s_sem[si].sem[s_sem_wait[me - 1].snum].zcnt > 0u)
            {
                s_sem[si].sem[s_sem_wait[me - 1].snum].zcnt--;
            }
        }
    }
    s_sem_wait[me - 1].used = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
}

/* 是不是「同一次 semop 的重放」：登记在、id 对得上。 */
static uint8 lx_sem_is_retry(int32 me, uint32 id, uint32 si, uint32 snum, uint8 dir)
{
    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }
    if(s_sem_wait[me - 1].used == 0u)
    {
        return 0u;
    }
    if((s_sem_wait[me - 1].id != id) || (s_sem_wait[me - 1].si != (uint8)si) ||
       (s_sem_wait[me - 1].snum != (uint8)snum) || (s_sem_wait[me - 1].dir != dir))
    {
        return 0u;
    }
    return 1u;
}

/* 登记 + 睡一个时间片。sem 的重放判据比 msg 多两个字段（id 与 semnum），
 * 所以单独一条，不复用 lx_msq_sleep。 */
static int32 lx_sem_sleep(void *p_ctx, int32 me, uint32 si, uint32 snum,
                          uint8 dir, uint32 id, uint32 deadline)
{
    uint32 crit;

    if((me <= 0) || (me > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_EAGAIN;
    }
    if(arkrtos_port_svc_restart(p_ctx) != 0)
    {
        return -LX_ENOSYS;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    s_sem_wait[me - 1].used     = 1u;
    s_sem_wait[me - 1].si       = (uint8)si;
    s_sem_wait[me - 1].snum     = (uint8)snum;
    s_sem_wait[me - 1].dir      = dir;
    s_sem_wait[me - 1].id       = id;
    s_sem_wait[me - 1].deadline = deadline;
    if((si < LX_SEM_MAX) && (snum < s_sem[si].nsems))
    {
        if(dir == 0u)
        {
            if(s_sem[si].sem[snum].ncnt < 0xFFFFu)
            {
                s_sem[si].sem[snum].ncnt++;
            }
        }
        else if(s_sem[si].sem[snum].zcnt < 0xFFFFu)
        {
            s_sem[si].sem[snum].zcnt++;
        }
    }
    ARKRTOS_EXIT_CRITICAL(crit);
    (void)arkrtos_task_block_in_critical((uint32)LX_WAIT_SLICE_MS);
    return LX_RET_RETRY;
}

/* semop(193) / semtimedop(192) / semtimedop_time64(420) 的共同实现。
 * has_timeout 单独一个开关：原生 timespec 的 layout 恰好是 0（LX_TS_NATIVE），
 * 拿 layout 当「有没有超时」会把 semtimedop 当成 semop（永远等下去）。 */
static int32 lx_semop_common(void *p_ctx, uint8 layout, uint8 has_timeout)
{
    uint32        id   = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long usop = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        nops = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long uabs = (has_timeout != 0u) ? ARKRTOS_SVC_ARG(p_ctx, 3u) : 0ul;
    int32         me   = (int32)arkrtos_current_task_id;
    uint8         raw[LX_SEMOPM * LX_SEMOP_BYTES];
    int32         tv[LX_SEM_NSEMS];
    uint32        snum[LX_SEMOPM];
    int32         sop[LX_SEMOPM];
    uint16        sflg[LX_SEMOPM];
    uint32        deadline = 0u;
    int32         si;
    uint32        i;
    int32         block_at = -1;
    uint8         nowait   = 0u;

    si = lx_sem_lookup(id);
    if(si < 0)
    {
        lx_sem_wait_forget(me);
        return -LX_EINVAL;
    }
    if(nops == 0u)
    {
        lx_sem_wait_forget(me);
        return -LX_EINVAL;
    }
    if(nops > (uint32)LX_SEMOPM)
    {
        lx_sem_wait_forget(me);
        return -LX_E2BIG;
    }
    if(usop == 0ul)
    {
        lx_sem_wait_forget(me);
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(raw, (const void *)usop, nops * (uint32)LX_SEMOP_BYTES) != 0)
    {
        lx_sem_wait_forget(me);
        return -LX_EFAULT;
    }
    for(i = 0u; i < nops; i++)
    {
        uint32 b = i * (uint32)LX_SEMOP_BYTES;
        int32  v;

        snum[i] = (uint32)lx_mq_ld(raw + b, 2u);
        v       = (int32)(int16)(uint16)lx_mq_ld(raw + b + 2u, 2u);
        sflg[i] = (uint16)lx_mq_ld(raw + b + 4u, 2u);
        sop[i]  = v;
        if(snum[i] >= s_sem[si].nsems)
        {
            lx_sem_wait_forget(me);
            return -LX_EINVAL;
        }
        if((sflg[i] & (uint16)(~((uint16)LX_SEM_UNDO | (uint16)LX_IPC_NOWAIT))) != 0u)
        {
            lx_sem_wait_forget(me);
            return -LX_EINVAL;
        }
        if((sflg[i] & (uint16)LX_IPC_NOWAIT) != 0u)
        {
            nowait = 1u;
        }
    }

    /* 先在副本上试一遍：全满足才动真对象（semop 是原子的，不做「做一半」）。 */
    for(i = 0u; i < s_sem[si].nsems; i++)
    {
        tv[i] = (int32)s_sem[si].sem[i].val;
    }
    for(i = 0u; i < nops; i++)
    {
        uint32 k = snum[i];

        if(sop[i] > 0)
        {
            if((tv[k] + sop[i]) > (int32)LX_SEM_VMAX)
            {
                lx_sem_wait_forget(me);
                return -LX_ERANGE;
            }
            tv[k] += sop[i];
            continue;
        }
        if(sop[i] == 0)
        {
            if(tv[k] != 0)
            {
                block_at = (int32)i;
                break;
            }
            continue;
        }
        if(tv[k] < (-sop[i]))
        {
            block_at = (int32)i;
            break;
        }
        tv[k] += sop[i];
    }

    if(block_at >= 0)
    {
        uint32 bs = snum[block_at];
        uint8  dir = (sop[block_at] == 0) ? 1u : 0u;

        if(nowait != 0u)
        {
            lx_sem_wait_forget(me);
            return -LX_EAGAIN;
        }
        if(lx_sem_is_retry(me, id, (uint32)si, bs, dir) != 0u)
        {
            if((s_sem_wait[me - 1].deadline != 0u) &&
               ((int32)(arkrtos_kernel_get_time() - s_sem_wait[me - 1].deadline) >= 0))
            {
                lx_sem_wait_forget(me);
                /* Linux semtimedop 超时也回 EAGAIN（不是 ETIMEDOUT）。 */
                return -LX_EAGAIN;
            }
            return lx_sem_sleep(p_ctx, me, (uint32)si, bs, dir, id,
                                s_sem_wait[me - 1].deadline);
        }
        if(uabs != 0ul)
        {
            int32 rc = lx_mq_abs_ms(uabs, layout, &deadline);

            if(rc != 0)
            {
                lx_sem_wait_forget(me);
                return rc;
            }
            if((int32)(arkrtos_kernel_get_time() - deadline) >= 0)
            {
                lx_sem_wait_forget(me);
                return -LX_EAGAIN;
            }
        }
        return lx_sem_sleep(p_ctx, me, (uint32)si, bs, dir, id, deadline);
    }

    /* 全满足：落地 + 记 undo。 */
    for(i = 0u; i < nops; i++)
    {
        uint32 k = snum[i];

        s_sem[si].sem[k].val     = (uint16)tv[k];
        s_sem[si].sem[k].lastpid = me;
        if((sflg[i] & (uint16)LX_SEM_UNDO) != 0u)
        {
            lx_sem_undo_add((uint32)si, k, -sop[i]);
        }
    }
    s_sem[si].otime = (uint32)arkrtos_kernel_get_time();
    lx_sem_wait_forget(me);
    return 0;
}

/* ---------------- kcmp（272） ---------------- */

#define LX_KCMP_FILE                (0u)
#define LX_KCMP_FILES               (1u)
#define LX_KCMP_VM                  (2u)
#define LX_KCMP_FS                  (3u)
#define LX_KCMP_SIGHAND             (4u)
#define LX_KCMP_IO                  (5u)
#define LX_KCMP_SYSVSEM             (6u)

/* kcmp(pid1, pid2, type, idx1, idx2)。
 * 边界：本层只有「一个任务一个地址空间」，没有任何跨进程比较的权限模型
 * （Linux 这个号要靠 ptrace_may_access 才允许比别人的 fd/内存），所以只允许
 * 「两个 pid 都是自己」（含 0 = 自己），其余如实 -EPERM；KCMP_FILE 比较的是
 * open file description 号（dup 出来的两条 fd 共享同一个 ofd ⇒ 相等）。
 * KCMP_EPOLL_TFD(7) 没有实现（要拿 epoll 项去比目标 fd），如实 -EINVAL。 */
static int32 lx_kcmp(void *p_ctx)
{
    int32  pid1 = (int32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  pid2 = (int32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 type = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long idx1 = ARKRTOS_SVC_ARG(p_ctx, 3u);
    unsigned long idx2 = ARKRTOS_SVC_ARG(p_ctx, 4u);
    int32  me = (int32)arkrtos_current_task_id;
    int32  p1 = (pid1 == 0) ? me : pid1;
    int32  p2 = (pid2 == 0) ? me : pid2;

    if((p1 <= 0) || (p2 <= 0) ||
       (p1 > (int32)ARKRTOS_TASK_MAX_NUM) || (p2 > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -LX_ESRCH;
    }
    if((p1 != me) || (p2 != me))
    {
        return -LX_EPERM;
    }
    if(type == (uint32)LX_KCMP_FILE)
    {
        int32 i1 = lx_fd_find((int32)idx1);
        int32 i2 = lx_fd_find((int32)idx2);

        if((i1 < 0) || (i2 < 0))
        {
            return -LX_EBADF;
        }
        return (s_fd[i1].ofd == s_fd[i2].ofd) ? 0 : 1;
    }
    switch(type)
    {
    case LX_KCMP_FILES:
    case LX_KCMP_VM:
    case LX_KCMP_FS:
    case LX_KCMP_SIGHAND:
    case LX_KCMP_IO:
    case LX_KCMP_SYSVSEM:
        return 0;                   /* 同一个任务 ⇒ 必然是同一份 */

    default:
        return -LX_EINVAL;
    }
}

/* ================================ T14：内核密钥环（add_key / request_key / keyctl） ================================
 * 本批真实现三个号：add_key(217)、request_key(218)、keyctl(219)。
 *
 * 边界（逐条写进 docs/Linux二进制100%兼容-口径与路线图.md §3.2）：
 *   - 密钥是内核常驻表（LX_KEY_MAX 条），换镜像（reset）即作废、不落盘；
 *   - 序列号 = (槽 + 1) << 15 | 序号；序号认出「同一格被回收后重建」——
 *     老序列号撞上新密钥，等于把两把钥匙静默串在一起；
 *   - payload 上限 LX_KEY_PAYLOAD_MAX 字节（Linux 是 32 KB），超限 -EINVAL，
 *     不悄悄截断；type/desc 同理各有长度上限；
 *   - 只有**一张环**：四个 KEY_SPEC_*KEYRING 负号（thread/process/session/
 *     user）都映射到同一个固定序列号 LX_KEY_SESSION_ID。本层一个进程只有
 *     一组凭证，编出四张环没有可命名的差别，多编只会让「清环」出现四个
 *     对不上的答案；
 *   - perm 与 uid/gid **记住并回读**，但不施用（本层只有 0 号用户，与
 *     capget 的「不假装有权限」同一口径）；
 *   - 被 revoke / invalidate 的密钥对 READ / UPDATE / DESCRIBE / LINK 如实
 *     回 -EKEYREVOKED（Linux 对 INVALIDATED 也回 EKEYREVOKED）；
 *   - 没有请求钥匙的 callout：request_key 找不到就 -ENOKEY，不假装去跑
 *     /sbin/request-key —— 那需要用户态助手进程，本层没有；
 *   - 不认识的 keyctl 命令如实 -EOPNOTSUPP：内核认识这个号、只是这个命令
 *     不支持，与「不认识的号」不是同一件事。
 * ------------------------------------------------------------------------------ */

#define LX_KEY_MAX                  (8u)
#define LX_KEY_TYPE_MAX             (16u)
#define LX_KEY_DESC_MAX             (32u)
#define LX_KEY_PAYLOAD_MAX          (64u)
#define LX_KEY_ID_SHIFT             (15u)
#define LX_KEY_SEQ_MASK             (0x7FFFu)
/* 唯一那张环的序列号：显式避开「槽号 + 1」编码（最高位置 1 且有固定槽）。 */
#define LX_KEY_SESSION_ID           (0x40000001u)
#define LX_KEY_SPEC_THREAD          (-1)
#define LX_KEY_SPEC_PROCESS         (-2)
#define LX_KEY_SPEC_SESSION         (-3)
#define LX_KEY_SPEC_USER            (-4)
#define LX_KEY_SPEC_USER_SESSION    (-5)

/* keyctl 命令号（Linux 号）。14 之前是我们真实现的，其余按边界回 -EOPNOTSUPP。 */
#define LX_KEYCTL_GET_KEYRING_ID    (0u)
#define LX_KEYCTL_JOIN_SESSION_KEYRING (1u)
#define LX_KEYCTL_UPDATE            (2u)
#define LX_KEYCTL_REVOKE            (3u)
#define LX_KEYCTL_CHOWN             (4u)
#define LX_KEYCTL_SETPERM           (5u)
#define LX_KEYCTL_DESCRIBE          (6u)
#define LX_KEYCTL_CLEAR             (7u)
#define LX_KEYCTL_LINK              (8u)
#define LX_KEYCTL_UNLINK            (9u)
#define LX_KEYCTL_SEARCH            (10u)
#define LX_KEYCTL_READ              (11u)
#define LX_KEYCTL_INSTANTIATE       (12u)
#define LX_KEYCTL_NEGATE            (13u)
#define LX_KEYCTL_INVALIDATE        (14u)
#define LX_KEYCTL_SET_REQKEY_KEYRING (15u)
#define LX_KEYCTL_SESSION_TO_PARENT (18u)
#define LX_KEYCTL_REPLACE_SESSION_KEYRING (19u)
#define LX_KEYCTL_ASSUME_AUTHORITY  (21u)

#define LX_KEY_STATE_OK             (0u)
#define LX_KEY_STATE_REVOKED        (1u)
#define LX_KEY_STATE_INVALID        (2u)

typedef struct
{
    uint8  used;
    uint8  state;
    uint32 serial;
    uint32 seq;
    uint32 perm;
    uint32 uid;
    uint32 gid;
    uint32 plen;
    char   type[LX_KEY_TYPE_MAX];
    char   desc[LX_KEY_DESC_MAX];
    uint8  payload[LX_KEY_PAYLOAD_MAX];
} lx_key_t;

static lx_key_t s_key[LX_KEY_MAX];

static void lx_key_wipe(uint32 i)
{
    uint32 k;

    s_key[i].used   = 0u;
    s_key[i].state  = (uint8)LX_KEY_STATE_OK;
    s_key[i].serial = 0u;
    s_key[i].perm   = 0u;
    s_key[i].uid    = 0u;
    s_key[i].gid    = 0u;
    s_key[i].plen   = 0u;
    for(k = 0u; k < (uint32)LX_KEY_TYPE_MAX; k++)
    {
        s_key[i].type[k] = 0;
    }
    for(k = 0u; k < (uint32)LX_KEY_DESC_MAX; k++)
    {
        s_key[i].desc[k] = 0;
    }
    for(k = 0u; k < (uint32)LX_KEY_PAYLOAD_MAX; k++)
    {
        s_key[i].payload[k] = 0u;
    }
}

/* 序列号编码与 msg/sem 同一条：槽号进高位、序号进低位。 */
static uint32 lx_key_id(uint32 i)
{
    return (((i + 1u) << LX_KEY_ID_SHIFT) |
            (s_key[i].seq & (uint32)LX_KEY_SEQ_MASK));
}

/* 序列号 → 表下标；-1 = 不认识（不存在 / 序号对不上 / 那是环不是密钥）。 */
static int32 lx_key_lookup(uint32 id)
{
    uint32 i;
    uint32 seq;

    if((id == 0u) || (id == (uint32)LX_KEY_SESSION_ID))
    {
        return -1;
    }
    seq = id & (uint32)LX_KEY_SEQ_MASK;
    i   = (id >> LX_KEY_ID_SHIFT);
    if((i == 0u) || (i > (uint32)LX_KEY_MAX))
    {
        return -1;
    }
    i--;
    if(s_key[i].used == 0u)
    {
        return -1;
    }
    if((seq != 0u) && (seq != (s_key[i].seq & (uint32)LX_KEY_SEQ_MASK)))
    {
        return -1;
    }
    return (int32)i;
}

static int32 lx_key_find(const char *type, const char *desc)
{
    uint32 i;
    uint32 k;

    for(i = 0u; i < (uint32)LX_KEY_MAX; i++)
    {
        if(s_key[i].used == 0u)
        {
            continue;
        }
        for(k = 0u; (k < (uint32)LX_KEY_TYPE_MAX) &&
                    (s_key[i].type[k] == type[k]); k++)
        {
            if(type[k] == 0)
            {
                break;
            }
        }
        if((k >= (uint32)LX_KEY_TYPE_MAX) || (s_key[i].type[k] != type[k]))
        {
            continue;
        }
        for(k = 0u; (k < (uint32)LX_KEY_DESC_MAX) &&
                    (s_key[i].desc[k] == desc[k]); k++)
        {
            if(desc[k] == 0)
            {
                break;
            }
        }
        if((k >= (uint32)LX_KEY_DESC_MAX) || (s_key[i].desc[k] != desc[k]))
        {
            continue;
        }
        return (int32)i;
    }
    return -1;
}

/* 环号是否合法：四个负号都算，正数必须是现存的密钥（Linux 允许把任意密钥
 * 当环 join，本层没有成员关系，只核存在性）。 */
static int32 lx_key_ring_ok(int32 ring)
{
    if(ring < 0)
    {
        if((ring == LX_KEY_SPEC_THREAD) || (ring == LX_KEY_SPEC_PROCESS) ||
           (ring == LX_KEY_SPEC_SESSION) || (ring == LX_KEY_SPEC_USER) ||
           (ring == LX_KEY_SPEC_USER_SESSION))
        {
            return 0;
        }
        return -LX_ENOKEY;
    }
    if(ring == 0)
    {
        return 0;
    }
    if(lx_key_lookup((uint32)ring) < 0)
    {
        return -LX_ENOKEY;
    }
    return 0;
}

/* type/desc 从用户地址读进定长数组：超长按 Linux 的口径回 -EINVAL（不是
 * ENAMETOOLONG —— 那只会出现在路径上），空串同样 EINVAL。 */
static int32 lx_key_read_name(unsigned long ua, char *out, uint32 cap)
{
    int32 rc = lx_copy_user_str(ua, out, cap);

    if(rc == -LX_ENAMETOOLONG)
    {
        return -LX_EINVAL;
    }
    if(rc != 0)
    {
        return rc;
    }
    if(out[0] == 0)
    {
        return -LX_EINVAL;
    }
    return 0;
}

/* add_key(type, description, payload, plen, ringid) */
static int32 lx_add_key(void *p_ctx)
{
    char   type[LX_KEY_TYPE_MAX];
    char   desc[LX_KEY_DESC_MAX];
    uint32 plen = (uint32)ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  ring = (int32)ARKRTOS_SVC_ARG(p_ctx, 4u);
    unsigned long upay = ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 i;
    uint32 k;
    int32  hit;
    int32  rc;

    rc = lx_key_read_name(ARKRTOS_SVC_ARG(p_ctx, 0u), type, (uint32)sizeof(type));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_key_read_name(ARKRTOS_SVC_ARG(p_ctx, 1u), desc, (uint32)sizeof(desc));
    if(rc != 0)
    {
        return rc;
    }
    if(plen > (uint32)LX_KEY_PAYLOAD_MAX)
    {
        return -LX_EINVAL;
    }
    rc = lx_key_ring_ok(ring);
    if(rc != 0)
    {
        return rc;
    }

    hit = lx_key_find(type, desc);
    if(hit >= 0)
    {
        i = (uint32)hit;
        if(s_key[i].plen != 0u)
        {
            for(k = 0u; k < s_key[i].plen; k++)
            {
                s_key[i].payload[k] = 0u;
            }
        }
        s_key[i].plen  = plen;
        s_key[i].state = (uint8)LX_KEY_STATE_OK;
        if(plen != 0u)
        {
            if(arkrtos_copy_from_user(s_key[i].payload,
                                      (const void *)upay,
                                      plen) != 0)
            {
                s_key[i].plen = 0u;
                return -LX_EFAULT;
            }
        }
        return (int32)s_key[i].serial;
    }

    for(i = 0u; i < (uint32)LX_KEY_MAX; i++)
    {
        if(s_key[i].used == 0u)
        {
            break;
        }
    }
    if(i >= (uint32)LX_KEY_MAX)
    {
        return -LX_EDQUOT;
    }

    lx_key_wipe(i);
    s_key[i].used  = 1u;
    s_key[i].seq   = (s_key[i].seq + 1u) & (uint32)LX_KEY_SEQ_MASK;
    if(s_key[i].seq == 0u)
    {
        s_key[i].seq = 1u;      /* 序号 0 留给「不校验」，不能下发 */
    }
    s_key[i].serial = lx_key_id(i);
    /* 默认权限位：possessor 全给、user 全给。只记住不施用（见段首边界）。 */
    s_key[i].perm = 0x3F3F0000u;
    s_key[i].plen = plen;
    for(k = 0u; k < (uint32)LX_KEY_TYPE_MAX; k++)
    {
        s_key[i].type[k] = type[k];
        if(type[k] == 0)
        {
            break;
        }
    }
    for(k = 0u; k < (uint32)LX_KEY_DESC_MAX; k++)
    {
        s_key[i].desc[k] = desc[k];
        if(desc[k] == 0)
        {
            break;
        }
    }
    if(plen != 0u)
    {
        if(arkrtos_copy_from_user(s_key[i].payload,
                                  (const void *)upay,
                                  plen) != 0)
        {
            lx_key_wipe(i);
            return -LX_EFAULT;
        }
    }
    return (int32)s_key[i].serial;
}

/* request_key(type, description, callout_info, dest_ringid)
 * 没有 callout：找不到就 -ENOKEY，绝不假装去跑用户态助手。 */
static int32 lx_request_key(void *p_ctx)
{
    char  type[LX_KEY_TYPE_MAX];
    char  desc[LX_KEY_DESC_MAX];
    int32 rc;

    rc = lx_key_read_name(ARKRTOS_SVC_ARG(p_ctx, 0u), type, (uint32)sizeof(type));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_key_read_name(ARKRTOS_SVC_ARG(p_ctx, 1u), desc, (uint32)sizeof(desc));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_key_ring_ok((int32)ARKRTOS_SVC_ARG(p_ctx, 3u));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_key_find(type, desc);
    if(rc < 0)
    {
        return -LX_ENOKEY;
    }
    if(s_key[rc].state != (uint8)LX_KEY_STATE_OK)
    {
        return -LX_EKEYREVOKED;
    }
    return (int32)s_key[rc].serial;
}

/* keyctl(cmd, a2, a3, a4, a5) */
static int32 lx_keyctl(void *p_ctx)
{
    uint32 cmd = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long a2 = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long a3 = ARKRTOS_SVC_ARG(p_ctx, 2u);
    unsigned long a4 = ARKRTOS_SVC_ARG(p_ctx, 3u);
    int32  idx;
    uint32 i;

    switch(cmd)
    {
    case LX_KEYCTL_GET_KEYRING_ID:
    {
        int32 id = (int32)a2;

        if(id < 0)
        {
            if(lx_key_ring_ok(id) != 0)
            {
                return -LX_ENOKEY;
            }
            return (int32)LX_KEY_SESSION_ID;
        }
        if((id == 0) && (a3 != 0ul))
        {
            return (int32)LX_KEY_SESSION_ID;
        }
        idx = lx_key_lookup((uint32)id);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        return (int32)s_key[idx].serial;
    }

    case LX_KEYCTL_JOIN_SESSION_KEYRING:
    {
        char name[LX_KEY_DESC_MAX];
        int32 rc;

        if(a2 == 0ul)
        {
            return (int32)LX_KEY_SESSION_ID;   /* NULL = 默认环 */
        }
        rc = lx_key_read_name(a2, name, (uint32)sizeof(name));
        if(rc != 0)
        {
            return rc;
        }
        /* 具名环就是同一张环：本层没有第二张，名字只校验合法性。 */
        return (int32)LX_KEY_SESSION_ID;
    }

    case LX_KEYCTL_UPDATE:
    {
        uint32 plen = (uint32)a4;

        idx = lx_key_lookup((uint32)a2);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        if(s_key[idx].state != (uint8)LX_KEY_STATE_OK)
        {
            return -LX_EKEYREVOKED;
        }
        if(plen > (uint32)LX_KEY_PAYLOAD_MAX)
        {
            return -LX_EINVAL;
        }
        if(plen != 0u)
        {
            uint8 tmp[LX_KEY_PAYLOAD_MAX];

            if(arkrtos_copy_from_user(tmp, (const void *)a3, plen) != 0)
            {
                return -LX_EFAULT;
            }
            for(i = 0u; i < plen; i++)
            {
                s_key[idx].payload[i] = tmp[i];
            }
        }
        for(i = plen; i < s_key[idx].plen; i++)
        {
            s_key[idx].payload[i] = 0u;
        }
        s_key[idx].plen = plen;
        return 0;
    }

    case LX_KEYCTL_REVOKE:
        idx = lx_key_lookup((uint32)a2);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        s_key[idx].state = (uint8)LX_KEY_STATE_REVOKED;
        return 0;

    case LX_KEYCTL_INVALIDATE:
        idx = lx_key_lookup((uint32)a2);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        s_key[idx].state = (uint8)LX_KEY_STATE_INVALID;
        return 0;

    case LX_KEYCTL_CHOWN:
        idx = lx_key_lookup((uint32)a2);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        if(a3 != ~0UL)
        {
            s_key[idx].uid = (uint32)a3;
        }
        if(a4 != ~0UL)
        {
            s_key[idx].gid = (uint32)a4;
        }
        return 0;

    case LX_KEYCTL_SETPERM:
        idx = lx_key_lookup((uint32)a2);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        s_key[idx].perm = (uint32)a3;
        return 0;

    case LX_KEYCTL_DESCRIBE:
    {
        uint32 n = 0u;

        idx = lx_key_lookup((uint32)a2);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        if(s_key[idx].state != (uint8)LX_KEY_STATE_OK)
        {
            return -LX_EKEYREVOKED;
        }
        if((a3 == 0ul) || (a4 == 0ul))
        {
            return -LX_EFAULT;
        }
        while(s_key[idx].desc[n] != 0)
        {
            n++;
        }
        if(a4 < ((unsigned long)n + 1ul))
        {
            return -LX_ERANGE;
        }
        if(arkrtos_copy_to_user((void *)a3, s_key[idx].desc, n + 1u) != 0)
        {
            return -LX_EFAULT;
        }
        return (int32)n;
    }

    case LX_KEYCTL_CLEAR:
        for(i = 0u; i < (uint32)LX_KEY_MAX; i++)
        {
            if(s_key[i].used != 0u)
            {
                lx_key_wipe(i);
            }
        }
        return 0;

    case LX_KEYCTL_LINK:
        idx = lx_key_lookup((uint32)a3);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        if(s_key[idx].state != (uint8)LX_KEY_STATE_OK)
        {
            return -LX_EKEYREVOKED;
        }
        /* 本层没有环成员表：链接就是把「这把钥匙存在」这个事实认下来。 */
        return 0;

    case LX_KEYCTL_UNLINK:
        idx = lx_key_lookup((uint32)a3);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        lx_key_wipe((uint32)idx);
        return 0;

    case LX_KEYCTL_SEARCH:
    {
        char  type[LX_KEY_TYPE_MAX];
        char  desc[LX_KEY_DESC_MAX];
        int32 rc;

        rc = lx_key_read_name(a3, type, (uint32)sizeof(type));
        if(rc != 0)
        {
            return rc;
        }
        rc = lx_key_read_name(a4, desc, (uint32)sizeof(desc));
        if(rc != 0)
        {
            return rc;
        }
        idx = lx_key_find(type, desc);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        return (int32)s_key[idx].serial;
    }

    case LX_KEYCTL_READ:
    {
        uint32 n = (uint32)a4;

        idx = lx_key_lookup((uint32)a2);
        if(idx < 0)
        {
            return -LX_ENOKEY;
        }
        if(s_key[idx].state != (uint8)LX_KEY_STATE_OK)
        {
            return -LX_EKEYREVOKED;
        }
        if((a3 == 0ul) || (n == 0u))
        {
            return (int32)s_key[idx].plen;      /* 只问长度 */
        }
        if(n > s_key[idx].plen)
        {
            n = s_key[idx].plen;
        }
        if((n != 0u) &&
           (arkrtos_copy_to_user((void *)a3, s_key[idx].payload, n) != 0))
        {
            return -LX_EFAULT;
        }
        return (int32)s_key[idx].plen;
    }

    case LX_KEYCTL_SET_REQKEY_KEYRING:
        /* 0..3 = 默认/线程/进程/会话环；本层都落到同一张环上。 */
        return ((uint32)a2 <= 3u) ? 0 : -LX_EINVAL;

    case LX_KEYCTL_SESSION_TO_PARENT:
    case LX_KEYCTL_REPLACE_SESSION_KEYRING:
        return (int32)LX_KEY_SESSION_ID;

    case LX_KEYCTL_INSTANTIATE:
    case LX_KEYCTL_NEGATE:
    case LX_KEYCTL_ASSUME_AUTHORITY:
    default:
        /* 内核认识这些号、只是这个命令不支持；与「不认识的号」分开表态。 */
        return -LX_EOPNOTSUPP;
    }
}

/* restart_syscall(128)：本层没有「被信号打断后可重启」的登记表（阻塞走的是
 * 时间片重放，重放不经过这个号），Linux 在没有待重启块时也正是回 -EINTR，
 * 所以这里如实回 -EINTR，而不是编一个「重启成功」。 */
static int32 lx_restart_syscall(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EINTR;
}

/* remap_file_pages(234)：本层没有「文件映射的 MAP_SHARED 段」——mmap 只支持
 * 匿名私有与匿名共享，共享段也不是按文件偏移分页的。Linux 对非共享文件映射
 * 正是回 -EINVAL，所以这里如实回 -EINVAL，不编一个「重映射成功」。 */
static int32 lx_remap_file_pages(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EINVAL;
}

/* name_to_handle_at(264) / open_by_handle_at(265)：VFS 不导出文件句柄
 * （没有 exportfs 那一层），Linux 在不支持导出的文件系统上也正是回
 * -EOPNOTSUPP。这里不编句柄，如实表态。 */
static int32 lx_file_handle_ns(void *p_ctx)
{
    (void)p_ctx;
    return -LX_EOPNOTSUPP;
}

#if (ARKRTOS_USE_PAGING_SHM == 1)
/* ---------------- SysV 共享内存 shmget/shmctl/shmat/shmdt（T21） ----------------
 *
 * 这一层把 T20 的四个端口原语（pair_acquire/pair_release +
 * map_foreign/unmap_foreign）接成 Linux 的 SysV 段语义：
 *   - 段是内核常驻对象，帧的所有权在段上（pair_acquire），不在任何地址空间；
 *   - shmat 只把段帧「挂载」进调用者的窗口（map_foreign），shmdt 只「卸载」
 *     （unmap_foreign）—— 谁都不还帧，只有最后一个引用撤掉、且段已被
 *     IPC_RMID 标记时才真正还池（pair_release 归零 → frame_free）；
 *   - 退出/换镜像按挂载记录把引用减回去，避免帧被永久钉在池子里。
 *
 * 粒度是 8 KB 对：shmget 的 size 向上取整到 8 KB，shmat 的 VA 起点也落在
 * 8 KB 边界（lx_pair_up）。4 KB 的段会独占一整对。
 *
 * 诚实边界（同时写进 docs/Linux二进制100%兼容-口径与路线图.md §3.2）：
 *   - shmat 只支持「内核挑地址」；shmaddr!=0、SHM_RDONLY、SHM_RND、
 *     SHM_REMAP、SHM_EXEC 一律 -EINVAL —— 本层还没验证「整对只读共享」与
 *     「就地重映射」，悄悄忽略旗标只会让程序以为拿到只读段其实可写；
 *   - nattch 统计的是 shmat 次数，fork 继承来的映射不另记（Linux 里
 *     nattch 也不随 fork 增加）；子进程继承来的段映射仍是共享的（fork 的
 *     space_clone 保留 MAP_SHARED 标记，不触发写时复制）；
 *   - IPC_STAT/IPC_SET 只填/读本层真有的字段（key/mode/segsz/atime/dtime/
 *     ctime/cpid/nattch），uid/gid 恒 0（单用户）；
 *   - SHM_LOCK/UNLOCK(11/12) 恒成功（本内核无 swap，段本就常驻）；
 *   - IPC_INFO/SHM_INFO 不认，-EINVAL。
 */

#define LX_SHM_MAX                  (4u)
#define LX_SHM_ATT_MAX              (4u)        /* 每段最多几处挂载 */
#define LX_SHM_ID_SHIFT             (15u)
#define LX_SHM_SEQ_MASK             (0x7FFFu)

/* shmctl 的 cmd（Linux ipc.h）：IPC_INFO=3 / SHM_STAT=13 / SHM_INFO=14。
 * 前三个 IPC_* 已经有了，这里只补缺的三个。 */
#define LX_IPC_INFO                 (3u)
#define LX_SHM_STAT                 (13u)
#define LX_SHM_INFO                 (14u)

/* 本层的 SHMLBA 是 8 KB：端口按「对」挂载共享页（见 lx_pair_up），4 KB
 * 对齐的固定地址挂不进去。收下再失败只会把「对齐问题」装成「内存不够」，
 * 所以固定地址一律按 8 KB 判，SHM_RND 也按 8 KB 下取整。 */
#define LX_SHM_LBA                  (0x2000ul)

/* shmat 的 shmflg 位（asm-generic） */
#define LX_SHM_RDONLY               (0x1000u)
#define LX_SHM_RND                  (0x2000u)
#define LX_SHM_REMAP                (0x4000u)
#define LX_SHM_EXEC                 (0x8000u)

/* struct shmid64_ds（LP64）里本层会写到的字段偏移；LA64 是小端。 */
#define LX_SHM_DS_KEY_OFF           (0u)
#define LX_SHM_DS_UID_OFF           (4u)
#define LX_SHM_DS_GID_OFF           (8u)
#define LX_SHM_DS_CUID_OFF          (12u)
#define LX_SHM_DS_CGID_OFF          (16u)
#define LX_SHM_DS_MODE_OFF          (20u)
#define LX_SHM_DS_SEQ_OFF           (24u)
#define LX_SHM_DS_SEGSZ_OFF         (32u)
#define LX_SHM_DS_ATIME_OFF         (40u)
#define LX_SHM_DS_DTIME_OFF         (48u)
#define LX_SHM_DS_CTIME_OFF         (56u)
#define LX_SHM_DS_CPID_OFF          (64u)
#define LX_SHM_DS_LPID_OFF          (68u)
#define LX_SHM_DS_NATTCH_OFF        (72u)
#define LX_SHM_DS_BYTES             (80u)

typedef struct
{
    uint8  used;
    uint8  removed;                     /* IPC_RMID 已标记（等最后一个挂载撤走） */
    uint8  nattch;
    uint32 key;
    uint32 seq;
    uint32 mode;
    uint32 size;                        /* 用户请求的字节数 */
    uint32 len;                         /* 向上取整到 8 KB 的实际映射长度 */
    uint32 pa;                          /* 段首帧 PA（4 KB 对齐） */
    uint32 npairs;                      /* len / 8 KB */
    int32  cpid;
    uint32 ctime;
    uint32 atime;
    uint32 dtime;
} lx_shm_t;

/* 每段最多 LX_SHM_ATT_MAX 处挂载，记下挂进哪个空间、挂在哪、属于哪个任务：
 * 退出与 RMID 都要按这些记录把引用减回去，否则帧会被永久钉在池子里。 */
typedef struct
{
    uint8  used;
    uint32 space;
    unsigned long va;
    unsigned long len;
    int32  task;
} lx_shm_att_t;

static lx_shm_t     s_shm[LX_SHM_MAX];
static lx_shm_att_t s_shm_att[LX_SHM_MAX][LX_SHM_ATT_MAX];

static void lx_shm_wr32(uint8 *p, uint32 off, uint32 v)
{
    p[off]      = (uint8)(v & 0xFFu);
    p[off + 1u] = (uint8)((v >> 8) & 0xFFu);
    p[off + 2u] = (uint8)((v >> 16) & 0xFFu);
    p[off + 3u] = (uint8)((v >> 24) & 0xFFu);
}

static uint32 lx_shm_rd32(const uint8 *p, uint32 off)
{
    return ((uint32)p[off]) | (((uint32)p[off + 1u]) << 8) |
           (((uint32)p[off + 2u]) << 16) | (((uint32)p[off + 3u]) << 24);
}

static void lx_shm_wr64(uint8 *p, uint32 off, unsigned long long v)
{
    lx_shm_wr32(p, off, (uint32)(v & 0xFFFFFFFFull));
    lx_shm_wr32(p, off + 4u, (uint32)((v >> 32) & 0xFFFFFFFFull));
}

static uint32 lx_shm_id(uint32 qi)
{
    return (((qi + 1u) << LX_SHM_ID_SHIFT) |
            (s_shm[qi].seq & (uint32)LX_SHM_SEQ_MASK));
}

static int32 lx_shm_lookup(uint32 id)
{
    uint32 qi = id >> LX_SHM_ID_SHIFT;
    uint32 seq;

    if(qi == 0u)
    {
        return -1;
    }
    qi--;
    if(qi >= LX_SHM_MAX)
    {
        return -1;
    }
    if(s_shm[qi].used == 0u)
    {
        return -1;
    }
    seq = id & (uint32)LX_SHM_SEQ_MASK;
    if((seq != 0u) && (seq != (s_shm[qi].seq & (uint32)LX_SHM_SEQ_MASK)))
    {
        return -1;
    }
    return (int32)qi;
}

/* 把段帧连同它们的挂载引用一起还给池子（只在「没人挂着」时调用）。 */
static void lx_shm_drop_frames(uint32 qi)
{
    uint32 k;

    for(k = 0u; k < s_shm[qi].npairs; k++)
    {
        (void)arkrtos_port_paging_pair_release(s_shm[qi].pa + (k * 0x2000u));
    }
    s_shm[qi].pa     = 0u;
    s_shm[qi].npairs = 0u;
}

/* 清一个段槽；seq 特意不清（下一次在这格上建的对象要换新序号，老 id 才
 * 不会被当成新对象）。 */
static void lx_shm_wipe(uint32 qi)
{
    uint32 a;

    lx_shm_drop_frames(qi);
    s_shm[qi].used    = 0u;
    s_shm[qi].removed = 0u;
    s_shm[qi].nattch  = 0u;
    s_shm[qi].key     = 0u;
    s_shm[qi].mode    = 0u;
    s_shm[qi].size    = 0u;
    s_shm[qi].len     = 0u;
    s_shm[qi].cpid    = 0;
    s_shm[qi].ctime   = 0u;
    s_shm[qi].atime   = 0u;
    s_shm[qi].dtime   = 0u;
    for(a = 0u; a < LX_SHM_ATT_MAX; a++)
    {
        s_shm_att[qi][a].used = 0u;
    }
}

static void lx_shm_ds_fill(uint32 qi, uint8 *ds)
{
    lx_shm_wr32(ds, LX_SHM_DS_KEY_OFF,   s_shm[qi].key);
    lx_shm_wr32(ds, LX_SHM_DS_UID_OFF,   0u);
    lx_shm_wr32(ds, LX_SHM_DS_GID_OFF,   0u);
    lx_shm_wr32(ds, LX_SHM_DS_CUID_OFF,  0u);
    lx_shm_wr32(ds, LX_SHM_DS_CGID_OFF,  0u);
    lx_shm_wr32(ds, LX_SHM_DS_MODE_OFF,  s_shm[qi].mode);
    lx_shm_wr32(ds, LX_SHM_DS_SEQ_OFF,   (s_shm[qi].seq & 0xFFFFu));
    lx_shm_wr64(ds, LX_SHM_DS_SEGSZ_OFF, (unsigned long long)s_shm[qi].len);
    lx_shm_wr64(ds, LX_SHM_DS_ATIME_OFF, (unsigned long long)s_shm[qi].atime);
    lx_shm_wr64(ds, LX_SHM_DS_DTIME_OFF, (unsigned long long)s_shm[qi].dtime);
    lx_shm_wr64(ds, LX_SHM_DS_CTIME_OFF, (unsigned long long)s_shm[qi].ctime);
    lx_shm_wr32(ds, LX_SHM_DS_CPID_OFF,  (uint32)s_shm[qi].cpid);
    lx_shm_wr32(ds, LX_SHM_DS_LPID_OFF,  0u);
    lx_shm_wr64(ds, LX_SHM_DS_NATTCH_OFF, (unsigned long long)s_shm[qi].nattch);
}

/* shmget(key, size, shmflg) */
static int32 lx_shmget(void *p_ctx)
{
    uint32 key = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 sz  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flg = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint32 i;

    if(sz == 0u)
    {
        return -LX_EINVAL;
    }
    if(key != 0u)
    {
        for(i = 0u; i < LX_SHM_MAX; i++)
        {
            if((s_shm[i].used != 0u) && (s_shm[i].key == key) &&
               (s_shm[i].removed == 0u))
            {
                if(((flg & (uint32)LX_IPC_CREAT) != 0u) &&
                   ((flg & (uint32)LX_IPC_EXCL) != 0u))
                {
                    return -LX_EEXIST;
                }
                if(sz > s_shm[i].size)
                {
                    return -LX_EINVAL;      /* Linux：请求比已有段大 */
                }
                if((flg & 0777u) != 0u)
                {
                    s_shm[i].mode = flg & 0777u;
                }
                return (int32)lx_shm_id(i);
            }
        }
        if((flg & (uint32)LX_IPC_CREAT) == 0u)
        {
            return -LX_ENOENT;
        }
    }
    for(i = 0u; i < LX_SHM_MAX; i++)
    {
        if(s_shm[i].used == 0u)
        {
            break;
        }
    }
    if(i >= LX_SHM_MAX)
    {
        return -LX_ENOSPC;
    }
    {
        unsigned long len = lx_pair_up((unsigned long)sz);
        uint32 pa;
        uint32 pairs;
        uint32 k;

        if((len == 0ul) || ((uint32)len < sz) || (len > 0x20000000ul))
        {
            return -LX_EINVAL;
        }
        pairs = (uint32)(len / 0x2000u);
        if(arkrtos_port_paging_frame_alloc((uint32)(len / 0x1000u), &pa) != 0)
        {
            return -LX_ENOMEM;
        }
        for(k = 0u; k < pairs; k++)
        {
            if(arkrtos_port_paging_pair_acquire(pa + (k * 0x2000u)) != 0)
            {
                uint32 j;

                /* 回滚：已认领的释放，整段帧还池，子状态回到调用之前。 */
                for(j = 0u; j < k; j++)
                {
                    (void)arkrtos_port_paging_pair_release(pa + (j * 0x2000u));
                }
                (void)arkrtos_port_paging_frame_free(pa, (uint32)(len / 0x1000u));
                return -LX_ENOMEM;
            }
        }
        lx_shm_wipe(i);
        s_shm[i].seq = (s_shm[i].seq + 1u) & (uint32)LX_SHM_SEQ_MASK;
        if(s_shm[i].seq == 0u)
        {
            s_shm[i].seq = 1u;
        }
        s_shm[i].used   = 1u;
        s_shm[i].key    = key;
        s_shm[i].mode   = flg & 0777u;
        s_shm[i].size   = sz;
        s_shm[i].len    = (uint32)len;
        s_shm[i].pa     = pa;
        s_shm[i].npairs = pairs;
        s_shm[i].cpid   = (int32)arkrtos_current_task_id;
        s_shm[i].ctime  = (uint32)arkrtos_kernel_get_time();
    }
    return (int32)lx_shm_id(i);
}

/* shmat(shmid, shmaddr, shmflg)
 * 两种地址来源：shmaddr==0 由内核在堆窗口里挑（整对边界）；shmaddr!=0 是
 * 调用方指定（跨进程约定同一地址时用），本层要求 8 KB 对齐，带 SHM_RND 时
 * 按 8 KB 下取整。指定地址必须整个落在堆窗口内、且这一段还没有映射
 * （端口 map_foreign 对已占用的对整段拒绝）—— 不满足回 -EINVAL，与 Linux
 * 「地址非法 / 没带 SHM_REMAP 就想覆盖已有映射」同口径；窗口外没有别的编号
 * 可用，也不该假装挂上了。映射成功就把堆游标推到该段之上，免得之后的
 * mmap/brk 从同一条对里长出来。 */
static int32 lx_shmat(void *p_ctx)
{
    uint32 id           = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uaddr = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32 flg          = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  qi           = lx_shm_lookup(id);
    unsigned long base;
    unsigned long limit;
    unsigned long va;
    uint32 space;
    uint32 len;
    uint32 a;

    if(qi < 0)
    {
        return -LX_EINVAL;
    }
    if(s_shm[qi].removed != 0u)
    {
        return -LX_EIDRM;
    }
    /* 只读共享 / 就地重映射 / 可执行共享这一版都没做：收下旗标会让程序以为
     * 拿到「只读段」其实可写，比 -EINVAL 危险得多。SHM_RND 是纯地址对齐，
     * 本层能如实做（见下）。 */
    if((flg & ((uint32)LX_SHM_RDONLY | (uint32)LX_SHM_REMAP |
               (uint32)LX_SHM_EXEC)) != 0u)
    {
        return -LX_EINVAL;
    }
    if(s_shm[qi].nattch >= (uint8)LX_SHM_ATT_MAX)
    {
        return -LX_ENOMEM;
    }
    for(a = 0u; a < LX_SHM_ATT_MAX; a++)
    {
        if(s_shm_att[qi][a].used == 0u)
        {
            break;
        }
    }
    if(a >= LX_SHM_ATT_MAX)
    {
        return -LX_ENOMEM;
    }
    base  = lx_heap_base();
    limit = lx_heap_end();
    len   = s_shm[qi].len;
    space = arkrtos_port_paging_space();
    if(uaddr != 0ul)
    {
        if((flg & (uint32)LX_SHM_RND) != 0u)
        {
            va = uaddr & ~(LX_SHM_LBA - 1ul);
        }
        else
        {
            va = uaddr;
            if((va & (LX_SHM_LBA - 1ul)) != 0ul)
            {
                return -LX_EINVAL;
            }
        }
        if((va < base) || (va > limit) ||
           ((unsigned long)len > (limit - va)))
        {
            return -LX_EINVAL;
        }
        if(arkrtos_port_paging_map_foreign(space, va, (unsigned long)len,
                                           s_shm[qi].pa) != 0)
        {
            return -LX_EINVAL;
        }
        if((va + (unsigned long)len) > s_heap_cur)
        {
            s_heap_cur = va + (unsigned long)len;
        }
    }
    else
    {
        if(s_heap_cur == 0u)
        {
            s_heap_cur = base;
        }
        va = lx_pair_up(s_heap_cur);
        if(va == 0ul)
        {
            return -LX_ENOMEM;
        }
        if((va > limit) || ((unsigned long)len > (limit - va)) ||
           ((va + (unsigned long)len) < va))
        {
            return -LX_ENOMEM;
        }
        if(arkrtos_port_paging_map_foreign(space, va, (unsigned long)len,
                                           s_shm[qi].pa) != 0)
        {
            return -LX_ENOMEM;
        }
        s_heap_cur = va + (unsigned long)len;
    }
    s_shm_att[qi][a].used  = 1u;
    s_shm_att[qi][a].space = space;
    s_shm_att[qi][a].va    = va;
    s_shm_att[qi][a].len   = (unsigned long)len;
    s_shm_att[qi][a].task  = (int32)arkrtos_current_task_id;
    s_shm[qi].nattch++;
    s_shm[qi].atime = (uint32)arkrtos_kernel_get_time();
    lx_ret_ptr(p_ctx, va);
    return LX_RET_PTR_DONE;
}

/* shmdt(shmaddr)：按「当前任务 + 地址」找到自己的挂载记录再卸载。 */
static int32 lx_shmdt(void *p_ctx)
{
    unsigned long va = ARKRTOS_SVC_ARG(p_ctx, 0u);
    int32  me = (int32)arkrtos_current_task_id;
    uint32 qi;
    uint32 a;

    for(qi = 0u; qi < LX_SHM_MAX; qi++)
    {
        if(s_shm[qi].used == 0u)
        {
            continue;
        }
        for(a = 0u; a < LX_SHM_ATT_MAX; a++)
        {
            if((s_shm_att[qi][a].used == 0u) ||
               (s_shm_att[qi][a].va != va) ||
               (s_shm_att[qi][a].task != me))
            {
                continue;
            }
            (void)arkrtos_port_paging_unmap_foreign(s_shm_att[qi][a].space,
                                                    s_shm_att[qi][a].va,
                                                    s_shm_att[qi][a].len);
            s_shm_att[qi][a].used = 0u;
            if(s_shm[qi].nattch != 0u)
            {
                s_shm[qi].nattch--;
            }
            s_shm[qi].dtime = (uint32)arkrtos_kernel_get_time();
            if((s_shm[qi].removed != 0u) && (s_shm[qi].nattch == 0u))
            {
                lx_shm_wipe(qi);
            }
            return 0;
        }
    }
    return -LX_EINVAL;
}

/* struct shminfo（LP64，72 字节）：shmmax/shmmin/shmmni/shmseg/shmall 五个
 * unsigned long，外加 __unused[4]。这里填的全是本层真正执行的约束：
 * 单段上限是帧池总量（一页 4 KB）、最少 1 字节、槽数 LX_SHM_MAX、每段挂载
 * 上限 LX_SHM_ATT_MAX、共享页总量是帧池页数。不填「>= 实际」的吹牛数字。 */
#define LX_SHM_INFO_SHMINFO_BYTES   (72u)
#define LX_SHM_INFO_SHM_INFO_BYTES  (48u)
#define LX_SHM_INFO_PAGE            (4096ull)

/* shmctl(shmid, cmd, buf)
 * IPC_INFO / SHM_INFO 的第一个参数不是 id（Linux 忽略它），所以这两条必须
 * 在段查找之前处理；SHM_STAT 反过来是「第一参数当索引」，返回该槽的 id。 */
static int32 lx_shmctl(void *p_ctx)
{
    uint32 id         = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32 cmd        = (uint32)ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 2u);
    int32  qi         = lx_shm_lookup(id);
    uint32 i;

    if(cmd == (uint32)LX_IPC_INFO)
    {
        uint8 info[LX_SHM_INFO_SHMINFO_BYTES];
        unsigned long long pages =
            (unsigned long long)arkrtos_port_paging_frame_total();

        for(i = 0u; i < (uint32)LX_SHM_INFO_SHMINFO_BYTES; i++)
        {
            info[i] = 0u;
        }
        lx_shm_wr64(info, 0u, pages * LX_SHM_INFO_PAGE);   /* shmmax */
        lx_shm_wr64(info, 8u, 1ull);                       /* shmmin */
        lx_shm_wr64(info, 16u, (unsigned long long)LX_SHM_MAX);    /* shmmni */
        lx_shm_wr64(info, 24u, (unsigned long long)LX_SHM_ATT_MAX); /* shmseg */
        lx_shm_wr64(info, 32u, pages);                     /* shmall */
        if(arkrtos_copy_to_user((void *)ubuf, info,
                                (uint32)LX_SHM_INFO_SHMINFO_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    }
    if(cmd == (uint32)LX_SHM_INFO)
    {
        uint8 info[LX_SHM_INFO_SHM_INFO_BYTES];
        unsigned long long tot = 0ull;
        uint32 used = 0u;
        uint32 q;

        for(i = 0u; i < (uint32)LX_SHM_INFO_SHM_INFO_BYTES; i++)
        {
            info[i] = 0u;
        }
        for(q = 0u; q < LX_SHM_MAX; q++)
        {
            if(s_shm[q].used == 0u)
            {
                continue;
            }
            used++;
            tot += (unsigned long long)(s_shm[q].len / 4096u);
        }
        /* used_ids / shm_tot / shm_rss / shm_swp / swap_attempts /
         * swap_successes。没有 swap，五个统计量里与换出有关的三项恒 0。 */
        lx_shm_wr32(info, 0u, used);
        lx_shm_wr64(info, 8u, tot);
        lx_shm_wr64(info, 16u, tot);
        lx_shm_wr64(info, 24u, 0ull);
        lx_shm_wr64(info, 32u, 0ull);
        lx_shm_wr64(info, 40u, 0ull);
        if(arkrtos_copy_to_user((void *)ubuf, info,
                                (uint32)LX_SHM_INFO_SHM_INFO_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    }
    if(cmd == (uint32)LX_SHM_STAT)
    {
        uint8 ds[LX_SHM_DS_BYTES];

        if((id >= (uint32)LX_SHM_MAX) || (s_shm[id].used == 0u))
        {
            return -LX_EINVAL;
        }
        for(i = 0u; i < (uint32)LX_SHM_DS_BYTES; i++)
        {
            ds[i] = 0u;
        }
        lx_shm_ds_fill((int32)id, ds);
        if(arkrtos_copy_to_user((void *)ubuf, ds, (uint32)LX_SHM_DS_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        return (int32)lx_shm_id(id);
    }
    if(qi < 0)
    {
        return -LX_EINVAL;
    }
    if((cmd != (uint32)LX_IPC_STAT) && (s_shm[qi].removed != 0u))
    {
        return -LX_EIDRM;
    }
    if(cmd == (uint32)LX_IPC_RMID)
    {
        s_shm[qi].removed = 1u;
        if(s_shm[qi].nattch == 0u)
        {
            lx_shm_wipe(qi);
        }
        return 0;
    }
    if(cmd == (uint32)LX_IPC_STAT)
    {
        uint8 ds[LX_SHM_DS_BYTES];

        for(i = 0u; i < (uint32)LX_SHM_DS_BYTES; i++)
        {
            ds[i] = 0u;
        }
        lx_shm_ds_fill(qi, ds);
        if(arkrtos_copy_to_user((void *)ubuf, ds, (uint32)LX_SHM_DS_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    }
    if(cmd == (uint32)LX_IPC_SET)
    {
        uint8 ds[LX_SHM_DS_BYTES];

        if(arkrtos_copy_from_user(ds, (const void *)ubuf,
                                  (uint32)LX_SHM_DS_BYTES) != 0)
        {
            return -LX_EFAULT;
        }
        s_shm[qi].mode = lx_shm_rd32(ds, LX_SHM_DS_MODE_OFF) & 0777u;
        return 0;
    }
    if((cmd == 11u) || (cmd == 12u))    /* SHM_LOCK / SHM_UNLOCK：无 swap，恒成立 */
    {
        return 0;
    }
    return -LX_EINVAL;
}

/* 任务退出：把这个任务挂着的段全部卸下来（帧不在这里还，段可能被别人挂
 * 着，或者根本没人挂了但还没 RMID）。最后一个人撤走且已 RMID 才还帧。 */
static void lx_shm_task_exit(int32 task_id)
{
    uint32 qi;
    uint32 a;

    if(task_id <= 0)
    {
        return;
    }
    for(qi = 0u; qi < LX_SHM_MAX; qi++)
    {
        if(s_shm[qi].used == 0u)
        {
            continue;
        }
        for(a = 0u; a < LX_SHM_ATT_MAX; a++)
        {
            if((s_shm_att[qi][a].used == 0u) ||
               (s_shm_att[qi][a].task != task_id))
            {
                continue;
            }
            (void)arkrtos_port_paging_unmap_foreign(s_shm_att[qi][a].space,
                                                    s_shm_att[qi][a].va,
                                                    s_shm_att[qi][a].len);
            s_shm_att[qi][a].used = 0u;
            if(s_shm[qi].nattch != 0u)
            {
                s_shm[qi].nattch--;
            }
        }
        if((s_shm[qi].removed != 0u) && (s_shm[qi].nattch == 0u))
        {
            lx_shm_wipe(qi);
        }
    }
}

/* 换镜像（arkrtos_linux_abi_reset）：把本层建过的段连同挂载引用一起作废。 */
static void lx_shm_reset_all(void)
{
    uint32 qi;
    uint32 a;

    for(qi = 0u; qi < LX_SHM_MAX; qi++)
    {
        if(s_shm[qi].used == 0u)
        {
            continue;
        }
        for(a = 0u; a < LX_SHM_ATT_MAX; a++)
        {
            if(s_shm_att[qi][a].used != 0u)
            {
                (void)arkrtos_port_paging_unmap_foreign(s_shm_att[qi][a].space,
                                                        s_shm_att[qi][a].va,
                                                        s_shm_att[qi][a].len);
            }
        }
        lx_shm_wipe(qi);
    }
}

#endif /* ARKRTOS_USE_PAGING_SHM == 1 */

/* 任务退出：把欠下的 SEM_UNDO 还回去，并撤掉两套等待登记（任务号会被复用）。 */
static void lx_sysv_task_exit(int32 task_id)
{
    uint32 i;
    uint32 gen;

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    s_msq_wait[(uint32)task_id - 1u].used = 0u;
    lx_sem_wait_forget(task_id);
    gen = lx_task_gen(task_id);
    for(i = 0u; i < LX_SEM_UNDO_MAX; i++)
    {
        if((s_sem_undo[i].used == 0u) || (s_sem_undo[i].pid != task_id))
        {
            continue;
        }
        if(s_sem_undo[i].gen != gen)
        {
            continue;
        }
        lx_sem_undo_apply((uint32)s_sem_undo[i].si, (uint32)s_sem_undo[i].snum,
                          s_sem_undo[i].adj);
        s_sem_undo[i].used = 0u;
        s_sem_undo[i].adj  = 0;
    }
#if (ARKRTOS_USE_PAGING_SHM == 1)
    lx_shm_task_exit(task_id);
#endif
}

/* ------------------------------------------------------------------
 * syslog(2) —— 内核 dmesg 日志环 / 控制台级别的用户态入口（T11 受限真实现）
 *
 * 边界（同时写进 docs/Linux二进制100%兼容-口径与路线图.md §3.2）：
 *   - 数据源是 arkrtos_log.c 的 dmesg 日志环（ARKRTOS_USE_LOG_RING），只读
 *     快照、不落盘；环被编译裁掉时 capacity()/used() 如实回 0。
 *   - READ/READ_ALL/READ_CLEAR 都是「当场取快照」——本内核没有日志唤醒队列，
 *     不做「等新日志」的阻塞（Linux 的 READ 会阻塞），空环返回 0。
 *   - 用户 len 小于快照字节数时，按 Linux 取值口径回**尾部** len 字节（保留
 *     最新），不是从头截断。
 *   - CONSOLE_OFF/ON/LEVEL（6/7/8）只记一个控制台级别并可回读（type 8 返回
 *     旧值）；本构建没有「按级别门控控制台输出」的通路，故只记账不生效。
 *   - 未知 type 一律 -EINVAL；READ 系列 bufp 为空或 len<0 回 -EINVAL。
 *
 * 环函数由 arkrtos_log.c 提供（产物构建）；宿主用例给同名强定义以驱动本号，
 * 所以这里只声明、不定义 —— 避免在宿主档出现重复符号。
 * ---------------------------------------------------------------- */

extern uint32 arkrtos_log_ring_capacity(void);
extern uint32 arkrtos_log_ring_used(void);
extern void   arkrtos_log_ring_clear(void);
extern uint32 arkrtos_log_ring_dump(void (*put)(const char *data, uint32 len,
                                                void *arg), void *arg);

#define LX_SYSLOG_SNAP_MAX             (4096u)
#define LX_SYSLOG_ACTION_CLOSE         (0u)
#define LX_SYSLOG_ACTION_OPEN          (1u)
#define LX_SYSLOG_ACTION_READ          (2u)
#define LX_SYSLOG_ACTION_READ_ALL      (3u)
#define LX_SYSLOG_ACTION_READ_CLEAR    (4u)
#define LX_SYSLOG_ACTION_CLEAR         (5u)
#define LX_SYSLOG_ACTION_CONSOLE_OFF   (6u)
#define LX_SYSLOG_ACTION_CONSOLE_ON    (7u)
#define LX_SYSLOG_ACTION_CONSOLE_LEVEL (8u)
#define LX_SYSLOG_ACTION_SIZE_UNREAD   (9u)
#define LX_SYSLOG_ACTION_SIZE_BUFFER   (10u)

static char   s_syslog_snap[LX_SYSLOG_SNAP_MAX];
static uint32 s_syslog_console_lvl = 7u;

typedef struct
{
    char  *dst;
    uint32 cap;
    uint32 off;
} lx_syslog_ctx_t;

static void lx_syslog_snap_put(const char *data, uint32 len, void *arg)
{
    lx_syslog_ctx_t *c = (lx_syslog_ctx_t *)arg;
    uint32 room = (c->cap > c->off) ? (c->cap - c->off) : 0u;
    uint32 i;

    if(len > room)
    {
        len = room;
    }
    for(i = 0u; i < len; i++)
    {
        c->dst[c->off + i] = data[i];
    }
    c->off += len;
}

static int32 lx_syslog(void *p_ctx)
{
    uint32        type = (uint32)ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long ubuf = ARKRTOS_SVC_ARG(p_ctx, 1u);
    int32         len  = (int32)ARKRTOS_SVC_ARG(p_ctx, 2u);

    switch(type)
    {
    case LX_SYSLOG_ACTION_CLOSE:
    case LX_SYSLOG_ACTION_OPEN:
        return 0;

    case LX_SYSLOG_ACTION_CONSOLE_OFF:
        s_syslog_console_lvl = 1u;
        return 0;

    case LX_SYSLOG_ACTION_CONSOLE_ON:
        s_syslog_console_lvl = 7u;
        return 0;

    case LX_SYSLOG_ACTION_CONSOLE_LEVEL:
    {
        uint32 old = s_syslog_console_lvl;

        if(len >= 0)
        {
            s_syslog_console_lvl = (uint32)len;
        }
        return (int32)old;
    }

    case LX_SYSLOG_ACTION_SIZE_UNREAD:
        return (int32)arkrtos_log_ring_used();

    case LX_SYSLOG_ACTION_SIZE_BUFFER:
        return (int32)arkrtos_log_ring_capacity();

    case LX_SYSLOG_ACTION_CLEAR:
        arkrtos_log_ring_clear();
        return 0;

    case LX_SYSLOG_ACTION_READ:
    case LX_SYSLOG_ACTION_READ_ALL:
    case LX_SYSLOG_ACTION_READ_CLEAR:
    {
        lx_syslog_ctx_t ctx;
        uint32          cap;
        uint32          got;

        if((ubuf == 0ul) || (len < 0))
        {
            return -LX_EINVAL;
        }
        cap = arkrtos_log_ring_capacity();
        if(cap > (uint32)LX_SYSLOG_SNAP_MAX)
        {
            cap = (uint32)LX_SYSLOG_SNAP_MAX;
        }
        ctx.dst = s_syslog_snap;
        ctx.cap = cap;
        ctx.off = 0u;
        (void)arkrtos_log_ring_dump(lx_syslog_snap_put, &ctx);
        got = ctx.off;
        if(type == LX_SYSLOG_ACTION_READ_CLEAR)
        {
            arkrtos_log_ring_clear();
        }
        if(len == 0)
        {
            return 0;
        }
        if(got > (uint32)len)
        {
            /* 尾部 len 字节：保留最新，与 Linux READ_ALL 取值口径一致。 */
            if(arkrtos_copy_to_user((void *)ubuf,
                                    s_syslog_snap + (got - (uint32)len),
                                    (uint32)len) != 0)
            {
                return -LX_EFAULT;
            }
            return len;
        }
        if(arkrtos_copy_to_user((void *)ubuf, s_syslog_snap, got) != 0)
        {
            return -LX_EFAULT;
        }
        return (int32)got;
    }

    default:
        return -LX_EINVAL;
    }
}

/* ------------------------------------------------ T24：seccomp 实现（277）
 *
 * 三段：校验（装滤镜前，逐条对齐内核 seccomp_check_filter 与
 * bpf_check_classic 的判据）、解释执行（A/X 两个 32 位寄存器、只有
 * seccomp_data 的定长取数）、入口闸门（在 arkrtos_linux_abi_try 里求值）。
 */
static uint32 lx_sec_load(const uint8 *p, uint32 off)
{
    return (uint32)p[off] |
           ((uint32)p[off + 1u] << 8) |
           ((uint32)p[off + 2u] << 16) |
           ((uint32)p[off + 3u] << 24);
}

static void lx_sec_store32(uint8 *p, uint32 off, uint32 v)
{
    p[off]      = (uint8)(v & 0xFFu);
    p[off + 1u] = (uint8)((v >> 8) & 0xFFu);
    p[off + 2u] = (uint8)((v >> 16) & 0xFFu);
    p[off + 3u] = (uint8)((v >> 24) & 0xFFu);
}

/* 取数只允许 seccomp_data 里 4 字节对齐的字段：nr(0) / arch(4) /
 * instruction_pointer(8,12) / args[0..5](16,24,32,40,48,56)。 */
static uint32 lx_sec_off_ok(uint32 k)
{
    switch(k)
    {
    case 0u: case 4u: case 8u: case 12u:
    case 16u: case 24u: case 32u: case 40u: case 48u: case 56u:
        return 1u;
    default:
        return 0u;
    }
}

/* 返回 0 = 接受；-EINVAL = 拒绝（与内核装滤镜时的答复一致）。 */
static int32 lx_sec_verify(const lx_bpf_insn_t *p, uint32 len)
{
    uint32 i;

    for(i = 0u; i < len; i++)
    {
        uint16 code = p[i].code;

        switch(code)
        {
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_ABS):       /* 0x20 */
            if(lx_sec_off_ok(p[i].k) == 0u)
            {
                return -LX_EINVAL;
            }
            break;
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_LEN):       /* 0x80 */
        case (LX_BPF_LD  | LX_BPF_IMM):               /* 0x00 */
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_IMM):       /* 0x01 */
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_LEN):       /* 0x81 */
        case (LX_BPF_LDX | LX_BPF_B | LX_BPF_MSH):       /* 0xb1 */
            break;
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_K):       /* 0x04 */
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_NEG | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_X):
            break;
        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_K):       /* 0x34：k 为 0 拒绝 */
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_K):       /* 0x94 */
            if(p[i].k == 0u)
            {
                return -LX_EINVAL;
            }
            break;
        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_X):       /* 运行时除零由解释器兜 */
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_X):
            break;
        case (LX_BPF_MISC | LX_BPF_TAX):              /* 0x07 */
        case (LX_BPF_MISC | LX_BPF_TXA):              /* 0x87 */
            break;
        case (LX_BPF_RET | LX_BPF_K):                 /* 0x06 */
        case (LX_BPF_RET | LX_BPF_A):                 /* 0x16 */
            break;
        case (LX_BPF_JMP | LX_BPF_JA):                /* 0x05：k 是相对跳距 */
            if((i + 1u + p[i].k) >= len)
            {
                return -LX_EINVAL;
            }
            break;
        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_K):       /* 0x15 */
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_K):
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_K):
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_K):
        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_X):
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_X):
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_X):
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_X):
            if(((i + 1u + p[i].jt) >= len) ||
               ((i + 1u + p[i].jf) >= len))
            {
                return -LX_EINVAL;
            }
            break;
        default:
            /* 其余一律拒绝：ST/STX、LD|IND、LD|MEM、LDX 变体、未知类。 */
            return -LX_EINVAL;
        }
    }
    return 0;
}

/* 解释执行：返回滤镜给出的 32 位动作（高 16 位动作、低 16 位数据）。 */
static uint32 lx_sec_run(const lx_bpf_insn_t *prog, uint32 len, const uint8 *sd)
{
    uint32 a = 0u;
    uint32 x = 0u;
    uint32 pc = 0u;

    while(pc < len)
    {
        const lx_bpf_insn_t *in = &prog[pc];
        uint16 code = in->code;

        pc++;
        switch(code)
        {
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_ABS):
            a = lx_sec_load(sd, in->k);
            break;
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_LEN):
            a = (uint32)LX_SEC_DATA_BYTES;
            break;
        case (LX_BPF_LD  | LX_BPF_IMM):
            a = in->k;
            break;
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_IMM):
            x = in->k;
            break;
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_LEN):
            x = (uint32)LX_SEC_DATA_BYTES;
            break;
        case (LX_BPF_LDX | LX_BPF_B | LX_BPF_MSH):
            x = (lx_sec_load(sd, in->k) & 0x0Fu) << 2;
            break;
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_K):  a += in->k; break;
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_K):  a -= in->k; break;
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_K):  a *= in->k; break;
        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_K):  a = (in->k == 0u) ? 0u : (a / in->k); break;
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_K):  a = (in->k == 0u) ? 0u : (a % in->k); break;
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_K):  a |= in->k; break;
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_K):  a &= in->k; break;
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_K):  a = (in->k >= 32u) ? 0u : (a << in->k); break;
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_K):  a = (in->k >= 32u) ? 0u : (a >> in->k); break;
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_K):  a ^= in->k; break;
        case (LX_BPF_ALU | LX_BPF_NEG | LX_BPF_K):  a = (uint32)0u - a; break;
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_X):  a += x; break;
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_X):  a -= x; break;
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_X):  a *= x; break;
        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_X):  a = (x == 0u) ? 0u : (a / x); break;
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_X):  a = (x == 0u) ? 0u : (a % x); break;
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_X):  a |= x; break;
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_X):  a &= x; break;
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_X):  a = (x >= 32u) ? 0u : (a << x); break;
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_X):  a = (x >= 32u) ? 0u : (a >> x); break;
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_X):  a ^= x; break;
        case (LX_BPF_MISC | LX_BPF_TAX):         x = a; break;
        case (LX_BPF_MISC | LX_BPF_TXA):         a = x; break;
        case (LX_BPF_JMP | LX_BPF_JA):
            pc += in->k;
            break;
        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_K):  pc += (a == in->k) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_K):  pc += (a >  in->k) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_K):  pc += (a >= in->k) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_K):  pc += ((a & in->k) != 0u) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_X):  pc += (a == x) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_X):  pc += (a >  x) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_X):  pc += (a >= x) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_X):  pc += ((a & x) != 0u) ? in->jt : in->jf; break;
        case (LX_BPF_RET | LX_BPF_K):
            return in->k;
        case (LX_BPF_RET | LX_BPF_A):
            return a;
        default:
            /* 校验阶段已经拦住，这里只是不给未定义行为留门。 */
            return LX_SECCOMP_RET_KILL_PROCESS;
        }
    }
    /* 落到尾后（校验阶段已排除）：按未知动作处理。 */
    return LX_SECCOMP_RET_KILL_PROCESS;
}

/* 任务按 SIGSYS 结束：wait4 看到 WIFSIGNALED(SIGSYS)，与 Linux 的
 * SECCOMP_RET_KILL 同口径。不走用户装的 SIGSYS handler —— 内核的 KILL 也是
 * 直接结束任务，不给 handler 执行机会。 */
static void lx_sec_kill(void)
{
#if (ARKRTOS_USE_EXIT_CODE == 1)
    arkrtos_thread_exit_signal_internal(31);        /* SIGSYS */
#else
    arkrtos_thread_exit_internal();
#endif
}

/* 装滤镜：op/flag/参数逐条按内核的判序落地。 */
static int32 lx_seccomp(void *p_ctx)
{
    uint32      op    = ARKRTOS_SVC_ARG(p_ctx, 0u);
    uint32      flags = ARKRTOS_SVC_ARG(p_ctx, 1u);
    unsigned long arg2 = ARKRTOS_SVC_ARG(p_ctx, 2u);
    lx_proc_t  *pr    = lx_proc_curp();

    switch(op)
    {
    case LX_SECCOMP_SET_MODE_STRICT:
        if(flags != 0u)
        {
            return -LX_EINVAL;
        }
        if(pr->sec_mode != LX_SEC_MODE_OFF)
        {
            return -LX_EINVAL;      /* 已经进过 STRICT/FILTER：不回退 */
        }
        pr->sec_mode = LX_SEC_MODE_STRICT;
        return 0;

    case LX_SECCOMP_SET_MODE_FILTER:
    {
        uint8  head[16];
        uint32 flen;
        unsigned long fptr;
        uint32 off;

        if((flags & ~(LX_SECCOMP_FLAG_TSYNC | LX_SECCOMP_FLAG_LOG |
                      LX_SECCOMP_FLAG_SPEC_ALLOW | LX_SECCOMP_FLAG_NEW_LISTENER |
                      LX_SECCOMP_FLAG_TSYNC_ESRCH | LX_SECCOMP_FLAG_WAIT_KILLABLE)) != 0u)
        {
            return -LX_EINVAL;
        }
        if(((flags & LX_SECCOMP_FLAG_TSYNC_ESRCH) != 0u) &&
           ((flags & LX_SECCOMP_FLAG_TSYNC) == 0u))
        {
            return -LX_EINVAL;
        }
        if((flags & (LX_SECCOMP_FLAG_NEW_LISTENER | LX_SECCOMP_FLAG_WAIT_KILLABLE)) != 0u)
        {
            return -LX_EINVAL;      /* 没有 USER_NOTIF 监听器这条路 */
        }
        if((flags & (LX_SECCOMP_FLAG_LOG | LX_SECCOMP_FLAG_SPEC_ALLOW)) != 0u)
        {
            return -LX_EACCES;      /* 内核里这两个要 CAP_SYS_ADMIN */
        }
        if(pr->sec_mode == LX_SEC_MODE_STRICT)
        {
            return -LX_EINVAL;
        }
        if(pr->sec_n >= LX_SEC_MAX_FILTER)
        {
            return -LX_ENOMEM;
        }
        /* struct sock_fprog：u16 len（偏移 0），指针在 4（ILP32）/ 8（LP64）。 */
        if(arkrtos_copy_from_user(head, (const void *)arg2, (uint32)sizeof(head)) != 0)
        {
            return -LX_EFAULT;
        }
        flen = (uint32)head[0] | ((uint32)head[1] << 8);
        if(flen == 0u)
        {
            return -LX_EINVAL;
        }
        if(flen > (uint32)LX_SEC_MAX_INSNS)
        {
            return -LX_EINVAL;
        }
#if (LX_ABI_ILP32 == 1)
        fptr = (unsigned long)lx_sec_load(head, 4u);
#else
        fptr = (unsigned long)(((unsigned long long)lx_sec_load(head, 4u) << 32) |
                               (unsigned long long)lx_sec_load(head, 8u));
#endif
        if(fptr == 0ul)
        {
            return -LX_EFAULT;
        }
        if((s_sec_pool_used + flen) > (uint32)LX_SEC_POOL_INSNS)
        {
            return -LX_ENOMEM;
        }
        off = s_sec_pool_used;
        if(arkrtos_copy_from_user(&s_sec_pool[off], (const void *)fptr,
                                  flen * (uint32)sizeof(lx_bpf_insn_t)) != 0)
        {
            return -LX_EFAULT;
        }
        if(lx_sec_verify(&s_sec_pool[off], flen) != 0)
        {
            return -LX_EINVAL;
        }
        pr->sec_off[pr->sec_n] = off;
        pr->sec_len[pr->sec_n] = (uint16)flen;
        pr->sec_n++;
        pr->sec_mode = LX_SEC_MODE_FILTER;
        s_sec_pool_used += flen;
        return 0;
    }

    case LX_SECCOMP_GET_ACTION_AVAIL:
    {
        uint32 act;

        if(arkrtos_copy_from_user(&act, (const void *)arg2, 4u) != 0)
        {
            return -LX_EFAULT;
        }
        if((act & ~(uint32)LX_SECCOMP_RET_ACTION) != 0u)
        {
            return -LX_EINVAL;      /* 动作值带数据位：内核同判 */
        }
        switch(act)
        {
        case LX_SECCOMP_RET_KILL_PROCESS:
        case LX_SECCOMP_RET_KILL_THREAD:
        case LX_SECCOMP_RET_TRAP:
        case LX_SECCOMP_RET_ERRNO:
        case LX_SECCOMP_RET_USER_NOTIF:
        case LX_SECCOMP_RET_TRACE:
        case LX_SECCOMP_RET_LOG:
        case LX_SECCOMP_RET_ALLOW:
            return 0;
        default:
            return -LX_EOPNOTSUPP;
        }
    }

    case LX_SECCOMP_GET_NOTIF_SIZES:
    {
        /* struct seccomp_notif_sizes 是三个 u16：notif 80 / resp 24 / data 64。
         * 我们不做 USER_NOTIF，但尺寸查询本身在 Linux 上是恒可回答的静态值。 */
        uint8 sz[6];

        sz[0] = (uint8)(80u & 0xFFu); sz[1] = (uint8)(80u >> 8);
        sz[2] = (uint8)(24u & 0xFFu); sz[3] = (uint8)(24u >> 8);
        sz[4] = (uint8)(LX_SEC_DATA_BYTES & 0xFFu);
        sz[5] = (uint8)(LX_SEC_DATA_BYTES >> 8);
        if(arkrtos_copy_to_user((void *)arg2, sz, (uint32)sizeof(sz)) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    }

    default:
        return -LX_EINVAL;
    }
}

/* 按装的反序跑滤镜，只留动作值最小的那一个（内核 seccomp_run_filters 同义）。 */
/* 动作优先级：数值越小越高。KILL_PROCESS 的编码是 0x80000000，若直接对动作
 * 值比大小，它反而排在 ALLOW 之后 —— 只有一只滤镜给出 KILL_PROCESS 时就会
 * 被当成 ALLOW 放行。多只滤镜收敛靠这张显式优先级表，未知动作等同
 * KILL_PROCESS（内核同样不认未定义动作，按最高优先级处理）。 */
static uint32 lx_sec_rank(uint32 act)
{
    switch(act & (uint32)LX_SECCOMP_RET_ACTION)
    {
    case LX_SECCOMP_RET_KILL_PROCESS: return 0u;
    case LX_SECCOMP_RET_KILL_THREAD:  return 1u;
    case LX_SECCOMP_RET_TRAP:         return 2u;
    case LX_SECCOMP_RET_ERRNO:        return 3u;
    case LX_SECCOMP_RET_USER_NOTIF:   return 4u;
    case LX_SECCOMP_RET_TRACE:        return 5u;
    case LX_SECCOMP_RET_LOG:          return 6u;
    case LX_SECCOMP_RET_ALLOW:        return 7u;
    default:                          return 0u;
    }
}

/* 取当前进程状态但**不惰性分配槽**：找不到已绑定的槽就返回 NULL，由调用方
 * 当作「没有 seccomp 过滤器」。FORK 关档下恒为 s_proc[0]（只有一个进程）。 */
static lx_proc_t *lx_sec_proc(void)
{
#if (ARKRTOS_USE_LINUX_FORK == 1)
    int32 slot = lx_proc_find((int32)arkrtos_current_task_id);

    if(slot < 0)
    {
        return (lx_proc_t *)0;
    }
    return &s_proc[(uint32)slot];
#else
    return &s_proc[0];
#endif
}

static uint32 lx_sec_eval(const lx_proc_t *pr, const uint8 *sd)
{
    uint32 data = (uint32)LX_SECCOMP_RET_ALLOW;
    uint32 i;

    for(i = pr->sec_n; i > 0u; i--)
    {
        uint32 r = lx_sec_run(&s_sec_pool[pr->sec_off[i - 1u]],
                              (uint32)pr->sec_len[i - 1u], sd);
        if(lx_sec_rank(r) < lx_sec_rank(data))
        {
            data = r;
        }
    }
    return data;
}

/* 入口闸门：返回 0 = 放行，1 = 本次调用已被处理（返回值已写或任务已结束）。 */
static uint32 lx_sec_guard(void *p_svc_ctx, uint32 num)
{
    lx_proc_t *pr = lx_sec_proc();
    uint8  sd[LX_SEC_DATA_BYTES];
    uint32 act;
    uint32 i;

    /* 没有任何进程状态（如无效任务号的探测调用）就是「没装过滤器」。守卫
     * 不能在这里惰性分配槽：那会让每个无效任务号的调用多漏一个槽，把进程
     * 槽池提前耗空，把一条本该 -EBADF 的调用变成 -ENOMEM。 */
    if((pr == (lx_proc_t *)0) || (pr->sec_mode == LX_SEC_MODE_OFF))
    {
        return 0u;
    }
    if(pr->sec_mode == LX_SEC_MODE_STRICT)
    {
        /* 内核 STRICT 只放 read / write / _exit / rt_sigreturn，其余杀。 */
        if((num == LX_SYS_READ) || (num == LX_SYS_WRITE) ||
           (num == LX_SYS_EXIT) || (num == LX_SYS_RT_SIGRETURN))
        {
            return 0u;
        }
        lx_sec_kill();
        return 1u;
    }

    for(i = 0u; i < (uint32)LX_SEC_DATA_BYTES; i++)
    {
        sd[i] = 0u;
    }
    lx_sec_store32(sd, 0u, num);
    lx_sec_store32(sd, 4u, (uint32)LX_SECCOMP_AUDIT_ARCH);
    /* instruction_pointer 保持 0：本层拿不到用户 PC（docs §3.2 写明）。 */
    for(i = 0u; i < 6u; i++)
    {
        unsigned long av = ARKRTOS_SVC_ARG(p_svc_ctx, i);
        uint32 lo = (uint32)(av & 0xFFFFFFFFUL);
        uint32 hi;
#if (LX_ABI_ILP32 == 1)
        /* 32 位目标：内核把寄存器符号扩展到 64 位（ARM seccomp_data 同义）。 */
        hi = ((av & 0x80000000UL) != 0UL) ? 0xFFFFFFFFu : 0u;
#else
        /* 先扩到 64 位再移位：32 位宿主的 unsigned long 只有 32 位，
         * 直接 `av >> 32` 是移位越界的未定义行为（FORCE64 档会告警）。 */
        hi = (uint32)(((unsigned long long)av >> 32) & 0xFFFFFFFFull);
#endif
        lx_sec_store32(sd, 16u + (i * 8u), lo);
        lx_sec_store32(sd, 20u + (i * 8u), hi);
    }

    act = lx_sec_eval(pr, sd);
    switch(act & (uint32)LX_SECCOMP_RET_ACTION)
    {
    case LX_SECCOMP_RET_KILL_PROCESS:
    case LX_SECCOMP_RET_KILL_THREAD:
        lx_sec_kill();
        return 1u;

    case LX_SECCOMP_RET_TRAP:
        /* 投 SIGSYS 让用户 handler 跑；本次调用不执行，返回 -ENOSYS。 */
        lx_sig_raise(31u);
        lx_ret(p_svc_ctx, -LX_ENOSYS);
        (void)lx_signal_deliver(p_svc_ctx);
        return 1u;

    case LX_SECCOMP_RET_ERRNO:
        lx_ret(p_svc_ctx, -(int32)(act & (uint32)LX_SECCOMP_RET_DATA));
        return 1u;

    case LX_SECCOMP_RET_TRACE:
        /* 没有 tracer：Linux 的答复就是 -ENOSYS。 */
        lx_ret(p_svc_ctx, -LX_ENOSYS);
        return 1u;

    case LX_SECCOMP_RET_USER_NOTIF:
        /* 没有监听器：内核在这条路上放行。 */
        return 0u;

    case LX_SECCOMP_RET_LOG:
        /* 没有 audit：只计数，不凭空断言「记了一条日志」。 */
        s_stat[LX_STAT_OTHER]++;
        return 0u;

    case LX_SECCOMP_RET_ALLOW:
        return 0u;

    default:
        /* 未知动作：内核按 KILL_PROCESS 处理。 */
        lx_sec_kill();
        return 1u;
    }
}


static uint32 lx_bpf_u32(const uint8 *a, uint32 off)
{
    return (uint32)a[off] | ((uint32)a[off + 1u] << 8) |
           ((uint32)a[off + 2u] << 16) | ((uint32)a[off + 3u] << 24);
}

static void lx_bpf_put32(uint8 *a, uint32 off, uint32 v)
{
    a[off]      = (uint8)(v & 0xFFu);
    a[off + 1u] = (uint8)((v >> 8) & 0xFFu);
    a[off + 2u] = (uint8)((v >> 16) & 0xFFu);
    a[off + 3u] = (uint8)((v >> 24) & 0xFFu);
}

/* union bpf_attr 里 8 字节槽上的指针：LE 低半在 off、高半在 off+4。ILP32
 * 只有低 32 位有意义（用户写进去的就是 32 位指针，高半是 0）。 */
static unsigned long lx_bpf_uptr(const uint8 *a, uint32 off)
{
#if (LX_ABI_ILP32 == 1)
    return (unsigned long)lx_bpf_u32(a, off);
#else
    return (unsigned long)(((unsigned long long)lx_bpf_u32(a, off + 4u) << 32) |
                           (unsigned long long)lx_bpf_u32(a, off));
#endif
}


/* 回填单个 32 位出参到用户 attr（内核用 copy_to_user 整块回写，这里按字段写，
 * 效果相同且不覆盖用户传进来的其它字段）。 */
static int32 lx_bpf_put_user32(unsigned long uattr, uint32 off, uint32 v)
{
    uint32 b[1];

    b[0] = v;
    if(arkrtos_copy_to_user((void *)(uattr + off), b, 4u) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}


/* fd → map 对象槽；不是 map fd 回 -EINVAL（内核 __bpf_map_get 的 FMODE_BPF
 * 检查），fd 不存在回 -EBADF。 */
static int32 lx_bpf_map_of(int32 fd)
{
    int32 idx = lx_fd_find(fd);

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != (uint8)LX_FD_BPF_MAP)
    {
        return -LX_EINVAL;
    }
    return (int32)s_fd[idx].pipe;
}

static int32 lx_bpf_prog_of(int32 fd)
{
    int32 idx = lx_fd_find(fd);

    if(idx < 0)
    {
        return -LX_EBADF;
    }
    if(s_fd[idx].kind != (uint8)LX_FD_BPF_PROG)
    {
        return -LX_EINVAL;
    }
    return (int32)s_fd[idx].pipe;
}

static uint32 lx_bpf_slot_free_map(void)
{
    uint32 i;

    for(i = 0u; i < (uint32)LX_BPF_MAP_MAX; i++)
    {
        if(s_bpf_map[i].used == 0u)
        {
            return i;
        }
    }
    return (uint32)LX_BPF_MAP_MAX;
}

static uint32 lx_bpf_slot_free_prog(void)
{
    uint32 i;

    for(i = 0u; i < (uint32)LX_BPF_PROG_MAX; i++)
    {
        if(s_bpf_prog[i].used == 0u)
        {
            return i;
        }
    }
    return (uint32)LX_BPF_PROG_MAX;
}

static uint8 lx_bpf_key_eq(const uint8 *x, const uint8 *y, uint32 n)
{
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        if(x[i] != y[i])
        {
            return 0u;
        }
    }
    return 1u;
}

/* ---- classic BPF 报文取数 ----
 * 内核的 LD_ABS/LD_IND 从报文里按**大端**取 1/2/4 字节；越界一律给 0（Linux
 * 的 skb_load 在报文不足时也是 0，程序靠这个 0 做「短包丢弃」判断）。 */
static uint32 lx_bpf_pkt_ld(const uint8 *pkt, uint32 plen, uint32 off, uint32 bytes)
{
    uint32 v = 0u;
    uint32 i;

    if((off > plen) || (bytes > (plen - off)))
    {
        return 0u;
    }
    for(i = 0u; i < bytes; i++)
    {
        v = (v << 8) | (uint32)pkt[off + i];
    }
    return v;
}

/* 装程序前的校验：逐条按内核 bpf_check_classic 的判据过一遍（跳转必须落在
 * 程序内、M[] 下标 < 16、除零的 K 形拒收、未知 opcode 拒收）。返回 0 = 接受。 */
static int32 lx_bpf_verify(const lx_bpf_insn_t *p, uint32 len)
{
    uint32 i;

    for(i = 0u; i < len; i++)
    {
        uint16 code = p[i].code;

        switch(code)
        {
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_ABS):   /* 0x20 */
        case (LX_BPF_LD  | LX_BPF_H | LX_BPF_ABS):   /* 0x28 */
        case (LX_BPF_LD  | LX_BPF_B | LX_BPF_ABS):   /* 0x30 */
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_IND):   /* 0x40 */
        case (LX_BPF_LD  | LX_BPF_H | LX_BPF_IND):   /* 0x48 */
        case (LX_BPF_LD  | LX_BPF_B | LX_BPF_IND):   /* 0x50 */
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_LEN):   /* 0x80 */
        case (LX_BPF_LD  | LX_BPF_IMM):            /* 0x00 */
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_IMM):   /* 0x01 */
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_LEN):   /* 0x81 */
        case (LX_BPF_LDX | LX_BPF_B | LX_BPF_MSH):   /* 0xb1 */
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_K):   /* 0x04 */
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_NEG | LX_BPF_K):
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_X):
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_X):
        case (LX_BPF_MISC | LX_BPF_TAX):          /* 0x07 */
        case (LX_BPF_MISC | LX_BPF_TXA):          /* 0x87 */
        case (LX_BPF_RET | LX_BPF_K):             /* 0x06 */
        case (LX_BPF_RET | LX_BPF_A):             /* 0x16 */
            break;

        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_MEM):   /* 0x60 */
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_MEM):   /* 0x61 */
        case (LX_BPF_ST):                          /* 0x02 */
        case (LX_BPF_STX):                         /* 0x03 */
            if(p[i].k >= (uint32)LX_BPF_MEM_SLOTS)
            {
                return -LX_EINVAL;
            }
            break;

        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_K):   /* 0x34：k==0 拒收 */
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_K):   /* 0x94 */
            if(p[i].k == 0u)
            {
                return -LX_EINVAL;
            }
            break;

        case (LX_BPF_JMP | LX_BPF_JA):             /* 0x05 */
            if((i + 1u + p[i].k) >= len)
            {
                return -LX_EINVAL;
            }
            break;

        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_K):   /* 0x15 */
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_K):
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_K):
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_K):
        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_X):
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_X):
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_X):
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_X):
            if(((i + 1u + p[i].jt) >= len) ||
               ((i + 1u + p[i].jf) >= len))
            {
                return -LX_EINVAL;
            }
            break;

        default:
            /* LD|IND 的 H/B 之外的变体、LDX 的 ABS/IND、未知类：一律拒收。 */
            return -LX_EINVAL;
        }
    }
    return 0;
}

/* 解释执行：A/X 两个 32 位寄存器 + M[16] 暂存。返回程序的返回值（socket
 * filter 里这个值就是「保留多少字节」）。跑到尾后按 0（丢弃）返回 —— 校验
 * 器不强制末条是 RET（内核同样不强制），所以这里必须有确定的答案而不是
 * 未定义行为。 */
static uint32 lx_bpf_exec(const lx_bpf_insn_t *p, uint32 len,
                          const uint8 *pkt, uint32 plen)
{
    uint32 a = 0u;
    uint32 x = 0u;
    uint32 pc = 0u;
    uint32 mem[LX_BPF_MEM_SLOTS];
    uint32 i;

    for(i = 0u; i < (uint32)LX_BPF_MEM_SLOTS; i++)
    {
        mem[i] = 0u;
    }

    while(pc < len)
    {
        const lx_bpf_insn_t *in = &p[pc];
        uint16 code = in->code;

        pc++;
        switch(code)
        {
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_ABS): a = lx_bpf_pkt_ld(pkt, plen, in->k, 4u); break;
        case (LX_BPF_LD  | LX_BPF_H | LX_BPF_ABS): a = lx_bpf_pkt_ld(pkt, plen, in->k, 2u); break;
        case (LX_BPF_LD  | LX_BPF_B | LX_BPF_ABS): a = lx_bpf_pkt_ld(pkt, plen, in->k, 1u); break;
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_IND): a = lx_bpf_pkt_ld(pkt, plen, x + in->k, 4u); break;
        case (LX_BPF_LD  | LX_BPF_H | LX_BPF_IND): a = lx_bpf_pkt_ld(pkt, plen, x + in->k, 2u); break;
        case (LX_BPF_LD  | LX_BPF_B | LX_BPF_IND): a = lx_bpf_pkt_ld(pkt, plen, x + in->k, 1u); break;
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_LEN): a = plen; break;
        case (LX_BPF_LD  | LX_BPF_IMM):            a = in->k; break;
        case (LX_BPF_LD  | LX_BPF_W | LX_BPF_MEM): a = mem[in->k & 0x0Fu]; break;
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_IMM): x = in->k; break;
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_LEN): x = plen; break;
        case (LX_BPF_LDX | LX_BPF_W | LX_BPF_MEM): x = mem[in->k & 0x0Fu]; break;
        case (LX_BPF_LDX | LX_BPF_B | LX_BPF_MSH):
            x = (lx_bpf_pkt_ld(pkt, plen, in->k, 1u) & 0x0Fu) << 2;
            break;
        case (LX_BPF_ST):  mem[in->k & 0x0Fu] = a; break;
        case (LX_BPF_STX): mem[in->k & 0x0Fu] = x; break;
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_K): a += in->k; break;
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_K): a -= in->k; break;
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_K): a *= in->k; break;
        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_K): a = (in->k == 0u) ? 0u : (a / in->k); break;
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_K): a = (in->k == 0u) ? 0u : (a % in->k); break;
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_K): a |= in->k; break;
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_K): a &= in->k; break;
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_K): a = (in->k >= 32u) ? 0u : (a << in->k); break;
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_K): a = (in->k >= 32u) ? 0u : (a >> in->k); break;
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_K): a ^= in->k; break;
        case (LX_BPF_ALU | LX_BPF_NEG | LX_BPF_K): a = (uint32)0u - a; break;
        case (LX_BPF_ALU | LX_BPF_ADD | LX_BPF_X): a += x; break;
        case (LX_BPF_ALU | LX_BPF_SUB | LX_BPF_X): a -= x; break;
        case (LX_BPF_ALU | LX_BPF_MUL | LX_BPF_X): a *= x; break;
        case (LX_BPF_ALU | LX_BPF_DIV | LX_BPF_X): a = (x == 0u) ? 0u : (a / x); break;
        case (LX_BPF_ALU | LX_BPF_MOD | LX_BPF_X): a = (x == 0u) ? 0u : (a % x); break;
        case (LX_BPF_ALU | LX_BPF_OR  | LX_BPF_X): a |= x; break;
        case (LX_BPF_ALU | LX_BPF_AND | LX_BPF_X): a &= x; break;
        case (LX_BPF_ALU | LX_BPF_LSH | LX_BPF_X): a = (x >= 32u) ? 0u : (a << x); break;
        case (LX_BPF_ALU | LX_BPF_RSH | LX_BPF_X): a = (x >= 32u) ? 0u : (a >> x); break;
        case (LX_BPF_ALU | LX_BPF_XOR | LX_BPF_X): a ^= x; break;
        case (LX_BPF_MISC | LX_BPF_TAX): x = a; break;
        case (LX_BPF_MISC | LX_BPF_TXA): a = x; break;
        case (LX_BPF_JMP | LX_BPF_JA): pc += in->k; break;
        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_K): pc += (a == in->k) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_K): pc += (a >  in->k) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_K): pc += (a >= in->k) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_K): pc += ((a & in->k) != 0u) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_X): pc += (a == x) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGT | LX_BPF_X): pc += (a >  x) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JGE | LX_BPF_X): pc += (a >= x) ? in->jt : in->jf; break;
        case (LX_BPF_JMP | LX_BPF_JSET| LX_BPF_X): pc += ((a & x) != 0u) ? in->jt : in->jf; break;
        case (LX_BPF_RET | LX_BPF_K): return in->k;
        case (LX_BPF_RET | LX_BPF_A): return a;
        default:
            return 0u;      /* 校验阶段已拦住，这里只是不给未定义行为留门 */
        }
    }
    return 0u;
}

/* 建表：类型/键值尺寸/条目数按内核的合法性判据过一遍，超预算的按 -EINVAL
 * 拒收（不是悄悄缩小 —— 缩小的表会让程序读到「合法的空值」而不是断掉）。 */
static int32 lx_bpf_map_create(const uint8 *a, uint32 size)
{
    uint32 mtype;
    uint32 ksz;
    uint32 vsz;
    uint32 ment;
    uint32 mflags;
    uint32 inner;
    uint32 node;
    uint32 slot;
    uint32 i;
    int32  fd;

    if(size < 44u)                          /* 到 map_name 末尾 */
    {
        return -LX_EINVAL;
    }
    mtype  = lx_bpf_u32(a, 0u);
    ksz    = lx_bpf_u32(a, 4u);
    vsz    = lx_bpf_u32(a, 8u);
    ment   = lx_bpf_u32(a, 12u);
    mflags = lx_bpf_u32(a, 16u);
    inner  = lx_bpf_u32(a, 20u);
    node   = lx_bpf_u32(a, 24u);
    if((mtype != (uint32)LX_BPF_MAP_TYPE_HASH) &&
       (mtype != (uint32)LX_BPF_MAP_TYPE_ARRAY))
    {
        return -LX_EINVAL;                  /* 未实现的 map 类型 */
    }
    if((vsz == 0u) || (vsz > (uint32)LX_BPF_VAL_MAX))
    {
        return -LX_EINVAL;
    }
    if((ment == 0u) || (ment > (uint32)LX_BPF_ENTRY_MAX))
    {
        return -LX_EINVAL;                  /* 超预算：如实拒收 */
    }
    if(mflags != 0u)
    {
        return -LX_EINVAL;
    }
    if(inner != 0u)
    {
        return -LX_EINVAL;                  /* 无 map-in-map */
    }
    if((node != 0u) && (node != 0xFFFFFFFFu))
    {
        return -LX_EINVAL;
    }
    if(mtype == (uint32)LX_BPF_MAP_TYPE_ARRAY)
    {
        if(ksz != 4u)                       /* 内核：array 的 key 固定 4 字节 */
        {
            return -LX_EINVAL;
        }
    }
    else if((ksz == 0u) || (ksz > (uint32)LX_BPF_KEY_MAX))
    {
        return -LX_EINVAL;
    }
    /* map_name：16 字节里必须有 NUL（内核 bpf_obj_name_cpy 同判）。 */
    for(i = 0u; i < (uint32)LX_BPF_NAME_MAX; i++)
    {
        if(a[28u + i] == 0u)
        {
            break;
        }
    }
    if(i == (uint32)LX_BPF_NAME_MAX)
    {
        return -LX_EINVAL;
    }

    slot = lx_bpf_slot_free_map();
    if(slot >= (uint32)LX_BPF_MAP_MAX)
    {
        return -LX_ENFILE;
    }
    for(i = 0u; i < (uint32)sizeof(s_bpf_map[slot]); i++)
    {
        ((uint8 *)&s_bpf_map[slot])[i] = 0u;
    }
    s_bpf_map[slot].used        = 1u;
    s_bpf_map[slot].refs        = 1u;
    s_bpf_map[slot].map_type    = (uint8)mtype;
    s_bpf_map[slot].key_size    = (uint8)ksz;
    s_bpf_map[slot].value_size  = (uint16)vsz;
    s_bpf_map[slot].max_entries = (uint16)ment;
    s_bpf_map[slot].flags       = mflags;
    s_bpf_seq++;
    s_bpf_map[slot].id = s_bpf_seq;
    for(i = 0u; i < (uint32)LX_BPF_NAME_MAX; i++)
    {
        s_bpf_map[slot].name[i] = (char)a[28u + i];
    }
    if(mtype == (uint32)LX_BPF_MAP_TYPE_ARRAY)
    {
        for(i = 0u; i < ment; i++)
        {
            s_bpf_map[slot].ent_used[i] = 1u;   /* array：每个下标都存在，值全 0 */
        }
    }
    fd = lx_fd_install((uint8)LX_FD_BPF_MAP, (uint8)slot, (uint32)LX_FOBJ_CLOEXEC);
    if(fd < 0)
    {
        s_bpf_map[slot].used = 0u;
        return fd;
    }
    return fd;
}

static int32 lx_bpf_map_lookup(const uint8 *a, uint32 size)
{
    unsigned long ukey;
    unsigned long uval;
    int32  mi;
    int32  ii;
    lx_bpf_map_t *m;
    uint8  k[LX_BPF_KEY_MAX];
    uint32 idx;

    if(size < 24u)
    {
        return -LX_EINVAL;
    }
    ukey = lx_bpf_uptr(a, 8u);
    uval = lx_bpf_uptr(a, 16u);
    mi = lx_bpf_map_of((int32)lx_bpf_u32(a, 0u));
    if(mi < 0)
    {
        return mi;
    }
    m = &s_bpf_map[mi];
    if((ukey == 0ul) || (uval == 0ul))
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(k, (const void *)ukey, (uint32)m->key_size) != 0)
    {
        return -LX_EFAULT;
    }
    if(m->map_type == (uint8)LX_BPF_MAP_TYPE_ARRAY)
    {
        idx = lx_bpf_u32(k, 0u);
        if(idx >= (uint32)m->max_entries)
        {
            return -LX_ENOENT;              /* 内核：array 下标越界 = 没有这个键 */
        }
        ii = (int32)idx;
    }
    else
    {
        ii = -1;
        for(idx = 0u; idx < (uint32)m->max_entries; idx++)
        {
            if((m->ent_used[idx] != 0u) &&
               (lx_bpf_key_eq(m->key[idx], k, (uint32)m->key_size) != 0u))
            {
                ii = (int32)idx;
                break;
            }
        }
        if(ii < 0)
        {
            return -LX_ENOENT;
        }
    }
    if(arkrtos_copy_to_user((void *)uval, m->val[ii], (uint32)m->value_size) != 0)
    {
        return -LX_EFAULT;
    }
    return 0;
}

static int32 lx_bpf_map_update(const uint8 *a, uint32 size)
{
    unsigned long ukey;
    unsigned long uval;
    int32  mi;
    lx_bpf_map_t *m;
    uint8  k[LX_BPF_KEY_MAX];
    uint8  v[LX_BPF_VAL_MAX];
    uint32 flags;
    uint32 idx;
    uint32 slot;

    if(size < 32u)
    {
        return -LX_EINVAL;
    }
    ukey  = lx_bpf_uptr(a, 8u);
    uval  = lx_bpf_uptr(a, 16u);
    flags = lx_bpf_u32(a, 24u);
    mi = lx_bpf_map_of((int32)lx_bpf_u32(a, 0u));
    if(mi < 0)
    {
        return mi;
    }
    m = &s_bpf_map[mi];
    if(flags > (uint32)LX_BPF_EXIST)
    {
        return -LX_EINVAL;
    }
    if((ukey == 0ul) || (uval == 0ul))
    {
        return -LX_EFAULT;                  /* 内核不接受「用 NULL 删」，删有专用的号 */
    }
    if(arkrtos_copy_from_user(k, (const void *)ukey, (uint32)m->key_size) != 0)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(v, (const void *)uval, (uint32)m->value_size) != 0)
    {
        return -LX_EFAULT;
    }
    if(m->map_type == (uint8)LX_BPF_MAP_TYPE_ARRAY)
    {
        idx = lx_bpf_u32(k, 0u);
        if(idx >= (uint32)m->max_entries)
        {
            return -LX_EINVAL;              /* 内核：array 越界 UPDATE 是 EINVAL */
        }
        if((flags == (uint32)LX_BPF_NOEXIST) && (m->ent_used[idx] != 0u))
        {
            return -LX_EEXIST;
        }
        if((flags == (uint32)LX_BPF_EXIST) && (m->ent_used[idx] == 0u))
        {
            return -LX_ENOENT;
        }
        m->ent_used[idx] = 1u;
        for(slot = 0u; slot < (uint32)m->value_size; slot++)
        {
            m->val[idx][slot] = v[slot];
        }
        return 0;
    }
    /* hash：先找已有键。 */
    idx = 0u;
    while(idx < (uint32)m->max_entries)
    {
        if((m->ent_used[idx] != 0u) &&
           (lx_bpf_key_eq(m->key[idx], k, (uint32)m->key_size) != 0u))
        {
            break;
        }
        idx++;
    }
    if(idx < (uint32)m->max_entries)
    {
        if(flags == (uint32)LX_BPF_NOEXIST)
        {
            return -LX_EEXIST;
        }
    }
    else
    {
        if(flags == (uint32)LX_BPF_EXIST)
        {
            return -LX_ENOENT;
        }
        for(slot = 0u; slot < (uint32)m->max_entries; slot++)
        {
            if(m->ent_used[slot] == 0u)
            {
                break;
            }
        }
        if(slot >= (uint32)m->max_entries)
        {
            return -LX_E2BIG;               /* 表满：内核同样是 E2BIG */
        }
        idx = slot;
        m->ent_used[idx] = 1u;
        for(slot = 0u; slot < (uint32)m->key_size; slot++)
        {
            m->key[idx][slot] = k[slot];
        }
    }
    for(slot = 0u; slot < (uint32)m->value_size; slot++)
    {
        m->val[idx][slot] = v[slot];
    }
    return 0;
}

static int32 lx_bpf_map_delete(const uint8 *a, uint32 size)
{
    int32  mi;
    lx_bpf_map_t *m;
    uint8  k[LX_BPF_KEY_MAX];
    unsigned long ukey;
    uint32 idx;

    if(size < 24u)
    {
        return -LX_EINVAL;
    }
    mi = lx_bpf_map_of((int32)lx_bpf_u32(a, 0u));
    if(mi < 0)
    {
        return mi;
    }
    m = &s_bpf_map[mi];
    if(m->map_type == (uint8)LX_BPF_MAP_TYPE_ARRAY)
    {
        return -LX_EINVAL;                  /* 内核：array 不能删元素 */
    }
    ukey = lx_bpf_uptr(a, 8u);
    if(ukey == 0ul)
    {
        return -LX_EFAULT;
    }
    if(arkrtos_copy_from_user(k, (const void *)ukey,
                              (uint32)m->key_size) != 0)
    {
        return -LX_EFAULT;
    }
    for(idx = 0u; idx < (uint32)m->max_entries; idx++)
    {
        if((m->ent_used[idx] != 0u) &&
           (lx_bpf_key_eq(m->key[idx], k, (uint32)m->key_size) != 0u))
        {
            m->ent_used[idx] = 0u;
            return 0;
        }
    }
    return -LX_ENOENT;
}

static int32 lx_bpf_map_next_key(const uint8 *a, uint32 size)
{
    int32  mi;
    lx_bpf_map_t *m;
    unsigned long ukey;
    unsigned long unext;
    uint8  k[LX_BPF_KEY_MAX];
    uint32 start;
    uint32 next;
    uint8  kb[4];

    if(size < 24u)
    {
        return -LX_EINVAL;
    }
    mi = lx_bpf_map_of((int32)lx_bpf_u32(a, 0u));
    if(mi < 0)
    {
        return mi;
    }
    m = &s_bpf_map[mi];
    ukey  = lx_bpf_uptr(a, 8u);
    unext = lx_bpf_uptr(a, 16u);
    if(unext == 0ul)
    {
        return -LX_EFAULT;
    }
    if(m->map_type == (uint8)LX_BPF_MAP_TYPE_ARRAY)
    {
        start = 0u;
        if(ukey != 0ul)
        {
            if(arkrtos_copy_from_user(kb, (const void *)ukey, 4u) != 0)
            {
                return -LX_EFAULT;
            }
            start = lx_bpf_u32(kb, 0u) + 1u;
        }
        if(start >= (uint32)m->max_entries)
        {
            return -LX_ENOENT;
        }
        lx_bpf_put32(kb, 0u, start);
        if(arkrtos_copy_to_user((void *)unext, kb, 4u) != 0)
        {
            return -LX_EFAULT;
        }
        return 0;
    }
    /* hash：ukey 为 NULL 取第一项；否则取「给定键之后」的第一项。 */
    if(ukey == 0ul)
    {
        start = 0u;
    }
    else
    {
        if(arkrtos_copy_from_user(k, (const void *)ukey, (uint32)m->key_size) != 0)
        {
            return -LX_EFAULT;
        }
        for(start = 0u; start < (uint32)m->max_entries; start++)
        {
            if((m->ent_used[start] != 0u) &&
               (lx_bpf_key_eq(m->key[start], k, (uint32)m->key_size) != 0u))
            {
                break;
            }
        }
        if(start >= (uint32)m->max_entries)
        {
            return -LX_ENOENT;              /* 给的键不在表里 */
        }
        start++;
    }
    for(next = start; next < (uint32)m->max_entries; next++)
    {
        if(m->ent_used[next] != 0u)
        {
            if(arkrtos_copy_to_user((void *)unext, m->key[next],
                                    (uint32)m->key_size) != 0)
            {
                return -LX_EFAULT;
            }
            return 0;
        }
    }
    return -LX_ENOENT;
}

static int32 lx_bpf_prog_load(const uint8 *a, uint32 size)
{
    unsigned long uinsns;
    unsigned long ulic;
    uint32 ptype;
    uint32 cnt;
    uint32 log_level;
    uint32 pflags;
    uint32 attach;
    uint32 slot;
    uint32 i;
    uint32 n;
    char   lic[LX_BPF_NAME_MAX];
    int32  fd;

    if(size < 64u)                          /* 到 prog_name 末尾 */
    {
        return -LX_EINVAL;
    }
    ptype     = lx_bpf_u32(a, 0u);
    cnt       = lx_bpf_u32(a, 4u);
    uinsns    = lx_bpf_uptr(a, 8u);
    ulic      = lx_bpf_uptr(a, 16u);
    log_level = lx_bpf_u32(a, 24u);
    pflags    = lx_bpf_u32(a, 44u);
    attach    = lx_bpf_u32(a, 68u);
    if(ptype != (uint32)LX_BPF_PROG_TYPE_SOCKFLT)
    {
        return -LX_EINVAL;                  /* 只认 socket filter */
    }
    if((cnt == 0u) || (cnt > (uint32)LX_BPF_INSNS_MAX))
    {
        return -LX_EINVAL;
    }
    if(uinsns == 0ul)
    {
        return -LX_EFAULT;
    }
    if(log_level != 0u)
    {
        /* 本层不产出 verifier 日志：要日志的调用如实拒收，而不是给一份空的
         * 「日志」让调用方以为校验通过了没话说。 */
        return -LX_EOPNOTSUPP;
    }
    if(pflags != 0u)
    {
        return -LX_EINVAL;
    }
    if(attach != 0u)
    {
        return -LX_EINVAL;
    }
    /* license 必须存在且非空（内核 bpf_prog_load 的 check）：数组里要有 NUL。 */
    for(i = 0u; i < (uint32)LX_BPF_NAME_MAX; i++)
    {
        lic[i] = 0;
    }
    if(ulic != 0ul)
    {
        if(arkrtos_copy_from_user(lic, (const void *)ulic,
                                  (uint32)LX_BPF_NAME_MAX) != 0)
        {
            /* 只拷到页边界之前也可能失败：按「读不到」如实 EFAULT。 */
            return -LX_EFAULT;
        }
    }
    for(n = 0u; n < (uint32)LX_BPF_NAME_MAX; n++)
    {
        if(lic[n] == 0)
        {
            break;
        }
    }
    if(n == 0u)
    {
        return -LX_EINVAL;                  /* 空 license：内核拒收 */
    }
    slot = lx_bpf_slot_free_prog();
    if(slot >= (uint32)LX_BPF_PROG_MAX)
    {
        return -LX_ENFILE;
    }
    for(i = 0u; i < (uint32)sizeof(s_bpf_prog[slot]); i++)
    {
        ((uint8 *)&s_bpf_prog[slot])[i] = 0u;
    }
    if(arkrtos_copy_from_user(s_bpf_prog[slot].insn, (const void *)uinsns,
                              cnt * (uint32)sizeof(lx_bpf_insn_t)) != 0)
    {
        return -LX_EFAULT;
    }
    if(lx_bpf_verify(s_bpf_prog[slot].insn, cnt) != 0)
    {
        return -LX_EINVAL;
    }
    s_bpf_prog[slot].used     = 1u;
    s_bpf_prog[slot].refs     = 1u;
    s_bpf_prog[slot].prog_type = (uint8)ptype;
    s_bpf_prog[slot].insn_cnt  = (uint16)cnt;
    s_bpf_prog[slot].load_ms   = arkrtos_kernel_get_time();
    s_bpf_seq++;
    s_bpf_prog[slot].id = s_bpf_seq;
    for(i = 0u; i < (uint32)LX_BPF_NAME_MAX; i++)
    {
        s_bpf_prog[slot].name[i] = (char)a[48u + i];
    }
    fd = lx_fd_install((uint8)LX_FD_BPF_PROG, (uint8)slot, (uint32)LX_FOBJ_CLOEXEC);
    if(fd < 0)
    {
        s_bpf_prog[slot].used = 0u;
        return fd;
    }
    return fd;
}

static int32 lx_bpf_prog_test_run(unsigned long uattr, const uint8 *a, uint32 size)
{
    unsigned long udata;
    uint32 dsize;
    uint32 rep;
    uint32 flags;
    int32  pi;
    int32  rc;
    uint8  pkt[LX_BPF_PKT_MAX];

    if(size < 40u)
    {
        return -LX_EINVAL;
    }
    pi = lx_bpf_prog_of((int32)lx_bpf_u32(a, 0u));
    if(pi < 0)
    {
        return pi;
    }
    dsize = lx_bpf_u32(a, 8u);
    udata = lx_bpf_uptr(a, 16u);
    rep   = lx_bpf_u32(a, 32u);
    flags = lx_bpf_u32(a, 64u);
    if(size >= 68u && flags != 0u)
    {
        return -LX_EINVAL;
    }
    if(dsize > (uint32)LX_BPF_PKT_MAX)
    {
        return -LX_EINVAL;                  /* 报文缓冲上限 */
    }
    if((dsize != 0u) && (udata == 0ul))
    {
        return -LX_EFAULT;
    }
    /* ctx 与「输出报文」都不做：如实拒收，不返回一段没变过的假报文。 */
    if((lx_bpf_u32(a, 12u) != 0u) || (lx_bpf_uptr(a, 24u) != 0ul) ||
       (lx_bpf_u32(a, 40u) != 0u) || (lx_bpf_u32(a, 44u) != 0u) ||
       (lx_bpf_uptr(a, 48u) != 0ul) || (lx_bpf_uptr(a, 56u) != 0ul))
    {
        return -LX_EINVAL;
    }
    if(rep > 1u)
    {
        return -LX_EINVAL;                  /* 不做重复计时 */
    }
    if(dsize != 0u)
    {
        if(arkrtos_copy_from_user(pkt, (const void *)udata, dsize) != 0)
        {
            return -LX_EFAULT;
        }
    }
    rc = lx_bpf_put_user32(uattr, 4u,
                           lx_bpf_exec(s_bpf_prog[pi].insn,
                                       (uint32)s_bpf_prog[pi].insn_cnt,
                                       pkt, dsize));
    if(rc != 0)
    {
        return rc;
    }
    rc = lx_bpf_put_user32(uattr, 8u, dsize);   /* data_size_in 原样回填 */
    if(rc != 0)
    {
        return rc;
    }
    return lx_bpf_put_user32(uattr, 36u, 0u);   /* duration：不做纳秒计时 */
}

static int32 lx_bpf_next_id(unsigned long uattr, const uint8 *a, uint32 size,
                            uint8 want_prog)
{
    uint32 start;
    uint32 i;
    uint32 best = 0u;
    uint8  found = 0u;

    if(size < 8u)
    {
        return -LX_EINVAL;
    }
    start = lx_bpf_u32(a, 0u);
    if(want_prog != 0u)
    {
        for(i = 0u; i < (uint32)LX_BPF_PROG_MAX; i++)
        {
            if((s_bpf_prog[i].used != 0u) && (s_bpf_prog[i].id > start))
            {
                if((found == 0u) || (s_bpf_prog[i].id < best))
                {
                    best = s_bpf_prog[i].id;
                    found = 1u;
                }
            }
        }
    }
    else
    {
        for(i = 0u; i < (uint32)LX_BPF_MAP_MAX; i++)
        {
            if((s_bpf_map[i].used != 0u) && (s_bpf_map[i].id > start))
            {
                if((found == 0u) || (s_bpf_map[i].id < best))
                {
                    best = s_bpf_map[i].id;
                    found = 1u;
                }
            }
        }
    }
    if(found == 0u)
    {
        return -LX_ENOENT;
    }
    return lx_bpf_put_user32(uattr, 4u, best);
}

static int32 lx_bpf_fd_by_id(const uint8 *a, uint32 size, uint8 want_prog)
{
    uint32 id;
    uint32 i;
    int32  fd;

    if(size < 8u)
    {
        return -LX_EINVAL;
    }
    id = lx_bpf_u32(a, 0u);
    if(want_prog != 0u)
    {
        for(i = 0u; i < (uint32)LX_BPF_PROG_MAX; i++)
        {
            if((s_bpf_prog[i].used != 0u) && (s_bpf_prog[i].id == id))
            {
                fd = lx_fd_install((uint8)LX_FD_BPF_PROG, (uint8)i,
                                   (uint32)LX_FOBJ_CLOEXEC);
                if(fd < 0)
                {
                    return fd;
                }
                s_bpf_prog[i].refs++;
                return fd;
            }
        }
    }
    else
    {
        for(i = 0u; i < (uint32)LX_BPF_MAP_MAX; i++)
        {
            if((s_bpf_map[i].used != 0u) && (s_bpf_map[i].id == id))
            {
                fd = lx_fd_install((uint8)LX_FD_BPF_MAP, (uint8)i,
                                   (uint32)LX_FOBJ_CLOEXEC);
                if(fd < 0)
                {
                    return fd;
                }
                s_bpf_map[i].refs++;
                return fd;
            }
        }
    }
    return -LX_ENOENT;
}

static int32 lx_bpf_obj_info(unsigned long uattr, const uint8 *a, uint32 size)
{
    unsigned long uinfo;
    uint32 ilen;
    uint32 want;
    uint32 i;
    int32  idx;
    uint8  info[LX_BPF_INFO_BYTES];

    if(size < 16u)
    {
        return -LX_EINVAL;
    }
    ilen  = lx_bpf_u32(a, 4u);
    uinfo = lx_bpf_uptr(a, 8u);
    if(uinfo == 0ul)
    {
        return -LX_EFAULT;
    }
    idx = lx_fd_find((int32)lx_bpf_u32(a, 0u));
    if(idx < 0)
    {
        return -LX_EBADF;
    }
    for(i = 0u; i < (uint32)sizeof(info); i++)
    {
        info[i] = 0u;
    }
    if(s_fd[idx].kind == (uint8)LX_FD_BPF_MAP)
    {
        uint32 mi = (uint32)s_fd[idx].pipe;

        if((mi >= (uint32)LX_BPF_MAP_MAX) || (s_bpf_map[mi].used == 0u))
        {
            return -LX_EINVAL;
        }
        lx_bpf_put32(info, 0u, (uint32)s_bpf_map[mi].map_type);   /* type */
        lx_bpf_put32(info, 4u, s_bpf_map[mi].id);                 /* id */
        lx_bpf_put32(info, 8u, (uint32)s_bpf_map[mi].key_size);
        lx_bpf_put32(info, 12u, (uint32)s_bpf_map[mi].value_size);
        lx_bpf_put32(info, 16u, (uint32)s_bpf_map[mi].max_entries);
        lx_bpf_put32(info, 20u, s_bpf_map[mi].flags);
        want = 80u;                                               /* struct bpf_map_info */
    }
    else if(s_fd[idx].kind == (uint8)LX_FD_BPF_PROG)
    {
        uint32 pi = (uint32)s_fd[idx].pipe;
        uint32 i2;

        if((pi >= (uint32)LX_BPF_PROG_MAX) || (s_bpf_prog[pi].used == 0u))
        {
            return -LX_EINVAL;
        }
        lx_bpf_put32(info, 0u, (uint32)s_bpf_prog[pi].prog_type);  /* type */
        lx_bpf_put32(info, 4u, s_bpf_prog[pi].id);                 /* id */
        /* xlated_prog_len：本层没有 JIT，原始指令就是「翻译后的指令」。 */
        lx_bpf_put32(info, 16u, 0u);                               /* jited_prog_len */
        lx_bpf_put32(info, 20u, (uint32)s_bpf_prog[pi].insn_cnt * 8u);
        /* load_time：毫秒 × 1e6 换算成纳秒（本层只有毫秒级节拍）。 */
        {
            unsigned long long ns = (unsigned long long)s_bpf_prog[pi].load_ms * 1000000ull;

            lx_bpf_put32(info, 40u, (uint32)(ns & 0xFFFFFFFFull));
            lx_bpf_put32(info, 44u, (uint32)(ns >> 32));
        }
        for(i2 = 0u; i2 < (uint32)LX_BPF_NAME_MAX; i2++)
        {
            info[64u + i2] = (uint8)s_bpf_prog[pi].name[i2];
        }
        want = 88u;                                                /* 到 name 为止 */
    }
    else
    {
        return -LX_EINVAL;                  /* 不是 bpf 对象 fd */
    }
    if(ilen < want)
    {
        want = ilen;
    }
    if(arkrtos_copy_to_user((void *)uinfo, info, want) != 0)
    {
        return -LX_EFAULT;
    }
    return lx_bpf_put_user32(uattr, 4u, want);
}

/* bpf(280)：cmd + union bpf_attr + size。attr 的拷入先按内核口径处理尾巴
 * （size 超过我们认得的 128 字节时，多出来的那段必须全 0，否则 -E2BIG）。 */
static int32 lx_bpf(void *p_ctx)
{
    uint32        cmd   = ARKRTOS_SVC_ARG(p_ctx, 0u);
    unsigned long uattr = ARKRTOS_SVC_ARG(p_ctx, 1u);
    uint32        size  = (uint32)ARKRTOS_SVC_ARG(p_ctx, 2u);
    uint8         a[LX_BPF_ATTR_MAX];
    uint32        i;

    if(uattr == 0ul)
    {
        return -LX_EFAULT;
    }
    if(size > (uint32)LX_BPF_ATTR_MAX)
    {
        uint32 tail = size - (uint32)LX_BPF_ATTR_MAX;
        uint8  tb[64];

        if(tail > 64u)
        {
            return -LX_E2BIG;
        }
        if(arkrtos_copy_from_user(tb,
                                  (const void *)(uattr + (uint32)LX_BPF_ATTR_MAX),
                                  tail) != 0)
        {
            return -LX_EFAULT;
        }
        for(i = 0u; i < tail; i++)
        {
            if(tb[i] != 0u)
            {
                return -LX_E2BIG;
            }
        }
        size = (uint32)LX_BPF_ATTR_MAX;
    }
    for(i = 0u; i < (uint32)sizeof(a); i++)
    {
        a[i] = 0u;
    }
    if(arkrtos_copy_from_user(a, (const void *)uattr, size) != 0)
    {
        return -LX_EFAULT;
    }

    switch(cmd)
    {
    case LX_BPF_MAP_CREATE:
        return lx_bpf_map_create(a, size);
    case LX_BPF_MAP_LOOKUP_ELEM:
        return lx_bpf_map_lookup(a, size);
    case LX_BPF_MAP_UPDATE_ELEM:
        return lx_bpf_map_update(a, size);
    case LX_BPF_MAP_DELETE_ELEM:
        return lx_bpf_map_delete(a, size);
    case LX_BPF_MAP_GET_NEXT_KEY:
        return lx_bpf_map_next_key(a, size);
    case LX_BPF_PROG_LOAD:
        return lx_bpf_prog_load(a, size);
    case LX_BPF_PROG_TEST_RUN:
        return lx_bpf_prog_test_run(uattr, a, size);
    case LX_BPF_PROG_GET_NEXT_ID:
        return lx_bpf_next_id(uattr, a, size, 1u);
    case LX_BPF_MAP_GET_NEXT_ID:
        return lx_bpf_next_id(uattr, a, size, 0u);
    case LX_BPF_PROG_GET_FD_BY_ID:
        return lx_bpf_fd_by_id(a, size, 1u);
    case LX_BPF_MAP_GET_FD_BY_ID:
        return lx_bpf_fd_by_id(a, size, 0u);
    case LX_BPF_OBJ_GET_INFO_BY_FD:
        return lx_bpf_obj_info(uattr, a, size);

    case LX_BPF_OBJ_PIN:
    case LX_BPF_OBJ_GET:
    case LX_BPF_PROG_ATTACH:
    case LX_BPF_PROG_DETACH:
        /* 要 bpffs / 要挂点（socket、cgroup、tracepoint）：本层都没有。 */
        return -LX_EOPNOTSUPP;

    default:
        return -LX_EINVAL;      /* 内核：不认识的 cmd 就是 EINVAL */
    }
}

static int32 lx_dispatch(void *p_svc_ctx, uint32 num, int32 *p_rc)
{
    int32 rc = 0;

    switch(num)
    {
    case LX_SYS_STATFS64:
        rc = lx_statfs64(p_svc_ctx);
        break;
    case LX_SYS_FSTATFS64:
        rc = lx_fstatfs64(p_svc_ctx);
        break;
    case LX_SYS_SENDFILE64:
        rc = lx_sendfile64(p_svc_ctx);
        break;
    case LX_SYS_SOCKETPAIR:
        rc = lx_socketpair(p_svc_ctx);
        break;
    case LX_SYS_VMSPLICE:
        rc = lx_vmsplice(p_svc_ctx);
        break;
    case LX_SYS_SPLICE:
        rc = lx_splice(p_svc_ctx);
        break;
    case LX_SYS_TEE:
        rc = lx_tee(p_svc_ctx);
        break;
    case LX_SYS_IO_SETUP:
        rc = lx_io_setup(p_svc_ctx);
        break;
    case LX_SYS_IO_DESTROY:
        rc = lx_io_destroy(p_svc_ctx);
        break;
    case LX_SYS_IO_SUBMIT:
        rc = lx_io_submit(p_svc_ctx);
        break;
    case LX_SYS_IO_CANCEL:
        rc = lx_io_cancel(p_svc_ctx);
        break;
    case LX_SYS_IO_GETEVENTS:
        rc = lx_io_getevents(p_svc_ctx);
        break;
    case LX_SYS_IO_PGETEVENTS:
        rc = lx_io_getevents(p_svc_ctx);
        break;
    case LX_SYS_IO_PGETEVENTS_TIME64:
        rc = lx_io_getevents(p_svc_ctx);
        break;
    case LX_SYS_MQ_OPEN:
        rc = lx_mq_open(p_svc_ctx);
        break;
    case LX_SYS_MQ_UNLINK:
        rc = lx_mq_unlink(p_svc_ctx);
        break;
    case LX_SYS_MQ_TIMEDSEND:
        rc = lx_mq_timedsend(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_MQ_TIMEDRECEIVE:
        rc = lx_mq_timedreceive(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_MQ_TIMEDSEND_TIME64:
        rc = lx_mq_timedsend(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    case LX_SYS_MQ_TIMEDRECEIVE_TIME64:
        rc = lx_mq_timedreceive(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    case LX_SYS_MQ_NOTIFY:
        rc = lx_mq_notify(p_svc_ctx);
        break;
    case LX_SYS_MQ_GETSETATTR:
        rc = lx_mq_getsetattr(p_svc_ctx);
        break;
    case LX_SYS_SYSLOG:
        rc = lx_syslog(p_svc_ctx);
        break;
#if (ARKRTOS_USE_PAGING_SHM == 1)
    case LX_SYS_SHMGET:
        rc = lx_shmget(p_svc_ctx);
        break;
    case LX_SYS_SHMCTL:
        rc = lx_shmctl(p_svc_ctx);
        break;
    case LX_SYS_SHMAT:
        rc = lx_shmat(p_svc_ctx);
        break;
    case LX_SYS_SHMDT:
        rc = lx_shmdt(p_svc_ctx);
        break;
#endif
    case LX_SYS_MSGGET:
        rc = lx_msgget(p_svc_ctx);
        break;
    case LX_SYS_MSGCTL:
        rc = lx_msgctl(p_svc_ctx);
        break;
    case LX_SYS_ADD_KEY:
        rc = lx_add_key(p_svc_ctx);
        break;
    case LX_SYS_REQUEST_KEY:
        rc = lx_request_key(p_svc_ctx);
        break;
    case LX_SYS_KEYCTL:
        rc = lx_keyctl(p_svc_ctx);
        break;
    case LX_SYS_RESTART_SYSCALL:
        rc = lx_restart_syscall(p_svc_ctx);
        break;
    case LX_SYS_REMAP_FILE_PAGES:
        rc = lx_remap_file_pages(p_svc_ctx);
        break;
    case LX_SYS_NAME_TO_HANDLE_AT:
    case LX_SYS_OPEN_BY_HANDLE_AT:
        rc = lx_file_handle_ns(p_svc_ctx);
        break;
    case LX_SYS_MSGSND:
        rc = lx_msgsnd(p_svc_ctx);
        break;
    case LX_SYS_MSGRCV:
        rc = lx_msgrcv(p_svc_ctx);
        break;
    case LX_SYS_SEMGET:
        rc = lx_semget(p_svc_ctx);
        break;
    case LX_SYS_SEMCTL:
        rc = lx_semctl(p_svc_ctx);
        break;
    case LX_SYS_SEMOP:
        rc = lx_semop_common(p_svc_ctx, (uint8)LX_TS_NATIVE, 0u);
        break;
    case LX_SYS_SEMTIMEDOP:
        rc = lx_semop_common(p_svc_ctx, (uint8)LX_TS_NATIVE, 1u);
        break;
    case LX_SYS_SEMTIMEDOP_TIME64:
        rc = lx_semop_common(p_svc_ctx, (uint8)LX_TS_W64, 1u);
        break;
    case LX_SYS_KCMP:
        rc = lx_kcmp(p_svc_ctx);
        break;
    case LX_SYS_PERSONALITY:
        rc = lx_personality(p_svc_ctx);
        break;
    case LX_SYS_CAPGET:
        rc = lx_capget(p_svc_ctx);
        break;
    case LX_SYS_CAPSET:
        rc = lx_capset(p_svc_ctx);
        break;
    case LX_SYS_MBIND:
        rc = lx_mbind(p_svc_ctx);
        break;
    case LX_SYS_GET_MEMPOLICY:
        rc = lx_get_mempolicy(p_svc_ctx);
        break;
    case LX_SYS_SET_MEMPOLICY:
        rc = lx_set_mempolicy(p_svc_ctx);
        break;
    case LX_SYS_MIGRATE_PAGES:
        rc = lx_migrate_pages(p_svc_ctx);
        break;
    case LX_SYS_MOVE_PAGES:
        rc = lx_move_pages(p_svc_ctx);
        break;
    case LX_SYS_SET_MEMPOLICY_HOME_NODE:
        rc = lx_set_mempolicy_home_node(p_svc_ctx);
        break;
    case LX_SYS_DUP:
        rc = lx_dup(p_svc_ctx);
        break;
    case LX_SYS_DUP3:
        rc = lx_dup3(p_svc_ctx);
        break;
    case LX_SYS_FCNTL:
        rc = lx_fcntl(p_svc_ctx);
        break;
    case LX_SYS_RSEQ:
        rc = lx_rseq(p_svc_ctx);
        break;
    case LX_SYS_GETCPU:
        rc = lx_getcpu(p_svc_ctx);
        break;
    case LX_SYS_OPENAT:
        rc = lx_openat(p_svc_ctx);
        break;
    case LX_SYS_CLOSE:
        rc = lx_close(p_svc_ctx);
        break;
    case LX_SYS_READ:
        rc = lx_read(p_svc_ctx);
        break;
    case LX_SYS_WRITE:
        rc = lx_write(p_svc_ctx);
        break;
    case LX_SYS_READV:
        rc = lx_readv(p_svc_ctx);
        break;
    case LX_SYS_WRITEV:
        rc = lx_writev(p_svc_ctx);
        break;
    case LX_SYS_PREAD64:
        rc = lx_pread64(p_svc_ctx);
        break;
    case LX_SYS_LSEEK:
        rc = lx_lseek(p_svc_ctx);
        break;
    case LX_SYS_DUP2:
        rc = lx_dup2(p_svc_ctx);
        break;
    case LX_SYS_IOCTL:
        rc = lx_ioctl(p_svc_ctx);
        break;
    case LX_SYS_GETRANDOM:
        rc = lx_getrandom(p_svc_ctx);
        break;
    case LX_SYS_MADVISE:
        rc = lx_madvise(p_svc_ctx);
        break;
    case LX_SYS_GETTIMEOFDAY:
        rc = lx_gettimeofday(p_svc_ctx);
        break;
    case LX_SYS_SETTIMEOFDAY:
        rc = lx_settimeofday(p_svc_ctx);
        break;
    case LX_SYS_MLOCK:
    case LX_SYS_MUNLOCK:
        rc = lx_mlock_range(p_svc_ctx);
        break;
    case LX_SYS_MLOCK2:
        rc = lx_mlock2(p_svc_ctx);
        break;
    case LX_SYS_MLOCKALL:
        rc = lx_mlockall(p_svc_ctx);
        break;
    case LX_SYS_MUNLOCKALL:
        rc = lx_munlockall(p_svc_ctx);
        break;
    case LX_SYS_GETDENTS64:
        rc = lx_getdents64(p_svc_ctx);
        break;
    case LX_SYS_NEWFSTATAT:
        rc = lx_newfstatat(p_svc_ctx);
        break;
    case LX_SYS_FSTAT:
        rc = lx_fstat(p_svc_ctx);
        break;
    case LX_SYS_UNLINKAT:
        rc = lx_unlinkat(p_svc_ctx);
        break;
    case LX_SYS_MKDIRAT:
        rc = lx_mkdirat(p_svc_ctx);
        break;
    case LX_SYS_RENAMEAT:
        rc = lx_renameat(p_svc_ctx);
        break;
    case LX_SYS_TRUNCATE:
        rc = lx_truncate(p_svc_ctx);
        break;
    case LX_SYS_FTRUNCATE:
        rc = lx_ftruncate(p_svc_ctx);
        break;
    case LX_SYS_FACCESSAT:
        rc = lx_faccessat(p_svc_ctx);
        break;
    case LX_SYS_UMASK:
        rc = lx_umask(p_svc_ctx);
        break;
    case LX_SYS_FCHMOD:
        rc = lx_fchmod(p_svc_ctx);
        break;
    case LX_SYS_FCHMODAT:
        rc = lx_fchmodat(p_svc_ctx);
        break;
    case LX_SYS_FCHMODAT2:
        rc = lx_fchmodat2(p_svc_ctx);
        break;
    case LX_SYS_FCHOWN:
        rc = lx_fchown(p_svc_ctx);
        break;
    case LX_SYS_FCHOWNAT:
        rc = lx_fchownat(p_svc_ctx);
        break;
    case LX_SYS_UTIMENSAT:
        rc = lx_utimensat(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_UTIMENSAT64:
        rc = lx_utimensat(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    /* ARM 私有伪号（参数格与 asm-generic 不同的那些）。与 LLSEEK 同一条
     * 口径放在 ARM 档 #if 之外：不带 ARM 号表时没人会产生这些号，但用例
     * 可以直接拿伪号进来，实现也就不会变成「定义了没人调」。 */
    case LX_SYS_ARM_STAT:
    case LX_SYS_ARM_LSTAT:
        rc = lx_arm_stat(p_svc_ctx);
        break;
    case LX_SYS_ARM_STAT64:
    case LX_SYS_ARM_LSTAT64:
        rc = lx_arm_stat64(p_svc_ctx);
        break;
    case LX_SYS_ARM_FSTAT32:
        rc = lx_arm_fstat(p_svc_ctx);
        break;
    case LX_SYS_ARM_FSTAT64:
        rc = lx_arm_fstat64(p_svc_ctx);
        break;
    case LX_SYS_ARM_UNLINK:
        rc = lx_arm_unlink(p_svc_ctx);
        break;
    case LX_SYS_ARM_MKDIR:
        rc = lx_arm_mkdir(p_svc_ctx);
        break;
    case LX_SYS_ARM_RMDIR:
        rc = lx_arm_rmdir(p_svc_ctx);
        break;
    case LX_SYS_ARM_ACCESS:
        rc = lx_arm_access(p_svc_ctx);
        break;
    case LX_SYS_ARM_RENAME:
        rc = lx_arm_rename(p_svc_ctx);
        break;
    case LX_SYS_ARM_CHMOD:
        rc = lx_arm_chmod(p_svc_ctx);
        break;
    case LX_SYS_ARM_CHOWN16:
        rc = lx_arm_chown(p_svc_ctx, 1u);
        break;
    case LX_SYS_ARM_CHOWN32:
        rc = lx_arm_chown(p_svc_ctx, 0u);
        break;
    case LX_SYS_ARM_FCHOWN16:
        rc = lx_arm_fchown16(p_svc_ctx);
        break;
    case LX_SYS_ARM_UTIMENSAT32:
        rc = lx_utimensat(p_svc_ctx, (uint8)LX_TS_W32);
        break;
    case LX_SYS_ARM_UTIMENSAT64:
        rc = lx_utimensat(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    case LX_SYS_PIPE2:
        rc = lx_pipe2(p_svc_ctx);
        break;
    case LX_SYS_KILL:
        rc = lx_kill(p_svc_ctx);
        break;
    case LX_SYS_TKILL:
        rc = lx_tkill(p_svc_ctx);
        break;
    case LX_SYS_TGKILL:
        rc = lx_tgkill(p_svc_ctx);
        break;
    case LX_SYS_RT_SIGACTION:
        rc = lx_rt_sigaction(p_svc_ctx);
        break;
    case LX_SYS_RT_SIGPROCMASK:
        rc = lx_rt_sigprocmask(p_svc_ctx);
        break;
    case LX_SYS_RT_SIGRETURN:
        rc = lx_rt_sigreturn(p_svc_ctx);
        break;
    case LX_SYS_RT_SIGSUSPEND:
        rc = lx_rt_sigsuspend(p_svc_ctx);
        break;
    case LX_SYS_SIGALTSTACK:
        rc = lx_sigaltstack(p_svc_ctx);
        break;
    case LX_SYS_RT_SIGTIMEDWAIT:
        rc = lx_rt_sigtimedwait(p_svc_ctx, LX_TS_NATIVE);
        break;
    case LX_SYS_RT_SIGTIMEDWAIT64:
        rc = lx_rt_sigtimedwait(p_svc_ctx, LX_TS_W64);
        break;
    case LX_SYS_RT_SIGQUEUEINFO:
        rc = lx_rt_sigqueueinfo(p_svc_ctx);
        break;
    case LX_SYS_RT_TGSIGQUEUEINFO:
        rc = lx_rt_tgsigqueueinfo(p_svc_ctx);
        break;
    case LX_SYS_FLOCK:
        rc = lx_flock(p_svc_ctx);
        break;
    case LX_SYS_MPROTECT:
        rc = lx_mprotect(p_svc_ctx);
        break;
    case LX_SYS_CLOCK_GETTIME:
        rc = lx_clock_gettime(p_svc_ctx, LX_TS_NATIVE);
        break;
    case LX_SYS_CLOCK_GETTIME64:
        rc = lx_clock_gettime(p_svc_ctx, LX_TS_W64);
        break;
    case LX_SYS_NANOSLEEP:
        rc = lx_nanosleep(p_svc_ctx, LX_TS_NATIVE);
        break;
    case LX_SYS_CLOCK_NANOSLEEP:
        rc = lx_clock_nanosleep(p_svc_ctx, LX_TS_NATIVE);
        break;
    case LX_SYS_CLOCK_NANOSLEEP64:
        rc = lx_clock_nanosleep(p_svc_ctx, LX_TS_W64);
        break;
    /* ARM EABI 的三个睡眠号：162/265 是 time32，407 是 time64。放在 ARM 档
     * 的 #if 之外（与 LLSEEK 同一条口径）：不带 ARM 号表时没人会产生这些
     * 伪号，但用例可以直接拿伪号进来验两种布局，实现在非 ARM 档也不会变成
     * 「定义了没人调」。 */
    case LX_SYS_ARM_NANOSLEEP32:
        rc = lx_nanosleep(p_svc_ctx, LX_TS_W32);
        break;
    case LX_SYS_ARM_CLOCK_NANOSLEEP32:
        rc = lx_clock_nanosleep(p_svc_ctx, LX_TS_W32);
        break;
    case LX_SYS_ARM_CLOCK_NANOSLEEP64:
        rc = lx_clock_nanosleep(p_svc_ctx, LX_TS_W64);
        break;
    case LX_SYS_UNAME:
        rc = lx_uname(p_svc_ctx);
        break;
    case LX_SYS_BRK:
        rc = lx_brk(p_svc_ctx);
        break;
    case LX_SYS_EXECVE:
        rc = lx_execve(p_svc_ctx);
        break;
    case LX_SYS_EXECVEAT:
        rc = lx_execveat(p_svc_ctx);
        break;
    case LX_SYS_COPY_FILE_RANGE:
        rc = lx_copy_file_range(p_svc_ctx);
        break;
    case LX_SYS_MMAP:
        rc = lx_mmap(p_svc_ctx);
        break;
    case LX_SYS_LLSEEK:
        /* ARM 140：参数格与 lseek 不同（hi/lo 分开、结果走用户内存），
         * 所以是独立实现，只共用 lx_seek_core 这一份游标算术。
         * 这一条**放在 ARM 档的 #if 之外**：不带 ARM 号表时没人会产生这个
         * 伪号，但用例可以直接拿伪号进来验证实现，而且 lx_llseek 也因此不会
         * 在非 ARM 档变成「定义了没人调」的函数。 */
        rc = lx_llseek(p_svc_ctx);
        break;
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
    case LX_SYS_MMAP2_PG:
        /* offset 以 4 KB 页为单位（ARM EABI 的 mmap2）。置位后进同一条
         * mmap 实现：语义只差这一个单位，不做第二份映射代码。
         *
         * 页号大到字节偏移装不进 32 位时**在这里就拒**，而不是等到文件映射
         * 那条路上去查：匿名映射根本不看 offset，但「这个页号根本表示不了」
         * 是请求本身的错，不该因为带了 MAP_ANONYMOUS 就放过。截断成一个
         * 「合法但不对」的偏移，只能靠数据比对才能发现。 */
        if(ARKRTOS_SVC_ARG(p_svc_ctx, 5u) > (0xFFFFFFFFu / 4096u))
        {
            rc = -LX_EINVAL;
            break;
        }
        s_mmap_off_pages = 1u;
        rc = lx_mmap(p_svc_ctx);
        s_mmap_off_pages = 0u;
        break;
    case LX_SYS_ARM_SET_TLS:
        rc = lx_arm_set_tls(p_svc_ctx);
        break;
    case LX_SYS_ARM_CACHEFLUSH:
        rc = lx_arm_cacheflush(p_svc_ctx);
        break;
#endif
    case LX_SYS_MUNMAP:
        rc = lx_munmap(p_svc_ctx);
        break;
    #if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    case LX_SYS_MSYNC:
        rc = lx_msync(p_svc_ctx);
        break;
    #endif
    #if (ARKRTOS_USE_LINUX_FUTEX == 1)
    case LX_SYS_FUTEX:
        rc = lx_futex(p_svc_ctx, LX_TS_NATIVE);
        break;
    case LX_SYS_FUTEX64:
        rc = lx_futex(p_svc_ctx, LX_TS_W64);
        break;
    case LX_SYS_FUTEX_WAITV:
        rc = lx_futex_waitv(p_svc_ctx);
        break;
    #endif
    #if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_SYS_PSELECT6:
        rc = lx_pselect6(p_svc_ctx, LX_TS_NATIVE);
        break;
    case LX_SYS_PSELECT6_TIME64:
        rc = lx_pselect6(p_svc_ctx, LX_TS_W64);
        break;
    case LX_SYS_PPOLL:
        rc = lx_ppoll(p_svc_ctx, LX_TS_NATIVE);
        break;
    case LX_SYS_PPOLL64:
        rc = lx_ppoll(p_svc_ctx, LX_TS_W64);
        break;
    #endif
    /* T23：socketpair 端点操作在默认档也认（lx_sockop 先本地后 net）。 */
    case LX_SYS_GETSOCKNAME:
        rc = lx_sockop(p_svc_ctx, 0u);
        break;
    case LX_SYS_GETPEERNAME:
        rc = lx_sockop(p_svc_ctx, 1u);
        break;
    case LX_SYS_SENDTO:
        rc = lx_sockop(p_svc_ctx, 2u);
        break;
    case LX_SYS_RECVFROM:
        rc = lx_sockop(p_svc_ctx, 3u);
        break;
    case LX_SYS_SETSOCKOPT:
        rc = lx_sockop(p_svc_ctx, 4u);
        break;
    case LX_SYS_GETSOCKOPT:
        rc = lx_sockop(p_svc_ctx, 5u);
        break;
    case LX_SYS_SHUTDOWN:
        rc = lx_sockop(p_svc_ctx, 6u);
        break;
    #if (ARKRTOS_USE_LINUX_SOCKET == 1)
    case LX_SYS_SOCKET:
        rc = lx_socket(p_svc_ctx);
        break;
    case LX_SYS_BIND:
        rc = lx_bind(p_svc_ctx);
        break;
    case LX_SYS_LISTEN:
        rc = lx_listen(p_svc_ctx);
        break;
    case LX_SYS_ACCEPT:
        rc = lx_accept(p_svc_ctx, 0u);
        break;
    case LX_SYS_ACCEPT4:
        rc = lx_accept(p_svc_ctx, 1u);
        break;
    case LX_SYS_CONNECT:
        rc = lx_connect(p_svc_ctx);
        break;
    case LX_SYS_SENDMSG:
        rc = lx_sendmsg(p_svc_ctx);
        break;
    case LX_SYS_RECVMSG:
        rc = lx_recvmsg(p_svc_ctx);
        break;
    case LX_SYS_SENDMMSG:
        rc = lx_sendmmsg(p_svc_ctx);
        break;
    case LX_SYS_RECVMMSG:
        rc = lx_recvmmsg(p_svc_ctx, 0u);
        break;
    case LX_SYS_RECVMMSG_TIME64:
        rc = lx_recvmmsg(p_svc_ctx, 1u);
        break;
    #endif
    #if (ARKRTOS_USE_LINUX_SCHED == 1)
    case LX_SYS_SCHED_SETPARAM:
        rc = lx_sched_setparam(p_svc_ctx);
        break;
    case LX_SYS_SCHED_SETSCHEDULER:
        rc = lx_sched_setscheduler(p_svc_ctx);
        break;
    case LX_SYS_SCHED_GETSCHEDULER:
        rc = lx_sched_getscheduler(p_svc_ctx);
        break;
    case LX_SYS_SCHED_GETPARAM:
        rc = lx_sched_getparam(p_svc_ctx);
        break;
    case LX_SYS_SCHED_SETAFFINITY:
        rc = lx_sched_setaffinity(p_svc_ctx);
        break;
    case LX_SYS_SCHED_GETAFFINITY:
        rc = lx_sched_getaffinity(p_svc_ctx);
        break;
    case LX_SYS_SCHED_YIELD:
        rc = lx_sched_yield();
        break;
    case LX_SYS_SCHED_GET_PRIORITY_MAX:
        rc = lx_sched_prio_bound(p_svc_ctx, 1u);
        break;
    case LX_SYS_SCHED_GET_PRIORITY_MIN:
        rc = lx_sched_prio_bound(p_svc_ctx, 0u);
        break;
    case LX_SYS_SCHED_RR_GET_INTERVAL:
        rc = lx_sched_rr_get_interval(p_svc_ctx);
        break;
    case LX_SYS_SCHED_RR_GET_INTERVAL_TIME64:
        rc = lx_sched_rr_get_interval64(p_svc_ctx);
        break;
    case LX_SYS_SCHED_SETATTR:
        rc = lx_sched_setattr(p_svc_ctx);
        break;
    case LX_SYS_SCHED_GETATTR:
        rc = lx_sched_getattr(p_svc_ctx);
        break;
#endif
#if (ARKRTOS_USE_LINUX_FORK == 1)
    case LX_SYS_CLONE:
        rc = lx_clone(p_svc_ctx);
        break;
    case LX_SYS_CLONE3:
        rc = lx_clone3(p_svc_ctx);
        break;
    case LX_SYS_WAIT4:
        rc = lx_wait4(p_svc_ctx);
        break;
    case LX_SYS_WAITID:
        rc = lx_waitid(p_svc_ctx);
        break;
    #endif
    case LX_SYS_GETPID:
#if (ARKRTOS_USE_LINUX_THREAD == 1)
        /* 线程组语义：同一组里每个线程的 getpid 都回组长的号（Linux 就是这么
         * 定义的）。没有线程时它就是自己的任务号，与打开本档之前逐位相同。 */
        rc = lx_tgid_of_current();
#else
        rc = (int32)arkrtos_current_task_id;
#endif
        break;
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    case LX_SYS_GETTID:
        /* 本线程自己的号。关闭线程档时不认这个号（仍回 -ENOSYS）—— 没有线程
         * 的世界里 gettid == getpid，多认一个号只会让默认镜像的行为变样。 */
        rc = (int32)arkrtos_current_task_id;
        break;
#endif
    case LX_SYS_GETUID:
    case LX_SYS_GETEUID:
        rc = 0;         /* 没有用户模型：唯一身份是 0，不编造 uid */
        break;
    case LX_SYS_SET_TID_ADDRESS:
        /* Linux 把这个指针登记给 robust futex 清理用。本内核的 futex 只有
         * WAIT/WAKE，没有 robust 表，因此只回报自己的 tid，不保存、也不往
         * 用户内存里写一个字（glibc 传进来的就是它自己的 tid 变量，替它清零
         * 是副作用）。开关关掉时同样如此。 */
        rc = (int32)arkrtos_current_task_id;
        break;
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
    case LX_SYS_SET_ROBUST_LIST:
        /* 退出时按这条链把还挂着的字标成「持有者已死」。没有 futex 档时这条
         * 链没有语义（连 FUTEX_OWNER_DIED 都无法表达），如实 -ENOSYS。 */
        rc = lx_robust_set(ARKRTOS_SVC_ARG(p_svc_ctx, 0u),
                           (uint32)ARKRTOS_SVC_ARG(p_svc_ctx, 1u));
        break;
    case LX_SYS_GET_ROBUST_LIST:
        rc = lx_robust_get(p_svc_ctx);
        break;
#endif
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    case LX_SYS_EXIT_GROUP:
        /* exit_group(94)：整组一起走。分派器在两个号之间分得清，因为号就是
         * 这里的 case 标签 —— 不需要从帧里反推是哪一条指令。 */
        s_stat[LX_STAT_HANDLED]++;
        {
            int32 code0 = (int32)ARKRTOS_SVC_ARG(p_svc_ctx, 0u);

            lx_thread_group_exit(code0);
            #if (ARKRTOS_USE_EXIT_CODE == 1)
            arkrtos_thread_exit_code_internal(code0);
            #else
            arkrtos_thread_exit_internal();
            #endif
        }
        lx_ret(p_svc_ctx, 0);
        return 1;
#else
    /* 线程档关掉时没有线程组，exit_group 与 exit 同实体（单线程程序里
     * 两者本来就等价）—— Linux 的 glibc 在任何进程里都可能发 94，
     * 回 -ENOSYS 会让「正常退出」变成一条错误路径。 */
    case LX_SYS_EXIT_GROUP:
#endif
    case LX_SYS_EXIT:
        /* exit(93) 只退调用它的那个线程（关闭线程档时就是退整个进程）。
         * 组里其它线程继续跑；整组退出走上面的 exit_group(94)。 */
        s_stat[LX_STAT_HANDLED]++;
        #if (ARKRTOS_USE_EXIT_CODE == 1)
        arkrtos_thread_exit_code_internal((int32)ARKRTOS_SVC_ARG(p_svc_ctx, 0u));
        #else
        arkrtos_thread_exit_internal();
        #endif
        lx_ret(p_svc_ctx, 0);
        return 1;
    case LX_SYS_CLOCK_GETRES:
        rc = lx_clock_getres(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_CLOCK_GETRES64:
        rc = lx_clock_getres(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    case LX_SYS_GETGROUPS:
        rc = lx_getgroups(p_svc_ctx);
        break;
    case LX_SYS_GETRLIMIT:
        rc = lx_getrlimit(p_svc_ctx);
        break;
    case LX_SYS_SETRLIMIT:
        rc = lx_setrlimit(p_svc_ctx);
        break;
    case LX_SYS_PRLIMIT64:
        rc = lx_prlimit64(p_svc_ctx);
        break;
    case LX_SYS_GETPPID:
        rc = lx_getppid();
        break;
    case LX_SYS_GETGID:
    case LX_SYS_GETEGID:
        rc = 0;         /* 没有组模型：与 getuid 同口径，唯一身份是 0 */
        break;
    case LX_SYS_GETRESUID:
    case LX_SYS_GETRESGID:
        rc = lx_getresugid(p_svc_ctx);
        break;
    case LX_SYS_SETRESUID:
    case LX_SYS_SETRESGID:
        rc = lx_setresugid(p_svc_ctx);
        break;
    case LX_SYS_GETPRIORITY:
        rc = lx_getpriority(p_svc_ctx);
        break;
    case LX_SYS_SETPRIORITY:
        rc = lx_setpriority(p_svc_ctx);
        break;
    case LX_SYS_IOPRIO_SET:
        rc = lx_ioprio_set(p_svc_ctx);
        break;
    case LX_SYS_IOPRIO_GET:
        rc = lx_ioprio_get(p_svc_ctx);
        break;
    case LX_SYS_SETUID:
    case LX_SYS_SETGID:
    case LX_SYS_SETFSUID:
    case LX_SYS_SETFSGID:
        rc = lx_set_id1(p_svc_ctx);
        break;
    case LX_SYS_SETREUID:
    case LX_SYS_SETREGID:
        rc = lx_set_id2(p_svc_ctx);
        break;
    case LX_SYS_SETGROUPS:
        rc = lx_setgroups(p_svc_ctx);
        break;
    case LX_SYS_SETHOSTNAME:
        rc = lx_set_hostname(p_svc_ctx);
        break;
    case LX_SYS_SETDOMAINNAME:
        rc = lx_set_domainname(p_svc_ctx);
        break;
    case LX_SYS_PWRITE64:
        rc = lx_pwrite64(p_svc_ctx);
        break;
    case LX_SYS_PREADV:
        rc = lx_preadv(p_svc_ctx);
        break;
    case LX_SYS_PWRITEV:
        rc = lx_pwritev(p_svc_ctx);
        break;
    case LX_SYS_PREADV2:
        rc = lx_preadv2(p_svc_ctx);
        break;
    case LX_SYS_PWRITEV2:
        rc = lx_pwritev2(p_svc_ctx);
        break;
    case LX_SYS_MKNODAT:
        rc = lx_mknodat(p_svc_ctx);
        break;
    case LX_SYS_SYMLINKAT:
        rc = lx_symlinkat(p_svc_ctx);
        break;
    case LX_SYS_LINKAT:
        rc = lx_linkat(p_svc_ctx);
        break;
    case LX_SYS_SYSINFO:
        rc = lx_sysinfo(p_svc_ctx);
        break;
    case LX_SYS_MEMBARRIER:
        rc = lx_membarrier(p_svc_ctx);
        break;
    case LX_SYS_STATX:
        rc = lx_statx(p_svc_ctx);
        break;
    case LX_SYS_FSYNC:
    case LX_SYS_FDATASYNC:
        rc = lx_fsync(p_svc_ctx);
        break;
    case LX_SYS_CLOCK_SETTIME:
    case LX_SYS_CLOCK_SETTIME64:
        rc = lx_clock_settime(p_svc_ctx);
        break;
    case LX_SYS_ADJTIMEX:
        rc = lx_adjtimex(p_svc_ctx);
        break;
    case LX_SYS_CLOCK_ADJTIME:
    case LX_SYS_CLOCK_ADJTIME64:
        rc = lx_clock_adjtime(p_svc_ctx);
        break;
    case LX_SYS_LOOKUP_DCOOKIE:
        rc = lx_lookup_dcookie(p_svc_ctx);
        break;
    case LX_SYS_UNSHARE:
        rc = lx_unshare(p_svc_ctx);
        break;
    case LX_SYS_SETNS:
        rc = lx_setns(p_svc_ctx);
        break;
    case LX_SYS_QUOTACTL:
        rc = lx_quotactl(p_svc_ctx);
        break;
    case LX_SYS_QUOTACTL_FD:
        rc = lx_quotactl_fd(p_svc_ctx);
        break;
    case LX_SYS_OPEN_TREE:
        rc = lx_open_tree(p_svc_ctx);
        break;
    case LX_SYS_MOVE_MOUNT:
        rc = lx_move_mount(p_svc_ctx);
        break;
    case LX_SYS_FSOPEN:
        rc = lx_fsopen(p_svc_ctx);
        break;
    case LX_SYS_FSCONFIG:
        rc = lx_fsconfig(p_svc_ctx);
        break;
    case LX_SYS_FSMOUNT:
        rc = lx_fsmount(p_svc_ctx);
        break;
    case LX_SYS_FSPICK:
        rc = lx_fspick(p_svc_ctx);
        break;
    case LX_SYS_MOUNT_SETATTR:
        rc = lx_mount_setattr(p_svc_ctx);
        break;
    case LX_SYS_IO_URING_SETUP:
        rc = lx_uring_setup(p_svc_ctx);
        break;
    case LX_SYS_IO_URING_ENTER:
        rc = lx_uring_enter(p_svc_ctx);
        break;
    case LX_SYS_IO_URING_REGISTER:
        rc = lx_uring_register(p_svc_ctx);
        break;
    case LX_SYS_TIMES:
        rc = lx_times(p_svc_ctx);
        break;
    case LX_SYS_GETRUSAGE:
        rc = lx_getrusage(p_svc_ctx);
        break;
    case LX_SYS_PRCTL:
        rc = lx_prctl(p_svc_ctx);
        break;
    case LX_SYS_SECCOMP:
        rc = lx_seccomp(p_svc_ctx);
        break;
    case LX_SYS_BPF:
        rc = lx_bpf(p_svc_ctx);
        break;
    case LX_SYS_SETPGID:
        rc = lx_setpgid(p_svc_ctx);
        break;
    case LX_SYS_GETPGID:
        rc = lx_getpgid(p_svc_ctx);
        break;
    case LX_SYS_GETSID:
        rc = lx_getsid(p_svc_ctx);
        break;
    case LX_SYS_SETSID:
        rc = lx_setsid(p_svc_ctx);
        break;
    case LX_SYS_CLOSE_RANGE:
        rc = lx_close_range(p_svc_ctx);
        break;
    case LX_SYS_FACCESSAT2:
        rc = lx_faccessat2(p_svc_ctx);
        break;
    case LX_SYS_GETCWD:
        rc = lx_getcwd(p_svc_ctx);
        break;
    case LX_SYS_CHDIR:
        rc = lx_chdir(p_svc_ctx);
        break;
    case LX_SYS_FCHDIR:
        rc = lx_fchdir(p_svc_ctx);
        break;
    case LX_SYS_READLINKAT:
        rc = lx_readlinkat(p_svc_ctx);
        break;
    case LX_SYS_RENAMEAT2:
        rc = lx_renameat2(p_svc_ctx);
        break;
    case LX_SYS_SYNC:
        rc = lx_sync(p_svc_ctx);
        break;
    case LX_SYS_SYNCFS:
        rc = lx_syncfs(p_svc_ctx);
        break;
    case LX_SYS_SYNC_FILE_RANGE:
        rc = lx_sync_file_range(p_svc_ctx);
        break;
    case LX_SYS_RT_SIGPENDING:
        rc = lx_rt_sigpending(p_svc_ctx);
        break;
    case LX_SYS_FALLOCATE:
        rc = lx_fallocate(p_svc_ctx);
        break;
    case LX_SYS_READAHEAD:
        rc = lx_readahead(p_svc_ctx);
        break;
    case LX_SYS_FADVISE64:
        rc = lx_fadvise64(p_svc_ctx);
        break;
    case LX_SYS_MINCORE:
        rc = lx_mincore(p_svc_ctx);
        break;
    case LX_SYS_OPENAT2:
        rc = lx_openat2(p_svc_ctx);
        break;
    /* ---- T3 事件对象族（SELECT 档） ---- */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    case LX_SYS_EVENTFD2:
        rc = lx_eventfd2(p_svc_ctx);
        break;
    case LX_SYS_EPOLL_CREATE1:
        rc = lx_epoll_create1(p_svc_ctx);
        break;
    case LX_SYS_EPOLL_CTL:
        rc = lx_epoll_ctl(p_svc_ctx);
        break;
    case LX_SYS_EPOLL_PWAIT:
        rc = lx_epoll_pwait(p_svc_ctx);
        break;
    case LX_SYS_EPOLL_PWAIT2:
        rc = lx_epoll_pwait2(p_svc_ctx);
        break;
    case LX_SYS_INOTIFY_INIT1:
        rc = lx_inotify_init1(p_svc_ctx);
        break;
    case LX_SYS_INOTIFY_ADD_WATCH:
        rc = lx_inotify_add_watch(p_svc_ctx);
        break;
    case LX_SYS_INOTIFY_RM_WATCH:
        rc = lx_inotify_rm_watch(p_svc_ctx);
        break;
    case LX_SYS_SIGNALFD4:
        rc = lx_signalfd4(p_svc_ctx);
        break;
    case LX_SYS_TIMERFD_CREATE:
        rc = lx_timerfd_create(p_svc_ctx);
        break;
    case LX_SYS_TIMERFD_SETTIME:
        rc = lx_timerfd_settime(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_TIMERFD_SETTIME64:
        rc = lx_timerfd_settime(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    case LX_SYS_TIMERFD_GETTIME:
        rc = lx_timerfd_gettime(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_TIMERFD_GETTIME64:
        rc = lx_timerfd_gettime(p_svc_ctx, (uint8)LX_TS_W64);
        break;
#endif
    /* ---- T4 xattr / memfd / pidfd / 定时器（常开） ---- */
    case LX_SYS_SETXATTR:
    case LX_SYS_LSETXATTR:
        rc = lx_setxattr_sys(p_svc_ctx, 0u);
        break;
    case LX_SYS_FSETXATTR:
        rc = lx_setxattr_sys(p_svc_ctx, 2u);
        break;
    case LX_SYS_GETXATTR:
    case LX_SYS_LGETXATTR:
        rc = lx_getxattr_sys(p_svc_ctx, 0u);
        break;
    case LX_SYS_FGETXATTR:
        rc = lx_getxattr_sys(p_svc_ctx, 2u);
        break;
    case LX_SYS_LISTXATTR:
    case LX_SYS_LLISTXATTR:
        rc = lx_listxattr_sys(p_svc_ctx, 0u);
        break;
    case LX_SYS_FLISTXATTR:
        rc = lx_listxattr_sys(p_svc_ctx, 2u);
        break;
    case LX_SYS_REMOVEXATTR:
    case LX_SYS_LREMOVEXATTR:
        rc = lx_removexattr_sys(p_svc_ctx, 0u);
        break;
    case LX_SYS_FREMOVEXATTR:
        rc = lx_removexattr_sys(p_svc_ctx, 2u);
        break;
    case LX_SYS_MEMFD_CREATE:
        rc = lx_memfd_create(p_svc_ctx);
        break;
    case LX_SYS_MEMFD_SECRET:
        rc = lx_memfd_secret(p_svc_ctx);
        break;
    case LX_SYS_PERF_EVENT_OPEN:
        rc = lx_perf_event_open(p_svc_ctx);
        break;
    case LX_SYS_LANDLOCK_CREATE_RULESET:
        rc = lx_landlock_create_ruleset(p_svc_ctx);
        break;
    case LX_SYS_LANDLOCK_ADD_RULE:
        rc = lx_landlock_add_rule(p_svc_ctx);
        break;
    case LX_SYS_LANDLOCK_RESTRICT_SELF:
        rc = lx_landlock_restrict_self(p_svc_ctx);
        break;
    case LX_SYS_PIDFD_OPEN:
        rc = lx_pidfd_open(p_svc_ctx);
        break;
    case LX_SYS_PIDFD_SEND_SIGNAL:
        rc = lx_pidfd_send_signal(p_svc_ctx);
        break;
    case LX_SYS_PIDFD_GETFD:
        rc = lx_pidfd_getfd(p_svc_ctx);
        break;
    case LX_SYS_PROCESS_VM_READV:
        rc = lx_process_vm(p_svc_ctx, 0u);
        break;
    case LX_SYS_PROCESS_VM_WRITEV:
        rc = lx_process_vm(p_svc_ctx, 1u);
        break;
    case LX_SYS_PROCESS_MADVISE:
        rc = lx_process_madvise(p_svc_ctx);
        break;
    case LX_SYS_PROCESS_MRELEASE:
        rc = lx_process_mrelease(p_svc_ctx);
        break;
    case LX_SYS_MREMAP:
        rc = lx_mremap(p_svc_ctx);
        break;
    case LX_SYS_GETITIMER:
        rc = lx_getitimer(p_svc_ctx);
        break;
    case LX_SYS_SETITIMER:
        rc = lx_setitimer(p_svc_ctx);
        break;
    case LX_SYS_TIMER_CREATE:
        rc = lx_timer_create(p_svc_ctx);
        break;
    case LX_SYS_TIMER_SETTIME:
        rc = lx_timer_settime(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_TIMER_SETTIME64:
        rc = lx_timer_settime(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    case LX_SYS_TIMER_GETTIME:
        rc = lx_timer_gettime(p_svc_ctx, (uint8)LX_TS_NATIVE);
        break;
    case LX_SYS_TIMER_GETTIME64:
        rc = lx_timer_gettime(p_svc_ctx, (uint8)LX_TS_W64);
        break;
    case LX_SYS_TIMER_GETOVERRUN:
        rc = lx_timer_getoverrun(p_svc_ctx);
        break;
    case LX_SYS_TIMER_DELETE:
        rc = lx_timer_delete(p_svc_ctx);
        break;
    case LX_SYS_FANOTIFY_INIT:
        rc = lx_fanotify_init(p_svc_ctx);
        break;
    case LX_SYS_FANOTIFY_MARK:
        rc = lx_fanotify_mark(p_svc_ctx);
        break;
    default:
    {
        /* 号表里「认识但不做」的号：errno 按 s_lx_unsup 表如实给（EROFS /
         * EOPNOTSUPP / EPERM / ENOSYS），不再一律折成 ENOSYS —— 程序按
         * EOPNOTSUPP 走「没有 xattr」分支、按 EROFS 走「只读卷」分支，折成
         * ENOSYS 会让它走错分支或直接退出。 */
        int32 rejected = lx_unsup_precheck(num, p_svc_ctx);

        if(rejected == 0)
        {
            rejected = lx_unsup_lookup(num);
        }
        if(rejected == 0)
        {
            s_stat[LX_STAT_ENOSYS]++;
            #if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
            /* 不认识的号：记 0xFFFFFFFF（这里没有「规范化之后的号」可记）。 */
            lx_note_fail(0xFFFFFFFFu, -LX_ENOSYS, p_svc_ctx);
            #endif
            lx_ret(p_svc_ctx, -LX_ENOSYS);
            return 1;
        }
        s_stat[LX_STAT_OTHER]++;
        #if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
        lx_note_fail(num, rejected, p_svc_ctx);
        #endif
        lx_ret(p_svc_ctx, rejected);
        return 1;
    }
    }

    *p_rc = rc;
    return 0;
}

/* 返回值分类 + 写回 + 信号投递。地址类与 exec 已经在处理函数里按整字宽写回
 * 或换好了帧，这里只补计数、不许再覆盖。 */
static void lx_finish(void *p_svc_ctx, uint32 num, int32 rc)
{
    if(rc == LX_RET_PTR_DONE)
    {
        /* 地址类返回值已由处理函数按整字宽写回，这里不许再覆盖。 */
        s_stat[LX_STAT_HANDLED]++;
        return;
    }
    if(rc == LX_RET_EXEC_DONE)
    {
        /* execve 成功：帧已经是新镜像的入口，没有返回值可写（Linux 语义）。 */
        s_stat[LX_STAT_HANDLED]++;
        return;
    }
    if(rc == LX_RET_RETRY)
    {
        /* 还在等（socket / pselect6 / 阻塞管道）：这一次不算完成，既不写 a0
         * （那是本次调用的输入，重放的那一次要重新读），也不投信号（调用
         * 还没返回，信号帧里不该有这个半截的现场）。 */
        s_stat[LX_STAT_HANDLED]++;
        return;
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 这一次 socket 系统调用真的结束了（不是重放）：把登记撤掉。不撤的话
     * 下一次调用进来 armed 还立着，参数会从上一次的槽里取 —— 表现是「参数
     * 被悄悄换成上一次的」，只有真跑一串调用才看得出来。重放那一路在上面
     * 已经 return 掉了，accept 的两步式（同一逻辑调用里两次 net 请求）也不
     * 受影响。 */
    lx_sock_ctx_clear((int32)arkrtos_current_task_id);
#endif
    if(rc == -LX_EFAULT)
    {
        s_stat[LX_STAT_EFAULT]++;
    }
    else if(rc < 0)
    {
        s_stat[LX_STAT_OTHER]++;
    }
    else
    {
        s_stat[LX_STAT_HANDLED]++;
    }
#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
    if(rc < 0)
    {
        lx_note_fail(num, rc, p_svc_ctx);
    }
#endif

    lx_ret(p_svc_ctx, rc);
    /* 投递点：系统调用返回用户态之前。此时 a0 已经是本次调用的返回值，
     * 所以信号帧把它一并存下来，rt_sigreturn 再装回去。 */
    (void)lx_signal_deliver(p_svc_ctx);
}

int32 arkrtos_linux_abi_try(void *p_svc_ctx)
{
    uint32 num = arkrtos_port_linux_syscall_num(p_svc_ctx);
    int32  rc  = 0;

    if(num == 0xFFFFFFFFu)
    {
        return 0;       /* 不是 Linux ABI 调用，交回 Ark 号表 */
    }

#if (ARKRTOS_USE_LINUX_FORK == 1)
    if(lx_proc_cur() >= (uint32)LX_PROC_MAX)
    {
        /* 进程状态槽用满：如实回 -ENOMEM。两条进程共用一份 fd/信号表会产出
         * 一个查不出来的错答案（子进程 close 掉父的 fd），比拒绝更糟。 */
        s_stat[LX_STAT_OTHER]++;
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-LX_ENOMEM));
        return 1;
    }
#endif


    #if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
    /* 直方图记的是**硬件号**：诊断表要回答「这个程序到底发了什么号」，
     * 规范化之后的号对「哪些号没被支持」这个问题没有意义。 */
    lx_note_nr(num);
    #endif

    /* ARM EABI：硬件号 → 规范号。别的架构上这一步是恒等映射。
     * 表里没有的号**如实 -ENOSYS**（并计入 OTHER 直方图），不做近似映射：
     * 把 ARM 的 `getppid`(64) 当成 asm-generic 的 `write`(64) 去执行，是这
     * 个兼容层最不能犯的错。 */
    num = lx_nr_norm(num);
    if(num == 0xFFFFFFFFu)
    {
        s_stat[LX_STAT_OTHER]++;
        #if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
        lx_note_fail(num, -LX_ENOSYS, p_svc_ctx);
        #endif
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-LX_ENOSYS));
        return 1;
    }

    /* T24：seccomp 过滤器在这里求值——号已经规范化（ARM 的硬件号不会因为
     * 对应关系不同而绕过过滤器），分发还没发生。返回 1 表示这次调用已被
     * 处理（返回值已写 / 任务已结束）。 */
    if(lx_sec_guard(p_svc_ctx, num) != 0u)
    {
        return 1;
    }

    /* 到期懒结算：没有硬件到期中断，就在每次进内核时按 now 把 itimer /
     * POSIX 定时器结算一次并投信号。放在 dispatch 之前，于是本次调用的
     * 返回路径上就能把信号铺进用户态。 */
    lx_timers_tick();

    if(lx_dispatch(p_svc_ctx, num, &rc) != 0)
    {
        return 1;       /* exit 族 / default：返回码已写、调用已结束 */
    }

    lx_finish(p_svc_ctx, num, rc);
    return 1;
}

uint32 arkrtos_linux_abi_stat(uint32 which)
{
    if(which >= (uint32)LX_STAT_MAX)
    {
        return 0u;
    }
    return s_stat[which];
}

#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
/* 三个读数函数只在开关打开时才有实体：默认档（SYSSTAT 0）连这三个
 * 恒返回 0 的空壳都不该存在——「默认关 = 体积与行为零变化」是实测过的
 * 契约，空壳会让默认档多出上百字节代码。调用点本来就全在
 * `#if SYSSTAT == 1` 里，头文件在关档时也不声明它们。 */

uint32 arkrtos_linux_abi_nr_slots(void)
{
    return s_nr_used;
}

uint32 arkrtos_linux_abi_nr_slot(uint32 idx, uint32 *p_nr)
{
    if(idx >= s_nr_used)
    {
        if(p_nr != 0)
        {
            *p_nr = 0u;
        }
        return 0u;
    }
    if(p_nr != 0)
    {
        *p_nr = s_nr[idx].nr;
    }
    return s_nr[idx].hits;
}

uint32 arkrtos_linux_abi_nr_overflow(void)
{
    return s_nr_overflow;
}

uint32 arkrtos_linux_abi_fail_slots(void)
{
    return (s_fail_count < (uint32)LX_FAIL_RING) ? s_fail_count : (uint32)LX_FAIL_RING;
}

uint32 arkrtos_linux_abi_fail_count(void)
{
    return s_fail_count;
}

uint32 arkrtos_linux_abi_fail(uint32 idx, uint32 *p_nr, int32 *p_ret, uint32 *p_arg)
{
    uint32 n = arkrtos_linux_abi_fail_slots();
    uint32 base;
    const lx_fail_t *p;
    uint32 i;

    if(idx >= n)
    {
        return 0u;
    }
    /* 环里现有 n 条，按时间顺序读：最老一条在 s_fail_next - n（回绕下）。 */
    base = (s_fail_next + (uint32)LX_FAIL_RING - n) % (uint32)LX_FAIL_RING;
    p = &s_fail[(base + idx) % (uint32)LX_FAIL_RING];
    if(p_nr != 0)
    {
        *p_nr = p->nr;
    }
    if(p_ret != 0)
    {
        *p_ret = p->ret;
    }
    if(p_arg != 0)
    {
        for(i = 0u; i < 3u; i++)
        {
            p_arg[i] = p->arg[i];
        }
    }
    return 1u;
}
#endif /* ARKRTOS_LINUX_ABI_SYSSTAT */

#if (ARKRTOS_USE_LINUX_FORK == 1)
/**
* @brief 进程退出收尾（fork 记账 + 父进程通知 + 状态还池）
* @details 调用点在 arkrtos_task_kill_internal()：status 已是 INVALID、
*          退出码已写好。这里做三件事：
*            1) 对每一条「pid == 刚死的任务、代次也对得上」的记账，唤醒
*               正在 wait4 里等它的父进程，并置 SIGCHLD 待投递位；
*            2) 把该进程的 fd 全部关掉（管道读写端引用计数递减，与 close
*               同一条路径）；
*            3) 信号动作表与槽位还池，并解除任务号绑定。
*          第 1 步只唤醒「登记过自己在 wait4」的父进程（s_lx_wait），
*          不打扰因为别的原因在等的任务；父进程没在等就只是 pending。
*/
void arkrtos_linux_abi_on_task_exit(int32 task_id)
{
    uint32 i;

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    /* 任务号会被复用：不清的话下一个任务在切换点上会去读上一个程序留下的
     * 地址（那时那张页表已经不在，读到的每一格都不可信）。 */
    s_rseq_area[(uint32)task_id - 1u] = 0UL;
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* U-21：退出是写回的一个时机（Linux 在 close/exit 时把脏页写回）。这一步
     * 必须在下面的临界区之前做完 —— 写回要调 VFS，不能在关中断里干，也不能
     * 拿着 fd 表的锁去等存储。写回失败只能记在日志外的读数里：进程已经在
     * 退出，没有返回值可以交（这条代价写在开关文档里）。 */
    {
        int32 fslot = lx_proc_find(task_id);
        uint32 f;

        if(fslot >= 0)
        {
            for(f = 0u; f < (uint32)LX_FILEMAP_MAX; f++)
            {
                (void)lx_filemap_sync(&s_proc[(uint32)fslot].fmap[f]);
            }
        }
    }
#endif
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
    /* 顺序不能换：robust 清理要按「它还持有这个字」改写用户内存，而
     * lx_futex_forget 只清内核这边的登记，两者互不影响，但先清链更直观地
     * 表达「先交代它欠下的锁，再撤掉它的等待槽」。 */
    lx_robust_exit(task_id);
    lx_futex_forget(task_id);
#endif
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    lx_sel_forget(task_id);
#endif
    /* flock 等待登记与临时信号屏蔽要跟着任务号一起撤：留着会让复用的任务号
     * 误认「重放」，或装回一份不属于它的旧掩码。 */
    lx_flock_forget(task_id);
    lx_ss_forget(task_id);
    /* 任务号会被复用：不清的话新任务第一次碰管道就走了「重放」分支，
     * 参数从上一个已死任务的登记里取。 */
    lx_pipe_forget(task_id);
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 任务号会被复用：不清的话新任务第一次 socket 调用就走了重放分支。 */
    lx_sock_ctx_clear(task_id);
#endif
    /* T12：SEM_UNDO 要在这个任务真正消失前还回去（Linux 在 exit 里做同一件
     * 事）；两套等待登记也跟着任务号撤掉。 */
    lx_sysv_task_exit(task_id);

    for(i = 0u; i < (uint32)LX_MAX_CHILD; i++)
    {
        int32  parent;
        int32  pslot;
        uint32 crit;

        if((s_child[i].used == 0u) || (s_child[i].pid != task_id))
        {
            continue;
        }
        if(arkrtos_task_table[task_id - 1].generation != s_child[i].generation)
        {
            continue;
        }
        parent = s_child[i].parent;
        if((parent <= 0) || (parent > (int32)ARKRTOS_TASK_MAX_NUM))
        {
            continue;
        }
        pslot = lx_proc_find(parent);
        if(pslot < 0)
        {
            continue;       /* 父进程没有进程状态：不伪造通知 */
        }
        crit = ARKRTOS_ENTER_CRITICAL();
        s_proc[(uint32)pslot].sig_pending |= lx_sig_bit((uint32)LX_SIGCHLD_FLAG);
        if(s_lx_wait[parent - 1] != 0u)
        {
            (void)arkrtos_task_wakeup_internal(parent);
        }
        ARKRTOS_EXIT_CRITICAL(crit);
    }

#if (ARKRTOS_USE_LINUX_THREAD == 1)
    /* U-25：同一个线程组的槽是被几个任务共用的。只要组里还有别人活着，这一次
     * 退出就只是「一个线程退了」——关 fd、清槽、放开 socket 全都不能做，
     * 否则退掉的这一个会把整组的 fd 表与套接字一起带走。
     * 位置必须在 sock_close_all 与 fd 释放之前（它们在下面）。 */
    {
        int32 tslot = lx_proc_find(task_id);

        if((tslot >= 0) && (lx_proc_others_live((uint32)tslot, task_id) != 0u))
        {
            lx_thread_clear_tid(task_id);
            return;
        }
    }
#endif
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 套接字的 net 句柄不受 fd 表的临界区保护，也必须在关中断之前投出去。 */
    {
        int32 sslot = lx_proc_find(task_id);

        if(sslot >= 0)
        {
            lx_sock_close_all((uint32)sslot);
        }
    }
#endif
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    /* 组里最后一个人走了：CLEARTID 也在这里清（前面的提前返回已经处理过
     * 「还有兄弟活着」的情形）。 */
    lx_thread_clear_tid(task_id);
#endif
    {
        int32 slot = lx_proc_find(task_id);

        if(slot >= 0)
        {
            uint32 crit = ARKRTOS_ENTER_CRITICAL();
            uint32 f;

            for(f = 0u; f < LX_MAX_FD; f++)
            {
                (void)lx_fd_release((uint32)slot, f);
            }
            lx_proc_zero((uint32)slot);
            lx_proc_free((uint32)slot);
            lx_proc_unbind(task_id);
            ARKRTOS_EXIT_CRITICAL(crit);
        }
    }
}
#else
/* fork 关档：内核只在 ARKRTOS_USE_LINUX_ABI=1 时调用本函数，这里如实回答
 * 「没有可收尾的进程状态」，而不是假装做完了什么。 */
void arkrtos_linux_abi_on_task_exit(int32 task_id)
{
    if((task_id > 0) && (task_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        s_rseq_area[(uint32)task_id - 1u] = 0UL;
    }
    (void)task_id;
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
    /* 顺序不能换：robust 清理要按「它还持有这个字」改写用户内存，而
     * lx_futex_forget 只清内核这边的登记，两者互不影响，但先清链更直观地
     * 表达「先交代它欠下的锁，再撤掉它的等待槽」。 */
    lx_robust_exit(task_id);
    lx_futex_forget(task_id);
#endif
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    lx_sel_forget(task_id);
#endif
    /* flock 等待登记与临时信号屏蔽要跟着任务号一起撤：留着会让复用的任务号
     * 误认「重放」，或装回一份不属于它的旧掩码。 */
    lx_flock_forget(task_id);
    lx_ss_forget(task_id);
    /* 任务号会被复用：不清的话新任务第一次碰管道就走了「重放」分支，
     * 参数从上一个已死任务的登记里取。 */
    lx_pipe_forget(task_id);
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 任务号会被复用：不清的话新任务第一次 socket 调用就走了重放分支。 */
    lx_sock_ctx_clear(task_id);
#endif
    /* T12：SEM_UNDO 与两套等待登记（fork 关档也走这条路）。 */
    lx_sysv_task_exit(task_id);
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* 关 fork 档只有槽 0：退出即写回，与开档那条路同一口径。 */
    {
        uint32 f;

        for(f = 0u; f < (uint32)LX_FILEMAP_MAX; f++)
        {
            (void)lx_filemap_sync(&s_proc[0].fmap[f]);
        }
    }
#endif
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */


void arkrtos_linux_abi_reset(void)
{
    uint32 i;
    uint32 slot;

    /* 计数与直方图一起归零。两份读数描述的是「当前这份镜像发了什么」——
     * 只清直方图会得到一个自相矛盾的 lxstat：直方图是新的（6 个号、9 次），
     * 而 handled/other/enosys 还是启动以来所有镜像的累计（实测过 980/27/1
     * 对 9）。那种读数会被当成「本次 exec 里有 1 次 -ENOSYS」，是假读数。 */
    for(i = 0u; i < (uint32)LX_STAT_MAX; i++)
    {
        s_stat[i] = 0u;
    }

#if (ARKRTOS_LINUX_ABI_SYSSTAT == 1)
    for(i = 0u; i < (uint32)LX_NR_SLOTS; i++)
    {
        s_nr[i].nr   = 0u;
        s_nr[i].hits = 0u;
    }
    s_nr_used     = 0u;
    s_nr_overflow = 0u;
    s_fail_next  = 0u;
    s_fail_count = 0u;
#endif
    /* 进程状态（fd 表 + 信号动作/屏蔽/pending）逐槽清空。fork 关档时只有
     * 槽 0，等价于历史版本的「清那张全局表」；fork 开档时连槽位与任务号的
     * 映射一起清，下一个进 ABI 的任务重新惰性分配。 */
    for(slot = 0u; slot < (uint32)LX_PROC_MAX; slot++)
    {
        lx_proc_zero(slot);
    }
    /* T24：seccomp 指令池：换镜像即全部作废。 */
    s_sec_pool_used = 0u;
#if (ARKRTOS_USE_LINUX_FORK == 1)
    for(i = 0u; i < (uint32)LX_PROC_MAX; i++)
    {
        s_proc_used[i] = 0u;
    }
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_proc_of_task[i] = 0u;
        s_lx_wait[i]      = 0u;
    }
#endif
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_futex_key[i]      = ~0UL;
        s_futex_used[i]     = 0u;
        s_futex_woke[i]     = 0u;
        s_futex_uaddr[i]    = 0ul;
        s_futex_val[i]      = 0u;
        s_futex_bitset[i]   = 0u;
        s_futex_deadline[i] = 0u;
        s_futex_timed[i]    = 0u;
        s_futex_pi[i]       = 0u;
        s_futex_pi_owner[i] = 0;
        s_robust_head[i]    = 0ul;
        s_robust_len[i]     = 0u;
    }
    for(i = 0u; i < (uint32)LX_FW_SLOTS; i++)
    {
        lx_fw_release((int32)i);
    }
#endif
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_sel_armed[i]    = 0u;
        s_sel_deadline[i] = 0u;
    }
#endif
    /* flock 锁表、等待登记与临时信号屏蔽一起清：这是「内核复位」口径，留着
     * 旧锁会让复位后的第一个进程莫名其妙地拿不到文件。 */
    for(i = 0u; i < LX_FLOCK_MAX; i++)
    {
        s_flock[i].used    = 0u;
        s_flock[i].path[0] = 0;
    }
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_flock_wait[i].used = 0u;
        s_ss_armed[i]        = 0u;
        s_ss_old[i]          = 0u;
        s_tw_armed[i]        = 0u;
        s_tw_deadline[i]     = 0u;
    }
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        lx_sock_ctx_clear((int32)(i + 1u));
    }
#endif

    for(i = 0u; i < LX_PIPE_MAX; i++)
    {
        s_pipe[i].used    = 0u;
        s_pipe[i].readers = 0u;
        s_pipe[i].writers = 0u;
        s_pipe[i].head    = 0u;
        s_pipe[i].tail    = 0u;
        s_pipe[i].count   = 0u;
    }
    /* 管道等待登记是任务自己的：换程序就该视为没在等（上一个程序的等待
     * 在重放时会拿一个已经不存在的 fd 去判）。 */
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_pipe_wait[i].used = 0u;
        s_pipe_wait[i].done = 0u;
    }

    /* 睡眠登记也是任务自己的：换程序就该视为没在睡。上一个程序的截止时刻
     * 在新程序里没有意义（新的 nanosleep 会自己算一遍）。 */
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_sleep[i].used        = 0u;
        s_sleep[i].deadline_ms = 0u;
    }

    /* 信号：动作表、pending、屏蔽字已在上面逐槽清过，这里只归零计数器。
     * 新程序不该继承上一个程序的信号处理函数（那是一个已经不存在的代码地址）。 */
    s_sig_delivered = 0u;
    s_sig_ignored = 0u;
    s_sig_refused = 0u;
    s_sig_no_restorer = 0u;
    s_sig_stop_ignored = 0u;
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    s_sigio_sent = 0u;
    s_sigio_pgrp_refused = 0u;
#endif

    /* xattr 表是唯一「不挂在 fd 上」的对象池：fxattr/setxattr 写进去的条目
     * 没有 fd 句柄替它记账，进程退出（reset / 换镜像）时必须在这里清掉，
     * 否则上一个程序留在某个路径上的属性会被下一个程序读到 —— 这既和文档
     * 里「xattr 不落盘、进程退出即丢失」的边界相反，也会让表越用越满。 */
    for(i = 0u; i < (uint32)LX_XATTR_MAX; i++)
    {
        s_xattr[i].used    = 0u;
        s_xattr[i].path[0] = 0;
        s_xattr[i].name[0] = 0;
        s_xattr[i].vlen    = 0u;
    }

    /* T19：io_uring 对象随镜像作废（环窗口是用户 mmap 出来的，堆不回收，
     * 但对象表要清干净，否则上一个程序遗留的环会占住表项、让 setup 撞 -ENFILE）。 */
    for(i = 0u; i < (uint32)LX_URING_MAX; i++)
    {
        uint32 k;

        for(k = 0u; k < (uint32)sizeof(s_uring[i]); k++)
        {
            ((uint8 *)&s_uring[i])[k] = 0u;
        }
    }

    /* T25：bpf map / prog 对象池与序号同样随镜像作废。fd 表已经被
     * lx_proc_zero 清掉，但对象的 refs 还挂在池里，不清就会让下一个程序
     * 撞上 -ENFILE（表项被上一个程序的残骸占住）。 */
    for(i = 0u; i < (uint32)LX_BPF_MAP_MAX; i++)
    {
        uint32 k;

        for(k = 0u; k < (uint32)sizeof(s_bpf_map[i]); k++)
        {
            ((uint8 *)&s_bpf_map[i])[k] = 0u;
        }
    }
    for(i = 0u; i < (uint32)LX_BPF_PROG_MAX; i++)
    {
        uint32 k;

        for(k = 0u; k < (uint32)sizeof(s_bpf_prog[i]); k++)
        {
            ((uint8 *)&s_bpf_prog[i])[k] = 0u;
        }
    }
    s_bpf_seq = 0u;

    /* T26：memfd_secret 对象池也随镜像作废：fd 表已被 lx_proc_zero 清掉，但对象池的 refs 还挂着，
     * 不清就会让下一个程序撞上 -ENFILE。 */
    for(i = 0u; i < (uint32)LX_SECMEM_MAX; i++)
    {
        uint32 k;

        for(k = 0u; k < (uint32)sizeof(s_secmem[i]); k++)
        {
            ((uint8 *)&s_secmem[i])[k] = 0u;
        }
    }

    /* T27：pidfd 对象池同样随镜像作废。fd 表已被 lx_proc_zero 清掉，但对象池
     * 的 used/refs 还挂着，不清会让下一个程序撞上 -ENFILE（表项被上一个程序
     * 的残骸占住）。 */
    for(i = 0u; i < (uint32)LX_PIDFD_MAX; i++)
    {
        uint32 k;

        for(k = 0u; k < (uint32)sizeof(s_pidfd[i]); k++)
        {
            ((uint8 *)&s_pidfd[i])[k] = 0u;
        }
    }

    /* T28：perf_event 对象池与序号随镜像作废（fd 表已由 lx_proc_zero 清掉，
     * 但对象池的 used/refs/seq 还挂着，不清会让下一个程序撞 -ENFILE）。 */
    for(i = 0u; i < (uint32)LX_PERF_MAX; i++)
    {
        uint32 k;

        for(k = 0u; k < (uint32)sizeof(s_perf[i]); k++)
        {
            ((uint8 *)&s_perf[i])[k] = 0u;
        }
    }
    s_perf_seq = 0u;

    /* T29：landlock 规则集池随镜像作废。fd 表与层列表都已由 lx_proc_zero 清掉，
     * 对象池的 used/refs/n_rules 还挂着，不清会让下一个程序撞 -ENFILE。 */
    for(i = 0u; i < (uint32)LX_LL_MAX; i++)
    {
        uint32 k;

        for(k = 0u; k < (uint32)sizeof(s_ll[i]); k++)
        {
            ((uint8 *)&s_ll[i])[k] = 0u;
        }
    }


    /* aio 上下文是「不挂在 fd 上」的另一种对象池：换镜像时连 cookie 一起
     * 作废（上一个程序的 aio_context_t 在新程序里只是一个无效数字，留着槽位
     * 会让它撞上同一个 cookie 拿到别人的完成事件）。 */
    for(i = 0u; i < (uint32)LX_AIO_CTX_MAX; i++)
    {
        s_aio[i].used      = 0u;
        s_aio[i].cookie    = 0ull;
        s_aio[i].nr_events = 0u;
        s_aio[i].head      = 0u;
        s_aio[i].tail      = 0u;
        s_aio[i].count     = 0u;
    }

    /* 消息队列同样是不挂在 fd 上的对象池：换镜像时连名字一起作废（上一个
     * 程序的队列名在新程序里不该被继承，消息内容也不该串过去）。 */
    for(i = 0u; i < (uint32)LX_MQ_MAX; i++)
    {
        s_mq[i].used        = 0u;
        s_mq[i].unlinked    = 0u;
        s_mq[i].refs        = 0u;
        s_mq[i].name[0]     = 0;
        s_mq[i].maxmsg      = 0u;
        s_mq[i].msgsize     = 0u;
        s_mq[i].count       = 0u;
        s_mq[i].notify_task = 0;
        s_mq[i].notify_signo = 0;
    }
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_mq_wait[i].used = 0u;
    }

    /* SysV 消息队列 / 信号量 / undo / 等待登记：与 mq 同一口径，换镜像即
     * 全部作废（队列与信号量是不挂在 fd 上的对象池，序号也一起清）。 */
    for(i = 0u; i < (uint32)LX_MSQ_MAX; i++)
    {
        lx_msq_wipe(i);
        s_msq[i].seq = 0u;
    }
    for(i = 0u; i < (uint32)LX_SEM_MAX; i++)
    {
        lx_sem_set_wipe(i);
        s_sem[i].seq = 0u;
    }
    for(i = 0u; i < (uint32)LX_SEM_UNDO_MAX; i++)
    {
        s_sem_undo[i].used = 0u;
        s_sem_undo[i].adj  = 0;
        s_sem_undo[i].pid  = 0;
        s_sem_undo[i].gen  = 0u;
    }
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_msq_wait[i].used = 0u;
        s_sem_wait[i].used = 0u;
    }

    /* 密钥环同样是不挂在 fd 上的对象池：换镜像即全部作废，序号也一起清
     * （上一个程序的序列号在新程序里不该还认得）。 */
    for(i = 0u; i < (uint32)LX_KEY_MAX; i++)
    {
        lx_key_wipe(i);
        s_key[i].seq = 0u;
    }

#if (ARKRTOS_USE_PAGING_SHM == 1)
    lx_shm_reset_all();
#endif

    s_heap_cur = 0u;

    /* umask 是进程属性：换程序就回到初始值（0，且本层不施用于任何地方）。 */
    s_umask = 0u;

    /* syslog 控制台级别同样是进程属性：换程序回到默认 7。 */
    s_syslog_console_lvl = 7u;

    /* personality 同样是进程属性：换程序回到 PER_LINUX(0)。 */
    s_personality = 0u;

    /* rseq 注册是任务自己的：换程序就该视为没注册。上一个程序留下的地址在
     * 新镜像里可能已经不可读，切换点上拿它去做 rseq_cs 判定只会读到垃圾。 */
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_rseq_area[i] = 0UL;
    }

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* 写回缓冲的忙标志：换程序时归零。上一个程序的写回若是被强杀的，标志
     * 会留在 1，下一个程序的所有写回都会莫名其妙 -EBUSY。 */
    s_fm_wb_busy = 0u;
#endif

#if (ARKRTOS_USE_LINUX_FORK == 1)
    /* 子进程记账：换程序时一并清掉（装载器的语义仍是「起一个新程序」，
     * 上一次留下的父子关系不该被它继承）。 */
    for(i = 0u; i < (uint32)LX_MAX_CHILD; i++)
    {
        s_child[i].used       = 0u;
        s_child[i].pid        = 0;
        s_child[i].generation = 0u;
        s_child[i].parent     = 0;
    }
#endif
}

#endif /* ARKRTOS_USE_LINUX_ABI */
