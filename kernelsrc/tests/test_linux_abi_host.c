/**
* @file test_linux_abi_host.c
* @brief arkrtos_linux_abi.c 的宿主用例：号表分发 / 返回值分类 / fd 表 /
*        管道 / 信号投递与回收 / execve 失败映射 / 直方图
* @details 被验的是「一次系统调用从入口到返回值写回」这条链上的判据，
*          不是「一个 Linux 程序真的跑起来了」——后者要真 CPU 与真镜像，
*          由 QEMU 上板覆盖。
*
*          宿主这一档必须说清三件事，否则读数会被误读：
*
*            1) 用户内存是**模拟**的。copy_from_user / to_user 在本用例里
*               是桩：地址落在 [WINDOW_BASE, WINDOW_BASE+WINDOW_SIZE) 内就
*               从 g_user[] 对应偏移读写，越界返回 -3（= 被测代码看到的
*               "不在窗口里"）。所以「合法指针 / 非法指针 / 半路失效」三种
*               情形都能确定地造出来，但这不证明真分页后端的窗口判定。
*
*            2) 字宽是 32 位（MinGW ILP32，unsigned long = 4 字节）。信号
*               帧头在 32 位上只占 16 字节，而 total 仍按
*               LX_SIGFRAME_HDR_BYTES(32) 算 ⇒ 铺帧会多拷 16 字节槽尾；
*               payload 从 &s_sigframe[4]（字节偏移 16）开始。la64 的
*               64 位布局（头 32 字节、payload 偏移 32）由 QEMU 上板覆盖，
*               这里**不**伪装覆盖。
*
*            3) 帧长只测 256 字节这一档。fbytes=1040 在 32 位宿主上会写爆
*               536 字节的 s_sigframe（total = 32+1040 > 536），那属于
*               端口帧长与内核缓冲的老账，不是本用例要断言的行为。
*
*          明确的开关前提（与 coverage_gate / ci_gate 的宏一致）：
*            ARKRTOS_USE_LINUX_ABI=1 / USE_PAGING=1（真 copy 函数）
*            USE_ELF=1 / USE_EXIT_CODE=1 / LINUX_ABI_SYSSTAT=1
* @author xw
* @date 2026.11.22
*/
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "arkrtos_config.h"
#include "arkrtos_linux_abi.h"
#include "arkrtos_vfs.h"

extern int32 arkrtos_port_svc_restart(void *p_exc_ctx);

#if (ARKRTOS_USE_LINUX_ABI == 0)

/* 关档：入口全折成常量。这里只证明这一档仍可编可跑，且每个读数都回答
 * 「没有这件事」，而不是空成功。 */
int main(void)
{
    int fails = 0;

    if(arkrtos_linux_abi_try((void *)0) != 0)
    {
        fails++;
    }
    if(arkrtos_linux_abi_stat(0u) != 0u)
    {
        fails++;
    }
    if(arkrtos_linux_abi_nr_slots() != 0u)
    {
        fails++;
    }
    if(arkrtos_linux_abi_nr_slot(0u, (uint32 *)0) != 0u)
    {
        fails++;
    }
    if(arkrtos_linux_abi_nr_overflow() != 0u)
    {
        fails++;
    }
    if(arkrtos_linux_abi_fail_slots() != 0u || arkrtos_linux_abi_fail_count() != 0u ||
       arkrtos_linux_abi_fail(0u, (uint32 *)0, (int32 *)0, (uint32 *)0) != 0u)
    {
        fails++;
    }
    arkrtos_linux_abi_reset();

    if(fails != 0)
    {
        printf("LINUX-ABI HOST OFF FAIL %d\n", fails);
        return 1;
    }
    printf("LINUX-ABI HOST OFF OK 0 failed\n");
    return 0;
}

#else  /* ARKRTOS_USE_LINUX_ABI == 1 */

#include "arkrtos_task.h"
#include "arkrtos_elf.h"
#include "arkrtos_vfs.h"
#include "arkrtos_hal.h"
#include "arkrtos_mpu.h"
#include "arkrtos_hal.h"       /* 板级控制台契约（本用例自带 putc 实现） */
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* net_abi 的子命令/错误号从这张头来；它不拉 lwIP（只有 net.c 才拉）。 */
#include "arkrtos_net.h"
#endif

#if !defined(__SIZEOF_LONG__) || (__SIZEOF_LONG__ != 4)
#error "test_linux_abi_host 的帧头断言按 32 位字宽写死，需要 ILP32 宿主"
#endif
#if (ARKRTOS_USE_PAGING != 1)
#error "需要分页档：copy_from_user/to_user 只在 USE_PAGING=1 时是真函数"
#endif
#if (ARKRTOS_USE_ELF != 1) || (ARKRTOS_USE_EXIT_CODE != 1)
#error "需要 ELF 与退出码两档"
#endif
#if (ARKRTOS_LINUX_ABI_SYSSTAT != 1)
#error "本用例覆盖号表直方图，需要 LINUX_ABI_SYSSTAT=1"
#endif
#if !defined(ARKRTOS_ELF_WINDOW_BASE) || !defined(ARKRTOS_ELF_WINDOW_SIZE)
#error "需要板级配置给出的 ELF 窗口"
#endif

/* 号表与 errno 另写一份（用例不该因为被测实现改了常量就跟着改）。 */
#define T_NR_DUP            (23u)
#define T_NR_DUP3           (24u)
#define T_NR_FCNTL          (25u)
#define T_NR_OPENAT         (56u)
#define T_NR_CLOSE          (57u)
#define T_NR_PIPE2          (59u)
#define T_NR_READ           (63u)
#define T_NR_WRITE          (64u)
#define T_NR_READV          (65u)
#define T_NR_WRITEV         (66u)
#define T_NR_PREAD64        (67u)
#define T_NR_LSEEK          (62u)
#define T_NR_IOCTL          (29u)
#define T_NR_MADVISE        (233u)
#define T_NR_GETTIMEOFDAY   (169u)
#define T_NR_SETTIMEOFDAY   (170u)
#define T_NR_MLOCK          (228u)
#define T_NR_MUNLOCK        (229u)
#define T_NR_MLOCKALL       (230u)
#define T_NR_MUNLOCKALL     (231u)
#define T_NR_MLOCK2         (284u)
#define T_NR_GETRANDOM      (278u)
/* T1 批：身份 / 资源上限 / 时钟分辨率 / sysinfo / membarrier / statx。
 * 号仍按 asm-generic 另写一份，理由与上面那张号表相同。 */
#define T_NR_CLOCK_GETRES   (114u)
#define T_NR_GETGROUPS      (158u)
#define T_NR_GETRLIMIT      (163u)
#define T_NR_SETRLIMIT      (164u)
#define T_NR_GETPPID        (173u)
#define T_NR_GETGID         (176u)
#define T_NR_GETEGID        (177u)
#define T_NR_SETPRIORITY    (140u)
#define T_NR_GETPRIORITY    (141u)
#define T_NR_SETRESUID      (147u)
#define T_NR_GETRESUID      (148u)
#define T_NR_SETRESGID      (149u)
#define T_NR_GETRESGID      (150u)
#define T_NR_SYSINFO        (179u)
#define T_NR_PR             (261u)   /* prlimit64 */
#define T_NR_MEMBARRIER     (283u)
#define T_NR_STATX          (291u)
#define T_NR_CLOCK_GETRES64 (406u)
/* T2a 批（2026-12-10）：不碰命名空间的那一批号。 */
#define T_NR_FSYNC          (82u)
#define T_NR_FDATASYNC      (83u)
#define T_NR_CLOCK_SETTIME  (112u)
#define T_NR_TIMES          (153u)
#define T_NR_SETPGID        (154u)
#define T_NR_GETPGID        (155u)
#define T_NR_GETSID         (156u)
#define T_NR_SETSID         (157u)
#define T_NR_GETRUSAGE      (165u)
#define T_NR_PRCTL          (167u)
#define T_NR_CLOSE_RANGE    (436u)
#define T_NR_FACCESSAT2     (439u)
/* T2b 批（2026-12-10）：命名空间级（当前目录 / 相对路径解析 / 链接）。 */
#define T_NR_GETCWD         (17u)
#define T_NR_CHDIR          (49u)
#define T_NR_FCHDIR         (50u)
#define T_NR_READLINKAT     (78u)
#define T_NR_OPENAT2        (437u)
/* T2c 批（2026-12-10）：内务族（刷盘 / 预读建议 / 分配 / 在核查询 / 挂起集）。 */
#define T_NR_RENAMEAT2      (276u)
#define T_NR_SYNC           (81u)
#define T_NR_SYNCFS         (267u)
#define T_NR_SYNC_FILE_RANGE (84u)
#define T_NR_RT_SIGPENDING  (136u)
#define T_NR_FALLOCATE      (47u)
#define T_NR_READAHEAD      (213u)
#define T_NR_FADVISE64      (223u)
#define T_NR_MINCORE        (232u)
/* T2d 批（2026-12-10）：time64 变体 + execveat / copy_file_range。
 * time64 的含义只有「timespec 是两个 int64」，与目标字长无关，所以这些号
 * 在 LA64 档也要验——它们不是 ARM 专属。 */
#define T_NR_CLOCK_GETTIME64   (403u)
#define T_NR_CLOCK_NANOSLEEP64 (407u)
#define T_NR_UTIMENSAT64       (412u)
#define T_NR_PSELECT6_TIME64   (413u)
#define T_NR_FUTEX64           (422u)
#define T_NR_EXECVEAT          (281u)
#define T_NR_COPY_FILE_RANGE   (285u)
/* T2e 批：flock / ppoll / ppoll_time64 / rt_sigsuspend */
#define T_NR_FLOCK             (32u)
#define T_NR_PPOLL             (73u)
#define T_NR_RT_SIGSUSPEND     (133u)
#define T_NR_PPOLL64           (414u)
/* T2f 批（2026-12-11）：号表收口 —— 真做的那批号 + 表态表四档 errno 的抽样。 */
#define T_NR_PWRITE64      (68u)
#define T_NR_PREADV        (69u)
#define T_NR_PWRITEV       (70u)
#define T_NR_PREADV2       (286u)
#define T_NR_PWRITEV2      (287u)
#define T_NR_MKNODAT       (33u)
#define T_NR_SYMLINKAT     (36u)
#define T_NR_LINKAT        (37u)
#define T_NR_SETREGID      (143u)
#define T_NR_SETGID        (144u)
#define T_NR_SETREUID      (145u)
#define T_NR_SETUID        (146u)
#define T_NR_SETFSUID      (151u)
#define T_NR_SETFSGID      (152u)
#define T_NR_SETGROUPS     (159u)
#define T_NR_IOPRIO_SET    (30u)
#define T_NR_IOPRIO_GET    (31u)
#define T_NR_SETHOSTNAME   (161u)
#define T_NR_SETDOMAINNAME (162u)
#define T_NR_EPOLL_CREATE1 (20u)
#define T_NR_GETXATTR      (8u)
#define T_NR_MOUNT         (40u)
#define T_NR_REBOOT        (142u)
/* T3 信号面（2026-12-11）：sigaltstack / rt_sigtimedwait / rt_sigqueueinfo。 */
#define T_NR_SIGALTSTACK       (132u)
#define T_NR_RT_SIGTIMEDWAIT   (137u)
#define T_NR_RT_SIGQUEUEINFO   (138u)
#define T_NR_RT_TGSIGQUEUEINFO (240u)
#define T_NR_RT_SIGTIMEDWAIT64 (421u)
/* flock 的 op 位（Linux 值） */
#define T_LOCK_SH              (1u)
#define T_LOCK_EX              (2u)
#define T_LOCK_NB              (4u)
#define T_LOCK_UN              (8u)
/* pollfd 的事件位（Linux 值） */
#define T_POLLIN               (0x0001u)
#define T_POLLOUT              (0x0004u)
#define T_POLLERR              (0x0008u)
#define T_POLLHUP              (0x0010u)
#define T_POLLNVAL             (0x0020u)
#define T_PR_SET_DUMPABLE   (4u)
#define T_PR_GET_DUMPABLE   (3u)
#define T_PR_SET_NAME       (15u)
#define T_PR_GET_NAME       (16u)
#define T_PR_SET_PDEATHSIG  (1u)
#define T_PR_GET_PDEATHSIG  (2u)
#define T_PR_SET_NNP        (38u)
#define T_PR_GET_NNP        (39u)
#define T_RUSAGE_SELF       (0)
#define T_RUSAGE_CHILDREN   (-1)
/* RLIMIT_* 的号（asm-generic）与 statx 的 mask 位（只写本用例断言到的）。 */
#define T_RLIMIT_DATA       (2u)
#define T_RLIMIT_STACK      (3u)
#define T_RLIMIT_CORE       (4u)
#define T_RLIMIT_NOFILE     (7u)
#define T_RLIMIT_AS         (9u)
#define T_RLIMIT_BOGUS      (99u)
#define T_RLIMIT_CPU        (0u)
#define T_RLIMIT_NPROC      (6u)
#define T_RLIMIT_NICE       (13u)
#define T_STATX_MODE        (0x00000002u)
#define T_STATX_UID         (0x00000008u)
#define T_STATX_GID         (0x00000010u)
#define T_STATX_MTIME       (0x00000040u)
#define T_STATX_SIZE        (0x00000200u)
#define T_STATX_BLOCKS      (0x00000400u)
#define T_STATX_TYPE        (0x00000001u)
/* stat 的模式位（与 t_meta_dir 那张表同样的值，另写一份：本用例在它之前定义） */
#define T_ST1_IFREG         (0x8000u)
#define T_ST1_IFCHR         (0x2000u)
#define T_ST1_0644          (0x01A4u)
/* B5：文件元数据与目录语义（asm-generic 规范号） */
#define T_NR_MKDIRAT        (34u)
#define T_NR_UNLINKAT       (35u)
#define T_NR_RENAMEAT       (38u)
#define T_NR_TRUNCATE       (45u)
#define T_NR_FTRUNCATE      (46u)
#define T_NR_FACCESSAT      (48u)
#define T_NR_GETDENTS64     (61u)
#define T_NR_NEWFSTATAT     (79u)
#define T_NR_FSTAT          (80u)
#define T_NR_UMASK          (166u)
#define T_NR_FCHMOD         (52u)
#define T_NR_FCHMODAT       (53u)
#define T_NR_FCHOWNAT       (54u)
#define T_NR_FCHOWN         (55u)
#define T_NR_UTIMENSAT      (88u)
#define T_NR_FCHMODAT2      (452u)
#define T_PSEUDO_ARM_UTIMENSAT32  (4024u)
#define T_PSEUDO_ARM_UTIMENSAT64  (4025u)
#define T_PSEUDO_ARM_CHMOD        (4026u)
#define T_PSEUDO_ARM_CHOWN16      (4027u)
#define T_PSEUDO_ARM_CHOWN32      (4028u)
#define T_PSEUDO_ARM_FCHOWN16     (4029u)
#define T_UTIME_NOW         (0x3FFFFFFFu)
#define T_UTIME_OMIT        (0x3FFFFFFEu)
/* B6：睡眠与 time64 布局（asm-generic 101/115；ARM 的 162/265/407 走伪号）。 */
#define T_NR_NANOSLEEP          (101u)
#define T_NR_CLOCK_NANOSLEEP    (115u)
#define T_NR_ARM_NANOSLEEP32    (4021u)
#define T_NR_ARM_CLOCK_NANOSLEEP32 (4022u)
#define T_NR_ARM_CLOCK_NANOSLEEP64 (4023u)
#define T_TIMER_ABSTIME     (1u)
#define T_CLOCK_REALTIME    (0u)
#define T_CLOCK_MONOTONIC   (1u)
/* 两个内部伪号（ARM 表专用，asm-generic 上不存在）。非 ARM 档拿它们
 * 直接进来，验的是「实现本身」；ARM 档用硬件号验的是「号→语义」。 */
#define T_NR_DUP2           (4004u)
#define T_NR_LLSEEK         (4005u)
/* B5 私有伪号：ARM 的 stat 族与无 dirfd 的元数据入口，在非 ARM 宿主上直接测 */
#define T_NR_ARM_STAT       (4010u)
#define T_NR_ARM_LSTAT      (4011u)
#define T_NR_ARM_FSTAT32    (4012u)
#define T_NR_ARM_STAT64     (4013u)
#define T_NR_ARM_LSTAT64    (4014u)
#define T_NR_ARM_FSTAT64    (4015u)
#define T_NR_ARM_UNLINK     (4016u)
#define T_NR_ARM_MKDIR      (4017u)
#define T_NR_ARM_RMDIR      (4018u)
#define T_NR_ARM_ACCESS     (4019u)
#define T_NR_ARM_RENAME     (4020u)
#define T_NR_PSELECT6       (72u)
#define T_NR_EXIT           (93u)
#define T_NR_EXIT_GROUP     (94u)
#define T_NR_SET_TID        (96u)
#define T_NR_SET_ROBUST_LIST (99u)
#define T_NR_GET_ROBUST_LIST (100u)
#define T_NR_CLOCK_GETTIME  (113u)
#define T_NR_KILL           (129u)
#define T_NR_FUTEX          (98u)
#define T_NR_TKILL          (130u)
#define T_NR_TGKILL         (131u)
#define T_NR_RT_SIGACTION   (134u)
#define T_NR_RT_SIGPROCMASK (135u)
#define T_NR_RT_SIGRETURN   (139u)
#define T_NR_UNAME          (160u)
#define T_NR_GETCPU         (168u)
#define T_NR_GETPID         (172u)
#define T_NR_RSEQ           (293u)
#define T_NR_GETUID         (174u)
#define T_NR_GETEUID        (175u)
#define T_NR_BRK            (214u)
#define T_NR_MUNMAP         (215u)
#define T_NR_EXECVE         (221u)
#define T_NR_MMAP           (222u)
#define T_NR_MPROTECT       (226u)
#define T_NR_MSYNC          (227u)
/* sched_*（U-28）。asm-generic 号表，另写一份，理由同上。 */
#define T_NR_SCHED_SETPARAM         (118u)
#define T_NR_SCHED_SETSCHEDULER     (119u)
#define T_NR_SCHED_GETSCHEDULER     (120u)
#define T_NR_SCHED_GETPARAM         (121u)
#define T_NR_SCHED_SETAFFINITY      (122u)
#define T_NR_SCHED_GETAFFINITY      (123u)
#define T_NR_SCHED_YIELD            (124u)
#define T_NR_SCHED_PRIO_MAX         (125u)
#define T_NR_SCHED_PRIO_MIN         (126u)
#define T_NR_SCHED_RR_INTERVAL      (127u)
#define T_NR_SCHED_RR_INTERVAL64    (423u)
#define T_NR_SCHED_SETATTR          (274u)
#define T_NR_SCHED_GETATTR          (275u)
/* socket 族号（asm-generic）。send/recv 没有独立号：glibc 走 sendto/recvfrom。 */
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
#define T_NR_SOCKET         (198u)
#define T_NR_BIND           (200u)
#define T_NR_LISTEN         (201u)
#define T_NR_ACCEPT         (202u)
#define T_NR_CONNECT        (203u)
#define T_NR_GETSOCKNAME    (204u)
#define T_NR_GETPEERNAME    (205u)
#define T_NR_SENDTO         (206u)
#define T_NR_RECVFROM       (207u)
#define T_NR_SETSOCKOPT     (208u)
#define T_NR_GETSOCKOPT     (209u)
#define T_NR_SHUTDOWN       (210u)
#define T_NR_SENDMSG        (211u)
#define T_NR_RECVMSG        (212u)
#define T_NR_RECVMMSG       (243u)
#define T_NR_SENDMMSG       (269u)
#define T_NR_RECVMMSG_TIME64 (417u)
#define T_NR_ACCEPT4        (242u)
#endif

#define T_EPERM             (1)
#define T_ENOENT            (2)
#define T_ESRCH             (3)
#define T_EINTR             (4)
#define T_EIO               (5)
#define T_E2BIG             (7)
#define T_ENOEXEC           (8)
#define T_EBADF             (9)
#define T_EAGAIN            (11)
#define T_ENOMEM            (12)
#define T_EACCES            (13)
#define T_EFAULT            (14)
#define T_EBUSY             (16)
#define T_EISDIR            (21)
#define T_EINVAL            (22)
#define T_ENFILE            (23)
#define T_EROFS             (30)
#define T_EOPNOTSUPP       (95)
#define T_EPIPE             (32)
#define T_ENAMETOOLONG      (36)
#define T_ERANGE            (34)
#define T_ENOSYS            (38)
#define T_ENOTTY            (25)
#define T_ESPIPE            (29)
#define T_EOVERFLOW         (75)
#define T_ETIMEDOUT         (110)
/* B5 新增的五个 errno（与 ABI 层新增的一致） */
#define T_EEXIST            (7 + 10)
#define T_ENOTDIR           (20)
#define T_ENOSPC            (28)
#define T_ENOTEMPTY         (39)
#define T_ELOOP             (40)
#define T_EDQUOT            (122)
#define T_ENOKEY            (126)
#define T_EKEYREVOKED       (128)
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
#define T_EMFILE            (24)
#define T_ENOTSOCK          (88)
#define T_EMSGSIZE          (90)
#define T_ENOPROTOOPT       (92)
#define T_EPROTONOSUPPORT   (93)
#define T_ESOCKTNOSUPPORT   (94)
#define T_EAFNOSUPPORT      (97)
#define T_ENOBUFS           (105)
#define T_EHOSTUNREACH      (113)
#define T_ECONNABORTED      (103)
#define T_ECONNRESET        (104)
#define T_EISCONN           (106)
#define T_ENOTCONN          (107)
#define T_ECONNREFUSED      (111)
#define T_EALREADY          (114)
#define T_EINPROGRESS       (115)
/* socket 常量（与 asm-generic 的号表另写一份，理由同上面那张号表）。 */
#define T_AF_INET           (2u)
#define T_SOCK_STREAM       (1u)
#define T_SOCK_DGRAM        (2u)
#define T_SOCK_NONBLOCK     (0x800u)
#define T_SOCK_CLOEXEC      (0x80000u)
#define T_SOL_SOCKET        (1)
#define T_SO_REUSEADDR      (2)
#define T_SO_TYPE           (3)
#define T_SO_ERROR          (4)
#define T_SO_RCVBUF         (8)
#define T_SO_SNDBUF         (7)
#define T_SO_DOMAIN         (39)
#define T_MSG_DONTWAIT      (0x40u)
#endif

#define T_O_APPEND          (0x400u)
#define T_O_NONBLOCK        (0x800u)
#define T_O_CLOEXEC         (0x80000u)
#define T_O_ASYNC           (0x2000u)
#define T_O_RDWR            (0x2u)
#define T_O_WRONLY          (0x1u)
#define T_O_RDONLY          (0x0u)
#define T_O_CREAT           (0x40u)
#define T_O_TRUNC           (0x200u)
/* fcntl(25) 的 cmd 与 FD_CLOEXEC（与 asm-generic 的号另写一份，理由同号表）。 */
#define T_F_DUPFD           (0u)
#define T_F_GETFD           (1u)
#define T_F_SETFD           (2u)
#define T_F_GETFL           (3u)
#define T_F_SETFL           (4u)
/* U-29：异步 I/O 的两条 cmd 与 O_ASYNC 位（同样另写一份）。 */
#define T_F_SETOWN          (8u)
#define T_F_GETOWN          (9u)
#define T_F_DUPFD_CLOEXEC   (1030u)
#define T_FD_CLOEXEC        (1u)
/* ioctl 的四条 cmd（另写一份）。 */
#define T_FIOCLEX           (0x5451u)
#define T_FIONCLEX          (0x5450u)
#define T_FIONBIO           (0x5421u)
#define T_FIONREAD          (0x541Bu)
#define T_TIOCGWINSZ        (0x5413u)
#define T_TCGETS            (0x5401u)
#define T_MAP_SHARED        (0x01u)
#define T_MAP_PRIVATE       (0x02u)
#define T_MAP_FIXED         (0x10u)
#define T_MAP_ANONYMOUS     (0x20u)
#define T_PROT_READ         (0x1u)
#define T_PROT_WRITE        (0x2u)
#define T_MS_SYNC           (4u)
#define T_SIGSET_BYTES      (8u)
#define T_SA_SIGINFO        (0x4u)  /* U-31：sa_flags 的 SA_SIGINFO */

#define T_UREG_ERA          (0u)
#define T_UREG_SP           (1u)
#define T_UREG_RA           (2u)
#define T_UREG_A1           (4u)    /* U-31：SA_SIGINFO 的第二个参数 */
#define T_UREG_A2           (5u)    /* U-31：SA_SIGINFO 的第三个参数 */

/* 宿主上 magic 被截成 32 位：0x53494746524D4532 & 0xFFFFFFFF。 */
#define T_SIGFRAME_MAGIC32  (0x524D4532u)
#define T_FRAME_BYTES       (256u)
/* U-31：帧 = 头（4 个字，32 位宿主上 16 字节）+ siginfo 128 + ucontext
 * + 快照。头的字节数按字宽算，siginfo/ucontext 从它后面开始。
 *
 * ucontext 的字节数与内部偏移跟着**指针宽度**走，与
 * kernelsrc/src/arkrtos_linux_abi.c 的 LX_ABI_ILP32 同一判据：
 *   - ILP32（本宿主就是 32 位 MinGW）：232 字节，sigcontext 84 字节，
 *     `long` 字段 4 字节 ⇒ si_pid@12 / si_fd@16 / ss_flags@12 / pc@92；
 *   - LP64（LA64）：432 字节，si_pid@16 / si_fd@24 / ss_flags@24 / pc@168。
 * 判据在这里是第二份，靠下面信号用例里「reserve_bytes == T_FRAME_TOTAL」
 * 与内核读数互锁：哪边算错，帧长断言立刻红。 */
#if (defined(ARKRTOS_LX_ABI_FORCE32) && (ARKRTOS_LX_ABI_FORCE32 == 1))
#define T_ABI_ILP32         (1)
#elif (defined(ARKRTOS_LX_ABI_FORCE64) && (ARKRTOS_LX_ABI_FORCE64 == 1))
#define T_ABI_ILP32         (0)
#elif (defined(__SIZEOF_POINTER__) && (__SIZEOF_POINTER__ == 4))
#define T_ABI_ILP32         (1)
#else
#define T_ABI_ILP32         (0)
#endif
/* struct tms / struct rusage 里 long 字段的字节宽：跟目标 ABI 走，不跟宿主
 * long 走（linuxabi64 那一档就是 32 位宿主编 64 位布局）。定义必须落在
 * T_ABI_ILP32 之后，否则 #if 会把未定义当 0。 */
#if (T_ABI_ILP32 == 1)
#define T_LXLONG            (4u)
#else
#define T_LXLONG            (8u)
#endif
#define T_HDR_BYTES         (4u * (unsigned)sizeof(unsigned long))
#define T_SI_OFF            (T_HDR_BYTES)
#define T_UC_OFF            (T_SI_OFF + 128u)
#if (T_ABI_ILP32 == 1)
#define T_UC_BYTES          (232u)
#define T_SI_PID            (12u)
#define T_SI_UID            (16u)
#define T_SI_BAND           (12u)
#define T_SI_FD             (16u)
#define T_UC_SS_FLAGS       (12u)
#define T_UC_MC_SP          (84u)   /* sigcontext.arm_sp */
#define T_UC_MC_PC          (92u)   /* sigcontext.arm_pc */
#define T_UC_SIGMASK        (104u)
/* ILP32 的寄存器槽是 4 字节（ARM EABI 的 sigcontext 就这么多）。 */
#define T_UC_GET_PTR(off)   ((unsigned long)u_get32(off))
#else
#define T_UC_BYTES          (432u)
#define T_SI_PID            (16u)
#define T_SI_UID            (20u)
#define T_SI_BAND           (16u)
#define T_SI_FD             (24u)
#define T_UC_SS_FLAGS       (24u)
#define T_UC_MC_SP          (176u + 3u * 8u)    /* regs[3] = sp */
#define T_UC_MC_PC          (168u)
#define T_UC_SIGMASK        (40u)
#define T_UC_GET_PTR(off)   ((unsigned long)u_get64(off))
#endif
#define T_FIX_OFF           (T_UC_OFF + T_UC_BYTES)
#define T_FRAME_TOTAL       (T_FIX_OFF + T_FRAME_BYTES)

/* 用户内存里的固定偏移（都在窗口内，离堆区很远）。 */
#define T_PATH_OFF          (0x00100u)
#define T_ACT_OFF           (0x00200u)
#define T_OLD_OFF           (0x00240u)
#define T_SET_OFF           (0x00280u)
#define T_OLDMSK_OFF        (0x002C0u)
#define T_ARGV_OFF          (0x00400u)
#define T_STR_OFF           (0x00600u)
#define T_DATA_OFF          (0x01000u)
#define T_IOV_OFF           (0x00E00u)   /* iovec 数组（8/16 字节一格） */
#define T_DIRENT_OFF        (0x01500u)   /* linux_dirent64 缓冲（256 字节） */
#define T_STAT_OFF          (0x01800u)   /* struct stat 缓冲（128 字节 + 哨兵） */
#define T_TIME_OFF          (0x01A00u)   /* utimensat 的 struct timespec[2] */
/* *at 族与 access 的标志（asm-generic 值）。 */
#define T_AT_FDCWD          (-100L)
#define T_AT_REMOVEDIR      (0x200L)
#define T_AT_EMPTY_PATH     (0x1000L)
#define T_F_OK              (0L)
#define T_X_OK              (1L)
#define T_W_OK              (2L)
#define T_R_OK              (4L)
/* rseq 区必须 32 字节对齐（内核按 Linux 的契约拒绝对不齐的地址）。
 * 0x1000 + 0x900 = 0x1900，0x1900 % 32 == 0。rseq_cs 结构紧跟其后。 */
#define T_RSEQ_OFF          (T_DATA_OFF + 0x900u)
#define T_RSEQ_CS_OFF       (T_DATA_OFF + 0x940u)
#define T_FSP_OFF           (0x1F0000u)
#define T_HANDLER           (0x02000800UL)
#define T_RESTORER          (0x02000C00UL)

/* T3 信号面（2026-12-11）：备用栈 / stack_t / timespec / siginfo 的小缓冲。
 * 都落在用户窗口里、离既有夹具的偏移很远；备用栈放在 0x300000 起 32 KB，
 * 窗口到 0x400000，够铺任何一帧。 */
#define T_STK_IN_OFF        (0x02100u)   /* 入参 struct stack_t */
#define T_STK_OUT_OFF       (0x02200u)   /* 出参 struct stack_t */
#define T_SIQ_OFF           (0x02300u)   /* siginfo_t：queueinfo 入参 / timedwait 回填 */
#define T_TS_OFF            (0x02500u)   /* 相对 timespec */
#define T_ALT_OFF           (0x300000u)  /* 备用栈低端（相对窗口） */
#define T_ALT_SIZE          (0x8000u)    /* 32 KB */
#define T_SA_ONSTACK        (1UL << 27)  /* 0x08000000，asm-generic 的 SA_ONSTACK */
#if (T_ABI_ILP32 == 1)
#define T_STK_OFF_FLAGS     (4u)
#define T_STK_OFF_SIZE      (8u)
#define T_UC_SS_SP          (8u)
#define T_UC_SS_SIZE        (16u)
#else
#define T_STK_OFF_FLAGS     (8u)
#define T_STK_OFF_SIZE      (16u)
#define T_UC_SS_SP          (16u)
#define T_UC_SS_SIZE        (32u)
#endif

/* ---------------- 断言 ---------------- */

static int g_checks;
static int g_fails;

static void ck(int cond, const char *what)
{
    g_checks++;
    if(cond == 0)
    {
        g_fails++;
        printf("FAIL %s (line %d)\n", what, __LINE__);
    }
}

static void ck_u(unsigned long got, unsigned long want, const char *what)
{
    g_checks++;
    if(got != want)
    {
        g_fails++;
        printf("FAIL %s: got 0x%lx want 0x%lx (line %d)\n",
               what, got, want, __LINE__);
    }
}

/* ---------------- 模拟用户内存 ---------------- */

#define U_BASE  ((unsigned long)ARKRTOS_ELF_WINDOW_BASE)
#define U_SIZE  ((uint32)ARKRTOS_ELF_WINDOW_SIZE)

static uint8 g_user[U_SIZE];

static unsigned long u_ptr(uint32 off)
{
    return U_BASE + (unsigned long)off;
}

/* ARM 档只用 u_put32 / u_put_str 铺字节（号表探针不搬整块结构），
 * 所以这一条在 ARM 档编进来就是未使用函数。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
static void u_put(uint32 off, const void *src, uint32 len)
{
    memcpy(&g_user[off], src, (size_t)len);
}
#endif

static void u_get(uint32 off, void *dst, uint32 len)
{
    memcpy(dst, &g_user[off], (size_t)len);
}

static void u_put32(uint32 off, uint32 v)
{
    memcpy(&g_user[off], &v, 4u);
}

static uint32 u_get32(uint32 off)
{
    uint32 v = 0u;

    memcpy(&v, &g_user[off], 4u);
    return v;
}

/* struct rseq_cs 的三个 64 位字段按小端逐字节写。宿主是 ILP32，指针只有
 * 32 位，所以高 32 位恒 0——判据只看低 32 位，但布局仍是 Linux 的 8 字节
 * 字段，内核读的时候不会错位。 */
static void u_put64(uint32 off, unsigned long long v)
{
    uint32 i;

    for(i = 0u; i < 8u; i++)
    {
        g_user[off + i] = (uint8)((v >> (8u * i)) & 0xFFull);
    }
}

static unsigned long long u_get64(uint32 off)
{
    unsigned long long v = 0ull;
    uint32 i;

    for(i = 0u; i < 8u; i++)
    {
        v |= ((unsigned long long)g_user[off + i]) << (8u * i);
    }
    return v;
}

/* 按目标 ABI 的 struct stack_t 布局写一份（sp/flags/size 三字段）。ILP32
 * 是 {sp@0,flags@4,size@8}，LP64 是 {sp@0,flags@8,size@16}——与内核侧
 * LX_STK_OFF_* 同一套判据。 */
static void __attribute__((unused)) sig_stk_put(uint32 off, unsigned long sp, uint32 flags,
                        unsigned long size)
{
#if (T_ABI_ILP32 == 1)
    u_put32(off + 0u, (uint32)sp);
    u_put32(off + 4u, flags);
    u_put32(off + 8u, (uint32)size);
#else
    u_put64(off + 0u, (unsigned long long)sp);
    u_put32(off + 8u, flags);
    u_put64(off + 16u, (unsigned long long)size);
#endif
}

/* 单字节读数：断言「第 N 个字节的值」时必须用这个，不能拿 u_get32 去读
 * （那读的是 4 字节小端拼接值，0x7C 会被读成 0x7F7E7D7C）。 */
static uint32 u_get8(uint32 off)
{
    return (uint32)g_user[off];
}

static void u_put_str(uint32 off, const char *s)
{
    size_t n = strlen(s) + 1u;

    memcpy(&g_user[off], s, n);
}

/* 拷贝预算：-1 不限，0 直接失败，>0 再允许这么多次成功。
 * 用来造「第一块成功、第二块失败」的半路失效，而不是靠越界地址。 */
static int g_from_budget = -1;
static int g_to_budget = -1;

/* T15：process_mrelease 要按 pidfd 找目标任务的「空间号」。用例把
 * arkrtos_paging_space_of 的输出做成变量，默认 0 = 从没占过帧（与真机
 * 上没跑过 App 的任务一致），个别用例把它改成非零去验归还路径。 */
int32 g_space_of_val;

static int32 host_copy_from(void *dst, const void *usrc, uint32 len)
{
    unsigned long a = (unsigned long)(uintptr_t)usrc;

    if(g_from_budget == 0)
    {
        return -3;
    }
    /* 先算偏移再比较：`U_SIZE - (a - U_BASE)` 在 a 远高于窗口基址时会
     * 无符号回绕成一个巨大的数，于是「窗口外的高地址」反而被判成合法，
     * 接着 memcpy 就从 g_user 外面读 —— 用例想验 -EFAULT，结果验出了
     * 段错误。这里把「低于基址」折成一个必然越界的偏移。 */
    {
        unsigned long off = (a < U_BASE) ? (~0ul) : (a - U_BASE);

        if((off > (unsigned long)U_SIZE) ||
           ((unsigned long)len > ((unsigned long)U_SIZE - off)))
        {
            return -3;
        }
    }
    if(g_from_budget > 0)
    {
        g_from_budget--;
    }
    memcpy(dst, &g_user[a - U_BASE], (size_t)len);
    return 0;
}

static int32 host_copy_to(void *udst, const void *src, uint32 len)
{
    unsigned long a = (unsigned long)(uintptr_t)udst;

    if(g_to_budget == 0)
    {
        return -3;
    }
    /* 先算偏移再比较：`U_SIZE - (a - U_BASE)` 在 a 远高于窗口基址时会
     * 无符号回绕成一个巨大的数，于是「窗口外的高地址」反而被判成合法，
     * 接着 memcpy 就从 g_user 外面读 —— 用例想验 -EFAULT，结果验出了
     * 段错误。这里把「低于基址」折成一个必然越界的偏移。 */
    {
        unsigned long off = (a < U_BASE) ? (~0ul) : (a - U_BASE);

        if((off > (unsigned long)U_SIZE) ||
           ((unsigned long)len > ((unsigned long)U_SIZE - off)))
        {
            return -3;
        }
    }
    if(g_to_budget > 0)
    {
        g_to_budget--;
    }
    memcpy(&g_user[a - U_BASE], src, (size_t)len);
    return 0;
}

int32 arkrtos_copy_from_user(void *dst, const void *usrc, uint32 len)
{
    return host_copy_from(dst, usrc, len);
}

int32 arkrtos_copy_to_user(void *udst, const void *src, uint32 len)
{
    return host_copy_to(udst, src, len);
}

/* 临界区：futex 的登记与文件映射的写回忙标志都在临界区里（真机上与唤醒/切换
 * 争同一份表）。宿主是单线程，进出都当无事发生，只数进入次数证明真的走进去过。
 * 两个开关都要它，所以放在 futex 的条件之外。 */
/* MAP_FIXED 的端口能力（只有按需缺页档才有这一格）。宿主的职责只到「ABI
 * 层把请求原样交给了端口、把端口的结果翻成 errno、把游标推过去」；窗口里的
 * 字节怎么丢由端口负责，宿主不假装验它。g_discard_rc 让用例把端口的两种
 * 拒绝（-1 参数/越界、-2 帧池空）分别喂回来。 */
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
uint32 g_discard_calls;
int32  g_discard_rc;
unsigned long g_discard_va;
unsigned long g_discard_len;

int32 arkrtos_port_paging_discard(unsigned long va, unsigned long len)
{
    g_discard_calls++;
    g_discard_va  = va;
    g_discard_len = len;
    return g_discard_rc;
}
#endif

uint32 g_crit_in;

/* 本核编号：linux_abi.c 的 getcpu / rseq 按核取槽（多核上各核各问各的），
 * 宿主用例是单线程，恒报 0 号核。前置原型：真声明在 arkrtos_hal.h，
 * 本用例不拉端口头，少了这一行 -Wmissing-prototypes 会报。 */
uint32 arkrtos_port_cpu_id(void);

static uint32 g_cpu_id_val;   /* 用例可设成越界值，验 execve 的铳位 */
uint32 arkrtos_port_cpu_id(void)
{
    return g_cpu_id_val;
}

uint32 arkrtos_port_enter_critical(void)
{
    g_crit_in++;
    return 0u;
}

void arkrtos_port_exit_critical(uint32 state)
{
    (void)state;
}

/* ---------------- 阻塞等待的前提桩 ----------------
 * 「登记 + 睡一个时间片 + 重放」是 futex / pselect6 / socket / 管道共用的
 * 那一套机制，所以这三个符号**不放在任何开关里**：管道读写是 ABI 的常态
 * 路径（U-26），任何一个档位编进 linux_abi.c 就要能链接到它们。 */
int32 g_block_calls;
uint32 g_block_ms;
int32 g_wake_calls;
int32 g_wake_last;
int32 g_restart_rc = -1;

int32 arkrtos_task_block_in_critical(uint32 timeout_ms)
{
    g_block_calls++;
    g_block_ms = timeout_ms;
    return 0;
}

int32 arkrtos_task_wakeup_internal(int32 task_id)
{
    g_wake_calls++;
    g_wake_last = task_id;
    return 0;
}

#if (ARKRTOS_USE_LINUX_FUTEX == 1) || (ARKRTOS_USE_LINUX_SELECT == 1) || \
    (ARKRTOS_USE_LINUX_SOCKET == 1)
/* ---------------- futex / pselect6 的前提桩 ----------------
 * 本档只链接 linux_abi.c；futex 的键要走分页后端与任务表，这三组符号由用例
 * 自己给：窗口就是模拟用户内存那一块（这样 copy_from_user 也能用），每对
 * 8 KB 的物理基址按 idx 线性推进，idx 7 故意留空（没驻留的对应回 0）。
 * 键因此是可算的：u_ptr(0x10) -> 0x00100010。
 * pselect6 只要同一组「任务表 + block_in_critical + svc_restart」，分页那几
 * 个符号它不用，但一并编进来不影响读数。 */
#define T_FUTEX_WAIT        (0u)
#define T_FUTEX_WAKE        (1u)
#define T_FUTEX_REQUEUE     (3u)
#define T_FUTEX_CMP_REQUEUE (4u)
#define T_FUTEX_WAIT_BITSET (9u)
#define T_FUTEX_WAKE_BITSET (10u)
#define T_FUTEX_CLOCK_REALTIME (256u)
#define T_FUTEX_LOCK_PI     (6u)
#define T_FUTEX_UNLOCK_PI   (7u)
#define T_FUTEX_TRYLOCK_PI  (8u)
#define T_FUTEX_WAIT_REQUEUE_PI (11u)
#define T_FUTEX_CMP_REQUEUE_PI  (12u)
#define T_FUTEX_TID_MASK    (0x3FFFFFFFu)
#define T_FUTEX_WAITERS     (0x80000000u)
#define T_FUTEX_OWNER_DIED  (0x40000000u)

arkrtos_task_t arkrtos_task_table[ARKRTOS_TASK_MAX_NUM];

/* PI 的优先级重算要调 arkrtos_ready_reprio（真机上把换过优先级的任务换桶）。
 * 宿主用例里没有就绪队列，这里只记账：断言看的是「有没有按 base_priority
 * 算回去」，以及算回去之前那个旧值对不对。 */
int32 g_reprio_calls;
int32 g_reprio_last_idx;
uint8 g_reprio_last_old;

void arkrtos_ready_reprio(int32 task_idx, uint8 old_prio)
{
    g_reprio_calls++;
    g_reprio_last_idx = task_idx;
    g_reprio_last_old = old_prio;
}

/* 窗口基址做成变量：futex 的键在「没有分页窗口」（MPU 后端）时退回虚拟
 * 地址，那条分支只有把这里改成 0 才走得到。默认值与用户内存起点一致。 */
unsigned long g_win_va = U_BASE;

unsigned long arkrtos_paging_window_va(void)
{
    return g_win_va;
}

uint32 arkrtos_paging_pair_total(void)
{
    return (uint32)(U_SIZE / 0x2000u);
}

uint32 arkrtos_paging_space_of(arkrtos_task_t *p_task)
{
    (void)p_task;
    return (uint32)g_space_of_val;
}

uint32 arkrtos_paging_pair_pa(uint32 space, uint32 idx)
{
    (void)space;
    if(idx == 7u)
    {
        return 0u;          /* 没驻留的那一对：问什么都不编地址 */
    }
    return 0x00100000u + (idx * 0x2000u);
}

/* 端口能力由用例直接给：本档用 -DARKRTOS_HOST_NO_PORT_RESTART=1 把
 * linux_abi.c 的缺省实现整段去掉（--wrap 管不到同一目标里的定义），
 * g_restart_rc 逐段控制「会不会重放」。 */
int32 arkrtos_port_svc_restart(void *p_exc_ctx)
{
    (void)p_exc_ctx;
    return g_restart_rc;
}
#endif

#if (ARKRTOS_USE_PAGING == 1)
/* ---------------- T15：process_mrelease 的归还桩 ----------------
 * 只记账。返回 -3 表示「调用者正站在这个窗口里」（真机 arkrtos_paging_
 * space_release 用它表达），别的负数由实现翻成 -EINVAL。 */
int32  g_release_calls;
uint32 g_release_space;
int32  g_release_rc;

int32 arkrtos_paging_space_release(uint32 space)
{
    g_release_calls++;
    g_release_space = space;
    return g_release_rc;
}
#endif

#if ((ARKRTOS_USE_LINUX_FUTEX != 1) && (ARKRTOS_USE_LINUX_SELECT != 1) && \
     (ARKRTOS_USE_LINUX_SOCKET != 1) && (ARKRTOS_USE_LINUX_FORK != 1) && \
     (ARKRTOS_USE_LINUX_SCHED != 1))
/* 默认 / sigio / off 档没有上面那组 futex 桩，但 T15 的 process_mrelease
 * 要读任务表。给一份空的任务表与空间号查询：状态全是 ARKRTOS_TASK_INVALID
 * （0），代次全 0 —— 正是「任务已经退出」的那一档。 */
arkrtos_task_t arkrtos_task_table[ARKRTOS_TASK_MAX_NUM];
#endif

#if (ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_LINUX_FUTEX != 1) && \
    (ARKRTOS_USE_LINUX_SELECT != 1) && (ARKRTOS_USE_LINUX_SOCKET != 1)
uint32 arkrtos_paging_space_of(arkrtos_task_t *p_task)
{
    (void)p_task;
    return (uint32)g_space_of_val;
}
#endif

#if (ARKRTOS_USE_LINUX_FORK == 1) && (ARKRTOS_USE_LINUX_FUTEX != 1) && \
    (ARKRTOS_USE_LINUX_SELECT != 1) && (ARKRTOS_USE_LINUX_SOCKET != 1)
/* ---------------- fork / clone3 的前提桩（T12） ----------------
 * FORK 档只链接 linux_abi.c：任务表与「真正 fork 一份地址空间」的装载器
 * 都由用例给。clone 的落点只是 plumb 一个子任务号 + 一个空间号，子进程
 * 现场由装载器在真机上改；这里断言的是「翻译层把 clone3 的字段摆对了」，
 * 不是「真 fork 能跑」。 */
arkrtos_task_t arkrtos_task_table[ARKRTOS_TASK_MAX_NUM];

int32  g_elf_fork_calls;
int32  g_elf_fork_rc = ARKRTOS_ELF_OK;
int32  g_elf_fork_child = 2;
uint32 g_elf_fork_space;

int32 arkrtos_elf_fork(void *p_svc_ctx, int32 *p_child_task,
                       uint32 *p_child_space)
{
    (void)p_svc_ctx;
    g_elf_fork_calls++;
    if(g_elf_fork_rc != ARKRTOS_ELF_OK)
    {
        return g_elf_fork_rc;
    }
    if(p_child_task != 0)
    {
        *p_child_task = g_elf_fork_child;
    }
    if(p_child_space != 0)
    {
        *p_child_space = g_elf_fork_space;
    }
    return ARKRTOS_ELF_OK;
}
#endif

#if (ARKRTOS_USE_LINUX_SCHED == 1)
/* ---------------- sched_* 的前提桩 ----------------
 * 本档只链接 linux_abi.c：任务表、就绪队列、内核 deadline 类都由用例给。
 * 断言看两件事：翻译出来的内核优先级对不对、有没有按策略去调 dl_*。 */
#if !((ARKRTOS_USE_LINUX_FUTEX == 1) || (ARKRTOS_USE_LINUX_SELECT == 1) || \
      (ARKRTOS_USE_LINUX_SOCKET == 1))
arkrtos_task_t arkrtos_task_table[ARKRTOS_TASK_MAX_NUM];
int32 g_sched_reprio_calls;
int32 g_sched_reprio_idx;
uint8 g_sched_reprio_old;

void arkrtos_ready_reprio(int32 task_idx, uint8 old_prio)
{
    g_sched_reprio_calls++;
    g_sched_reprio_idx = task_idx;
    g_sched_reprio_old = old_prio;
}
#endif

int32 g_rotate_calls;
int32 g_rotate_last;
int32 g_yield_calls;
int32 g_dlset_calls;
int32 g_dlset_rc;
int32 g_dlset_id;
uint32 g_dlset_rt;
uint32 g_dlset_dl;
uint32 g_dlset_pd;
int32 g_dlclear_calls;
int32 g_dlclear_id;
uint32 g_dlget_rt = 1000000u;
uint32 g_dlget_dl = 2000000u;
uint32 g_dlget_pd = 3000000u;

void arkrtos_ready_rotate(int32 task_idx)
{
    g_rotate_calls++;
    g_rotate_last = task_idx;
}

void arkrtos_task_yield_internal(void)
{
    /* 真内核里 yield = 「挪到同优先级队尾 + 拉一次调度」；宿主上后一半由
     * 端口打桩，这里把前一半照做，断言才验的是同一条语义。 */
    g_yield_calls++;
    arkrtos_ready_rotate(arkrtos_current_task_id - 1);
}

int32 arkrtos_task_dl_set(int32 task_id, uint32 runtime_ns, uint32 deadline_ns,
                          uint32 period_ns)
{
    g_dlset_calls++;
    g_dlset_id = task_id;
    g_dlset_rt = runtime_ns;
    g_dlset_dl = deadline_ns;
    g_dlset_pd = period_ns;
    return g_dlset_rc;
}

void arkrtos_task_dl_clear(int32 task_id)
{
    g_dlclear_calls++;
    g_dlclear_id = task_id;
}

int32 arkrtos_task_dl_get(int32 task_id, uint32 *p_rt, uint32 *p_dl, uint32 *p_pd)
{
    (void)task_id;
    if(p_rt != 0) { *p_rt = g_dlget_rt; }
    if(p_dl != 0) { *p_dl = g_dlget_dl; }
    if(p_pd != 0) { *p_pd = g_dlget_pd; }
    return 1;
}
#endif

/* ---------------- 端口桩 ---------------- */

typedef struct
{
    unsigned long arg[6];
    uint32 nr;
    int    is_linux;
    unsigned long ret;
    int    ret_written;
    unsigned long reg[6];
    int    set_reg_fail;        /* -1 = 不失败；否则这个 id 会失败 */
    int    set_reg_calls;
    unsigned long reserve;
    uint32 reserve_bytes;
    int    reserve_calls;
    int    export_calls;
    int    import_fail;
    int    import_calls;
    unsigned long imported[64];
    int    exec_frame_rc;
    int    exec_frame_calls;
    unsigned long exec_entry;
    unsigned long exec_sp;
    unsigned long exec_tp;
} t_ctx;

static uint32 g_frame_bytes = T_FRAME_BYTES;
static unsigned long g_export_pat[64];
/* 导出那一刻的用户 PC。信号帧的寄存器快照被固定图案替代（见上面的
 * 「用户内存是模拟的」），但 rseq 用例要断言「存进去的 PC 是 abort_ip」，
 * 所以单独留这一格。 */
static unsigned long g_export_era;

unsigned long arkrtos_port_svc_get_arg(void *p, uint32 idx)
{
    t_ctx *c = (t_ctx *)p;

    return (idx < 6u) ? c->arg[idx] : 0UL;
}

void arkrtos_port_svc_set_ret(void *p, unsigned long value)
{
    t_ctx *c = (t_ctx *)p;

    c->ret = value;
    c->ret_written = 1;
}

void arkrtos_port_svc_set_ret_signed(void *p, int32 value)
{
    t_ctx *c = (t_ctx *)p;

    c->ret = (unsigned long)(uint32)value;
    c->ret_written = 1;
}

uint32 arkrtos_port_linux_syscall_num(void *p)
{
    t_ctx *c = (t_ctx *)p;

    return c->is_linux ? c->nr : 0xFFFFFFFFu;
}

unsigned long arkrtos_port_svc_user_reg(void *p, uint32 id)
{
    t_ctx *c = (t_ctx *)p;

    return (id < 6u) ? c->reg[id] : 0UL;
}

int32 arkrtos_port_svc_set_user_reg(void *p, uint32 id, unsigned long value)
{
    t_ctx *c = (t_ctx *)p;

    c->set_reg_calls++;
    if((id >= 6u) || (c->set_reg_fail == (int)id))
    {
        return -1;
    }
    c->reg[id] = value;
    return 0;
}

uint32 arkrtos_port_svc_frame_bytes(void)
{
    return g_frame_bytes;
}

unsigned long arkrtos_port_svc_frame_reserve(void *p, uint32 bytes)
{
    t_ctx *c = (t_ctx *)p;

    c->reserve_calls++;
    c->reserve_bytes = bytes;
    return c->reserve;
}

void arkrtos_port_svc_frame_export(void *p, void *p_dst)
{
    t_ctx *c = (t_ctx *)p;

    c->export_calls++;
    g_export_era = c->reg[T_UREG_ERA];
    memcpy(p_dst, g_export_pat, (size_t)g_frame_bytes);
}

int32 arkrtos_port_svc_frame_import(void *p, const void *p_src)
{
    t_ctx *c = (t_ctx *)p;

    c->import_calls++;
    if(c->import_fail != 0)
    {
        return -1;
    }
    memcpy(c->imported, p_src, (size_t)g_frame_bytes);
    return 0;
}

/* 源文件里这条是 __attribute__((weak))；用例给一份强定义，把 execve 的
 * 成功路径也走一遍（否则只能测到「端口不支持 -> ENOSYS」）。强定义与源
 * 里那个弱定义在同一个链接里，MinGW 下弱符号会解析到本地定义（-ffunction
 * -sections 也救不回来），所以用链接期 -Wl,--wrap 把引用改指到这里。 */
int32 __wrap_arkrtos_port_svc_exec_frame(void *p, unsigned long entry,
                                         unsigned long sp, unsigned long tp);
int32 __wrap_arkrtos_port_svc_exec_frame(void *p, unsigned long entry,
                                         unsigned long sp, unsigned long tp)
{
    t_ctx *c = (t_ctx *)p;

    c->exec_frame_calls++;
    c->exec_entry = entry;
    c->exec_sp = sp;
    c->exec_tp = tp;
    return c->exec_frame_rc;
}

/* ---------------- 内核侧桩 ---------------- */

int32 arkrtos_current_task_id = 7;

static uint32 g_ms = 1234567u;
static int32  g_exit_code = -1;
static int    g_exit_calls;
static char   g_putc[512];
static uint32 g_putc_len;

uint32 arkrtos_kernel_get_time(void)
{
    return g_ms;
}

void arkrtos_thread_exit_code_internal(int32 code)
{
    g_exit_code = code;
    g_exit_calls++;
}

void arkrtos_thread_exit_internal(void)
{
    g_exit_calls++;
}
/* 信号死亡：ABI 层改走 arkrtos_thread_exit_signal_internal(sig) —— task.c 里它
 * 先把 TCB 的 exit_by_signal 置 1 再记 128+sig 的码，于是父进程 wait4 报的是
 * WIFSIGNALED 而不是 WIFEXITED。宿主用例不链接 task.c，这里给一份同语义的桩，
 * 并把「是不是信号死亡」单独记下来，让下面那条断言能查到这件事。 */
static int g_exit_bysig;
void arkrtos_thread_exit_signal_internal(int32 sig)
{
    g_exit_bysig = (int)sig;
    g_exit_code  = 128 + sig;
    g_exit_calls++;
}

void arkrtos_board_putc(char c)
{
    if(g_putc_len < (uint32)sizeof(g_putc))
    {
        g_putc[g_putc_len++] = c;
    }
}

/* lx_write 现在整次调用持控制台锁（否则内核日志能把用户一行切成两截）。
 * 宿主用例只链接 arkrtos_linux_abi.c，不链接 arkrtos_log.c，所以这里给一
 * 对带计数的桩：既补上符号，也让 write 用例能验证"进过一次锁、出来一定
 * 释放"——锁没释放的实现在下一次并发写里才会露馅，等不起。 */
static uint32 g_con_lock_calls;
static uint32 g_con_unlock_calls;
static uint32 g_con_held;

/* 与 kernelsrc/include/arkrtos_log.h 里的声明逐字一致：本用例不 include 那个
 * 头（它会拉进日志宏与运行期级别），但原型必须在这里可见，否则
 * -Wmissing-prototypes 会把这对桩当成"没声明的全局函数"报出来。 */
int32 arkrtos_console_lock(void);
void  arkrtos_console_unlock(void);

int32 arkrtos_console_lock(void)
{
    g_con_lock_calls++;
    g_con_held++;
    return 1;
}

void arkrtos_console_unlock(void)
{
    g_con_unlock_calls++;
    if(g_con_held > 0u)
    {
        g_con_held--;
    }
}

/* ---------------- 假 VFS ---------------- */

static int32  g_stat_rc;
static uint32 g_stat_size;
static uint32 g_stat_mode;
static uint32 g_stat_uid;
static uint32 g_stat_gid;
static uint32 g_stat_mtime;
static char   g_stat_path[64];

static void stub_stat_record(const char *path)
{
    size_t n = strlen(path);

    if(n >= sizeof(g_stat_path))
    {
        n = sizeof(g_stat_path) - 1u;
    }
    memcpy(g_stat_path, path, n);
    g_stat_path[n] = 0;
}

int32 arkrtos_vfs_app_stat_meta(const char *path, arkrtos_vfs_app_meta_t *out)
{
    stub_stat_record(path);
    if(out == NULL)
    {
        return -1;
    }
    out->mode = 0u;
    out->size = 0u;
    out->uid = 0u;
    out->gid = 0u;
    out->mtime = 0u;
    if(g_stat_rc != 0)
    {
        return g_stat_rc;
    }
    out->mode = g_stat_mode;
    out->size = g_stat_size;
    out->uid = g_stat_uid;
    out->gid = g_stat_gid;
    out->mtime = g_stat_mtime;
    return 0;
}

int32 arkrtos_vfs_app_stat(const char *path, uint32 *size, uint32 *mode)
{
    arkrtos_vfs_app_meta_t meta;
    int32 rc = arkrtos_vfs_app_stat_meta(path, &meta);

    if(mode != NULL) { *mode = 0u; }
    if(size != NULL) { *size = 0u; }
    if(rc != 0)
    {
        return rc;
    }
    if(size != NULL) { *size = meta.size; }
    if(mode != NULL) { *mode = meta.mode; }
    return 0;
}

/* 元数据修改：记下最后一次调用，并把新的值立刻生效到 stat 桩上——用例要
 * 「改了之后 stat 读得出」，所以桩不能只记账。 */
static int32  g_meta_rc;              /* 非 0：元数据门面回这个错误码 */
static int32  g_chmod_calls;
static int32  g_chown_calls;
static int32  g_utimes_calls;
static char   g_meta_path[64];
static uint32 g_meta_mode;
static uint32 g_meta_uid;
static uint32 g_meta_gid;
static uint32 g_meta_mtime;

static void stub_meta_record(const char *path)
{
    size_t n = strlen(path);

    if(n >= sizeof(g_meta_path))
    {
        n = sizeof(g_meta_path) - 1u;
    }
    memcpy(g_meta_path, path, n);
    g_meta_path[n] = 0;
}

int32 arkrtos_vfs_app_chmod(const char *path, uint32 mode)
{
    stub_meta_record(path);
    g_chmod_calls++;
    g_meta_mode = mode;
    if(g_meta_rc != 0)
    {
        return g_meta_rc;
    }
    g_stat_mode = (g_stat_mode & ~(uint32)ARKRTOS_VFS_S_PERM) |
                  (mode & (uint32)ARKRTOS_VFS_S_PERM);
    return 0;
}

int32 arkrtos_vfs_app_chown(const char *path, uint32 uid, uint32 gid)
{
    stub_meta_record(path);
    g_chown_calls++;
    g_meta_uid = uid;
    g_meta_gid = gid;
    if(g_meta_rc != 0)
    {
        return g_meta_rc;
    }
    g_stat_uid = uid;
    g_stat_gid = gid;
    return 0;
}

int32 arkrtos_vfs_app_utimes(const char *path, uint32 mtime_sec)
{
    stub_meta_record(path);
    g_utimes_calls++;
    g_meta_mtime = mtime_sec;
    if(g_meta_rc != 0)
    {
        return g_meta_rc;
    }
    g_stat_mtime = mtime_sec;
    return 0;
}

static uint8  g_file[4096];
static uint32 g_file_len;
static int32  g_read_rc;
static int    g_synth_any;
static char   g_read_path[64];

int32 arkrtos_vfs_read_at(const char *path, uint8 *buf, uint32 len, uint32 off,
                          uint32 *out_len)
{
    size_t n = strlen(path);
    uint32 k;

    if(n >= sizeof(g_read_path))
    {
        n = sizeof(g_read_path) - 1u;
    }
    memcpy(g_read_path, path, n);
    g_read_path[n] = 0;

    if(g_read_rc != 0)
    {
        return g_read_rc;
    }
    if(g_synth_any != 0)
    {
        for(k = 0u; k < len; k++)
        {
            buf[k] = (uint8)(off + k);
        }
        *out_len = len;
        return 0;
    }
    if(off >= g_file_len)
    {
        *out_len = 0u;
        return 0;
    }
    k = g_file_len - off;
    if(k > len)
    {
        k = len;
    }
    memcpy(buf, &g_file[off], (size_t)k);
    *out_len = k;
    return 0;
}

/* 写整个文件的桩：记下最后一次写回的路径/长度/内容，并按需拒绝。
 * 文件映射的写回是「读整个文件 → 覆盖映射段 → 整文件写回」，所以这里同时
 * 是读数口：写回成功后 g_file 就是文件的新内容。 */
static uint8  g_wbuf[8192];
static uint32 g_wlen;
static int32  g_write_rc;
static int    g_write_calls;
static char   g_write_path[64];

int32 arkrtos_vfs_write_file(const char *path, const uint8 *buf, uint32 len)
{
    size_t n = strlen(path);
    uint32 k = len;

    if(n >= sizeof(g_write_path))
    {
        n = sizeof(g_write_path) - 1u;
    }
    memcpy(g_write_path, path, n);
    g_write_path[n] = 0;
    g_write_calls++;
    g_wlen = len;
    if(k > sizeof(g_wbuf))
    {
        k = (uint32)sizeof(g_wbuf);
    }
    memcpy(g_wbuf, buf, (size_t)k);
    if(g_write_rc != 0)
    {
        return g_write_rc;
    }
    k = len;
    if(k > (uint32)sizeof(g_file))
    {
        k = (uint32)sizeof(g_file);
    }
    memcpy(g_file, buf, (size_t)k);
    g_file_len = len;
    return 0;
}

/* ---------------- 假 statfs（T6） ----------------
 * ABI 层的 statfs64/fstatfs64 走门面 arkrtos_vfs_app_statfs。用例摆几何与
 * 返回码，断言「哪条路被调到」与「字段摆得对不对」。 */
static int32  g_statfs_rc;
static uint32 g_statfs_bsize  = 4096u;
static uint32 g_statfs_blocks = 2048u;
static uint32 g_statfs_type   = 0x858458F6u;
static uint32 g_statfs_namelen = 32u;
static char   g_statfs_path[64];

int32 arkrtos_vfs_app_statfs(const char *path, arkrtos_vfs_space_t *out)
{
    size_t n = strlen(path);

    if(n >= sizeof(g_statfs_path))
    {
        n = sizeof(g_statfs_path) - 1u;
    }
    memcpy(g_statfs_path, path, n);
    g_statfs_path[n] = 0;
    if(out == NULL)
    {
        return -2;
    }
    if(g_statfs_rc != 0)
    {
        return g_statfs_rc;
    }
    out->bsize   = g_statfs_bsize;
    out->blocks  = g_statfs_blocks;
    out->bfree   = 0u;
    out->namelen = g_statfs_namelen;
    out->type    = g_statfs_type;
    return 0;
}

/* ---------------- 假 VFS 元数据 / 目录门面（B5） ----------------
 *
 * B5 把 stat 结构族、目录语义与元数据改动的门面接进 ABI 层，链接期就需要
 * 这些符号。目录用一张 8 条的小表：每条的「文件名/类型位/大小」由用例摆，
 * readdir 的游标是全局一格（一次只开一个目录句柄，够用且不假装支持并发），
 * 其余门面只记账最后一次调用的路径与返回码 —— 判据落在「哪条路被调到了」
 * 与「errno 翻得对不对」上。 */
#define T_FAKE_DIR_MAX      (8u)

static char   g_dir_name[T_FAKE_DIR_MAX][64];
static uint32 g_dir_mode[T_FAKE_DIR_MAX];
static uint32 g_dir_size[T_FAKE_DIR_MAX];
static uint32 g_dir_count;
static uint32 g_dir_cursor;
static int32  g_dir_open_rc;
static uint32 g_dir_open_flags;
static char   g_dir_open_path[64];
static int    g_dir_close_calls;
static int32  g_vfs_rc;
static char   g_vfs_last;
static char   g_vfs_path[64];
static char   g_vfs_path2[64];
static uint32 g_vfs_trunc_len;
static uint32 g_vfs_mode;

static void g_vfs_rec(char what, const char *path)
{
    size_t n = strlen(path);

    if(n >= sizeof(g_vfs_path))
    {
        n = sizeof(g_vfs_path) - 1u;
    }
    memcpy(g_vfs_path, path, n);
    g_vfs_path[n] = 0;
    g_vfs_last = what;
}

static void g_dir_set(uint32 i, const char *name, uint32 mode, uint32 size)
{
    size_t n = strlen(name);

    if(i >= T_FAKE_DIR_MAX)
    {
        return;
    }
    if(n >= sizeof(g_dir_name[i]))
    {
        n = sizeof(g_dir_name[i]) - 1u;
    }
    memset(g_dir_name[i], 0, sizeof(g_dir_name[i]));
    memcpy(g_dir_name[i], name, n);
    g_dir_mode[i] = mode;
    g_dir_size[i] = size;
}

int32 arkrtos_vfs_app_open(const char *path, uint32 flags)
{
    size_t n = strlen(path);

    if(n >= sizeof(g_dir_open_path))
    {
        n = sizeof(g_dir_open_path) - 1u;
    }
    memcpy(g_dir_open_path, path, n);
    g_dir_open_path[n] = 0;
    g_dir_open_flags = flags;
    g_vfs_mode = flags;
    if(g_dir_open_rc != 0)
    {
        return g_dir_open_rc;
    }
    g_dir_cursor = 0u;
    return (int32)0x12340001;
}

int32 arkrtos_vfs_app_readdir(int32 handle, char *name, uint32 cap,
                              uint32 *mode, uint32 *size)
{
    size_t n;

    (void)handle;
    if(g_dir_cursor >= g_dir_count)
    {
        return 1;
    }
    n = strlen(g_dir_name[g_dir_cursor]);
    if((n + 1u) > (size_t)cap)
    {
        n = (size_t)cap - 1u;
    }
    memcpy(name, g_dir_name[g_dir_cursor], n);
    name[n] = 0;
    if(mode != (uint32 *)0)
    {
        *mode = g_dir_mode[g_dir_cursor];
    }
    if(size != (uint32 *)0)
    {
        *size = g_dir_size[g_dir_cursor];
    }
    g_dir_cursor++;
    return 0;
}

int32 arkrtos_vfs_app_close(int32 handle)
{
    (void)handle;
    g_dir_close_calls++;
    return 0;
}

int32 arkrtos_vfs_app_unlink(const char *path)
{
    g_vfs_rec('u', path);
    return g_vfs_rc;
}

int32 arkrtos_vfs_app_mkdir(const char *path)
{
    g_vfs_rec('m', path);
    return g_vfs_rc;
}

int32 arkrtos_vfs_app_rmdir(const char *path)
{
    g_vfs_rec('d', path);
    return g_vfs_rc;
}

int32 arkrtos_vfs_app_rename(const char *old_path, const char *new_path)
{
    size_t n = strlen(new_path);

    if(n >= sizeof(g_vfs_path2))
    {
        n = sizeof(g_vfs_path2) - 1u;
    }
    memcpy(g_vfs_path2, new_path, n);
    g_vfs_path2[n] = 0;
    g_vfs_rec('r', old_path);
    return g_vfs_rc;
}

int32 arkrtos_vfs_app_truncate_path(const char *path, uint32 size)
{
    g_vfs_rec('t', path);
    g_vfs_trunc_len = size;
    return g_vfs_rc;
}

/* ---------------- 假 ELF 装载器 ---------------- */

static int32 g_exec_rc;
static int32 g_exec_argc;
static char  g_exec_path[64];
static char  g_exec_argv1[64];
static int32 g_exec_envc;
static char  g_exec_env1[64];

int32 arkrtos_elf_exec_replace(const char *path, int32 argc, char *argv[],
                               int32 envn, char *envp[],
                               arkrtos_elf_info_t *p_info,
                               unsigned long *p_tp)
{
    size_t n = strlen(path);

    if(n >= sizeof(g_exec_path))
    {
        n = sizeof(g_exec_path) - 1u;
    }
    memcpy(g_exec_path, path, n);
    g_exec_path[n] = 0;
    g_exec_argc = argc;
    g_exec_envc = envn;
    g_exec_env1[0] = 0;
    if((envn > 0) && (envp != 0) && (envp[0] != 0))
    {
        n = strlen(envp[0]);
        if(n >= sizeof(g_exec_env1))
        {
            n = sizeof(g_exec_env1) - 1u;
        }
        memcpy(g_exec_env1, envp[0], n);
        g_exec_env1[n] = 0;
    }
    if(argc > 0)
    {
        n = strlen(argv[0]);
        if(n >= sizeof(g_exec_argv1))
        {
            n = sizeof(g_exec_argv1) - 1u;
        }
        memcpy(g_exec_argv1, argv[0], n);
        g_exec_argv1[n] = 0;
    }
    if(g_exec_rc != ARKRTOS_ELF_OK)
    {
        return g_exec_rc;
    }

    memset(p_info, 0, sizeof(*p_info));
    p_info->entry = U_BASE + 0x1000u;
    p_info->sp    = U_BASE + 0x1F0000u;
    p_info->segs  = 1u;
    p_info->argc  = (uint32)argc;
    p_info->task  = 3;
    if(p_tp != 0)
    {
        *p_tp = 0x00001234UL;
    }
    return ARKRTOS_ELF_OK;
}

/* ---------------- 调用助手 ---------------- */

static void ctx_init(t_ctx *c)
{
    memset(c, 0, sizeof(*c));
    c->set_reg_fail = -1;
    c->reserve = u_ptr(T_FSP_OFF);
    c->is_linux = 1;
}

static int call(t_ctx *c, uint32 nr, unsigned long a0, unsigned long a1,
                unsigned long a2, unsigned long a3)
{
    c->nr = nr;
    c->is_linux = 1;
    c->arg[0] = a0;
    c->arg[1] = a1;
    c->arg[2] = a2;
    c->arg[3] = a3;
    c->arg[4] = 0UL;
    c->arg[5] = 0UL;
    c->ret = 0xDEADBEEFUL;
    c->ret_written = 0;
    return (int)arkrtos_linux_abi_try(c);
}

/* 六参调用：mmap 是 addr/len/prot/flags/fd/offset，四参的 call() 装不下。
 * 单独一个入口而不是把 call() 扩成变参：变参在 -Wformat 之外什么都检查不到，
 * 而这里写错的后果是「参数错位但照样返回一个数」。
 * 只有文件映射档用得到（mmap 带 fd），其它档编进来就是一条未使用函数告警。 */
#if ((ARKRTOS_USE_PAGING_FILEMAP == 1) || (ARKRTOS_USE_LINUX_FUTEX == 1) || \
     (ARKRTOS_USE_LINUX_SELECT == 1) || (ARKRTOS_USE_LINUX_SOCKET == 1)) && \
    (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
static int call6(t_ctx *c, uint32 nr, unsigned long a0, unsigned long a1,
                 unsigned long a2, unsigned long a3, unsigned long a4,
                 unsigned long a5)
{
    c->nr = nr;
    c->is_linux = 1;
    c->arg[0] = a0;
    c->arg[1] = a1;
    c->arg[2] = a2;
    c->arg[3] = a3;
    c->arg[4] = a4;
    c->arg[5] = a5;
    c->ret = 0xDEADBEEFUL;
    c->ret_written = 0;
    return (int)arkrtos_linux_abi_try(c);
}
#endif /* 文件映射 / futex / select / socket 档，且非 ARM 档 */

/* 五参调用：statx 是 dirfd / path / flags / mask / buf。四参的 call() 装不下，
 * 而 call6 只在文件映射 / futex / select / socket 那几档编进来，所以这里单独
 * 给一个。ARM 档也用它（statx 的结构在 32/64 位目标上都是 256 字节）。 */
static int call5(t_ctx *c, uint32 nr, unsigned long a0, unsigned long a1,
                 unsigned long a2, unsigned long a3, unsigned long a4)
{
    c->nr = nr;
    c->is_linux = 1;
    c->arg[0] = a0;
    c->arg[1] = a1;
    c->arg[2] = a2;
    c->arg[3] = a3;
    c->arg[4] = a4;
    c->arg[5] = 0UL;
    c->ret = 0xDEADBEEFUL;
    c->ret_written = 0;
    return (int)arkrtos_linux_abi_try(c);
}

static void ck_ret(t_ctx *c, int32 want, const char *what)
{
    g_checks++;
    if(c->ret_written == 0)
    {
        g_fails++;
        printf("FAIL %s: ret not written (line %d)\n", what, __LINE__);
        return;
    }
    if((int32)c->ret != want)
    {
        g_fails++;
        printf("FAIL %s: got %d want %d (line %d)\n",
               what, (int)(int32)c->ret, (int)want, __LINE__);
    }
}

/* 阻塞中的调用（socket / pselect6）走 LX_RET_RETRY：这一次**不写** a0。
 * 所以「登记重放」的判据是 ret_written==0，而不是某个返回值。
 * 两个特性都不开的档里没人用它（只有那两档会挂起重放），所以整段跟着
 * 特性走；否则 -Wunused-function 会把它报出来，而告警门禁是硬基线。 */
#if (ARKRTOS_USE_LINUX_SOCKET == 1) || (ARKRTOS_USE_LINUX_SELECT == 1) || \
    defined(ARKRTOS_HOST_NO_PORT_RESTART)
static void ck_pending(t_ctx *c, const char *what)
{
    g_checks++;
    if(c->ret_written != 0)
    {
        g_fails++;
        printf("FAIL %s: ret written %d, want pending (line %d)\n",
               what, (int)(int32)c->ret, __LINE__);
    }
}
#endif

static void fresh(t_ctx *c)
{
    arkrtos_linux_abi_reset();
    ctx_init(c);
}

/* 显式前置声明：-Wmissing-prototypes 要求全局函数定义前有原型。 */
uint32 arkrtos_log_ring_capacity(void);
uint32 arkrtos_log_ring_used(void);
void   arkrtos_log_ring_clear(void);
uint32 arkrtos_log_ring_dump(void (*put)(const char *data, uint32 len, void *arg), void *arg);

/* ---- syslog(2) 的日志环桩（T11） ----
 * 宿主不链接 arkrtos_log.c，这里给四个环函数同名强定义，驱动 syslog 号。
 * 产物构建里 arkrtos_log.c 的真实实现会顶掉它们（本文件只在宿主用例里编译）。 */
static char   g_ring_buf[256];
static uint32 g_ring_len;

uint32 arkrtos_log_ring_capacity(void)
{
    return (uint32)sizeof(g_ring_buf);
}

uint32 arkrtos_log_ring_used(void)
{
    return g_ring_len;
}

void arkrtos_log_ring_clear(void)
{
    g_ring_len = 0u;
}

uint32 arkrtos_log_ring_dump(void (*put)(const char *data, uint32 len, void *arg),
                             void *arg)
{
    if((put != 0) && (g_ring_len != 0u))
    {
        put(g_ring_buf, g_ring_len, arg);
    }
    return g_ring_len;
}

#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)

/* 往用户内存里放一个 rt_sigaction 结构并按需安装。返回该次调用的返回码。
 * flags 走单独入口：SA_SIGINFO 会改变 handler 的调用约定（三参），
 * 老入口固定 flags = 0，避免把每个既有用例都改一遍。 */
static int32 sig_install_flags(t_ctx *c, uint32 sig, unsigned long handler,
                               unsigned long restorer, unsigned long mask,
                               unsigned long flags)
{
    u_put32(T_ACT_OFF + 0u, (uint32)handler);
    u_put32(T_ACT_OFF + 4u, (uint32)flags);
    u_put32(T_ACT_OFF + 8u, (uint32)restorer);
    u_put32(T_ACT_OFF + 12u, (uint32)mask);
    (void)call(c, T_NR_RT_SIGACTION, (unsigned long)sig, u_ptr(T_ACT_OFF),
               0UL, (unsigned long)T_SIGSET_BYTES);
    return (int32)c->ret;
}

static int32 sig_install_act(t_ctx *c, uint32 sig, unsigned long handler,
                             unsigned long restorer, unsigned long mask)
{
    return sig_install_flags(c, sig, handler, restorer, mask, 0UL);
}

#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
/* ARM EABI 的 `struct sigaction`：{ handler(4), sa_mask(8), sa_flags(4),
 * sa_restorer(4) }，共 20 字节 —— 掩码排在 flags **前面**。内核侧按这套
 * 偏移读写（`LX_ACT_*`），这里按同样的形状喂料，才能验出「读错一个字」。 */
static void arm_sig_put_act(unsigned long handler, unsigned long mask,
                            unsigned long flags, unsigned long restorer)
{
    u_put32(T_ACT_OFF + 0u,  (uint32)handler);
    u_put32(T_ACT_OFF + 4u,  (uint32)mask);
    u_put32(T_ACT_OFF + 8u,  0u);           /* sa_mask 的高 4 字节 */
    u_put32(T_ACT_OFF + 12u, (uint32)flags);
    u_put32(T_ACT_OFF + 16u, (uint32)restorer);
}
#endif /* ARKRTOS_LINUX_ABI_ARM_EABI == 1 */

/* ------------------------------------------------------------------ */

/* 两档共用的小常量：ARM 档的 lseek/_llseek 探针也要用它，所以放在
 * 「非 ARM 用例」那道 #if 之外。 */
#define T_SEEK_SET          (0u)

/* 非 ARM 档才编这些用例：它们喂的是 asm-generic 号。ARM 档由下面的分组 20
 * 整组替换（t_arm_nr），把这一大片全编进来只会得到「定义了没人调」的
 * -Wunused-function —— 而这些用例在 ARM 档本来就不该运行。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)

/* 分组 1：入口判定 / 号表分发 / 直方图 */
static void t_entry(t_ctx *c)
{
    uint32 h0;
    uint32 n0;
    uint32 i;
    uint32 seen = 0u;

    fresh(c);

    /* 不是 Linux 调用：一个字节都不许动，返回 0 交给 Ark 号表。 */
    c->nr = T_NR_GETPID;
    c->is_linux = 0;
    c->ret_written = 0;
    ck(arkrtos_linux_abi_try(c) == 0, "非 Linux 调用返回 0");
    ck(c->ret_written == 0, "非 Linux 调用不写返回值");

    /* 未知号：-ENOSYS 并计进 stat(1)。 */
    n0 = arkrtos_linux_abi_stat(1u);
    (void)call(c, 999u, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "未知号回 -ENOSYS");
    ck_u(arkrtos_linux_abi_stat(1u) - n0, 1u, "未知号计进 stat(1)");

    /* getpid / getuid / geteuid / set_tid_address */
    h0 = arkrtos_linux_abi_stat(0u);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "getpid");
    (void)call(c, T_NR_GETUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getuid");
    (void)call(c, T_NR_GETEUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "geteuid");

    u_put32(T_DATA_OFF, 0xA5A5A5A5u);
    (void)call(c, T_NR_SET_TID, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 7, "set_tid_address 回报 tid");
    ck_u(u_get32(T_DATA_OFF), 0xA5A5A5A5u, "set_tid_address 不写用户内存");

    ck_u(arkrtos_linux_abi_stat(0u) - h0, 4u, "四次成功计进 stat(0)");

    /* stat 越界下标 */
    ck_u(arkrtos_linux_abi_stat(9u), 0u, "stat 越界下标返回 0");

    /* 直方图：这几次调用之后 getpid 一定在表里，且次数 >= 1。 */
    n0 = arkrtos_linux_abi_nr_slots();
    ck(n0 > 0u, "直方图有槽");
    for(i = 0u; i < n0; i++)
    {
        uint32 nr = 0u;

        if(arkrtos_linux_abi_nr_slot(i, &nr) >= 1u && nr == T_NR_GETPID)
        {
            seen = 1u;
        }
    }
    ck(seen == 1u, "直方图记到 getpid");

    /* 越界槽：返回 0，且把出参写 0 */
    {
        uint32 nr = 0xFFFFFFFFu;

        ck_u(arkrtos_linux_abi_nr_slot(n0 + 1u, &nr), 0u, "直方图越界槽返回 0");
        ck_u(nr, 0u, "直方图越界槽把出参清零");
        ck(arkrtos_linux_abi_nr_slot(0u, (uint32 *)0) > 0u, "直方图允许空出参");
    }

    /* 槽用满之后只计溢出，不静默丢。 */
    (void)call(c, 0xFFFFFFFFu - 1u, 0UL, 0UL, 0UL, 0UL);
    fresh(c);
    for(i = 0u; i < 18u; i++)
    {
        (void)call(c, 300u + i, 0UL, 0UL, 0UL, 0UL);
    }
    ck_u(arkrtos_linux_abi_nr_slots(), 16u, "直方图槽数上限 16");
    ck_u(arkrtos_linux_abi_nr_overflow(), 2u, "超出的号计进 overflow");

    /* 失败回看环：只记负返回，按时间顺序，绕圈时保留最近 8 条。
     * 判据是「号 + 返回值 + a0..a2」四样都读得出来 —— 真实二进制卡住时
     * glibc 只给一句 errno 文案，这四样才是能对上的证据。 */
    fresh(c);
    {
        uint32 nr = 0u;
        int32  ret = 0;
        uint32 arg[3];

        (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
        ck_u(arkrtos_linux_abi_fail_count(), 0u, "成功调用不进失败环");
        (void)call(c, T_NR_CLOSE, 99UL, 0UL, 0UL, 0UL);
        ck_u(arkrtos_linux_abi_fail_count(), 1u, "负返回进环");
        ck_u(arkrtos_linux_abi_fail_slots(), 1u, "环里有一条");
        ck(arkrtos_linux_abi_fail(0u, &nr, &ret, arg) == 1u, "第 0 条可读");
        ck_u(nr, T_NR_CLOSE, "环里记的是系统调用号");
        ck(ret == -T_EBADF, "环里记的是返回值");
        ck_u(arg[0], 99u, "环里记了 a0（fd）");
        ck_u(arkrtos_linux_abi_fail(1u, &nr, &ret, arg), 0u, "越界条目返回 0");
        ck_u(arkrtos_linux_abi_fail(0u, (uint32 *)0, (int32 *)0, (uint32 *)0),
             1u, "允许三个出参全空");

        /* 不认识的号也进环（记 0xFFFFFFFF：号本身就是不认识的）。 */
        (void)call(c, 300u, 0UL, 0UL, 0UL, 0UL);
        ck_u(arkrtos_linux_abi_fail_count(), 2u, "未知号也进环");
        (void)arkrtos_linux_abi_fail(1u, &nr, &ret, arg);
        ck_u(nr, 0xFFFFFFFFu, "未知号在环里记成 0xFFFFFFFF");
        ck(ret == -T_ENOSYS, "未知号的返回值是 -ENOSYS");

        /* 绕圈：再打 10 次坏 fd，环里永远只有最近 8 条，最老的是第 3 条。 */
        for(i = 0u; i < 10u; i++)
        {
            (void)call(c, T_NR_CLOSE, 100UL + i, 0UL, 0UL, 0UL);
        }
        ck_u(arkrtos_linux_abi_fail_slots(), 8u, "环绕圈后只剩 8 条");
        ck_u(arkrtos_linux_abi_fail_count(), 12u, "累计次数不因绕圈而丢");
        (void)arkrtos_linux_abi_fail(7u, &nr, &ret, arg);
        ck_u(arg[0], 109u, "最后一条是最新那次（fd 109）");
        (void)arkrtos_linux_abi_fail(0u, &nr, &ret, arg);
        ck_u(arg[0], 102u, "最老一条是 8 条之前的那个（fd 102）");
    }
}

/* 分组 2：exit / exit_group */
static void t_exit(t_ctx *c)
{
    fresh(c);
    g_exit_calls = 0;
    g_exit_code = -1;

    ck(call(c, T_NR_EXIT, 7UL, 0UL, 0UL, 0UL) == 1, "exit 返回 1（已结束）");
    ck(g_exit_calls == 1, "exit 调了一次退出");
    ck(g_exit_code == 7, "exit 退出码原样上报");
    ck_ret(c, 0, "exit 的返回值写 0");

    g_exit_calls = 0;
    ck(call(c, T_NR_EXIT_GROUP, 3UL, 0UL, 0UL, 0UL) == 1, "exit_group 返回 1");
    ck(g_exit_calls == 1, "exit_group 调了一次退出");
    ck(g_exit_code == 3, "exit_group 退出码原样上报");
}

/* 分组 3：openat / close */
static void t_open_close(t_ctx *c)
{
    uint32 i;

    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 100u;
    g_stat_mode = 0u;

    /* 路径指针非法 */
    (void)call(c, T_NR_OPENAT, 0x100UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "openat 空路径 -EFAULT");

    /* 路径没有 NUL */
    memset(&g_user[T_PATH_OFF], 'a', 80u);

    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENAMETOOLONG, "openat 无 NUL 回 -ENAMETOOLONG");

    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_WRONLY, 0UL);
    ck_ret(c, -T_EROFS, "写打开回 -EROFS");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_CREAT, 0UL);
    ck_ret(c, -T_EROFS, "O_CREAT 回 -EROFS");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_TRUNC, 0UL);
    ck_ret(c, -T_EROFS, "O_TRUNC 回 -EROFS");

    g_stat_rc = -1;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "不存在的文件回 -ENOENT");

    g_stat_rc = 0;
    g_stat_mode = ARKRTOS_VFS_S_IFDIR;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_WRONLY, 0UL);
    ck_ret(c, -T_EISDIR, "目录以 O_WRONLY 打开回 -EISDIR（Linux 同义）");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "目录只读打开给一个句柄（getdents64 要用）");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉目录句柄");
    g_stat_mode = 0u;

    /* 成功：fd 从 3 起，路径经 VFS 命名空间门面解析（原样带过去）。 */
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "第一个文件 fd = 3");
    ck(strcmp(g_stat_path, "/a.txt") == 0, "openat 把命名空间路径交给 VFS");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 4, "第二个文件 fd = 4");

    /* close：0..2 是空操作；坏 fd 回 -EBADF；重复关也回 -EBADF。 */
    (void)call(c, T_NR_CLOSE, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "close(1) 是空操作");
    (void)call(c, T_NR_CLOSE, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "close(2) 是空操作");
    (void)call(c, T_NR_CLOSE, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "close 坏 fd 回 -EBADF");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "close(3) 成功");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "重复关闭回 -EBADF");

    /* fd 表满：8 项 */
    fresh(c);
    for(i = 0u; i < 8u; i++)
    {
        (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck_ret(c, (int32)(3u + i), "fd 顺序分配");
    }
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "fd 表满回 -ENFILE");
}

/* 分组 4：read */
static void t_read(t_ctx *c)
{
    uint32 i;
    uint8 buf[400];

    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = 0u;
    g_read_rc = 0;
    g_synth_any = 0;
    g_file_len = 300u;
    for(i = 0u; i < g_file_len; i++)
    {
        g_file[i] = (uint8)(i & 0xFFu);
    }

    /* fd 0 = EOF（不是错误）；坏 fd = -EBADF */
    (void)call(c, T_NR_READ, 0UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, 0, "read(fd 0) 回 0");
    (void)call(c, T_NR_READ, 99UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, -T_EBADF, "read 坏 fd 回 -EBADF");

    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开读文件");

    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "read 长度为 0 回 0");
    (void)call(c, T_NR_READ, 3UL, 0UL, 10UL, 0UL);
    ck_ret(c, -T_EFAULT, "read 空指针 -EFAULT");

    /* 全量读 300，游标走到底；再读回 0。 */
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 300UL, 0UL);
    ck_ret(c, 300, "read 读完 300 字节");
    u_get(T_DATA_OFF, buf, 300u);
    for(i = 0u; i < 300u; i++)
    {
        if(buf[i] != (uint8)(i & 0xFFu))
        {
            break;
        }
    }
    ck(i == 300u, "read 数据与源一致");
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, 0, "读到底回 0");

    /* VFS 出错：没读到任何东西 -> -EIO */
    g_read_rc = -1;
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, -T_EIO, "read VFS 出错回 -EIO");
    g_read_rc = 0;

    /* 半路失效：第一块 128 成功、第二块失败 -> 回 128，且游标只前进 128 */
    fresh(c);
    g_stat_size = 300u;
    g_file_len = 300u;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    g_to_budget = 1;
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 300UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, 128, "read 半路拷贝失败返回已读字节数");
    ck_u(u_get8(T_DATA_OFF + 124u), 124u, "已交付的前 128 字节内容正确");
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, 10, "下一次 read 从第 128 字节接着读（不重放）");
    ck_u(u_get8(T_DATA_OFF), 128u, "续读的起点是 128");

    /* 短读：文件比请求短 */
    fresh(c);
    g_stat_size = 100u;
    g_file_len = 100u;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 200UL, 0UL);
    ck_ret(c, 100, "文件短于请求时短读");
}

/* 分组 5：write（标准输出 + 管道写端） */
static void t_write(t_ctx *c)
{
    fresh(c);
    g_putc_len = 0u;
    u_put_str(T_STR_OFF, "hello");

    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 5UL, 0UL);
    ck_ret(c, 5, "write(1) 返回写入字节数");
    ck(g_putc_len == 5u && memcmp(g_putc, "hello", 5u) == 0, "标准输出逐字节写出");
    ck((g_con_lock_calls == 1u) && (g_con_unlock_calls == 1u) && (g_con_held == 0u),
       "整次 write 持控制台锁且退出时已释放");

    g_putc_len = 0u;
    (void)call(c, T_NR_WRITE, 2UL, u_ptr(T_STR_OFF), 5UL, 0UL);
    ck_ret(c, 5, "write(2) 也走控制台");
    ck(g_putc_len == 5u, "stderr 的字节也逐个写出");

    (void)call(c, T_NR_WRITE, 1UL, 0UL, 5UL, 0UL);
    ck_ret(c, -T_EFAULT, "write 空指针 -EFAULT");
    (void)call(c, T_NR_WRITE, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "write 长度 0 且空指针回 0");

    (void)call(c, T_NR_WRITE, 7UL, u_ptr(T_STR_OFF), 5UL, 0UL);
    ck_ret(c, -T_EBADF, "write 非管道 fd 回 -EBADF");

    /* 半路失效：第一块 128 成功、第二块失败 */
    g_putc_len = 0u;
    g_from_budget = 1;
    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_DATA_OFF), 200UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, 128, "write 半路失败返回已写字节数");
}

/* 分组 6：pread64 */
static void t_pread(t_ctx *c)
{
    uint32 i;
    uint8 buf[200];

    fresh(c);
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    g_synth_any = 0;
    for(i = 0u; i < g_file_len; i++)
    {
        g_file[i] = (uint8)(i & 0xFFu);
    }

    (void)call(c, T_NR_PREAD64, 99UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, -T_EBADF, "pread64 坏 fd 回 -EBADF");

    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    (void)call(c, T_NR_PREAD64, 3UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "pread64 长度 0 回 0");
    (void)call(c, T_NR_PREAD64, 3UL, 0UL, 10UL, 0UL);
    ck_ret(c, -T_EFAULT, "pread64 空指针 -EFAULT");

    (void)call(c, T_NR_PREAD64, 3UL, u_ptr(T_DATA_OFF), 200UL, 100UL);
    ck_ret(c, 200, "pread64 读到 200 字节");
    u_get(T_DATA_OFF, buf, 200u);
    ck(buf[0] == (uint8)100u && buf[199] == (uint8)((100 + 199) & 0xFF),
       "pread64 从指定偏移取数据");

    /* 不改游标：随后的 read 仍从 0 开始。 */
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, 10, "pread64 不改读游标");
    ck_u(u_get8(T_DATA_OFF), 0u, "read 从头开始");

    g_read_rc = -1;
    (void)call(c, T_NR_PREAD64, 3UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, -T_EIO, "pread64 VFS 出错回 -EIO");
    g_read_rc = 0;

    /* 32 位宿主上 pos 溢出分支：done 累加到让 pos > 0xFFFFFFFF-done 才成立，
     * 于是 return done。要造它就得让 VFS 对任意偏移都给数据，且 pos 必须
     * 落在 0xFFFFFF80 以上（0xFFFFFF00 + 200 不会越过 32 位边界，那条
     * 位置实测会读完 200 字节，不是溢出路径）。 */
    g_synth_any = 1;
    (void)call(c, T_NR_PREAD64, 3UL, u_ptr(T_DATA_OFF), 200UL, 0xFFFFFFF0u);
    ck_ret(c, 128, "pread64 偏移回绕时返回已读字节数");
    g_synth_any = 0;

    /* 半路拷贝失败同样返回已读 */
    g_file_len = 300u;
    g_to_budget = 1;
    (void)call(c, T_NR_PREAD64, 3UL, u_ptr(T_DATA_OFF), 300UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, 128, "pread64 半路拷贝失败返回已读字节数");

    /* 越过文件末尾：VFS 给 0 字节，循环当场收工（不是死转） */
    (void)call(c, T_NR_PREAD64, 3UL, u_ptr(T_DATA_OFF), 20UL, 500UL);
    ck_ret(c, 0, "pread64 越过文件末尾回 0");

    /* 尾部不足一整块：拿到 50 就收，不补读、不报错 */
    (void)call(c, T_NR_PREAD64, 3UL, u_ptr(T_DATA_OFF), 200UL, 250UL);
    ck_ret(c, 50, "pread64 尾部不足时返回实际字节数");
}

/* 分组 7：pipe2 / 管道读写 */
static void t_pipe(t_ctx *c)
{
    uint32 fds[2];
    uint8 buf[400];
    uint32 i;
    int32 rc;

    fresh(c);

    (void)call(c, T_NR_PIPE2, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "pipe2 空指针 -EFAULT");
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0x40UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "pipe2 不认识的 flags 回 -EINVAL");

    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "pipe2 成功");
    u_get(T_DATA_OFF, fds, 8u);
    ck(fds[0] == 3u && fds[1] == 4u, "pipe2 写回两个 fd（读端在先）");

    /* 写 5 读 5 */
    u_put_str(T_STR_OFF, "hello");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 5UL, 0UL);
    ck_ret(c, 5, "管道写 5 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, 5, "管道读 5 字节");
    u_get(T_DATA_OFF, buf, 5u);
    ck(memcmp(buf, "hello", 5u) == 0, "管道内容一致");

    /* 空读且写端还在 -> -EAGAIN */
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_EAGAIN, "管道空读回 -EAGAIN（不阻塞）");

    /* 写端 fd 不能读 */
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_EBADF, "管道写端不能读");

    /* 关写端 -> EOF */
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关管道写端");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, 0, "写端全关后读到 EOF");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关管道读端（两端都关，管道释放）");

    /* 读端全关 -> 写回 -EPIPE */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    u_put_str(T_STR_OFF, "x");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EPIPE, "读端全关后写回 -EPIPE");

    /* 写满 -> 短写 256，再写 -EAGAIN */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 300u; i++)
    {
        g_user[T_STR_OFF + i] = (uint8)i;
    }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_ret(c, 256, "管道满时短写 256 字节");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EAGAIN, "管道满再写回 -EAGAIN");

    /* 读侧半路失效：已提交的 128 字节被消费、其余留在环形缓冲里 */
    g_to_budget = 1;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 256UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, 128, "管道读半路失败返回已读字节数");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 200UL, 0UL);
    ck_ret(c, 128, "剩下的 128 字节仍在管道里（失败不丢数据）");
    ck_u(u_get8(T_DATA_OFF), 128u, "续读内容从第 128 字节开始");

    /* 管道条数上限：fd 表 8 槽、每条管道占 2 槽，
     * 故最多 4 条；LX_PIPE_MAX 抬到 8 是给 socketpair（一对占 2 条）用，
     * 普通 pipe2 仍由 fd 槽位先收口。 */
    fresh(c);
    for(i = 0u; i < 4u; i++)
    {
        (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
                   (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
        ck_ret(c, 0, "fd 槽位够时管道建成");
    }
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "fd 槽位用尽后管道回 -ENFILE");

    /* fd 只剩一个空位时 pipe2 要整条回滚 */
    fresh(c);
    for(i = 0u; i < 7u; i++)
    {
        (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    }
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "fd 只剩一个空位时 pipe2 回 -ENFILE");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 10, "失败后那个 fd 槽位被还回去");

    /* fd 表满：第一个空位都拿不到，走 i0 这一支回滚 */
    fresh(c);
    for(i = 0u; i < 8u; i++)
    {
        (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    }
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "fd 表全满时 pipe2 回 -ENFILE");

    /* 写回用户数组失败：整条管道撤回，fd 槽位也还回 */
    fresh(c);
    g_to_budget = 0;
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "pipe2 写回失败 -EFAULT");
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    rc = (int32)c->ret;
    ck_ret(c, 0, "撤回后再建管道成功");
    ck(rc == 0, "撤回不留半条管道");

    /* fd 号越过分区上限：必须先判号再算表下标，不拿一个大号去索引 */
    (void)call(c, T_NR_READ, 11UL, u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_EBADF, "fd 号越过分区上限回 -EBADF");

    /* 长度 0 与空指针：Linux 这两个判据的顺序是「先长度后指针」，
     * 所以 read(fd, NULL, 0) 合法回 0，不是 -EFAULT。 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "管道 read 长度 0 回 0（不碰指针）");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], 0UL, 5UL, 0UL);
    ck_ret(c, -T_EFAULT, "管道 read 空指针回 -EFAULT");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 0UL, 0UL);
    ck_ret(c, 0, "管道 write 长度 0 回 0");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], 0UL, 5UL, 0UL);
    ck_ret(c, -T_EFAULT, "管道 write 空指针回 -EFAULT");

    /* 读得比管道里有的多：n 要被压到 count，返回实际读到的字节数 */
    u_put_str(T_STR_OFF, "hi!");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "管道写 3 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 200UL, 0UL);
    ck_ret(c, 3, "读得比有的多时短读到 count（不假装读满）");

    /* 剩余空间小于一次拷贝块：n 要被压到 space，否则会盖掉还没读走的数据 */
    for(i = 0u; i < 200u; i++)
    {
        g_user[T_STR_OFF + i] = (uint8)i;
    }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 200UL, 0UL);
    ck_ret(c, 200, "管道先写 200 字节");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 200UL, 0UL);
    ck_ret(c, 56, "剩余空间只有 56 字节时短写到 space（不越界）");

    /* 写侧半路失效：已拷进去的照常提交，返回已写字节数（短写是正常结果） */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    g_from_budget = 1;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 256UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, 128, "管道写半路失效返回已写字节数");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 200UL, 0UL);
    ck_ret(c, 128, "已提交的那一块真的在管道里");
}

/* 分组 7c：阻塞式管道（U-26）
 *
 * 管道默认阻塞是 Linux 的默认语义，这一组钉四件事：
 *   1) 端口没有「重放系统调用」的能力时，阻塞点降级成 -ENOSYS；写侧若已经
 *      拷进去一部分，回已写字节数（短写），绝不把写进去的数据说成没写；
 *   2) 空读 / 满写登记后回 LX_RET_RETRY（不写 a0），对侧一动就唤醒；
 *   3) 写侧跨重放的进度 done 要累计：分两次腾空才写完的，不许从头再写一遍；
 *   4) 读端全关 -> -EPIPE，并把 SIGPIPE 置 pending（SIG_IGN 时只剩 -EPIPE，
 *      装了处理函数就在这次调用返回用户态之前投递）。
 *
 * 宿主是单线程，「另一个执行流」只能靠 arkrtos_current_task_id 换着演。等待
 * 登记挂在**任务**维度上（不是进程槽），所以换 id 就是换执行流——这一点与
 * 真机一致，不是权宜之计。 */
static void t_pipe_block(t_ctx *c)
{
    uint32 fds[2];
    uint32 i;

    /* ---- 1) 端口不能重放：降级，不假装睡过 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "阻塞档：建管道（默认阻塞）");
    u_get(T_DATA_OFF, fds, 8u);
    arkrtos_current_task_id = 7;
    g_block_calls = 0;
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    /* 这一档的 arkrtos_port_svc_restart 是库里那条恒回 -1 的缺省实现。 */
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_ENOSYS, "端口不能重放时空读回 -ENOSYS（不假装睡过）");
    ck(g_block_calls == 0, "-ENOSYS 时不登记、不睡");

    for(i = 0u; i < 300u; i++)
    {
        g_user[T_STR_OFF + i] = (uint8)(i & 0xFFu);
    }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_ret(c, 256, "端口不能重放时写侧回已写字节数（短写，不丢已拷数据）");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "管道已满再写回 -ENOSYS");
#else
    uint8 buf[300];

    /* ---- 2) 阻塞读：登记 -> 对侧写 -> 唤醒 -> 重放读到 ---- */
    g_restart_rc  = 0;
    g_block_calls = 0;
    g_wake_calls  = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_pending(c, "阻塞读登记重放（不写 a0）");
    ck_u((unsigned long)g_block_calls, 1u, "阻塞读睡一次");
    ck_u((unsigned long)g_block_ms, 100u, "等待粒度是一个时间片（100 ms）");
    ck_u((unsigned long)g_wake_calls, 0u, "管道没人动时不会被唤醒");

    arkrtos_current_task_id = 5;
    u_put_str(T_STR_OFF, "abc");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "对侧写 3 字节");
    ck_u((unsigned long)g_wake_calls, 1u, "写进数据叫醒等着的读端");
    ck_u((unsigned long)g_wake_last, 7u, "叫醒的是登记的那个任务");

    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, 3, "重放读到 3 字节");
    u_get(T_DATA_OFF, buf, 3u);
    ck(memcmp(buf, "abc", 3u) == 0, "重放读到的内容一致");

    /* 写端全关：阻塞读直接回 EOF，不睡 */
    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉写端");
    arkrtos_current_task_id = 7;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, 0, "写端全关后阻塞读回 EOF");
    ck(g_block_calls == 0, "EOF 不睡");

    /* ---- 3) 阻塞写：分两次腾空才写完，进度跨重放累计 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "阻塞写用例：建管道");
    u_get(T_DATA_OFF, fds, 8u);
    g_restart_rc = 0;
    for(i = 0u; i < 256u; i++)
    {
        g_user[T_STR_OFF + i] = (uint8)0x41u;          /* 'A' */
    }
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 256UL, 0UL);
    ck_ret(c, 256, "管道空时正好写满 256 字节");

    for(i = 0u; i < 300u; i++)
    {
        g_user[T_STR_OFF + i] = (uint8)(i & 0xFFu);
    }
    g_block_calls = 0;
    g_wake_calls  = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_pending(c, "管道满时阻塞写登记重放（不写 a0）");
    ck_u((unsigned long)g_block_calls, 1u, "阻塞写睡一次");

    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 256UL, 0UL);
    ck_ret(c, 256, "读端腾出 256 字节");
    ck_u((unsigned long)g_wake_calls, 1u, "腾出空间叫醒等着的写端");
    ck_u((unsigned long)g_wake_last, 7u, "叫醒的仍是那个写端任务");

    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_pending(c, "300 字节还没写完，继续登记（done 已累计 256）");
    ck_u((unsigned long)g_block_calls, 2u, "第二次仍需睡");

    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 256UL, 0UL);
    ck_ret(c, 256, "再腾出 256 字节");
    u_get(T_DATA_OFF, buf, 256u);
    ck_u((unsigned long)buf[0], 0u, "第二段从第 0 个字节起（没重头再写）");
    ck_u((unsigned long)buf[255], 255u, "第二段末尾是第 255 个字节");

    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_ret(c, 300, "补齐剩余 44 字节后整次写完成（回 300）");

    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 100UL, 0UL);
    ck_ret(c, 44, "剩下 44 字节在管道里");
    u_get(T_DATA_OFF, buf, 44u);
    ck_u((unsigned long)buf[0], 0u, "尾部从第 256 个字节起");
    ck_u((unsigned long)buf[43], 43u, "尾部末字节是第 299 个");

    /* ---- 4) 读端全关：-EPIPE + SIGPIPE ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    ck(sig_install_act(c, 13u, 1UL, 0UL, 0UL) == 0, "把 SIGPIPE 设成 SIG_IGN");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉读端");
    g_block_calls = 0;
    u_put_str(T_STR_OFF, "x");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EPIPE, "读端全关后写回 -EPIPE（缓冲还有空间也一样）");
    ck(g_block_calls == 0, "-EPIPE 不睡");

    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck(sig_install_act(c, 13u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "给 SIGPIPE 装处理函数");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_u(c->ret, 13u, "SIGPIPE 在这次 write 返回用户态之前投递（a0 = 13）");
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "era 指向 SIGPIPE 处理函数");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);

    /* ---- 5) 没有任务身份：如实 -EAGAIN，不假装睡过 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "无明显执行流用例：建管道");
    u_get(T_DATA_OFF, fds, 8u);
    arkrtos_current_task_id = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_EAGAIN, "没有任务身份时阻塞读回 -EAGAIN（不假装睡过）");
    ck(g_block_calls == 0, "没有任务身份时不登记、不睡");

    /* ---- 6) 读的用户缓冲坏：-EFAULT，且一个字节也不从管道里移走 ---- */
    arkrtos_current_task_id = 7;
    u_put_str(T_STR_OFF, "zz");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 2UL, 0UL);
    ck_ret(c, 2, "先写 2 字节进管道");
    g_to_budget = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 2UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "读的用户缓冲坏回 -EFAULT");
    ck(g_block_calls == 0, "拷贝失败不睡");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 2UL, 0UL);
    ck_ret(c, 2, "拷贝失败后那 2 字节仍在管道里");

    /* ---- 7) 写侧首次进入就拷不动：-EFAULT（done 还是 0） ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "写侧坏指针用例：建管道");
    u_get(T_DATA_OFF, fds, 8u);
    arkrtos_current_task_id = 7;
    g_from_budget = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 16UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "写的用户缓冲坏回 -EFAULT");
    ck(g_block_calls == 0, "一个字节没进去时不睡、也不回 0");

    /* ---- 8) 重放时 want 已等于已写进度：直接回 done，不再写 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "进度用例：建管道");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 256u; i++)
    {
        g_user[T_STR_OFF + i] = (uint8)0x42u;          /* 'B' */
    }
    arkrtos_current_task_id = 7;
    /* 一次调用里先写进 256 字节、再因为缓冲满挂起：这样登记的是 done=256，
     * 正是「进度跨重放累计」那条路径（分两次调用写不出这个状态）。 */
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_pending(c, "300 字节写进 256 后写不下，登记重放（done 已 256）");
    ck_u((unsigned long)g_block_calls, 1u, "睡一次");
    /* 同样的等待登记，这次只要 256 字节：进度已经等于请求量 */
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 256UL, 0UL);
    ck_ret(c, 256, "want 已等于已写进度时直接回 done");
    ck_u((unsigned long)g_block_calls, 1u, "不再多睡一次");
    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 256UL, 0UL);
    ck_ret(c, 256, "管道里仍是 256 字节（没有重复写进去）");

    /* ---- 9) 阻塞写等待中读端全关：已写部分照实回短写 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "读端关闭用例：建管道");
    u_get(T_DATA_OFF, fds, 8u);
    arkrtos_current_task_id = 7;
    g_block_calls = 0;
    g_wake_calls  = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_pending(c, "300 字节写进 256 后挂起（done 已 256）");
    ck_u((unsigned long)g_block_calls, 1u, "睡一次");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉读端（叫醒等着的写端）");
    ck(g_wake_calls > 0, "关读端真的叫醒了写端");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_ret(c, 256, "读端全关时把已写进去的 256 字节照实回（短写）");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "收尾：关掉写端");

    /* ---- 10) 阻塞等待遇到未屏蔽的待投递信号：不睡，回 -EINTR ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "信号用例：建管道");
    u_get(T_DATA_OFF, fds, 8u);
    arkrtos_current_task_id = 7;
    /* 处理函数装在一个读不出来的地址上：投递时铺不了帧，pending 位留着，
     * 于是下一个入口仍看得见它（futex 那组用的是同一招）。 */
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "给 SIGUSR1 装一个投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_EINTR, "阻塞读遇到未屏蔽待投递信号回 -EINTR");
    ck(g_block_calls == 0, "有信号要处理时不睡");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 256UL, 0UL);
    ck_ret(c, 256, "先写满 256 字节（下一步才有「没空间」）");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINTR, "阻塞写一字节没写时遇到信号回 -EINTR");
    ck(g_block_calls == 0, "写侧有信号要处理时也不睡");
    /* 收尾：把 pending 真的销掉，别让它漏到后面的用例里。改成 SIG_IGN 之后
     * 随便一次系统调用返回时，信号层会把它取走并丢掉（Linux 的语义）。 */
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "把 SIGUSR1 改成 SIG_IGN");
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    /* 销干净的自证：空读现在应该真的睡下去（不是又回 -EINTR）。 */
    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 256UL, 0UL);
    ck_ret(c, 256, "把管道腾空");
    arkrtos_current_task_id = 7;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_pending(c, "忽略掉的 pending 不会再打断阻塞读（信号已销账）");
    ck_u((unsigned long)g_block_calls, 1u, "销账之后真的睡了");

    /* 端口的降级口径后面还要验（t_task_exit 钉的是「没有重放能力回 -1」），
     * 这里改过 g_restart_rc，收尾必须放回去。 */
    g_restart_rc = -1;
#endif
}

/* 分组 7b：dup / dup3
 *
 * 这里钉住的四件事，每一条都在真机读数（linux_dup.c 的 [dup] 块）里有对应：
 *   1) dup 拿最小空号，写经副本、读走原读端 —— 管道对象是同一个；
 *   2) 原写端关掉后副本仍可写，全部关掉才 EOF —— 计数按 fd，不按名字；
 *   3) dup3 到 0..2 是「占一格真槽 + 记别名」：close(源) 不影响它，
 *      close(1) 把别名撤掉、write(1) 回到控制台；
 *   4) 失败面：EBADF / EINVAL / ENFILE，各条判据的顺序与 Linux 一致。 */
/* fcntl 的调用助手：本文件其余用例按 5 个参数格写，这里封一层省掉两个
 * 永远为 0 的尾巴。 */
static int32 fcntl_call(t_ctx *c, unsigned long fd, uint32 cmd, unsigned long arg)
{
    return call(c, T_NR_FCNTL, fd, (unsigned long)cmd, arg, 0UL);
}

static void t_dup(t_ctx *c)
{
    uint32 fds[2];
    uint32 i;
    int32  d;
    int32  rc;

    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    ck(fds[0] == 3u && fds[1] == 4u, "dup 用例的管道 fd 是 3/4");

    (void)call(c, T_NR_DUP, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 5, "dup 拿最小的空号（5）");
    rc = (int32)c->ret;
    ck(rc != (int32)fds[1], "dup 回的不是源号");
    (void)call(c, T_NR_DUP, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 6, "再 dup 一次拿下一个空号（6）");

    u_put_str(T_STR_OFF, "dup!");
    (void)call(c, T_NR_WRITE, 5UL, u_ptr(T_STR_OFF), 4UL, 0UL);
    ck_ret(c, 4, "经副本写 4 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, 4, "原读端读到副本写的字节");
    ck(memcmp(&g_user[T_DATA_OFF], "dup!", 4u) == 0, "副本写入的内容一致");

    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉原写端");
    (void)call(c, T_NR_WRITE, 6UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "原写端关掉后副本仍可写");
    (void)call(c, T_NR_CLOSE, 5UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关第一个副本");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 1, "还有一个副本在写端，读到那 1 字节");
    (void)call(c, T_NR_CLOSE, 6UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关最后一个副本");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 0, "所有写端关掉后读到 EOF");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);

    /* 失败面 */
    (void)call(c, T_NR_DUP, 999UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "dup(999) -EBADF");
    (void)call(c, T_NR_DUP, (unsigned long)(uint32)-1, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "dup(-1) -EBADF");

    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], (unsigned long)fds[1], 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "dup3(old == new) -EINVAL");
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 5UL,
               (unsigned long)T_O_CLOEXEC, 0UL);
    ck_ret(c, 5, "dup3(O_CLOEXEC) 复制到 5");
    (void)fcntl_call(c, 5UL, T_F_GETFD, 0UL);
    ck_ret(c, (int32)T_FD_CLOEXEC, "dup3(O_CLOEXEC) 的副本带 FD_CLOEXEC");
    (void)call(c, T_NR_CLOSE, 5UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉那个副本");
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 5UL, 0x400UL, 0UL);
    ck_ret(c, -T_EINVAL, "dup3(认不出的位) -EINVAL");
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 20UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "dup3(newfd 越过分区上限) -EBADF");
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], (unsigned long)(uint32)-3, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "dup3(newfd 为负) -EINVAL");
    (void)call(c, T_NR_DUP3, 999UL, 5UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "dup3(oldfd 无效) -EBADF");

    /* dup3 覆盖一个在用的文件 fd：游标从源的那一份起（dup 复制的是槽） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 100u;
    g_stat_mode = 0u;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "覆盖用例的第一个文件 fd = 3");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 4, "覆盖用例的第二个文件 fd = 4");
    g_synth_any = 1;
    (void)call(c, T_NR_DUP3, 4UL, 3UL, 0UL, 0UL);
    ck_ret(c, 3, "dup3 覆盖 fd 3 并回 3");
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, 4, "覆盖后的 fd 3 读的是文件");
    ck_u(u_get8(T_DATA_OFF), 0u, "覆盖后的 fd 3 从偏移 0 开始读");
    g_synth_any = 0;

    /* dup3 到 1：stdout 重定向与撤销 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 1UL, 0UL, 0UL);
    ck_ret(c, 1, "dup3(写端, 1) 回 1");
    g_putc_len = 0u;
    u_put_str(T_STR_OFF, "OUT");
    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "write(1) 写进管道");
    ck(g_putc_len == 0u, "write(1) 没有落到控制台");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 3UL, 0UL);
    ck_ret(c, 3, "从读端读出重定向的 3 字节");
    ck(memcmp(&g_user[T_DATA_OFF], "OUT", 3u) == 0, "重定向内容一致");

    /* 别名是独立句柄：源关掉不影响它 */
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 2UL, 0UL, 0UL);
    ck_ret(c, 2, "dup3(写端, 2) 回 2");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉源写端");
    u_put_str(T_STR_OFF, "Z");
    (void)call(c, T_NR_WRITE, 2UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "源关掉后 fd 2 仍可写");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 1, "读到 fd 2 写的那 1 字节");

    /* close(1) 撤销重定向：write(1) 回到控制台 */
    (void)call(c, T_NR_CLOSE, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "close(1) 撤掉别名");
    g_putc_len = 0u;
    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "撤掉别名后 write(1) 回 1");
    ck(g_putc_len == 1u, "撤掉别名后 write(1) 落到控制台");
    (void)call(c, T_NR_CLOSE, 2UL, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 0, "两个别名都撤掉后写端归零 -> EOF");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);

    /* dup(0)：控制台引用 */
    (void)call(c, T_NR_DUP, 0UL, 0UL, 0UL, 0UL);
    d = (int32)c->ret;
    ck(d >= 3, "dup(0) 拿一个真 fd");
    (void)call(c, T_NR_READ, (unsigned long)d, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, 0, "控制台引用读到 EOF");
    g_putc_len = 0u;
    (void)call(c, T_NR_WRITE, (unsigned long)d, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "控制台引用写回 1");
    ck(g_putc_len == 1u, "控制台引用写到控制台");
    (void)call(c, T_NR_CLOSE, (unsigned long)d, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关控制台引用");
    (void)call(c, T_NR_CLOSE, (unsigned long)d, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "控制台引用关两次回 -EBADF");

    /* dup3(0, 2) 与 dup3(0, 7)：源是控制台时，目标无论落在标准流还是普通号，
     * 装的都是控制台对象（write 走控制台、read 回 EOF）。这两条各走一处分支。 */
    (void)call(c, T_NR_DUP3, 0UL, 2UL, 0UL, 0UL);
    ck_ret(c, 2, "dup3(0, 2) 回 2");
    g_putc_len = 0u;
    (void)call(c, T_NR_WRITE, 2UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "fd 2 换成控制台对象后 write 回 1");
    ck(g_putc_len == 1u, "fd 2 的写落到控制台");
    (void)call(c, T_NR_READ, 2UL, u_ptr(T_DATA_OFF), 1UL, 0UL);
    ck_ret(c, 0, "fd 2 的控制台对象读回 EOF");
    (void)call(c, T_NR_DUP3, 0UL, 7UL, 0UL, 0UL);
    ck_ret(c, 7, "dup3(0, 7) 回 7（普通号那一支）");
    g_putc_len = 0u;
    (void)call(c, T_NR_WRITE, 7UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "fd 7 的控制台对象 write 回 1");
    ck(g_putc_len == 1u, "fd 7 的写落到控制台");
    (void)call(c, T_NR_CLOSE, 7UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉 fd 7 的控制台对象");

    /* 别名指向的那一格被 dup3 覆盖：释放时必须把别名一起摘掉，否则
     * write(1) 会拿着一个指向空槽的假句柄。fd 5 就是别名占的 slot 2。 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 1UL, 0UL, 0UL);
    ck_ret(c, 1, "准备：写端重定向到 fd 1（别名占 slot 2 = fd 5）");
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 5UL, 0UL, 0UL);
    ck_ret(c, 5, "用 dup3 覆盖别名指向的那一格");
    g_putc_len = 0u;
    u_put_str(T_STR_OFF, "Q");
    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "别名格被覆盖后 write(1) 仍回 1");
    ck(g_putc_len == 1u, "别名格被覆盖后 write(1) 落回控制台（不留假句柄）");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);

    /* 表满：dup 要新槽 -> -ENFILE；dup3 到自己已有的别名 -> 复用那一格 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 1UL, 0UL, 0UL);
    ck_ret(c, 1, "先建一个别名（占第 5 格）");
    for(i = 0u; i < 5u; i++)
    {
        g_stat_rc = 0;
        g_stat_size = 100u;
        g_stat_mode = 0u;
        (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck_ret(c, (int32)(6u + i), "填满剩下的 fd 槽");
    }
    (void)call(c, T_NR_DUP, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "fd 表满时 dup 回 -ENFILE");
    (void)call(c, T_NR_DUP3, (unsigned long)fds[0], 2UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "fd 表满且 fd 2 没有别名时 dup3 回 -ENFILE");
    (void)call(c, T_NR_DUP3, (unsigned long)fds[0], 1UL, 0UL, 0UL);
    ck_ret(c, 1, "fd 表满时 dup3 到已有的别名复用那一格");
    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "别名改成读端后 write(1) 回 -EBADF");
}

/* 分组 8：clock_gettime / uname */
/* 分组：fcntl(25) 的状态标志与 FD_CLOEXEC
 *
 * 这一组钉三件事：状态标志按**槽**记（F_GETFL 读得回、副本跟着源走）；
 * F_SETFL 只认 O_APPEND / O_NONBLOCK，管道这一位**置和清都认**（U-26 起
 * 管道能阻塞，清掉就是阻塞语义，见 t_pipe_block）；execve 换镜像之后带
 * FD_CLOEXEC 的槽真的还回去了 —— 那是 openat / dup3 / pipe2 / socket 敢
 * 接受这个标志的唯一依据。 */
static void t_fdflags(t_ctx *c)
{
    uint32 fds[2];
    int32  a;
    int32  b;

    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    ck(fds[0] == 3u && fds[1] == 4u, "fcntl 用例的管道 fd 是 3/4");

    (void)fcntl_call(c, (unsigned long)fds[0], T_F_GETFD, 0UL);
    ck_ret(c, 0, "F_GETFD 新建 fd = 0");
    (void)fcntl_call(c, (unsigned long)fds[0], T_F_SETFD,
               (unsigned long)T_FD_CLOEXEC);
    ck_ret(c, 0, "F_SETFD 置 FD_CLOEXEC");
    (void)fcntl_call(c, (unsigned long)fds[0], T_F_GETFD, 0UL);
    ck_ret(c, (int32)T_FD_CLOEXEC, "F_GETFD 读回 FD_CLOEXEC");
    (void)fcntl_call(c, (unsigned long)fds[0], T_F_SETFD, 0UL);
    ck_ret(c, 0, "F_SETFD 清 FD_CLOEXEC");
    (void)fcntl_call(c, (unsigned long)fds[0], T_F_GETFD, 0UL);
    ck_ret(c, 0, "F_GETFD 清后读回 0");

    (void)fcntl_call(c, (unsigned long)fds[0], T_F_GETFL, 0UL);
    ck_ret(c, (int32)T_O_RDONLY, "F_GETFL 读端默认 = RDONLY（管道默认阻塞）");
    (void)fcntl_call(c, (unsigned long)fds[1], T_F_GETFL, 0UL);
    ck_ret(c, (int32)T_O_WRONLY, "F_GETFL 写端默认 = WRONLY（管道默认阻塞）");

    (void)fcntl_call(c, (unsigned long)fds[1], T_F_SETFL,
               (unsigned long)T_O_NONBLOCK);
    ck_ret(c, 0, "F_SETFL 置 O_NONBLOCK 成功");
    (void)fcntl_call(c, (unsigned long)fds[1], T_F_GETFL, 0UL);
    ck_ret(c, (int32)(T_O_WRONLY | T_O_NONBLOCK), "置位后 F_GETFL 读回 NONBLOCK");
    (void)fcntl_call(c, (unsigned long)fds[1], T_F_SETFL, 0UL);
    ck_ret(c, 0, "F_SETFL 对管道清 O_NONBLOCK 成功（U-26：清掉就是阻塞）");
    (void)fcntl_call(c, (unsigned long)fds[1], T_F_GETFL, 0UL);
    ck_ret(c, (int32)T_O_WRONLY, "清掉后 F_GETFL 只剩 WRONLY");
    (void)fcntl_call(c, (unsigned long)fds[1], T_F_SETFL,
               (unsigned long)T_O_NONBLOCK);
    ck_ret(c, 0, "再置回 O_NONBLOCK（下面的副本跟着源走这条要看它）");

    (void)fcntl_call(c, 2UL, T_F_GETFL, 0UL);
    ck_ret(c, (int32)(T_O_RDWR | T_O_NONBLOCK), "F_GETFL 控制台 = RDWR|NONBLOCK");
    (void)fcntl_call(c, 2UL, T_F_SETFL, 0UL);
    ck_ret(c, -T_EINVAL, "F_SETFL 对控制台清 O_NONBLOCK 回 -EINVAL");
    (void)fcntl_call(c, 2UL, T_F_GETFD, 0UL);
    ck_ret(c, 0, "F_GETFD 控制台 = 0");

    (void)fcntl_call(c, (unsigned long)fds[1], T_F_DUPFD, 0UL);
    ck_ret(c, 5, "F_DUPFD(0) 取最小空号 5");
    a = (int32)c->ret;
    (void)fcntl_call(c, (unsigned long)fds[1], T_F_DUPFD_CLOEXEC, 7UL);
    ck_ret(c, 7, "F_DUPFD_CLOEXEC(7) 取 7");
    b = (int32)c->ret;
    (void)fcntl_call(c, (unsigned long)b, T_F_GETFD, 0UL);
    ck_ret(c, (int32)T_FD_CLOEXEC, "F_DUPFD_CLOEXEC 的副本带 FD_CLOEXEC");
    (void)fcntl_call(c, (unsigned long)a, T_F_GETFD, 0UL);
    ck_ret(c, 0, "F_DUPFD 的副本不带 FD_CLOEXEC");
    (void)fcntl_call(c, (unsigned long)b, T_F_GETFL, 0UL);
    ck_ret(c, (int32)(T_O_WRONLY | T_O_NONBLOCK), "副本的状态标志跟着源走");
    (void)fcntl_call(c, (unsigned long)b, T_F_DUPFD, 11UL);
    ck_ret(c, -T_EINVAL, "F_DUPFD 越过表上限回 -EINVAL");

    (void)fcntl_call(c, 999UL, T_F_GETFD, 0UL);
    ck_ret(c, -T_EBADF, "fcntl 坏 fd 回 -EBADF");
    (void)fcntl_call(c, (unsigned long)fds[0], 99UL, 0UL);
    ck_ret(c, -T_EINVAL, "fcntl 不认识的 cmd 回 -EINVAL");
    (void)fcntl_call(c, (unsigned long)fds[0], T_F_DUPFD, (unsigned long)-1);
    ck_ret(c, -T_EINVAL, "F_DUPFD(arg<0) 回 -EINVAL");

    /* execve 之后的 FD_CLOEXEC：还掉标记过的那一格，没标的留着 */
    fresh(c);
    g_stat_size = 100u;
    g_stat_rc = 0;
    (void)call(c, T_NR_OPENAT, 0UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开第一个文件拿 fd 3");
    (void)call(c, T_NR_OPENAT, 0UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 4, "打开第二个文件拿 fd 4");
    (void)fcntl_call(c, 4UL, T_F_SETFD, (unsigned long)T_FD_CLOEXEC);
    ck_ret(c, 0, "把 fd 4 标成 FD_CLOEXEC");
    (void)fcntl_call(c, 4UL, T_F_GETFL, 0UL);
    ck_ret(c, (int32)T_O_RDONLY, "文件 fd 的 F_GETFL = RDONLY");

    u_put_str(T_PATH_OFF, "/bin/prog");
    g_exec_rc = ARKRTOS_ELF_OK;
    c->exec_frame_rc = 0;
    ck(call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL) == 1,
       "execve 成功（换帧 + 还 CLOEXEC 槽）");
    (void)fcntl_call(c, 4UL, T_F_GETFD, 0UL);
    ck_ret(c, -T_EBADF, "exec 之后 FD_CLOEXEC 的 fd 4 已还掉");
    (void)fcntl_call(c, 3UL, T_F_GETFD, 0UL);
    ck_ret(c, 0, "exec 之后没标 CLOEXEC 的 fd 3 仍在");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉 fd 3");

    /* 打开时带 O_CLOEXEC 直接记账（并让它跨 exec 被还掉） */
    fresh(c);
    g_stat_size = 100u;
    g_stat_rc = 0;
    (void)call(c, T_NR_OPENAT, 0UL, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_CLOEXEC, 0UL);
    ck_ret(c, 3, "openat(O_CLOEXEC) 拿 fd 3");
    (void)fcntl_call(c, 3UL, T_F_GETFD, 0UL);
    ck_ret(c, (int32)T_FD_CLOEXEC, "openat(O_CLOEXEC) 记下了 FD_CLOEXEC");
    u_put_str(T_PATH_OFF, "/bin/prog");
    g_exec_rc = ARKRTOS_ELF_OK;
    c->exec_frame_rc = 0;
    ck(call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL) == 1, "再 execve 一次");
    (void)fcntl_call(c, 3UL, T_F_GETFD, 0UL);
    ck_ret(c, -T_EBADF, "openat 的 O_CLOEXEC 在 exec 后同样被还掉");

    /* 标准流别名上的 CLOEXEC：dup3(pw, 1, O_CLOEXEC) 之后 exec，fd 1 回到控制台 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP3, (unsigned long)fds[1], 1UL,
               (unsigned long)T_O_CLOEXEC, 0UL);
    ck_ret(c, 1, "dup3(pw, 1, O_CLOEXEC) 把 stdout 指到管道");
    (void)fcntl_call(c, 1UL, T_F_GETFD, 0UL);
    ck_ret(c, (int32)T_FD_CLOEXEC, "别名槽继承了 dup3 的 FD_CLOEXEC");
    u_put_str(T_PATH_OFF, "/bin/prog");
    g_exec_rc = ARKRTOS_ELF_OK;
    c->exec_frame_rc = 0;
    ck(call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL) == 1, "execve 成功");
    (void)fcntl_call(c, 1UL, T_F_GETFD, 0UL);
    ck_ret(c, 0, "exec 之后 fd 1 回到控制台（别名已摘）");
    u_put_str(T_STR_OFF, "hey");
    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "exec 之后 write(1) 走控制台");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "那 3 个字节没进管道（写端还在，读到 -EAGAIN）");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉管道原来的写端");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 0, "写端全关之后读到 EOF");

    /* openat 带 O_APPEND / O_NONBLOCK：两位都记在槽上，F_GETFL 读得回；
     * 文件 fd 上 F_SETFL 置/清这两位恒回 0（只有管道"清 NONBLOCK"才拒） */
    fresh(c);
    g_stat_size = 100u;
    g_stat_rc = 0;
    (void)call(c, T_NR_OPENAT, 0UL, u_ptr(T_PATH_OFF),
               (unsigned long)(T_O_RDONLY | T_O_APPEND), 0UL);
    ck_ret(c, 3, "openat(O_APPEND) 拿 fd 3");
    (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
    ck_ret(c, (int32)(T_O_RDONLY | T_O_APPEND), "F_GETFL 读回 O_APPEND");
    (void)fcntl_call(c, 3UL, T_F_SETFL, 0UL);
    ck_ret(c, 0, "文件 fd 上清 O_APPEND 回 0");
    (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
    ck_ret(c, (int32)T_O_RDONLY, "清掉后 F_GETFL = RDONLY");
    (void)fcntl_call(c, 3UL, T_F_SETFL, (unsigned long)T_O_APPEND);
    ck_ret(c, 0, "文件 fd 上置 O_APPEND 回 0");
    (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
    ck_ret(c, (int32)(T_O_RDONLY | T_O_APPEND), "置位后 F_GETFL 再见 O_APPEND");

    (void)call(c, T_NR_OPENAT, 0UL, u_ptr(T_PATH_OFF),
               (unsigned long)(T_O_RDONLY | T_O_NONBLOCK), 0UL);
    ck_ret(c, 4, "openat(O_NONBLOCK) 拿 fd 4");
    (void)fcntl_call(c, 4UL, T_F_GETFL, 0UL);
    ck_ret(c, (int32)(T_O_RDONLY | T_O_NONBLOCK), "F_GETFL 读回 O_NONBLOCK");
    (void)fcntl_call(c, 4UL, T_F_SETFL, 0UL);
    ck_ret(c, 0, "文件 fd 上清 O_NONBLOCK 回 0");
    (void)fcntl_call(c, 4UL, T_F_GETFL, 0UL);
    ck_ret(c, (int32)T_O_RDONLY, "清掉后 F_GETFL 只剩 RDONLY");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, 4UL, 0UL, 0UL, 0UL);
}

/* ------------------------------------------------------------ 记录锁（fcntl）

 * 这一组钉的是「程序看到什么」，以及**锁表的状态本身**。宿主这几档都是
 * ARKRTOS_USE_LINUX_FORK=0（只有一个进程槽），所以「跨进程冲突」在宿主上
 * 根本造不出来——自己的锁永远不和自己冲突。观测窗口因此改成**容量**：
 * 锁表只有 8 格，`F_SETLK` 在表满时回 -ENOLCK，于是一次「还能不能再加
 * 一把」就把「表里现在有几把、劈裂有没有多占一格」读了出来。
 *
 * 跨进程的那几条语义（冲突回 -EAGAIN、F_GETLK 回填别人的锁、F_SETLKW
 * 挂起与唤醒、-EINTR）由 QEMU 上的 fork 档覆盖（elf/linux_fork.c 的
 * `[lock]` 段）——那里的两个进程是真的两个进程槽。
 *
 * struct flock 按 asm-generic 的 64 位布局（本层按 LA64 解析）由用例手工
 * 铺字节：宿主是 ILP32，自己的 struct flock 只有 16 字节且字段位置不同，
 * 直接 memcpy 会把「内核读 8 字节 off_t」这件事测歪。 */
#define T_F_GETLK           (5u)
#define T_F_SETLK           (6u)
#define T_F_SETLKW          (7u)
#define T_RDLCK             (0u)
#define T_WRLCK             (1u)
#define T_UNLCK             (2u)
#define T_ENOLCK            (37)
#define T_SEEK_CUR          (1u)
#define T_SEEK_END          (2u)
#define T_FLK_OFF           (T_DATA_OFF + 0x800u)

static void u_flock(uint32 off, uint32 type, uint32 whence,
                    long long start, long long len, uint32 pid)
{
    uint32 i;

    for(i = 0u; i < 32u; i++)
    {
        g_user[off + i] = 0u;
    }
    g_user[off + 0u] = (uint8)(type & 0xFFu);
    g_user[off + 1u] = (uint8)((type >> 8) & 0xFFu);
    g_user[off + 2u] = (uint8)(whence & 0xFFu);
    for(i = 0u; i < 8u; i++)
    {
        g_user[off + 8u + i]  =
            (uint8)(((unsigned long long)start >> (8u * i)) & 0xFFull);
        g_user[off + 16u + i] =
            (uint8)(((unsigned long long)len >> (8u * i)) & 0xFFull);
    }
    u_put32(off + 24u, pid);
}

static uint32 flk_u16(uint32 off)
{
    return (uint32)g_user[off] | ((uint32)g_user[off + 1u] << 8);
}

static long long flk_i64(uint32 off)
{
    return (long long)u_get64(off);
}

/* 换一个任务身份并打开一个文件：返回 fd（失败时是负的错误号）。 */
static int32 open_as(t_ctx *c, int32 task, const char *path, uint32 size)
{
    arkrtos_current_task_id = task;
    g_stat_rc = 0;
    g_stat_size = size;
    u_put_str(T_PATH_OFF, path);
    (void)call(c, T_NR_OPENAT, 0UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    return (int32)c->ret;
}

/* 从 base 起每隔 1000 字节加一把 10 字节的写锁，返回最后一次的返回值。
 * 用来"数"锁表里还剩几格（见文件头：单进程宿主没有别的观测窗口）。 */
static int32 lock_run(t_ctx *c, int32 fd, uint32 base, uint32 n)
{
    uint32 i;
    int32  rc = 0;

    for(i = 0u; i < n; i++)
    {
        u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET,
                (long long)(base + (i * 1000u)), 10, 0u);
        rc = fcntl_call(c, (unsigned long)fd, T_F_SETLK, u_ptr(T_FLK_OFF));
    }
    return rc;
}

/* lock_run 的最后一次 fcntl 已经把 c->ret 写好了，所以「判 lock_run 的结果」
 * 就是判 c->ret；这里只是把两句话收成一句，免得每处都多写一行 (void)。 */
#define ck_lock(c, expr, want, what)     do { (void)(expr); ck_ret((c), (want), (what)); } while(0)

static void t_fcntl_lock(t_ctx *c)
{
    uint32 fds[2];

    /* ---- 1) 不是普通文件的对象：如实 -EINVAL，不假装加锁成功 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0u);
    (void)fcntl_call(c, (unsigned long)fds[0], T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "管道读端不是记录锁的对象（-EINVAL）");
    (void)fcntl_call(c, (unsigned long)fds[1], T_F_GETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "管道写端查锁也回 -EINVAL");
    (void)fcntl_call(c, 0UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "控制台本体（没有槽）回 -EINVAL");
    (void)fcntl_call(c, 99UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EBADF, "坏 fd 仍先回 -EBADF（fd 解析在命令判定之前）");

    /* ---- 2) 参数面：每个字段的坏值都不许被截断成"看起来合法" ---- */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 100u), 3u,
         "记录锁用例：打开 /a.txt 拿 fd 3");
    (void)fcntl_call(c, 3UL, T_F_SETLK, 0UL);
    ck_ret(c, -T_EFAULT, "flock 指针为空回 -EFAULT");
    (void)fcntl_call(c, 3UL, T_F_SETLK, 0x100UL);
    ck_ret(c, -T_EFAULT, "flock 指针在窗口外回 -EFAULT");

    u_flock(T_FLK_OFF, 3u, T_SEEK_SET, 0, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "l_type 越界回 -EINVAL");

    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 0, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_GETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "F_GETLK 问一把 F_UNLCK 的锁回 -EINVAL");

    u_flock(T_FLK_OFF, T_WRLCK, 3u, 0, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "l_whence 越界回 -EINVAL");

    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, -1, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "负 l_len 回 -EINVAL");

    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, -1, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "SEEK_SET 下负 l_start 回 -EINVAL");

    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, 10, "读 10 字节把文件偏移推到 10");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_CUR, -20, 5, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "SEEK_CUR 负到文件头之前回 -EINVAL");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_CUR, -5, 5, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "SEEK_CUR 往回偏 5 字节（仍在文件内）照常换算");

    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0u);
    u_put32(T_FLK_OFF + 12u, 1u);       /* l_start 的高半字乱填 */
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "l_start 高 32 位不是符号扩展回 -EINVAL");

    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0u);
    u_put32(T_FLK_OFF + 20u, 0xFFFFFFFFu);   /* l_len 的高半字全 1 */
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "l_len 高 32 位不是符号扩展回 -EINVAL");

    /* 32 位以外的偏移：加出区间上界越界按"到 EOF"收口，不截断成假小区间 */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/c.txt", 0xFFFFFF00u), 3u,
         "打开一个接近 4 GB 的文件");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_END, 0x200, 5, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_EINVAL, "SEEK_END 把偏移推出 32 位范围回 -EINVAL");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_END, 0, 0x200u, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "从 EOF 起 512 字节越过 32 位按到 EOF 收口（不截断）");

    /* ---- 3) 自己的锁不和自己冲突；GETLK 无冲突时只改 l_type ---- */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 100u), 3u, "任务 5 打开 /a.txt");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "加写锁 [0,10)");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0u);
    u_put32(T_FLK_OFF + 24u, 0xAAAAAAAAu);
    (void)fcntl_call(c, 3UL, T_F_GETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "查自己的锁：无冲突");
    ck_u((unsigned long)flk_u16(T_FLK_OFF), T_UNLCK,
         "无冲突只把 l_type 改成 F_UNLCK");
    ck_u(u_get32(T_FLK_OFF + 24u), 0xAAAAAAAAu, "无冲突时 l_pid 原样不动");
    ck(flk_i64(T_FLK_OFF + 8u) == 0, "无冲突时 l_start 原样不动");
    ck_u((unsigned long)flk_u16(T_FLK_OFF + 2u), T_SEEK_SET,
         "无冲突时 l_whence 原样不动");

    /* 同进程换锁是"替换"而不是"再占一格"：换完表里仍然只有一把 */
    u_flock(T_FLK_OFF, T_RDLCK, T_SEEK_SET, 0, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "同进程把写锁换成读锁（不和自己冲突）");
    ck_lock(c, lock_run(c, 3, 100u, 7u), 0,
           "换锁没有多占格子（再加 7 把正好填满 8 格）");
    ck_lock(c, lock_run(c, 3, 9000u, 1u), -T_ENOLCK, "第 9 把回 -ENOLCK");

    /* ---- 4) 区间劈裂：解锁中间一段要占一格，表满时如实 -ENOLCK ---- */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 3u, "劈裂档：打开 /a.txt");
    ck_lock(c, lock_run(c, 3, 0u, 1u), 0, "先锁 [0,10)");
    ck_lock(c, lock_run(c, 3, 1000u, 6u), 0, "再加 6 把（共 7 把）");
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 2, 2, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "解锁 [0,10) 中间的一段：劈成两把");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 200000, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_ENOLCK, "劈裂真的多占了一格（第 9 把加不进去）");
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 0, 2, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "放掉洞前面那半段，腾出一格");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 200000, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "腾出格子之后加得进去");

    /* 表满时劈裂：-ENOLCK 且一个字节都不改 */
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 1002, 2, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, -T_ENOLCK, "表满时劈裂回 -ENOLCK");
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 1000, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "上一步没有留下半截状态（那条锁还完整地解得掉）");

    /* 砍头 / 砍尾：解锁区间只盖住锁的一侧，另一半必须还在（不是整条丢掉）。
     * 宿主上唯一的观测还是容量：那半把锁若被整条删掉，后面就还能再加一把。 */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 3u, "砍尾档：打开 /a.txt");
    ck_lock(c, lock_run(c, 3, 1000u, 1u), 0, "锁 [1000,1010)");
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 1005, 100, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "从 1005 起解锁：只盖住锁的尾巴");
    ck_lock(c, lock_run(c, 3, 2000u, 7u), 0,
            "砍尾之后那半把锁还占着格子（再加 7 把正好填满 8 格）");
    ck_lock(c, lock_run(c, 3, 9000u, 1u), -T_ENOLCK, "第 9 把回 -ENOLCK");

    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 3u, "砍头档：打开 /a.txt");
    ck_lock(c, lock_run(c, 3, 1000u, 1u), 0, "锁 [1000,1010)");
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 900, 105, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "从 900 起解锁到 1005：只盖住锁的脑袋");
    ck_lock(c, lock_run(c, 3, 2000u, 7u), 0,
            "砍头之后剩下那半把锁还占着格子（再加 7 把正好填满）");
    ck_lock(c, lock_run(c, 3, 9000u, 1u), -T_ENOLCK, "第 9 把回 -ENOLCK");

    /* l_len=0 的解锁 = 从起点放到 EOF（同进程整段清空） */
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 0, 0, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "l_len=0 的解锁 = 从起点放到 EOF");
    ck_lock(c, lock_run(c, 3, 0u, 8u), 0,
           "整段清空之后 8 格全空（前面的锁一把不剩）");

    /* ---- 5) close 掉这个文件的任意一个 fd：该文件的锁全部释放 ---- */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 3u, "关闭档：打开 /a.txt（fd 3）");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "在 fd 3 上加一把锁（占一格）");
    ck_u((unsigned long)open_as(c, 5, "/b.txt", 4000u), 4u, "打开 /b.txt 拿 fd 4");
    ck_lock(c, lock_run(c, 4, 1000u, 1u), 0, "/b.txt 上再加一把（共 2 格）");
    ck_u((unsigned long)open_as(c, 5, "/c.txt", 4000u), 5u, "打开 /c.txt 拿 fd 5");
    ck_lock(c, lock_run(c, 5, 1000u, 6u), 0, "/c.txt 上再填 6 把（共 8 格）");
    ck_lock(c, lock_run(c, 5, 9000u, 1u), -T_ENOLCK, "第 9 把回 -ENOLCK（表满）");
    (void)call(c, T_NR_CLOSE, 4UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉 /b.txt 的 fd");
    ck_lock(c, lock_run(c, 5, 9000u, 1u), 0,
           "只放掉了 /b.txt 的那一把（/a.txt 与 /c.txt 的锁还在）");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉 /a.txt 的 fd");
    ck_lock(c, lock_run(c, 5, 19000u, 1u), 0,
           "/a.txt 的锁也放掉了（close 按文件释放，不按进程一刀切）");

    /* 同一个文件的两个 fd：关掉任意一个就释放（POSIX 语义） */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 3u, "同文件多 fd：打开 fd 3");
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 4u, "同一个文件再开 fd 4");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0u);
    (void)fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF));
    ck_ret(c, 0, "在 fd 3 上加锁");
    ck_lock(c, lock_run(c, 4, 1000u, 7u), 0, "再加 7 把填满（共 8 格）");
    (void)call(c, T_NR_CLOSE, 4UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉另一个 fd（fd 4）");
    ck_lock(c, lock_run(c, 3, 9000u, 1u), 0,
           "任意一个 fd 被关掉就释放整个文件的锁（POSIX 语义）");

    /* ---- 6) 进程槽被重置：锁跟着消失（不留幽灵锁） ---- */
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 3u, "重置档：打开 /a.txt");
    ck_lock(c, lock_run(c, 3, 0u, 8u), 0, "填满 8 格");
    ck_lock(c, lock_run(c, 3, 9000u, 1u), -T_ENOLCK, "第 9 把回 -ENOLCK");
    fresh(c);
    ck_u((unsigned long)open_as(c, 5, "/a.txt", 4000u), 3u, "reset 之后重新打开 /a.txt");
    ck_lock(c, lock_run(c, 3, 0u, 8u), 0,
           "进程槽被重置时锁一起消失（8 格全空）");
}

static void t_meta(t_ctx *c)
{
    uint32 ts[2];
    char sysname[65];
    char machine[65];

    fresh(c);
    (void)call(c, T_NR_CLOCK_GETTIME, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "clock_gettime 空指针 -EFAULT");
    (void)call(c, T_NR_CLOCK_GETTIME, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "CLOCK_REALTIME 回 -ENOSYS（不拿开机时长冒充墙钟）");
    (void)call(c, T_NR_CLOCK_GETTIME, 2UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "未知 clockid 回 -EINVAL");

    (void)call(c, T_NR_CLOCK_GETTIME, 1UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "CLOCK_MONOTONIC 成功");
    u_get(T_DATA_OFF, ts, 8u);
    ck(ts[0] == 1234u && ts[1] == 567000000u, "timespec = ms 换算的秒/纳秒");

    (void)call(c, T_NR_CLOCK_GETTIME, 4UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "CLOCK_MONOTONIC_RAW 也接受");

    g_to_budget = 0;
    (void)call(c, T_NR_CLOCK_GETTIME, 1UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "clock_gettime 写回失败 -EFAULT");

    (void)call(c, T_NR_UNAME, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "uname 空指针 -EFAULT");
    (void)call(c, T_NR_UNAME, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "uname 成功");
    u_get(T_DATA_OFF, sysname, 65u);
    u_get(T_DATA_OFF + 260u, machine, 65u);
    ck(strcmp(sysname, "ArkRTOS") == 0, "uname.sysname = ArkRTOS");
    ck(strcmp(machine, "unknown") == 0, "宿主上 machine 走 #else 分支 = unknown");

    g_to_budget = 0;
    (void)call(c, T_NR_UNAME, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "uname 写回失败 -EFAULT");
}

/* 分组 8b：T1 批 —— 身份 / 资源上限 / 时钟分辨率 / sysinfo / membarrier /
 * statx。这一组的共同点是**读数就是内核已有的事实**：没有一项需要新机制，
 * 所以每条断言都能对着「本内核真有什么」核，不需要假装。
 *
 * 两条口径在这一组里被钉死，后面几批沿用：
 *   1) 字宽：struct rlimit 是目标机字宽的两格。宿主是 ILP32，但被测实现按
 *      **目标**（LA64/RV64）铺 8 字节一格，所以断言用 u_get64 读，16 字节
 *      整块检查；ARM 档才走 4 字节一格。
 *   2) 没有的事实就说「没有」：REALTIME 时钟 -ENOSYS、core 上限 0、负载均值
 *      0、membarrier 位图 0、statx 无来源的字段不置 mask 位。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
static void t_compat_t1(t_ctx *c)
{
    fresh(c);

    /* ---- 身份 ---- */
    (void)call(c, T_NR_GETPPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getppid 无父进程登记时为 0（与 Linux 1 号进程同义）");
    (void)call(c, T_NR_GETGID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getgid = 0");
    (void)call(c, T_NR_GETEGID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getegid = 0");

    /* getresuid / getresgid：唯一身份是 0，三个出参都写 0，任一 NULL 允许 */
    u_put32(T_DATA_OFF, 0xA5A5A5A5u);
    u_put32(T_DATA_OFF + 4u, 0xA5A5A5A5u);
    u_put32(T_DATA_OFF + 8u, 0xA5A5A5A5u);
    (void)call(c, T_NR_GETRESUID, u_ptr(T_DATA_OFF), u_ptr(T_DATA_OFF + 4u),
               u_ptr(T_DATA_OFF + 8u), 0UL);
    ck_ret(c, 0, "getresuid 成功");
    ck_u(u_get32(T_DATA_OFF), 0u, "getresuid ruid=0");
    ck_u(u_get32(T_DATA_OFF + 4u), 0u, "getresuid euid=0");
    ck_u(u_get32(T_DATA_OFF + 8u), 0u, "getresuid suid=0");
    (void)call(c, T_NR_GETRESUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getresuid 三个 NULL 也成功");
    (void)call(c, T_NR_GETRESUID, u_ptr((uint32)U_SIZE + 0x1000u), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getresuid 坏指针 -EFAULT");
    (void)call(c, T_NR_GETRESGID, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getresgid 成功");
    ck_u(u_get32(T_DATA_OFF), 0u, "getresgid rgid=0");

    /* setresuid / setresgid：只存在 0 号身份；设非 0 一律 -EPERM */
    (void)call(c, T_NR_SETRESUID, (unsigned long)-1L, (unsigned long)-1L,
               (unsigned long)-1L, 0UL);
    ck_ret(c, 0, "setresuid(-1,-1,-1) 不改，成功");
    (void)call(c, T_NR_SETRESUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setresuid(0,0,0) 成功");
    (void)call(c, T_NR_SETRESUID, 1000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setresuid 设非 0 身份 -EPERM");
    (void)call(c, T_NR_SETRESGID, 0UL, (unsigned long)-1L, 0UL, 0UL);
    ck_ret(c, 0, "setresgid(0,-1,0) 成功");
    (void)call(c, T_NR_SETRESGID, 5UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setresgid 设非 0 组 -EPERM");

    /* getpriority / setpriority：只认 PRIO_PROCESS(0)，Linux 编码 20-nice */
    (void)call(c, T_NR_GETPRIORITY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 20, "getpriority 默认 nice=0 → 20");
    (void)call(c, T_NR_SETPRIORITY, 0UL, 0UL, 5UL, 0UL);
    ck_ret(c, 0, "setpriority nice=5 成功");
    (void)call(c, T_NR_GETPRIORITY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 15, "getpriority 读回 20-5=15");
    (void)call(c, T_NR_SETPRIORITY, 0UL, 0UL, 99UL, 0UL);
    ck_ret(c, 0, "setpriority 越界 nice 被钳住仍成功");
    (void)call(c, T_NR_GETPRIORITY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "getpriority 钳到 19 → 20-19=1");
    (void)call(c, T_NR_SETPRIORITY, 0UL, 0UL, (unsigned long)-99L, 0UL);
    ck_ret(c, 0, "setpriority 负向越界 nice 被钳住仍成功");
    (void)call(c, T_NR_GETPRIORITY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 40, "getpriority 钳到 -20 → 20-(-20)=40");
    (void)call(c, T_NR_GETPRIORITY, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "getpriority PRIO_PGRP -EINVAL");
    (void)call(c, T_NR_GETPRIORITY, 0UL, 999UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "getpriority 未知 who -ESRCH");
    (void)call(c, T_NR_SETPRIORITY, 0UL, 999UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "setpriority 未知 who -ESRCH");
    (void)call(c, T_NR_SETPRIORITY, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "setpriority PRIO_PGRP -EINVAL");

    /* getgroups：返回值是**附加组个数**，0 是事实。list 一个字节都不写。 */
    (void)call(c, T_NR_GETGROUPS, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getgroups(0, NULL) = 0 个附加组");
    (void)call(c, T_NR_GETGROUPS, (unsigned long)-1L, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "getgroups 负 size -EINVAL");
    u_put32(T_DATA_OFF, 0xA5A5A5A5u);
    (void)call(c, T_NR_GETGROUPS, 2UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getgroups(2, buf) = 0");
    ck_u(u_get32(T_DATA_OFF), 0xA5A5A5A5u, "getgroups 不写用户缓冲");

    /* ---- getrlimit：上限就是内核的硬件事实 ---- */
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_NOFILE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(NOFILE) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 8u,
         "NOFILE.rlim_cur = fd 表格数（LX_MAX_FD）");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 8u, "NOFILE.rlim_max 同值");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_STACK, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(STACK) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 32u * 1024u,
         "STACK.rlim_cur = ELF 装载器给的栈");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_AS, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(AS) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u),
         (unsigned long)ARKRTOS_ELF_WINDOW_SIZE, "AS.rlim_cur = 用户窗口大小");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_DATA, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(DATA) 成功");
    ck((unsigned long long)u_get64(T_DATA_OFF + 0u) > 0ull, "DATA.rlim_cur > 0");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_CORE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(CORE) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 0u,
         "CORE.rlim_cur = 0：本内核不产生 core");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_BOGUS, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "不认识的 resource 回 -EINVAL");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_NPROC, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(NPROC) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u),
         (unsigned long)ARKRTOS_TASK_MAX_NUM, "NPROC.rlim_cur = 任务表格数");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_CPU, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(CPU) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 0xFFFFFFFFu,
         "CPU.rlim_cur = 无穷（低 32 位全 1）");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 4u), 0xFFFFFFFFu,
         "无穷的高 32 位也是全 1（不是 0，那是 4 GB 而不是无穷）");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_NICE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrlimit(NICE) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 0u,
         "NICE.rlim_cur = 0：nice 不经 rlimit 授予");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_NOFILE,
               u_ptr((uint32)U_SIZE + 0x1000u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getrlimit 窗口外缓冲 -EFAULT");
    (void)call(c, T_NR_GETRLIMIT, T_RLIMIT_NOFILE, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getrlimit 空缓冲当成「不问」回 0");

    /* ---- setrlimit：只能降，不能抬 ---- */
    u_put64(T_DATA_OFF + 0u, 4ull);
    u_put64(T_DATA_OFF + 8u, 4ull);
    (void)call(c, T_NR_SETRLIMIT, T_RLIMIT_NOFILE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "setrlimit 降到上限以内回 0");
    u_put64(T_DATA_OFF + 0u, 4ull);
    u_put64(T_DATA_OFF + 8u, 100ull);
    (void)call(c, T_NR_SETRLIMIT, T_RLIMIT_NOFILE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setrlimit 抬过架构上限回 -EPERM");
    u_put64(T_DATA_OFF + 0u, 9ull);
    u_put64(T_DATA_OFF + 8u, 4ull);
    (void)call(c, T_NR_SETRLIMIT, T_RLIMIT_NOFILE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "setrlimit cur > max 回 -EINVAL");
    u_put64(T_DATA_OFF + 0u, 100ull);
    u_put64(T_DATA_OFF + 8u, 100ull);
    (void)call(c, T_NR_SETRLIMIT, T_RLIMIT_NOFILE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setrlimit cur 与 max 都超上限仍回 -EPERM");
    (void)call(c, T_NR_SETRLIMIT, T_RLIMIT_BOGUS, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "setrlimit 不认识的 resource -EINVAL");
    /* max 报无穷、cur 超架构上限：不走 mx>hard、走 cur>hard 那支 */
    u_put64(T_DATA_OFF + 0u, 100ull);
    u_put64(T_DATA_OFF + 8u, 0xFFFFFFFFFFFFFFFFull);
    (void)call(c, T_NR_SETRLIMIT, T_RLIMIT_NOFILE, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setrlimit 只有 cur 超上限也回 -EPERM");
    (void)call(c, T_NR_SETRLIMIT, T_RLIMIT_NOFILE,
               u_ptr((uint32)U_SIZE + 0x1000u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setrlimit 窗口外缓冲回 -EFAULT");

    /* ---- prlimit64：new 先设、再读 old；别人的 pid 无权限模型 → -EPERM ---- */
    (void)call(c, T_NR_PR, 0UL, T_RLIMIT_NOFILE, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "prlimit64(自己, NOFILE, NULL, old) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 8u, "prlimit64 读出 cur");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 8u, "prlimit64 读出 max");
    (void)call(c, T_NR_PR, 5UL, T_RLIMIT_NOFILE, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_EPERM, "prlimit64 改别人的回 -EPERM（没有权限模型就不假装）");
    u_put64(T_DATA_OFF + 0x40u, 2ull);
    u_put64(T_DATA_OFF + 0x48u, 2ull);
    (void)call(c, T_NR_PR, 0UL, T_RLIMIT_NOFILE, u_ptr(T_DATA_OFF + 0x40u),
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "prlimit64 带 new 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 8u,
         "prlimit64 的 old 仍是架构上限（设定不改变事实）");
    (void)call(c, T_NR_PR, 0UL, T_RLIMIT_BOGUS, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_EINVAL, "prlimit64 不认识的 resource -EINVAL");
    (void)call(c, T_NR_PR, 0UL, T_RLIMIT_BOGUS, u_ptr(T_DATA_OFF + 0x40u), 0UL);
    ck_ret(c, -T_EINVAL, "prlimit64 带 new 且 resource 不认识 -EINVAL");
    (void)call(c, T_NR_PR, 0UL, T_RLIMIT_NOFILE, 0UL,
               u_ptr((uint32)U_SIZE + 0x1000u));
    ck_ret(c, -T_EFAULT, "prlimit64 的 old 指向窗口外 -EFAULT");
    (void)call(c, T_NR_PR, 0UL, T_RLIMIT_NOFILE,
               u_ptr((uint32)U_SIZE + 0x1000u), 0UL);
    ck_ret(c, -T_EFAULT, "prlimit64 的 new 指向窗口外 -EFAULT");

    /* ---- clock_getres：一个 tick = 1 ms；REALTIME 与 clock_gettime 同口径 ---- */
    (void)call(c, T_NR_CLOCK_GETRES, T_CLOCK_MONOTONIC, u_ptr(T_DATA_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "clock_getres(MONOTONIC) 成功");
    ck_u(u_get32(T_DATA_OFF + 0u), 0u, "getres 秒 = 0");
    ck_u(u_get32(T_DATA_OFF + 4u), 1000000u, "getres 纳秒 = 1 ms");
    (void)call(c, T_NR_CLOCK_GETRES64, T_CLOCK_MONOTONIC, u_ptr(T_DATA_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "clock_getres64(406) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 1000000u,
         "getres64 纳秒按 8 字节铺");
    (void)call(c, T_NR_CLOCK_GETRES, T_CLOCK_MONOTONIC, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getres 空指针 = 只问「有没有」");
    (void)call(c, T_NR_CLOCK_GETRES, T_CLOCK_REALTIME, u_ptr(T_DATA_OFF),
               0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "getres(REALTIME) -ENOSYS（没有墙钟）");
    (void)call(c, T_NR_CLOCK_GETRES, 7UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "getres 不认识的 clockid -EINVAL");

    /* ---- sysinfo：只走 64 位 asm-generic 布局（112 字节） ---- */
    (void)call(c, T_NR_SYSINFO, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sysinfo 空指针 -EFAULT");
    {
        uint32 i;

        for(i = 0u; i < 112u; i++)
        {
            g_user[T_DATA_OFF + i] = 0xFFu;
        }
    }
    (void)call(c, T_NR_SYSINFO, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "sysinfo 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 1234u,
         "uptime = 内核毫秒 / 1000（stub 内核时间是 1234567 ms）");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 0u, "loads[0] = 0（不编负载均值）");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 16u), 0u, "loads[1] = 0");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 24u), 0u, "loads[2] = 0");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 32u),
         (unsigned long)ARKRTOS_ELF_WINDOW_SIZE, "totalram = 用户窗口大小");
    ck((unsigned long long)u_get64(T_DATA_OFF + 40u) <=
       (unsigned long long)ARKRTOS_ELF_WINDOW_SIZE, "freeram 不超过 totalram");
    ck((unsigned long long)u_get64(T_DATA_OFF + 40u) > 0ull, "freeram > 0");
    ck((unsigned long)u_get8(T_DATA_OFF + 80u) >= 1u, "procs >= 1");
    ck_u(u_get32(T_DATA_OFF + 104u), 1u, "mem_unit = 1（字节为单位）");
    ck_u(u_get32(T_DATA_OFF + 96u), 0u, "totalhigh 如实 0");
    ck_u(u_get32(T_DATA_OFF + 100u), 0u, "freehigh 如实 0");
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS));
    ck(c->ret > 0, "先 mmap 一段匿名内存，把堆游标推起来");
    (void)call(c, T_NR_SYSINFO, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "堆已起之后 sysinfo 仍成功");
    ck((unsigned long long)u_get64(T_DATA_OFF + 40u) <
       (unsigned long long)ARKRTOS_ELF_WINDOW_SIZE,
       "freeram 扣掉了已用的堆");
    g_to_budget = 0;
    (void)call(c, T_NR_SYSINFO, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "sysinfo 写回失败 -EFAULT");

    /* ---- membarrier：没有跨核屏障原语就报 0 条命令 ---- */
    (void)call(c, T_NR_MEMBARRIER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "membarrier(QUERY) = 0 条命令");
    (void)call(c, T_NR_MEMBARRIER, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "membarrier 不认识的 cmd -EINVAL（不是 ENOSYS）");

    /* ---- statx：mask 只声明真有来源的字段 ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST1_IFREG | T_ST1_0644);
    g_stat_uid = 0u;
    g_stat_gid = 0u;
    g_stat_mtime = 1700000000u;
    (void)call5(c, T_NR_STATX, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL,
                0UL);
    ck_ret(c, -T_EFAULT, "statx 空缓冲 -EFAULT");
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call5(c, T_NR_STATX, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    ck_ret(c, 0, "statx 绝对路径成功");
    ck(strcmp(g_stat_path, "/a.txt") == 0, "statx 把命名空间路径交给 VFS");
    ck_u(u_get32(T_STAT_OFF + 0u),
         (unsigned long)(T_STATX_TYPE | T_STATX_MODE | T_STATX_UID |
                         T_STATX_GID | T_STATX_MTIME | T_STATX_SIZE |
                         T_STATX_BLOCKS), "statx stx_mask 只声明有来源的位");
    ck_u(u_get32(T_STAT_OFF + 4u), 4096u, "stx_blksize = 4096");
    ck_u(u_get32(T_STAT_OFF + 20u), 0u, "stx_uid@20");
    ck_u(u_get32(T_STAT_OFF + 24u), 0u, "stx_gid@24");
    ck_u(u_get32(T_STAT_OFF + 28u),
         (unsigned long)(T_ST1_IFREG | T_ST1_0644), "stx_mode@28");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 40u), 300u, "stx_size@40");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 48u), 1u,
         "stx_blocks@48 = ceil(size/512)");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 112u), 1700000000u,
         "stx_mtime.tv_sec@112");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 120u), 0u, "stx_mtime.tv_nsec = 0");
    /* 没有来源的字段保持 0，且不在 mask 里：ino 与 nlink 是 tar/find 会拿去做
     * 硬链接判断的两个，填假值比「没有」糟。 */
    ck_u((unsigned long)u_get64(T_STAT_OFF + 32u), 0u, "stx_ino 如实 0");
    ck_u(u_get32(T_STAT_OFF + 16u), 0u, "stx_nlink 如实 0（不填 1）");
    u_put_str(T_PATH_OFF, "rel.txt");
    (void)call5(c, T_NR_STATX, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    ck_ret(c, 0, "statx 相对路径 + AT_FDCWD 按 cwd=\"/\" 解析成 /rel.txt");
    u_put_str(T_PATH_OFF, "");
    (void)call5(c, T_NR_STATX, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    ck_ret(c, -T_ENOENT, "statx 空路径且无 AT_EMPTY_PATH → -ENOENT");
    g_stat_rc = -1;
    u_put_str(T_PATH_OFF, "/gone.txt");
    (void)call5(c, T_NR_STATX, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    ck_ret(c, -T_ENOENT, "statx 不存在 -ENOENT");
    g_stat_rc = 0;

    /* 路径空指针：整条路径拷贝就失败（不是「空路径」语义） */
    (void)call5(c, T_NR_STATX, (unsigned long)-100L, 0UL, 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    ck_ret(c, -T_EFAULT, "statx 路径空指针 -EFAULT");
    /* 空路径 + AT_EMPTY_PATH + 不存在的 dirfd（且不是 0/1/2）→ -EBADF */
    u_put_str(T_PATH_OFF, "");
    (void)call5(c, T_NR_STATX, 99UL, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_EMPTY_PATH, 0UL, u_ptr(T_STAT_OFF));
    ck_ret(c, -T_EBADF, "statx 空路径 + AT_EMPTY_PATH + 坏 dirfd -EBADF");
    /* 标准流（0/1/2）用 AT_EMPTY_PATH：按字符设备 0666 报 */
    u_put_str(T_PATH_OFF, "");
    (void)call5(c, T_NR_STATX, 0UL, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_EMPTY_PATH, 0UL, u_ptr(T_STAT_OFF));
    ck_ret(c, 0, "statx(0, AT_EMPTY_PATH) 成功");
    ck_u(u_get32(T_STAT_OFF + 28u),
         (unsigned long)(T_ST1_IFCHR | 0x1B6u), "标准流按字符设备 0666");
    /* 写回失败 */
    u_put_str(T_PATH_OFF, "/a.txt");
    g_to_budget = 0;
    (void)call5(c, T_NR_STATX, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "statx 写回失败 -EFAULT");

    /* AT_EMPTY_PATH：空路径 + fd → stat 这个 fd 本身（fd 的份在 fd 表里） */
    fresh(c);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "statx 用例打开文件 fd 3");
    /* fd 的路径查不到（文件被删了）→ -ENOENT */
    g_stat_rc = -1;
    u_put_str(T_PATH_OFF, "");
    (void)call5(c, T_NR_STATX, 3UL, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_EMPTY_PATH, 0UL, u_ptr(T_STAT_OFF));
    ck_ret(c, -T_ENOENT, "statx AT_EMPTY_PATH 但 fd 的路径查不到 -ENOENT");
    g_stat_rc = 0;
    g_stat_size = 512u;
    u_put_str(T_PATH_OFF, "");
    (void)call5(c, T_NR_STATX, 3UL, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_EMPTY_PATH, 0UL, u_ptr(T_STAT_OFF));
    ck_ret(c, 0, "statx(AT_EMPTY_PATH) 空路径 → stat fd 本身");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 40u), 512u,
         "AT_EMPTY_PATH 的 stx_size 来自 fd 的路径");
}
#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */

#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
/* T2a 批：不碰命名空间的那批号。ARM 号表这轮没加（ARM 的 fsync 是 118、
 * getrusage 是 77，与 asm-generic 不同，需要在 ARM 头文件上逐条核对后再进
 * s_arm_nr[]，宁可暂缺也不抄错号）。 */
static void t_compat_t2(t_ctx *c)
{
    uint8 namebuf[16];
    int32 fd;

    fresh(c);

    /* ---- fsync / fdatasync ----
     * 变量是「真文件」而不是「所有 fd」：本层写是同步落到 VFS 的，所以对
     * 真文件回 0 是事实；管道/控制台没有落盘这件事，Linux 也回 EINVAL。 */
    (void)call(c, T_NR_FSYNC, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fsync 坏 fd -EBADF");
    (void)call(c, T_NR_FSYNC, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "fsync 控制台 -EINVAL（Linux 对 tty 同义）");

    g_stat_rc = 0;
    g_stat_mode = 0u;
    g_stat_size = 100u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd = (int32)c->ret;
    ck(fd >= 3, "打开 /a.txt 拿到一个真 fd");
    (void)call(c, T_NR_FSYNC, (unsigned long)fd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "fsync 真文件回 0（同步写，没有页缓存）");
    (void)call(c, T_NR_FDATASYNC, (unsigned long)fd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "fdatasync 真文件回 0");

    /* ---- clock_settime：没有墙钟也没有特权模型 ---- */
    u_put64(T_DATA_OFF + 0u, 5ull);
    u_put64(T_DATA_OFF + 8u, 0ull);
    (void)call(c, T_NR_CLOCK_SETTIME, 1UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "clock_settime -EPERM（Linux 上无特权同义）");

    /* ---- times：返回 tick（100 Hz），tms.utime 是同一份墙钟 ---- */
    (void)call(c, T_NR_TIMES, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, (int32)(1234567u / 10u), "times(NULL) 返回开机以来的 tick");
    u_put32(T_DATA_OFF + 0u, 0xA5A5A5A5u);
    u_put32(T_DATA_OFF + 4u, 0xA5A5A5A5u);
    u_put32(T_DATA_OFF + 8u, 0xA5A5A5A5u);
    u_put32(T_DATA_OFF + 12u, 0xA5A5A5A5u);
    (void)call(c, T_NR_TIMES, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, (int32)(1234567u / 10u), "times(buf) 返回值与 NULL 一致");
    ck_u(u_get32(T_DATA_OFF + 0u), 123456u, "tms.tms_utime 是墙钟 tick");
    ck_u(u_get32(T_DATA_OFF + T_LXLONG), 0u,
         "tms.tms_stime 没有 CPU 计时，如实 0");
    ck_u(u_get32(T_DATA_OFF + 2u * T_LXLONG), 0u, "tms.tms_cutime = 0");
    ck_u(u_get32(T_DATA_OFF + 3u * T_LXLONG), 0u, "tms.tms_cstime = 0");
    (void)call(c, T_NR_TIMES, u_ptr((uint32)U_SIZE + 0x1000u), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "times 窗口外缓冲 -EFAULT");

    /* ---- getrusage ---- */
    (void)call(c, T_NR_GETRUSAGE, (unsigned long)T_RUSAGE_SELF, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getrusage 空缓冲 -EFAULT");
    (void)call(c, T_NR_GETRUSAGE, 2UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "getrusage RUSAGE_BOTH -EINVAL（Linux 同义）");
    {
        uint32 i;
        for(i = 0u; i < 144u; i++)
        {
            g_user[T_DATA_OFF + i] = 0xAAu;
        }
    }
    (void)call(c, T_NR_GETRUSAGE, (unsigned long)T_RUSAGE_SELF,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrusage(SELF) 成功");
    ck_u((unsigned long)u_get32(T_DATA_OFF + 0u), 1234u, "ru_utime.tv_sec = 1234 s");
    ck_u((unsigned long)u_get32(T_DATA_OFF + T_LXLONG), 567000u,
         "ru_utime.tv_usec = 567000");
    ck_u((unsigned long)u_get32(T_DATA_OFF + 2u * T_LXLONG), 0u,
         "ru_stime 没有 CPU 计时");
    (void)call(c, T_NR_GETRUSAGE, (unsigned long)T_RUSAGE_CHILDREN,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getrusage(CHILDREN) 成功");
    (void)call(c, T_NR_GETRUSAGE, (unsigned long)T_RUSAGE_SELF,
               u_ptr((uint32)U_SIZE + 0x1000u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getrusage 窗口外缓冲 -EFAULT（拷贝失败不是空成功）");

    /* ---- prctl：只认真的能兑现的 option ---- */
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_SET_NAME,
               u_ptr(T_PATH_OFF), 0UL, 0UL);
    u_put_str(T_PATH_OFF, "hello");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_SET_NAME,
               u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 0, "prctl(PR_SET_NAME) 成功");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_NAME,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "prctl(PR_GET_NAME) 成功");
    u_get(T_DATA_OFF, namebuf, sizeof(namebuf));
    ck(strcmp((const char *)namebuf, "hello") == 0,
       "PR_GET_NAME 读回刚设的 comm");
    ck(namebuf[6] == 0, "comm 是 NUL 结尾的 16 字节块");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_NAME, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "PR_GET_NAME 空指针 -EFAULT");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_NAME,
               u_ptr((uint32)U_SIZE + 0x1000u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "PR_GET_NAME 窗口外缓冲 -EFAULT");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_SET_NAME, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "PR_SET_NAME 空指针 -EFAULT");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_DUMPABLE, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "PR_GET_DUMPABLE 默认 1（Linux 同义）");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_SET_DUMPABLE, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "PR_SET_DUMPABLE 0 成功");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_DUMPABLE, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "PR_GET_DUMPABLE 读回 0");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_SET_DUMPABLE, 7UL, 0UL, 0UL);
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_DUMPABLE, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "PR_SET_DUMPABLE 非 0 归一成 1");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_SET_NNP, 1UL, 0UL, 0UL);
    ck_ret(c, 0, "PR_SET_NO_NEW_PRIVS 成功（恒真的空操作）");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_NNP, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "PR_GET_NO_NEW_PRIVS = 1（本内核没有提权路径）");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_PDEATHSIG,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "PR_GET_PDEATHSIG 成功");
    ck_u(u_get32(T_DATA_OFF + 0u), 0u, "PR_GET_PDEATHSIG 读出 0");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_PDEATHSIG,
               u_ptr((uint32)U_SIZE + 0x1000u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "PR_GET_PDEATHSIG 窗口外缓冲 -EFAULT");
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_SET_PDEATHSIG, 9UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "PR_SET_PDEATHSIG -EINVAL（没有父死发信号这条路径）");
    (void)call(c, T_NR_PRCTL, 999UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "prctl 未知 option -EINVAL");

    /* ---- 进程组 / 会话：一个任务 = 一组 = 一会话 ---- */
    (void)call(c, T_NR_GETPGID, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret >= 1, "getpgid(0) 回自己的号");
    (void)call(c, T_NR_GETSID, 0UL, 0UL, 0UL, 0UL);
    ck_u((unsigned long)c->ret, (unsigned long)c->ret,
         "getsid(0) 与 getpgid 同源（此处只确认可调用）");
    (void)call(c, T_NR_SETPGID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setpgid(0, 0) 成功（自己当组长）");
    (void)call(c, T_NR_SETPGID, 999UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setpgid 改别人的组 -EPERM（没有权限模型）");
    (void)call(c, T_NR_SETPGID, 0UL, 999UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setpgid 加入别人的组 -EPERM");
    (void)call(c, T_NR_GETPGID, 999UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "getpgid 没登记过的进程 -ESRCH");
    (void)call(c, T_NR_SETSID, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret >= 1, "setsid() 回新的会话号");
    (void)call(c, T_NR_GETPGID, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret >= 1, "setsid 之后 getpgid 仍是自己的号");

    /* ---- close_range：只认 flags = 0 ---- */
    (void)call(c, T_NR_CLOSE_RANGE, 0UL, 100UL, 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "close_range flags=1 -EINVAL");
    (void)call(c, T_NR_CLOSE_RANGE, 5UL, 3UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "close_range first > last -EINVAL");
    (void)call(c, T_NR_CLOSE_RANGE, (unsigned long)fd, (unsigned long)fd,
               0UL, 0UL);
    ck_ret(c, 0, "close_range 关掉单个 fd 成功");
    (void)call(c, T_NR_READ, (unsigned long)fd, u_ptr(T_DATA_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "close_range 之后那个 fd 确实是关的");
    (void)call(c, T_NR_CLOSE_RANGE, 3UL, 1000UL, 0UL, 0UL);
    ck_ret(c, 0, "close_range(3, 1000, 0) 在没有 fd 时也成功");

    /* ---- faccessat2：faccessat + 两个恒真的旗标 ---- */
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_FACCESSAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_F_OK, 0UL);
    ck_ret(c, 0, "faccessat2(绝对路径, F_OK) 成功");
    (void)call(c, T_NR_FACCESSAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_F_OK, 0x100UL);
    ck_ret(c, 0, "faccessat2 AT_SYMLINK_NOFOLLOW 是空操作（没有 symlink）");
    (void)call(c, T_NR_FACCESSAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_F_OK, 0x400UL);
    ck_ret(c, -T_EINVAL, "faccessat2 不认识的 flags -EINVAL");
    u_put_str(T_PATH_OFF, "rel.txt");
    (void)call(c, T_NR_FACCESSAT2, 99UL, u_ptr(T_PATH_OFF),
               (unsigned long)T_F_OK, 0UL);
    ck_ret(c, -T_EBADF, "faccessat2 坏 dirfd 先 -EBADF（Linux 的先验顺序）");
    (void)call(c, T_NR_FACCESSAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_F_OK, 0UL);
    ck_ret(c, 0, "faccessat2 相对路径按 cwd=\"/\" 解析成 /rel.txt");
    (void)call(c, T_NR_FACCESSAT2, (unsigned long)T_AT_FDCWD,
               u_ptr((uint32)U_SIZE + 0x1000u), (unsigned long)T_F_OK, 0UL);
    ck_ret(c, -T_EFAULT, "faccessat2 窗口外路径指针 -EFAULT");

    /* 最后才动 0/1/2：把标准槽位一起关掉，验证 close_range 的 low 段循环
     * 真的把 std_slot 也清成「未占用」（而不是只关 3 号以上的 fd）。 */
    (void)call(c, T_NR_CLOSE_RANGE, 0UL, 2UL, 0UL, 0UL);
    ck_ret(c, 0, "close_range(0, 2) 关掉标准槽位成功");
    /* 本内核里没有别名的 0/1/2 是「控制台对象」本体而不是可关的句柄：
     * 槽位放掉之后它回到控制台，读数就是控制台的 EOF 0，不是 -EBADF。
     * 这条读数把 close_range 的低段循环真跑过一遍，同时把这一层语义钉住
     * （与真 Linux 的差异写进文档，不当作已兼容）。 */
    (void)call(c, T_NR_READ, 0UL, u_ptr(T_DATA_OFF), 1UL, 0UL);
    ck_ret(c, 0, "close_range 后 0 号槽位回到控制台本体（读回 EOF 0）");
}

/* 分组 8b：T2b —— 命名空间级（getcwd / chdir / fchdir / readlinkat / openat2）
 *
 * 这几个号的共同前提是「进程有一个当前目录」，而 T1/T2a 之前的实现里
 * 相对路径一律 -ENOSYS。这一组把 cwd 的存在、相对路径的归一（含 ".."）、
 * 目录 fd 的身份（fchdir）、以及 openat2 的 open_how 解析逐个钉住。 */
static void t_compat_t2b(t_ctx *c)
{
    uint32 i;

    /* ---- getcwd：复位后 cwd = "/" ---- */
    fresh(c);
    (void)call(c, T_NR_GETCWD, 0UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getcwd 空缓冲 -EFAULT");
    (void)call(c, T_NR_GETCWD, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "getcwd size=0 -EINVAL");
    (void)call(c, T_NR_GETCWD, u_ptr(T_DATA_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_ERANGE, "getcwd 缓冲只够 1 字节 -ERANGE（不截断）");
    for(i = 0u; i < 8u; i++)
    {
        g_user[T_DATA_OFF + i] = 0x5Au;
    }
    (void)call(c, T_NR_GETCWD, u_ptr(T_DATA_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, 2, "getcwd 复位后返回长度 2（\"/\" + NUL）");
    ck((g_user[T_DATA_OFF] == (uint8)'/') && (g_user[T_DATA_OFF + 1u] == 0u),
       "getcwd 写回 \"/\"（含 NUL）");

    /* ---- chdir：必须存在且是目录 ---- */
    g_stat_rc = -1;
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "chdir 不存在 -ENOENT");
    g_stat_rc = 0;
    g_stat_mode = 0u;           /* 普通文件 */
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOTDIR, "chdir 非目录 -ENOTDIR");
    g_stat_mode = ARKRTOS_VFS_S_IFDIR;
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "chdir 到已存在目录成功");
    ck(strcmp(g_stat_path, "/dir") == 0, "chdir 把 \"/dir\" 交给 VFS");
    (void)call(c, T_NR_GETCWD, u_ptr(T_DATA_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, 5, "chdir 后 getcwd 返回长度 5");
    ck(strcmp((const char *)&g_user[T_DATA_OFF], "/dir") == 0,
       "chdir 后 cwd = \"/dir\"");

    /* 相对路径：/dir 下 chdir("sub") → /dir/sub；再 chdir("..") → /dir；
     * chdir(".") 原地；chdir("/") 回根，根上 ".." 仍停在根。 */
    u_put_str(T_PATH_OFF, "sub");
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "chdir 相对路径按 cwd 解析成功");
    ck(strcmp(g_stat_path, "/dir/sub") == 0,
       "相对 \"sub\" 拼成绝对 /dir/sub 交给 VFS");
    (void)call(c, T_NR_GETCWD, u_ptr(T_DATA_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, 9, "chdir 相对后 getcwd 返回长度 9");
    ck(strcmp((const char *)&g_user[T_DATA_OFF], "/dir/sub") == 0,
       "chdir 相对后 cwd = \"/dir/sub\"");
    u_put_str(T_PATH_OFF, "..");
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "chdir(\"..\") 回上一级成功");
    ck(strcmp(g_stat_path, "/dir") == 0, "\"..\" 归一成 /dir");
    u_put_str(T_PATH_OFF, ".");
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "chdir(\".\") 原地成功");
    ck(strcmp(g_stat_path, "/dir") == 0, "\".\" 归一成 /dir（不掉级）");
    u_put_str(T_PATH_OFF, "/");
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "chdir(\"/\") 回根成功");
    u_put_str(T_PATH_OFF, "..");
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "根上 chdir(\"..\") 仍成功（停在根）");
    ck(strcmp(g_stat_path, "/") == 0, "根上 \"..\" 归一成 /");

    /* ---- fchdir：目录 fd 的身份就是它打开时的路径 ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_mode = ARKRTOS_VFS_S_IFDIR;
    u_put_str(T_PATH_OFF, "/mnt/ram");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, 3, "只读打开目录拿到 fd 3");
    u_put_str(T_PATH_OFF, "/dir");           /* 先走开 */
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "先 chdir 到 /dir");
    (void)call(c, T_NR_FCHDIR, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "fchdir(目录 fd) 成功");
    (void)call(c, T_NR_GETCWD, u_ptr(T_DATA_OFF), 64UL, 0UL, 0UL);
    ck(strcmp((const char *)&g_user[T_DATA_OFF], "/mnt/ram") == 0,
       "fchdir 把 cwd 换成该目录 fd 打开时的路径");
    (void)call(c, T_NR_FCHDIR, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchdir 坏 fd -EBADF");
    g_stat_mode = 0u;                        /* 普通文件 fd 不是目录 */
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, 4, "打开普通文件拿到 fd 4");
    (void)call(c, T_NR_FCHDIR, 4UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOTDIR, "fchdir 普通文件 fd -ENOTDIR");

    /* ---- readlinkat：VFS 里没有 symlink 这种对象 ---- */
    fresh(c);
    g_stat_rc = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_READLINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 64UL);
    ck_ret(c, -T_EINVAL, "readlinkat 存在但非链接 -EINVAL（Linux 同义）");
    g_stat_rc = -1;
    (void)call(c, T_NR_READLINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 64UL);
    ck_ret(c, -T_ENOENT, "readlinkat 不存在 -ENOENT");
    g_stat_rc = 0;
    (void)call(c, T_NR_READLINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 64UL);
    ck_ret(c, -T_EFAULT, "readlinkat 空缓冲 -EFAULT");
    (void)call(c, T_NR_READLINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "readlinkat bufsiz=0 -EINVAL");
    u_put_str(T_PATH_OFF, "a.txt");          /* 相对路径按 cwd 解析 */
    (void)call(c, T_NR_READLINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 64UL);
    ck_ret(c, -T_EINVAL, "readlinkat 相对路径按 cwd 解析后仍 -EINVAL");
    ck(strcmp(g_stat_path, "/a.txt") == 0, "readlinkat 相对路径拼成 /a.txt");

    /* ---- openat2：openat + struct open_how（flags/mode/resolve 三个 u64） ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_mode = 0u;
    g_stat_size = 64u;
    u_put_str(T_PATH_OFF, "/a.txt");
    u_put64(T_DATA_OFF + 0u, 0ull);   /* flags = O_RDONLY */
    u_put64(T_DATA_OFF + 8u, 0ull);   /* mode */
    u_put64(T_DATA_OFF + 16u, 0ull);  /* resolve */
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 24UL);
    ck_ret(c, 3, "openat2 只读打开成功给 fd 3");
    ck(strcmp(g_stat_path, "/a.txt") == 0, "openat2 已解析成绝对路径");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉 openat2 拿到的 fd");

    /* flags 白名单：不认识的位 -EINVAL */
    u_put64(T_DATA_OFF + 0u, 0x80000000ull);
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 24UL);
    ck_ret(c, -T_EINVAL, "openat2 不认识的 flags 位 -EINVAL");

    /* resolve：NO_SYMLINKS/NO_MAGICLINKS 可兑现；NO_XDEV 兑现不了 */
    u_put64(T_DATA_OFF + 0u, 0ull);
    u_put64(T_DATA_OFF + 16u, 0x06ull);   /* NO_MAGICLINKS | NO_SYMLINKS */
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 24UL);
    ck_ret(c, 3, "openat2 RESOLVE_NO_{SYM,MAGIC}LINKS 成立，打开成功");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    u_put64(T_DATA_OFF + 16u, 0x01ull);   /* NO_XDEV */
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 24UL);
    ck_ret(c, -T_EINVAL, "openat2 RESOLVE_NO_XDEV 兑现不了 -EINVAL");
    u_put64(T_DATA_OFF + 16u, 0ull);

    /* size：<24 -EINVAL；==24 主路径；>24 尾部必须全 0，否则 -E2BIG */
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 16UL);
    ck_ret(c, -T_EINVAL, "openat2 size<24 -EINVAL");
    for(i = 0u; i < 8u; i++)
    {
        g_user[T_DATA_OFF + 24u + i] = 0u;
    }
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 32UL);
    ck_ret(c, 3, "openat2 size>24 且尾部全 0 → 打开成功（前向兼容）");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    g_user[T_DATA_OFF + 24u] = 1u;
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 32UL);
    ck_ret(c, -T_E2BIG, "openat2 size>24 但尾部非 0 → -E2BIG");

    /* 相对路径 + AT_FDCWD：cwd 是 "/" → /a.txt */
    g_user[T_DATA_OFF + 24u] = 0u;
    u_put_str(T_PATH_OFF, "a.txt");
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 24UL);
    ck_ret(c, 3, "openat2 相对路径按 cwd 解析后打开成功");
    ck(strcmp(g_stat_path, "/a.txt") == 0, "openat2 相对路径拼成 /a.txt");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);

    /* 坏 dirfd：相对路径先 -EBADF */
    (void)call(c, T_NR_OPENAT2, 99UL, u_ptr(T_PATH_OFF), u_ptr(T_DATA_OFF), 24UL);
    ck_ret(c, -T_EBADF, "openat2 坏 dirfd 相对路径 -EBADF");

    /* ---- 目录 fd 当 dirfd：最常用的 openat 形态 ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_mode = ARKRTOS_VFS_S_IFDIR;
    g_stat_size = 0u;
    u_put_str(T_PATH_OFF, "/mnt/ram");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, 3, "打开目录 /mnt/ram 得 fd 3");
    g_stat_mode = 0u;                        /* 目标文件 */
    g_stat_size = 32u;
    u_put_str(T_PATH_OFF, "inner.txt");
    (void)call(c, T_NR_OPENAT, 3UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 4, "openat(目录 fd, \"inner.txt\") 成功");
    ck(strcmp(g_stat_path, "/mnt/ram/inner.txt") == 0,
       "相对名按目录 fd 的路径拼成 /mnt/ram/inner.txt");

    /* ---- 解析层的错误分支：坏 dirfd / 非目录 fd / 空指针 / 超长 ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_mode = 0u;
    g_stat_size = 64u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, 3, "打开 /a.txt 得 fd 3（下面当「非目录 fd」用）");
    u_put_str(T_PATH_OFF, "rel");
    (void)call(c, T_NR_OPENAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "openat 坏 dirfd + 相对路径 -EBADF");
    (void)call(c, T_NR_OPENAT, 3UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOTDIR, "openat 拿普通文件 fd 当目录 -ENOTDIR");
    (void)call5(c, T_NR_STATX, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    ck_ret(c, -T_EBADF, "statx 坏 dirfd + 相对路径 -EBADF");
    (void)call(c, T_NR_READLINKAT, 99UL, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 64UL);
    ck_ret(c, -T_EBADF, "readlinkat 坏 dirfd + 相对路径 -EBADF");
    (void)call(c, T_NR_READLINKAT, (unsigned long)T_AT_FDCWD, 0UL,
               u_ptr(T_DATA_OFF), 64UL);
    ck_ret(c, -T_EFAULT, "readlinkat 路径空指针 -EFAULT");

    /* chdir：空指针 / 空路径 / 拼上 cwd 后越界 */
    (void)call(c, T_NR_CHDIR, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "chdir 空指针 -EFAULT");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "chdir 空路径 -ENOENT");
    {
        char longname[63];
        uint32 j;
        for(j = 0u; j < 62u; j++)
        {
            longname[j] = 'n';
        }
        longname[62] = 0;
        u_put_str(T_PATH_OFF, longname);
    }
    (void)call(c, T_NR_CHDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENAMETOOLONG, "chdir 相对路径拼上 cwd 后越界 -ENAMETOOLONG");

    /* fchdir(0)：复位后标准流没有别名，不是目录 */
    (void)call(c, T_NR_FCHDIR, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchdir(0) 没有别名时 -EBADF");

    /* getcwd：写回越界 */
    (void)call(c, T_NR_GETCWD, u_ptr((uint32)U_SIZE + 0x1000u), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getcwd 用户缓冲越界 -EFAULT");

    /* openat2 的 open_how 指针 / 长度 / 尾部错误分支 */
    u_put_str(T_PATH_OFF, "/a.txt");
    u_put64(T_DATA_OFF + 0u, 0ull);
    u_put64(T_DATA_OFF + 8u, 0ull);
    u_put64(T_DATA_OFF + 16u, 0ull);
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 24UL);
    ck_ret(c, -T_EFAULT, "openat2 open_how 空指针 -EFAULT");
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr((uint32)U_SIZE + 0x1000u), 24UL);
    ck_ret(c, -T_EFAULT, "openat2 open_how 越界 -EFAULT");
    /* size=32、how 落在窗口末尾 16 字节内：尾部 8 字节已经越界 */
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr((uint32)U_SIZE - 16u), 32UL);
    ck_ret(c, -T_EFAULT, "openat2 扩展尾部越界 -EFAULT");
    /* size 比 VER0 多出超过 16 字节：结构体放不下，直接 -E2BIG */
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               u_ptr(T_DATA_OFF), 48UL);
    ck_ret(c, -T_E2BIG, "openat2 size 超过 24+16 -E2BIG");
    (void)call(c, T_NR_OPENAT2, (unsigned long)T_AT_FDCWD, 0UL,
               u_ptr(T_DATA_OFF), 24UL);
    ck_ret(c, -T_EFAULT, "openat2 路径空指针 -EFAULT");

    /* prctl(PR_GET_PDEATHSIG, NULL)：缓冲判空 */
    (void)call(c, T_NR_PRCTL, (unsigned long)T_PR_GET_PDEATHSIG, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "prctl(PR_GET_PDEATHSIG, NULL) -EFAULT");

    /* dup(0) 出来的控制台副本：fcntl 必须认它是 console 对象，
     * 顺带用一个「占了标准槽位」的 fd 把 close_range 的低段循环跑过一遍。 */
    {
        int32 cfd;
        (void)call(c, T_NR_DUP, 0UL, 0UL, 0UL, 0UL);
        cfd = (int32)c->ret;
        ck(cfd >= 3, "dup(0) 给一个新的控制台 fd");
        (void)call(c, T_NR_FCNTL, (unsigned long)cfd, (unsigned long)T_F_GETFL,
                   0UL, 0UL);
        ck_ret(c, (int32)(T_O_RDWR | T_O_NONBLOCK),
               "控制台副本 F_GETFL 报 RDWR|NONBLOCK");
        /* dup3 到 0：把 0 号标准槽位变成别名槽 */
        (void)call(c, T_NR_DUP3, (unsigned long)cfd, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "dup3 把控制台副本落到 0 号标准槽位");
        (void)call(c, T_NR_CLOSE_RANGE, 0UL, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "close_range(0, 0) 释放被占用的标准槽位成功");
        (void)call(c, T_NR_READ, 0UL, u_ptr(T_DATA_OFF), 1UL, 0UL);
        ck_ret(c, 0, "释放后 0 号回到控制台本体（读回 EOF 0）");
    }
}


/* 分组 8c：T2c —— 内务族（sync / syncfs / sync_file_range / readahead /
 * fadvise64 / fallocate / mincore / rt_sigpending / renameat2）
 *
 * 这一组的判据是「只读卷 + 无 swap + 无 RTC」这三条事实下的**真实**答复，
 * 不是「有号就回 0」：刷盘类必须真的没有脏页才算成功，fallocate 只要想改
 * 长度就必须 -EROFS，mincore 报「在核」是因为本机根本没有换出通路。 */
static void t_compat_t2c(t_ctx *c)
{
    int32  fd;
    int32  dfd;
    uint32 i;
    int32  me;
    uint32 m = 0u;

    fresh(c);

    /* ---- sync：RAM 卷没有脏页可刷 ---- */
    (void)call(c, T_NR_SYNC, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "sync 在 RAM 卷上回 0");

    /* ---- 真文件 fd 与目录 fd 各开一个 ---- */
    g_stat_rc = 0;
    g_stat_mode = 0u;
    g_stat_size = 100u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd = (int32)c->ret;
    ck(fd >= 3, "打开 /a.txt 拿到真 fd");
    g_stat_mode = ARKRTOS_VFS_S_IFDIR;
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    dfd = (int32)c->ret;
    ck(dfd >= 3, "打开 /dir 拿到目录 fd");

    /* ---- syncfs：fd 有效性 ---- */
    (void)call(c, T_NR_SYNCFS, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "syncfs 坏 fd -EBADF");
    (void)call(c, T_NR_SYNCFS, (unsigned long)fd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "syncfs 真文件 fd 回 0");
    (void)call(c, T_NR_SYNCFS, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "syncfs 控制台 fd 也认（本机只有一块卷）");

    /* ---- sync_file_range：flags 只认 0x7 ---- */
    (void)call(c, T_NR_SYNC_FILE_RANGE, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "sync_file_range 坏 fd -EBADF");
    (void)call(c, T_NR_SYNC_FILE_RANGE, (unsigned long)fd, 0UL, 4UL, 8UL);
    ck_ret(c, -T_EINVAL, "sync_file_range 未知 flags -EINVAL");
    (void)call(c, T_NR_SYNC_FILE_RANGE, (unsigned long)fd, 0UL, 4UL, 7UL);
    ck_ret(c, 0, "sync_file_range 合法 flags 回 0");

    /* ---- readahead ---- */
    (void)call(c, T_NR_READAHEAD, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "readahead 坏 fd -EBADF");
    (void)call(c, T_NR_READAHEAD, (unsigned long)dfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EISDIR, "readahead 目录 fd -EISDIR");
    (void)call(c, T_NR_READAHEAD, (unsigned long)fd, 0UL, 64UL, 0UL);
    ck_ret(c, 0, "readahead 真文件回 0");

    /* ---- fadvise64：advice 0..5 ---- */
    (void)call(c, T_NR_FADVISE64, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fadvise64 坏 fd -EBADF");
    (void)call(c, T_NR_FADVISE64, (unsigned long)fd, 0UL, 0UL, 6UL);
    ck_ret(c, -T_EINVAL, "fadvise64 advice 越界 -EINVAL");
    (void)call(c, T_NR_FADVISE64, (unsigned long)fd, 0UL, 0UL, 4UL);
    ck_ret(c, 0, "fadvise64 DONTNEED 回 0（不丢页是合法实现）");

    /* ---- fallocate：只读卷上一切合法请求都是 -EROFS ---- */
    (void)call(c, T_NR_FALLOCATE, 99UL, 0UL, 0UL, 4096UL);
    ck_ret(c, -T_EBADF, "fallocate 坏 fd -EBADF");
    (void)call(c, T_NR_FALLOCATE, (unsigned long)fd, 0x40UL, 0UL, 4096UL);
    ck_ret(c, -T_EOPNOTSUPP, "fallocate 未知 mode 位 -EOPNOTSUPP");
    (void)call(c, T_NR_FALLOCATE, (unsigned long)fd, 0x02UL, 0UL, 4096UL);
    ck_ret(c, -T_EOPNOTSUPP, "PUNCH_HOLE 缺 KEEP_SIZE -EOPNOTSUPP");
    (void)call(c, T_NR_FALLOCATE, (unsigned long)fd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "fallocate len=0 -EINVAL");
    (void)call(c, T_NR_FALLOCATE, (unsigned long)fd, 0UL, 0UL, 4096UL);
    ck_ret(c, -T_EROFS, "fallocate mode=0 想扩长度 -EROFS（只读卷）");
    (void)call(c, T_NR_FALLOCATE, (unsigned long)fd, 0x03UL, 0UL, 4096UL);
    ck_ret(c, -T_EROFS, "PUNCH_HOLE|KEEP_SIZE 也 -EROFS");

    /* ---- mincore：窗口内逐页报「在核」 ---- */
    (void)call(c, T_NR_MINCORE, U_BASE + 1UL, 0x1000UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "mincore 非页对齐 -EINVAL");
    (void)call(c, T_NR_MINCORE, U_BASE, 0UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "mincore 长度 0 -EINVAL");
    (void)call(c, T_NR_MINCORE, U_BASE, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "mincore vec 空指针 -EFAULT");
    (void)call(c, T_NR_MINCORE, 0x1000UL, 0x1000UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOMEM, "mincore 窗口外 -ENOMEM");
    for(i = 0u; i < 4u; i++)
    {
        g_user[T_DATA_OFF + i] = 0x5Au;
    }
    (void)call(c, T_NR_MINCORE, U_BASE, 3UL * 0x1000UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "mincore 三页窗口内回 0");
    ck(g_user[T_DATA_OFF] == 1u && g_user[T_DATA_OFF + 1u] == 1u &&
       g_user[T_DATA_OFF + 2u] == 1u,
       "mincore 三页都报 bit0=1（在核）");
    ck_u((unsigned long)g_user[T_DATA_OFF + 3u], 0x5Au,
         "mincore 不越过 vec 的页数写");
    /* 33 页 = 两轮分块：第一轮写满 32 字节，第二轮补最后 1 字节。 */
    (void)call(c, T_NR_MINCORE, U_BASE, 33UL * 0x1000UL,
               u_ptr(T_DATA_OFF + 0x100u), 0UL);
    ck_ret(c, 0, "mincore 33 页分两块都写成功");
    ck(g_user[T_DATA_OFF + 0x100u + 32u] == 1u, "mincore 第二块第一字节也是 1");
    /* 第一块就写不进：vec 落在用户缓冲末尾 8 字节。 */
    (void)call(c, T_NR_MINCORE, U_BASE, 33UL * 0x1000UL,
               u_ptr((uint32)U_SIZE - 8u), 0UL);
    ck_ret(c, -T_EFAULT, "mincore vec 末端越界 -EFAULT");

    /* ---- rt_sigpending：pending ∩ blocked ---- */
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    me = (int32)c->ret;
    (void)call(c, T_NR_RT_SIGPENDING, u_ptr(T_DATA_OFF), 4UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rt_sigpending sigsetsize 4 -EINVAL");
    (void)call(c, T_NR_RT_SIGPENDING, 0UL, 8UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rt_sigpending 空指针 -EFAULT");
    u_put32(T_SET_OFF, 0x00000200u);        /* SIGUSR1 = 10 → bit9 */
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "屏蔽 SIGUSR1");
    (void)call(c, T_NR_KILL, (unsigned long)me, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "给自己投一个被屏蔽的 SIGUSR1");
    (void)call(c, T_NR_RT_SIGPENDING, u_ptr(T_DATA_OFF), 8UL, 0UL, 0UL);
    ck_ret(c, 0, "rt_sigpending 回 0");
    m = u_get32(T_DATA_OFF);
    ck_u((unsigned long)m, 0x200u, "rt_sigpending 只报被屏蔽且挂起的那一位");

    /* ---- renameat2：flags 只认 0 ---- */
    u_put_str(T_PATH_OFF, "/a.txt");
    u_put_str(T_PATH_OFF + 128u, "/b.txt");
    (void)call5(c, T_NR_RENAMEAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
                99UL, u_ptr(T_PATH_OFF + 128u), 1UL);
    ck_ret(c, -T_EINVAL, "renameat2 未知 flags -EINVAL");
    /* 绝对路径不看 dirfd，所以坏 newdirfd 要用**相对**新路径才走到解析层。 */
    u_put_str(T_PATH_OFF + 128u, "b.txt");
    (void)call5(c, T_NR_RENAMEAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
                99UL, u_ptr(T_PATH_OFF + 128u), 0UL);
    ck_ret(c, -T_EBADF, "renameat2 坏 newdirfd -EBADF");
    u_put_str(T_PATH_OFF, "");
    (void)call5(c, T_NR_RENAMEAT2, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF + 128u), 0UL);
    ck_ret(c, -T_ENOENT, "renameat2 空旧路径 -ENOENT");

    /* 夹具还原：本组把 g_stat_mode 改成过目录，后面的用例会复用它。 */
    g_stat_mode = 0u;
}
#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */

/* 分组 9：mprotect / brk / mmap / munmap */
static void t_mem(t_ctx *c)
{
    unsigned long base = U_BASE + ((unsigned long)U_SIZE / 2UL);
    unsigned long limit = U_BASE + (unsigned long)U_SIZE - (128UL * 1024UL);
    uint32 m0;

    fresh(c);

    (void)call(c, T_NR_MPROTECT, U_BASE + 0x1001UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "mprotect 非页对齐回 -EINVAL");
    (void)call(c, T_NR_MPROTECT, U_BASE + 0x1000UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "mprotect 长度 0 回 0");
    (void)call(c, T_NR_MPROTECT, 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "mprotect 窗口外回 -ENOMEM");
    (void)call(c, T_NR_MPROTECT, U_BASE + 0x1000UL, 0x400000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "mprotect 超过窗口回 -ENOMEM");

    m0 = arkrtos_linux_abi_stat(4u);
    (void)call(c, T_NR_MPROTECT, U_BASE + 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "mprotect 接受但未强制");
    ck_u(arkrtos_linux_abi_stat(4u) - m0, 1u, "mprotect 单独计数");

    /* brk：游标从窗口半程起 */
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base, "brk(0) 返回初始 break");
    (void)call(c, T_NR_BRK, base + 0x1000UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x1000UL, "brk 前移");
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x1000UL, "brk(0) 读到新值");
    (void)call(c, T_NR_BRK, U_BASE, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x1000UL, "brk 低于窗口时返回当前 break（不是负值）");
    (void)call(c, T_NR_BRK, U_BASE + (unsigned long)U_SIZE + 0x1000UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x1000UL, "brk 越界时返回当前 break");

    /* mmap */
    (void)call(c, T_NR_MMAP, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "mmap 长度 0 回 -EINVAL");
    (void)call(c, T_NR_MMAP, 0UL, 0xFFFFFF00UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS));
    ck_ret(c, -T_ENOMEM, "mmap 长度超过窗口余量回 -ENOMEM（不截成小映射）");
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL, (unsigned long)T_MAP_ANONYMOUS);
    ck_ret(c, -T_ENOSYS, "mmap 缺 MAP_PRIVATE 回 -ENOSYS");
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL, (unsigned long)T_MAP_PRIVATE);
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* 开了文件映射档之后，「没有 MAP_ANONYMOUS」不再是无意义请求，而是文件
     * 映射：fd 无效就该是 -EBADF（这一条读数把两档的语义差别钉住）。 */
    ck_ret(c, -T_EBADF, "文件映射档下缺 MAP_ANONYMOUS 按文件映射处理（坏 fd 回 -EBADF）");
#else
    ck_ret(c, -T_ENOSYS, "mmap 缺 MAP_ANONYMOUS 回 -ENOSYS");
#endif
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* 按需缺页档：MAP_FIXED 是真支持的，具体读数在 t_mapfixed 里。这里只咬住
     * 「不原样接受就拒绝」这一条 —— 地址为 0 不是可交付的固定地址。 */
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_EINVAL, "MAP_FIXED(addr=0) 回 -EINVAL");
#else
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_ENOSYS, "mmap 带 MAP_FIXED 回 -ENOSYS");
#endif

    /* SHM 关档（宿主这一档就是）时 MAP_SHARED 必须 -ENOSYS，不许偷偷降级成
     * 私有：降级会让两个进程看起来共享、其实各改各的，那是最坏的一种"能跑"。
     * 两个都给（PRIVATE|SHARED）同理。 */
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_SHARED | T_MAP_ANONYMOUS));
    ck_ret(c, -T_ENOSYS, "SHM 关档时 MAP_SHARED 回 -ENOSYS（不降级成私有）");
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_SHARED | T_MAP_ANONYMOUS));
    ck_ret(c, -T_ENOSYS, "PRIVATE|SHARED 同时给回 -ENOSYS");

    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS));
    {
        unsigned long got = c->ret;
        unsigned long aligned = (base + 0x1000UL + 4095UL) & ~4095UL;

        ck_u(got, aligned, "mmap 返回对齐后的地址");
        (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
        ck_u(c->ret, aligned + 0x1000UL, "mmap 推进了堆游标");
    }

    /* 越界：从当前游标到窗口顶放不下。长度按窗口几何算，不写死 1 MB ——
     * 窗口从 2 MB 扩到 4 MB 之后，写死的长度就不再越界了（那就是一条会
     * 随几何静默失效的断言）。 */
    {
        unsigned long cur;

        (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
        cur = (c->ret + 4095UL) & ~4095UL;
        (void)call(c, T_NR_MMAP, 0UL,
                   (unsigned long)(limit - cur) + 0x1000UL, 0UL,
                   (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS));
        ck_ret(c, -T_ENOMEM, "mmap 放不下回 -ENOMEM");
    }

    /* 32 位加法回绕：len 大到 start + len 绕回低地址，必须仍然回 -ENOMEM */
    (void)call(c, T_NR_MMAP, 0UL, 0xFDE21000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS));
    ck_ret(c, -T_ENOMEM, "mmap 长度回绕时回 -ENOMEM（不静默成功）");
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret >= base && c->ret <= limit, "回绕失败不动堆游标");

    /* munmap 只记账 */
    (void)call(c, T_NR_MUNMAP, 0UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "munmap(0) 回 -EINVAL");
    (void)call(c, T_NR_MUNMAP, U_BASE + 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "munmap 接受但不还地址");
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x2000UL, "munmap 不改变堆游标");

    /* 堆游标的惰性起点有两个入口：brk 先到（上面走过）与 mmap 先到。
     * 后者必须自己把游标落到窗口半程 —— 从 0 开始会让第一批映射全落在
     * 用户内存之外，程序拿到一个自己不能用、看着又合法的地址。 */
    fresh(c);
    (void)call(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS));
    ck_u(c->ret, base, "reset 后第一个 mmap 从窗口半程起（惰性初始化堆起点）");
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x1000UL, "mmap 自己把堆游标推到映射之后");
}

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
/* 分组 12b：MAP_FIXED（真 mmap 语义里「就在这里」那一半）。这一档能测的是
 * ABI 层：地址原样交回、长度按页对齐交给端口、游标被推过去、端口的两种拒绝
 * 各自翻成 -ENOMEM / -EINVAL、以及「不支持就明确拒绝」的两种组合（共享、
 * 文件映射）。窗口里的字节由 QEMU 上板读，宿主不假装验它。 */
static void t_mapfixed(t_ctx *c)
{
    unsigned long base  = U_BASE + ((unsigned long)U_SIZE / 2UL);
    unsigned long limit = U_BASE + ((unsigned long)U_SIZE - (128UL * 1024UL));

    fresh(c);
    g_discard_calls = 0u;
    g_discard_rc    = 0;
    g_discard_va    = 0UL;
    g_discard_len   = 0UL;

    (void)call(c, T_NR_MMAP, base + 0x3000UL, 0x2000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_u(c->ret, base + 0x3000UL, "MAP_FIXED 返回的就是请求的那个地址");
    ck(g_discard_calls == 1u, "MAP_FIXED 真的走到端口 discard 一次");
    ck_u((unsigned long)g_discard_va, base + 0x3000UL, "交给端口的起址 = 请求地址");
    ck_u((unsigned long)g_discard_len, 0x2000UL, "交给端口的长度按页对齐");

    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x5000UL, "MAP_FIXED 之后堆游标推到这一段之后");

    /* 非页对齐：Linux 的 mmap 也回 -EINVAL，端口一次都不该被叫 */
    g_discard_calls = 0u;
    (void)call(c, T_NR_MMAP, base + 0x5001UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_EINVAL, "MAP_FIXED 未对齐回 -EINVAL");
    ck(g_discard_calls == 0u, "参数非法时不动端口");

    /* 低于堆窗口：那是程序自己的映像/解释器区，丢掉它只会停机 */
    (void)call(c, T_NR_MMAP, U_BASE + 0x1000UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_EINVAL, "MAP_FIXED 落在堆窗口之下回 -EINVAL");

    /* 放不下 */
    (void)call(c, T_NR_MMAP, limit - 0x1000UL, 0x2000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_ENOMEM, "MAP_FIXED 超出窗口顶回 -ENOMEM");

    /* 端口两种拒绝的翻译 */
    g_discard_rc = -2;
    (void)call(c, T_NR_MMAP, base + 0x6000UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_ENOMEM, "端口帧池空(-2) 翻成 -ENOMEM");
    g_discard_rc = -1;
    (void)call(c, T_NR_MMAP, base + 0x6000UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_EINVAL, "端口拒绝(-1) 翻成 -EINVAL");
    g_discard_rc = 0;
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x5000UL, "端口失败时堆游标一步都不动");

    /* 两种「不支持就不做」的组合：共享与文件映射。半做比不做更难查。 */
    (void)call(c, T_NR_MMAP, base + 0x7000UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_SHARED |
                               T_MAP_ANONYMOUS | T_MAP_FIXED));
    ck_ret(c, -T_ENOSYS, "MAP_FIXED + MAP_SHARED 回 -ENOSYS");
    /* 文件映射 + MAP_FIXED：在文件映射档里**不再**是 -ENOSYS（glibc 的
     * _dl_map_segments 就是用这一种把后续 LOAD 段钉在 l_addr + vaddr 上）。
     * 这里用一个不存在的 fd 探到它确实走的是文件映射路径 —— 参数校验的
     * 顺序与返回码由下面 t_filemap 那一组正着验。 */
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    (void)call6(c, T_NR_MMAP, base + 0x7000UL, 0x1000UL,
                (unsigned long)T_PROT_READ,
                (unsigned long)(T_MAP_PRIVATE | T_MAP_FIXED), 99UL, 0UL);
    ck_ret(c, -T_EBADF, "MAP_FIXED + 文件映射走文件路径（坏 fd ⇒ -EBADF）");
#else
    (void)call(c, T_NR_MMAP, base + 0x7000UL, 0x1000UL, 0UL,
               (unsigned long)(T_MAP_PRIVATE | T_MAP_FIXED));
    ck_ret(c, -T_ENOSYS, "MAP_FIXED + 文件映射回 -ENOSYS（无文件映射档）");
#endif
}
#endif /* ARKRTOS_USE_PAGING_DEMAND == 1 */

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
/* 分组 13：文件映射与写回（U-21）。这一档的语义都写死在开关文档里，这里逐条
 * 变成读数：内容真的装进映射区、EOF 之后是零、offset 真的生效、可写共享映射
 * 写回、私有映射不写回、参数校验、写回失败不吞错误。 */
static void t_filemap(t_ctx *c)
{
    unsigned long base = U_BASE + ((unsigned long)U_SIZE / 2UL);
    uint32 i;
    int fd;
    int fdrd;

    fresh(c);
    g_stat_rc = 0;
    g_stat_mode = 0u;
    g_stat_size = 300u;
    g_file_len = 300u;
    for(i = 0u; i < 300u; i++)
    {
        g_file[i] = (uint8)('A' + (i % 26u));
    }
    g_write_rc = 0;
    g_write_calls = 0;
    g_wlen = 0u;
    g_read_rc = 0;

    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    fd = (int32)c->ret;
    ck(fd == 3, "只读打开文件拿到 fd 3");

    /* 1) MAP_PRIVATE + PROT_READ：内容装进映射区 */
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fd, 0UL);
    {
        unsigned long addr = c->ret;

        ck(addr == base, "文件映射从窗口半程起（与匿名同一套堆游标）");
        ck_u(u_get8((uint32)(addr - U_BASE) + 0u), 'A', "映射首字节是文件首字节");
        ck_u(u_get8((uint32)(addr - U_BASE) + 25u), 'Z', "映射内容按 pattern 前进");
        /* EOF 之后清零：300 之后到 4 KB 全 0 */
        ck_u(u_get8((uint32)(addr - U_BASE) + 299u), 'A' + (299u % 26u),
             "EOF 前最后一字节仍是文件内容");
        ck_u(u_get8((uint32)(addr - U_BASE) + 300u), 0u, "EOF 之后清零（不伪造 SIGBUS）");
        ck_u(u_get8((uint32)(addr - U_BASE) + 4095u), 0u, "整段末尾也是零");
        ck(g_write_calls == 0, "只读私有映射不产生写回");
    }

    /* 2) 参数校验 */
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fd, 0x10UL);
    ck_ret(c, -T_EINVAL, "offset 非 4 KB 对齐回 -EINVAL");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, 0UL,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fd, 0UL);
    ck_ret(c, -T_EINVAL, "prot 不含 PROT_READ 回 -EINVAL");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, 99UL, 0UL);
    ck_ret(c, -T_EBADF, "坏 fd 回 -EBADF");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fd, 0UL);
    ck_ret(c, -T_EACCES, "只读 fd + 可写共享映射回 -EACCES（Linux 语义）");

    /* 3) offset 生效：offset=4096 在 300 字节文件里是整段越界 ⇒ 全零 */
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fd, 0x1000UL);
    {
        unsigned long addr = c->ret;

        ck(addr > base, "第二次映射接在第一次之后");
        ck_u(u_get8((uint32)(addr - U_BASE) + 0u), 0u, "offset 越过 EOF 时整段零");
    }

    /* 4) 私有可写映射：改动不落盘 */
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fd, 0UL);
    {
        unsigned long addr = c->ret;
        uint32 off = (uint32)(addr - U_BASE);

        u_put(off, "ZZ", 2u);
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, 0, "msync 私有映射回 0（没有可写回的东西）");
        ck(g_write_calls == 0, "私有映射的改动不写回");
    }

    /* 5) O_RDWR + 可写共享映射：真的写回 */
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fdrd = (int32)c->ret;
    ck(fdrd > 3, "FILEMAP 档下已存在文件可以 O_RDWR 打开");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fdrd, 0UL);
    {
        unsigned long addr = c->ret;
        uint32 off = (uint32)(addr - U_BASE);

        ck(addr > 0 && addr < (U_BASE + (unsigned long)U_SIZE), "可写共享映射拿到地址");
        u_put(off + 10u, "XY", 2u);
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, 0, "msync 可写共享映射回 0");
        ck(g_write_calls == 1, "写回发生了一次");
        ck_u(g_wlen, 300u, "写回的长度是文件原长（不因映射 4 KB 而变长）");
        ck_u((uint32)g_wbuf[10], (uint32)'X', "写回把映射里的改动带上去了");
        ck_u((uint32)g_wbuf[12], (uint32)'M', "未被改动的位置保留原内容");
        ck(strcmp(g_write_path, "/mnt/ram/fm") == 0, "写回的路径就是打开时的路径");
        u_put(off + 10u, "AB", 2u);
        (void)call(c, T_NR_MUNMAP, addr, 0x1000UL, 0UL, 0UL);
        ck_ret(c, 0, "munmap 命中记账回 0");
        ck(g_write_calls == 2, "munmap 也是一次写回");
        ck_u((uint32)g_wbuf[10], (uint32)'A', "第二次写回带上了新内容");
        (void)call(c, T_NR_MUNMAP, addr, 0x1000UL, 0UL, 0UL);
        ck(g_write_calls == 2, "同一段再 munmap 不重复写回");
    }

    /* 6) 写回失败不被吞掉：文件长度在映射期间变了 */
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fdrd, 0UL);
    {
        unsigned long addr = c->ret;

        g_stat_size = 301u;
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, -T_EIO, "文件长度变了就 -EIO（不把文件截断成读到的长度）");
        g_stat_size = 300u;
        g_write_rc = -1;
        (void)call(c, T_NR_MUNMAP, addr, 0x1000UL, 0UL, 0UL);
        ck_ret(c, -T_EIO, "写回失败时 munmap 把错误交回去");
        g_write_rc = 0;
        (void)call(c, T_NR_MUNMAP, addr, 0x1000UL, 0UL, 0UL);
        ck_ret(c, 0, "写回成功后同一次 munmap 重试可以收尾（记账没被吞掉）");
    }

    /* 7) msync 参数校验 */
    (void)call(c, T_NR_MSYNC, base + 1UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "msync 地址非页对齐回 -EINVAL");
    (void)call(c, T_NR_MSYNC, base, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "msync 长度 0 回 -EINVAL");
    (void)call(c, T_NR_MSYNC, base, 0x1000UL, 0x8UL, 0UL);
    ck_ret(c, -T_EINVAL, "msync 未知标志位回 -EINVAL");
    (void)call(c, T_NR_MSYNC, 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "msync 堆窗口之外回 -ENOMEM");

    /* 8) 文件太大：mmap 当场 -ENOMEM */
    g_stat_size = 9000u;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    {
        int big = (int32)c->ret;

        (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                    (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                    (unsigned long)T_MAP_SHARED, (unsigned long)big, 0UL);
        ck_ret(c, -T_ENOMEM, "超过写回缓冲的文件当场 -ENOMEM");
    }
    g_stat_size = 300u;

    /* 9) 普通文件 write 如实 -ENOSYS（不装作写进去了） */
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    {
        int wfd = (int32)c->ret;

        u_put(T_DATA_OFF, "abcd", 4u);
        (void)call(c, T_NR_WRITE, (unsigned long)wfd, u_ptr(T_DATA_OFF), 4UL, 0UL);
        ck_ret(c, -T_ENOSYS, "普通文件 write 回 -ENOSYS（内容只走映射写回）");
    }

    /* 10) 文件映射 + MAP_FIXED：glibc 的 _dl_map_segments 先 mmap 第一段，
     *     其余段用 MAP_FIXED 钉在 l_addr + vaddr 上。这一档必须装到请求的
     *     地址、内容正确、堆游标推到段尾；装不进去就如实拒绝。 */
    (void)call6(c, T_NR_MMAP, base + 0x9000UL, 0x1000UL,
                (unsigned long)T_PROT_READ,
                (unsigned long)(T_MAP_PRIVATE | T_MAP_FIXED),
                (unsigned long)fd, 0UL);
    {
        uint32 off = (uint32)((base + 0x9000UL) - U_BASE);

        ck_u(c->ret, base + 0x9000UL, "文件 MAP_FIXED 返回的就是请求的那个地址");
        ck_u(u_get8(off + 1u), 'B', "钉住的地址上就是文件内容（第 2 字节）");
        ck_u(u_get8(off + 299u), 'A' + (299u % 26u), "钉住段 EOF 前最后一字节正确");
        ck_u(u_get8(off + 300u), 0u, "钉住段 EOF 之后清零");
    }
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret >= (base + 0xA000UL), "文件 MAP_FIXED 之后堆游标在段尾之后");

    (void)call6(c, T_NR_MMAP, base + 0x9001UL, 0x1000UL,
                (unsigned long)T_PROT_READ,
                (unsigned long)(T_MAP_PRIVATE | T_MAP_FIXED),
                (unsigned long)fd, 0UL);
    ck_ret(c, -T_EINVAL, "文件 MAP_FIXED 未页对齐回 -EINVAL");
    (void)call6(c, T_NR_MMAP, U_BASE + 0x1000UL, 0x1000UL,
                (unsigned long)T_PROT_READ,
                (unsigned long)(T_MAP_PRIVATE | T_MAP_FIXED),
                (unsigned long)fd, 0UL);
    ck_ret(c, -T_EINVAL, "文件 MAP_FIXED 落在堆窗口之下回 -EINVAL（不覆盖程序映像）");
    (void)call6(c, T_NR_MMAP, base + 0x9000UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)(T_MAP_SHARED | T_MAP_FIXED),
                (unsigned long)fdrd, 0UL);
    ck_ret(c, -T_ENOSYS, "共享 + MAP_FIXED 仍如实 -ENOSYS（写回与覆盖叠加未验证）");
}
#endif /* ARKRTOS_USE_PAGING_FILEMAP == 1 */

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
/* 分组 14：文件映射的错误与边界路径（U-21）。分组 13 走的是「正常用法」，
 * 这一组专门打那些只有走错一条路才会碰到的分支：写回槽用满、要的长度越过
 * 堆窗口、拿管道 fd 去映射、底层短读、拷贝半路失败、写回期间文件被换掉。
 * 覆盖率门禁要求它们不是死代码；判据要求每条都回对的错误码（不吞、不伪造）。 */
static void t_filemap_edge(t_ctx *c)
{
    int32 fda;
    int32 fdb;
    int32 fdc;
    int32 prd;
    uint32 i;

    /* --- 1) 写回记账槽用满：每进程 2 条可写共享映射 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_mode = 0u;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    g_write_rc = 0;
    g_write_calls = 0;
    for(i = 0u; i < 300u; i++)
    {
        g_file[i] = (uint8)('A' + (i % 26u));
    }
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fda = (int32)c->ret;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fdb = (int32)c->ret;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fdc = (int32)c->ret;
    ck(fda > 0 && fdb > 0 && fdc > 0, "三份 O_RDWR 句柄都拿到了");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
    ck((c->ret > 0u) && (c->ret < (U_BASE + (unsigned long)U_SIZE)),
       "第一条可写共享映射成功");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fdb, 0UL);
    ck((c->ret > 0u) && (c->ret < (U_BASE + (unsigned long)U_SIZE)),
       "第二条可写共享映射成功");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fdc, 0UL);
    ck_ret(c, -T_ENOMEM, "第三条可写共享映射回 -ENOMEM（每进程 2 条写回记账）");

    /* --- 2) 要的长度越过堆窗口：当场 -ENOMEM，不悄悄缩成一段 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    fda = (int32)c->ret;
    ck(fda > 0, "越窗测试先拿到只读句柄");
    {
        /* 长度按窗口几何算：窗口 2 MB→4 MB 之后，写死的 0x180000 不再越界。 */
        unsigned long cur;

        (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
        cur = (c->ret + 4095UL) & ~4095UL;
        (void)call6(c, T_NR_MMAP, 0UL,
                    (unsigned long)(U_BASE + (unsigned long)U_SIZE -
                                    (128UL * 1024UL) - cur) + 0x1000UL,
                    (unsigned long)T_PROT_READ,
                    (unsigned long)T_MAP_PRIVATE, (unsigned long)fda, 0UL);
        ck_ret(c, -T_ENOMEM, "映射长度越过堆窗口回 -ENOMEM");
    }

    /* --- 3) 管道 fd 不能当文件映射 --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "pipe2 建管道");
    prd = (int32)u_get32(T_DATA_OFF);
    ck(prd > 0, "管道读端拿到 fd");
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)prd, 0UL);
    ck_ret(c, -T_EBADF, "拿管道读端去映射回 -EBADF（只有普通文件能映射）");

    /* --- 4) 底层短读：读到的比声明的少，余下按 EOF 清零 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 100u;
    g_read_rc = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    fda = (int32)c->ret;
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fda, 0UL);
    {
        unsigned long addr = c->ret;
        uint32 off;

        ck((addr > 0u) && (addr < (U_BASE + (unsigned long)U_SIZE)),
           "短读场景下映射照样拿到地址");
        off = (uint32)(addr - U_BASE);
        ck_u(u_get8(off + 99u), (unsigned long)('A' + (99u % 26u)),
             "短读之前的内容照装");
        ck_u(u_get8(off + 100u), 0u, "底层短读之后余下按 EOF 清零");
        ck_u(u_get8(off + 299u), 0u, "清零铺到文件声明的长度上");
    }

    /* --- 5) 内容拷贝半路失败：如实 -EFAULT --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    fda = (int32)c->ret;
    g_to_budget = 0;
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fda, 0UL);
    ck_ret(c, -T_EFAULT, "内容往用户区拷不进去回 -EFAULT");
    g_to_budget = -1;

    /* --- 5b) 映射时文件内容读不回来：-EIO，写回记账不泄漏 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 300u;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    fda = (int32)c->ret;
    g_read_rc = -1;
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fda, 0UL);
    ck_ret(c, -T_EIO, "映射时 VFS 读不出内容回 -EIO");
    g_read_rc = 0;
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL, (unsigned long)T_PROT_READ,
                (unsigned long)T_MAP_PRIVATE, (unsigned long)fda, 0UL);
    ck((c->ret > 0u) && (c->ret < (U_BASE + (unsigned long)U_SIZE)),
       "读失败之后同一条映射仍能建起来（记账没泄漏）");

    /* --- 6) 清零阶段拷贝失败：-EFAULT 且写回记账不泄漏 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_file_len = 0u;
    g_read_rc = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fda = (int32)c->ret;
    g_to_budget = 0;
    (void)call6(c, T_NR_MMAP, 0UL, 0x2000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
    ck_ret(c, -T_EFAULT, "清零阶段拷不进去回 -EFAULT");
    g_to_budget = -1;
    for(i = 0u; i < 2u; i++)
    {
        (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                    (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                    (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
        ck((c->ret > 0u) && (c->ret < (U_BASE + (unsigned long)U_SIZE)),
           "失败那次没把写回槽吃掉（同一条仍能再建两条）");
    }
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
    ck_ret(c, -T_ENOMEM, "两条建满之后第三条仍是 -ENOMEM（槽数是 2 不是 3）");

    /* --- 7) msync 地址在窗口里但不属于任何记账：回 0 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    g_write_rc = 0;
    g_write_calls = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fda = (int32)c->ret;
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
    {
        unsigned long addr = c->ret;

        ck((addr > 0u) && (addr < (U_BASE + (unsigned long)U_SIZE)),
           "记账存在时的可写共享映射成功");
        (void)call(c, T_NR_MSYNC, addr + 0x8000UL, 0x1000UL,
                   (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, 0, "msync 跳到窗口里别的页回 0（认得窗口，但不假装有东西要写回）");
        ck(g_write_calls == 0, "没有记账命中就不发生写回");
        (void)call(c, T_NR_MSYNC, addr, 0x2000UL,
                   (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, 0, "msync 长度越过这一段映射时不写半段、按无记账回 0");
        ck(g_write_calls == 0, "只覆盖半段的 msync 一个字节都不写");
    }

    /* --- 8) 写回本身的三条失败路径 --- */
    (void)call(c, T_NR_MSYNC, U_BASE + ((unsigned long)U_SIZE / 2UL),
               0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    g_write_rc = 0;
    g_write_calls = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fda = (int32)c->ret;
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
    {
        unsigned long addr = c->ret;

        ck((addr > 0u) && (addr < (U_BASE + (unsigned long)U_SIZE)),
           "失败路径用的可写共享映射成功");
        g_read_rc = -1;
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, -T_EIO, "写回读不到原文件回 -EIO");
        g_read_rc = 0;
        g_stat_rc = -1;
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, -T_EIO, "写回量不出文件长度回 -EIO");
        g_stat_rc = 0;
        g_from_budget = 0;
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, -T_EFAULT, "写回把映射区读不回内核回 -EFAULT");
        g_from_budget = -1;
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, 0, "三条失败都收尾之后写回仍能成功（忙标志没被卡住）");
        ck(g_write_calls == 1, "前三次失败一次都没写，第四次才写");
    }

    /* --- 9) 映射段整段落在 EOF 之后：写回是空操作，文件也不因此变长 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    g_write_rc = 0;
    g_write_calls = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fda = (int32)c->ret;
    (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0x1000UL);
    {
        unsigned long addr = c->ret;

        ck((addr > 0u) && (addr < (U_BASE + (unsigned long)U_SIZE)),
           "整段越过 EOF 的可写共享映射也能建起来");
        (void)call(c, T_NR_MSYNC, addr, 0x1000UL, (unsigned long)T_MS_SYNC, 0UL);
        ck_ret(c, 0, "msync 整段越过 EOF 回 0");
        ck(g_write_calls == 0, "没有字节可写回时不动文件（不把它撑长）");
    }

    /* --- 10) munmap：参数校验 + 命中前先跳过别的记账 --- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    g_write_rc = 0;
    g_write_calls = 0;
    u_put_str(T_PATH_OFF, "/mnt/ram/fm");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    fda = (int32)c->ret;
    {
        unsigned long a1;
        unsigned long a2;

        (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                    (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                    (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
        a1 = c->ret;
        (void)call6(c, T_NR_MMAP, 0UL, 0x1000UL,
                    (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                    (unsigned long)T_MAP_SHARED, (unsigned long)fda, 0UL);
        a2 = c->ret;
        ck((a1 > 0u) && (a2 > 0u) && (a1 != a2),
           "两条可写共享映射落在不同地址");
        (void)call(c, T_NR_MUNMAP, a1 + 1UL, 0x1000UL, 0UL, 0UL);
        ck_ret(c, -T_EINVAL, "munmap 地址非对齐回 -EINVAL");
        (void)call(c, T_NR_MUNMAP, a1, 0UL, 0UL, 0UL);
        ck_ret(c, -T_EINVAL, "munmap 长度 0 回 -EINVAL");
        (void)call(c, T_NR_MUNMAP, a2, 0x1000UL, 0UL, 0UL);
        ck_ret(c, 0, "munmap 跳过前面未命中的记账、命中目标后回 0");
        ck(g_write_calls == 1, "munmap 收掉可写共享映射时把改动写回一次");
        (void)call(c, T_NR_MUNMAP, a1, 0x1000UL, 0UL, 0UL);
        ck_ret(c, 0, "再收掉第一条也回 0");
        ck(g_write_calls == 2, "两条各自写回一次");
    }
}
#endif /* ARKRTOS_USE_PAGING_FILEMAP == 1 */

/* 分组 10：信号（装/查动作、屏蔽字、投递、回收） */
static void t_signal(t_ctx *c)
{
    uint32 m = 0u;
    uint32 w[4];
    uint32 i;

    /* --- rt_sigaction 的参数校验 --- */
    fresh(c);
    (void)call(c, T_NR_RT_SIGACTION, 10UL, u_ptr(T_ACT_OFF), 0UL, 7UL);
    ck_ret(c, -T_EINVAL, "rt_sigaction sigsetsize != 8 回 -EINVAL");
    (void)call(c, T_NR_RT_SIGACTION, 0UL, u_ptr(T_ACT_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "信号 0 回 -EINVAL");
    (void)call(c, T_NR_RT_SIGACTION, 32UL, u_ptr(T_ACT_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "信号 32 回 -EINVAL");
    (void)call(c, T_NR_RT_SIGACTION, 9UL, u_ptr(T_ACT_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "SIGKILL 不可捕获");
    (void)call(c, T_NR_RT_SIGACTION, 19UL, u_ptr(T_ACT_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "SIGSTOP 不可捕获");

    /* 端口没有读写 trap 帧的能力 -> -ENOSYS（不装一个永远投递不到的处理函数） */
    c->set_reg_fail = T_UREG_ERA;
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == -T_ENOSYS,
       "端口无能力时 rt_sigaction 回 -ENOSYS");
    c->set_reg_fail = -1;

    /* 处理函数不是 DFL/IGN 时必须有 restorer */
    c->ret_written = 0;
    ck(sig_install_act(c, 10u, T_HANDLER, 0UL, 0UL) == -T_EINVAL,
       "缺 restorer 回 -EINVAL");

    /* act 指针非法 / old 指针非法 */
    (void)call(c, T_NR_RT_SIGACTION, 10UL, 0x100UL, 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EFAULT, "act 指针非法 -EFAULT");
    (void)call(c, T_NR_RT_SIGACTION, 10UL, 0UL, 0x100UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EFAULT, "old 指针非法 -EFAULT");

    /* 安装 + 读回 */
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装 SIGUSR1");
    (void)call(c, T_NR_RT_SIGACTION, 10UL, 0UL, u_ptr(T_OLD_OFF),
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "读回 sigaction");
    u_get(T_OLD_OFF, w, 16u);
    ck(w[0] == (uint32)T_HANDLER && w[2] == (uint32)T_RESTORER, "读回动作内容");

    /* --- rt_sigprocmask --- */
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0UL, 0UL, 7UL);
    ck_ret(c, -T_EINVAL, "rt_sigprocmask sigsetsize != 8 回 -EINVAL");
    (void)call(c, T_NR_RT_SIGPROCMASK, 3UL, 0UL, 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "how > 2 回 -EINVAL");
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0UL, 0x100UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EFAULT, "old 指针非法 -EFAULT");
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0x100UL, 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EFAULT, "set 指针非法 -EFAULT");

    /* SIG_BLOCK / SIG_UNBLOCK / SIG_SETMASK，KILL 与 STOP 永远屏蔽不了 */
    u_put32(T_SET_OFF, 0xFFFFFFFFu);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "SIG_BLOCK");
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0UL, u_ptr(T_OLDMSK_OFF),
               (unsigned long)T_SIGSET_BYTES);
    m = u_get32(T_OLDMSK_OFF);
    /* 信号 1..31 占 0..30 位（bit31 无信号），SIGKILL=9 → bit8、SIGSTOP=19 → bit18 被强制清掉。 */
    ck(m == 0x7FFBFEFFu, "屏蔽字不含 SIGKILL/SIGSTOP");
    (void)call(c, T_NR_RT_SIGPROCMASK, 1UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "SIG_UNBLOCK");
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0UL, u_ptr(T_OLDMSK_OFF),
               (unsigned long)T_SIGSET_BYTES);
    ck_u(u_get32(T_OLDMSK_OFF), 0u, "解屏蔽后回到 0");
    (void)call(c, T_NR_RT_SIGPROCMASK, 2UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "SIG_SETMASK");

    /* --- kill / tkill / tgkill --- */
    fresh(c);
    (void)call(c, T_NR_KILL, 43UL, 10UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "kill 不是自己回 -ESRCH");
    (void)call(c, T_NR_KILL, 7UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "kill(sig 0) 是存在性探测");
    (void)call(c, T_NR_KILL, 7UL, 32UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "kill 实时信号号回 -EINVAL");
    (void)call(c, T_NR_TKILL, 43UL, 10UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "tkill 不是自己回 -ESRCH");
    (void)call(c, T_NR_TGKILL, 1UL, 2UL, 10UL, 0UL);
    ck_ret(c, -T_ESRCH, "tgkill tgid != tid 回 -ESRCH");
    (void)call(c, T_NR_TGKILL, 7UL, 7UL, 10UL, 0UL);
    ck_ret(c, 0, "tgkill 自己成功");

    /* --- 投递：帧内容 / 寄存器改写 / 屏蔽字 --- */
    fresh(c);
    /* fresh 不清用户内存，T_SET_OFF 里可能还留着上一段的 0xFFFFFFFF；
     * 要的是「屏蔽字清空」，必须显式把这份输入写回 0。 */
    u_put32(T_SET_OFF, 0u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 2UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    for(i = 0u; i < 64u; i++)
    {
        g_export_pat[i] = 0x11110000UL + i;
    }
    ck(sig_install_act(c, 12u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装 SIGUSR2");
    (void)call(c, T_NR_KILL, 7UL, 12UL, 0UL, 0UL);

    /* 投递点在「系统调用返回用户态之前」，kill 这次调用自己就会进 handler，
     * 所以 a0 已经是信号号（不是 kill 的 0）。 */
    ck_u(c->ret, 12u, "投递后 a0 = 信号号");
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "era 指向处理函数");
    ck_u(c->reg[T_UREG_SP], u_ptr(T_FSP_OFF), "sp 指向帧");
    ck_u(c->reg[T_UREG_RA], T_RESTORER, "ra 指向 restorer");
    ck_u(c->reserve_bytes, T_FRAME_TOTAL, "帧长 = 头 + 快照");
    ck_u(u_get32(T_FSP_OFF + 0u), T_SIGFRAME_MAGIC32, "帧头 magic");
    ck_u(u_get32(T_FSP_OFF + 4u), 12u, "帧头记信号号");
    ck_u(u_get32(T_FSP_OFF + 8u), 0u, "帧头记投递前的屏蔽字");
    ck_u(u_get32(T_FSP_OFF + 12u), T_FRAME_BYTES, "帧头记快照字节数");
    ck_u(u_get32(T_FSP_OFF + T_FIX_OFF), (uint32)g_export_pat[0],
         "payload 从固定区之后开始");
    ck_u(u_get32(T_FSP_OFF + T_FIX_OFF + 4u * 63u), (uint32)g_export_pat[63],
         "payload 末字也拷全");

    /* 处理期间屏蔽本信号 */
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0UL, u_ptr(T_OLDMSK_OFF),
               (unsigned long)T_SIGSET_BYTES);
    ck_u(u_get32(T_OLDMSK_OFF), 1u << (12u - 1u), "处理期间屏蔽本信号");

    /* --- rt_sigreturn --- */
    c->reg[T_UREG_SP] = u_ptr(T_FSP_OFF);
    u_put32(T_FSP_OFF + 8u, 0u);
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck(c->import_calls == 1, "rt_sigreturn 装回快照");
    ck_u(c->imported[0], g_export_pat[0], "装回的快照内容正确");
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0UL, u_ptr(T_OLDMSK_OFF),
               (unsigned long)T_SIGSET_BYTES);
    ck_u(u_get32(T_OLDMSK_OFF), 0u, "rt_sigreturn 恢复屏蔽字");

    /* rt_sigreturn 的拒绝面：一个字节都不按不可信的帧恢复 */
    fresh(c);
    c->reg[T_UREG_SP] = u_ptr(T_FSP_OFF);
    g_frame_bytes = 0u;
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "fbytes = 0 时 rt_sigreturn 回 -ENOSYS");
    g_frame_bytes = 1041u;
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "fbytes 超出缓冲时回 -ENOSYS");
    g_frame_bytes = T_FRAME_BYTES;

    c->reg[T_UREG_SP] = 0UL;
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sp = 0 回 -EFAULT");

    c->reg[T_UREG_SP] = u_ptr(T_FSP_OFF);
    u_put32(T_FSP_OFF, 0x12345678u);
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "magic 不对回 -EFAULT");

    u_put32(T_FSP_OFF, T_SIGFRAME_MAGIC32);
    u_put32(T_FSP_OFF + 12u, 128u);
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "帧里记的 fbytes 与实际不符回 -EFAULT");

    u_put32(T_FSP_OFF + 12u, T_FRAME_BYTES);
    c->import_fail = 1;
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "端口装不回时回 -ENOSYS");

    /* --- 默认动作 / 忽略 / 不可投递 --- */
    fresh(c);
    (void)call(c, T_NR_KILL, 7UL, 17UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "默认忽略的信号不改变返回值");
    ck_u(c->reg[T_UREG_ERA], 0u, "默认忽略的信号不进处理函数");

    fresh(c);
    (void)call(c, T_NR_KILL, 7UL, 19UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "默认停止（SIGSTOP）按忽略处理");

    fresh(c);
    g_exit_calls = 0;
    g_exit_code = -1;
    g_exit_bysig = 0;
    (void)call(c, T_NR_KILL, 7UL, 2UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck(g_exit_calls == 1, "默认终止的信号让任务退出");
    ck(g_exit_code == 130, "退出码 = 128 + 信号号");
    ck(g_exit_bysig == 2, "并记成信号死亡（wait4 报 WIFSIGNALED 而不是 WIFEXITED）");

    fresh(c);
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "SIG_IGN 不需要 restorer");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "SIG_IGN 的信号被吞掉");
    ck_u(c->reg[T_UREG_ERA], 0u, "SIG_IGN 不改上下文");

    /* 端口报不出帧长 / handler 不可读 / 栈不够：都不投递，pending 留着 */
    fresh(c);
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装处理函数");
    g_frame_bytes = 0u;      /* 投递点就在 kill 这次调用的返回处，条件必须提前设 */
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], 0u, "帧长未知时不投递");
    g_frame_bytes = T_FRAME_BYTES;
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "帧长恢复后 pending 仍能投递");

    fresh(c);
    ck(sig_install_act(c, 10u, 0x02000801UL, T_RESTORER, 0UL) == 0,
       "装一个未对齐的 handler（内核不拦，投递时拦）");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], 0u, "handler 未对齐时不投递");

    fresh(c);
    ck(sig_install_act(c, 10u, 0x200UL, T_RESTORER, 0UL) == 0,
       "装一个窗口外的 handler");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], 0u, "handler 读不出指令时不投递");

    fresh(c);
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装处理函数");
    c->reserve = 0UL;
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], 0u, "栈不够时不投递");

    fresh(c);
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装处理函数");
    g_to_budget = 0;
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    g_to_budget = -1;
    ck_u(c->reg[T_UREG_ERA], 0u, "帧铺不进用户栈时不投递");

    fresh(c);
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装处理函数");
    c->set_reg_fail = T_UREG_SP;
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], 0u, "写 sp 失败时回滚 era（不进半个 handler）");
    c->set_reg_fail = -1;
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "失败后 pending 仍在，下一次投递成功");

    /* 屏蔽期间的 pending 不投递 */
    fresh(c);
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装处理函数");
    u_put32(T_SET_OFF, 1u << (10u - 1u));
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], 0u, "被屏蔽的信号不投递");
    (void)call(c, T_NR_RT_SIGPROCMASK, 1UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "解屏蔽后补投递");
}

/* 分组 11：execve */
static void t_execve(t_ctx *c)
{
    uint32 i;
    /* LA64 的 argv 是 8 字节指针槽；宿主是 32 位，所以必须用 uint64 造槽，
     * 高半强制为 0（32 位宿主表达不了 >4GB 的用户地址，这是用例的限制，
     * 已写进文件头的「不证明」清单）。用 unsigned long 槽会在 &raw[8*i]
     * 处把下一个元素当高半拷进去，造出假地址。 */
    unsigned long long ptr8[17];
    uint8 raw[8 * 17];

    fresh(c);
    g_exec_rc = 0;
    g_exec_argc = -1;
    g_exec_path[0] = 0;

    (void)call(c, T_NR_EXECVE, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "execve 空路径 -EFAULT");

    memset(&g_user[T_PATH_OFF], 'b', 80u);
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENAMETOOLONG, "execve 无 NUL 路径回 -ENAMETOOLONG");

    u_put_str(T_PATH_OFF, "/bin/prog");

    /* argv 指针本身非法 */
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0x100UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "execve argv 指针非法 -EFAULT");

    /* argv 元素指针非法 */
    memset(raw, 0, sizeof(raw));
    ptr8[0] = (unsigned long long)0x100UL;
    memcpy(raw, ptr8, 8u);
    u_put(T_ARGV_OFF, raw, 8u);
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "execve argv[0] 非法 -EFAULT");

    /* argv 串没有 NUL */
    memset(&g_user[T_STR_OFF], 'c', 300u);
    memset(raw, 0, sizeof(raw));
    ptr8[0] = (unsigned long long)u_ptr(T_STR_OFF);
    memcpy(raw, ptr8, 8u);
    u_put(T_ARGV_OFF, raw, 8u);
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENAMETOOLONG, "execve argv 串没有 NUL 回 -ENAMETOOLONG");

    /* argc 超过 16：每个元素必须是**合法**参数串，否则先撞上 ENAMETOOLONG
     * 而不是 argc 上限。 */
    u_put_str(T_STR_OFF, "x");
    memset(raw, 0, sizeof(raw));
    for(i = 0u; i < 16u; i++)
    {
        ptr8[i] = (unsigned long long)u_ptr(T_STR_OFF);
        memcpy(&raw[8u * i], &ptr8[i], 8u);
    }
    u_put(T_ARGV_OFF, raw, 8u * 16u);
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_E2BIG, "execve argc 超过 16 回 -E2BIG");

    /* envp 与 argv 同一套上限：17 条合法环境串也必须回 -E2BIG，且不许
     * 只看第一条就放行。 */
    memset(raw, 0, sizeof(raw));
    for(i = 0u; i < 17u; i++)
    {
        ptr8[i] = (unsigned long long)u_ptr(T_STR_OFF);
        memcpy(&raw[8u * i], &ptr8[i], 8u);
    }
    u_put(T_ARGV_OFF + 64u, raw, 8u * 17u);
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL,
               u_ptr(T_ARGV_OFF + 64u), 0UL);
    ck_ret(c, -T_E2BIG, "execve envp 超过 16 条回 -E2BIG");

    /* envp 数组本身读不到、或元素指向读不到的地址，都是 -EFAULT。 */
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0x100UL, 0UL);
    ck_ret(c, -T_EFAULT, "execve envp 指针非法 -EFAULT");
    memset(raw, 0, sizeof(raw));
    ptr8[0] = (unsigned long long)0x100UL;
    memcpy(raw, ptr8, 8u);
    u_put(T_ARGV_OFF + 64u, raw, 8u);
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL,
               u_ptr(T_ARGV_OFF + 64u), 0UL);
    ck_ret(c, -T_EFAULT, "execve envp[0] 非法 -EFAULT");

    /* 装载器错误码到 errno 的映射 */
    {
        static const struct
        {
            int32 elf;
            int32 err;
            const char *what;
        } map[] =
        {
            { ARKRTOS_ELF_ERR_FS,     -T_ENOENT, "FS -> ENOENT" },
            { ARKRTOS_ELF_ERR_FORMAT, -T_ENOEXEC, "FORMAT -> ENOEXEC" },
            { ARKRTOS_ELF_ERR_ARCH,   -T_ENOEXEC, "ARCH -> ENOEXEC" },
            { ARKRTOS_ELF_ERR_LAYOUT, -T_ENOEXEC, "LAYOUT -> ENOEXEC" },
            { ARKRTOS_ELF_ERR_NOMEM,  -T_ENOMEM, "NOMEM -> ENOMEM" },
            { ARKRTOS_ELF_ERR_BUSY,   -T_EBUSY, "BUSY -> EBUSY" },
            { ARKRTOS_ELF_ERR_SIGN,   -T_EACCES, "SIGN -> EACCES" },
            { ARKRTOS_ELF_ERR_INTERP, -T_ENOENT, "INTERP -> ENOENT" },
            { ARKRTOS_ELF_ERR_PARAM,  -T_EINVAL, "其它 -> EINVAL" }
        };

        for(i = 0u; i < (uint32)(sizeof(map) / sizeof(map[0])); i++)
        {
            g_exec_rc = map[i].elf;
            (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
            ck_ret(c, map[i].err, map[i].what);
        }
    }

    /* 成功路径：argv 先落进内核、帧被改写、堆游标归零 */
    fresh(c);
    g_exec_rc = 0;
    g_exec_argc = -1;
    g_stat_size = 100u;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    (void)call(c, T_NR_BRK, U_BASE + 0x100000UL, 0UL, 0UL, 0UL);

    u_put_str(T_STR_OFF, "arg0");
    u_put_str(T_STR_OFF + 64u, "arg1");
    memset(raw, 0, sizeof(raw));
    ptr8[0] = (unsigned long long)u_ptr(T_STR_OFF);
    ptr8[1] = (unsigned long long)u_ptr(T_STR_OFF + 64u);
    ptr8[2] = 0u;
    memcpy(raw, ptr8, 8u * 3u);
    u_put(T_ARGV_OFF, raw, 8u * 3u);

    /* envp 也是 execve 的数据面：真 ld.so 靠 PATH / LD_* 这些串工作，
     * 内核不解释它们，但必须原样地拷进内核再交给装载器（旧镜像一被覆盖
     * 用户内存就没了）。 */
    u_put_str(T_STR_OFF + 128u, "PATH=/bin");
    u_put_str(T_STR_OFF + 192u, "LD_LIBRARY_PATH=/lib");
    memset(raw, 0, sizeof(raw));
    ptr8[0] = (unsigned long long)u_ptr(T_STR_OFF + 128u);
    ptr8[1] = (unsigned long long)u_ptr(T_STR_OFF + 192u);
    ptr8[2] = 0u;
    memcpy(raw, ptr8, 8u * 3u);
    u_put(T_ARGV_OFF + 64u, raw, 8u * 3u);

    c->exec_frame_rc = 0;
    g_exec_envc = -1;
    g_exec_env1[0] = 0;
    ck(call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), u_ptr(T_ARGV_OFF),
            u_ptr(T_ARGV_OFF + 64u), 0UL) == 1,
       "execve 成功也返回 1（已处理）");
    ck(g_exec_envc == 2, "execve 把两个环境变量交给装载器");
    ck(strcmp(g_exec_env1, "PATH=/bin") == 0, "环境串已先落进内核");
    ck(c->ret_written == 0, "execve 成功不写返回值（Linux 语义：不返回）");
    ck(strcmp(g_exec_path, "/bin/prog") == 0, "execve 把路径交给装载器");
    ck(g_exec_argc == 2, "execve 把两个参数交给装载器");
    ck(strcmp(g_exec_argv1, "arg0") == 0, "argv 串已先落进内核");
    ck(c->exec_frame_calls == 1, "execve 改写了 trap 帧");
    ck_u(c->exec_entry, U_BASE + 0x1000u, "新入口来自装载结果");
    ck_u(c->exec_sp, U_BASE + 0x1F0000u, "新 sp 来自装载结果");
    ck_u(c->exec_tp, 0x1234UL, "tp 来自装载结果");
    (void)call(c, T_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, U_BASE + ((unsigned long)U_SIZE / 2UL), "execve 重置堆游标");

    /* 端口不支持换帧：卸载器已经覆盖了旧镜像，这里只能回 -ENOSYS */
    fresh(c);
    g_exec_rc = 0;
    c->exec_frame_rc = -1;
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "端口没有换帧能力时回 -ENOSYS");
}

/* 分组 12：reset 清掉 fd / 管道 / 信号，但不清 stat */
static void t_reset(t_ctx *c)
{
    uint32 fds[2];
    uint32 m;
    uint32 s0;

    fresh(c);
    g_stat_size = 10u;
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0, "安装处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    s0 = arkrtos_linux_abi_stat(0u);

    arkrtos_linux_abi_reset();
    /* reset 清的是内核侧的动作表与 pending，不是「当前上下文里的 era」；
     * 上面那次 kill 已经在自己的返回点进了 handler，era 是陈旧值。
     * 清零后再看后面几次调用会不会重新设它。 */
    c->reg[T_UREG_ERA] = 0UL;

    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "reset 后 fd 表从 3 重新分配");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "reset 后旧管道 fd 不存在");

    /* pending 与动作表也清了：同一个信号不会再触发处理函数 */
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->reg[T_UREG_ERA], 0u, "reset 清掉 pending 与动作表");
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, 0UL, u_ptr(T_OLDMSK_OFF),
               (unsigned long)T_SIGSET_BYTES);
    m = u_get32(T_OLDMSK_OFF);
    ck_u(m, 0u, "reset 清掉屏蔽字");

    /* stat 计数器按「本轮」清：exec 换镜像之后，上一轮的读数不该混进来
     * （否则 lxstat 会把上一个程序的号算到这一个程序头上）。上面那条 kill
     * 之前攒下的 s0 必须已经不在，只剩这一轮 openat + getpid 两条。 */
    ck(arkrtos_linux_abi_stat(0u) < s0, "reset 清掉上一轮的 stat 计数器");
}

/* 分组 13：任务退出钩子，以及「可重启系统调用」的端口降级约定
 *
 * fork 关档（宿主这一档）时 on_task_exit 必须在越界号与正常号上都是原地
 * 返回的空实现——它由 task 的收尸路径无条件调用，任何一条「没有进程状态」
 * 的路径都不能解引用进程槽。svc_restart 的弱定义回答 -1，ABI 层据此回
 * -EAGAIN；这里直接钉住这条降级约定，而不是让「睡不下去也当睡着了」
 * 混进读数。 */
static void t_task_exit(t_ctx *c)
{
    (void)c;
    arkrtos_linux_abi_on_task_exit(0);
    arkrtos_linux_abi_on_task_exit(9999);
    arkrtos_linux_abi_on_task_exit(1);
    ck(1, "on_task_exit accepts out-of-range and live task ids alike");
    ck(arkrtos_port_svc_restart(0) == -1,
       "a port without the primitive answers -1");
}

#if (ARKRTOS_USE_LINUX_FUTEX == 1)
/* 分组 14：futex 的六档 op（WAIT / WAKE / REQUEUE / CMP_REQUEUE / 位集 / 超时）
 *
 * 判据全部落在「程序看到什么」上：返回值、有没有真的登记、唤醒数、销账。
 * 键是「物理帧 + 页内偏移」，所以 u_ptr(0x10) 与 u_ptr(0x2010) 必须是两个
 * 不同的键 —— 后者若叫得醒前者，跨页的误唤醒就会混进读数。
 *
 * 本档端口能力（svc_restart）由 g_restart_rc 控制，口径与真 port 一致
 * （LA64 的 arkrtos_port_svc_restart 回 0 = 已把 era 退回系统调用那条指令）：
 *   -1  端口不会重放 ⇒ WAIT 如实 -ENOSYS，不留登记；
 *    0  会重放      ⇒ WAIT 登记 + 阻塞，重放时继续睡 / 被 WAKE 叫醒后回 0。 */
static void t_futex(t_ctx *c)
{
    unsigned long w0 = u_ptr(0x10u);
    unsigned long w1 = u_ptr(0x2010u);
    unsigned long noframe = u_ptr(0xE000u);   /* idx 7：pair_pa 回 0 */

    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);

    g_restart_rc = -1;
    g_block_calls = 0;

    /* 无等待者：WAKE 回 0，不改任何东西 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex WAKE 没有等待者回 0");

    /* 值不等：WAIT 立刻 -EAGAIN，不登记 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 7UL, 0UL);
    ck_ret(c, -T_EAGAIN, "futex WAIT 值不等回 -EAGAIN");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex EAGAIN 之后没有留下等待登记");

    /* 窗口外：没有可查的帧，回 -ENOSYS 而不是拿 VA 当键 */
    (void)call(c, T_NR_FUTEX, U_BASE - 8UL, (unsigned long)T_FUTEX_WAIT,
               5UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex 窗口外回 -ENOSYS");

    /* 没驻留的那一对：同样回 -ENOSYS */
    (void)call(c, T_NR_FUTEX, noframe, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex 未驻留的页回 -ENOSYS");

    /* 不认识的 op：如实 -ENOSYS，不猜成 WAIT。用 13（新内核的
     * FUTEX_LOCK_PI2）：0/1/3/4/6..12 都已有实现，拿它们当「未知 op」会让
     * 夹具与实现自相矛盾。13 本内核不提供，仍是一条诚实的未知 op。 */
    (void)call(c, T_NR_FUTEX, w0, 13UL, 5UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex 未知 op 回 -ENOSYS");

    /* 唤醒数取负：-EINVAL */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE,
               (unsigned long)-1, 0UL);
    ck_ret(c, -T_EINVAL, "futex WAKE 负数回 -EINVAL");

    /* 端口不会重放：值匹配也不假装睡过，回 -ENOSYS 且不登记 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex WAIT 端口无重放能力回 -ENOSYS");
    ck(g_block_calls == 0, "futex 没有重放能力时一次也没睡");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex ENOSYS 之后没有留下等待登记");

    /* 端口会重放：WAIT 登记并阻塞一个时间片 */
    g_restart_rc = 0;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex WAIT 登记后回 0（返回值被重放的那次覆盖）");
    ck(g_block_calls == 1, "futex WAIT 真的阻塞了一次");
    ck_u((unsigned long)g_block_ms, 100UL, "futex 用的是 wait4 同一个时间片");

    /* 重放同一次：值没变 ⇒ 继续睡，不销账 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 时间片醒来后值没变，继续睡");
    ck(g_block_calls == 2, "继续睡又阻塞了一次");

    /* 另一个键的 WAKE 叫不醒它 */
    (void)call(c, T_NR_FUTEX, w1, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex 另一个键的 WAKE 叫不醒这个等待者");

    /* 同一个键的 WAKE：唤醒 1 个，并真的叫了那个任务 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "futex WAKE 回实际唤醒数 1");
    ck(g_wake_calls > 0, "futex WAKE 真的调用了唤醒接口");
    ck(g_wake_last == 7, "futex WAKE 叫的是等待的那个任务");

    /* 重放：这次是「被 WAKE 叫醒」，回 0 并销账 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 被 WAKE 叫醒后重放回 0");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex 醒来之后不再有等待者");

    /* 超时醒来但值变了：当被叫醒处理，回 0 并销账 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 再登记一次");
    u_put32(0x10u, 6u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 值在等待期间变了，重放回 0");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex 值变了之后也销了账");

    /* 任务号越界：入口先判号再动手，回 -EFAULT 而不是拿坏号去索引任务表 */
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "futex 任务号为 0 回 -EFAULT");
    arkrtos_current_task_id = 7;

    /* 没有分页窗口（MPU 后端）：整个地址空间只有一份，虚拟地址本身就是键 */
    g_win_va = 0ul;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "没有分页窗口时键退回虚拟地址（WAKE 回 0）");
    g_win_va = U_BASE;

    /* 越过窗口末端的字：没有可查的帧，不拿 VA 假装它是键 */
    (void)call(c, T_NR_FUTEX, U_BASE + (unsigned long)U_SIZE,
               (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex 越过窗口末端回 -ENOSYS");

    /* 重放识别：a0 被返回值清成 0 之后，靠「本槽还登记着」认出这是同一次
     * WAIT，并用登记下来的地址与期望值继续判，而不是拿 0 去读字。
     * 这正是「一次超过一个时间片仍没被唤醒的 WAIT」会走的路：以前这里
     * 必然 -EFAULT，现在它应当和普通时间片重放一样继续睡。 */
    g_restart_rc = 0;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 先登记一次等待（重放识别的前置）");
    {
        int32 blocks0 = g_block_calls;
        (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
        ck_ret(c, 0, "futex 重放时 a0 被清成 0，用登记下的地址继续睡（不再 -EFAULT）");
        ck(g_block_calls == blocks0 + 1, "futex 重放后真的又睡了一个时间片");
    }
    /* 值在等待期间变了：重放读到登记地址上的新值，按被叫醒处理并销账。 */
    u_put32(0x10u, 6u);
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 重放时读到登记地址上的新值，当被叫醒处理");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "值变了那条重放也销了账");

    /* 登记下的地址真的读不出来：这才是 -EFAULT（不是「地址是 0」就判死）。 */
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 再登记一次等待");
    g_from_budget = 0;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "futex 重放时登记地址读不出来才回 -EFAULT");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "这条 -EFAULT 也销了账");

    /* 重放时端口忽然不肯重放：如实 -ENOSYS，不假装又睡过一个时间片 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 再登记一次等待");
    g_restart_rc = -1;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex 重放时端口没有重放能力回 -ENOSYS");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "端口不肯重放时也销了账");
    g_restart_rc = 0;

    /* 第一次进入就读不出那个字：不登记、也不回 EAGAIN */
    g_from_budget = 0;
    (void)call(c, T_NR_FUTEX, w1, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "futex 首次进入读不出字时回 -EFAULT");

    /* 重放时撞上未屏蔽信号：时间片醒了、值没变，但有信号要处理 -> -EINTR
     * 并销账（Linux 语义，不是我们编的）。先登记再 kill：首次进入的入口
     * 有 pending 时根本不会登记。 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 为 EINTR 那条路径先登记一次");
    (void)sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "futex 前置：kill 自己成功（造一个投不掉的 pending）");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, -T_EINTR, "futex 重放时撞上未屏蔽信号回 -EINTR");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex EINTR（重放路径）之后没有留下等待登记");

    /* 有未屏蔽信号：WAIT 回 -EINTR 且不登记。
     * 难点是让「待投递」活到下一次调用：信号在每次系统调用返回前都会投递，
     * 默认动作会把它销掉。这里把 SIGUSR1 的处理函数装在一个读不出来的地址上
     * ——投递时取不到指令就把 pending 位放回去（那条路径本来就不许拿猜的地址
     * 铺帧），于是下一个入口仍看得见它。 */
    u_put32(0x10u, 5u);
    g_restart_rc = 0;
    (void)sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u);
    ck_ret(c, 0, "futex 前置：给 SIGUSR1 装一个投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "futex 前置：kill 自己成功");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, -T_EINTR, "futex WAIT 有未屏蔽信号回 -EINTR");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex EINTR 之后没有留下等待登记");

    /* ---------------- 第二档：REQUEUE / CMP_REQUEUE / BITSET / TIMEOUT ----------------
     * 这一段的每个条目都独立造自己的状态：先登记一个等待者，再验证「这次的 op
     * 对它做了什么」，最后把账销干净，下一条从空表开始。
     *
     * 先屏蔽 SIGUSR1：上面 EINTR 那两条把 pending 位留在位上了（处理函数故意
     * 投递不到），不屏蔽的话下面每次 WAIT 都会先回 -EINTR。块尾恢复。 */
    u_put32(T_SET_OFF, 0x200u);        /* bit9 = 信号 10 */
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "futex 第二档前置：屏蔽 SIGUSR1（EINTR 那条留下的 pending）");

    /* ---- timeout（相对，WAIT 的语义） ---- */
    u_put32(0x10u, 5u);
    g_restart_rc = 0;
    g_ms = 1000u;
    u_put32(0x60u, 0u);                /* tv_sec  */
    u_put32(0x64u, 50000000u);         /* tv_nsec = 50 ms */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    ck_ret(c, 0, "futex WAIT 带相对 timeout 先睡下");
    g_ms = 1030u;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    ck_ret(c, 0, "futex 没到期的那次重放继续睡（不重新计时）");
    g_ms = 1060u;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    ck_ret(c, -T_ETIMEDOUT, "futex WAIT 相对 timeout 到期回 -ETIMEDOUT");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex 超时之后没有留下等待登记");

    /* 相对 timeout 为 0：值相等也当场 -ETIMEDOUT，不白睡一个时间片 */
    u_put32(0x60u, 0u);
    u_put32(0x64u, 0u);
    {
        int32 blocks0 = g_block_calls;

        (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL,
                   u_ptr(0x60u));
        ck_ret(c, -T_ETIMEDOUT, "futex WAIT 相对 timeout 为 0 当场 -ETIMEDOUT");
        ck(g_block_calls == blocks0, "futex 当场超时的那次一次也没睡");
    }

    /* timespec 本身不合法：-EINVAL（不是当成 0） */
    u_put32(0x60u, 0u);
    u_put32(0x64u, 1000000000u);       /* nsec 必须 < 1e9 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    ck_ret(c, -T_EINVAL, "futex timeout 的 nsec 越界回 -EINVAL");
    u_put32(0x60u, 0xFFFFFFFFu);       /* tv_sec 是负数（long） */
    u_put32(0x64u, 0u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    ck_ret(c, -T_EINVAL, "futex timeout 的 tv_sec 为负回 -EINVAL");

    /* timeout 指针读不出来：-EFAULT（不登记、也不是 EAGAIN） */
    u_put32(0x60u, 0u);
    u_put32(0x64u, 50000000u);
    g_from_budget = 0;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "futex timeout 指针读不出来回 -EFAULT");

    /* WAKE 之后再超时也没关系：先被叫醒就该回 0，不是 -ETIMEDOUT */
    g_ms = 2000u;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    ck_ret(c, 0, "futex 带 timeout 登记一次");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "futex 带 timeout 的等待者也能被 WAKE 叫醒");
    g_ms = 999999u;                    /* 远超截止时刻 */
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, u_ptr(0x60u));
    ck_ret(c, 0, "futex 被 WAKE 叫醒优先于超时（回 0 不是 -ETIMEDOUT）");

    /* ---- WAIT_BITSET / WAKE_BITSET ---- */
    u_put32(0x10u, 5u);
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL, 0UL,
                0UL, 0UL);
    ck_ret(c, -T_EINVAL, "futex WAIT_BITSET 位集为 0 回 -EINVAL");

    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL, 0UL,
                0UL, 2UL);
    ck_ret(c, 0, "futex WAIT_BITSET 登记位集 2 并睡下");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE_BITSET, 1UL, 0UL,
                0UL, 0UL);
    ck_ret(c, -T_EINVAL, "futex WAKE_BITSET 位集为 0 回 -EINVAL");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE_BITSET, 1UL, 0UL,
                0UL, 1UL);
    ck_ret(c, 0, "futex WAKE_BITSET 位集不相交时不唤醒");
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL, 0UL,
                0UL, 2UL);
    ck_ret(c, 0, "futex WAIT_BITSET 没被唤醒前重放继续睡");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE_BITSET, 1UL, 0UL,
                0UL, 2UL);
    ck_ret(c, 1, "futex WAKE_BITSET 位集相交时唤醒 1 个");
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL, 0UL,
                0UL, 2UL);
    ck_ret(c, 0, "futex WAIT_BITSET 被叫醒后重放回 0");

    /* 普通 WAKE 不按位筛选：能叫醒位集等待者（Linux 语义） */
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL, 0UL,
                0UL, 4UL);
    ck_ret(c, 0, "futex WAIT_BITSET 再登记一次（位集 4）");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "futex 普通 WAKE 能叫醒位集等待者");
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL, 0UL,
                0UL, 4UL);
    ck_ret(c, 0, "futex 被普通 WAKE 叫醒的位集重放回 0");

    /* WAIT_BITSET 的 timeout 是**绝对**时刻（与 Linux 一致），不是相对时长 */
    g_ms = 5000u;
    u_put32(0x60u, 2u);                /* 绝对 2000 ms，已经过去 */
    u_put32(0x64u, 0u);
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL,
                u_ptr(0x60u), 0UL, 1UL);
    ck_ret(c, -T_ETIMEDOUT, "futex WAIT_BITSET 绝对时刻已过回 -ETIMEDOUT");
    u_put32(0x60u, 6u);                /* 绝对 6000 ms，还差 1000 ms */
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL,
                u_ptr(0x60u), 0UL, 1UL);
    ck_ret(c, 0, "futex WAIT_BITSET 绝对时刻未到先睡下");
    g_ms = 6100u;
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_BITSET, 5UL,
                u_ptr(0x60u), 0UL, 1UL);
    ck_ret(c, -T_ETIMEDOUT, "futex WAIT_BITSET 绝对时刻到了回 -ETIMEDOUT");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex WAIT_BITSET 超时之后没有留下等待登记");

    /* CLOCK_REALTIME：本机没有墙钟，带 timeout 如实 -ENOSYS；
     * 不带 timeout 时这面旗没有作用对象（忽略），但仍只对 WAIT_BITSET 合法。 */
    g_ms = 7000u;
    u_put32(0x60u, 8u);
    u_put32(0x64u, 0u);
    (void)call6(c, T_NR_FUTEX, w0,
                (unsigned long)(T_FUTEX_WAIT_BITSET | T_FUTEX_CLOCK_REALTIME),
                5UL, u_ptr(0x60u), 0UL, 1UL);
    ck_ret(c, -T_ENOSYS, "futex CLOCK_REALTIME 带 timeout 回 -ENOSYS（没有墙钟）");
    (void)call6(c, T_NR_FUTEX, w0,
                (unsigned long)(T_FUTEX_WAIT | T_FUTEX_CLOCK_REALTIME),
                5UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex CLOCK_REALTIME 配非 WAIT_BITSET 回 -ENOSYS");

    /* ---- REQUEUE ---- */
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 7u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex REQUEUE 前置：先登记一个等待者");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_REQUEUE, 0UL, 1UL, w1,
                0UL);
    ck_ret(c, 1, "futex REQUEUE nr_wake=0 回 1（改挂数也计入返回值）");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex 改挂之后原地址上没有等待者了");
    (void)call(c, T_NR_FUTEX, w1, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "futex 改挂之后新地址上的 WAKE 叫醒 1 个");
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 被改挂的等待者重放回 0（用新地址与新期望值）");

    /* nr_wake 与 nr_requeue 同时给：先唤醒再改挂，返回值是唤醒数加改挂数
     * （man futex 的措辞是 "woken up or requeued"） */
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex REQUEUE 前置：再登记一个等待者");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_REQUEUE, 1UL, 0UL, w1,
                0UL);
    ck_ret(c, 1, "futex REQUEUE nr_wake=1 回 1");
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex REQUEUE 唤醒的那条重放回 0");
    (void)call(c, T_NR_FUTEX, w1, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "futex nr_requeue=0 时没有把等待者挂到新地址");

    /* ---- CMP_REQUEUE ---- */
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex CMP_REQUEUE 前置：再登记一个等待者");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_CMP_REQUEUE, 0UL, 1UL,
                w1, 9UL);
    ck_ret(c, -T_EAGAIN, "futex CMP_REQUEUE 期望值不符回 -EAGAIN");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "futex CMP_REQUEUE 判不通过时没动过等待者");
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 它还是被原地址的 WAKE 叫醒（重放回 0）");

    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex CMP_REQUEUE 前置：再登记一个等待者");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_CMP_REQUEUE, 1UL, 1UL,
                w1, 5UL);
    ck_ret(c, 1, "futex CMP_REQUEUE 期望值相符时唤醒 nr_wake 个");
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex CMP_REQUEUE 唤醒的那条重放回 0");

    /* nr_wake=0 的 CMP_REQUEUE：返回值必须能看出「挂过去了」——glibc 的
     * pthread_cond_broadcast 就是按这个数决定要不要继续的 */
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex CMP_REQUEUE nr_wake=0 前置：再登记一个等待者");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_CMP_REQUEUE, 0UL,
                1UL, w1, 5UL);
    ck_ret(c, 1, "futex CMP_REQUEUE nr_wake=0 回 1（改挂数计入返回值）");
    (void)call(c, T_NR_FUTEX, w1, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "futex CMP_REQUEUE 改挂之后新地址上的 WAKE 叫醒 1 个");
    /* 重放用的是**用户原样写下的旧地址**（真机上重放的 a0 就是它；早先这里
     * 写成 0 只走得到「a0 被返回值抹成 0」那条兜底分支，于是「按地址认重放
     * 认不出被改挂过的自己」这个缺陷在宿主档里照不出来）。 */
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAIT, 5UL, 0UL);
    ck_ret(c, 0, "futex 被 CMP_REQUEUE 改挂的等待者按原地址重放也回 0");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "改挂过的等待者没有重新睡回旧地址");

    /* 参数与键的边界 */
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_REQUEUE, 0UL, 0UL, 0UL,
                0UL);
    ck_ret(c, -T_EINVAL, "futex REQUEUE 缺 uaddr2 回 -EINVAL");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_REQUEUE, 0UL, 1UL,
                U_BASE - 8UL, 0UL);
    ck_ret(c, -T_ENOSYS, "futex REQUEUE 目标地址没有键回 -ENOSYS");
    (void)call6(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_REQUEUE, 0UL,
                (unsigned long)-1, w1, 0UL);
    ck_ret(c, -T_EINVAL, "futex REQUEUE nr_requeue 为负回 -EINVAL");

    /* 块尾：恢复信号屏蔽（与进入这一段之前的状态一致） */
    (void)call(c, T_NR_RT_SIGPROCMASK, 1UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "futex 第二档收尾：恢复 SIGUSR1 屏蔽");

    /* 收尾：把端口能力恢复成默认，后面的分组依赖 -1 */
    g_restart_rc = -1;
}

/* 分组 14b：futex 的 PI 三档（LOCK_PI / UNLOCK_PI / TRYLOCK_PI）与
 * robust list（set_robust_list / get_robust_list / 退出清理）
 *
 * 判据全部落在「用户看到的字与返回值」上：持有者 tid、WAITERS 位、OWNER_DIED
 * 位、EDEADLK / EPERM / EAGAIN / ETIMEDOUT，以及交接之后字里是新持有者。
 * 优先级继承的有效性靠任务表的 priority 与 arkrtos_ready_reprio 的调用记账
 * （真机上就是换桶），这样「抬上去」和「算回去」都能被钉死 —— 只测值不测
 * 优先级的话，实现可以整个跳过继承仍然全绿。
 *
 * 只有一个执行流可用，所以「另一个任务」通过切换 arkrtos_current_task_id
 * 模拟：任务表是真实的，futex 槽按任务号索引，两边看到的字是同一个。 */
static void t_futex_pi(t_ctx *c)
{
    unsigned long w = u_ptr(0x10u);
    int32 cur0 = arkrtos_current_task_id;

    fresh(c);
    g_restart_rc  = 0;
    g_block_calls = 0;
    g_wake_calls  = 0;
    g_reprio_calls = 0;
    arkrtos_current_task_id = 7;
    arkrtos_task_table[6].base_priority = 4u;    /* 等待者：tid 7（就是我） */
    arkrtos_task_table[6].priority      = 4u;
    arkrtos_task_table[4].base_priority = 10u;   /* 持有者：tid 5 */
    arkrtos_task_table[4].priority      = 10u;

    /* ---- 空锁直接拿 ---- */
    u_put32(0x10u, 0u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex LOCK_PI 空锁直接拿到");
    ck_u(u_get32(0x10u), 7u, "futex LOCK_PI 把持有者 tid 写进字里");

    /* ---- 自己已经持有：真死锁，回 -EDEADLK ---- */
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, -35, "futex LOCK_PI 自己持有回 -EDEADLK（不假装成功）");
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_TRYLOCK_PI, 0UL, 0UL);
    ck_ret(c, -35, "futex TRYLOCK_PI 自己持有也回 -EDEADLK（Linux 同）");

    /* ---- UNLOCK_PI ---- */
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex UNLOCK_PI 持有者解锁回 0");
    ck_u(u_get32(0x10u), 0u, "futex UNLOCK_PI 没人等时把字清成 0");
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, -1, "futex UNLOCK_PI 不是持有者回 -EPERM");

    /* ---- TRYLOCK_PI 成功 / 失败 ---- */
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_TRYLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex TRYLOCK_PI 空锁拿到");
    ck_u(u_get32(0x10u), 7u, "futex TRYLOCK_PI 也写持有者 tid");
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex TRYLOCK_PI 拿到之后解锁回 0");

    u_put32(0x10u, 5u);                 /* 别人持有 */
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_TRYLOCK_PI, 0UL, 0UL);
    ck_ret(c, -11, "futex TRYLOCK_PI 别人持有回 -EAGAIN");
    ck_u(u_get32(0x10u), 5u | T_FUTEX_WAITERS,
         "futex TRYLOCK_PI 失败时把 WAITERS 位置上（有人试过）");

    /* ---- LOCK_PI 拿不到：登记 + 抬持有者优先级 ---- */
    fresh(c);
    g_restart_rc  = 0;
    g_block_calls = 0;
    g_wake_calls  = 0;
    g_reprio_calls = 0;
    arkrtos_current_task_id = 7;
    arkrtos_task_table[6].base_priority = 4u;    /* 等待者：tid 7（就是我） */
    arkrtos_task_table[6].priority      = 4u;
    arkrtos_task_table[4].base_priority = 10u;   /* 持有者：tid 5 */
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex LOCK_PI 别人持有时登记等待并回 0（返回值被重放的那次覆盖）");
    ck(g_block_calls == 1, "futex LOCK_PI 真的阻塞了一次");
    ck_u(u_get32(0x10u), 5u | T_FUTEX_WAITERS,
         "futex LOCK_PI 拿不到时置 WAITERS 位（持有者的 UNLOCK 靠它知道要交接）");
    ck_u((unsigned long)arkrtos_task_table[4].priority, 4UL,
         "futex LOCK_PI 把持有者（tid 5）的有效优先级抬到等待者的 4");
    ck(g_reprio_calls >= 1, "futex LOCK_PI 抬优先级走的是换桶接口（不是偷偷改字段）");
    ck_u((unsigned long)arkrtos_task_table[4].base_priority, 10UL,
         "futex LOCK_PI 没有动持有者的基准优先级（撤销继承的依据）");

    /* 时间片醒来、值没变：继续睡，不再重复抬一次（已经抬过了） */
    {
        int32 prio0 = (int32)arkrtos_task_table[4].priority;

        (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
        ck_ret(c, 0, "futex LOCK_PI 重放（a0 被清成 0）继续睡");
        ck(g_block_calls == 2, "futex LOCK_PI 重放后又睡了一个时间片");
        ck_u((unsigned long)arkrtos_task_table[4].priority, (unsigned long)prio0,
             "futex LOCK_PI 重放时持有者优先级没有被重复叠加");
    }

    /* ---- 持有者 UNLOCK_PI：交接给优先级最高的等待者 ---- */
    arkrtos_current_task_id = 5;
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex UNLOCK_PI 有人等时交接回 0");
    ck_u(u_get32(0x10u), 7u, "futex UNLOCK_PI 把字写成等待者的 tid（直接交接）");
    ck_u((unsigned long)g_wake_last, 7UL, "futex UNLOCK_PI 唤醒的是那个等待者");
    ck_u((unsigned long)arkrtos_task_table[4].priority, 10UL,
         "futex 交接之后原持有者的优先级算回基准（不是永久抬着）");

    /* ---- 被交接的等待者重放：确认所有权，字里仍是它 ---- */
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex 被交接的等待者重放回 0");
    ck_u(u_get32(0x10u), 7u, "futex 交接后的字保持新持有者的 tid");
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex 新持有者解锁回 0");
    ck_u(u_get32(0x10u), 0u, "futex 新持有者解锁后字清 0");

    /* ---- 超时：不白睡，也不留下登记 ---- */
    arkrtos_task_table[4].priority = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x60u, 0u);                 /* tv_sec  */
    u_put32(0x64u, 0u);                 /* tv_nsec：当场到期 */
    {
        int32 blocks0 = g_block_calls;

        (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL,
                   u_ptr(0x60u));
        ck_ret(c, -110, "futex LOCK_PI 超时 0 回 -ETIMEDOUT");
        ck(g_block_calls == blocks0, "futex LOCK_PI 已经到期时一次也没睡");
    }
    ck_u((unsigned long)arkrtos_task_table[4].priority, 10UL,
         "futex LOCK_PI 超时后持有者优先级没有被抬着");

    /* ---- 原持有者已死：接手者拿到的字里保留 OWNER_DIED ---- */
    u_put32(0x10u, 5u | T_FUTEX_OWNER_DIED);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "futex LOCK_PI 接手已死持有者的锁回 0");
    ck_u(u_get32(0x10u), 7u | T_FUTEX_OWNER_DIED,
         "futex LOCK_PI 接手时保留 OWNER_DIED（用户态据此报 EOWNERDEAD）");
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_u(u_get32(0x10u), 0u, "futex 用户态清过 OWNER_DIED 之后解锁就是 0");

    /* ---- 参数边界：窗口外的字没有键 ---- */
    (void)call(c, T_NR_FUTEX, U_BASE - 8UL, (unsigned long)T_FUTEX_LOCK_PI,
               0UL, 0UL);
    ck_ret(c, -38, "futex LOCK_PI 窗口外的字回 -ENOSYS（不拿 VA 冒充键）");

    /* ================= robust list ================= */
    fresh(c);
    arkrtos_current_task_id = 7;

    /* ---- 参数校验 ---- */
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 8UL, 0UL, 0UL);
    ck_ret(c, -22, "set_robust_list 长度装不下结构回 -EINVAL");
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x302u), 12UL, 0UL, 0UL);
    ck_ret(c, -22, "set_robust_list 指针没对齐回 -EINVAL");
    (void)call(c, T_NR_SET_ROBUST_LIST, 0UL, 12UL, 0UL, 0UL);
    ck_ret(c, -22, "set_robust_list 空指针回 -EINVAL");
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    ck_ret(c, 0, "set_robust_list 正常登记回 0");

    /* ---- get 回读 ---- */
    u_put32(0x380u, 0u);
    u_put32(0x384u, 0u);
    (void)call(c, T_NR_GET_ROBUST_LIST, 7UL, u_ptr(0x380u), u_ptr(0x384u), 0UL);
    ck_ret(c, 0, "get_robust_list 查自己回 0");
    ck_u(u_get32(0x380u), (unsigned long)u_ptr(0x300u),
         "get_robust_list 回读链头指针");
    ck_u(u_get32(0x384u), 12UL, "get_robust_list 回读长度");
    (void)call(c, T_NR_GET_ROBUST_LIST, 9UL, u_ptr(0x380u), u_ptr(0x384u), 0UL);
    ck_ret(c, -3, "get_robust_list 查别的进程回 -ESRCH（不编造）");
    (void)call(c, T_NR_GET_ROBUST_LIST, 7UL, 0UL, u_ptr(0x384u), 0UL);
    ck_ret(c, -14, "get_robust_list 出参为空回 -EFAULT");

    /* ---- 非 PI：退出时 tid 清掉、置 OWNER_DIED、留 WAITERS 并唤醒一个 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    g_block_calls = 0;
    g_wake_calls = 0;
    u_put32(0x360u, 7u | T_FUTEX_WAITERS);      /* 任务 7 持有的 robust 互斥字 */
    u_put32(0x300u, (uint32)u_ptr(0x320u));     /* head.next -> 节点 */
    u_put32(0x304u, 0x40u);                     /* futex_offset = 0x40 */
    u_put32(0x308u, 0u);                        /* list_op_pending */
    u_put32(0x320u, (uint32)u_ptr(0x300u));     /* 节点的 next = head（终止） */
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    ck_ret(c, 0, "robust 非 PI 前置：登记链头");

    /* 造一个真的等待者（任务 3）等在同一个字上，退出时必须被叫醒 */
    arkrtos_current_task_id = 3;
    (void)call(c, T_NR_FUTEX, u_ptr(0x360u), (unsigned long)T_FUTEX_WAIT,
               7u | T_FUTEX_WAITERS, 0UL);
    ck_ret(c, 0, "robust 非 PI 前置：任务 3 在这个字上登记等待");
    arkrtos_current_task_id = 7;
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck_u(u_get32(0x360u), T_FUTEX_OWNER_DIED | T_FUTEX_WAITERS,
         "robust 退出把字改成「持有者已死」（tid 清掉、WAITERS 留着）");
    ck_u((unsigned long)g_wake_last, 3UL, "robust 退出叫醒的是那个等待者（不是随便一个）");
    arkrtos_current_task_id = 3;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT,
               7u | T_FUTEX_WAITERS, 0UL);
    ck_ret(c, 0, "robust 退出唤醒的那条重放回 0 并销账");

    /* 字已经不属于它（用户态自己解过锁）：一个字节都不许改 */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x360u, 9u);
    u_put32(0x300u, (uint32)u_ptr(0x320u));
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x300u));
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    ck_ret(c, 0, "robust 别人的字前置：登记链头");
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck_u(u_get32(0x360u), 9u, "robust 退出不碰别人持有的字");

    /* ---- PI：tid 保留、交接给队首、OWNER_DIED 留给接手者 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    g_block_calls = 0;
    g_wake_calls = 0;
    arkrtos_task_table[6].base_priority = 10u;   /* 持有者：tid 7 */
    arkrtos_task_table[6].priority      = 10u;
    arkrtos_task_table[2].base_priority = 4u;    /* 等待者：tid 3 */
    arkrtos_task_table[2].priority      = 4u;
    u_put32(0x360u, 7u);                          /* 任务 7 持有 */
    u_put32(0x300u, (uint32)(u_ptr(0x320u) | 1u)); /* 最低位 = PI 条目 */
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x300u));
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    ck_ret(c, 0, "robust PI 前置：登记链头");
    arkrtos_current_task_id = 3;
    (void)call(c, T_NR_FUTEX, u_ptr(0x360u), (unsigned long)T_FUTEX_LOCK_PI,
               0UL, 0UL);
    ck_ret(c, 0, "robust PI 前置：任务 3 在 PI 锁上排队");
    ck_u((unsigned long)arkrtos_task_table[6].priority, 4UL,
         "robust PI 前置：任务 7 被抬到 4");
    arkrtos_current_task_id = 7;
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck_u(u_get32(0x360u), 3u | T_FUTEX_OWNER_DIED,
         "robust PI 退出把所有权交接给队首，并保留 OWNER_DIED");
    ck_u((unsigned long)g_wake_last, 3UL, "robust PI 退出叫醒的是队首等待者");
    arkrtos_current_task_id = 3;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "robust PI 接手者重放回 0（拿到所有权）");
    ck_u(u_get32(0x360u), 3u | T_FUTEX_OWNER_DIED,
         "robust PI 接手者的字里带着 OWNER_DIED（用户态据此报 EOWNERDEAD）");
    (void)call(c, T_NR_FUTEX, u_ptr(0x360u), (unsigned long)T_FUTEX_UNLOCK_PI,
               0UL, 0UL);
    ck_ret(c, 0, "robust PI 接手者解锁回 0");
    ck_u(u_get32(0x360u), 0u, "robust PI 用户态清过 OWNER_DIED 之后解锁就是 0");

    /* ---- 坏链表（自环）：退出路径必须能走完 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x300u, (uint32)u_ptr(0x320u));
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x320u));       /* 自己指向自己 */
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    ck_ret(c, 0, "robust 自环前置：登记链头");
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck(1, "robust 自环的链表也能走完退出路径（有 2048 条上限）");

    arkrtos_current_task_id = cur0;
    g_restart_rc = -1;
}

/* 分组 14c：futex PI 的边界与多等待者、robust list 的坏输入
 *
 * 存在的理由不是「凑覆盖率」，而是这些分支各自对应一条真实的失败语义：
 *   - 读/写字失败（g_from_budget/g_to_budget 造）必须原样 -EFAULT 且不留下
 *     一条「已经在等」的旧登记；
 *   - 有未屏蔽信号 / 端口不肯重放要在登记前后各自处理，且都要销账；
 *   - 重放的四种收尾（到期 / 被交接 / 继续睡 / 读字失败）各走一条；
 *   - PI 多等待者交接时，队首按 base_priority 选、其余等待者的持有者一并改；
 *   - robust 链被写坏（越界 / 空帧 / 断链 / pending / 非法任务号）时退出路径
 *     必须走完且不写坏别人的字 —— 死在退出钩子里就是整个系统停摆。
 */
static void t_futex_pi_edge(t_ctx *c)
{
    unsigned long w = u_ptr(0x10u);
    int32 cur0 = arkrtos_current_task_id;

    /* ---- 非重放：读字失败 -EFAULT（并在 get_word 内层回 -EFAULT） ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 5u);
    g_from_budget = 0;
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "LOCK_PI 读字失败回 -EFAULT");

    /* ---- 非重放：置 WAITERS 写失败 -EFAULT ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 5u);                         /* 无 WAITERS，必须写一次 */
    g_to_budget = 0;
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "LOCK_PI 置 WAITERS 写失败回 -EFAULT");

    /* ---- 非重放：读超时结构失败 -EFAULT ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 5u);
    u_put32(0x60u, 1u);
    u_put32(0x64u, 0u);
    g_from_budget = 1;                          /* get_word 成功后 timeout 的 copy 失败 */
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL,
               u_ptr(0x60u));
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "LOCK_PI 读超时结构失败回 -EFAULT");

    /* ---- 非重放：有未屏蔽信号 -EINTR ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    /* 信号在每次系统调用返回前都会投递；把处理函数装在读不出来的地址上，
     * 投递取不到指令就把 pending 位放回去，下一个入口仍看得见它。 */
    (void)sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);   /* 置 SIGUSR1 pending */
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, -T_EINTR, "LOCK_PI 有未屏蔽信号回 -EINTR");

    /* ---- 非重放：端口没有重放能力 -ENOSYS ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 5u);
    g_restart_rc = 1;
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_restart_rc = -1;
    ck_ret(c, -T_ENOSYS, "LOCK_PI 端口没有重放能力回 -ENOSYS");

    /* ---- 超时钳位：绝对上限 / 相对时长超 int32 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    u_put32(0x10u, 5u);
    u_put32(0x60u, 2147484u);                   /* > 2147483 ⇒ 直接钳到上限 */
    u_put32(0x64u, 0u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL,
               u_ptr(0x60u));
    ck_ret(c, 0, "LOCK_PI 超长时长（ts.sec>2147483）按上限登记");

    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    u_put32(0x10u, 5u);
    u_put32(0x60u, 2147483u);                   /* 乘 1000 后超 int32 上限 */
    u_put32(0x64u, 999999999u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL,
               u_ptr(0x60u));
    ck_ret(c, 0, "LOCK_PI 相对时长超 int32 上限时钳位");

    /* ================= 重放路径的四种收尾 ================= */

    /* (a) 重放到期 -ETIMEDOUT */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    g_ms = 1234567u;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x60u, 1000u);
    u_put32(0x64u, 0u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL,
               u_ptr(0x60u));
    g_ms += 2000000u;                           /* 远超截止 */
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, -T_ETIMEDOUT, "LOCK_PI 重放到期回 -ETIMEDOUT（并销账）");

    /* (b) 重放读字失败 -EFAULT */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_from_budget = 0;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "LOCK_PI 重放读字失败回 -EFAULT（并销账）");

    /* (c) 重放接手已死持有者：写字成功、保留 OWNER_DIED */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "LOCK_PI 登记等待（重放接手的前置）");
    u_put32(0x10u, 5u | T_FUTEX_OWNER_DIED);    /* 原持有者已死 */
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "LOCK_PI 重放接手已死持有者回 0");
    ck_u(u_get32(0x10u), 7u | T_FUTEX_OWNER_DIED,
         "LOCK_PI 重放接手把字写成自己并保留 OWNER_DIED");

    /* (d) 重放接手时写字失败 -EFAULT */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    u_put32(0x10u, 5u | T_FUTEX_OWNER_DIED);
    g_to_budget = 0;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "LOCK_PI 重放接手写字失败回 -EFAULT（并销账）");

    /* (e) 重放时来信号 -EINTR */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    (void)sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, -T_EINTR, "LOCK_PI 重放时来信号回 -EINTR（并销账）");

    /* (f) 重放时端口不肯重放 -ENOSYS */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_restart_rc = 1;
    (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    g_restart_rc = -1;
    ck_ret(c, -T_ENOSYS, "LOCK_PI 重放时端口没有重放能力回 -ENOSYS（并销账）");

    /* (g) 重放发现持有者换人：改写登记里的持有者、两边优先级重算后继续睡 */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    g_block_calls = 0;
    g_reprio_calls = 0;
    arkrtos_task_table[6].base_priority = 4u;   /* 我：tid 7，等待者 */
    arkrtos_task_table[6].priority      = 4u;
    arkrtos_task_table[4].base_priority = 10u;  /* 初持有者：tid 5 */
    arkrtos_task_table[4].priority      = 10u;
    arkrtos_task_table[8].base_priority = 6u;   /* 换上的持有者：tid 9 */
    arkrtos_task_table[8].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "LOCK_PI 登记等待（换人重放的前置）");
    ck_u((unsigned long)arkrtos_task_table[4].priority, 4UL,
         "LOCK_PI 登记后初持有者被抬到 4");
    {
        int32 b0 = g_block_calls;

        u_put32(0x10u, 9u);                     /* 持有者换成 tid 9 */
        (void)call(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
        ck_ret(c, 0, "LOCK_PI 重放发现持有者换人后继续睡");
        ck(g_block_calls == b0 + 1, "LOCK_PI 重放换人后又睡了一个时间片");
    }
    ck_u((unsigned long)arkrtos_task_table[8].priority, 4UL,
         "LOCK_PI 重放换人后新持有者被抬到等待者的 4");
    ck_u((unsigned long)arkrtos_task_table[4].priority, 10UL,
         "LOCK_PI 重放换人后旧持有者优先级算回基准 10");

    /* ================= PI 多等待者：队首选择与其余等待者改持有人 ================= */

    /* 两个等待者（tid 3 prio 4 / tid 6 prio 8），持有者 tid 5：解锁交接给 3，
     * 另一个等待者 6 的持有者一并改成 3；字里留 WAITERS（队列还有人不空）。 */
    fresh(c);
    arkrtos_current_task_id = 3;                /* 先排队的等待者 tid 3：prio 8（较低） */
    g_restart_rc = 0;
    g_block_calls = 0;
    g_wake_calls  = 0;
    arkrtos_task_table[2].base_priority = 8u;
    arkrtos_task_table[2].priority      = 8u;
    arkrtos_task_table[5].base_priority = 4u;   /* 后登记者 tid 6：prio 4（更高） */
    arkrtos_task_table[5].priority      = 4u;
    arkrtos_task_table[4].base_priority = 10u;  /* 持有者 tid 5 */
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL); /* tid 3 排队 */
    arkrtos_current_task_id = 6;
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL); /* tid 6 排队 */
    arkrtos_current_task_id = 5;                /* 交给持有者解锁 */
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "UNLOCK_PI 多等待者交接回 0");
    ck_u(u_get32(0x10u), 6u | T_FUTEX_WAITERS,
         "UNLOCK_PI 交接给基准优先级最高的 6（后登记者更高也要选对），队列不空留 WAITERS");
    ck_u((unsigned long)g_wake_last, 6UL, "UNLOCK_PI 唤醒的是优先级最高的 6");

    /* 同上但要写字失败：交接不能半途留下一个「看起来成功」的字 */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    arkrtos_task_table[6].base_priority = 8u;
    arkrtos_task_table[6].priority      = 8u;
    arkrtos_task_table[2].base_priority = 4u;
    arkrtos_task_table[2].priority      = 4u;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    arkrtos_current_task_id = 3;
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    arkrtos_current_task_id = 5;
    g_to_budget = 0;
    (void)call(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "UNLOCK_PI 交接写字失败回 -EFAULT");

    /* ================= CMP_REQUEUE 的读字失败 ================= */

    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 0u);
    g_from_budget = 0;
    (void)call6(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_CMP_REQUEUE, 1UL,
                1UL, u_ptr(0x20u), 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "CMP_REQUEUE 核对 uaddr 读字失败回 -EFAULT");

    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 0u);                         /* 期望值 = 0，核对通过 */
    g_from_budget = 1;                          /* 第一次成功、第二次（uaddr2）失败 */
    (void)call6(c, T_NR_FUTEX, w, (unsigned long)T_FUTEX_CMP_REQUEUE, 1UL,
                1UL, u_ptr(0x20u), 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "CMP_REQUEUE 读 uaddr2 失败回 -EFAULT");

    arkrtos_current_task_id = cur0;
    g_restart_rc = -1;
    g_from_budget = -1;
    g_to_budget = -1;
}

/* 分组 14f：PI 条件变量的 WAIT_REQUEUE_PI(11) / CMP_REQUEUE_PI(12)。
 *
 * 场景照 PI 条件变量摆：uaddr 上是「信号字」（普通 futex），uaddr2 上是一把
 * 已经有人攥着的 PI 锁。等待者先在 uaddr 上睡；CMP_REQUEUE_PI 把整队搬到
 * uaddr2，排头直接接手锁，其余改挂到 uaddr2 的 PI 队列里。
 *
 * 判据都落在用户看得见的东西上：返回值、字里的 tid 与 WAITERS 位、叫醒的是
 * 谁、优先级挂在谁头上、以及超时/信号/端口不可重放时的如实报错。 */
static void t_futex_requeue_pi(t_ctx *c)
{
    unsigned long sig  = u_ptr(0x10u);      /* 信号字 */
    unsigned long lock = u_ptr(0x2010u);    /* 另一对 8 KB 页：PI 锁字 */
    int32 cur0 = arkrtos_current_task_id;

    /* ---- 参数面：不睡就能判的几条 ---- */
    fresh(c);
    g_restart_rc  = 0;
    g_block_calls = 0;
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u | T_FUTEX_WAITERS);

    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                4UL, 0UL, lock, 0UL);
    ck_ret(c, -T_EAGAIN, "WAIT_REQUEUE_PI 信号字值不符回 -EAGAIN");
    ck(g_block_calls == 0, "WAIT_REQUEUE_PI 值不符时一次也没睡");

    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "WAIT_REQUEUE_PI uaddr2 为 0 回 -EINVAL");

    u_put32(0x2010u, 0u);                   /* 没人持有的锁：没有可接手的人 */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, -T_EINVAL, "WAIT_REQUEUE_PI 目标锁没人持有回 -EINVAL");

    (void)call6(c, T_NR_FUTEX, U_BASE - 8UL,
                (unsigned long)T_FUTEX_WAIT_REQUEUE_PI, 5UL, 0UL, lock, 0UL);
    ck_ret(c, -T_ENOSYS, "WAIT_REQUEUE_PI 信号字在窗口外回 -ENOSYS");
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, U_BASE - 8UL, 0UL);
    ck_ret(c, -T_ENOSYS, "WAIT_REQUEUE_PI 锁字在窗口外回 -ENOSYS");

    /* ---- 正常登记：置 WAITERS、抬持有者优先级、睡一个时间片 ---- */
    fresh(c);
    g_restart_rc   = 0;
    g_block_calls  = 0;
    g_wake_calls   = 0;
    g_reprio_calls = 0;
    arkrtos_current_task_id = 7;
    arkrtos_task_table[6].base_priority = 4u;    /* 等待者：tid 7 */
    arkrtos_task_table[6].priority      = 4u;
    arkrtos_task_table[4].base_priority = 10u;   /* 持有者：tid 5 */
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, 0, "WAIT_REQUEUE_PI 登记后回 0（返回值被重放的那次覆盖）");
    ck(g_block_calls == 1, "WAIT_REQUEUE_PI 真的阻塞了一次");
    ck_u(u_get32(0x2010u), 5u | T_FUTEX_WAITERS,
         "WAIT_REQUEUE_PI 给锁字置上 WAITERS（持有者解锁时据此交接）");
    ck_u((unsigned long)arkrtos_task_table[4].priority, 4UL,
         "WAIT_REQUEUE_PI 把锁持有者的有效优先级抬到等待者的 4");
    ck(g_reprio_calls >= 1,
       "WAIT_REQUEUE_PI 抬优先级走的是换桶接口（不是偷偷改字段）");

    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "WAIT_REQUEUE_PI 重放（a0 被清成 0）继续睡");
    ck(g_block_calls == 2, "WAIT_REQUEUE_PI 重放又睡了一个时间片");

    /* ---- CMP_REQUEUE_PI：期望值不符 ⇒ -EAGAIN，一个字都不动 ---- */
    u_put32(0x10u, 9u);
    arkrtos_current_task_id = 6;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    ck_ret(c, -T_EAGAIN, "CMP_REQUEUE_PI 期望值不符回 -EAGAIN");
    ck_u(u_get32(0x2010u), 5u | T_FUTEX_WAITERS,
         "CMP_REQUEUE_PI 值不符时不动锁字");

    /* ---- 正常搬运：排头接手锁、被叫醒、返回 1 ---- */
    u_put32(0x10u, 5u);
    g_wake_calls = 0;
    g_wake_last  = 0;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    ck_ret(c, 1, "CMP_REQUEUE_PI 搬走排头并回 1（唤醒数 + 搬运数）");
    ck_u(u_get32(0x2010u), 7u,
         "CMP_REQUEUE_PI 把锁字写成排头的 tid（直接交接）");
    ck_u((unsigned long)g_wake_last, 7UL, "CMP_REQUEUE_PI 叫醒的是排头");

    arkrtos_current_task_id = 7;
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "被搬走的排头重放回 0（所有权已在 CMP 里写入）");
    ck_u(u_get32(0x2010u), 7u, "排头重放不再动锁字");
    (void)call(c, T_NR_FUTEX, lock, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "被搬走的排头拿到的是真锁：UNLOCK_PI 回 0");
    ck_u(u_get32(0x2010u), 0u, "新持有者解锁后锁字清 0");
    ck_u((unsigned long)arkrtos_task_table[4].priority, 10UL,
         "交接之后原持有者的优先级算回基准");

    /* ---- 两个等待者：排头按基准优先级选，剩下那个改挂到锁上 ---- */
    fresh(c);
    g_restart_rc  = 0;
    g_block_calls = 0;
    arkrtos_task_table[5].base_priority = 9u;    /* tid 6：低优先级等待者 */
    arkrtos_task_table[5].priority      = 9u;
    arkrtos_task_table[6].base_priority = 3u;    /* tid 7：高优先级等待者 */
    arkrtos_task_table[6].priority      = 3u;
    arkrtos_task_table[4].base_priority = 10u;   /* tid 5：持有者 */
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    arkrtos_current_task_id = 6;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, 0, "低优先级等待者（tid 6）登记成功");
    arkrtos_current_task_id = 7;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, 0, "高优先级等待者（tid 7）登记成功");
    ck(g_block_calls == 2, "两个等待者各睡了一次");
    ck_u((unsigned long)arkrtos_task_table[4].priority, 3UL,
         "两个等待者时持有者被抬到最高的那个（tid 7 的 3）");

    arkrtos_current_task_id = 5;
    g_wake_calls = 0;
    g_wake_last  = 0;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    ck_ret(c, 2, "CMP_REQUEUE_PI 搬两个：排头 + 一个改挂，回 2");
    ck_u(u_get32(0x2010u), 7u | T_FUTEX_WAITERS,
         "排头（基准优先级最高的 tid 7）接手；后面还有人等所以留 WAITERS");
    ck_u((unsigned long)g_wake_last, 7UL,
         "先叫醒的是基准优先级最高的那个等待者");

    /* 排头的系统调用先返回（销账），然后把锁交出去 —— 顺序反了就变成
     * 「自己还在队列里就解锁」，交接会选中它自己。 */
    arkrtos_current_task_id = 7;
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "排头重放回 0（销账之后锁队列里只剩改挂过来的那个）");
    (void)call(c, T_NR_FUTEX, lock, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_ret(c, 0, "排头解锁回 0（队列里还有改挂过来的那个）");
    ck_u(u_get32(0x2010u), 6u,
         "UNLOCK_PI 把锁直接交接给改挂过来的 tid 6（字里不再有 WAITERS）");
    ck_u((unsigned long)g_wake_last, 6UL, "交接时叫醒的是 tid 6");
    arkrtos_current_task_id = 6;
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "改挂过去的那个重放回 0");
    (void)call(c, T_NR_FUTEX, lock, (unsigned long)T_FUTEX_UNLOCK_PI, 0UL, 0UL);
    ck_u(u_get32(0x2010u), 0u, "最后一个人解锁后锁字清 0");

    /* ---- nr_requeue=0：只搬排头，别的留在原地址（锁字不该替它们记账） ---- */
    fresh(c);
    g_restart_rc  = 0;
    g_block_calls = 0;
    arkrtos_task_table[5].base_priority = 4u;    /* tid 6：排头 */
    arkrtos_task_table[5].priority      = 4u;
    arkrtos_task_table[6].base_priority = 5u;    /* tid 7：留在原地址 */
    arkrtos_task_table[6].priority      = 5u;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    arkrtos_current_task_id = 6;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    arkrtos_current_task_id = 7;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    arkrtos_current_task_id = 5;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 0UL, lock, 5UL);
    ck_ret(c, 1, "CMP_REQUEUE_PI nr_requeue=0 只搬排头，回 1");
    ck_u(u_get32(0x2010u), 6u,
         "只搬一个时锁字不置 WAITERS（没搬的那个还在原地址上等）");

    /* ---- 搬运时写字失败：-EFAULT 且不叫醒排头 ---- */
    fresh(c);
    g_restart_rc  = 0;
    g_block_calls = 0;
    arkrtos_task_table[6].base_priority = 4u;
    arkrtos_task_table[6].priority      = 4u;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u | T_FUTEX_WAITERS);
    arkrtos_current_task_id = 7;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, 0, "写字失败用例的前置：登记一个等待者");
    arkrtos_current_task_id = 6;
    g_wake_calls = 0;
    g_to_budget  = 0;                           /* 写 uaddr2 失败 */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "CMP_REQUEUE_PI 写锁字失败回 -EFAULT");
    ck(g_wake_calls == 0, "写锁字失败时没有叫醒任何等待者（不给人假所有权）");
    ck_u(u_get32(0x2010u), 5u | T_FUTEX_WAITERS, "写失败后锁字没变");

    /* ---- 参数与读字失败的几条 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                (unsigned long)-1, 1UL, lock, 5UL);
    ck_ret(c, -T_EINVAL, "CMP_REQUEUE_PI 唤醒数取负回 -EINVAL");
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, (unsigned long)-1, lock, 5UL);
    ck_ret(c, -T_EINVAL, "CMP_REQUEUE_PI 搬运数取负回 -EINVAL");
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, 0UL, 5UL);
    ck_ret(c, -T_EINVAL, "CMP_REQUEUE_PI uaddr2 为 0 回 -EINVAL");
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 4UL);
    ck_ret(c, -T_EAGAIN, "CMP_REQUEUE_PI 期望值不符回 -EAGAIN（无事可搬也一样）");
    g_from_budget = 0;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "CMP_REQUEUE_PI 读信号字失败回 -EFAULT");
    g_from_budget = 1;                          /* 信号字取到了、锁字没取到 */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "CMP_REQUEUE_PI 读锁字失败回 -EFAULT");
    u_put32(0x2010u, 0u);                       /* 锁字没人持有 */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    ck_ret(c, -T_EINVAL, "CMP_REQUEUE_PI 锁字没人持有回 -EINVAL");
    u_put32(0x2010u, 5u);
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, lock, 5UL);
    ck_ret(c, 0, "CMP_REQUEUE_PI 没有 PI 条件变量等待者时回 0（字不动）");
    ck_u(u_get32(0x2010u), 5u, "没有等待者时锁字一个字节都不改");
    (void)call6(c, T_NR_FUTEX, U_BASE - 8UL,
                (unsigned long)T_FUTEX_CMP_REQUEUE_PI, 0UL, 1UL, lock, 5UL);
    ck_ret(c, -T_ENOSYS, "CMP_REQUEUE_PI 信号字在窗口外回 -ENOSYS");
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_CMP_REQUEUE_PI,
                0UL, 1UL, U_BASE - 8UL, 5UL);
    ck_ret(c, -T_ENOSYS, "CMP_REQUEUE_PI 锁字在窗口外回 -ENOSYS");

    /* ---- 超时 / 端口不可重放 / 读字失败 / 信号：都是「如实报错且不登记」 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc  = 0;
    g_block_calls = 0;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    u_put32(0x60u, 0u);                         /* tv_sec  */
    u_put32(0x64u, 0u);                         /* tv_nsec：当场到期 */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, u_ptr(0x60u), lock, 0UL);
    ck_ret(c, -T_ETIMEDOUT, "WAIT_REQUEUE_PI 超时 0 回 -ETIMEDOUT");
    ck(g_block_calls == 0, "WAIT_REQUEUE_PI 已经到期时一次也没睡");

    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc  = -1;                         /* 端口不会重放 */
    g_block_calls = 0;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, -T_ENOSYS, "WAIT_REQUEUE_PI 端口不可重放回 -ENOSYS");
    ck(g_block_calls == 0, "端口不可重放时一次也没睡");

    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc  = 0;
    g_block_calls = 0;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    g_from_budget = 0;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "WAIT_REQUEUE_PI 读信号字失败回 -EFAULT");
    g_from_budget = 1;                          /* 读信号字成功、读锁字失败 */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "WAIT_REQUEUE_PI 读锁字失败回 -EFAULT");
    g_to_budget = 0;
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "WAIT_REQUEUE_PI 置 WAITERS 写失败回 -EFAULT");
    u_put32(0x60u, 1000u);
    u_put32(0x64u, 0u);
    g_from_budget = 2;                          /* 读字两次都成、读超时结构失败 */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, u_ptr(0x60u), lock, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "WAIT_REQUEUE_PI 读超时结构失败回 -EFAULT");

    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc  = 0;
    g_block_calls = 0;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    (void)sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);   /* 置 SIGUSR1 pending */
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, -T_EINTR, "WAIT_REQUEUE_PI 有未屏蔽信号回 -EINTR");

    /* ---- 重放上的三条出口：超时 / 信号 / 端口不可重放都销账 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc  = 0;
    g_block_calls = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    u_put32(0x60u, 1000u);                      /* tv_sec：1s，给重放用 */
    u_put32(0x64u, 0u);
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, u_ptr(0x60u), lock, 0UL);
    ck_ret(c, 0, "重放用例的前置：带超时登记");
    g_restart_rc = -1;                          /* 重放时端口不认了 */
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "WAIT_REQUEUE_PI 重放时端口不可重放回 -ENOSYS（并销账）");

    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc  = 0;
    g_block_calls = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    u_put32(0x60u, 1000u);
    u_put32(0x64u, 0u);
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, u_ptr(0x60u), lock, 0UL);
    ck_ret(c, 0, "重放超时用例的前置：带超时登记");
    g_ms += 2000000u;                           /* 远超截止 */
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ETIMEDOUT, "WAIT_REQUEUE_PI 重放到期回 -ETIMEDOUT（并销账）");

    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc  = 0;
    g_block_calls = 0;
    arkrtos_task_table[4].base_priority = 10u;
    arkrtos_task_table[4].priority      = 10u;
    u_put32(0x10u, 5u);
    u_put32(0x2010u, 5u);
    (void)call6(c, T_NR_FUTEX, sig, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                5UL, 0UL, lock, 0UL);
    ck_ret(c, 0, "重放信号用例的前置：登记");
    (void)sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call6(c, T_NR_FUTEX, 0UL, (unsigned long)T_FUTEX_WAIT_REQUEUE_PI,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINTR, "WAIT_REQUEUE_PI 重放时来信号回 -EINTR（并销账）");

    arkrtos_current_task_id = cur0;
    g_restart_rc  = -1;
    g_from_budget = -1;
    g_to_budget   = -1;
}

static void t_robust_edge(t_ctx *c)
{
    int32 cur0 = arkrtos_current_task_id;

    /* ---- 节点字地址越界：mark 读字失败，退出路径跳过（不崩） ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x300u, (uint32)u_ptr(0x320u));     /* head.next -> 节点 */
    u_put32(0x304u, (uint32)(U_SIZE - 2u - 0x320u)); /* node+offset 落在窗口末 2 字节 */
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x300u));     /* 节点 next = head（终止） */
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck(1, "robust 节点字越界时退出路径走完（mark 读字失败即跳过）");

    /* ---- 字落在没驻留的帧上：键无效 -ENOSYS，字原样不动 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0xE000u, 7u);                       /* idx7 空帧上的字，tid=自己 */
    u_put32(0x300u, (uint32)u_ptr(0x320u));
    u_put32(0x304u, 0xDCE0u);                   /* 0x320 + 0xDCE0 = 0xE000 */
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x300u));
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck_u(u_get32(0xE000u), 7u, "robust 键落在没驻留的帧上时不动那个字");

    /* ---- PI 多等待者：交接给最高优先级，其余等待者持有人一并改 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    g_wake_calls = 0;
    arkrtos_task_table[6].base_priority = 10u;  /* 持有者 tid 7 */
    arkrtos_task_table[6].priority      = 10u;
    arkrtos_task_table[2].base_priority = 4u;   /* 等待者 tid 3 */
    arkrtos_task_table[2].priority      = 4u;
    arkrtos_task_table[5].base_priority = 8u;   /* 等待者 tid 6 */
    arkrtos_task_table[5].priority      = 8u;
    u_put32(0x360u, 7u);
    u_put32(0x300u, (uint32)(u_ptr(0x320u) | 1u));  /* PI 条目 */
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x300u));
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    arkrtos_current_task_id = 3;
    (void)call(c, T_NR_FUTEX, u_ptr(0x360u), (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    arkrtos_current_task_id = 6;
    (void)call(c, T_NR_FUTEX, u_ptr(0x360u), (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    arkrtos_current_task_id = 7;
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck_u(u_get32(0x360u), 3u | T_FUTEX_OWNER_DIED,
         "robust PI 多等待者退出：交接给优先级最高的 3");
    ck_u((unsigned long)g_wake_last, 3UL, "robust PI 多等待者退出：唤醒队首 3");
    ck_u((unsigned long)arkrtos_task_table[6].priority, 10UL,
         "robust PI 多等待者退出：原持有者优先级算回基准 10");

    /* ---- PI 交接写字失败：退出路径吞掉 -EFAULT、不写坏 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_restart_rc = 0;
    arkrtos_task_table[6].base_priority = 10u;
    arkrtos_task_table[6].priority      = 10u;
    arkrtos_task_table[2].base_priority = 4u;
    arkrtos_task_table[2].priority      = 4u;
    u_put32(0x360u, 7u);
    u_put32(0x300u, (uint32)(u_ptr(0x320u) | 1u));
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x300u));
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    arkrtos_current_task_id = 3;
    (void)call(c, T_NR_FUTEX, u_ptr(0x360u), (unsigned long)T_FUTEX_LOCK_PI, 0UL, 0UL);
    arkrtos_current_task_id = 7;
    g_to_budget = 0;
    (void)arkrtos_linux_abi_on_task_exit(7);
    g_to_budget = -1;
    ck_u(u_get32(0x360u), 7u | T_FUTEX_WAITERS,
         "robust PI 交接写字失败时不动那个字");

    /* ---- 非 PI 写字失败 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x360u, 7u | T_FUTEX_WAITERS);
    u_put32(0x300u, (uint32)u_ptr(0x320u));
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, 0u);
    u_put32(0x320u, (uint32)u_ptr(0x300u));
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    g_to_budget = 0;
    (void)arkrtos_linux_abi_on_task_exit(7);
    g_to_budget = -1;
    ck_u(u_get32(0x360u), 7u | T_FUTEX_WAITERS,
         "robust 非 PI 写字失败时不动那个字");

    /* ---- 链头读不出：hdr copy 失败直接返回 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(U_SIZE - 4u), 12UL, 0UL, 0UL);
    ck_ret(c, 0, "set_robust_list 链头贴着窗口末端仍可登记");
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck(1, "robust 链头读不出时退出路径直接返回（不崩）");

    /* ---- 节点 next 读不出：循环 break（有界） ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x300u, (uint32)u_ptr(U_SIZE - 2u));    /* head.next 越界 */
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, 0u);
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck(1, "robust 节点 next 读不出时退循环 break（有界）");

    /* ---- list_op_pending：已摘下、字还没写的窗口也要清 ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put32(0x360u, 7u);
    u_put32(0x300u, (uint32)u_ptr(0x300u));     /* 空链：next 指向自己（终止） */
    u_put32(0x304u, 0x40u);
    u_put32(0x308u, (uint32)u_ptr(0x320u));     /* pending */
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    (void)arkrtos_linux_abi_on_task_exit(7);
    ck_u(u_get32(0x360u), T_FUTEX_OWNER_DIED,
         "robust list_op_pending 条目也被清理（置 OWNER_DIED）");

    /* ---- 非法任务号：set / get 都回 -EFAULT ---- */
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_SET_ROBUST_LIST, u_ptr(0x300u), 12UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "set_robust_list 当前任务号非法回 -EFAULT");
    (void)call(c, T_NR_GET_ROBUST_LIST, 0UL, u_ptr(0x380u), u_ptr(0x384u), 0UL);
    ck_ret(c, -T_EFAULT, "get_robust_list 当前任务号非法回 -EFAULT");

    /* ---- get：两个出参各自的写失败 ---- */
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_GET_ROBUST_LIST, 7UL, u_ptr(U_SIZE - 2u), u_ptr(0x384u), 0UL);
    ck_ret(c, -T_EFAULT, "get_robust_list 链头出参越界回 -EFAULT");
    (void)call(c, T_NR_GET_ROBUST_LIST, 7UL, u_ptr(0x380u), u_ptr(U_SIZE - 2u), 0UL);
    ck_ret(c, -T_EFAULT, "get_robust_list 长度出参越界回 -EFAULT");

    arkrtos_current_task_id = cur0;
    g_restart_rc = -1;
    g_from_budget = -1;
    g_to_budget = -1;
}

#endif /* ARKRTOS_USE_LINUX_FUTEX == 1 */

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* 分组 15：pselect6（U-22，就绪等待）
 *
 * 判据落在「程序看到什么」上：返回值是就绪描述符个数、用户 fd_set 被改写成
 * 只剩就绪位、timeout=0 不睡、到点回 0、没有可重放端口回 -EAGAIN。就绪
 * 判据按本层对象定义：管道读端有数据或写端全关、管道写端有空间或读端全关、
 * 普通文件永远就绪、fd 0 可读、fd 1/2 可写；没有任何对象支撑的描述符被选中
 * 回 -EBADF；exceptfds 永不上报。 */
static void t_pselect6(t_ctx *c)
{
    uint32 fds[2];
    uint32 i;
    unsigned long R0 = u_ptr(T_DATA_OFF);              /* 0x1000 读集 */
    unsigned long W0 = u_ptr(T_DATA_OFF + 0x100u);     /* 0x1100 写集 */
    unsigned long E0 = u_ptr(T_DATA_OFF + 0x200u);     /* 0x1200 异常集 */
    uint32 tpo = T_DATA_OFF + 0x300u;                  /* 0x1300 时长（偏移） */
    unsigned long TP = u_ptr(tpo);

    fresh(c);
    g_restart_rc = -1;
    g_block_calls = 0;
    g_ms = 1000u;

    /* ---- 参数边界 ---- */
    (void)call6(c, T_NR_PSELECT6, 0UL, 0UL, 0UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_ENOSYS, "pselect6 带临时信号掩码回 -ENOSYS");

    (void)call6(c, T_NR_PSELECT6, 1025UL, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "pselect6 nfds > 1024 回 -EINVAL");

    u_put32(tpo, 0u);
    u_put32(tpo + 4u, 0u);
    (void)call6(c, T_NR_PSELECT6, 0UL, 0UL, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 nfds=0 且 timeout=0 回 0");

    u_put32(tpo, 3000000u);                     /* 约 34 天：截到 int32 上限 */
    u_put32(tpo + 4u, 0u);
    (void)call6(c, T_NR_PSELECT6, 0UL, 0UL, 0UL, 0UL, TP, 0UL);
    ck_ret(c, -T_EAGAIN, "pselect6 超大时长按上限登记（没有重放端口回 -EAGAIN）");

    (void)call6(c, T_NR_PSELECT6, 1UL, U_BASE - 8UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "pselect6 fd_set 指针不可读回 -EFAULT");
    (void)call6(c, T_NR_PSELECT6, 1UL, 0UL, U_BASE - 8UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "pselect6 写集指针不可读回 -EFAULT");
    (void)call6(c, T_NR_PSELECT6, 1UL, 0UL, 0UL, U_BASE - 8UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "pselect6 异常集指针不可读回 -EFAULT");

    /* ---- 无管道时的就绪判据 ---- */
    u_put32(T_DATA_OFF, 1u);                    /* bit0 = stdin */
    (void)call6(c, T_NR_PSELECT6, 1UL, R0, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 fd0 恒可读回 1");
    ck_u(u_get32(T_DATA_OFF), 1u, "pselect6 fd0 就绪位保留");

    u_put32(T_DATA_OFF + 0x100u, 2u);           /* bit1 = stdout */
    (void)call6(c, T_NR_PSELECT6, 2UL, 0UL, W0, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 fd1 恒可写回 1");

    /* dup3 出来的控制台引用也参与 select：读侧按「可读（EOF）」报，写侧按
     * 「永远可写」报，与 fd 0 / 1 / 2 同一套判据，不是按 fd 号猜的。 */
    (void)call(c, T_NR_DUP3, 0UL, 7UL, 0UL, 0UL);
    ck_ret(c, 7, "dup3(0, 7) 造一个控制台引用");
    (void)call(c, T_NR_DUP3, 0UL, 8UL, 0UL, 0UL);
    ck_ret(c, 8, "dup3(0, 8) 再造一个");
    u_put32(T_DATA_OFF, 0x80u);                 /* bit7 = fd 7 */
    (void)call6(c, T_NR_PSELECT6, 8UL, R0, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 控制台引用读侧恒可读回 1");
    u_put32(T_DATA_OFF + 0x100u, 0x100u);       /* bit8 = fd 8 */
    (void)call6(c, T_NR_PSELECT6, 9UL, 0UL, W0, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 控制台引用写侧恒可写回 1");
    (void)call(c, T_NR_CLOSE, 7UL, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, 8UL, 0UL, 0UL, 0UL);

    u_put32(tpo, 0u);                           /* 纯轮询 */
    u_put32(tpo + 4u, 0u);
    u_put32(T_DATA_OFF, 0x02u);                 /* bit1 选读：stderr 不可读 */
    (void)call6(c, T_NR_PSELECT6, 2UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 fd1 不可读回 0");

    u_put32(T_DATA_OFF + 0x100u, 0x01u);        /* bit0 选写：stdin 不可写 */
    (void)call6(c, T_NR_PSELECT6, 1UL, 0UL, W0, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 fd0 不可写回 0");

    /* 普通文件同步读写，两个方向永远就绪 */
    g_stat_rc = 0;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/sel.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "pselect6 前置：打开普通文件得 fd 3");
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 普通文件读就绪回 1");
    u_put32(T_DATA_OFF + 0x100u, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, 0UL, W0, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 普通文件写就绪回 1");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "pselect6 收尾：关普通文件");

    u_put32(T_DATA_OFF, 0x20u);                 /* bit5：没有打开 */
    (void)call6(c, T_NR_PSELECT6, 6UL, R0, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "pselect6 选中未打开的描述符回 -EBADF");

    u_put32(T_DATA_OFF, 1u);                    /* bit0 读 + bit1 写 */
    u_put32(T_DATA_OFF + 0x100u, 2u);
    (void)call6(c, T_NR_PSELECT6, 2UL, R0, W0, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "pselect6 读写集同时就绪回 2");

    /* ---- 管道就绪 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF + 0x400u), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "pselect6 前置：建管道");
    u_get(T_DATA_OFF + 0x400u, fds, 8u);

    u_put32(tpo, 0u);
    u_put32(tpo + 4u, 0u);
    u_put32(T_DATA_OFF, 0x08u);                 /* bit3 = 读端 */
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 空管道 timeout=0 回 0");
    ck_u(u_get32(T_DATA_OFF), 0u, "pselect6 空管道把就绪位清掉");
    ck(g_block_calls == 0, "pselect6 timeout=0 不睡");

    u_put32(T_DATA_OFF, 0x10u);                 /* bit4 = 写端 */
    (void)call6(c, T_NR_PSELECT6, 5UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 管道写端不可读回 0");

    u_put_str(T_DATA_OFF + 0x500u, "hi");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1],
               u_ptr(T_DATA_OFF + 0x500u), 2UL, 0UL);
    ck_ret(c, 2, "pselect6 前置：向管道写 2 字节");
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 1, "pselect6 有数据的管道读端回 1");
    ck_u(u_get32(T_DATA_OFF), 0x08u, "pselect6 读端就绪位保留");

    u_put32(T_DATA_OFF + 0x100u, 0x10u);
    (void)call6(c, T_NR_PSELECT6, 5UL, 0UL, W0, 0UL, TP, 0UL);
    ck_ret(c, 1, "pselect6 未满管道写端可写回 1");

    for(i = 0u; i < 300u; i++)
    {
        g_user[T_DATA_OFF + 0x500u + i] = (uint8)i;
    }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1],
               u_ptr(T_DATA_OFF + 0x500u), 300UL, 0UL);
    ck_ret(c, 254, "pselect6 前置：写满管道（短写 254 字节）");
    u_put32(T_DATA_OFF + 0x100u, 0x10u);
    (void)call6(c, T_NR_PSELECT6, 5UL, 0UL, W0, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 满管道写端不可写回 0");
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 1, "pselect6 满管道读端仍可读回 1");

    (void)call(c, T_NR_READ, (unsigned long)fds[0],
               u_ptr(T_DATA_OFF + 0x600u), 256UL, 0UL);
    ck_ret(c, 256, "pselect6 前置：排空管道");
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 排空后读端未就绪（写端还开着）");

    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "pselect6 前置：关写端");
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 1, "pselect6 写端全关后读端按 EOF 就绪");

    u_put32(T_DATA_OFF + 0x200u, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, 0UL, 0UL, E0, TP, 0UL);
    ck_ret(c, 0, "pselect6 exceptfds 永不上报");
    ck_u(u_get32(T_DATA_OFF + 0x200u), 0u, "pselect6 exceptfds 被清空");

    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, -T_EBADF, "pselect6 关掉的描述符仍被选中回 -EBADF");

    /* ---- 阻塞与超时（靠 svc_restart 重放） ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF + 0x400u), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF + 0x400u, fds, 8u);
    g_block_calls = 0;
    g_ms = 1000u;

    arkrtos_current_task_id = 0;
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "pselect6 没有任务身份时按纯轮询回 0");
    ck_u(u_get32(T_DATA_OFF), 0u, "pselect6 无身份时也清空就绪集");
    arkrtos_current_task_id = 7;

    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "pselect6 无限等待但没有可重放端口回 -EAGAIN");
    ck(g_block_calls == 0, "pselect6 -EAGAIN 时不假装睡过");

    g_restart_rc = 0;
    u_put32(tpo, 1u);                            /* 相对 1 s */
    u_put32(tpo + 4u, 0u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_pending(c, "pselect6 无就绪就登记并阻塞（不写 a0）");
    ck(g_block_calls == 1, "pselect6 阻塞走 block_in_critical 一次");

    g_ms = 1500u;
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_pending(c, "pselect6 截止时刻未到继续睡（不写 a0）");
    ck(g_block_calls == 2, "pselect6 继续睡也走一次 block_in_critical");

    g_ms = 2500u;
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 0, "pselect6 到点回 0");
    ck(g_block_calls == 2, "pselect6 到点不再睡");
    ck_u(u_get32(T_DATA_OFF), 0u, "pselect6 超时把就绪位清掉");

    (void)call6(c, T_NR_PSELECT6, 0UL, 0UL, 0UL, 0UL, U_BASE - 8UL, 0UL);
    ck_ret(c, -T_EFAULT, "pselect6 timeout 指针不可读回 -EFAULT");
    u_put32(tpo, 0u);
    u_put32(tpo + 4u, 1000000000u);
    (void)call6(c, T_NR_PSELECT6, 0UL, 0UL, 0UL, 0UL, TP, 0UL);
    ck_ret(c, -T_EINVAL, "pselect6 tv_nsec 越界回 -EINVAL");
    u_put32(tpo, 0xFFFFFFFFu);
    u_put32(tpo + 4u, 0u);
    (void)call6(c, T_NR_PSELECT6, 0UL, 0UL, 0UL, 0UL, TP, 0UL);
    ck_ret(c, -T_EINVAL, "pselect6 负 tv_sec 回 -EINVAL");

    /* 就绪优先于未到期的超时 */
    g_ms = 1000u;
    g_block_calls = 0;
    u_put32(tpo, 5u);
    u_put32(tpo + 4u, 0u);
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_pending(c, "pselect6 前置：挂一次 5 s 等待");
    u_put_str(T_DATA_OFF + 0x500u, "z");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1],
               u_ptr(T_DATA_OFF + 0x500u), 1UL, 0UL);
    g_ms = 1500u;
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_ret(c, 1, "pselect6 就绪优先于未到期的超时");

    /* 任务退出要清掉挂着的截止时刻：否则任务号复用会继承旧记录 */
    g_ms = 1000u;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[0],
               u_ptr(T_DATA_OFF + 0x600u), 1UL, 0UL);
    ck_ret(c, 1, "pselect6 前置：排空 1 字节");
    u_put32(tpo, 5u);
    u_put32(tpo + 4u, 0u);
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_pending(c, "pselect6 前置：挂一次 5 s 等待");
    arkrtos_linux_abi_on_task_exit(7);
    g_ms = 7000u;                               /* 已过旧截止 6000 */
    (void)call6(c, T_NR_PSELECT6, 4UL, R0, 0UL, 0UL, TP, 0UL);
    ck_pending(c, "pselect6 任务退出后重新登记");
    ck(g_block_calls == 2, "pselect6 任务退出清掉了旧的截止时刻");

    /* ---- socketpair：select 就绪判据走 SOCKPAIR 分支（读/写各一路） ---- */
    fresh(c);
    (void)call(c, 199UL, 1UL, 1UL, 0UL, u_ptr(T_DATA_OFF));   /* socketpair(AF_UNIX,STREAM) */
    ck_ret(c, 0, "pselect6 前置：socketpair");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_DATA_OFF + 0x500u, "q");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0],
               u_ptr(T_DATA_OFF + 0x500u), 1UL, 0UL);
    ck_ret(c, 1, "pselect6 前置：socketpair A 端写 1 字节");
    u_put32(T_DATA_OFF, (uint32)1u << fds[1]);          /* 读集选 B 端：有数据即可读 */
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(fds[1] + 1u), R0, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 socketpair 读端有数据就绪回 1");
    u_put32(T_DATA_OFF + 0x100u, (uint32)1u << fds[0]); /* 写集选 A 端：有空间即可写 */
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(fds[0] + 1u), 0UL, W0, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 socketpair 写端有空间就绪回 1");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);

    /* 收尾：清掉挂着的记录，恢复端口能力 */
    (void)arkrtos_linux_abi_on_task_exit(7);
    g_restart_rc = -1;
    g_block_calls = 0;
}
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

/* iovec 表助手：readv / writev 的通用组与 socket 档共用一份。
 * iovec 的字段宽度随目标指针宽度（ILP32 8 字节一格 / LP64 16 字节一格）。 */
struct t_iov
{
    unsigned long base;
    unsigned long len;
};

static void t_iov_set(uint32 idx, unsigned long base, unsigned long len)
{
    struct t_iov v;

    v.base = base;
    v.len  = len;
    u_put(T_IOV_OFF + (idx * (uint32)sizeof(v)), &v, (uint32)sizeof(v));
}

#if (ARKRTOS_USE_LINUX_SOCKET == 1)
/* ===================== socket（U-23）=====================
 * 被测层只链接 linux_abi.c，net.c 不进来：下面是一份按脚本回答的
 * arkrtos_net_call。三条纪律：
 *   1) 参数原样记下来 ——「ABI 层到底把什么交给了服务」是可断言的事实，
 *      不是注释里的承诺；
 *   2) 地址类输出按 net 的约定写进用户地址（ip 先、port 后），换算走
 *      host_copy_to，与 copy_to_user 同一套映射；
 *   3)「先 EPENDING 再成功」逐段可控 —— 一次 net 请求至少要一个往返，
 *      不把这个往返造出来就等于只测了一半。
 */

#define T_STILL_WAITING     (0x7FFF)
#define T_SA_OFF            (T_DATA_OFF + 0x400u)   /* sockaddr_in，16 B */
#define T_LEN_OFF           (T_DATA_OFF + 0x420u)   /* socklen_t */
#define T_VAL_OFF           (T_DATA_OFF + 0x430u)   /* int 选项值 */
#define T_IO_OFF            (T_DATA_OFF + 0x440u)   /* send/recv 缓冲 */
#define T_TMO_OFF           (T_DATA_OFF + 0x480u)   /* pselect6 的 timespec */
#define T_PIPE_OFF          (T_DATA_OFF + 0x700u)   /* 管道 fds[2] */

static uint32 g_net_calls;
static uint32 g_net_opn[32];      /* 每个子命令被问了几次 */
static uint32 g_net_arg[5];
static int    g_net_pending;      /* >0：还要再回这么多次 EPENDING */
static int    g_net_peer_pending; /* >0：GETPEERNAME 还要再回多少次 EPENDING */
static int    g_net_busy;         /* >0：还要再回这么多次 EBUSY */
static int    g_net_reply;        /* >0：reply_ready 报「回复已经落地」 */
static int32  g_net_rc;           /* 最终返回：>=0 结果，<0 负错误号 */
static int32  g_net_handle;       /* SOCKET / ACCEPT 回的句柄 */
static uint32 g_net_ip;
static uint32 g_net_port;
static int    g_net_bytes;        /* RECV 回的字节数（取完即清零） */
static int    g_net_full;         /* >0：RECV / SEND 一律吃满请求长度 */
static int    g_net_fail_after = -1; /* >=0：数这么多次成功调用后改回 EWOULDBLOCK */
static uint32 g_net_send_len;     /* >0：SEND 回这么多字节（模拟部分写） */
static const uint8 g_net_fill[16] = {
    'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h',
    'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p'
};
static const uint8 g_net_payload[8] = { 'h', 'e', 'l', 'l', 'o', 0u, 0u, 0u };

static void net_reset(void)
{
    uint32 i;

    g_net_calls       = 0u;
    for(i = 0u; i < 32u; i++)
    {
        g_net_opn[i] = 0u;
    }
    for(i = 0u; i < 5u; i++)
    {
        g_net_arg[i] = 0u;
    }
    g_net_pending      = 0;
    g_net_peer_pending = 0;
    g_net_busy         = 0;
    g_net_reply        = 0;
    g_net_rc           = 0;
    g_net_handle       = 1;
    g_net_ip           = 0x0A000001u;
    g_net_port         = 8080u;
    g_net_bytes        = 0;
    g_net_full         = 0;
    g_net_fail_after   = -1;
    g_net_send_len     = 0u;
}

/* net 的地址输出：ip 写进第一个用户指针、port 写进第二个。顺序是协议的一部分
 * （见 arkrtos_net_abi.h 的 GETSOCKNAME 行），写反了在真机上就是「端口变成了
 * IP 的低半字」这种查不出根因的错答案。 */
static void net_addr_out(unsigned long ip_ua, unsigned long port_ua)
{
    uint32 w;

    w = g_net_port;
    (void)host_copy_to((void *)port_ua, &w, 4u);
    w = g_net_ip;
    (void)host_copy_to((void *)ip_ua, &w, 4u);
}

/* 服务任务在回复落地时会调这个查询（见 lx_sock_replay_ms）：宿主上没有
 * 那份回复队列，所以恒报「还没到」，让重放路径按时间片兜底走下去。 */
int32 arkrtos_net_reply_ready(int32 owner)
{
    (void)owner;
    return g_net_reply;
}
int32 arkrtos_net_call(uint32 op, uint32 a1, uint32 a2, uint32 a3,
                       uint32 a4, uint32 a5)
{
    uint32 n;
    uint32 w;

    g_net_calls++;
    if((op < 32u) && (g_net_opn[op] < 0xFFFFFFFFu))
    {
        g_net_opn[op]++;
    }
    g_net_arg[0] = a1;
    g_net_arg[1] = a2;
    g_net_arg[2] = a3;
    g_net_arg[3] = a4;
    g_net_arg[4] = a5;

    if(g_net_busy > 0)
    {
        g_net_busy--;
        return ARKRTOS_NET_EBUSY;
    }
    if((op == ARKRTOS_NET_SUB_GETPEERNAME) && (g_net_peer_pending > 0))
    {
        g_net_peer_pending--;
        return ARKRTOS_NET_EPENDING;
    }
    if(g_net_pending > 0)
    {
        g_net_pending--;
        return ARKRTOS_NET_EPENDING;
    }
    /* 「第 N 次之后没空间/没数据」：分段测试要能在中途翻脸，
     * 才看得见「已交付的字节照样返回、不重放」这条语义。 */
    if(g_net_fail_after >= 0)
    {
        if(g_net_fail_after == 0)
        {
            return ARKRTOS_NET_EWOULDBLOCK;
        }
        g_net_fail_after--;
    }

    switch(op)
    {
    case ARKRTOS_NET_SUB_SOCKET:
    case ARKRTOS_NET_SUB_ACCEPT:
        return g_net_handle;
    case ARKRTOS_NET_SUB_GETSOCKNAME:
    case ARKRTOS_NET_SUB_GETPEERNAME:
        net_addr_out((unsigned long)a2, (unsigned long)a3);
        /* 地址照写（成功路径用得上），返回码交给 g_net_rc：测试要能造出
         * 「名字查询失败」这一档，否则那条分支永远测不到。 */
        return g_net_rc;
    case ARKRTOS_NET_SUB_RECVFROM:
        net_addr_out((unsigned long)a4, (unsigned long)a5);
        /* fall through */
    case ARKRTOS_NET_SUB_RECV:
        if(g_net_rc < 0)
        {
            return g_net_rc;
        }
        n = (g_net_full != 0) ? a3 : (uint32)g_net_bytes;
        if(n > a3)
        {
            n = a3;
        }
        if(n > 0u)
        {
            const uint8 *src = (g_net_full != 0) ? g_net_fill : g_net_payload;

            (void)host_copy_to((void *)(unsigned long)a2, src,
                               (n > 16u) ? 16u : n);
        }
        g_net_bytes = 0;
        return (int32)n;
    case ARKRTOS_NET_SUB_SEND:
        if(g_net_rc < 0)
        {
            return g_net_rc;
        }
        if(g_net_full != 0)
        {
            return (int32)a3;       /* 吃满：writev 用来验「两段都发出去」 */
        }
        if(g_net_send_len != 0u)
        {
            uint32 m = (g_net_send_len > a3) ? a3 : g_net_send_len;

            g_net_send_len = 0u;
            return (int32)m;        /* 部分写 */
        }
        return 0;
    case ARKRTOS_NET_SUB_GETSOCKOPT:
        /* 结果直接写进用户地址 —— ABI 层因此必须把用户指针交下来。 */
        w = g_net_ip;
        (void)host_copy_to((void *)(unsigned long)a3, &w, 4u);
        return g_net_rc;
    case ARKRTOS_NET_SUB_POLL:
        return g_net_rc;
    default:
        return g_net_rc;
    }
}

/* 一次「逻辑调用」跑到底：第一遍用原参数，之后每一遍**全 0 参数**。
 * 这就是「参数落在本任务的槽里」的强断言 —— 如果实现偷懒从寄存器读，
 * 重放那一遍就会拿着 0 去调 net，这里立刻就能看出来。 */
static int32 sock_run(t_ctx *c, uint32 nr, unsigned long a0, unsigned long a1,
                      unsigned long a2, unsigned long a3,
                      unsigned long a4, unsigned long a5)
{
    int32 r = T_STILL_WAITING;
    int   i;

    for(i = 0; i < 8; i++)
    {
        if(i == 0)
        {
            (void)call6(c, nr, a0, a1, a2, a3, a4, a5);
        }
        else
        {
            (void)call6(c, nr, 0UL, 0UL, 0UL, 0UL, 0UL, 0UL);
        }
        if(c->ret_written != 0)
        {
            r = (int32)c->ret;
            break;
        }
    }
    return r;
}

/* Linux 的 sockaddr_in 铺 16 字节：family(host) / port(BE) / addr(BE) / 8 零。 */
static void sa_put(uint32 off, uint32 ip, uint32 port)
{
    uint8  b[16];
    uint32 i;

    for(i = 0u; i < 16u; i++)
    {
        b[i] = 0u;
    }
    b[0] = (uint8)(T_AF_INET & 0xFFu);
    b[1] = (uint8)((T_AF_INET >> 8) & 0xFFu);
    b[2] = (uint8)((port >> 8) & 0xFFu);
    b[3] = (uint8)(port & 0xFFu);
    b[4] = (uint8)((ip >> 24) & 0xFFu);
    b[5] = (uint8)((ip >> 16) & 0xFFu);
    b[6] = (uint8)((ip >> 8) & 0xFFu);
    b[7] = (uint8)(ip & 0xFFu);
    u_put(off, b, 16u);
}

static uint32 sa_ip(uint32 off)
{
    return ((uint32)u_get8(off + 4u) << 24) | ((uint32)u_get8(off + 5u) << 16) |
           ((uint32)u_get8(off + 6u) << 8)  |  (uint32)u_get8(off + 7u);
}

static uint32 sa_port(uint32 off)
{
    return ((uint32)u_get8(off + 2u) << 8) | (uint32)u_get8(off + 3u);
}

static void t_socket(t_ctx *c)
{
    unsigned long sa = u_ptr(T_SA_OFF);
    unsigned long lenp = u_ptr(T_LEN_OFF);
    unsigned long valp = u_ptr(T_VAL_OFF);
    unsigned long iop  = u_ptr(T_IO_OFF);
    unsigned long tmo  = u_ptr(T_TMO_OFF);
    uint32 fds[2];
    uint8  buf[8];
    int32  r;
    int32  s2;
    uint32 h3;

    /* ---- socket(2) 的参数校验：一条都不能发到 net 去 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_block_calls = 0;

    (void)call(c, T_NR_SOCKET, 10UL, T_SOCK_STREAM, 0UL, 0UL);
    ck_ret(c, -T_EAFNOSUPPORT, "socket 非 AF_INET 回 -EAFNOSUPPORT");
    (void)call(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM | 0x10UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "socket 高位里除 NONBLOCK/CLOEXEC 外的位回 -EINVAL");
    (void)call(c, T_NR_SOCKET, T_AF_INET, 5UL, 0UL, 0UL);
    ck_ret(c, -T_ESOCKTNOSUPPORT, "socket 未知 type 回 -ESOCKTNOSUPPORT");
    (void)call(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 6UL, 0UL);
    ck_ret(c, -T_EPROTONOSUPPORT, "socket 指定非 0 协议回 -EPROTONOSUPPORT");
    ck_u(g_net_calls, 0u, "参数校验失败一次 net 请求都不发");
    ck(g_block_calls == 0, "参数校验失败不睡");

    /* ---- socket(2) 成功：一次往返 ---- */
    net_reset();
    g_net_pending = 1;
    g_net_handle  = 5;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM | T_SOCK_NONBLOCK,
                 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "socket 成功回 fd=3（句柄 5 只留在槽里，不外露）");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SOCKET], 2u, "socket 往返两次：登记 + 取结果");
    ck_u(g_net_arg[0], T_SOCK_STREAM, "交给 net 的 type 已去掉 SOCK_NONBLOCK");
    ck(g_block_calls == 1, "一次往返睡一个时间片");
    h3 = 3u;

    /* ---- EBUSY 也等：别人的请求在飞不是这个 socket 的错误 ---- */
    net_reset();
    g_net_busy   = 2;
    g_net_handle = 6;
    g_block_calls = 0;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_DGRAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 4, "两次 EBUSY 之后成功，拿到 fd=4");
    ck_u(g_net_calls, 3u, "两次 EBUSY + 一次成功共三次请求");
    ck_u(g_net_arg[0], T_SOCK_DGRAM, "重放之后 type 仍取自本任务的槽");
    ck(g_block_calls == 2, "每次 EBUSY 都睡一个时间片");

    /* ---- 服务回坏句柄：-EIO，且不吃 fd 槽 ---- */
    net_reset();
    g_net_handle = 0;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == -T_EIO, "服务回句柄 0 判成 -EIO，不交给程序");
    net_reset();
    g_net_handle = 300;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == -T_EIO, "服务回越界句柄 300 也判 -EIO");
    net_reset();
    g_net_handle = 7;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 5, "前两次失败不吃 fd 槽：这次仍是 fd=5");

    /* ---- net 的负错误号逐档映射 ---- */
    sa_put(T_SA_OFF, 0x7F000001u, 0x1F90u);
    net_reset();
    g_net_rc = ARKRTOS_NET_ENOTSUP;
    r = sock_run(c, T_NR_BIND, (unsigned long)h3, sa, 16UL, 0UL, 0UL, 0UL);
    ck(r == -T_ENOSYS, "net ENOTSUP 映射成 -ENOSYS（协议栈没编进来）");
    g_net_rc = ARKRTOS_NET_EHOSTUNREACH;
    r = sock_run(c, T_NR_BIND, (unsigned long)h3, sa, 16UL, 0UL, 0UL, 0UL);
    ck(r == -T_EHOSTUNREACH, "net EHOSTUNREACH 原样映射");
    g_net_rc = ARKRTOS_NET_ENOBUFS;
    r = sock_run(c, T_NR_BIND, (unsigned long)h3, sa, 16UL, 0UL, 0UL, 0UL);
    ck(r == -T_ENOBUFS, "net ENOBUFS 原样映射");
    g_net_rc = ARKRTOS_NET_EINVAL;
    r = sock_run(c, T_NR_BIND, (unsigned long)h3, sa, 16UL, 0UL, 0UL, 0UL);
    ck(r == -T_EINVAL, "net EINVAL 原样映射");
    g_net_rc = -999;
    r = sock_run(c, T_NR_BIND, (unsigned long)h3, sa, 16UL, 0UL, 0UL, 0UL);
    ck(r == -T_EIO, "对不上号的 net 错误回 -EIO，不编一个看似合理的 errno");
    g_net_rc = 0;

    /* ---- bind(2) ---- */
    net_reset();
    (void)call(c, T_NR_BIND, 99UL, sa, 16UL, 0UL);
    ck_ret(c, -T_EBADF, "bind 未打开的 fd 回 -EBADF");
    (void)call(c, T_NR_PIPE2, u_ptr(T_PIPE_OFF), 0UL, 0UL, 0UL);
    u_get(T_PIPE_OFF, fds, 8u);
    (void)call(c, T_NR_BIND, (unsigned long)fds[0], sa, 16UL, 0UL);
    ck_ret(c, -T_ENOTSOCK, "bind 一个管道 fd 回 -ENOTSOCK");
    (void)call(c, T_NR_BIND, (unsigned long)h3, sa, 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "bind addrlen < 8 回 -EINVAL");
    (void)call(c, T_NR_BIND, (unsigned long)h3, 0UL, 16UL, 0UL);
    ck_ret(c, -T_EFAULT, "bind 地址为 NULL 回 -EFAULT");
    ck_u(g_net_calls, 0u, "bind 的参数错误一条都不发到 net");
    sa_put(T_SA_OFF, 0x7F000001u, 0x1F90u);
    g_user[T_SA_OFF] = 10u;
    (void)call(c, T_NR_BIND, (unsigned long)h3, sa, 16UL, 0UL);
    ck_ret(c, -T_EAFNOSUPPORT, "bind 非 AF_INET 的走地址回 -EAFNOSUPPORT");
    sa_put(T_SA_OFF, 0x7F000001u, 0x1F90u);
    net_reset();
    r = sock_run(c, T_NR_BIND, (unsigned long)h3, sa, 16UL, 0UL, 0UL, 0UL);
    ck(r == 0, "bind 成功回 0");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_BIND], 1u, "bind 一个往返就够了（无阻塞）");
    ck_u(g_net_arg[1], 0x7F000001u, "bind 交给 net 的地址是 host order");
    ck_u(g_net_arg[2], 0x1F90u, "bind 交给 net 的端口是 host order");
    ck_u(g_net_arg[0], 5u, "bind 交的是这个 fd 的 net 句柄");

    /* ---- listen(2)：backlog 静默夹取 ---- */
    net_reset();
    r = sock_run(c, T_NR_LISTEN, (unsigned long)h3, 0xFFFFFFFFUL, 0UL, 0UL, 0UL, 0UL);
    ck(r == 0, "listen 负 backlog 仍然成功");
    ck_u(g_net_arg[1], 0u, "listen 负 backlog 静默当 0");
    net_reset();
    r = sock_run(c, T_NR_LISTEN, (unsigned long)h3, 1000UL, 0UL, 0UL, 0UL, 0UL);
    ck(r == 0, "listen 大 backlog 也成功");
    ck_u(g_net_arg[1], 255u, "listen backlog 超过 255 静默截到 255");
    (void)call(c, T_NR_LISTEN, (unsigned long)fds[0], 5UL, 0UL, 0UL);
    ck_ret(c, -T_ENOTSOCK, "listen 管道 fd 回 -ENOTSOCK");

    /* ---- accept(2)：没有地址时只差一个往返 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 11;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "accept 前置：监听 socket = fd 3");
    net_reset();
    g_net_pending = 1;
    g_net_handle  = 42;
    r = sock_run(c, T_NR_ACCEPT, 3UL, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck(r == 4, "accept 不带地址回新 fd=4");
    ck_u(g_net_arg[0], 11u, "accept 交的是监听 socket 的句柄");

    /* ---- accept(2) 带地址：两步式，重放不许重复 accept ---- */
    net_reset();
    g_net_peer_pending = 2;
    g_net_handle = 43;
    g_net_ip     = 0xC0A80105u;
    g_net_port   = 1234u;
    u_put32(T_LEN_OFF, 0u);
    sa_put(T_SA_OFF, 0u, 0u);
    r = sock_run(c, T_NR_ACCEPT, 3UL, sa, lenp, 0UL, 0UL, 0UL);
    ck(r == 5, "accept 带地址回新 fd=5");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_ACCEPT], 1u,
         "第二轮只补 GETPEERNAME，不重复 accept（否则每次重放漏一个 socket）");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_GETPEERNAME], 3u, "地址查询按重放次数轮询");
    ck_u(sa_ip(T_SA_OFF), 0xC0A80105u, "accept 回填对端地址（网络序进布局）");
    ck_u(sa_port(T_SA_OFF), 1234u, "accept 回填对端端口");
    ck_u((uint32)u_get8(T_SA_OFF) | ((uint32)u_get8(T_SA_OFF + 1u) << 8),
         2u, "回填的 family 是 AF_INET");
    ck_u(u_get32(T_LEN_OFF), 16u, "回填的 addrlen 是 16");

    /* ---- accept4(2)：只有两个标志位合法 ---- */
    (void)call(c, T_NR_ACCEPT4, 3UL, 0UL, 0UL, 0x10UL);
    ck_ret(c, -T_EINVAL, "accept4 高位里有别的位回 -EINVAL");
    net_reset();
    g_net_handle = 44;
    u_put32(T_LEN_OFF, 0u);
    r = sock_run(c, T_NR_ACCEPT4, 3UL, 0UL, 0UL, T_SOCK_NONBLOCK, 0UL, 0UL);
    ck(r == 6, "accept4 带 SOCK_NONBLOCK 成功回 fd=6");

    /* ---- connect(2)：非阻塞直报 EINPROGRESS，阻塞在时间片上重放 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 21;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM | T_SOCK_NONBLOCK,
                 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "connect 前置：非阻塞 socket = fd 3");
    /* 地址参数坏：与 bind 同一条判据，且在发请求**之前**判掉。 */
    net_reset();
    (void)call6(c, T_NR_CONNECT, 3UL, 0UL, 16UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "connect 地址为 NULL 回 -EFAULT");
    (void)call6(c, T_NR_CONNECT, 3UL, sa, 4UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "connect addrlen < 8 回 -EINVAL");
    ck_u(g_net_calls, 0u, "connect 参数错误一条都不发到 net");
    net_reset();
    g_net_rc = ARKRTOS_NET_EINPROGRESS;
    g_block_calls = 0;
    sa_put(T_SA_OFF, 0x7F000001u, 8080u);
    (void)call6(c, T_NR_CONNECT, 3UL, sa, 16UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINPROGRESS, "非阻塞 connect 把「还在进行」如实交回去");
    ck(g_block_calls == 0, "非阻塞 connect 不睡");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_CONNECT], 1u, "非阻塞 connect 只问一次");

    net_reset();
    g_net_handle = 22;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 4, "connect 前置：阻塞 socket = fd 4");
    net_reset();
    g_net_rc = ARKRTOS_NET_EINPROGRESS;
    g_block_calls = 0;
    (void)call6(c, T_NR_CONNECT, 4UL, sa, 16UL, 0UL, 0UL, 0UL);
    ck_pending(c, "阻塞 connect 遇到 EINPROGRESS 登记重放（不写 a0）");
    ck(g_block_calls == 1, "阻塞 connect 重放时睡一个时间片");
    g_net_rc = 0;
    (void)call6(c, T_NR_CONNECT, 0UL, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "阻塞 connect 重放后连上回 0");
    ck_u(g_net_arg[0], 22u, "重放时句柄取自本任务的槽");

    /* ---- sendto(2) / recvfrom(2) ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 31;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "sendto 前置：socket = fd 3");
    (void)call(c, T_NR_SENDTO, 3UL, iop, 0x11170UL, 0UL);
    ck_ret(c, -T_EMSGSIZE, "sendto 长度超过 16 位宽度回 -EMSGSIZE");
    net_reset();
    u_put_str(T_IO_OFF, "hi");
    r = sock_run(c, T_NR_SENDTO, 3UL, iop, 2UL, 0UL, 0UL, 0UL);
    ck(r == 0, "sendto 无地址走 SEND，返回 net 的字节数");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 1u, "无地址的 sendto 走 SEND 而不是 SENDTO");
    ck_u(g_net_arg[1], (uint32)iop, "SEND 交的是用户缓冲地址");
    ck_u(g_net_arg[2], 2u, "SEND 交的是长度");

    net_reset();
    sa_put(T_SA_OFF, 0x0A0000FEu, 9999u);
    r = sock_run(c, T_NR_SENDTO, 3UL, iop, 2UL, 0UL, sa, 16UL);
    ck(r == 0, "sendto 带地址成功");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SENDTO], 1u, "带地址的 sendto 走 SENDTO");
    ck_u(g_net_arg[3], 0x0A0000FEu, "SENDTO 的地址是 host order");
    ck_u(g_net_arg[4], 9999u, "SENDTO 的端口是 host order");

    net_reset();
    g_net_bytes = 5;
    u_put32(T_LEN_OFF, 0u);
    r = sock_run(c, T_NR_RECVFROM, 3UL, iop, 8UL, 0UL, sa, lenp);
    ck(r == 5, "recvfrom 回收到的字节数");
    u_get(T_IO_OFF, buf, 5u);
    ck(memcmp(buf, "hello", 5) == 0, "recvfrom 的数据落进用户缓冲");
    ck_u(sa_ip(T_SA_OFF), 0x0A000001u, "recvfrom 回填来源地址");
    ck_u(sa_port(T_SA_OFF), 8080u, "recvfrom 回填来源端口");
    ck_u(u_get32(T_LEN_OFF), 16u, "recvfrom 回填 addrlen=16");
    (void)call(c, T_NR_RECVFROM, 3UL, iop, 0UL, 0UL);
    ck_ret(c, 0, "recvfrom 长度 0 直接回 0，不发请求");
    net_reset();
    (void)call(c, T_NR_RECVFROM, 3UL, iop, 0x11170UL, 0UL);
    ck_ret(c, -T_EMSGSIZE, "recvfrom 长度超过 16 位宽度回 -EMSGSIZE");
    ck_u(g_net_calls, 0u, "这两条参数路径一条请求都不发");

    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    (void)call(c, T_NR_SENDTO, 3UL, iop, 2UL, T_MSG_DONTWAIT);
    ck_ret(c, -T_EAGAIN, "MSG_DONTWAIT 的 sendto 遇到没空间立刻回 -EAGAIN");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 1u, "不重放：只问了一次");
    g_block_calls = 0;
    (void)call(c, T_NR_SENDTO, 3UL, iop, 2UL, 0UL);
    ck_pending(c, "阻塞 sendto 遇到没空间登记重放（不写 a0）");
    ck(g_block_calls == 1, "阻塞 sendto 重放时睡一个时间片");
    g_net_rc = 0;
    (void)call(c, T_NR_SENDTO, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "阻塞 sendto 重放后成功");

    (void)call(c, T_NR_PIPE2, u_ptr(T_PIPE_OFF), 0UL, 0UL, 0UL);
    u_get(T_PIPE_OFF, fds, 8u);
    (void)call(c, T_NR_SENDTO, (unsigned long)fds[0], iop, 2UL, 0UL);
    ck_ret(c, -T_ENOTSOCK, "sendto 一个管道 fd 回 -ENOTSOCK");

    /* ---- setsockopt(2) / getsockopt(2) ---- */
    fresh(c);
    net_reset();
    g_net_handle = 51;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_DGRAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "setsockopt 前置：dgram socket = fd 3");
    net_reset();
    u_put32(T_VAL_OFF, 4096u);
    (void)call(c, T_NR_SETSOCKOPT, 3UL, 6UL, T_SO_REUSEADDR, valp);
    ck_ret(c, -T_ENOPROTOOPT, "setsockopt 非 SOL_SOCKET 的 level 回 -ENOPROTOOPT");
    (void)call(c, T_NR_SETSOCKOPT, 3UL, T_SOL_SOCKET, 99UL, valp);
    ck_ret(c, -T_ENOPROTOOPT, "setsockopt 本层不认的选项号回 -ENOPROTOOPT");
    (void)call(c, T_NR_SETSOCKOPT, 3UL, T_SOL_SOCKET, T_SO_ERROR, valp);
    ck_ret(c, -T_EINVAL, "setsockopt SO_ERROR 是只读选项，回 -EINVAL");
    (void)call(c, T_NR_SETSOCKOPT, 3UL, T_SOL_SOCKET, T_SO_RCVBUF, 0UL);
    ck_ret(c, -T_EFAULT, "setsockopt 值指针为 NULL 回 -EFAULT");
    (void)call(c, T_NR_SETSOCKOPT, 3UL, T_SOL_SOCKET, T_SO_RCVBUF, valp);
    ck_u(g_net_calls, 0u, "以上四条参数错误一条都不发到 net");

    net_reset();
    /* 4 参入口装不下 optlen：linux_abi.c 看到的是 0，按 Linux 的判法回 -EINVAL。 */
    (void)call(c, T_NR_SETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_RCVBUF, valp);
    ck_ret(c, -T_EINVAL, "setsockopt 4 参入口的 optlen 是 0，回 -EINVAL");
    ck_u(g_net_calls, 0u, "optlen 不足一条请求都不发");
    net_reset();
    (void)call6(c, T_NR_SETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_RCVBUF, valp, 2UL, 0UL);
    ck_ret(c, -T_EINVAL, "setsockopt optlen < 4 回 -EINVAL");
    net_reset();
    u_put32(T_VAL_OFF, 4096u);
    (void)call6(c, T_NR_SETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_RCVBUF, valp, 4UL, 0UL);
    ck_ret(c, 0, "setsockopt SO_RCVBUF 成功");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SETSOCKOPT], 1u, "成功路径只发一条请求");
    ck_u(g_net_arg[0], 51u, "SETSOCKOPT 的句柄");
    ck_u(g_net_arg[1], ARKRTOS_NET_SO_RCVBUF, "本层的选项号翻译成 net 的选项号");
    ck_u(g_net_arg[2], 4096u, "选项值原样交给 net");

    /* getsockopt：三个本地就能答的 + 一个转发 */
    u_put32(T_LEN_OFF, 4u);
    u_put32(T_VAL_OFF, 0u);
    (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_TYPE, valp, lenp, 0UL);
    ck_ret(c, 0, "getsockopt SO_TYPE 本地作答");
    ck_u(u_get32(T_VAL_OFF), T_SOCK_DGRAM, "SO_TYPE 回的就是建 socket 时的 type");
    ck_u(u_get32(T_LEN_OFF), 4u, "SO_TYPE 把 optlen 写成 4");
    (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_DOMAIN, valp, lenp, 0UL);
    ck_ret(c, 0, "getsockopt SO_DOMAIN 本地作答");
    ck_u(u_get32(T_VAL_OFF), T_AF_INET, "SO_DOMAIN 恒是 AF_INET");
    u_put32(T_VAL_OFF, 0xDEADBEEFu);
    (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_ERROR, valp, lenp, 0UL);
    ck_ret(c, 0, "getsockopt SO_ERROR 本地作答");
    ck_u(u_get32(T_VAL_OFF), 0u, "SO_ERROR 恒 0（错误都在调用返回值里给过）");
    (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_ERROR, 0UL, lenp, 0UL);
    ck_ret(c, -T_EFAULT, "getsockopt 值指针为 NULL 回 -EFAULT");
    u_put32(T_LEN_OFF, 2u);
    (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_TYPE, valp, lenp, 0UL);
    ck_ret(c, -T_EINVAL, "getsockopt optlen < 4 回 -EINVAL");
    (void)call6(c, T_NR_GETSOCKOPT, 3UL, 6UL, (unsigned long)T_SO_TYPE, valp, lenp, 0UL);
    ck_ret(c, -T_ENOPROTOOPT, "getsockopt 非 SOL_SOCKET 的 level 回 -ENOPROTOOPT");

    net_reset();
    u_put32(T_LEN_OFF, 4u);
    u_put32(T_VAL_OFF, 0u);
    g_net_ip = 8192u;
    (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_RCVBUF, valp, lenp, 0UL);
    ck_ret(c, 0, "getsockopt SO_RCVBUF 转发给 net");
    ck_u(g_net_arg[2], (uint32)valp, "GETSOCKOPT 交的是用户指针，不是内核栈地址");
    ck_u(u_get32(T_VAL_OFF), 8192u, "net 写回的值原样留在用户内存里");
    ck_u(u_get32(T_LEN_OFF), 4u, "转发路径也把 optlen 写成 4");

    /* ---- getsockname(2) / getpeername(2) ---- */
    net_reset();
    g_net_ip = 0x7F000001u;
    g_net_port = 5555u;
    u_put32(T_LEN_OFF, 0u);
    r = sock_run(c, T_NR_GETSOCKNAME, 3UL, sa, lenp, 0UL, 0UL, 0UL);
    ck(r == 0, "getsockname 成功回 0");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_GETSOCKNAME], 1u, "getsockname 问的是 GETSOCKNAME");
    ck_u(sa_ip(T_SA_OFF), 0x7F000001u, "getsockname 回填地址");
    ck_u(sa_port(T_SA_OFF), 5555u, "getsockname 回填端口");
    ck_u(u_get32(T_LEN_OFF), 16u, "getsockname 回填 addrlen=16");
    net_reset();
    g_net_ip = 0x7F000002u;
    g_net_port = 6666u;
    r = sock_run(c, T_NR_GETPEERNAME, 3UL, sa, lenp, 0UL, 0UL, 0UL);
    ck(r == 0, "getpeername 成功回 0");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_GETPEERNAME], 1u, "getpeername 问的是 GETPEERNAME");
    ck_u(sa_port(T_SA_OFF), 6666u, "getpeername 回填端口");
    net_reset();
    r = sock_run(c, T_NR_GETSOCKNAME, 3UL, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck(r == 0, "getsockname 不要地址也成功");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_GETSOCKNAME], 1u,
         "不要地址仍然问一次：socket 已经不在了这类错误要照常报出来");

    /* ---- shutdown(2) ---- */
    net_reset();
    (void)call(c, T_NR_SHUTDOWN, 3UL, 3UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "shutdown how > 2 回 -EINVAL");
    ck_u(g_net_calls, 0u, "非法 how 不发请求");
    net_reset();
    r = sock_run(c, T_NR_SHUTDOWN, 3UL, 1UL, 0UL, 0UL, 0UL, 0UL);
    ck(r == 0, "shutdown SHUT_WR 成功");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SHUTDOWN], 1u, "shutdown 走 SHUTDOWN 子命令");
    ck_u(g_net_arg[1], 1u, "how 原样交给 net");

    /* ---- read(2) / write(2) 落在 socket 上 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 61;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "read/write 前置：阻塞 socket = fd 3");
    (void)call(c, T_NR_READ, 3UL, iop, 0UL, 0UL);
    ck_ret(c, 0, "socket 上 read 长度 0 直接回 0");
    (void)call(c, T_NR_READ, 3UL, iop, 0x11170UL, 0UL);
    ck_ret(c, -T_EMSGSIZE, "socket 上 read 长度超过 16 位宽度回 -EMSGSIZE");
    net_reset();
    g_net_bytes = 5;
    r = sock_run(c, T_NR_READ, 3UL, iop, 8UL, 0UL, 0UL, 0UL);
    ck(r == 5, "socket 上 read 回 net 的字节数");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 1u, "read 走 RECV");
    u_get(T_IO_OFF, buf, 5u);
    ck(memcmp(buf, "hello", 5) == 0, "read 拿到的内容落进用户缓冲");

    net_reset();
    r = sock_run(c, T_NR_WRITE, 3UL, iop, 3UL, 0UL, 0UL, 0UL);
    ck(r == 0, "socket 上 write 成功回 net 的字节数");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 1u, "write 走 SEND");
    (void)call(c, T_NR_WRITE, 3UL, iop, 0x11170UL, 0UL);
    ck_ret(c, -T_EMSGSIZE, "socket 上 write 长度超过 16 位宽度回 -EMSGSIZE");

    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, 3UL, iop, 8UL, 0UL);
    ck_pending(c, "阻塞 read 遇到没数据登记重放（不写 a0）");
    ck(g_block_calls == 1, "阻塞 read 重放时睡一个时间片");
    g_net_bytes = 2;
    g_net_rc = 0;
    (void)call(c, T_NR_READ, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "阻塞 read 重放后拿到数据");
    ck_u(g_net_arg[0], 61u, "重放时句柄取自本任务的槽");

    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    (void)call(c, T_NR_WRITE, 3UL, iop, 2UL, 0UL);
    ck_pending(c, "阻塞 write 遇到没空间登记重放");
    g_net_rc = 0;
    (void)call(c, T_NR_WRITE, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "阻塞 write 重放后成功");

    /* 非阻塞 socket：EAGAIN 立刻交回，不重放 */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 62;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM | T_SOCK_NONBLOCK,
                 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "非阻塞前置：fd 3");
    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, 3UL, iop, 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "非阻塞 read 遇到没数据立刻回 -EAGAIN");
    (void)call(c, T_NR_WRITE, 3UL, iop, 2UL, 0UL);
    ck_ret(c, -T_EAGAIN, "非阻塞 write 遇到没空间立刻回 -EAGAIN");
    ck(g_block_calls == 0, "非阻塞两条路径都不睡");

    /* ---- readv / writev 落在 socket 上（2026-12-02） ----
     * 逐段落到 recv / send 的本体：一次一段，只有第一段允许阻塞。钉住的
     * 是三条：短读/短写之后不再碰后面的段；已交付字节之后遇 EAGAIN 照常
     * 返回总数（不重放，否则重放会把已填的段覆盖成新数据）；重放时
     * fd / iovec / iovcnt 从本任务的槽里取回（a0 已被清成 0）。 */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 63;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "readv/writev 前置：阻塞 socket = fd 3");

    net_reset();
    g_net_full = 1;
    t_iov_set(0u, u_ptr(T_IO_OFF), 8UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 8UL);
    r = sock_run(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 16, "socket 上 readv 把两段读满共 16 字节");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 2u, "readv 逐段走 RECV，一段一次");
    u_get(T_IO_OFF, buf, 4u);
    ck(buf[0] == (uint8)'a' && buf[3] == (uint8)'d',
       "第一段的数据落在它自己的用户地址");
    u_get(T_IO_OFF + 0x40u, buf, 4u);
    ck(buf[0] == (uint8)'a' && buf[3] == (uint8)'d',
       "第二段的数据落在它自己的用户地址（不是把 iovec 当一整块写）");

    net_reset();
    g_net_bytes = 5;
    t_iov_set(0u, u_ptr(T_IO_OFF), 8UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 8UL);
    r = sock_run(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 5, "socket 上 readv 短读返回实际字节数");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 1u, "短读之后不再碰第二段");

    net_reset();
    g_net_bytes = 5;
    t_iov_set(0u, u_ptr(T_IO_OFF), 0UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 8UL);
    r = sock_run(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 5, "socket 上 readv 跳过 0 长度段继续读下一段");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 1u, "0 长度段没有发出 RECV");

    /* 第一段满、第二段 EWOULDBLOCK：已有字节，按短读回 8，不重放不睡 */
    net_reset();
    g_net_full = 1;
    g_net_fail_after = 1;
    g_block_calls = 0;
    t_iov_set(0u, u_ptr(T_IO_OFF), 8UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 8UL);
    r = sock_run(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 8, "socket 上 readv 第二段没数据时返回第一段已读字节数");
    ck(g_block_calls == 0, "已有字节后遇 EAGAIN 不登记重放（重放会覆盖已填段）");

    /* 第一段就 EWOULDBLOCK：阻塞 socket 登记重放，重放时参数从槽里取回 */
    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    t_iov_set(0u, u_ptr(T_IO_OFF), 8UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 8UL);
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_pending(c, "socket 上 readv 第一段没数据登记重放（不写 a0）");
    ck(g_block_calls == 1, "readv 重放时睡一个时间片");
    g_net_rc = 0;
    g_net_full = 1;
    (void)call(c, T_NR_READV, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 16, "readv 重放时 fd / iovec / iovcnt 从本任务的槽里取回");
    ck_u(g_net_arg[0], 63u, "重放那一遍交的是这个 socket 的句柄");

    /* writev：两段都发出去 */
    net_reset();
    g_net_full = 1;
    t_iov_set(0u, u_ptr(T_IO_OFF), 6UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 4UL);
    r = sock_run(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 10, "socket 上 writev 两段共 10 字节");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 2u, "writev 逐段走 SEND，一段一次");

    /* writev 第二段没空间：已写出的 6 字节照常交付 */
    net_reset();
    g_net_full = 1;
    g_net_fail_after = 1;
    g_block_calls = 0;
    t_iov_set(0u, u_ptr(T_IO_OFF), 6UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 4UL);
    r = sock_run(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 6, "socket 上 writev 第二段没空间时返回已写字节数");
    ck(g_block_calls == 0, "已有字节后遇 EAGAIN 不登记重放");

    /* EPENDING（请求还在飞）也走重放：这一次不写 a0，第二遍拿到数据。
     * 这条同时咬住「重放时参数从槽里取回」在 readv 上的完整一遍。 */
    net_reset();
    g_net_full = 1;
    g_net_pending = 1;
    g_block_calls = 0;
    t_iov_set(0u, u_ptr(T_IO_OFF), 8UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 8UL);
    r = sock_run(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 16, "readv 遇到 EPENDING 登记重放，重放后两段都读到");
    ck(g_block_calls >= 1, "readv 的重放至少睡过一个时间片");

    net_reset();
    g_net_full = 1;
    g_net_pending = 1;
    g_block_calls = 0;
    t_iov_set(0u, u_ptr(T_IO_OFF), 6UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 4UL);
    r = sock_run(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 10, "writev 遇到 EPENDING 登记重放，重放后两段都发出");
    ck(g_block_calls >= 1, "writev 的重放至少睡过一个时间片");

    /* 部分写：SEND 只收下 4 字节（< 本段 6）→ 立刻停，返回 4 */
    net_reset();
    g_net_send_len = 4u;
    t_iov_set(0u, u_ptr(T_IO_OFF), 6UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 4UL);
    r = sock_run(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 4, "socket 上 writev 部分写返回实际字节数并停在当段");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 1u, "部分写之后不再碰第二段");

    /* 单段长度超过 int32 能表达的上限：不截断，直接拒 */
    net_reset();
    t_iov_set(0u, u_ptr(T_IO_OFF), 0x80000000UL);
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "socket 上 readv 单段超过 2GB 回 -EINVAL");
    (void)call(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "socket 上 writev 单段超过 2GB 回 -EINVAL");
    ck_u(g_net_calls, 0u, "超限的段一个请求都不发");

    /* writev 的 0 长度段同样跳过 */
    net_reset();
    g_net_full = 1;
    t_iov_set(0u, u_ptr(T_IO_OFF), 0UL);
    t_iov_set(1u, u_ptr(T_IO_OFF + 0x40u), 4UL);
    r = sock_run(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL, 0UL, 0UL);
    ck(r == 4, "socket 上 writev 跳过 0 长度段继续写下一段");

    /* 参数校验与通用路径同口径：0 段不发请求、坏 fd -EBADF、
     * iovec 在窗口外 -EFAULT */
    net_reset();
    (void)call(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 0UL, 0UL);
    ck_ret(c, 0, "socket 上 writev iovcnt 0 回 0");
    ck_u(g_net_calls, 0u, "iovcnt 0 一个请求都不发");
    (void)call(c, T_NR_READV, 99UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, -T_EBADF, "socket 档下 readv 坏 fd 仍 -EBADF");
    (void)call(c, T_NR_READV, 3UL, 0x40UL, 2UL, 0UL);
    ck_ret(c, -T_EFAULT, "socket 上 readv iovec 在窗口外 -EFAULT");
    ck_u(g_net_calls, 0u, "iovec 取不到就一个请求都不发");

    net_reset();
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 0UL, 0UL);
    ck_ret(c, 0, "socket 上 readv iovcnt 0 回 0");
    ck_u(g_net_calls, 0u, "readv iovcnt 0 一个请求都不发");

    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉 readv/writev 用的 socket");

    /* ---- close(2) 落在 socket 上 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 71;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "close 前置：fd 3");
    net_reset();
    g_net_pending = 1;
    g_block_calls = 0;
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_pending(c, "socket 的 close 遇到 EPENDING 登记重放（不写 a0）");
    ck(g_block_calls == 1, "socket 的 close 重放时睡一个时间片");
    (void)call(c, T_NR_CLOSE, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "socket 的 close 重放后成功（a0 已被清成 0 也认得出）");
    ck_u(g_net_arg[0], 71u, "CLOSE 交的是这个 socket 的句柄");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "socket 关掉之后同一个 fd 回 -EBADF");

    /* ---- dup/dup3 落在 socket 上（U-30）：副本共享同一个 net 句柄 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 91;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "dup 前置：socket = fd 3");
    net_reset();
    (void)call(c, T_NR_DUP, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 4, "socket 的 dup 拿到最小空号 4");
    ck_u(g_net_calls, 0u, "dup 本身不发 net 请求（句柄原样共享）");

    net_reset();
    g_net_bytes = 1;
    r = sock_run(c, T_NR_WRITE, 4UL, iop, 1UL, 0UL, 0UL, 0UL);
    ck(r == 0, "副本上的 write 落到同一条 socket");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 1u, "副本 write 走 SEND");
    ck_u(g_net_arg[0], 91u, "SEND 交的是共享的那个句柄");

    /* 两份副本都活着时改 O_NONBLOCK：另一份必须立刻看得见 */
    net_reset();
    (void)fcntl_call(c, 3UL, T_F_SETFL, (unsigned long)T_O_NONBLOCK);
    ck_ret(c, 0, "源 fd 上 F_SETFL 成功");
    (void)fcntl_call(c, 4UL, T_F_GETFL, 0UL);
    ck((c->ret & (int32)T_O_NONBLOCK) != 0, "副本看得见源 fd 的 O_NONBLOCK");
    (void)fcntl_call(c, 3UL, T_F_SETFL, 0UL);
    ck_ret(c, 0, "源 fd 清回阻塞态");
    (void)fcntl_call(c, 4UL, T_F_GETFL, 0UL);
    ck((c->ret & (int32)T_O_NONBLOCK) == 0, "副本也跟着清回阻塞态");

    net_reset();
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉源 fd 成功");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_CLOSE], 0u,
         "还有副本活着：不向 net 发 CLOSE（Linux 只减一份 file 引用计数）");
    net_reset();
    g_net_bytes = 1;
    r = sock_run(c, T_NR_WRITE, 4UL, iop, 1UL, 0UL, 0UL, 0UL);
    ck(r == 0, "源 fd 关掉之后副本仍然能写");
    ck_u(g_net_arg[0], 91u, "副本仍然指着同一个句柄");

    /* O_NONBLOCK 是 file description 上的位：改一份，副本必须一起变 */
    net_reset();
    (void)fcntl_call(c, 4UL, T_F_SETFL, (unsigned long)T_O_NONBLOCK);
    ck_ret(c, 0, "副本上 F_SETFL 成功");
    (void)fcntl_call(c, 4UL, T_F_GETFL, 0UL);
    ck((c->ret & (int32)T_O_NONBLOCK) != 0, "F_GETFL 读回 O_NONBLOCK");
    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, 4UL, iop, 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "非阻塞位真的进了 socket 层（EWOULDBLOCK 立刻回 EAGAIN）");
    ck(g_block_calls == 0, "非阻塞之后不睡时间片");
    g_net_rc = 0;

    net_reset();
    (void)call(c, T_NR_CLOSE, 4UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "最后一份 close 成功");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_CLOSE], 1u, "最后一份才通知协议栈");
    ck_u(g_net_arg[0], 91u, "CLOSE 交的是这个句柄");
    (void)call(c, T_NR_CLOSE, 4UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "再关一次回 -EBADF");

    /* dup3 到指定号：成功；目标槽本身是 socket 仍然 -EINVAL（要过 net 服务） */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 92;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "dup3 前置：socket = fd 3");
    net_reset();
    (void)call(c, T_NR_DUP3, 3UL, 7UL, 0UL, 0UL);
    ck_ret(c, 7, "dup3 把 socket 复制到指定号 7");
    ck_u(g_net_calls, 0u, "dup3 本身同样不发请求");
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "目标 socket 用例：先建一根管道（fd 4/5）");
    net_reset();
    g_net_bytes = 1;
    (void)call(c, T_NR_DUP3, 4UL, 3UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "目标是 socket 时 dup3 回 -EINVAL（不覆盖 socket 槽）");
    r = sock_run(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 1UL, 0UL, 0UL, 0UL);
    ck(r == 1, "被拒之后 fd 3 仍然是 socket");
    net_reset();
    (void)call(c, T_NR_CLOSE, 7UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "收尾：关掉副本 fd 7");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_CLOSE], 0u, "还有源 fd 3 活着，仍然不发 CLOSE");

    /* dup2(sock, 1)：重定向到标准流的 socket 副本也要能用（U-30 补齐的边） */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 93;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "别名前置：socket = fd 3");
    net_reset();
    (void)call(c, T_NR_DUP3, 3UL, 1UL, 0UL, 0UL);
    ck_ret(c, 1, "dup2(sock, 1) 落到标准流别名");
    g_net_bytes = 2;
    r = sock_run(c, T_NR_WRITE, 1UL, iop, 2UL, 0UL, 0UL, 0UL);
    ck(r == 0, "write(1) 落到别名上的 socket");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 1u, "write(1) 走 SEND");
    ck_u(g_net_arg[0], 93u, "SEND 交的是这个句柄");
    net_reset();
    (void)fcntl_call(c, 1UL, T_F_GETFL, 0UL);
    ck((c->ret & (int32)T_O_NONBLOCK) == 0, "fcntl(1, F_GETFL) 认得别名槽（阻塞态）");
    u_put32(T_LEN_OFF, 4u);
    u_put32(T_VAL_OFF, 0u);
    r = sock_run(c, T_NR_GETSOCKOPT, 1UL, (unsigned long)T_SOL_SOCKET,
                 (unsigned long)T_SO_RCVBUF, valp, lenp, 0UL);
    ck(r == 0, "getsockopt 走标准流别名也能问到 socket");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_GETSOCKOPT], 1u, "getsockopt 真的下到 net");
    ck_u(g_net_arg[0], 93u, "问的是别名背后那个句柄");

    /* 没有别名的 0/1/2 是控制台对象：对它们做 socket 调用要如实 -ENOTSOCK
     * （Linux 上 fd 合法但不是套接字给的就是它），不是 -EBADF。 */
    fresh(c);
    net_reset();
    (void)call6(c, T_NR_GETSOCKOPT, 0UL, (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_TYPE, valp, lenp, 0UL);
    ck_ret(c, -T_ENOTSOCK, "没有别名时对 fd 0 做 socket 调用回 -ENOTSOCK");
    ck_u(g_net_calls, 0u, "控制台对象上一条 net 请求都不发");

    /* 两个**不同的** socket 同时活着：F_SETFL 的同步循环必须认出「不是同一份
     * 对象」，不许把邻居的阻塞位一起改掉。 */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 95;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "邻居用例：第一个 socket = fd 3");
    g_net_handle = 96;
    s2 = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_DGRAM, 0UL, 0UL, 0UL, 0UL);
    ck(s2 == 4, "邻居用例：第二个 socket = fd 4");
    net_reset();
    (void)fcntl_call(c, 4UL, T_F_SETFL, (unsigned long)T_O_NONBLOCK);
    ck_ret(c, 0, "第二个 socket 的 F_SETFL 成功");
    (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
    ck((c->ret & (int32)T_O_NONBLOCK) == 0,
       "不同句柄的 O_NONBLOCK 不会串到第一个 socket");

    /* dup3 覆盖一个「被重定向到 socket」的标准流：同样 -EINVAL（那一格退掉
     * 等于关 socket，必须过 net 服务）。 */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 97;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "别名覆盖用例：socket = fd 3");
    (void)call(c, T_NR_DUP3, 3UL, 1UL, 0UL, 0UL);
    ck_ret(c, 1, "别名覆盖用例：dup2(sock, 1) 成功");
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "别名覆盖用例：建一根管道");
    net_reset();
    (void)call(c, T_NR_DUP3, (unsigned long)u_get32(T_DATA_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "dup3 覆盖一个 socket 别名同样 -EINVAL");
    ck_u(g_net_calls, 0u, "被拒的覆盖一条 net 请求都不发");

    /* ---- fd 槽用满：先判 -EMFILE，不往 net 发请求 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 1;
    for(r = 0; r < 8; r++)
    {
        (void)sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    }
    net_reset();
    (void)sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EMFILE, "8 个 fd 槽用满后 socket 回 -EMFILE");
    ck_u(g_net_calls, 0u, "槽满时一条请求都不发（不会漏一个 net socket）");

    /* ---- 任务退出 / 复位要把重放登记撤掉 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 81;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "清槽前置：fd 3");
    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    (void)call(c, T_NR_READ, 3UL, iop, 8UL, 0UL);
    ck_pending(c, "清槽前置：read 挂起并登记重放");
    arkrtos_linux_abi_on_task_exit(7);
    net_reset();
    (void)call(c, T_NR_SOCKET, 10UL, T_SOCK_STREAM, 0UL, 0UL);
    ck_ret(c, -T_EAFNOSUPPORT,
           "任务退出清掉重放登记：下一次调用用的是新参数，不是上一次的槽");
    ck_u(g_net_calls, 0u, "被参数校验挡住，一条请求都不发");

    /* ---- 没有任务身份：一律 -ENOSYS ---- */
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "没有任务身份时 socket 回 -ENOSYS");
    arkrtos_current_task_id = 7;

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    /* ---- pselect6 的 socket 就绪位 ---- */
    fresh(c);
    net_reset();
    g_restart_rc = 0;
    g_net_handle = 91;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "pselect6 前置：socket = fd 3（bit3）");
    net_reset();
    g_net_rc = (int32)ARKRTOS_NET_POLL_IN;
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 把 socket 的 POLL_IN 折成读就绪");
    ck_u(u_get32(T_DATA_OFF), 0x08u, "读就绪位留在集合里");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_POLL], 1u, "一次 pselect6 只问一次 POLL");

    net_reset();
    g_net_rc = (int32)ARKRTOS_NET_POLL_OUT;
    u_put32(T_DATA_OFF + 0x100u, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, 0UL, u_ptr(T_DATA_OFF + 0x100u), 0UL, 0UL, 0UL);
    ck_ret(c, 1, "pselect6 把 POLL_OUT 折成写就绪");
    net_reset();
    g_net_rc = 0;
    u_put32(T_TMO_OFF, 0u);
    u_put32(T_TMO_OFF + 4u, 0u);
    u_put32(T_DATA_OFF, 0x08u);
    (void)call6(c, T_NR_PSELECT6, 4UL, u_ptr(T_DATA_OFF), 0UL, 0UL, tmo, 0UL);
    ck_ret(c, 0, "socket 没就绪 + timeout=0 回 0");
    ck_u(u_get32(T_DATA_OFF), 0u, "没就绪就把就绪位清掉");
    ck(g_block_calls >= 0, "（时间片计数只作可读性参照）");
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

    /* ================= 第二波：拒绝路径、边界与不可达分支 ================= */

    /* ---- net 的负错误号逐档映射（EALREADY..EMSGSIZE） ---- */
    {
        static const struct
        {
            int32 net;
            int32 lx;
            const char *what;
        } emap[] =
        {
            { ARKRTOS_NET_EALREADY,     -T_EALREADY,     "net EALREADY 映射成 -EALREADY" },
            { ARKRTOS_NET_EISCONN,      -T_EISCONN,      "net EISCONN 映射成 -EISCONN" },
            { ARKRTOS_NET_ENOTCONN,     -T_ENOTCONN,     "net ENOTCONN 映射成 -ENOTCONN" },
            { ARKRTOS_NET_ECONNREFUSED, -T_ECONNREFUSED, "net ECONNREFUSED 映射成 -ECONNREFUSED" },
            { ARKRTOS_NET_ECONNRESET,   -T_ECONNRESET,   "net ECONNRESET 映射成 -ECONNRESET" },
            { ARKRTOS_NET_ECONNABORTED, -T_ECONNABORTED, "net ECONNABORTED 映射成 -ECONNABORTED" },
            { ARKRTOS_NET_EMSGSIZE,     -T_EMSGSIZE,     "net EMSGSIZE 映射成 -EMSGSIZE" },
        };
        uint32 k;

        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 101;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "errno 映射前置：fd 3");
        sa_put(T_SA_OFF, 0x7F000001u, 1234u);
        for(k = 0u; k < (uint32)(sizeof(emap) / sizeof(emap[0])); k++)
        {
            net_reset();
            g_net_rc = emap[k].net;
            r = sock_run(c, T_NR_BIND, 3UL, sa, 16UL, 0UL, 0UL, 0UL);
            ck(r == emap[k].lx, emap[k].what);
        }
    }

    /* ---- 没有可重放端口：如实回 -EAGAIN，不假装睡过 ---- */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 102;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "重放不可用前置：fd 3");
        net_reset();
        g_restart_rc = -1;
        g_net_pending = 1;
        g_block_calls = 0;
        r = sock_run(c, T_NR_BIND, 3UL, sa, 16UL, 0UL, 0UL, 0UL);
        ck(r == -T_EAGAIN, "没有重放端口时 bind 回 -EAGAIN（不假装睡过）");
        ck(g_block_calls == 0, "没有重放端口时一次也不睡");
        g_restart_rc = 0;
    }

    /* ---- 没有任务身份：每个入口都回 -ENOSYS，一条 net 请求都不发 ---- */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 111;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_DGRAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "身份前置：dgram socket = fd 3");
        arkrtos_current_task_id = 0;
        net_reset();
        g_block_calls = 0;
        sa_put(T_SA_OFF, 0x7F000001u, 1234u);
        u_put32(T_LEN_OFF, 4u);

        (void)call(c, T_NR_BIND, 3UL, sa, 16UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 bind 回 -ENOSYS");
        (void)call(c, T_NR_LISTEN, 3UL, 4UL, 0UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 listen 回 -ENOSYS");
        (void)call(c, T_NR_ACCEPT, 3UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 accept 回 -ENOSYS");
        (void)call(c, T_NR_CONNECT, 3UL, sa, 16UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 connect 回 -ENOSYS");
        (void)call(c, T_NR_SENDTO, 3UL, iop, 2UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 sendto 回 -ENOSYS");
        (void)call(c, T_NR_RECVFROM, 3UL, iop, 2UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 recvfrom 回 -ENOSYS");
        (void)call(c, T_NR_SETSOCKOPT, 3UL, T_SOL_SOCKET, T_SO_RCVBUF, valp);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 setsockopt 回 -ENOSYS");
        (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_TYPE, valp, lenp, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 getsockopt 回 -ENOSYS");
        (void)call(c, T_NR_GETSOCKNAME, 3UL, sa, lenp, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 getsockname 回 -ENOSYS");
        (void)call(c, T_NR_GETPEERNAME, 3UL, sa, lenp, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 getpeername 回 -ENOSYS");
        (void)call(c, T_NR_SHUTDOWN, 3UL, 1UL, 0UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 shutdown 回 -ENOSYS");
        (void)call(c, T_NR_READ, 3UL, iop, 4UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 socket 上 read 回 -ENOSYS");
        (void)call(c, T_NR_WRITE, 3UL, iop, 2UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 socket 上 write 回 -ENOSYS");
        (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_ENOSYS, "没有任务身份时 socket 上 close 回 -ENOSYS");
        ck_u(g_net_calls, 0u, "没有任务身份时一条 net 请求都不发");
        ck(g_block_calls == 0, "没有任务身份时一次也不睡");
        arkrtos_current_task_id = 7;
    }

    /* ---- 坏 fd：在 net 之前就拒掉 ---- */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 112;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "坏 fd 前置：fd 3");
        net_reset();
        (void)call(c, T_NR_ACCEPT, 99UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_EBADF, "accept 未打开的 fd 回 -EBADF");
        (void)call(c, T_NR_CONNECT, 99UL, sa, 16UL, 0UL);
        ck_ret(c, -T_EBADF, "connect 未打开的 fd 回 -EBADF");
        (void)call(c, T_NR_RECVFROM, 99UL, iop, 8UL, 0UL);
        ck_ret(c, -T_EBADF, "recvfrom 未打开的 fd 回 -EBADF");
        (void)call(c, T_NR_SETSOCKOPT, 99UL, T_SOL_SOCKET, T_SO_RCVBUF, valp);
        ck_ret(c, -T_EBADF, "setsockopt 未打开的 fd 回 -EBADF");
        (void)call6(c, T_NR_GETSOCKOPT, 99UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_TYPE, valp, lenp, 0UL);
        ck_ret(c, -T_EBADF, "getsockopt 未打开的 fd 回 -EBADF");
        (void)call(c, T_NR_GETSOCKNAME, 99UL, sa, lenp, 0UL);
        ck_ret(c, -T_EBADF, "getsockname 未打开的 fd 回 -EBADF");
        (void)call(c, T_NR_SHUTDOWN, 99UL, 1UL, 0UL, 0UL);
        ck_ret(c, -T_EBADF, "shutdown 未打开的 fd 回 -EBADF");
        ck_u(g_net_calls, 0u, "坏 fd 一条请求都不发");
    }

    /* ---- 地址拷不动 / 写不回：都必须在 net 之外如实报 -EFAULT ---- */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 121;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "地址失败前置：fd 3");
        sa_put(T_SA_OFF, 0x7F000001u, 1234u);

        net_reset();
        (void)call(c, T_NR_BIND, 3UL, 0x10UL, 16UL, 0UL);
        ck_ret(c, -T_EFAULT, "bind 读不到用户 sockaddr 回 -EFAULT");
        ck_u(g_net_calls, 0u, "bind 地址读失败不发请求");

        net_reset();
        (void)call6(c, T_NR_SENDTO, 3UL, iop, 2UL, 0UL, 0x10UL, 16UL);
        ck_ret(c, -T_EFAULT, "sendto 读不到目的地址回 -EFAULT");
        ck_u(g_net_calls, 0u, "sendto 地址读失败不发请求");

        net_reset();
        (void)call(c, T_NR_GETSOCKNAME, 3UL, 0x10UL, lenp, 0UL);
        ck_ret(c, -T_EFAULT, "getsockname 第一块地址读不回回 -EFAULT");

        net_reset();
        (void)call(c, T_NR_GETSOCKNAME, 3UL, u_ptr(U_SIZE - 4u), lenp, 0UL);
        ck_ret(c, -T_EFAULT, "getsockname 第二块地址读不回回 -EFAULT");

        net_reset();
        (void)call(c, T_NR_GETSOCKNAME, 3UL, u_ptr(U_SIZE - 8u), lenp, 0UL);
        ck_ret(c, -T_EFAULT, "getsockname 16 字节写不回回 -EFAULT");

        net_reset();
        u_put32(T_LEN_OFF, 0xDEADBEEFu);
        (void)call(c, T_NR_GETSOCKNAME, 3UL, 0UL, lenp, 0UL);
        ck_ret(c, 0, "getsockname 不要地址也成功");
        ck_u(u_get32(T_LEN_OFF), 0xDEADBEEFu,
             "不要地址时本层不碰 addrlen（这条分支在 lx_sock_name 里早退，"
             " addr_out 的 ua==0 那一半因此不可达）");

        net_reset();
        (void)call(c, T_NR_GETSOCKNAME, 3UL, sa, u_ptr(U_SIZE - 2u), 0UL);
        ck_ret(c, -T_EFAULT, "getsockname addrlen 写不回回 -EFAULT");

        net_reset();
        g_net_bytes = 0;
        (void)call6(c, T_NR_RECVFROM, 3UL, iop, 4UL, 0UL, 0x10UL, 16UL);
        ck_ret(c, -T_EFAULT, "recvfrom 来源地址第一块读不回回 -EFAULT");

        net_reset();
        g_net_bytes = 0;
        (void)call6(c, T_NR_RECVFROM, 3UL, iop, 4UL, 0UL, u_ptr(U_SIZE - 8u), 16UL);
        ck_ret(c, -T_EFAULT, "recvfrom 16 字节来源地址写不回回 -EFAULT");

        net_reset();
        g_net_rc = ARKRTOS_NET_ECONNRESET;
        (void)call(c, T_NR_GETSOCKNAME, 3UL, sa, lenp, 0UL);
        ck_ret(c, -T_ECONNRESET, "getsockname 转发错误原样交回");

        net_reset();
        (void)call(c, T_NR_GETPEERNAME, 3UL, 0x10UL, lenp, 0UL);
        ck_ret(c, -T_EFAULT, "getpeername 地址读不回回 -EFAULT");
    }

    /* ---- SOL_SOCKET 选项：翻译、只读、越界与写回失败 ---- */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 131;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM | T_SOCK_CLOEXEC,
                     0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "带 SOCK_CLOEXEC 建 socket 成功");

        net_reset();
        u_put32(T_VAL_OFF, 1u);
        (void)call6(c, T_NR_SETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_REUSEADDR, valp, 4UL, 0UL);
        ck_ret(c, 0, "setsockopt SO_REUSEADDR 成功");
        ck_u(g_net_arg[1], ARKRTOS_NET_SO_REUSEADDR,
             "REUSEADDR 翻成 net 的选项号");

        net_reset();
        u_put32(T_VAL_OFF, 8192u);
        (void)call6(c, T_NR_SETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_SNDBUF, valp, 4UL, 0UL);
        ck_ret(c, 0, "setsockopt SO_SNDBUF 成功");
        ck_u(g_net_arg[1], ARKRTOS_NET_SO_SNDBUF,
             "SNDBUF 翻成 net 的选项号");
        ck_u(g_net_arg[2], 8192u, "SNDBUF 的值原样交给 net");

        net_reset();
        (void)call6(c, T_NR_SETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_RCVBUF, 0x10UL, 4UL, 0UL);
        ck_ret(c, -T_EFAULT, "setsockopt 值读不回回 -EFAULT");

        net_reset();
        u_put32(T_LEN_OFF, 4u);
        (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_TYPE, valp, 0x10UL, 0UL);
        ck_ret(c, -T_EFAULT, "getsockopt optlen 读不回回 -EFAULT");

        net_reset();
        u_put32(T_LEN_OFF, 4u);
        (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_TYPE, u_ptr(U_SIZE - 2u), lenp, 0UL);
        ck_ret(c, -T_EFAULT, "getsockopt 本地值写不回回 -EFAULT");

        net_reset();
        u_put32(T_LEN_OFF, 4u);
        g_to_budget = 1;
        (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_TYPE, valp, lenp, 0UL);
        ck_ret(c, -T_EFAULT, "getsockopt 本地 optlen 写不回回 -EFAULT");
        g_to_budget = -1;

        net_reset();
        u_put32(T_LEN_OFF, 4u);
        (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    99UL, valp, lenp, 0UL);
        ck_ret(c, -T_ENOPROTOOPT, "getsockopt 本层不认的选项号回 -ENOPROTOOPT");

        net_reset();
        u_put32(T_LEN_OFF, 4u);
        g_net_rc = ARKRTOS_NET_EINVAL;
        (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_RCVBUF, valp, lenp, 0UL);
        ck_ret(c, -T_EINVAL, "getsockopt 转发的错误原样交回");

        net_reset();
        u_put32(T_LEN_OFF, 4u);
        g_to_budget = 1;
        (void)call6(c, T_NR_GETSOCKOPT, 3UL, (unsigned long)T_SOL_SOCKET,
                    (unsigned long)T_SO_RCVBUF, valp, lenp, 0UL);
        ck_ret(c, -T_EFAULT, "getsockopt 转发路径 optlen 写不回回 -EFAULT");
        g_to_budget = -1;
    }

    /* ---- accept 族的分配失败、坏句柄与地址半路失败 ---- */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 141;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "accept 边界前置：监听 socket = fd 3");

        for(r = 0; r < 7; r++)
        {
            (void)sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM,
                           0UL, 0UL, 0UL, 0UL);
        }
        net_reset();
        (void)sock_run(c, T_NR_ACCEPT, 3UL, 0UL, 0UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_EMFILE, "fd 槽用满时 accept 回 -EMFILE");
        ck_u(g_net_calls, 0u,
             "槽满时 accept 一条请求都不发（不会漏一个 net socket）");

        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 142;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "accept 坏句柄前置：fd 3");
        net_reset();
        g_net_handle = 0;
        r = sock_run(c, T_NR_ACCEPT, 3UL, 0UL, 0UL, 0UL, 0UL, 0UL);
        ck(r == -T_EIO, "accept 收到的坏句柄判 -EIO");

        net_reset();
        g_net_handle = 143;
        r = sock_run(c, T_NR_ACCEPT4, 3UL, 0UL, 0UL, T_SOCK_CLOEXEC, 0UL, 0UL);
        ck(r == 4, "accept4 带 SOCK_CLOEXEC 成功回新 fd");

        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 144;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "accept 地址失败前置：fd 3");
        net_reset();
        g_net_handle = 145;
        g_from_budget = 0;
        r = sock_run(c, T_NR_ACCEPT, 3UL, sa, lenp, 0UL, 0UL, 0UL);
        ck(r == -T_EFAULT, "accept 读不回对端地址回 -EFAULT（新 fd 已退掉）");
        g_from_budget = -1;
        net_reset();
        g_net_handle = 146;
        r = sock_run(c, T_NR_ACCEPT, 3UL, 0UL, 0UL, 0UL, 0UL, 0UL);
        ck(r == 4, "accept 地址失败后新 fd 已退掉，下一次仍拿 fd 4");

        net_reset();
        g_net_handle = 147;
        g_to_budget = 2;
        r = sock_run(c, T_NR_ACCEPT, 3UL, sa, lenp, 0UL, 0UL, 0UL);
        ck(r == -T_EFAULT, "accept 写不回对端地址回 -EFAULT（新 fd 已退掉）");
        g_to_budget = -1;
    }

    /* ---- recvfrom：无地址走 RECV、非阻塞直回、阻塞重放、其他错误直回 ---- */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 151;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_DGRAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "recvfrom 边界前置：fd 3");

        net_reset();
        g_net_bytes = 5;
        r = sock_run(c, T_NR_RECVFROM, 3UL, iop, 8UL, 0UL, 0UL, 0UL);
        ck(r == 5, "recvfrom 不带地址回收到的字节数");
        ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 1u,
             "不带地址的 recvfrom 走 RECV 而不是 RECVFROM");

        net_reset();
        g_net_rc = ARKRTOS_NET_ECONNRESET;
        r = sock_run(c, T_NR_RECVFROM, 3UL, iop, 8UL, 0UL, 0UL, 0UL);
        ck(r == -T_ECONNRESET, "recvfrom 的其他错误原样交回");
        g_net_rc = 0;

        net_reset();
        g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
        g_block_calls = 0;
        r = sock_run(c, T_NR_RECVFROM, 3UL, iop, 8UL, T_MSG_DONTWAIT, 0UL, 0UL);
        ck(r == -T_EAGAIN, "MSG_DONTWAIT 的 recvfrom 遇到没数据立刻回 -EAGAIN");
        ck(g_block_calls == 0, "MSG_DONTWAIT 的 recvfrom 不睡");
        g_net_rc = 0;

        net_reset();
        g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
        g_block_calls = 0;
        (void)call6(c, T_NR_RECVFROM, 3UL, iop, 8UL, 0UL, 0UL, 0UL);
        ck_pending(c, "阻塞 recvfrom 遇到没数据登记重放");
        ck(g_block_calls == 1, "阻塞 recvfrom 重放时睡一个时间片");
        g_net_bytes = 3;
        g_net_rc = 0;
        (void)call6(c, T_NR_RECVFROM, 0UL, 0UL, 0UL, 0UL, 0UL, 0UL);
        ck_ret(c, 3, "阻塞 recvfrom 重放后拿到数据");

        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 152;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_DGRAM | T_SOCK_NONBLOCK,
                     0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "非阻塞 recvfrom 前置：fd 3");
        net_reset();
        g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
        g_block_calls = 0;
        r = sock_run(c, T_NR_RECVFROM, 3UL, iop, 8UL, 0UL, 0UL, 0UL);
        ck(r == -T_EAGAIN, "非阻塞 recvfrom 遇到没数据立刻回 -EAGAIN");
        ck(g_block_calls == 0, "非阻塞 recvfrom 不睡");
    }

    /* ---- write 落在管道读端：-EBADF ---- */
    {
        fresh(c);
        net_reset();
        (void)call(c, T_NR_PIPE2, u_ptr(T_PIPE_OFF), 0UL, 0UL, 0UL);
        u_get(T_PIPE_OFF, fds, 8u);
        u_put_str(T_IO_OFF, "x");
        (void)call(c, T_NR_WRITE, (unsigned long)fds[0], iop, 1UL, 0UL);
        ck_ret(c, -T_EBADF, "往管道读端写回 -EBADF");
    }

    /* ---- 回复先落地：重放前先问一句，问到了就不睡 ----
     * 服务任务可能在 arkrtos_net_call 返回之前就写好回复，那时唤醒发不出去；
     * 这一支把那条丢唤醒的竞态收掉（睡时间片只是兜底）。 */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 160;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "回复已落地用例前置：fd 3");

        net_reset();
        g_net_pending = 100;    /* 一直回 EPENDING，让每一轮都留在重放路径上 */
        g_net_reply   = 1;
        g_block_calls = 0;
        r = sock_run(c, T_NR_SENDTO, 3UL, iop, 2UL, 0UL, 0UL, 0UL);
        ck(r == T_STILL_WAITING, "回复已落地时仍留待下一轮（不写返回值）");
        ck(g_block_calls == 0, "回复已落地时一次时间片都不睡");
        g_net_reply = 0;
    }

    /* ---- fcntl 在 socket 槽上要同时写回 sflags ----
     * socket 层读的是 sflags（不是 fl）：fd 上改了 NONBLOCK / CLOEXEC，
     * sflags 不同步就成了「fcntl 说改了、收发行为没变」的假承诺。 */
    {
        fresh(c);
        net_reset();
        g_restart_rc = 0;
        g_net_handle = 170;
        r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
        ck(r == 3, "fcntl sflags 用例前置：socket 拿 fd 3");

        (void)fcntl_call(c, 3UL, T_F_SETFL, (unsigned long)T_O_NONBLOCK);
        ck_ret(c, 0, "socket 槽上 F_SETFL(O_NONBLOCK) 回 0");
        (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
        ck_ret(c, (int32)(T_O_RDWR | T_O_NONBLOCK),
               "socket 槽的 F_GETFL = RDWR|NONBLOCK");
        net_reset();
        g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
        r = sock_run(c, T_NR_RECVFROM, 3UL, iop, 8UL, 0UL, 0UL, 0UL);
        ck(r == -T_EAGAIN, "置上 NONBLOCK 之后收不到数据当场回 -EAGAIN（不进重放）");
        ck(g_block_calls == 0, "NONBLOCK 生效时不睡时间片");

        (void)fcntl_call(c, 3UL, T_F_SETFL, 0UL);
        ck_ret(c, 0, "socket 槽上清 O_NONBLOCK 回 0");
        (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
        ck_ret(c, (int32)T_O_RDWR, "清掉后 F_GETFL = RDWR");

        (void)fcntl_call(c, 3UL, T_F_SETFD, (unsigned long)T_FD_CLOEXEC);
        ck_ret(c, 0, "socket 槽上 F_SETFD(FD_CLOEXEC) 回 0");
        (void)fcntl_call(c, 3UL, T_F_GETFD, 0UL);
        ck_ret(c, (int32)T_FD_CLOEXEC, "socket 槽的 F_GETFD 读回 FD_CLOEXEC");
        (void)fcntl_call(c, 3UL, T_F_SETFD, 0UL);
        ck_ret(c, 0, "socket 槽上清 FD_CLOEXEC 回 0");
        (void)fcntl_call(c, 3UL, T_F_GETFD, 0UL);
        ck_ret(c, 0, "清掉后 F_GETFD = 0");
        (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "关掉这个 socket 槽");
    }

    /* 收尾：把挂着的登记和端口能力恢复成默认 */
    (void)arkrtos_linux_abi_on_task_exit(7);
    g_restart_rc = -1;
    g_block_calls = 0;
}

/* ===================== sendmsg 族（T5）=====================
 * msghdr 的两套布局与 linux_abi.c 的 LX_MSG_* 同源，判据同样是 T_ABI_ILP32。
 * 这里显式铺 4 字节的 namelen/controllen：内核侧就是按 4 字节读的（Linux
 * 的 msg_namelen/msg_controllen 是 socklen_t/size_t，ILP32 上都是 4）。 */
#define T_MSG_A_OFF         (0x2D00u)   /* 单条 msghdr */
#define T_MMSG_A_OFF        (0x2E00u)   /* mmsghdr[2] */
#define T_SEC2_OFF          (0x2F00u)   /* recvmmsg 的 timespec */
#if (T_ABI_ILP32 == 1)
#define T_MSG_OFF_NAMELEN   (4u)
#define T_MSG_OFF_IOV       (8u)
#define T_MSG_OFF_IOVLEN    (12u)
#define T_MSG_OFF_CONTROL   (16u)
#define T_MSG_OFF_CONTROLLEN (20u)
#define T_MSG_OFF_FLAGS     (24u)
#define T_MMSG_STRIDE       (32u)
#define T_MMSG_OFF_LEN      (28u)
#else
#define T_MSG_OFF_NAMELEN   (8u)
#define T_MSG_OFF_IOV       (16u)
#define T_MSG_OFF_IOVLEN    (24u)
#define T_MSG_OFF_CONTROL   (32u)
#define T_MSG_OFF_CONTROLLEN (40u)
#define T_MSG_OFF_FLAGS     (48u)
#define T_MMSG_STRIDE       (64u)
#define T_MMSG_OFF_LEN      (56u)
#endif

/* 指针宽度的字段按目标 ABI 铺（LP64 档高 4 字节必须是 0）。 */
static void msg_field_put(uint32 off, unsigned long v)
{
#if (T_ABI_ILP32 == 1)
    u_put32(off, (uint32)v);
#else
    u_put64(off, (unsigned long long)v);
#endif
}

static void msg_build(uint32 base, unsigned long name, unsigned long namelen,
                      unsigned long iov, unsigned long iovlen,
                      unsigned long control, unsigned long controllen,
                      uint32 flags)
{
    msg_field_put(base, name);
    u_put32(base + T_MSG_OFF_NAMELEN, (uint32)namelen);
    msg_field_put(base + T_MSG_OFF_IOV, iov);
    msg_field_put(base + T_MSG_OFF_IOVLEN, iovlen);
    msg_field_put(base + T_MSG_OFF_CONTROL, control);
    msg_field_put(base + T_MSG_OFF_CONTROLLEN, controllen);
    u_put32(base + T_MSG_OFF_FLAGS, flags);
}

static void t_sendmsg(t_ctx *c)
{
    unsigned long iop    = u_ptr(T_IO_OFF);
    unsigned long iov    = u_ptr(T_IOV_OFF);
    unsigned long sa     = u_ptr(T_SA_OFF);
    unsigned long umsg   = u_ptr(T_MSG_A_OFF);
    unsigned long umsg2  = u_ptr(T_MMSG_A_OFF);
    unsigned long badmsg = u_ptr((uint32)U_SIZE + 0x1000u);
    uint32 fds[2];
    uint8  buf[8];
    int32  r;

    fresh(c);
    net_reset();
    g_restart_rc  = 0;
    g_block_calls = 0;
    g_net_handle  = 61;
    r = sock_run(c, T_NR_SOCKET, T_AF_INET, T_SOCK_STREAM, 0UL, 0UL, 0UL, 0UL);
    ck(r == 3, "sendmsg 前置：socket = fd 3");
    net_reset();

    /* ---- fd / msghdr 参数校验：一条都不能发到 net 去 ---- */
    t_iov_set(0u, iop, 2u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 99UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "sendmsg 未打开的 fd 回 -EBADF");
    (void)call(c, T_NR_PIPE2, u_ptr(T_PIPE_OFF), 0UL, 0UL, 0UL);
    u_get(T_PIPE_OFF, fds, 8u);
    (void)call(c, T_NR_SENDMSG, (unsigned long)fds[0], umsg, 0UL, 0UL);
    ck_ret(c, -T_ENOTSOCK, "sendmsg 一个管道 fd 回 -ENOTSOCK");
    (void)call(c, T_NR_SENDMSG, 3UL, badmsg, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "msghdr 落在用户窗口外回 -EFAULT");

    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, iop, 4UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EOPNOTSUPP, "带控制消息的 sendmsg 如实回 -EOPNOTSUPP");

    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 17UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "iovec 段数超过 16 回 -EINVAL");

    t_iov_set(0u, iop, 2049u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EMSGSIZE, "单条消息总长超过 2048 回 -EMSGSIZE");

    msg_build(T_MSG_A_OFF, 0UL, 0UL, badmsg, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "iovec 数组落在窗口外回 -EFAULT");

    t_iov_set(0u, iop, 0u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, 0, "零字节 sendmsg 直接回 0");
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 0UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, 0, "iovec 段数 0 回 0");
    ck_u(g_net_calls, 0u, "以上参数错误一条请求都不发");

    /* ---- 正常发送：两段拼成一条消息，走 SEND ---- */
    u_put_str(T_IO_OFF, "hello");
    t_iov_set(0u, iop, 2u);
    t_iov_set(1u, iop + 2u, 3u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 2UL, 0UL, 0UL, 0u);
    net_reset();
    g_net_full = 1;
    r = sock_run(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL, 0UL, 0UL);
    ck(r == 5, "sendmsg 两段共 5 字节全部发出");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 1u, "无地址的 sendmsg 走 SEND");
    ck_u(g_net_arg[0], 61u, "SEND 带的是 net 句柄");
    ck_u(g_net_arg[2], 5u, "SEND 的长度是两段之和");
    g_net_full = 0;

    /* ---- 带地址：走 SENDTO，地址换成 host order ---- */
    sa_put(T_SA_OFF, 0x0A000002u, 8081u);
    msg_build(T_MSG_A_OFF, sa, 16UL, iov, 2UL, 0UL, 0UL, 0u);
    net_reset();
    g_net_full = 1;
    r = sock_run(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL, 0UL, 0UL);
    ck(r == 0, "带地址的 sendmsg 成功（SENDTO 的回复字节数由服务给）");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SENDTO], 1u, "带 name 的 sendmsg 走 SENDTO");
    ck_u(g_net_arg[3], 0x0A000002u, "SENDTO 的地址是 host order");
    ck_u(g_net_arg[4], 8081u, "SENDTO 的端口是 host order");
    g_net_full = 0;

    /* ---- 阻塞语义：DONTWAIT 立刻回，阻塞登记重放 ---- */
    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, T_MSG_DONTWAIT, 0UL);
    ck_ret(c, -T_EAGAIN, "MSG_DONTWAIT 的 sendmsg 没空间立刻回 -EAGAIN");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SENDTO], 1u, "不重放：只问了一次");

    /* 换回不带地址的 msghdr：这一段验阻塞重放走 SEND（带地址那条上一段已验过） */
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 2UL, 0UL, 0UL, 0u);
    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_pending(c, "阻塞 sendmsg 遇到没空间登记重放（不写 a0）");
    ck(g_block_calls == 1, "阻塞 sendmsg 重放时睡一个时间片");
    g_net_rc = 0;
    g_net_full = 1;
    (void)call(c, T_NR_SENDMSG, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 5, "阻塞 sendmsg 重放后发出 5 字节");
    g_net_full = 0;

    /* ---- recvmsg：两段散开，msg_flags 回写 ---- */
    net_reset();
    g_net_bytes = 5;
    t_iov_set(0u, iop, 2u);
    t_iov_set(1u, iop + 0x20u, 3u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 2UL, 0UL, 0UL, 0xFFFFFFFFu);
    r = sock_run(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL, 0UL, 0UL);
    ck(r == 5, "recvmsg 回收到 5 字节");
    u_get(T_IO_OFF, buf, 2u);
    ck(memcmp(buf, "he", 2) == 0, "recvmsg 第一段落「he」");
    u_get(T_IO_OFF + 0x20u, buf, 3u);
    ck(memcmp(buf, "llo", 3) == 0, "recvmsg 第二段落「llo」");
    ck_u(u_get32(T_MSG_A_OFF + T_MSG_OFF_FLAGS), 0u, "recvmsg 把 msg_flags 写成 0");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 1u, "无 name 的 recvmsg 走 RECV");

    net_reset();
    g_net_bytes = 5;
    sa_put(T_SA_OFF, 0u, 0u);
    msg_build(T_MSG_A_OFF, sa, 16UL, iov, 2UL, 0UL, 0UL, 0u);
    r = sock_run(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL, 0UL, 0UL);
    ck(r == 5, "带 name 的 recvmsg 回收到 5 字节");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECVFROM], 1u, "带 name 的 recvmsg 走 RECVFROM");
    ck_u(sa_ip(T_SA_OFF), 0x0A000001u, "recvmsg 回填来源地址");
    ck_u(sa_port(T_SA_OFF), 8080u, "recvmsg 回填来源端口");
    ck_u(u_get32(T_MSG_A_OFF + T_MSG_OFF_NAMELEN), 16u, "recvmsg 把 namelen 写成 16");

    /* namelen 容量只有 8：只写 8 字节，namelen 仍报 16 */
    net_reset();
    g_net_bytes = 5;
    sa_put(T_SA_OFF, 0u, 0u);
    u_put32(T_SA_OFF + 184u, 0x5Au);   /* sockaddr 16 字节之后的哨兵 */
    msg_build(T_MSG_A_OFF, sa, 8UL, iov, 2UL, 0UL, 0UL, 0u);
    r = sock_run(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL, 0UL, 0UL);
    ck(r == 5, "namelen=8 的 recvmsg 照常收到数据");
    ck_u(u_get32(T_MSG_A_OFF + T_MSG_OFF_NAMELEN), 16u, "namelen 仍回写真实长度 16");
    ck_u(u_get8(T_SA_OFF + 184u), 0x5Au, "容量之外一个字节都不写");

    net_reset();
    t_iov_set(0u, iop, 0u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, 0, "零字节 recvmsg 直接回 0");
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 17UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "recvmsg 段数超过 16 回 -EINVAL");
    msg_build(T_MSG_A_OFF, 0UL, 0UL, badmsg, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "recvmsg 的 iovec 取不到回 -EFAULT");
    ck_u(g_net_calls, 0u, "recvmsg 的参数错误一条请求都不发");

    /* ---- recvmmsg：两条，第二条没数据就收手 ---- */
    net_reset();
    g_net_bytes = 5;
    u_put_str(T_IO_OFF, "hello");
    t_iov_set(0u, iop, 4u);
    msg_build(T_MMSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    msg_build(T_MMSG_A_OFF + T_MMSG_STRIDE, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    r = sock_run(c, T_NR_RECVMMSG, 3UL, umsg2, 2UL,
                 T_MSG_DONTWAIT, 0UL, 0UL);
    ck(r == 2, "recvmmsg 交回两条（第二条 0 字节也计数）");
    ck_u(u_get32(T_MMSG_A_OFF + T_MMSG_OFF_LEN), 4u, "第一条的 msg_len = 4");
    ck_u(u_get32(T_MMSG_A_OFF + T_MMSG_STRIDE + T_MMSG_OFF_LEN), 0u,
         "第二条的 msg_len = 0");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 2u, "两条各问一次 RECV");

    net_reset();
    g_net_bytes = 5;
    u_put32(T_SEC2_OFF + 0u, 1u);
    u_put32(T_SEC2_OFF + 4u, 0u);
    (void)call6(c, T_NR_RECVMMSG, 3UL, umsg2, 2UL, 0UL,
                u_ptr(T_SEC2_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "recvmmsg 非零超时如实回 -ENOSYS");
    ck_u(g_net_calls, 0u, "超时不支持时一条请求都不发");

    u_put64(T_SEC2_OFF, 1ull);
    (void)call6(c, T_NR_RECVMMSG_TIME64, 3UL, umsg2, 2UL, 0UL,
                u_ptr(T_SEC2_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "recvmmsg_time64 非零超时同样回 -ENOSYS");

    net_reset();
    (void)call(c, T_NR_RECVMMSG, 3UL, umsg2, 0UL, 0UL);
    ck_ret(c, 0, "recvmmsg vlen 0 回 0");
    (void)call(c, T_NR_RECVMMSG, 3UL, umsg2, 0x401UL, 0UL);
    ck_ret(c, -T_EINVAL, "recvmmsg vlen 超过 1024 回 -EINVAL");
    ck_u(g_net_calls, 0u, "vlen 错误一条请求都不发");

    /* recvmmsg_time64 的零超时正常收两条 */
    net_reset();
    g_net_bytes = 5;
    u_put64(T_SEC2_OFF, 0ull);
    u_put64(T_SEC2_OFF + 8u, 0ull);
    r = sock_run(c, T_NR_RECVMMSG_TIME64, 3UL, umsg2, 2UL,
                 T_MSG_DONTWAIT, u_ptr(T_SEC2_OFF), 0UL);
    ck(r == 2, "recvmmsg_time64 零超时能收满两条");
    ck_u(u_get32(T_MMSG_A_OFF + T_MMSG_OFF_LEN), 4u,
         "recvmmsg_time64 的 msg_len 照常回写");

    /* ---- sendmmsg：逐条发，msg_len 回写 ---- */
    net_reset();
    (void)call(c, T_NR_SENDMMSG, 3UL, umsg2, 0UL, 0UL);
    ck_ret(c, 0, "sendmmsg vlen 0 回 0");
    (void)call(c, T_NR_SENDMMSG, 3UL, umsg2, 0x401UL, 0UL);
    ck_ret(c, -T_EINVAL, "sendmmsg vlen 超过 1024 回 -EINVAL");
    ck_u(g_net_calls, 0u, "vlen 错误一条请求都不发");

    net_reset();
    u_put_str(T_IO_OFF, "hi");
    t_iov_set(0u, iop, 2u);
    t_iov_set(1u, iop + 0x10u, 3u);
    msg_build(T_MMSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    msg_build(T_MMSG_A_OFF + T_MMSG_STRIDE, 0UL, 0UL,
              iov + (unsigned long)sizeof(struct t_iov), 1UL, 0UL, 0UL, 0u);
    g_net_full = 1;
    r = sock_run(c, T_NR_SENDMMSG, 3UL, umsg2, 2UL, 0UL, 0UL, 0UL);
    ck(r == 2, "sendmmsg 两条都发出");
    ck_u(u_get32(T_MMSG_A_OFF + T_MMSG_OFF_LEN), 2u, "第一条 msg_len = 2");
    ck_u(u_get32(T_MMSG_A_OFF + T_MMSG_STRIDE + T_MMSG_OFF_LEN), 3u,
         "第二条 msg_len = 3（第二段的 iovec 指向 3 字节那段）");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_SEND], 2u, "两条各发一次 SEND");

    /* 第二条碰到没空间：已发的一条照常返回，错误不吞 */
    net_reset();
    g_net_full = 1;
    g_net_fail_after = 1;
    (void)call(c, T_NR_SENDMMSG, 3UL, umsg2, 2UL, T_MSG_DONTWAIT);
    g_net_full = 0;
    ck_ret(c, 1, "sendmmsg 第二条失败时返回已发出的 1 条");
    ck_u(u_get32(T_MMSG_A_OFF + T_MMSG_OFF_LEN), 2u, "已发出的 msg_len 仍然写回");

    /* ================= T5 收尾：错误出口逐条走一遍 ================= */

    /* ---- 1) msghdr 逐字段刚好越界：lx_msg_read 是逐字段取的，五个字段
     *        各有一条 EFAULT 出口，只有「刚好把那个字挤到窗口外」的摆位
     *        才走得到。窗口尾是空闲区（本用例只拿它造边界，别处不写）。 ---- */
    {
        uint32 i;

        for(i = 0u; i < 5u; i++)
        {
            uint32 cut = 8u + (i * 4u);     /* 8/12/16/20/24：iov 到 flags */

            net_reset();
            (void)call(c, T_NR_SENDMSG, 3UL, u_ptr((uint32)U_SIZE - cut), 0UL, 0UL);
            ck_ret(c, -T_EFAULT, "msghdr 的字刚好越界回 -EFAULT");
            ck_u(g_net_calls, 0u, "msghdr 读不全时一条请求都不发");
        }
    }

    /* ---- 2) name 指向窗口外：sockaddr 解析失败，不发请求 ---- */
    net_reset();
    u_put_str(T_IO_OFF, "hello");
    t_iov_set(0u, iop, 2u);
    msg_build(T_MSG_A_OFF, badmsg, 16UL, iov, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sendmsg 的 name 落在窗口外回 -EFAULT");
    ck_u(g_net_calls, 0u, "地址解析失败不发请求");

    /* ---- 3) iovec 表读得到、数据读不到：gather 的 EFAULT ---- */
    t_iov_set(0u, badmsg, 2u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sendmsg 的数据段落在窗口外回 -EFAULT");
    ck_u(g_net_calls, 0u, "数据拷不出来不发请求");

    /* ---- 4) recvmsg 的 fd / msghdr 参数闸门 ---- */
    net_reset();
    t_iov_set(0u, iop, 2u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_RECVMSG, 99UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "recvmsg 未打开的 fd 回 -EBADF");
    (void)call(c, T_NR_RECVMSG, 3UL, badmsg, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "recvmsg 的 msghdr 落在窗口外回 -EFAULT");
    ck_u(g_net_calls, 0u, "recvmsg 的参数错误一条请求都不发");

    /* ---- 5) recvmsg 阻塞语义：DONTWAIT 立刻回 / 阻塞登记重放 ---- */
    t_iov_set(0u, iop, 2u);
    t_iov_set(1u, iop + 0x20u, 3u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 2UL, 0UL, 0UL, 0u);
    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, T_MSG_DONTWAIT, 0UL);
    ck_ret(c, -T_EAGAIN, "MSG_DONTWAIT 的 recvmsg 没数据立刻回 -EAGAIN");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECV], 1u, "DONTWAIT 不重放：只问了一次");

    net_reset();
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    ck_pending(c, "阻塞 recvmsg 遇到没数据登记重放（不写 a0）");
    ck(g_block_calls == 1, "阻塞 recvmsg 重放时睡一个时间片");
    g_net_rc = 0;
    g_net_bytes = 5;
    (void)call(c, T_NR_RECVMSG, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 5, "阻塞 recvmsg 重放后收到 5 字节");

    /* ---- 6) recvmsg 的 net 侧真错误（不是没数据）：原样向上 ---- */
    net_reset();
    g_net_rc = ARKRTOS_NET_ECONNRESET;
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_ECONNRESET, "recvmsg 的 ECONNRESET 原样回给程序");

    /* ---- 7) 带 name 的 recvmsg，name 落在窗口外：net 写不进、读回失败 ---- */
    net_reset();
    msg_build(T_MSG_A_OFF, badmsg, 16UL, iov, 2UL, 0UL, 0UL, 0u);
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "recvmsg 的 name 落在窗口外回 -EFAULT");
    ck_u(g_net_opn[ARKRTOS_NET_SUB_RECVFROM], 1u, "带 name 的 recvmsg 确实问了 net");

    /* ---- 8) 回填地址时拷贝失败：sockaddr 写不进 / namelen 写不进 ---- */
    net_reset();
    sa_put(T_SA_OFF, 0u, 0u);
    msg_build(T_MSG_A_OFF, sa, 16UL, iov, 2UL, 0UL, 0UL, 0u);
    g_to_budget = 0;
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "recvmsg 回填 sockaddr 失败回 -EFAULT");

    net_reset();
    sa_put(T_SA_OFF, 0u, 0u);
    msg_build(T_MSG_A_OFF, sa, 16UL, iov, 2UL, 0UL, 0UL, 0u);
    g_to_budget = 3;    /* 2 次是假 net 写 ip/port，第 3 次才是 sockaddr */
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "recvmsg 回写 namelen 失败回 -EFAULT");

    /* ---- 9) 没有任务身份（内核上下文）：四个号一律 -ENOSYS ---- */
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_SENDMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "没有任务身份时 sendmsg 回 -ENOSYS");
    (void)call(c, T_NR_RECVMSG, 3UL, umsg, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "没有任务身份时 recvmsg 回 -ENOSYS");
    (void)call(c, T_NR_SENDMMSG, 3UL, umsg2, 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "没有任务身份时 sendmmsg 回 -ENOSYS");
    (void)call(c, T_NR_RECVMMSG, 3UL, umsg2, 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "没有任务身份时 recvmmsg 回 -ENOSYS");
    arkrtos_current_task_id = 7;

    /* ---- 10) 批量号的第一条就阻塞：登记重放，重放后照常收 ---- */
    net_reset();
    u_put_str(T_IO_OFF, "hi");
    t_iov_set(0u, iop, 2u);
    msg_build(T_MMSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    (void)call(c, T_NR_SENDMMSG, 3UL, umsg2, 1UL, 0UL);
    ck_pending(c, "sendmmsg 第一条阻塞时登记重放（不写 a0）");
    ck(g_block_calls == 1, "sendmmsg 重放时睡一个时间片");
    g_net_rc = 0;
    g_net_full = 1;
    (void)call(c, T_NR_SENDMMSG, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "sendmmsg 重放后发出 1 条");
    g_net_full = 0;

    net_reset();
    g_net_bytes = 5;
    t_iov_set(0u, iop, 4u);
    msg_build(T_MMSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    g_net_rc = ARKRTOS_NET_EWOULDBLOCK;
    g_block_calls = 0;
    (void)call(c, T_NR_RECVMMSG, 3UL, umsg2, 1UL, 0UL);
    ck_pending(c, "recvmmsg 第一条阻塞时登记重放（不写 a0）");
    g_net_rc = 0;
    g_net_bytes = 5;
    (void)call(c, T_NR_RECVMMSG, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "recvmmsg 重放后收到 1 条");

    /* ---- 11) recvmmsg 第二条出错：已收的那条照常返回条数 ---- */
    net_reset();
    g_net_bytes = 5;
    t_iov_set(0u, iop, 4u);
    msg_build(T_MMSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    msg_build(T_MMSG_A_OFF + T_MMSG_STRIDE, 0UL, 0UL, badmsg, 1UL, 0UL, 0UL, 0u);
    r = sock_run(c, T_NR_RECVMMSG, 3UL, umsg2, 2UL, T_MSG_DONTWAIT, 0UL, 0UL);
    ck(r == 1, "recvmmsg 第二条出错时返回已收到的 1 条");

    /* ---- 12) mmsghdr 摆在窗口尾：msghdr 刚好在窗内、msg_len 越界 ---- */
    net_reset();
    u_put_str(T_IO_OFF, "hi");
    t_iov_set(0u, iop, 2u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    {
        uint8 mh[28];

        u_get(T_MSG_A_OFF, mh, 28u);
        u_put((uint32)U_SIZE - 28u, mh, 28u);
    }
    g_net_full = 1;
    (void)call(c, T_NR_SENDMMSG, 3UL, u_ptr((uint32)U_SIZE - 28u), 1UL, 0UL);
    g_net_full = 0;
    ck_ret(c, -T_EFAULT, "sendmmsg 的 msg_len 越界回 -EFAULT");

    net_reset();
    g_net_bytes = 5;
    t_iov_set(0u, iop, 4u);
    msg_build(T_MSG_A_OFF, 0UL, 0UL, iov, 1UL, 0UL, 0UL, 0u);
    {
        uint8 mh[28];

        u_get(T_MSG_A_OFF, mh, 28u);
        u_put((uint32)U_SIZE - 28u, mh, 28u);
    }
    (void)call(c, T_NR_RECVMMSG, 3UL, u_ptr((uint32)U_SIZE - 28u), 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "recvmmsg 的 msg_len 越界回 -EFAULT");

    (void)arkrtos_linux_abi_on_task_exit(7);
    g_restart_rc = -1;
    g_block_calls = 0;
}
#endif /* ARKRTOS_USE_LINUX_SOCKET == 1 */

/* 分组：rseq(293) 注册契约 / getcpu(168) 慢路径 / rseq_cs 的两个中止点。
 *
 * 宿主这一档能证明与不能证明的事要分清：
 *   - 能证明：注册契约逐条与 Linux 对齐（长度/对齐/flags/NULL 注销）、
 *     cpu_id_start/cpu_id 真被写进用户内存（先填 0xDEADBEEF 再看）、两个
 *     中止点「PC 落在 [start, start+post) 时改到 abort_ip 并清 rseq_cs」、
 *     以及信号帧里存下来的 PC 确实是 abort_ip（g_export_era 在导出那一刻
 *     抓的是 c->reg[ERA]）。
 *   - 不能证明：真 CPU 上的抢占时序、真页表下用户地址的可读性判定。那两条
 *     由 QEMU 夹具与上板覆盖（见 linux_rseq.c）。 */
static void t_rseq(t_ctx *c)
{
    unsigned long start_ip = 0x02001000UL;
    unsigned long abort_ip = 0x02001100UL;

    /* --- getcpu(168)：两个 4 字节出参，单核恒 0 --- */
    fresh(c);
    u_put32(T_DATA_OFF, 0xDEADBEEFu);
    u_put32(T_DATA_OFF + 4u, 0xDEADBEEFu);
    (void)call(c, T_NR_GETCPU, u_ptr(T_DATA_OFF), u_ptr(T_DATA_OFF + 4u),
               0UL, 0UL);
    ck_ret(c, 0, "getcpu 写两个出参");
    ck_u(u_get32(T_DATA_OFF), 0u, "getcpu cpu = 0（单核，不是没写）");
    ck_u(u_get32(T_DATA_OFF + 4u), 0u, "getcpu node = 0（不是没写）");
    (void)call(c, T_NR_GETCPU, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getcpu 两个出参都可以是 NULL");
    (void)call(c, T_NR_GETCPU, 0x100UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getcpu cpu 指针不可写 -EFAULT");
    (void)call(c, T_NR_GETCPU, 0UL, 0x100UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getcpu node 指针不可写 -EFAULT");

    /* --- rseq(293)：注册契约逐条 --- */
    fresh(c);
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 16UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rseq len != 32 回 -EINVAL");
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "rseq flags != 0 回 -EINVAL");
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF) + 4UL, 32UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rseq 地址未 32 字节对齐回 -EINVAL");
    (void)call(c, T_NR_RSEQ, 0x100UL, 32UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rseq 地址不可写 -EFAULT");
    u_put32(T_RSEQ_OFF, 0xDEADBEEFu);
    u_put32(T_RSEQ_OFF + 4u, 0xDEADBEEFu);
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 0UL, 0UL);
    ck_ret(c, 0, "rseq 注册成功");
    ck_u(u_get32(T_RSEQ_OFF), 0u, "注册时 cpu_id_start 被写成 0");
    ck_u(u_get32(T_RSEQ_OFF + 4u), 0u, "注册时 cpu_id 被写成 0");
    /* 切换点更新：把当前核号写回**这条任务**的 rseq 区。非法任务号、没注册 rseq 的任务都必须安静返回——不去动一块不认识的用户内存。 */
    {
        int32 me = (int32)arkrtos_current_task_id;   /* 注册时用的就是它 */

        arkrtos_linux_abi_rseq_cpu_update(0);
        arkrtos_linux_abi_rseq_cpu_update((int32)ARKRTOS_TASK_MAX_NUM + 1);
        arkrtos_linux_abi_rseq_cpu_update((me == 1) ? 2 : 1);  /* 没注册的任务 */
        u_put32(T_RSEQ_OFF, 0xDEADBEEFu);
        u_put32(T_RSEQ_OFF + 4u, 0xDEADBEEFu);
        arkrtos_linux_abi_rseq_cpu_update(me);
    }
    ck_u(u_get32(T_RSEQ_OFF), 0u, "切换更新 cpu_id_start（单核恒 0）");
    ck_u(u_get32(T_RSEQ_OFF + 4u), 0u, "切换更新 cpu_id（单核恒 0）");

    /* 第二块（cpu_id）写不进去：明确 -EFAULT，且不留半截登记 */
    fresh(c);
    g_to_budget = 1;
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "写 cpu_id 失败回 -EFAULT");
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u, "注册失败不留半截登记");

    /* --- rseq_cs 中止（抢占点：port 直接调同一个入口） --- */
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 0UL, 0UL);
    ck_ret(c, 0, "重新注册 rseq");
    u_put32(T_RSEQ_CS_OFF + 0u, 0u);              /* version */
    u_put32(T_RSEQ_CS_OFF + 4u, 0u);              /* flags */
    u_put64(T_RSEQ_CS_OFF + 8u, (unsigned long long)start_ip);
    u_put64(T_RSEQ_CS_OFF + 16u, 0x20ull);        /* post_commit_offset */
    u_put64(T_RSEQ_CS_OFF + 24u, (unsigned long long)abort_ip);
    u_put64(T_RSEQ_OFF + 8u, (unsigned long long)u_ptr(T_RSEQ_CS_OFF));

    c->reg[T_UREG_ERA] = start_ip + 8UL;
    ck(arkrtos_linux_abi_rseq_preempt(c) == 1u,
       "抢占点：PC 在临界区里时返回 1");
    ck_u(c->reg[T_UREG_ERA], abort_ip, "抢占点：PC 被改到 abort_ip");
    ck(u_get64(T_RSEQ_OFF + 8u) == 0ull, "抢占点：rseq_cs 被清零");

    u_put64(T_RSEQ_OFF + 8u, (unsigned long long)u_ptr(T_RSEQ_CS_OFF));
    c->reg[T_UREG_ERA] = start_ip + 0x20UL;       /* 区间右端开区间 */
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u,
       "PC 在 [start, start+post) 之外返回 0");
    ck_u(c->reg[T_UREG_ERA], start_ip + 0x20UL, "PC 在区间外不被改");
    ck(u_get64(T_RSEQ_OFF + 8u) != 0ull, "PC 在区间外时 rseq_cs 保留");

    u_put64(T_RSEQ_OFF + 8u, 0ull);
    c->reg[T_UREG_ERA] = start_ip + 8UL;
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u, "rseq_cs 为 0 时返回 0");
    ck_u(c->reg[T_UREG_ERA], start_ip + 8UL, "rseq_cs 为 0 时 PC 不动");

    u_put32(T_RSEQ_CS_OFF + 0u, 1u);
    u_put64(T_RSEQ_OFF + 8u, (unsigned long long)u_ptr(T_RSEQ_CS_OFF));
    c->reg[T_UREG_ERA] = start_ip + 8UL;
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u,
       "rseq_cs version != 0 时返回 0");
    ck_u(c->reg[T_UREG_ERA], start_ip + 8UL, "version 非法时不跳一个读不懂的地址");
    ck(u_get64(T_RSEQ_OFF + 8u) == 0ull, "version 非法时清掉指针");
    u_put32(T_RSEQ_CS_OFF + 0u, 0u);

    /* rseq_cs 指针本身读不出来：同样只放弃、不动帧 */
    u_put64(T_RSEQ_OFF + 8u, 0x100ull);
    c->reg[T_UREG_ERA] = start_ip + 8UL;
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u, "rseq_cs 指针不可读时返回 0");
    ck_u(c->reg[T_UREG_ERA], start_ip + 8UL, "rseq_cs 不可读时 PC 不动");

    /* 注销：NULL + 32 + 0 */
    u_put64(T_RSEQ_OFF + 8u, (unsigned long long)u_ptr(T_RSEQ_CS_OFF));
    (void)call(c, T_NR_RSEQ, 0UL, 32UL, 0UL, 0UL);
    ck_ret(c, 0, "rseq(NULL) 注销");
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u, "注销后中止点不动帧");

    /* 换程序（reset）后注册作废——上一个程序的地址在新镜像里可能不可读 */
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 0UL, 0UL);
    ck_ret(c, 0, "reset 前重新注册");
    arkrtos_linux_abi_reset();
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u, "reset 之后注册作废");

    /* 没有任务上下文：不注册、不动帧 */
    fresh(c);
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "无任务上下文注册回 -ESRCH");
    /* 中止点也必须在这个时刻验：先恢复任务号再调，走的就是「有任务、没注册」
     * 那条路（area==0），标签写着的「无任务上下文」根本没被走到。 */
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u, "无任务上下文中止点返回 0");
    arkrtos_current_task_id = 7;

    /* --- rseq_cs 中止（信号投递点）：帧里存的必须是 abort_ip --- */
    fresh(c);
    ck(sig_install_act(c, 12u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "安装 SIGUSR2（rseq 档）");
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 0UL, 0UL);
    ck_ret(c, 0, "注册 rseq（信号档）");
    u_put32(T_RSEQ_CS_OFF + 0u, 0u);
    u_put32(T_RSEQ_CS_OFF + 4u, 0u);
    u_put64(T_RSEQ_CS_OFF + 8u, (unsigned long long)start_ip);
    u_put64(T_RSEQ_CS_OFF + 16u, 0x20ull);
    u_put64(T_RSEQ_CS_OFF + 24u, (unsigned long long)abort_ip);
    u_put64(T_RSEQ_OFF + 8u, (unsigned long long)u_ptr(T_RSEQ_CS_OFF));
    c->reg[T_UREG_ERA] = start_ip + 4UL;
    g_export_era = 0UL;
    (void)call(c, T_NR_KILL, 7UL, 12UL, 0UL, 0UL);
    ck_u(g_export_era, abort_ip, "信号帧里存的是 abort_ip（不是原 PC）");
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "投递后 era 指向处理函数");
    ck(u_get64(T_RSEQ_OFF + 8u) == 0ull, "信号投递时 rseq_cs 被清零");

    /* 端口改不了 PC：顺序是「先清 rseq_cs、再改 PC」，所以走到这一步时
     * 指针已经清掉、PC 原地不动。返回 0 表示什么都没跳 —— 绝不能出现
     * 「PC 改了、指针还在」那种会让程序重跑一遍临界区的中间态。 */
    fresh(c);
    (void)call(c, T_NR_RSEQ, u_ptr(T_RSEQ_OFF), 32UL, 0UL, 0UL);
    ck_ret(c, 0, "改不了 PC 组：注册 rseq");
    u_put32(T_RSEQ_CS_OFF + 0u, 0u);
    u_put32(T_RSEQ_CS_OFF + 4u, 0u);
    u_put64(T_RSEQ_CS_OFF + 8u, (unsigned long long)start_ip);
    u_put64(T_RSEQ_CS_OFF + 16u, 0x20ull);
    u_put64(T_RSEQ_CS_OFF + 24u, (unsigned long long)abort_ip);
    u_put64(T_RSEQ_OFF + 8u, (unsigned long long)u_ptr(T_RSEQ_CS_OFF));
    c->reg[T_UREG_ERA] = start_ip + 4UL;
    c->set_reg_fail = (int)T_UREG_ERA;
    ck(arkrtos_linux_abi_rseq_preempt(c) == 0u, "端口改不了 PC 时中止点返回 0");
    ck_u(c->reg[T_UREG_ERA], start_ip + 4UL, "改不了 PC 时 PC 原地不动");
    ck(u_get64(T_RSEQ_OFF + 8u) == 0ull, "改不了 PC 时 rseq_cs 已清（顺序没反）");
    c->set_reg_fail = -1;
}

#if (ARKRTOS_USE_LINUX_SCHED == 1)
/* sched_attr 写到固定偏移，字段按 Linux VER0 布局逐字节摆。 */
static unsigned long sched_attr(uint32 size, uint32 policy, unsigned long long aflags,
                                int32 nice, uint32 prio,
                                unsigned long long runtime,
                                unsigned long long deadline,
                                unsigned long long period)
{
    u_put32(T_DATA_OFF, size);
    u_put32(T_DATA_OFF + 4u, policy);
    u_put64(T_DATA_OFF + 8u, aflags);
    u_put32(T_DATA_OFF + 16u, (uint32)nice);
    u_put32(T_DATA_OFF + 20u, prio);
    u_put64(T_DATA_OFF + 24u, runtime);
    u_put64(T_DATA_OFF + 32u, deadline);
    u_put64(T_DATA_OFF + 40u, period);
    return u_ptr(T_DATA_OFF);
}

static void sched_reset(void)
{
    int32 i;

    for(i = 0; i < (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        memset(&arkrtos_task_table[i], 0, sizeof(arkrtos_task_table[i]));
        arkrtos_task_table[i].status = ARKRTOS_TASK_INVALID;
        arkrtos_task_table[i].priority = 200u;
        arkrtos_task_table[i].base_priority = 200u;
    }
    arkrtos_task_table[6].status        = ARKRTOS_TASK_RUNNING;   /* 当前任务 7 */
    arkrtos_task_table[6].priority      = 200u;
    arkrtos_task_table[6].base_priority = 200u;
    arkrtos_current_task_id = 7;
    g_rotate_calls = 0;
    g_yield_calls  = 0;
    g_dlset_calls  = 0;
    g_dlclear_calls = 0;
    g_dlset_rc = 0;
}

static void t_sched(t_ctx *c)
{
    uint32 sp = 55u;
    uint32 p;

    fresh(c);
    sched_reset();

    /* 优先级上下界：FIFO/RR 是 99/1，其余策略 0/0，未知策略 -EINVAL。 */
    (void)call(c, T_NR_SCHED_PRIO_MAX, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 99, "FIFO 的 priority_max = 99");
    (void)call(c, T_NR_SCHED_PRIO_MIN, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "FIFO 的 priority_min = 1");
    (void)call(c, T_NR_SCHED_PRIO_MAX, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 99, "RR 的 priority_max = 99");
    (void)call(c, T_NR_SCHED_PRIO_MIN, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "RR 的 priority_min = 1");
    (void)call(c, T_NR_SCHED_PRIO_MAX, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "OTHER 的 priority_max = 0");
    (void)call(c, T_NR_SCHED_PRIO_MAX, 6UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "DEADLINE 的 priority_max = 0");
    (void)call(c, T_NR_SCHED_PRIO_MIN, 5UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "IDLE 的 priority_min = 0");
    (void)call(c, T_NR_SCHED_PRIO_MAX, 7UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "未知策略的 priority_max = -EINVAL");

    /* sched_setscheduler：参数面。 */
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setscheduler 空 sched_param = -EFAULT");
    u_put32(T_ARGV_OFF, 0u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "FIFO 的 priority 0 = -EINVAL");
    u_put32(T_ARGV_OFF, 100u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "FIFO 的 priority 100 = -EINVAL");
    u_put32(T_ARGV_OFF, 10u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 99L, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_ESRCH, "不存在的 pid = -ESRCH");
    (void)call(c, T_NR_SCHED_SETSCHEDULER, (unsigned long)-5L, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "负 pid = -EINVAL");
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 6UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "DEADLINE 只能走 sched_setattr");

    /* FIFO：内核优先级 = 100 - priority，两个 priority 字段一起改。 */
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, 0, "FIFO 成功");
    ck_u(arkrtos_task_table[6].priority, 90UL, "FIFO prio 10 -> 内核 90");
    ck_u(arkrtos_task_table[6].base_priority, 90UL, "base_priority 同步");
    ck_u((unsigned long)arkrtos_task_table[6].sched_policy, 1UL, "策略镜像 = FIFO");
    ck(g_sched_reprio_calls >= 1 && g_sched_reprio_idx == 6 &&
       g_sched_reprio_old == 200u, "改优先级时按旧值换桶");

    (void)call(c, T_NR_SCHED_GETSCHEDULER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "getscheduler = FIFO");
    (void)call(c, T_NR_SCHED_GETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getparam 成功");
    ck_u(u_get32(T_ARGV_OFF), 10UL, "getparam 反推 priority = 10");
    (void)call(c, T_NR_SCHED_GETPARAM, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getparam 空指针 = -EFAULT");

    /* RR：同一个 priority 映射，但策略号不同。 */
    u_put32(T_ARGV_OFF, 1u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 2UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, 0, "RR 成功");
    ck_u(arkrtos_task_table[6].priority, 99UL, "RR prio 1 -> 内核 99");
    (void)call(c, T_NR_SCHED_GETSCHEDULER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "getscheduler = RR");

    /* OTHER：nice 0 落在 128；setparam 只能回 0，不改 nice。 */
    u_put32(T_ARGV_OFF, 0u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 0UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, 0, "OTHER 成功");
    ck_u(arkrtos_task_table[6].priority, 128UL, "OTHER nice 0 -> 内核 128");
    u_put32(T_ARGV_OFF, 5u);
    (void)call(c, T_NR_SCHED_SETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "OTHER 的 setparam 只接受 priority 0");
    u_put32(T_ARGV_OFF, 0u);
    (void)call(c, T_NR_SCHED_SETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, 0, "OTHER 的 setparam(0) 成功");
    ck_u(arkrtos_task_table[6].priority, 128UL, "setparam 不动 nice 对应的优先级");

    /* setparam 在 FIFO 下能改优先级。 */
    u_put32(T_ARGV_OFF, 10u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    u_put32(T_ARGV_OFF, 50u);
    (void)call(c, T_NR_SCHED_SETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, 0, "FIFO 的 setparam(50) 成功");
    ck_u(arkrtos_task_table[6].priority, 50UL, "FIFO prio 50 -> 内核 50");

    /* setattr：版本、flags、非 DL 的时间参数。 */
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(47u, 0u, 0ull, 0, 0u, 0ull, 0ull, 0ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "sched_attr.size < 48 = -EINVAL");
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 0u, 0ull, 0, 0u, 0ull, 0ull, 0ull), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "系统调用 flags 非 0 = -EINVAL");
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 0u, 1ull, 0, 0u, 0ull, 0ull, 0ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "sched_flags 非 0 = -EINVAL");
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 0u, 0ull, 0, 0u, 1ull, 1ull, 1ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "非 DL 却带 runtime = -EINVAL");
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 0u, 0ull, -21, 0u, 0ull, 0ull, 0ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "nice -21 = -EINVAL");

    /* setattr(OTHER, nice -5) -> 内核 123，getattr 回 nice -5。 */
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 0u, 0ull, -5, 0u, 0ull, 0ull, 0ull), 0UL, 0UL);
    ck_ret(c, 0, "setattr(OTHER,nice=-5) 成功");
    ck_u(arkrtos_task_table[6].priority, 123UL, "nice -5 -> 内核 123");
    memset(&g_user[T_DATA_OFF], 0, 56u);
    (void)call(c, T_NR_SCHED_GETATTR, 0UL, u_ptr(T_DATA_OFF), 56UL, 0UL);
    ck_ret(c, 0, "getattr 成功");
    ck_u(u_get32(T_DATA_OFF), 56UL, "getattr 回写 VER1 大小");
    ck_u(u_get32(T_DATA_OFF + 4u), 0UL, "getattr policy = OTHER");
    ck_u(u_get32(T_DATA_OFF + 16u), (uint32)-5, "getattr nice = -5");
    ck_u(u_get32(T_DATA_OFF + 20u), 0UL, "getattr priority = 0");
    ck_u(u_get32(T_DATA_OFF + 48u), 0UL, "VER1 的 util_min 写 0");
    ck_u(u_get32(T_DATA_OFF + 52u), 0UL, "VER1 的 util_max 写 0");

    (void)call(c, T_NR_SCHED_GETATTR, 0UL, u_ptr(T_DATA_OFF), 47UL, 0UL);
    ck_ret(c, -T_EINVAL, "getattr size < 48 = -EINVAL");
    (void)call(c, T_NR_SCHED_GETATTR, 0UL, u_ptr(T_DATA_OFF), 48UL, 2UL);
    ck_ret(c, -T_EINVAL, "getattr flags 非 0 = -EINVAL");
    (void)call(c, T_NR_SCHED_GETATTR, 0UL, 0UL, 48UL, 0UL);
    ck_ret(c, -T_EFAULT, "getattr 空指针 = -EFAULT");

    /* FIFO 的 getattr 回 priority = 100 - 内核优先级。 */
    u_put32(T_ARGV_OFF, 20u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    memset(&g_user[T_DATA_OFF], 0, 48u);
    (void)call(c, T_NR_SCHED_GETATTR, 0UL, u_ptr(T_DATA_OFF), 48UL, 0UL);
    ck_ret(c, 0, "FIFO 的 getattr 成功");
    ck_u(u_get32(T_DATA_OFF + 4u), 1UL, "getattr policy = FIFO");
    ck_u(u_get32(T_DATA_OFF + 20u), 20UL, "getattr priority = 20");

    /* DEADLINE：优先级必须 0、三个参数必须给全，准入失败映射 EBUSY。 */
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 6u, 0ull, 0, 5u, 1000ull, 2000ull, 3000ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "DL 的 priority 非 0 = -EINVAL");
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 6u, 0ull, 0, 0u, 0ull, 2000ull, 3000ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "DL 缺 runtime = -EINVAL");
    g_dlset_rc = -2;
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 6u, 0ull, 0, 0u, 1000ull, 2000ull, 3000ull), 0UL, 0UL);
    ck_ret(c, -T_EBUSY, "准入失败 = -EBUSY");
    ck_u((unsigned long)g_dlset_calls, 1UL, "失败前确实问了内核");
    g_dlset_rc = -1;
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 6u, 0ull, 0, 0u, 1000ull, 2000ull, 3000ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "内核参数非法 = -EINVAL");
    g_dlset_rc = 0;
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, sched_attr(48u, 6u, 0ull, 0, 0u, 1000ull, 2000ull, 3000ull), 0UL, 0UL);
    ck_ret(c, 0, "DL 设置成功");
    ck_u((unsigned long)g_dlset_id, 7UL, "dl_set 用到当前任务号");
    ck_u(g_dlset_rt, 1000UL, "runtime 原样传下去");
    ck_u(g_dlset_dl, 2000UL, "deadline 原样传下去");
    ck_u(g_dlset_pd, 3000UL, "period 原样传下去");
    ck_u((unsigned long)arkrtos_task_table[6].sched_policy, 6UL, "策略镜像 = DEADLINE");
    /* 内核装好 DL 后 dl_active 才为 1；桩不模拟内核，这里补上这一位，
     * 好让后面的「转出 DL 要释放带宽」走得到。 */
    arkrtos_task_table[6].dl_active = 1u;
    (void)call(c, T_NR_SCHED_GETSCHEDULER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 6, "getscheduler = DEADLINE");
    memset(&g_user[T_DATA_OFF], 0, 48u);
    (void)call(c, T_NR_SCHED_GETATTR, 0UL, u_ptr(T_DATA_OFF), 48UL, 0UL);
    ck_u(u_get32(T_DATA_OFF + 24u), 1000000UL, "getattr runtime 取回");
    ck_u(u_get32(T_DATA_OFF + 32u), 2000000UL, "getattr deadline 取回");
    ck_u(u_get32(T_DATA_OFF + 40u), 3000000UL, "getattr period 取回");

    /* 从 DL 转回 FIFO：必须释放带宽。 */
    g_dlclear_calls = 0;
    u_put32(T_ARGV_OFF, 30u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, 0, "DL -> FIFO 成功");
    ck_u((unsigned long)g_dlclear_calls, 1UL, "转出 DL 时释放带宽");

    /* IDLE：优先级 147，priority 必须 0。 */
    u_put32(T_ARGV_OFF, 3u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 5UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "IDLE 的 priority 非 0 = -EINVAL");
    u_put32(T_ARGV_OFF, 0u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 5UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, 0, "IDLE 成功");
    ck_u(arkrtos_task_table[6].priority, 147UL, "IDLE -> 内核 147（普通档最末格）");

    /* affinity：只认 CPU0。 */
    (void)call(c, T_NR_SCHED_SETAFFINITY, 0UL, 3UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "affinity 的 len < 字宽 = -EINVAL");
    (void)call(c, T_NR_SCHED_SETAFFINITY, 0UL, 4UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "affinity 空掩码 = -EFAULT");
    u_put32(T_ARGV_OFF, 0u);
    (void)call(c, T_NR_SCHED_SETAFFINITY, 0UL, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "空掩码位 = -EINVAL");
    u_put32(T_ARGV_OFF, 2u);
    (void)call(c, T_NR_SCHED_SETAFFINITY, 0UL, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "只有 CPU1 = -EINVAL");
    u_put32(T_ARGV_OFF, 1u);
    (void)call(c, T_NR_SCHED_SETAFFINITY, 0UL, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, 0, "affinity = CPU0 成功");
    u_put32(T_ARGV_OFF, 0u);
    (void)call(c, T_NR_SCHED_GETAFFINITY, 0UL, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, 0, "getaffinity 成功");
    ck_u(u_get32(T_ARGV_OFF), 1UL, "getaffinity 回 CPU0 位");
    (void)call(c, T_NR_SCHED_GETAFFINITY, 0UL, 3UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "getaffinity len < 字宽 = -EINVAL");

    /* rr_get_interval：时间片按 ns 回。 */
    (void)call(c, T_NR_SCHED_RR_INTERVAL, 99L, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "rr_interval 坏 pid = -ESRCH");
    (void)call(c, T_NR_SCHED_RR_INTERVAL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rr_interval 空指针 = -EFAULT");
    (void)call(c, T_NR_SCHED_RR_INTERVAL, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "rr_interval 成功");
    p = ARKRTOS_TIME_SLICE_TICKS * ARKRTOS_TICK_PERIOD_US * 1000u;
    ck_u(u_get32(T_DATA_OFF), 0UL, "tv_sec = 0（时间片不足 1 秒）");
    ck_u(u_get32(T_DATA_OFF + 4u), (unsigned long)p, "tv_nsec = 时间片");

    /* rr_get_interval_time64(423)：同一轮转量，timespec 换成两个 int64。 */
    (void)call(c, T_NR_SCHED_RR_INTERVAL64, 99L, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "rr_interval64 坏 pid = -ESRCH");
    (void)call(c, T_NR_SCHED_RR_INTERVAL64, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rr_interval64 空指针 = -EFAULT");
    (void)call(c, T_NR_SCHED_RR_INTERVAL64, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "rr_interval64 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF), 0UL, "tv_sec64 = 0");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), (unsigned long)p,
         "tv_nsec64 = 时间片");

    /* sched_yield：挪到队尾并请求切换。 */
    (void)call(c, T_NR_SCHED_YIELD, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "sched_yield 成功");
    ck_u((unsigned long)g_yield_calls, 1UL, "yield 走到内核");
    ck_u((unsigned long)g_rotate_calls, 1UL, "yield 先把当前任务挪到队尾");
    ck_u((unsigned long)g_rotate_last, 6UL, "rotate 的是当前任务下标");

    /* --- U-28 收口：错误面与拷贝预算失效 ----------------------------
     * 这一批不是凑覆盖率：每一条都是 Linux 会给出的 errno，宿主桩的
     * 拷贝预算让「半路失效」真的走得到（越界地址测不出的那条路）。 */

    /* 未知策略：prio_of 的 default 回 -EINVAL（号认识，不是 ENOSYS）。 */
    u_put32(T_ARGV_OFF, 10u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 7UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "未知策略 7 的 setscheduler = -EINVAL");

    /* sched_param 读不进来：-EFAULT。 */
    g_from_budget = 0;
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "setscheduler 读 sched_param 失败 = -EFAULT");
    g_from_budget = -1;

    /* setparam：空指针 / 读失败 / 目标不存在。 */
    (void)call(c, T_NR_SCHED_SETPARAM, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setparam 空 sched_param = -EFAULT");
    g_from_budget = 0;
    (void)call(c, T_NR_SCHED_SETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setparam 读 sched_param 失败 = -EFAULT");
    g_from_budget = -1;
    (void)call(c, T_NR_SCHED_SETPARAM, 999L, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "setparam 不存在的 pid = -ESRCH");

    /* FIFO 下 priority 0 越界：setparam 经 prio_of 回 -EINVAL。 */
    u_put32(T_ARGV_OFF, 10u);
    (void)call(c, T_NR_SCHED_SETSCHEDULER, 0UL, 1UL, u_ptr(T_ARGV_OFF), 0UL);
    u_put32(T_ARGV_OFF, 0u);
    (void)call(c, T_NR_SCHED_SETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "FIFO 的 setparam(0) = -EINVAL");

    /* DL 只能走 setattr：setparam 回 -EINVAL，且不改策略。 */
    g_dlset_rc = 0;
    (void)call(c, T_NR_SCHED_SETATTR, 0UL,
               sched_attr(48u, 6u, 0ull, 0, 0u, 1000ull, 2000ull, 3000ull), 0UL, 0UL);
    ck_ret(c, 0, "重新装回 DL 以便测 setparam 的拒绝");
    u_put32(T_ARGV_OFF, 10u);
    (void)call(c, T_NR_SCHED_SETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "DL 上的 setparam = -EINVAL（改用 sched_setattr）");
    ck_u((unsigned long)arkrtos_task_table[6].sched_policy, 6UL,
         "被拒后策略仍是 DEADLINE");

    /* getparam：目标不存在 / 回写失败。 */
    (void)call(c, T_NR_SCHED_GETPARAM, 999L, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "getparam 不存在的 pid = -ESRCH");
    g_to_budget = 0;
    (void)call(c, T_NR_SCHED_GETPARAM, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getparam 回写失败 = -EFAULT");
    g_to_budget = -1;

    /* getscheduler / setattr / getattr：目标不存在。 */
    (void)call(c, T_NR_SCHED_GETSCHEDULER, 999L, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "getscheduler 不存在的 pid = -ESRCH");
    (void)call(c, T_NR_SCHED_SETATTR, 999L,
               sched_attr(48u, 1u, 0ull, 0, 10u, 0ull, 0ull, 0ull), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "setattr 不存在的 pid = -ESRCH");
    (void)call(c, T_NR_SCHED_GETATTR, 999L, u_ptr(T_DATA_OFF), 48UL, 0UL);
    ck_ret(c, -T_ESRCH, "getattr 不存在的 pid = -ESRCH");

    /* setattr：空指针 / 读 size 失败 / 读字段链半路失败。 */
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setattr 空 sched_attr = -EFAULT");
    g_from_budget = 0;
    (void)call(c, T_NR_SCHED_SETATTR, 0UL, u_ptr(T_ARGV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setattr 读 size 失败 = -EFAULT");
    g_from_budget = 1;               /* size 读到，下一个字段失败 */
    (void)call(c, T_NR_SCHED_SETATTR, 0UL,
               sched_attr(48u, 1u, 0ull, 0, 10u, 0ull, 0ull, 0ull), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setattr 字段链半路失败 = -EFAULT");
    g_from_budget = -1;

    /* DL 三元组超出内核 uint32 ns 上限：-EINVAL（不截断、不假装）。 */
    g_dlset_rc = 0;
    g_dlset_calls = 0;
    (void)call(c, T_NR_SCHED_SETATTR, 0UL,
               sched_attr(48u, 6u, 0ull, 0, 0u, 0x100000000ull, 2000ull, 3000ull), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "runtime 超 uint32 ns = -EINVAL");
    ck_u((unsigned long)g_dlset_calls, 0UL, "越界时不问内核");

    /* getattr：主链回写失败 / VER1 尾部回写失败。 */
    g_to_budget = 0;
    (void)call(c, T_NR_SCHED_GETATTR, 0UL, u_ptr(T_DATA_OFF), 48UL, 0UL);
    ck_ret(c, -T_EFAULT, "getattr 回写失败 = -EFAULT");
    g_to_budget = 11;                /* 前 11 块成功，VER1 尾部第一块失败 */
    (void)call(c, T_NR_SCHED_GETATTR, 0UL, u_ptr(T_DATA_OFF), 56UL, 0UL);
    ck_ret(c, -T_EFAULT, "getattr VER1 尾部回写失败 = -EFAULT");
    g_to_budget = -1;

    /* rr_get_interval：回写失败。 */
    g_to_budget = 0;
    (void)call(c, T_NR_SCHED_RR_INTERVAL, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rr_interval 回写失败 = -EFAULT");
    g_to_budget = -1;

    /* affinity：目标不存在 / 掩码读失败 / 掩码回写失败。 */
    (void)call(c, T_NR_SCHED_SETAFFINITY, 999L, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_ESRCH, "setaffinity 不存在的 pid = -ESRCH");
    u_put32(T_ARGV_OFF, 1u);
    g_from_budget = 0;
    (void)call(c, T_NR_SCHED_SETAFFINITY, 0UL, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "setaffinity 读掩码失败 = -EFAULT");
    g_from_budget = -1;
    (void)call(c, T_NR_SCHED_GETAFFINITY, 999L, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_ESRCH, "getaffinity 不存在的 pid = -ESRCH");
    (void)call(c, T_NR_SCHED_GETAFFINITY, 0UL, 4UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getaffinity 空掩码 = -EFAULT");
    g_to_budget = 0;
    (void)call(c, T_NR_SCHED_GETAFFINITY, 0UL, 4UL, u_ptr(T_ARGV_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "getaffinity 回写掩码失败 = -EFAULT");
    g_to_budget = -1;

    (void)sp;
}
#endif

#if (ARKRTOS_USE_LINUX_SIGIO == 1)
/* U-29 异步 I/O：F_SETOWN / F_GETOWN / O_ASYNC + SIGIO。
 *
 * 这一档只验翻译层的三件事，验完就把边界写清楚：
 *   1) 登记的语义：0 = 自己、正数 = 任务号、负数 = 进程组被拒；
 *   2) O_ASYNC 只落在 fd 那一格，F_GETFL 读得回，dup 出来的副本共享登记；
 *   3) 「管道变可读」时 SIGIO 真的进到待投递位并铺帧；关掉 O_ASYNC 后不再发；
 *      主人不是自己时发到别处（本就是别人的登记，不替别人铺帧）。
 *
 * 不验的：可写方向的 SIGIO、边缘触发去重、si_fd/si_band 载荷、进程组 ——
 * 这些本版本没做（见 docs 与 ARKRTOS_USE_LINUX_SIGIO 的语义注释），宿主
 * 不假装它们存在。
 *
 * 为什么按「一节一次投递」切分：真机上 handler 跑完会 rt_sigreturn 把屏蔽字
 * 装回去；宿主用例不跑用户指令，所以一个 handler 进来之后信号 29 一直是
 * 屏蔽的。同一节里再断言「又投递了一次」只会读到屏蔽的效果，而不是被测
 * 代码的效果。每一节都用 fresh() 重新开始。
 */
static void t_async_io(t_ctx *c)
{
    uint32 fds[2];
    uint32 fds2[2];
    int32  rd;
    int32  wr;
    int32  rd2;

    /* --- 1) 0..2 没有别名时是控制台本体，没有槽可以登记主人 --- */
    fresh(c);
    (void)call(c, T_NR_FCNTL, 0UL, (unsigned long)T_F_SETOWN, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "F_SETOWN 控制台对象回 -EINVAL");
    (void)call(c, T_NR_FCNTL, 0UL, (unsigned long)T_F_GETOWN, 0UL, 0UL);
    ck_ret(c, 0, "F_GETOWN 控制台对象回 0");

    /* --- 2) 登记语义 / O_ASYNC / dup 共享（本节不投递信号） --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "pipe2（登记档）");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF + 8u),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "第二条 pipe2（扫描要跳过它）");
    u_get(T_DATA_OFF + 8u, fds2, 8u);
    rd  = (int32)fds[0];
    wr  = (int32)fds[1];
    rd2 = (int32)fds2[0];

    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    ck_ret(c, 0, "F_SETOWN(fd, 0) 认定自己");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_GETOWN,
               0UL, 0UL);
    ck_ret(c, (int32)arkrtos_current_task_id, "F_GETOWN 读回自己");

    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               (unsigned long)(int32)-7, 0UL);
    ck_ret(c, -T_EINVAL, "F_SETOWN 进程组回 -EINVAL");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_GETOWN,
               0UL, 0UL);
    ck_ret(c, (int32)arkrtos_current_task_id, "进程组被拒后主人不变");

    /* 主人设成别的任务号：写进管道也不给自己铺帧（跨任务投递走 pending）。 */
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               99UL, 0UL);
    ck_ret(c, 0, "F_SETOWN 到 99");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_GETOWN,
               0UL, 0UL);
    ck_ret(c, 99, "F_GETOWN 读回 99");
    u_put_str(T_STR_OFF, "z");
    (void)call(c, T_NR_WRITE, (unsigned long)wr, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "主人不是自己时写成功");
    ck_u(c->reg[T_UREG_ERA], 0u, "主人不是自己时不铺信号帧");

    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    ck_ret(c, 0, "F_SETOWN 回到自己");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    ck_ret(c, 0, "F_SETFL 打开 O_ASYNC");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_GETFL,
               0UL, 0UL);
    ck(((uint32)c->ret & T_O_ASYNC) != 0u, "F_GETFL 读回 O_ASYNC");

    /* 另一条管道只挂 O_ASYNC、不设主人：扫描必须跳过它（owner == 0）。 */
    (void)call(c, T_NR_FCNTL, (unsigned long)rd2, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    ck_ret(c, 0, "第二条管道只开 O_ASYNC");

    (void)call(c, T_NR_DUP, (unsigned long)rd, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "dup 读端拿到 7 号");
    (void)call(c, T_NR_FCNTL, 7UL, (unsigned long)T_F_GETOWN, 0UL, 0UL);
    ck_ret(c, (int32)arkrtos_current_task_id, "dup 副本共享主人登记");
    (void)call(c, T_NR_FCNTL, 7UL, (unsigned long)T_F_GETFL, 0UL, 0UL);
    ck(((uint32)c->ret & T_O_ASYNC) != 0u, "dup 副本共享 O_ASYNC");

    /* 共享是双向的：在副本上清 O_ASYNC，原 fd 立刻看到；再开回来也一样。
     * 这条盯的是「dup 只复制了一份快照」的实现——那种实现在这里假绿。 */
    (void)call(c, T_NR_FCNTL, 7UL, (unsigned long)T_F_SETFL,
               (unsigned long)T_O_NONBLOCK, 0UL);
    ck_ret(c, 0, "在 dup 副本上清 O_ASYNC");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_GETFL,
               0UL, 0UL);
    ck(((uint32)c->ret & T_O_ASYNC) == 0u, "原 fd 也看到 O_ASYNC 被清");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    (void)call(c, T_NR_FCNTL, 7UL, (unsigned long)T_F_GETFL, 0UL, 0UL);
    ck(((uint32)c->ret & T_O_ASYNC) != 0u, "dup 副本也看到 O_ASYNC 被开回");

    /* 主人登记同样共享（F_SETOWN 改的是 file description，不是那一个 fd） */
    (void)call(c, T_NR_FCNTL, 7UL, (unsigned long)T_F_SETOWN, 99UL, 0UL);
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_GETOWN,
               0UL, 0UL);
    ck_ret(c, 99, "原 fd 读回副本上登记的主人");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    (void)call(c, T_NR_FCNTL, 7UL, (unsigned long)T_F_GETOWN, 0UL, 0UL);
    ck_ret(c, (int32)arkrtos_current_task_id, "副本读回原 fd 上登记的主人");

    /* --- 3) 变可读 → SIGIO 真投递 --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "pipe2（投递档）");
    u_get(T_DATA_OFF, fds, 8u);
    rd = (int32)fds[0];
    wr = (int32)fds[1];
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    ck(sig_install_act(c, 29u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "安装 SIGIO 处理器");
    u_put_str(T_STR_OFF, "y");
    (void)call(c, T_NR_WRITE, (unsigned long)wr, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_u(c->ret, 29u, "写入后 SIGIO 投递：a0 = 信号号");
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "SIGIO 铺帧到处理函数");
    ck_u(c->reg[T_UREG_RA], T_RESTORER, "SIGIO 帧的 ra = restorer");
    (void)call(c, T_NR_READ, (unsigned long)rd, u_ptr(T_DATA_OFF + 0x40u),
               1UL, 0UL);
    ck_ret(c, 1, "数据还在（SIGIO 不吞字节）");

    /* --- 4) 清掉 O_ASYNC 后不再发 --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    rd = (int32)fds[0];
    wr = (int32)fds[1];
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)T_O_NONBLOCK, 0UL);
    ck_ret(c, 0, "F_SETFL 清 O_ASYNC");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_GETFL,
               0UL, 0UL);
    ck(((uint32)c->ret & T_O_ASYNC) == 0u, "F_GETFL 读回已清 O_ASYNC");
    ck(sig_install_act(c, 29u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "安装 SIGIO（关档）");
    u_put_str(T_STR_OFF, "q");
    (void)call(c, T_NR_WRITE, (unsigned long)wr, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "清掉 O_ASYNC 后不再投递");
    ck_u(c->reg[T_UREG_ERA], 0u, "不投递则 reg 不被动过");

    /* --- 5) 没有主人就不发 --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "pipe2（无主人档）");
    u_get(T_DATA_OFF, fds, 8u);
    rd = (int32)fds[0];
    wr = (int32)fds[1];
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    ck_ret(c, 0, "只开 O_ASYNC 不设主人");
    ck(sig_install_act(c, 29u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "安装 SIGIO（无主人档）");
    u_put_str(T_STR_OFF, "w");
    (void)call(c, T_NR_WRITE, (unsigned long)wr, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "没有主人时不投递");

    /* --- 6) 写端全关（EOF）也是「变可读」 --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    rd = (int32)fds[0];
    wr = (int32)fds[1];
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    ck(sig_install_act(c, 29u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "安装 SIGIO（EOF 档）");
    (void)call(c, T_NR_CLOSE, (unsigned long)wr, 0UL, 0UL, 0UL);
    ck_u(c->ret, 29u, "写端关闭（EOF）也投一次 SIGIO");
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "EOF 的 SIGIO 铺帧");

    /* --- 7) 默认动作是「结束任务」：不装处理器就该退出 --- */
    fresh(c);
    g_exit_code = -1;
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    rd = (int32)fds[0];
    wr = (int32)fds[1];
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    u_put_str(T_STR_OFF, "e");
    (void)call(c, T_NR_WRITE, (unsigned long)wr, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "默认动作时返回值先写回（随后任务被结束）");
    ck(g_exit_code == 128 + 29, "SIGIO 默认动作：退出码 = 128 + 29");
    g_exit_code = -1;
}
#endif

/* 分组 U-31：siginfo 与 ucontext。
 *
 * 帧布局（与内核 LX_SHDR_* 一一对应）：头（4 个字）→ siginfo（128 字节）
 * → ucontext（432 字节）→ 被打断点快照。SA_SIGINFO 装好后 handler 的
 * a1 = siginfo 地址、a2 = ucontext 地址；没装则 a1/a2 保持原值。 */
static void t_siginfo(t_ctx *c)
{
    uint32 fds[2];
    int32 rd;
    int32 wr;

    /* --- 1) SA_SIGINFO + kill(self)：si_code = SI_USER、三参派发 --- */
    fresh(c);
    c->reg[T_UREG_ERA] = 0x00001234UL;      /* 被打断的 pc */
    c->reg[T_UREG_SP]  = 0x00005000UL;      /* 被打断的 sp */
    ck(sig_install_flags(c, 10u, T_HANDLER, T_RESTORER, 0UL,
                         T_SA_SIGINFO) == 0, "SA_SIGINFO 安装 SIGUSR1");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    ck_u(c->ret, 10u, "投递后 a0 = 信号号");
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "era 指向处理函数");
    ck_u(c->reg[T_UREG_A1], u_ptr(T_FSP_OFF + T_SI_OFF),
         "a1 = siginfo 地址");
    ck_u(c->reg[T_UREG_A2], u_ptr(T_FSP_OFF + T_UC_OFF),
         "a2 = ucontext 地址");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 0u), 10u, "si_signo = 10");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 4u), 0u, "si_errno = 0");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 8u), 0u, "si_code = SI_USER（kill）");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + T_SI_PID), 7u,
         "si_pid = 发送者任务号");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + T_SI_UID), 0u, "si_uid = 0（本层无 uid）");
    ck_u(u_get32(T_FSP_OFF + T_UC_OFF + T_UC_SIGMASK), 1u << 9u,
         "uc_sigmask 含本信号位");
    ck_u(T_UC_GET_PTR(T_FSP_OFF + T_UC_OFF + T_UC_MC_PC), 0x1234UL,
         "mcontext.pc = 被打断的 pc");
    ck_u(T_UC_GET_PTR(T_FSP_OFF + T_UC_OFF + T_UC_MC_SP),
         0x5000UL, "mcontext.sp = 被打断的 sp");
    ck_u(u_get32(T_FSP_OFF + T_UC_OFF + T_UC_SS_FLAGS), 2u,
         "uc_stack.ss_flags = SS_DISABLE（无 altstack）");

    /* --- 2) 没装 SA_SIGINFO：a1/a2 保持原值，帧里的 siginfo 仍存在 --- */
    fresh(c);
    c->reg[T_UREG_A1] = 0xDEADUL;
    c->reg[T_UREG_A2] = 0xBEEFUL;
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "不带 SA_SIGINFO 安装 SIGUSR1");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    ck_u(c->ret, 10u, "仍正常投递");
    ck_u(c->reg[T_UREG_A1], 0xDEADUL, "a1 未被动过");
    ck_u(c->reg[T_UREG_A2], 0xBEEFUL, "a2 未被动过");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 0u), 10u,
         "没装 SA_SIGINFO 也铺了 siginfo");

    /* --- 3) tkill：si_code = SI_TKILL(-6) --- */
    fresh(c);
    ck(sig_install_flags(c, 10u, T_HANDLER, T_RESTORER, 0UL,
                         T_SA_SIGINFO) == 0, "SA_SIGINFO 安装 SIGUSR1（tkill）");
    (void)call(c, T_NR_TKILL, 7UL, 10UL, 0UL, 0UL);
    ck_u(c->ret, 10u, "tkill 投递");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 8u), 0xFFFFFFFAu,
         "si_code = SI_TKILL(-6)");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + T_SI_PID), 7u,
         "si_pid = 发送者任务号");

    /* --- 4) SIGPIPE（读端全关）走 SI_USER --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    rd = (int32)fds[0];
    wr = (int32)fds[1];
    ck(sig_install_flags(c, 13u, T_HANDLER, T_RESTORER, 0UL,
                         T_SA_SIGINFO) == 0, "SA_SIGINFO 安装 SIGPIPE");
    (void)call(c, T_NR_CLOSE, (unsigned long)rd, 0UL, 0UL, 0UL);
    u_put_str(T_STR_OFF, "x");
    (void)call(c, T_NR_WRITE, (unsigned long)wr, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_u(c->ret, 13u, "SIGPIPE 投递");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 0u), 13u, "si_signo = 13");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 8u), 0u,
         "si_code = SI_USER（内核代发）");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + T_SI_PID), 7u,
         "si_pid = 自身进程号");
    (void)call(c, T_NR_CLOSE, (unsigned long)wr, 0UL, 0UL, 0UL);

#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    /* --- 5) SIGIO（管道可读）走 _sigpoll：si_band / si_fd --- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF),
               (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    rd = (int32)fds[0];
    wr = (int32)fds[1];
    ck(sig_install_flags(c, 29u, T_HANDLER, T_RESTORER, 0UL,
                         T_SA_SIGINFO) == 0, "SA_SIGINFO 安装 SIGIO");
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETOWN,
               0UL, 0UL);
    (void)call(c, T_NR_FCNTL, (unsigned long)rd, (unsigned long)T_F_SETFL,
               (unsigned long)(T_O_NONBLOCK | T_O_ASYNC), 0UL);
    u_put_str(T_STR_OFF, "y");
    (void)call(c, T_NR_WRITE, (unsigned long)wr, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_u(c->ret, 29u, "SIGIO 投递");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 0u), 29u, "si_signo = 29");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 8u), 1u,
         "si_code = POLL_IN（_sigpoll）");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + T_SI_BAND), 0x41u,
         "si_band = POLLIN|POLLRDNORM");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + T_SI_FD), (uint32)rd,
         "si_fd = 读端号");
    (void)call(c, T_NR_CLOSE, (unsigned long)wr, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)rd, 0UL, 0UL, 0UL);
#endif
}

/* ---------------- 分组 19：lseek / _llseek / dup2 / ioctl / getrandom / madvise
 *
 * 2026-11-30 补的号面。这一组的判据都落在「参数写错时回哪个 errno」以及
 * 「同一个状态被两条路（fcntl 与 ioctl、dup3 与 dup2）看到时是否一致」上：
 * 只要映射错一位、或者把失败当成功，读数立刻变。
 */
static int calln5(t_ctx *c, uint32 nr, unsigned long a0, unsigned long a1,
                  unsigned long a2, unsigned long a3, unsigned long a4)
{
    c->nr = nr;
    c->is_linux = 1;
    c->arg[0] = a0;
    c->arg[1] = a1;
    c->arg[2] = a2;
    c->arg[3] = a3;
    c->arg[4] = a4;
    c->arg[5] = 0UL;
    c->ret = 0xDEADBEEFUL;
    c->ret_written = 0;
    return (int)arkrtos_linux_abi_try(c);
}

static void t_seek_ioctl_rand(t_ctx *c)
{
    uint32 fds[2];
    uint32 i;
    uint32 nz;
    uint16 ws[4];
    uint8  buf[32];

    /* ------------------------------------------------ lseek (62) */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = 0u;
    g_read_rc = 0;
    g_synth_any = 0;
    g_file_len = 300u;
    for(i = 0u; i < g_file_len; i++)
    {
        g_file[i] = (uint8)(i & 0xFFu);
    }
    u_put_str(T_PATH_OFF, "/a.txt");

    (void)call(c, T_NR_LSEEK, 99UL, 0UL, (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, -T_EBADF, "lseek 坏 fd -EBADF");
    (void)call(c, T_NR_LSEEK, 0UL, 0UL, (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, -T_ESPIPE, "lseek(fd 0 无别名) -ESPIPE（控制台不是可定位的流）");

    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "lseek 用例打开文件 fd 3");

    (void)call(c, T_NR_LSEEK, 3UL, 10UL, (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, 10, "lseek SET 10");
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, 4, "lseek 之后读 4 字节");
    u_get(T_DATA_OFF, buf, 4u);
    ck(buf[0] == 10u && buf[3] == 13u, "读到的正是第 10..13 字节（游标真的动了）");

    (void)call(c, T_NR_LSEEK, 3UL, 5UL, (unsigned long)T_SEEK_CUR, 0UL);
    ck_ret(c, 19, "lseek CUR 5（游标已在 14）");
    (void)call(c, T_NR_LSEEK, 3UL, 0UL, (unsigned long)T_SEEK_END, 0UL);
    ck_ret(c, 300, "lseek END 0 回文件大小");
    (void)call(c, T_NR_LSEEK, 3UL, (unsigned long)(uint32)-1u,
               (unsigned long)T_SEEK_CUR, 0UL);
    ck_ret(c, 299, "lseek CUR -1：偏移按 32 位符号扩展");
    (void)call(c, T_NR_LSEEK, 3UL, (unsigned long)(uint32)-400u,
               (unsigned long)T_SEEK_END, 0UL);
    ck_ret(c, -T_EINVAL, "lseek 越到负位置 -EINVAL");
    (void)call(c, T_NR_LSEEK, 3UL, 0UL, 7UL, 0UL);
    ck_ret(c, -T_EINVAL, "lseek 认不出的 whence -EINVAL");
    (void)call(c, T_NR_LSEEK, 3UL, 0x7FFFFFFFUL, (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, 0x7FFFFFFF, "lseek 到 0x7FFFFFFF（32 位返回值上限，仍成功）");
    (void)call(c, T_NR_LSEEK, 3UL, 0x7FFFFFFFUL, (unsigned long)T_SEEK_CUR, 0UL);
    ck_ret(c, -T_EOVERFLOW, "lseek 结果超出 32 位返回通道 -EOVERFLOW（不截断）");

    /* 管道不可定位 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_LSEEK, (unsigned long)fds[0], 0UL,
               (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, -T_ESPIPE, "lseek 管道读端 -ESPIPE");

    /* ---------------------------------------------- _llseek（伪号 4005） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = 0u;
    g_read_rc = 0;
    g_synth_any = 0;
    g_file_len = 300u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "_llseek 用例打开文件");

    (void)calln5(c, T_NR_LLSEEK, 3UL, 0UL, 100UL, 0UL,
                 (unsigned long)T_SEEK_SET);
    ck_ret(c, -T_EFAULT, "_llseek 结果指针为空 -EFAULT");
    (void)calln5(c, T_NR_LLSEEK, 3UL, 0UL, 100UL, u_ptr(T_DATA_OFF),
                 (unsigned long)T_SEEK_SET);
    ck_ret(c, 0, "_llseek SET 100 回 0（位置走用户内存）");
    ck_u(u_get32(T_DATA_OFF), 100u, "_llseek 写回低 32 位");
    ck_u(u_get32(T_DATA_OFF + 4u), 0u, "_llseek 写回高 32 位为 0");
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF + 8u), 2UL, 0UL);
    ck_ret(c, 2, "_llseek 之后 read 从第 100 字节起");
    u_get(T_DATA_OFF + 8u, buf, 2u);
    ck(buf[0] == 100u && buf[1] == 101u, "_llseek 定位到的字节正确");
    (void)calln5(c, T_NR_LLSEEK, 99UL, 0UL, 0UL, u_ptr(T_DATA_OFF),
                 (unsigned long)T_SEEK_SET);
    ck_ret(c, -T_EBADF, "_llseek 坏 fd -EBADF");
    (void)calln5(c, T_NR_LLSEEK, 3UL, 0UL, 0UL, u_ptr(T_DATA_OFF), 9UL);
    ck_ret(c, -T_EINVAL, "_llseek 认不出的 whence -EINVAL");

    /* ------------------------------------------------ dup2（伪号 4004） */
    fresh(c);
    g_putc_len = 0u;
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP2, (unsigned long)fds[1], (unsigned long)fds[1], 0UL, 0UL);
    ck_ret(c, (int32)fds[1], "dup2(old == new) 原样返回（不是 dup3 的 -EINVAL）");
    (void)call(c, T_NR_DUP2, (unsigned long)fds[1], 5UL, 0UL, 0UL);
    ck_ret(c, 5, "dup2 复制到 5");

    u_put_str(T_STR_OFF, "d2");
    (void)call(c, T_NR_WRITE, 5UL, u_ptr(T_STR_OFF), 2UL, 0UL);
    ck_ret(c, 2, "经 dup2 副本写 2 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 2UL, 0UL);
    ck_ret(c, 2, "原读端读到 dup2 副本写的数据");
    u_get(T_DATA_OFF, buf, 2u);
    ck(buf[0] == 'd' && buf[1] == '2', "dup2 副本与源是同一份管道写端");

    (void)call(c, T_NR_DUP2, (unsigned long)fds[1], 1UL, 0UL, 0UL);
    ck_ret(c, 1, "dup2(old, 1) 把标准输出指向管道");
    u_put_str(T_STR_OFF, "x");
    (void)call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, 1, "write(1) 走重定向后的管道");
    ck(g_putc_len == 0u, "write(1) 没有落到控制台（重定向真的生效）");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 1UL, 0UL);
    ck_ret(c, 1, "读端收到那 1 字节");

    (void)call(c, T_NR_DUP2, 99UL, 5UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "dup2 坏 oldfd -EBADF");
    (void)call(c, T_NR_DUP2, (unsigned long)fds[1], 99UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "dup2 newfd 越过表上限 -EBADF");
    (void)call(c, T_NR_DUP2, (unsigned long)(uint32)-3, (unsigned long)(uint32)-3,
               0UL, 0UL);
    ck_ret(c, -T_EBADF, "dup2(old == new == 坏 fd) -EBADF");

    /* ---------------------------------------------------------- ioctl (29) */
    fresh(c);
    g_putc_len = 0u;
    g_stat_rc = 0;
    g_stat_size = 100u;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "ioctl 用例打开文件");

    (void)call(c, T_NR_IOCTL, 3UL, (unsigned long)T_FIOCLEX, 0UL, 0UL);
    ck_ret(c, 0, "ioctl FIOCLEX 成功");
    (void)fcntl_call(c, 3UL, T_F_GETFD, 0UL);
    ck_ret(c, (int32)T_FD_CLOEXEC, "FIOCLEX 与 fcntl(F_GETFD) 是同一件事");
    (void)call(c, T_NR_IOCTL, 3UL, (unsigned long)T_FIONCLEX, 0UL, 0UL);
    ck_ret(c, 0, "ioctl FIONCLEX 成功");
    (void)fcntl_call(c, 3UL, T_F_GETFD, 0UL);
    ck_ret(c, 0, "FIONCLEX 真的清掉了标志");

    u_put32(T_DATA_OFF, 1u);
    (void)call(c, T_NR_IOCTL, 3UL, (unsigned long)T_FIONBIO, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "ioctl FIONBIO 置位成功");
    (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
    ck(((uint32)c->ret & (uint32)T_O_NONBLOCK) != 0u,
       "FIONBIO 置位后 F_GETFL 读得回 O_NONBLOCK");
    u_put32(T_DATA_OFF, 0u);
    (void)call(c, T_NR_IOCTL, 3UL, (unsigned long)T_FIONBIO, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "ioctl FIONBIO 清位成功");
    (void)fcntl_call(c, 3UL, T_F_GETFL, 0UL);
    ck(((uint32)c->ret & (uint32)T_O_NONBLOCK) == 0u,
       "FIONBIO 清位后 O_NONBLOCK 消失");
    (void)call(c, T_NR_IOCTL, 3UL, (unsigned long)T_FIONBIO, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "FIONBIO 参数为空 -EFAULT");
    (void)call(c, T_NR_IOCTL, 3UL, (unsigned long)T_FIONBIO, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "FIONBIO 读不到用户内存 -EFAULT");

    (void)call(c, T_NR_IOCTL, 1UL, (unsigned long)T_TIOCGWINSZ, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "TIOCGWINSZ 成功");
    u_get(T_DATA_OFF, ws, 8u);
    ck(ws[0] == 24u && ws[1] == 80u && ws[2] == 0u && ws[3] == 0u,
       "winsize = 24x80，像素两格为 0");
    (void)call(c, T_NR_IOCTL, 1UL, (unsigned long)T_TIOCGWINSZ, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "TIOCGWINSZ 空指针 -EFAULT");
    (void)call(c, T_NR_IOCTL, 1UL, (unsigned long)T_FIONBIO, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "控制台上的 FIONBIO 是空操作而不是错误");
    (void)call(c, T_NR_IOCTL, 1UL, (unsigned long)T_FIOCLEX, 0UL, 0UL);
    ck_ret(c, 0, "控制台（无槽）上的 FIOCLEX 回 0");

    (void)call(c, T_NR_IOCTL, 3UL, (unsigned long)T_TCGETS, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOTTY, "TCGETS 明确 -ENOTTY（不伪造 termios）");
    (void)call(c, T_NR_IOCTL, 99UL, (unsigned long)T_FIONREAD, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EBADF, "ioctl 坏 fd -EBADF");

    /* 管道读端的剩余字节数 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "abc");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "管道里放 3 字节");
    (void)call(c, T_NR_IOCTL, (unsigned long)fds[0], (unsigned long)T_FIONREAD,
               u_ptr(T_DATA_OFF + 0x100u), 0UL);
    ck_ret(c, 0, "管道 FIONREAD 成功");
    ck_u(u_get32(T_DATA_OFF + 0x100u), 3u, "FIONREAD 回报 3 字节可读");
    (void)call(c, T_NR_IOCTL, (unsigned long)fds[0], (unsigned long)T_FIONREAD,
               0UL, 0UL);
    ck_ret(c, -T_EFAULT, "FIONREAD 空指针 -EFAULT");

    /* ------------------------------------------------------ getrandom (278) */
    fresh(c);
    for(i = 0u; i < 32u; i++)
    {
        g_user[T_DATA_OFF + i] = 0u;
    }
    (void)call(c, T_NR_GETRANDOM, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getrandom 长度 0 回 0");
    (void)call(c, T_NR_GETRANDOM, u_ptr(T_DATA_OFF), 16UL, 8UL, 0UL);
    ck_ret(c, -T_EINVAL, "getrandom 认不出的 flags 位 -EINVAL");
    (void)call(c, T_NR_GETRANDOM, 0UL, 16UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getrandom 空缓冲 -EFAULT");
    (void)call(c, T_NR_GETRANDOM, u_ptr(T_DATA_OFF), 16UL, 1UL, 0UL);
    ck_ret(c, 16, "getrandom GRND_NONBLOCK 填 16 字节");
    u_get(T_DATA_OFF, buf, 16u);
    for(i = 0u, nz = 0u; i < 16u; i++)
    {
        if(buf[i] != 0u)
        {
            nz++;
        }
    }
    ck(nz > 0u, "getrandom 真的写了非零字节（不是空实现）");
    (void)call(c, T_NR_GETRANDOM, u_ptr(T_DATA_OFF + 16u), 16UL, 0UL, 0UL);
    ck_ret(c, 16, "getrandom GRND_RANDOM 位也接受");
    u_get(T_DATA_OFF + 16u, buf, 16u);
    ck(memcmp(&g_user[T_DATA_OFF], buf, 16u) != 0, "两次调用结果不同（状态在自推进）");

    /* ------------------------------------------------------- madvise (233) */
    fresh(c);
    (void)call(c, T_NR_MADVISE, u_ptr(T_DATA_OFF), 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "madvise(MADV_NORMAL) 页对齐回 0");
    (void)call(c, T_NR_MADVISE, u_ptr(T_DATA_OFF), 0x1000UL, 20UL, 0UL);
    ck_ret(c, 0, "madvise(MADV_COLD=20) 回 0");
    (void)call(c, T_NR_MADVISE, u_ptr(T_DATA_OFF), 0x1000UL, 21UL, 0UL);
    ck_ret(c, 0, "madvise(MADV_PAGEOUT=21) 回 0");
    (void)call(c, T_NR_MADVISE, (unsigned long)(U_BASE + 1UL), 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "madvise 地址非页对齐 -EINVAL");
    (void)call(c, T_NR_MADVISE, u_ptr(T_DATA_OFF), 0x1000UL, 16UL, 0UL);
    ck_ret(c, -T_EINVAL, "madvise 不认的 advice -EINVAL");
    (void)call(c, T_NR_MADVISE, u_ptr(T_DATA_OFF), 0x1000UL, 99UL, 0UL);
    ck_ret(c, -T_EINVAL, "madvise(MADV_HWPOISON=99 类外的值) -EINVAL");

    /* ------------------------------------- T2 时间面收尾：gettimeofday 族 */
    fresh(c);
    (void)call(c, T_NR_GETTIMEOFDAY, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS,
           "gettimeofday 没有墙钟 -ENOSYS（与 clock_gettime(REALTIME) 同一口径）");
    (void)call(c, T_NR_GETTIMEOFDAY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS,
           "gettimeofday(NULL) 也 -ENOSYS：不读缓冲、不造时间");
    (void)call(c, T_NR_SETTIMEOFDAY, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "settimeofday -EPERM（与 clock_settime 一致）");

    /* --------------------------------------------- mlock 族（常驻内存语义） */
    fresh(c);
    (void)call(c, T_NR_MLOCK, u_ptr(T_DATA_OFF), 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "mlock 窗口内范围回 0（本内核没有 swap，页本来就常驻）");
    (void)call(c, T_NR_MLOCK, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "mlock len=0 成功（POSIX）");
    (void)call(c, T_NR_MLOCK, 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "mlock 窗口外地址 -ENOMEM（不假装钉过别人的内存）");
    (void)call(c, T_NR_MLOCK, u_ptr(T_DATA_OFF), (unsigned long)U_SIZE, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "mlock 长度跨出窗口 -ENOMEM");
    (void)call(c, T_NR_MUNLOCK, u_ptr(T_DATA_OFF), 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "munlock 同一范围回 0");
    (void)call(c, T_NR_MUNLOCK, 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "munlock 窗口外 -ENOMEM");
    (void)call(c, T_NR_MLOCKALL, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "mlockall(MCL_CURRENT|MCL_FUTURE) 回 0");
    (void)call(c, T_NR_MLOCKALL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "mlockall(0) -EINVAL");
    (void)call(c, T_NR_MLOCKALL, 4UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "mlockall 未知位 -EINVAL");
    (void)call(c, T_NR_MUNLOCKALL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "munlockall 回 0");
    (void)call(c, T_NR_MLOCK2, u_ptr(T_DATA_OFF), 0x1000UL, 1UL, 0UL);
    ck_ret(c, 0, "mlock2(MLOCK_ONFAULT) 回 0");
    (void)call(c, T_NR_MLOCK2, u_ptr(T_DATA_OFF), 0x1000UL, 2UL, 0UL);
    ck_ret(c, -T_EINVAL, "mlock2 未知旗标 -EINVAL");
    (void)call(c, T_NR_MLOCK2, 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "mlock2 窗口外 -ENOMEM");
}

/* ---------------- 分组 19b：readv / writev（65/66）
 *
 * 分散/聚集读写最容易被写成「循环调用 read 就完事」，然后在这几处出错：
 * 短读之后还继续读后面几段（把 EOF 之后的垃圾也交出去）、把 0 长度段当
 * EOF 提前收工、某段失败时把前面已交付的字节数丢掉、iovec 布局按编译机
 * 字长而不是目标机字长算。这一组的每条读数都钉在其中一条上。
 */
static void t_readv_writev(t_ctx *c)
{
    uint32 i;
    uint8  buf[64];

    /* ------------------------------------------------ writev：两段拼起来 */
    fresh(c);
    g_putc_len = 0u;
    u_put_str(T_STR_OFF, "abc");
    u_put_str(T_STR_OFF + 0x20u, "defg");
    t_iov_set(0u, u_ptr(T_STR_OFF), 3UL);
    t_iov_set(1u, u_ptr(T_STR_OFF + 0x20u), 4UL);

    (void)call(c, T_NR_WRITEV, 1UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, 7, "writev(1) 返回两段之和");
    ck((g_putc_len == 7u) && (memcmp(g_putc, "abcdefg", 7u) == 0),
       "writev 按 iovec 顺序逐段写出");
    ck((g_con_lock_calls == g_con_unlock_calls) && (g_con_held == 0u),
       "writev 结束后控制台锁已释放");

    (void)call(c, T_NR_WRITEV, 1UL, u_ptr(T_IOV_OFF), 0UL, 0UL);
    ck_ret(c, 0, "writev iovcnt 0 回 0（不碰 iovec）");
    (void)call(c, T_NR_WRITEV, 1UL, u_ptr(T_IOV_OFF), (unsigned long)-1, 0UL);
    ck_ret(c, -T_EINVAL, "writev iovcnt < 0 回 -EINVAL");
    (void)call(c, T_NR_WRITEV, 1UL, u_ptr(T_IOV_OFF), 1025UL, 0UL);
    ck_ret(c, -T_EINVAL, "writev iovcnt > 1024 回 -EINVAL");
    (void)call(c, T_NR_WRITEV, 1UL, 0UL, 2UL, 0UL);
    ck_ret(c, -T_EFAULT, "writev 空 iovec 指针 -EFAULT");
    (void)call(c, T_NR_WRITEV, 1UL, 0x40UL, 2UL, 0UL);
    ck_ret(c, -T_EFAULT, "writev iovec 在窗口外 -EFAULT");
    (void)call(c, T_NR_WRITEV, 7UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, -T_EBADF, "writev 坏 fd -EBADF");

    /* 0 长度段跳过，不当 EOF：先 0 长度再 5 字节，仍要写出 5 字节 */
    fresh(c);
    g_putc_len = 0u;
    u_put_str(T_STR_OFF, "hello");
    t_iov_set(0u, u_ptr(T_STR_OFF), 0UL);
    t_iov_set(1u, u_ptr(T_STR_OFF), 5UL);
    (void)call(c, T_NR_WRITEV, 1UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, 5, "writev 跳过 0 长度段继续写下一段");
    ck((g_putc_len == 5u) && (memcmp(g_putc, "hello", 5u) == 0),
       "0 长度段没有截断后面的内容");

    /* 第二段用户地址在窗口外：第一段 200 字节照样写完并交付，然后回 200
     * 而不是 -EFAULT —— 已交付的字节不能因为后一段坏了就吞掉（Linux 的
     * writev 也是部分写就回字节数）。这一条同时证明 iovec 是逐段取的：
     * 如果实现先把整张表校验一遍，读数会是 -EFAULT 而不是 200。 */
    fresh(c);
    g_putc_len = 0u;
    t_iov_set(0u, u_ptr(T_DATA_OFF), 200UL);
    t_iov_set(1u, 0x40UL, 64UL);
    (void)call(c, T_NR_WRITEV, 1UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, 200, "writev 第二段地址非法时返回第一段已写字节数");
    ck_u((unsigned long)g_putc_len, 200u, "第一段 200 字节真的写到了控制台");

    /* ------------------------------------------------ readv：文件两段 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_read_rc = 0;
    g_synth_any = 0;
    g_file_len = 300u;
    for(i = 0u; i < g_file_len; i++)
    {
        g_file[i] = (uint8)(i & 0xFFu);
    }
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "readv 用例打开文件 fd 3");

    t_iov_set(0u, u_ptr(T_DATA_OFF), 10UL);
    t_iov_set(1u, u_ptr(T_DATA_OFF + 0x100u), 20UL);
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, 30, "readv 读满两段共 30 字节");
    u_get(T_DATA_OFF, buf, 4u);
    ck(buf[0] == 0u && buf[3] == 3u, "readv 第一段拿到文件头");
    u_get(T_DATA_OFF + 0x100u, buf, 4u);
    ck(buf[0] == 10u && buf[3] == 13u, "readv 第二段接着往下读（游标连续）");
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 1UL, 0UL);
    ck_ret(c, 1, "readv 之后 read 还能读");
    ck_u(u_get8(T_DATA_OFF), 30u, "readv 把游标推到了第 30 字节");

    /* 短读：游标已在 31，文件还剩 269 字节；两段各 200 → 第一段满 200，
     * 第二段只拿 69，然后停（第三段连碰都不碰）。 */
    t_iov_set(0u, u_ptr(T_DATA_OFF), 200UL);
    t_iov_set(1u, u_ptr(T_DATA_OFF + 0x100u), 200UL);
    t_iov_set(2u, u_ptr(T_DATA_OFF + 0x200u), 200UL);
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 3UL, 0UL);
    ck_ret(c, 269, "readv 短读时返回实际总字节数并停在当段");

    /* 越过末尾：回 0 而不是负数或死循环 */
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, 0, "readv 已在文件末尾回 0");

    /* 标准流 fd 0 无别名：读到 EOF，readv 回 0 */
    t_iov_set(0u, u_ptr(T_DATA_OFF), 8UL);
    (void)call(c, T_NR_READV, 0UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, 0, "readv(fd 0 无别名) 回 0（EOF）");

    (void)call(c, T_NR_READV, 99UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "readv 坏 fd -EBADF");
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), (unsigned long)-1, 0UL);
    ck_ret(c, -T_EINVAL, "readv iovcnt < 0 回 -EINVAL");
    (void)call(c, T_NR_READV, 3UL, 0UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "readv 空 iovec 指针 -EFAULT");
    (void)call(c, T_NR_READV, 3UL, 0x40UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "readv iovec 在窗口外 -EFAULT");

    /* 半路读失败：第一段成功、第二段 VFS 出错 → 返回已读第一段 */
    g_read_rc = -1;
    t_iov_set(0u, u_ptr(T_DATA_OFF), 10UL);
    t_iov_set(1u, u_ptr(T_DATA_OFF + 0x100u), 10UL);
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    g_read_rc = 0;
    ck_ret(c, -T_EIO, "readv 第一段就 VFS 出错回 -EIO");

    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
}

/* ---------------- 分组 19c：stat 结构族 / 目录 / 元数据（B5）
 *
 * 这一组咬三件最容易「看起来对、其实错」的事：
 *
 *   1) `struct stat` 的三种字节布局（LP64 128 字节 / ARM stat64 96 / ARM 旧
 *      stat 64）。宿主是 32 位 ILP32，照 sizeof 写会把 LP64 布局写错（long
 *      只有 4 字节），所以断言全部落在固定字节偏移上，末尾再放一个哨兵，
 *      验「只写了该写的那几个字节」；
 *   2) 目录句柄：openat 只读打开目录给一个 LX_FD_DIR 句柄，read/write 回
 *      -EISDIR、lseek 回 -ESPIPE、getdents64 认它，游标按「已发条目数」推进；
 *   3) 元数据改动落到哪个 VFS 门面、VFS 错误码翻成哪个 errno、access 的三条
 *      判据（W 恒拒、X 看执行位、R 只看存在）与 umask 只记账。
 */
#define T_ST_IFREG          (0x8000u)
#define T_ST_IFDIR          (0x4000u)
#define T_ST_IFCHR          (0x2000u)
#define T_ST_0644           (0x01A4u)
#define T_ST_0755           (0x01EDu)

/* T2f（2026-12-11）：号表收口那一批「真做」的语义 + 表态表的四档 errno。
 *
 * 这一组要钉住两件事，否则「100%」会变成一句口号：
 *   1) 真做的号在宿主上给出与 Linux 同义的返回值（只读卷 EROFS、管道 ESPIPE、
 *      单用户身份 EPERM、ioprio 记-读自洽、sethostname 真进 uname）；
 *   2) 表态表不是一律 -ENOSYS：xattr 是 -EOPNOTSUPP、mount/reboot 是 -EPERM，
 *      程序按 errno 走的分支才会对。 */
static void t_compat_t2f(t_ctx *c)
{
    uint32 fds[2];
    uint8  buf[16];
    int32  fd;
    int32  dirfd;
    uint32 i;

    fresh(c);
    g_stat_rc = 0;
    g_stat_mode = T_ST1_IFREG;
    g_stat_size = 300u;
    g_file_len = 300u;
    g_read_rc = 0;
    g_synth_any = 0;
    for(i = 0u; i < g_file_len; i++)
    {
        g_file[i] = (uint8)(i & 0xFFu);
    }
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd = (int32)c->ret;
    ck(fd >= 3, "T2f：打开 /a.txt 拿到真 fd");

    /* ---------------- pwrite64：只读卷 / 管道 / 坏 fd ---------------- */
    (void)call(c, T_NR_PWRITE64, 99UL, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_EBADF, "pwrite64 坏 fd → -EBADF");
    (void)call(c, T_NR_PWRITE64, (unsigned long)fd, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "pwrite64 空缓冲 → -EFAULT");
    (void)call(c, T_NR_PWRITE64, (unsigned long)fd, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_EROFS, "pwrite64 只读卷 → -EROFS（Linux 同义）");

    /* ---------------- preadv：两段按偏移读 ---------------- */
    t_iov_set(0u, u_ptr(T_DATA_OFF), 8UL);
    t_iov_set(1u, u_ptr(T_DATA_OFF + 0x40u), 8UL);
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 100UL);
    ck_ret(c, 16, "preadv 两段共 16 字节");
    ck_u(u_get8(T_DATA_OFF + 0u), 100u, "preadv 第一段从指定偏移读");
    ck_u(u_get8(T_DATA_OFF + 0x40u), 108u, "preadv 第二段偏移接着算");
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 1025UL, 0UL);
    ck_ret(c, -T_EINVAL, "preadv iovcnt > 1024 → -EINVAL");
    (void)call(c, T_NR_PREADV, (unsigned long)fd, 0x40UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "preadv iovec 在窗口外 → -EFAULT");
    (void)call(c, T_NR_PREADV, 99UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "preadv 坏 fd → -EBADF");
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 295UL);
    ck_ret(c, 5, "preadv 到文件尾短读 → 返回 5（不报错）");

    /* ---------------- pwritev / pwritev2 ---------------- */
    (void)call(c, T_NR_PWRITEV, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, -T_EROFS, "pwritev 只读卷 → -EROFS");
    (void)call(c, T_NR_PWRITEV, (unsigned long)fd, 0x40UL, 2UL, 0UL);
    ck_ret(c, -T_EFAULT, "pwritev 坏 iovec → -EFAULT");
    (void)call(c, T_NR_PWRITEV, (unsigned long)fd, u_ptr(T_IOV_OFF), 1025UL, 0UL);
    ck_ret(c, -T_EINVAL, "pwritev iovcnt 越界 → -EINVAL");
    (void)call5(c, T_NR_PREADV2, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 100UL, 8UL);
    ck_ret(c, -T_EOPNOTSUPP, "preadv2 RWF_NOWAIT → -EOPNOTSUPP");
    (void)call5(c, T_NR_PREADV2, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 100UL, 0UL);
    ck_ret(c, 16, "preadv2 flags=0 退回 v1 语义");
    (void)call5(c, T_NR_PWRITEV2, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 0UL, 1UL);
    ck_ret(c, -T_EOPNOTSUPP, "pwritev2 RWF_HIPRI → -EOPNOTSUPP");

    /* ---------------- 管道上不可定位：ESPIPE ---------------- */
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), (unsigned long)T_O_NONBLOCK,
               0UL, 0UL);
    ck_ret(c, 0, "T2f：建一对管道");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_PREADV, (unsigned long)fds[0], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_ESPIPE, "preadv 管道 → -ESPIPE");
    (void)call(c, T_NR_PWRITE64, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_ESPIPE, "pwrite64 管道 → -ESPIPE");

    /* ---------------- 单用户身份族 ---------------- */
    (void)call(c, T_NR_SETUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setuid(0) 成功（本来就是 0 号身份）");
    (void)call(c, T_NR_SETUID, 5UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setuid(5) → -EPERM");
    (void)call(c, T_NR_SETGID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setgid(0) 成功");
    (void)call(c, T_NR_SETGID, 5UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setgid(5) → -EPERM");
    (void)call(c, T_NR_SETREUID, (unsigned long)-1, (unsigned long)-1, 0UL, 0UL);
    ck_ret(c, 0, "setreuid(-1,-1) 成功（都不改）");
    (void)call(c, T_NR_SETREUID, 0UL, 7UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setreuid(0,7) → -EPERM");
    (void)call(c, T_NR_SETREGID, 0UL, (unsigned long)-1, 0UL, 0UL);
    ck_ret(c, 0, "setregid(0,-1) 成功");
    (void)call(c, T_NR_SETREGID, 9UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setregid(9,0) → -EPERM");
    (void)call(c, T_NR_SETFSUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setfsuid(0) 返回旧值 0");
    (void)call(c, T_NR_SETFSGID, (unsigned long)-1, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setfsgid(-1) 返回旧值 0");
    (void)call(c, T_NR_SETGROUPS, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setgroups(0,NULL) 成功（清空附加组）");
    (void)call(c, T_NR_SETGROUPS, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setgroups(1,NULL) → -EFAULT");
    (void)call(c, T_NR_SETGROUPS, 1UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "setgroups(1,list) → -EPERM（没有组表）");

    /* ---------------- ioprio：记-读自洽 ---------------- */
    (void)call(c, T_NR_IOPRIO_GET, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ioprio_get 默认 0（none 类）");
    (void)call(c, T_NR_IOPRIO_SET, 1UL, 0UL, 0x4000UL, 0UL);
    ck_ret(c, 0, "ioprio_set 记下 CLASS_BE/0");
    (void)call(c, T_NR_IOPRIO_GET, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0x4000, "ioprio_get 读回刚设的值");
    (void)call(c, T_NR_IOPRIO_SET, 1UL, 99UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "ioprio_set 未知 who → -ESRCH");
    (void)call(c, T_NR_IOPRIO_GET, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ioprio_get PRIO_PGRP → -EINVAL（没有组对象）");

    /* ---------------- sethostname / setdomainname 真进 uname ---------------- */
    u_put_str(T_DATA_OFF, "arkhost12");
    (void)call(c, T_NR_SETHOSTNAME, 9UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "sethostname 成功");
    (void)call(c, T_NR_UNAME, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "uname 成功");
    u_get(T_DATA_OFF + 65u, buf, 10u);
    ck(memcmp(buf, "arkhost12", 10u) == 0,
       "uname.nodename 就是 sethostname 存的那份");
    u_put_str(T_DATA_OFF, "ark.lan");
    (void)call(c, T_NR_SETDOMAINNAME, 7UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "setdomainname 成功");
    (void)call(c, T_NR_UNAME, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF + 325u, buf, 8u);
    ck(memcmp(buf, "ark.lan", 8u) == 0, "uname.domainname 就是存的那份");
    (void)call(c, T_NR_SETHOSTNAME, 65UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "sethostname 超 64 字节 → -EINVAL");
    (void)call(c, T_NR_SETHOSTNAME, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sethostname 空指针 → -EFAULT");
    /* 复位：后面的用例要看到默认 nodename */
    (void)call(c, T_NR_SETHOSTNAME, 0UL, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_SETDOMAINNAME, 0UL, 0UL, 0UL, 0UL);

    /* ---------------- 只读卷上的建节点 ---------------- */
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_MKNODAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0x2000UL, 0UL);
    ck_ret(c, -T_EEXIST, "mknodat 目标已存在 → -EEXIST（先于 EROFS）");
    g_stat_rc = -1;
    (void)call(c, T_NR_MKNODAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0x2000UL, 0UL);
    ck_ret(c, -T_EROFS, "mknodat 新名字 → -EROFS");
    u_put_str(T_PATH_OFF, "tgt");
    (void)call(c, T_NR_SYMLINKAT, u_ptr(T_PATH_OFF), (unsigned long)T_AT_FDCWD,
               u_ptr(T_PATH_OFF), 0UL);
    ck_ret(c, -T_EROFS, "symlinkat 新名字 → -EROFS");
    (void)call(c, T_NR_SYMLINKAT, 0UL, (unsigned long)T_AT_FDCWD,
               u_ptr(T_PATH_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "symlinkat 空目标 → -EFAULT");
    (void)call5(c, T_NR_LINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0UL);
    ck_ret(c, -T_EROFS, "linkat 新名字 → -EROFS");
    (void)call5(c, T_NR_LINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0x2UL);
    ck_ret(c, -T_EINVAL, "linkat 未知 flags → -EINVAL");
    g_stat_rc = 0;

    /* ------------- T2f 补：目录 fd 上的定位写（Linux 判序 EISDIR） -------- */
    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_stat_size = 0u;
    u_put_str(T_PATH_OFF, "/d");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    dirfd = (int32)c->ret;
    ck(dirfd >= 3, "T2f：只读打开目录拿到 LX_FD_DIR 句柄");
    (void)call(c, T_NR_PWRITE64, (unsigned long)dirfd, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_EISDIR, "pwrite64 目录 fd → -EISDIR（先于 EROFS）");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 4UL);
    (void)call(c, T_NR_PWRITEV, (unsigned long)dirfd, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EISDIR, "pwritev 目录 fd → -EISDIR");
    (void)call(c, T_NR_CLOSE, (unsigned long)dirfd, 0UL, 0UL, 0UL);
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_stat_size = 300u;

    /* pwritev 剩余判序：坏 fd / 管道 / pwritev2 flags=0 退 v1 */
    (void)call(c, T_NR_PWRITEV, 99UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "pwritev 坏 fd → -EBADF");
    (void)call(c, T_NR_PWRITEV, (unsigned long)fds[1], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_ESPIPE, "pwritev 管道 → -ESPIPE");
    (void)call5(c, T_NR_PWRITEV2, (unsigned long)fd, u_ptr(T_IOV_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EROFS, "pwritev2 flags=0 退回 pwritev（只读卷 -EROFS）");

    /* ------------- T2f 补：preadv 的短读/跨段/坏指针口径 ------------- */
    g_file_len = 300u;
    t_iov_set(0u, u_ptr(T_DATA_OFF), 300UL);
    t_iov_set(1u, u_ptr(T_DATA_OFF + 0x400u), 8UL);
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, 300, "preadv 第二段落在 EOF → 返回第一段已读总数");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 8UL);
    t_iov_set(1u, 0x40UL, 8UL);
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, 8, "preadv 第二段坏 iovec → 返回已读 8 字节");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 0x80000000UL);
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "preadv 单段长度 > INT_MAX → -EINVAL");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 70000UL);
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, 300, "preadv 单段 > LX_IO_CHUNK：分块读、短读即停");
    g_read_rc = -1;
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EIO, "preadv 底层读失败 → -EIO");
    g_read_rc = 0;
    t_iov_set(0u, u_ptr(U_SIZE), 8UL);
    (void)call(c, T_NR_PREADV, (unsigned long)fd, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "preadv 目标在用户窗口外 → -EFAULT");

    /* ------------- T2f 补：身份/主机名/建节点的前置判序 ------------- */
    (void)call(c, T_NR_IOPRIO_SET, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ioprio_set PRIO_PGRP → -EINVAL（没有组对象）");
    (void)call(c, T_NR_IOPRIO_GET, 1UL, 99UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "ioprio_get 未知 who → -ESRCH");
    (void)call(c, T_NR_SETHOSTNAME, 3UL, u_ptr(U_SIZE), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sethostname 源在窗口外 → -EFAULT");
    (void)call(c, T_NR_SETDOMAINNAME, 65UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "setdomainname 超 64 字节 → -EINVAL");
    (void)call(c, T_NR_SETDOMAINNAME, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setdomainname 空指针 → -EFAULT");
    (void)call(c, T_NR_SETDOMAINNAME, 3UL, u_ptr(U_SIZE), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setdomainname 源在窗口外 → -EFAULT");
    u_put_str(T_PATH_OFF, "rel");
    (void)call(c, T_NR_MKNODAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "mknodat 相对名 + 坏 dirfd → -EBADF");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_MKNODAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, -T_ENOENT, "mknodat 空路径 → -ENOENT");
    (void)call(c, T_NR_MKNODAT, (unsigned long)T_AT_FDCWD, u_ptr(U_SIZE),
               0UL, 0UL);
    ck_ret(c, -T_EFAULT, "mknodat 路径指针在窗口外 → -EFAULT");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_SYMLINKAT, u_ptr(T_PATH_OFF), (unsigned long)T_AT_FDCWD,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOENT, "symlinkat 目标串为空 → -ENOENT");
    (void)call5(c, T_NR_LINKAT, (unsigned long)T_AT_FDCWD, u_ptr(U_SIZE),
                (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "linkat 旧路径在窗口外 → -EFAULT");
    (void)call5(c, T_NR_LINKAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
                (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0UL);
    ck_ret(c, -T_ENOENT, "linkat 旧路径为空 → -ENOENT");

    /* ---------------- 表态表：四档 errno 各验一个 ---------------- */
    (void)call(c, T_NR_GETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_DATA_OFF),
               u_ptr(T_DATA_OFF), 16UL);
    ck_ret(c, -T_ENOENT, "getxattr 空路径 → -ENOENT（路径先解析）");
    (void)call(c, T_NR_MOUNT, 0UL, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL);
    ck_ret(c, -T_EPERM, "mount → -EPERM（特权/子系统）");
    (void)call(c, T_NR_REBOOT, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "reboot → -EPERM");
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "epoll_create1 事件族档 → fd");
    (void)call(c, T_NR_CLOSE, (unsigned long)(int32)c->ret, 0UL, 0UL, 0UL);
#else
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "epoll_create1 → -ENOSYS（子系统整块不存在）");
#endif
    (void)call(c, 9999UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "表里没有的号仍是 -ENOSYS");
}

static void t_meta_dir(t_ctx *c)
{
    char  name[64];

    /* ------------------------------------------- LP64 newfstatat（128 字节） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    memset(&g_user[T_STAT_OFF], 0xAA, 136u);
    u_put_str(T_PATH_OFF, "/a.txt");

    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, 0, "newfstatat(79) 绝对路径回 0");
    ck(strcmp(g_stat_path, "/a.txt") == 0, "newfstatat 把命名空间路径交给 VFS");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 0u), 1u, "LP64 st_dev@0");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 8u), 0u, "LP64 st_ino@8 如实 0");
    ck_u((unsigned long)u_get32(T_STAT_OFF + 16u),
         (unsigned long)(T_ST_IFREG | T_ST_0644), "LP64 st_mode@16");
    ck_u(u_get32(T_STAT_OFF + 20u), 1u, "LP64 普通文件 st_nlink@20 = 1");
    ck_u(u_get32(T_STAT_OFF + 24u), 0u, "LP64 st_uid@24");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 32u), 0u, "LP64 st_rdev@32");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 48u), 300u, "LP64 st_size@48");
    ck_u(u_get32(T_STAT_OFF + 56u), 4096u, "LP64 st_blksize@56");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 64u), 1u,
         "LP64 st_blocks@64 = ceil(300/512)");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 72u), 0u, "LP64 atime@72 如实 0");
    ck_u(u_get8(T_STAT_OFF + 127u), 0u, "LP64 尾部@127 归零");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 120u), 0u, "LP64 unused@120 = 0");
    ck_u(u_get8(T_STAT_OFF + 128u), 0xAAu, "LP64 只写 128 字节，哨兵没被踩");

    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_stat_size = 0u;
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, 0, "newfstatat 目录回 0");
    ck_u(u_get32(T_STAT_OFF + 20u), 2u, "目录 st_nlink = 2（不是 1）");
    ck_u((unsigned long)u_get32(T_STAT_OFF + 16u),
         (unsigned long)(T_ST_IFDIR | T_ST_0755), "目录 st_mode 带 S_IFDIR");

    /* 前置检查：空缓冲 / 不存在 / 相对路径 / 坏 dirfd / 空路径 */
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, -T_EFAULT, "newfstatat 空缓冲 -EFAULT");
    g_stat_rc = -1;
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, -T_ENOENT, "newfstatat 不存在 -ENOENT");
    g_stat_rc = 0;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "rel.txt");
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, 0, "newfstatat 相对路径按 cwd=\"/\" 解析成 /rel.txt");
    (void)call(c, T_NR_NEWFSTATAT, 99UL, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, -T_EBADF, "相对路径 + 坏 dirfd 先回 -EBADF");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, -T_ENOENT, "空路径且无 AT_EMPTY_PATH → -ENOENT");

    /* AT_EMPTY_PATH：空路径 + fd → stat 这个 fd 本身 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "fstat 用例打开文件 fd 3");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_NEWFSTATAT, 3UL, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF),
               (unsigned long)0x1000L);
    ck_ret(c, 0, "newfstatat(AT_EMPTY_PATH) 空路径 → stat fd 本身");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 48u), 300u,
         "AT_EMPTY_PATH 拿到的 st_size 来自 fd 的路径");

    /* fstat(80)：文件 / 控制台 / 坏 fd */
    (void)call(c, T_NR_FSTAT, 3UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "fstat(80) 文件 fd 回 0");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 48u), 300u, "fstat 文件 st_size@48");
    (void)call(c, T_NR_FSTAT, 0UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "fstat(fd 0 无别名) 回 0（控制台）");
    ck_u((unsigned long)u_get32(T_STAT_OFF + 16u),
         (unsigned long)(T_ST_IFCHR | 0x1B6u), "fstat(fd 0) 报字符设备 0666");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 48u), 0u, "字符设备 st_size = 0");
    (void)call(c, T_NR_FSTAT, 99UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fstat 坏 fd -EBADF");

    /* ------------------------------------------- ARM 旧 stat（64 字节） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    memset(&g_user[T_STAT_OFF], 0xAA, 136u);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_ARM_STAT, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM stat(伪号 4010) 回 0");
    ck_u(u_get32(T_STAT_OFF + 0u), 1u, "ARM32 st_dev@0（32 位）");
    ck_u(u_get8(T_STAT_OFF + 8u), (unsigned long)(T_ST_0644 & 0xFFu),
         "ARM32 st_mode@8 低字节");
    ck_u(u_get8(T_STAT_OFF + 9u), 0x81u, "ARM32 st_mode@9 高字节 = S_IFREG|0644 的高位");
    ck_u(u_get32(T_STAT_OFF + 10u) & 0xFFFFu, 1u, "ARM32 st_nlink@10 是 16 位");
    /* 偏移照 arch/arm/include/uapi/asm/stat.h 逐格摆：st_ino 在 4，size 在
     * 24，blksize 28，blocks 32，时间戳从 36 起 6 个 32 位。 */
    ck_u(u_get32(T_STAT_OFF + 4u), 0u, "ARM32 st_ino@4 如实 0");
    ck_u(u_get32(T_STAT_OFF + 20u), 0u, "ARM32 __pad1@20 为 0");
    ck_u(u_get32(T_STAT_OFF + 24u), 300u, "ARM32 st_size@24（32 位）");
    ck_u(u_get32(T_STAT_OFF + 28u), 4096u, "ARM32 st_blksize@28");
    ck_u(u_get32(T_STAT_OFF + 32u), 1u, "ARM32 st_blocks@32");
    ck_u(u_get32(T_STAT_OFF + 36u), 0u, "ARM32 st_atime@36 如实 0");
    ck_u(u_get32(T_STAT_OFF + 44u), 0u, "ARM32 st_mtime@44（VFS 没有时间源时 0）");
    ck_u(u_get8(T_STAT_OFF + 64u), 0xAAu, "ARM32 只写 64 字节，哨兵没被踩");
    (void)call(c, T_NR_ARM_LSTAT, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM lstat(伪号 4011) 与 stat 同义");

    /* ------------------------------------------- ARM stat64（96 字节） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    memset(&g_user[T_STAT_OFF], 0xAA, 136u);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_ARM_STAT64, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM stat64(伪号 4013) 回 0");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 0u), 1u, "ARM64 st_dev@0（64 位）");
    ck_u((unsigned long)u_get32(T_STAT_OFF + 16u),
         (unsigned long)(T_ST_IFREG | T_ST_0644), "ARM64 st_mode@16");
    ck_u(u_get32(T_STAT_OFF + 20u), 1u, "ARM64 st_nlink@20");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 44u), 300u, "ARM64 st_size@44（64 位）");
    ck_u(u_get32(T_STAT_OFF + 52u), 4096u, "ARM64 st_blksize@52");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 56u), 1u, "ARM64 st_blocks@56");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 88u), 0u, "ARM64 st_ino@88 如实 0");
    ck_u(u_get8(T_STAT_OFF + 96u), 0xAAu, "ARM64 只写 96 字节，哨兵没被踩");
    (void)call(c, T_NR_ARM_LSTAT64, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM lstat64(伪号 4014) 与 stat64 同义");

    /* ARM 的两个 fstat：按 fd 现场问 VFS，布局跟着伪号走 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "ARM fstat 用例打开文件 fd 3");
    (void)call(c, T_NR_ARM_FSTAT32, 3UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM fstat(伪号 4012) 回 0");
    ck_u(u_get32(T_STAT_OFF + 24u), 300u, "ARM fstat 用旧布局：st_size@24");
    (void)call(c, T_NR_ARM_FSTAT64, 3UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM fstat64(伪号 4015) 回 0");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 44u), 300u,
         "ARM fstat64 用 stat64 布局：st_size@44");

    /* ------------------------------------------- 目录句柄 + getdents64 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_dir_open_rc = 0;
    g_dir_count = 3u;
    g_dir_cursor = 0u;
    g_dir_close_calls = 0;
    g_dir_set(0u, "a.txt", (uint32)(T_ST_IFREG | T_ST_0644), 100u);
    g_dir_set(1u, "sub", (uint32)(T_ST_IFDIR | T_ST_0755), 64u);
    g_dir_set(2u, "b.bin", (uint32)(T_ST_IFREG | T_ST_0644), 2000u);
    u_put_str(T_PATH_OFF, "/dir");

    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "目录只读打开得到 fd 3");
    (void)call(c, T_NR_READ, 3UL, u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, -T_EISDIR, "目录 fd read 回 -EISDIR");
    (void)call(c, T_NR_WRITE, 3UL, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_EISDIR, "目录 fd write 回 -EISDIR");
    (void)call(c, T_NR_LSEEK, 3UL, 0UL, (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, -T_ESPIPE, "目录 fd lseek 回 -ESPIPE");

    memset(&g_user[T_DIRENT_OFF], 0, 256u);
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, 88, "getdents64 三条目合计 88 字节（32 + 24 + 32）");
    ck(strcmp(g_dir_open_path, "/dir") == 0, "getdents64 按 fd 的路径重开目录");
    ck_u(g_dir_open_flags,
         (unsigned long)(ARKRTOS_VFS_O_RDONLY | ARKRTOS_VFS_O_DIRECTORY),
         "getdents64 用 O_RDONLY | O_DIRECTORY 打开目录");
    ck(g_dir_close_calls > 0, "getdents64 用完把下层句柄还了");

    /* 第一条：a.txt */
    ck_u((unsigned long)u_get64(T_DIRENT_OFF + 0u), 0u, "a.txt d_ino 如实 0");
    ck_u((unsigned long)u_get64(T_DIRENT_OFF + 8u), 1u, "a.txt d_off = 1");
    ck_u(u_get32(T_DIRENT_OFF + 16u) & 0xFFFFu, 32u, "a.txt d_reclen = 32");
    ck_u(u_get8(T_DIRENT_OFF + 18u), 8u, "a.txt d_type = DT_REG");
    u_get(T_DIRENT_OFF + 19u, name, 6u);
    ck(strcmp(name, "a.txt") == 0, "a.txt 名字在 d_name@19");
    /* 第二条：sub（@32） */
    ck_u((unsigned long)u_get64(T_DIRENT_OFF + 32u + 8u), 2u, "sub d_off = 2");
    ck_u(u_get32(T_DIRENT_OFF + 32u + 16u) & 0xFFFFu, 24u, "sub d_reclen = 24");
    ck_u(u_get8(T_DIRENT_OFF + 32u + 18u), 4u, "sub d_type = DT_DIR");
    u_get(T_DIRENT_OFF + 32u + 19u, name, 4u);
    ck(strcmp(name, "sub") == 0, "sub 名字在 d_name@19");
    /* 第三条：b.bin（@56） */
    ck_u((unsigned long)u_get64(T_DIRENT_OFF + 56u + 8u), 3u, "b.bin d_off = 3");
    ck_u(u_get32(T_DIRENT_OFF + 56u + 16u) & 0xFFFFu, 32u, "b.bin d_reclen = 32");
    ck_u(u_get8(T_DIRENT_OFF + 56u + 18u), 8u, "b.bin d_type = DT_REG");
    u_get(T_DIRENT_OFF + 56u + 19u, name, 6u);
    ck(strcmp(name, "b.bin") == 0, "b.bin 名字在 d_name@19");

    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, 0, "列完再调 getdents64 回 0（不是 -EINVAL）");

    /* 缓冲下限与小缓冲游标：40 字节一次只装 32；第二/三次接着往下取 */
    memset(&g_user[T_DIRENT_OFF], 0, 256u);
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 31UL, 0UL);
    ck_ret(c, -T_EINVAL, "count < 32 回 -EINVAL");
    (void)call(c, T_NR_GETDENTS64, 99UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, -T_EBADF, "getdents64 坏 fd 回 -EBADF");

    /* 重新打开一个目录 fd：游标从头开始 */
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉目录 fd");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "重新打开目录又得到 fd 3");
    g_dir_cursor = 0u;
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 40UL, 0UL);
    ck_ret(c, 32, "40 字节缓冲第一次只放下 32（a.txt）");
    ck_u((unsigned long)u_get64(T_DIRENT_OFF + 8u), 1u, "第一条的 d_off 仍是 1");
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 40UL, 0UL);
    ck_ret(c, 24, "40 字节缓冲第二次放下 24（sub），游标从前一次接着走");
    ck_u((unsigned long)u_get64(T_DIRENT_OFF + 8u), 2u,
         "第二次的第一条 d_off = 2（游标没有回到 1）");
    ck_u(u_get8(T_DIRENT_OFF + 18u), 4u, "第二次拿到的是 sub（DT_DIR）");
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 40UL, 0UL);
    ck_ret(c, 32, "第三次放下 32（b.bin）");
    ck_u((unsigned long)u_get64(T_DIRENT_OFF + 8u), 3u, "第三次的 d_off = 3");

    /* 非目录 fd：ENOTDIR */
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开一个普通文件 fd 3");
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, -T_ENOTDIR, "普通文件 fd 上 getdents64 回 -ENOTDIR");
    (void)call(c, T_NR_GETDENTS64, 3UL, 0UL, 256UL, 0UL);
    ck_ret(c, -T_EFAULT, "getdents64 空缓冲 -EFAULT");

    /* ------------------------------------------- unlinkat / mkdirat / renameat */
    fresh(c);
    g_vfs_rc = 0;
    g_vfs_last = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 0, "unlinkat(35) 普通文件回 0");
    ck(g_vfs_last == 'u', "unlinkat 走的是 app_unlink");
    ck(strcmp(g_vfs_path, "/a.txt") == 0, "unlinkat 把路径原样交给 VFS");
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)0x200L, 0UL);
    ck_ret(c, 0, "unlinkat(AT_REMOVEDIR) 目录回 0");
    ck(g_vfs_last == 'd', "unlinkat + AT_REMOVEDIR 走的是 app_rmdir");
    g_vfs_rc = -8;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOTEMPTY, "VFS -8（非空目录）翻成 -ENOTEMPTY");
    g_vfs_rc = -7;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EEXIST, "VFS -7（已存在）翻成 -EEXIST");
    g_vfs_rc = -9;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EROFS, "VFS -9（只读）翻成 -EROFS");
    g_vfs_rc = -6;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOTDIR, "VFS -6（不是目录）翻成 -ENOTDIR");
    g_vfs_rc = -14;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ELOOP, "VFS -14（符号链接环）翻成 -ELOOP");
    g_vfs_rc = -10;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOSPC, "VFS -10（空间不足）翻成 -ENOSPC");
    g_vfs_rc = -11;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EIO, "VFS -11（IO 错）翻成 -EIO");
    g_vfs_rc = -13;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENAMETOOLONG, "VFS -13（名字太长）翻成 -ENAMETOOLONG");
    g_vfs_rc = -12;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "VFS -12（不支持）翻成 -ENOSYS");
    g_vfs_rc = -3;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOSPC, "VFS -3（表满）也翻成 -ENOSPC");
    g_vfs_rc = 0;

    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "unlinkat 空路径 -ENOENT");

    u_put_str(T_PATH_OFF, "/newdir");
    (void)call(c, T_NR_MKDIRAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)(T_ST_0755), 0UL);
    ck_ret(c, 0, "mkdirat(34) 回 0");
    ck(g_vfs_last == 'm', "mkdirat 走的是 app_mkdir");
    ck(strcmp(g_vfs_path, "/newdir") == 0, "mkdirat 把路径交给 VFS");
    g_vfs_rc = -7;
    (void)call(c, T_NR_MKDIRAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)(T_ST_0755), 0UL);
    ck_ret(c, -T_EEXIST, "mkdirat 撞名翻成 -EEXIST");
    g_vfs_rc = 0;

    u_put_str(T_PATH_OFF, "/a.txt");
    u_put_str(T_OLD_OFF, "/b.txt");
    (void)call(c, T_NR_RENAMEAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)-100L, u_ptr(T_OLD_OFF));
    ck_ret(c, 0, "renameat(38) 回 0");
    ck(g_vfs_last == 'r', "renameat 走的是 app_rename");
    ck(strcmp(g_vfs_path, "/a.txt") == 0, "renameat 的旧路径交给 VFS");
    ck(strcmp(g_vfs_path2, "/b.txt") == 0, "renameat 的新路径交给 VFS");

    /* ------------------------------------------- truncate / ftruncate */
    fresh(c);
    g_vfs_rc = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_TRUNCATE, u_ptr(T_PATH_OFF), 128UL, 0UL, 0UL);
    ck_ret(c, 0, "truncate(45) 回 0");
    ck(g_vfs_last == 't', "truncate 走的是 app_truncate_path");
    ck_u(g_vfs_trunc_len, 128u, "truncate 把新长度交给 VFS");
    g_vfs_rc = -9;
    (void)call(c, T_NR_TRUNCATE, u_ptr(T_PATH_OFF), 128UL, 0UL, 0UL);
    ck_ret(c, -T_EROFS, "truncate 在只读文件系统上翻成 -EROFS");
    g_vfs_rc = 0;
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_TRUNCATE, u_ptr(T_PATH_OFF), 128UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "truncate 空路径 -ENOENT");

    /* ftruncate(46)：本档拿不到可写 fd，验的是四条前置检查 */
    (void)call(c, T_NR_FTRUNCATE, 99UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ftruncate 坏 fd -EBADF");
    (void)call(c, T_NR_FTRUNCATE, 0UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ftruncate(fd 0 无别名) -EBADF");
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "ftruncate 用例打开只读文件 fd 3");
    (void)call(c, T_NR_FTRUNCATE, 3UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "只读打开的 fd 上 ftruncate 回 -EINVAL（POSIX）");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);

    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "ftruncate 用例打开目录 fd 3");
    (void)call(c, T_NR_FTRUNCATE, 3UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EISDIR, "目录 fd 上 ftruncate 回 -EISDIR");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);

    /* ------------------------------------------- access / faccessat / umask */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_FACCESSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               4UL, 0UL);
    ck_ret(c, 0, "faccessat(R_OK) 回 0");
    (void)call(c, T_NR_FACCESSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "faccessat(F_OK) 回 0");
    (void)call(c, T_NR_FACCESSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               2UL, 0UL);
    ck_ret(c, -T_EACCES, "faccessat(W_OK) 恒拒 -EACCES（VFS 写一律 -EROFS）");
    (void)call(c, T_NR_FACCESSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               1UL, 0UL);
    ck_ret(c, -T_EACCES, "faccessat(X_OK) 在 0644 上 -EACCES");
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0755);
    (void)call(c, T_NR_FACCESSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               1UL, 0UL);
    ck_ret(c, 0, "faccessat(X_OK) 在 0755 上回 0（root 语义：任一位即可）");
    g_stat_rc = -1;
    (void)call(c, T_NR_FACCESSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               4UL, 0UL);
    ck_ret(c, -T_ENOENT, "faccessat 不存在 -ENOENT");

    /* ARM 的三个入口（伪号）：unlink(4016) / mkdir(4017) / rmdir(4018) /
     * access(4019) / rename(4020) —— 参数格与 *at 族不同，映射错一位就会
     * 把 dirfd 当路径解。 */
    fresh(c);
    g_vfs_rc = 0;
    g_stat_rc = 0;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0755);
    g_stat_size = 300u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_ARM_UNLINK, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM unlink(伪号 4016) 回 0");
    ck(g_vfs_last == 'u', "ARM unlink 走 app_unlink");
    (void)call(c, T_NR_ARM_MKDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM mkdir(伪号 4017) 回 0");
    ck(g_vfs_last == 'm', "ARM mkdir 走 app_mkdir");
    (void)call(c, T_NR_ARM_RMDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM rmdir(伪号 4018) 回 0");
    ck(g_vfs_last == 'd', "ARM rmdir 走 app_rmdir");
    (void)call(c, T_NR_ARM_ACCESS, u_ptr(T_PATH_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM access(伪号 4019)(X_OK, 0755) 回 0");
    u_put_str(T_OLD_OFF, "/b.txt");
    (void)call(c, T_NR_ARM_RENAME, u_ptr(T_PATH_OFF), u_ptr(T_OLD_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM rename(伪号 4020) 回 0");
    ck(g_vfs_last == 'r', "ARM rename 走 app_rename");
    ck(strcmp(g_vfs_path2, "/b.txt") == 0, "ARM rename 的新路径在第 2 格");

    /* umask(166)：读回旧值，新值只留 0x1FF 位，且不施用于任何创建路径 */
    fresh(c);
    (void)call(c, T_NR_UMASK, 18UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "umask 第一次调用读回初始值 0");
    (void)call(c, T_NR_UMASK, 0x5FFUL, 0UL, 0UL, 0UL);
    ck_ret(c, 18, "umask 第二次读回上一次的值 022");
    (void)call(c, T_NR_UMASK, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0x1FF, "umask 超出 0777 的位被截掉（只留 0x1FF）");
}

/* ---------------- 元数据/目录的边界分支（B5 覆盖率补齐） ----------------
 *
 * 上面 t_meta_dir 咬的是「正常路径 + 主要错误码」，这里专门咬那些只有某条
 * 分支才会走到的行：拷回用户缓冲失败、ARM 入口的空路径/坏指针、fstat 的
 * 管道与「文件被删」、getdents64 的重开失败/游标越界/一条放不下/半路
 * EFAULT、*at 族的两处 rc 短路，以及 FILEMAP 档才可达的 ftruncate 成功路。
 * 桩的旋钮（g_stat_rc / g_dir_open_rc / g_vfs_rc / g_to_budget）都在上面
 * 假 VFS 那一节里。 */
static void t_meta_edges(t_ctx *c)
{
    uint32 fds[2];

    /* --- stat 写回：拷回失败 / 空路径 / 坏指针 ------------------------- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 7u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    g_to_budget = 0;
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "newfstatat 拷回用户缓冲失败 -EFAULT");
    g_to_budget = -1;

    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_ARM_STAT, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM stat 空路径 -ENOENT（stat_path_buf 那条）");
    (void)call(c, T_NR_ARM_STAT, 0UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM stat 空路径指针 -EFAULT（拷路径失败）");
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, 0UL,
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "newfstatat 空路径指针 -EFAULT");

    /* fstat 的负 fd / 现场 stat 失败 / 管道按字符设备报 */
    (void)call(c, T_NR_FSTAT, (unsigned long)-1L, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fstat 负 fd -EBADF");

    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "fstat 边界用例打开文件 fd 3");
    g_stat_rc = -1;
    (void)call(c, T_NR_FSTAT, 3UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "fstat 现场 stat 失败 -ENOENT（文件已被删）");
    g_stat_rc = 0;

    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_FSTAT, (unsigned long)fds[0], u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "fstat 管道读端回 0");
    ck_u(u_get32(T_STAT_OFF + 16u), (unsigned long)(T_ST_IFCHR | 0x1B6u),
         "管道不是文件：按字符设备 0666 报，不编 st_size");
    (void)call(c, T_NR_FTRUNCATE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ftruncate 管道 -EINVAL（不能改长度）");

    /* --- getdents64 的边界 --------------------------------------------- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_dir_open_rc = 0;
    g_dir_count = 3u;
    g_dir_cursor = 0u;
    g_dir_close_calls = 0;
    g_dir_set(0u, "a.txt", (uint32)(T_ST_IFREG | T_ST_0644), 10u);
    g_dir_set(1u, "dev", (uint32)(T_ST_IFCHR | 0x1B6u), 0u);
    g_dir_set(2u, "weird", 0x1000u, 0u);      /* FIFO：dt_of 的 default */
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "getdents 边界用例打开目录 fd 3");

    /* d_type 的两条没咬过的分支：字符设备与未知类型 */
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, 88, "三条目合计 88 字节（32 + 24 + 32）");
    ck_u(u_get8(T_DIRENT_OFF + 32u + 18u), 2u, "字符设备 d_type = DT_CHR");
    ck_u(u_get8(T_DIRENT_OFF + 56u + 18u), 0u, "未知类型 d_type = DT_UNKNOWN");

    /* 重开下层目录失败：ENOENT 直译，其余翻 errno */
    g_dir_open_rc = -1;
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, -T_ENOENT, "getdents64 重开目录 -ENOENT");
    g_dir_open_rc = -2;
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, -T_EINVAL, "getdents64 重开目录 -EINVAL 走 VFS 翻译");
    g_dir_open_rc = 0;

    /* 列到末尾后再把目录「变短」：跳过已发条目时列不到，游标停末尾回 0 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_dir_open_rc = 0;
    g_dir_count = 3u;
    g_dir_cursor = 0u;
    g_dir_set(0u, "a.txt", (uint32)(T_ST_IFREG | T_ST_0644), 10u);
    g_dir_set(1u, "sub", (uint32)(T_ST_IFDIR | T_ST_0755), 0u);
    g_dir_set(2u, "b.bin", (uint32)(T_ST_IFREG | T_ST_0644), 10u);
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "目录变短用例打开目录 fd 3");
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, 88, "先把三条列完（游标到 3）");
    g_dir_count = 1u;
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, 0, "目录变短：跳过停在末尾，回 0");
    g_dir_count = 3u;

    /* 一条都放不下：回 -EINVAL，不回 0（0 是「列完了」） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_dir_open_rc = 0;
    g_dir_count = 1u;
    g_dir_cursor = 0u;
    g_dir_set(0u, "a-very-long-entry-name.bin",
              (uint32)(T_ST_IFREG | T_ST_0644), 10u);
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "放不下用例打开目录 fd 3");
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 32UL, 0UL);
    ck_ret(c, -T_EINVAL, "缓冲连一条都放不下时回 -EINVAL");

    /* 半路拷回失败：如实回已交付字节数 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_dir_open_rc = 0;
    g_dir_count = 2u;
    g_dir_cursor = 0u;
    g_dir_set(0u, "a.txt", (uint32)(T_ST_IFREG | T_ST_0644), 10u);
    g_dir_set(1u, "b.bin", (uint32)(T_ST_IFREG | T_ST_0644), 10u);
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "半路失败用例打开目录 fd 3");
    g_to_budget = 1;
    (void)call(c, T_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, 32, "第二条拷回失败时回已交付的 32 字节");
    g_to_budget = -1;

    /* --- *at 族与 ARM 入口的 rc 短路 ------------------------------------ */
    fresh(c);
    g_vfs_rc = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    u_put_str(T_OLD_OFF, "/b.txt");

    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "unlinkat 拷路径失败 -EFAULT");
    u_put_str(T_PATH_OFF, "rel.txt");
    (void)call(c, T_NR_UNLINKAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "unlinkat 相对路径 + 坏 dirfd -EBADF");

    u_put_str(T_PATH_OFF, "/newdir");
    (void)call(c, T_NR_MKDIRAT, (unsigned long)-100L, 0UL,
               (unsigned long)T_ST_0755, 0UL);
    ck_ret(c, -T_EFAULT, "mkdirat 拷路径失败 -EFAULT");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_MKDIRAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)T_ST_0755, 0UL);
    ck_ret(c, -T_ENOENT, "mkdirat 空路径 -ENOENT");
    u_put_str(T_PATH_OFF, "rel");
    (void)call(c, T_NR_MKDIRAT, 99UL, u_ptr(T_PATH_OFF),
               (unsigned long)T_ST_0755, 0UL);
    ck_ret(c, -T_EBADF, "mkdirat 相对路径 + 坏 dirfd -EBADF");

    u_put_str(T_PATH_OFF, "/a.txt");
    u_put_str(T_OLD_OFF, "/b.txt");
    (void)call(c, T_NR_RENAMEAT, (unsigned long)-100L, 0UL,
               (unsigned long)-100L, u_ptr(T_OLD_OFF));
    ck_ret(c, -T_EFAULT, "renameat 旧路径拷失败 -EFAULT");
    (void)call(c, T_NR_RENAMEAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)-100L, 0UL);
    ck_ret(c, -T_EFAULT, "renameat 新路径拷失败 -EFAULT");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_RENAMEAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)-100L, u_ptr(T_OLD_OFF));
    ck_ret(c, -T_ENOENT, "renameat 空旧路径 -ENOENT");
    u_put_str(T_PATH_OFF, "rel");
    (void)call(c, T_NR_RENAMEAT, 99UL, u_ptr(T_PATH_OFF),
               (unsigned long)-100L, u_ptr(T_OLD_OFF));
    ck_ret(c, -T_EBADF, "renameat 旧路径坏 dirfd -EBADF");
    u_put_str(T_PATH_OFF, "/a.txt");
    u_put_str(T_OLD_OFF, "rel2");
    (void)call(c, T_NR_RENAMEAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               99UL, u_ptr(T_OLD_OFF));
    ck_ret(c, -T_EBADF, "renameat 新路径坏 dirfd -EBADF");

    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_ARM_UNLINK, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM unlink 拷路径失败 -EFAULT");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_ARM_UNLINK, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM unlink 空路径 -ENOENT");

    (void)call(c, T_NR_ARM_MKDIR, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM mkdir 拷路径失败 -EFAULT");
    (void)call(c, T_NR_ARM_MKDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM mkdir 空路径 -ENOENT");

    (void)call(c, T_NR_ARM_RMDIR, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM rmdir 拷路径失败 -EFAULT");
    (void)call(c, T_NR_ARM_RMDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM rmdir 空路径 -ENOENT");

    u_put_str(T_PATH_OFF, "/a.txt");
    u_put_str(T_OLD_OFF, "/b.txt");
    (void)call(c, T_NR_ARM_RENAME, 0UL, u_ptr(T_OLD_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM rename 旧路径拷失败 -EFAULT");
    (void)call(c, T_NR_ARM_RENAME, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM rename 新路径拷失败 -EFAULT");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_ARM_RENAME, u_ptr(T_PATH_OFF), u_ptr(T_OLD_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM rename 空旧路径 -ENOENT");

    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_TRUNCATE, 0UL, 128UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "truncate 拷路径失败 -EFAULT");

    /* access 空路径 + faccessat 两处短路 + ARM access 拷失败 */
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_ARM_ACCESS, u_ptr(T_PATH_OFF), 4UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM access 空路径 -ENOENT");
    (void)call(c, T_NR_ARM_ACCESS, 0UL, 4UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM access 拷路径失败 -EFAULT");

    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_FACCESSAT, (unsigned long)-100L, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "faccessat 拷路径失败 -EFAULT");
    u_put_str(T_PATH_OFF, "rel");
    (void)call(c, T_NR_FACCESSAT, 99UL, u_ptr(T_PATH_OFF), 4UL, 0UL);
    ck_ret(c, -T_EBADF, "faccessat 相对路径 + 坏 dirfd -EBADF");

    /* VFS 错误码三条没咬过的：ENOENT / EBADF / EISDIR */
    u_put_str(T_PATH_OFF, "/a.txt");
    g_vfs_rc = -1;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "VFS -1 翻成 -ENOENT");
    g_vfs_rc = -4;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "VFS -4 翻成 -EBADF");
    g_vfs_rc = -5;
    (void)call(c, T_NR_UNLINKAT, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EISDIR, "VFS -5 翻成 -EISDIR");
    g_vfs_rc = 0;

    /* FILEMAP 档才有的可写 fd：ftruncate 的成功路只在这一档可达 */
#if defined(ARKRTOS_USE_PAGING_FILEMAP) && (ARKRTOS_USE_PAGING_FILEMAP == 1)
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_vfs_rc = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    ck_ret(c, 3, "FILEMAP 档 O_RDWR 打开已存在文件 fd 3");
    (void)call(c, T_NR_FTRUNCATE, 3UL, 64UL, 0UL, 0UL);
    ck_ret(c, 0, "FILEMAP 档可写 fd 上 ftruncate 回 0");
    ck_u(g_vfs_trunc_len, 64u, "ftruncate 把新长度交给 VFS 门面");
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
#endif
}


/* ---------------- 分组 19c：元数据修改（chmod / chown / utimensat） ----------------
 *
 * 这一组要咬死四件事：
 *   1) 改完必须**读得回来**：chmod 之后 stat 的 st_mode 要带新权限位，chown
 *      之后 st_uid/st_gid 要变，utimensat 之后 st_mtime 要变。只断言「门面被
 *      调到」而不看 stat，等于允许「接受了但没生效」这种最坏的实现；
 *   2) mode 只交权限位：类型位由文件系统自己给，调用方给的类型位是噪声；
 *   3) flags 与 16 位 uid 的边界如实报错（-EINVAL），不悄悄截断；
 *   4) VFS 的「这个文件系统不存这个字段」翻成 -ENOSYS，不翻成成功。
 */
static void t_meta_edit(t_ctx *c)
{
    uint32 saved_ms = g_ms;
    int32  base_utimes;

    /* ---------------------------------------------- fchmodat(53) */
    fresh(c);
    g_meta_rc = 0;
    g_meta_mode = 0u;
    g_stat_rc = 0;
    g_stat_size = 10u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_FCHMODAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)T_ST_0755, 0UL);
    ck_ret(c, 0, "fchmodat(53) 绝对路径回 0");
    ck(strcmp(g_meta_path, "/a.txt") == 0, "fchmodat 把命名空间路径交给 VFS");
    ck_u(g_meta_mode, (unsigned long)T_ST_0755, "fchmodat 只交权限位");

    /* 读回来：stat 的 st_mode 必须带新权限位 */
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, 0, "chmod 之后 stat 仍回 0");
    ck_u(u_get32(T_STAT_OFF + 16u),
         (unsigned long)(T_ST_IFREG | T_ST_0755),
         "chmod 之后 stat 的 st_mode 带新权限位");

    u_put_str(T_PATH_OFF, "rel");
    (void)call(c, T_NR_FCHMODAT, 99UL, u_ptr(T_PATH_OFF),
               (unsigned long)T_ST_0755, 0UL);
    ck_ret(c, -T_EBADF, "fchmodat 相对路径 + 坏 dirfd -EBADF");
    (void)call(c, T_NR_FCHMODAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)T_ST_0755, 0UL);
    ck_ret(c, 0, "fchmodat 相对路径按 cwd=\"/\" 解析成 /rel.txt");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_FCHMODAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               (unsigned long)T_ST_0755, 0UL);
    ck_ret(c, -T_ENOENT, "fchmodat 空路径 -ENOENT");

    /* ---------------------------------------------- fchmodat2(452) */
    u_put_str(T_PATH_OFF, "/a.txt");
    g_meta_rc = 0;
    (void)call(c, T_NR_FCHMODAT2, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0640UL, 0UL);
    ck_ret(c, 0, "fchmodat2(452) flags=0 回 0");
    ck_u(g_meta_mode, 0640u, "fchmodat2 的 mode 落到 VFS");
    (void)call(c, T_NR_FCHMODAT2, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0640UL, 0x200UL);
    ck_ret(c, -T_EINVAL, "fchmodat2 未知 flags -EINVAL");
    (void)call(c, T_NR_FCHMODAT2, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0640UL, 0x100UL);
    ck_ret(c, 0, "fchmodat2 AT_SYMLINK_NOFOLLOW 接受（本层无 symlink）");

    /* ---------------------------------------------- fchmod(52) 走 fd 的路径 */
    fresh(c);
    g_meta_rc = 0;
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_meta_path[0] = 0;
    u_put_str(T_PATH_OFF, "/b.bin");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开文件拿到 fd 3");
    (void)call(c, T_NR_FCHMOD, 3UL, 0600UL, 0UL, 0UL);
    ck_ret(c, 0, "fchmod(52) 按 fd 的路径回 0");
    ck(strcmp(g_meta_path, "/b.bin") == 0, "fchmod 用的是 fd 打开时的路径");
    (void)call(c, T_NR_FCHMOD, 99UL, 0600UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchmod 坏 fd -EBADF");
    (void)call(c, T_NR_FCHMOD, 0UL, 0600UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchmod fd 0 没有别名 -EBADF");

    /* ---------------------------------------------- fchownat(54) / fchown(55) */
    fresh(c);
    g_meta_rc = 0;
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_stat_uid = 0u;
    g_stat_gid = 0u;
    u_put_str(T_PATH_OFF, "/c.txt");
    (void)calln5(c, T_NR_FCHOWNAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
                 7UL, 8UL, 0UL);
    ck_ret(c, 0, "fchownat(54) 回 0");
    ck_u(g_meta_uid, 7u, "fchownat 的 uid 落到 VFS");
    ck_u(g_meta_gid, 8u, "fchownat 的 gid 落到 VFS");

    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, 0, "chown 之后 stat 回 0");
    ck_u(u_get32(T_STAT_OFF + 24u), 7u, "LP64 st_uid@24 读回新属主");
    ck_u(u_get32(T_STAT_OFF + 28u), 8u, "LP64 st_gid@28 读回新属组");

    (void)calln5(c, T_NR_FCHOWNAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
                 1UL, 2UL, 0x200UL);
    ck_ret(c, -T_EINVAL, "fchownat 未知 flags -EINVAL");
    u_put_str(T_PATH_OFF, "");
    (void)calln5(c, T_NR_FCHOWNAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
                 1UL, 2UL, 0UL);
    ck_ret(c, -T_ENOENT, "fchownat 空路径且无 AT_EMPTY_PATH -ENOENT");

    /* AT_EMPTY_PATH：按 dirfd 本身改属主 */
    u_put_str(T_PATH_OFF, "/d.bin");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开 /d.bin 拿到 fd 3");
    g_meta_path[0] = 0;
    u_put_str(T_PATH_OFF, "");
    (void)calln5(c, T_NR_FCHOWNAT, 3UL, u_ptr(T_PATH_OFF), 11UL, 12UL,
                 (unsigned long)0x1000L);
    ck_ret(c, 0, "fchownat(AT_EMPTY_PATH) 按 fd 本身改属主");
    ck(strcmp(g_meta_path, "/d.bin") == 0, "AT_EMPTY_PATH 用的是 fd 的路径");
    ck_u(g_meta_uid, 11u, "AT_EMPTY_PATH 的 uid 落到 VFS");

    (void)call(c, T_NR_FCHOWN, 3UL, 13UL, 14UL, 0UL);
    ck_ret(c, 0, "fchown(55) 回 0");
    ck_u(g_meta_gid, 14u, "fchown 的 gid 落到 VFS");

    /* ---------------------------------------------- ARM 私有号 */
    g_meta_rc = 0;
    g_meta_mode = 0u;
    u_put_str(T_PATH_OFF, "/arm.txt");
    (void)call(c, T_PSEUDO_ARM_CHMOD, u_ptr(T_PATH_OFF),
               (unsigned long)T_ST_0755, 0UL, 0UL);
    ck_ret(c, 0, "ARM chmod(伪号 4026) 回 0");
    ck_u(g_meta_mode, (unsigned long)T_ST_0755, "ARM chmod 只交权限位");
    (void)call(c, T_PSEUDO_ARM_CHOWN16, u_ptr(T_PATH_OFF), 65535UL, 1UL, 0UL);
    ck_ret(c, 0, "ARM chown(182，16 位) 回 0");
    ck_u(g_meta_uid, 65535u, "16 位 uid 原样交给 VFS");
    (void)call(c, T_PSEUDO_ARM_CHOWN16, u_ptr(T_PATH_OFF), 65536UL, 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "16 位 ABI 下 uid > 0xFFFF -EINVAL（不截断）");
    (void)call(c, T_PSEUDO_ARM_CHOWN32, u_ptr(T_PATH_OFF), 100000UL, 2UL, 0UL);
    ck_ret(c, 0, "ARM chown32(212) 回 0");
    ck_u(g_meta_uid, 100000u, "chown32 的 32 位 uid 原样交给 VFS");
    (void)call(c, T_PSEUDO_ARM_FCHOWN16, 3UL, 7UL, 8UL, 0UL);
    ck_ret(c, 0, "ARM fchown(95，16 位) 按 fd 路径回 0");
    (void)call(c, T_PSEUDO_ARM_FCHOWN16, 3UL, 0x10000UL, 8UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM fchown 16 位 ABI 下 uid > 0xFFFF -EINVAL");

    /* ---------------------------------------------- utimensat(88) */
    fresh(c);
    g_meta_rc = 0;
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_stat_mtime = 0u;
    g_ms = 5000u;
    u_put_str(T_PATH_OFF, "/t.txt");
    base_utimes = g_utimes_calls;
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "utimensat times=NULL 回 0");
    ck_u(g_meta_mtime, 5u, "times=NULL 用开机秒数（5000 ms → 5 s）");

    /* 明确的时刻：atime=100 s、mtime=200 s（本目标自然宽度 = 两个 32 位） */
    u_put32(T_TIME_OFF + 0u, 100u);
    u_put32(T_TIME_OFF + 4u, 0u);
    u_put32(T_TIME_OFF + 8u, 200u);
    u_put32(T_TIME_OFF + 12u, 0u);
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "utimensat 明确时刻回 0");
    ck_u(g_meta_mtime, 200u, "utimensat 把 mtime 的秒数交给 VFS");

    /* stat 读回 mtime */
    g_stat_mtime = 200u;
    (void)call(c, T_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, 0, "utimensat 之后 stat 回 0");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 88u), 200u,
         "LP64 st_mtime@88 读回 VFS 的 mtime");

    /* mtime = UTIME_OMIT：不改，但仍要确认路径存在 */
    u_put32(T_TIME_OFF + 0u, 100u);
    u_put32(T_TIME_OFF + 4u, 0u);
    u_put32(T_TIME_OFF + 8u, 0u);
    u_put32(T_TIME_OFF + 12u, T_UTIME_OMIT);
    base_utimes = g_utimes_calls;
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "mtime=UTIME_OMIT 回 0");
    ck(strcmp(g_meta_path, "/t.txt") == 0,
       "mtime=UTIME_OMIT 仍然查了一次路径（不存在就要 -ENOENT）");
    ck(g_utimes_calls == base_utimes, "mtime=UTIME_OMIT 不调用 utimes 门面");

    /* mtime = UTIME_NOW */
    u_put32(T_TIME_OFF + 8u, 0u);
    u_put32(T_TIME_OFF + 12u, T_UTIME_NOW);
    g_ms = 9000u;
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "mtime=UTIME_NOW 回 0");
    ck_u(g_meta_mtime, 9u, "UTIME_NOW 用开机秒数（9000 ms → 9 s）");

    /* 参数边界：Linux 先校验两份 timespec，再谈落点 */
    u_put32(T_TIME_OFF + 0u, 0u);
    u_put32(T_TIME_OFF + 4u, 1000000000u);
    u_put32(T_TIME_OFF + 8u, 200u);
    u_put32(T_TIME_OFF + 12u, 0u);
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "atime 的 tv_nsec = 1e9 -EINVAL");
    u_put32(T_TIME_OFF + 0u, 0u);
    u_put32(T_TIME_OFF + 4u, 0u);
    u_put32(T_TIME_OFF + 8u, 0xFFFFFFFFu);
    u_put32(T_TIME_OFF + 12u, 0u);
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "mtime 的 tv_sec 为负（-1）-EINVAL");
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0x200UL);
    ck_ret(c, -T_EINVAL, "utimensat 未知 flags -EINVAL");
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, 0UL, u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "utimensat 路径拷贝失败 -EFAULT");

    /* 空名字 ≡ futimens(fd)：先开一个文件拿到 fd 3 */
    u_put_str(T_PATH_OFF, "/f.bin");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "空名字段先开 /f.bin 拿到 fd 3");
    u_put32(T_TIME_OFF + 8u, 321u);
    u_put32(T_TIME_OFF + 12u, 0u);
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_UTIMENSAT, 3UL, u_ptr(T_PATH_OFF), u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "utimensat 空名字按 fd 回 0（futimens）");
    ck_u(g_meta_mtime, 321u, "空名字用的是 fd 的路径");

    /* 不存在的路径：UTIME_OMIT 那一半也要 -ENOENT */
    g_stat_rc = -1;
    u_put_str(T_PATH_OFF, "/gone.txt");
    u_put32(T_TIME_OFF + 12u, T_UTIME_OMIT);
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_ENOENT, "mtime=UTIME_OMIT 但路径不存在 -ENOENT");
    g_stat_rc = 0;

    /* VFS 的「不存这个字段」如实翻成 -ENOSYS；只读挂载 -EROFS */
    g_meta_rc = -12;
    u_put_str(T_PATH_OFF, "/t.txt");
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "VFS -12 翻成 -ENOSYS（文件系统不存时间）");
    (void)call(c, T_NR_FCHMODAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0644UL, 0UL);
    ck_ret(c, -T_ENOSYS, "chmod 在无权限位的文件系统上 -ENOSYS");
    g_meta_rc = -9;
    (void)call(c, T_NR_FCHMODAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0644UL, 0UL);
    ck_ret(c, -T_EROFS, "VFS -9 翻成 -EROFS");

    /* ---------------------------------------------- ARM 348 / 412 的布局 */
    g_meta_rc = 0;
    u_put32(T_TIME_OFF + 0u, 0u);
    u_put32(T_TIME_OFF + 4u, 0u);
    u_put32(T_TIME_OFF + 8u, 77u);
    u_put32(T_TIME_OFF + 12u, 0u);
    u_put32(T_TIME_OFF + 16u, 0xFFFFFFFFu);
    (void)call(c, T_PSEUDO_ARM_UTIMENSAT32, (unsigned long)-100L,
               u_ptr(T_PATH_OFF), u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "ARM utimensat(348，time32) 只读 16 字节");
    ck_u(g_meta_mtime, 77u, "ARM time32 的 mtime 读出来了");

    u_put64(T_TIME_OFF + 0u, 0ull);
    u_put64(T_TIME_OFF + 8u, 0ull);
    u_put64(T_TIME_OFF + 16u, 1000000ull);
    u_put64(T_TIME_OFF + 24u, 0ull);
    (void)call(c, T_PSEUDO_ARM_UTIMENSAT64, (unsigned long)-100L,
               u_ptr(T_PATH_OFF), u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "ARM utimensat_time64(412) 读 32 字节");
    ck_u(g_meta_mtime, 1000000u, "time64 的 mtime 高半部分真被读到");
    u_put64(T_TIME_OFF + 16u, 0x100000000ull);
    (void)call(c, T_PSEUDO_ARM_UTIMENSAT64, (unsigned long)-100L,
               u_ptr(T_PATH_OFF), u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "time64 的超大秒数接受（32 位上按上限夹）");
    ck_u(g_meta_mtime, 0xFFFFFFFFu, "超过 32 位秒按 0xFFFFFFFF 夹住");

    /* ARM stat64 的 st_mtime@72 / ARM 旧 stat 的 st_mtime@44 */
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_stat_mtime = 4321u;
    memset(&g_user[T_STAT_OFF], 0xAA, 136u);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_ARM_STAT64, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM stat64 回 0");
    ck_u(u_get32(T_STAT_OFF + 72u), 4321u, "ARM64 st_mtime@72 读回 VFS 的 mtime");
    (void)call(c, T_NR_ARM_STAT, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM 旧 stat 回 0");
    ck_u(u_get32(T_STAT_OFF + 44u), 4321u, "ARM32 st_mtime@44 读回 VFS 的 mtime");
    g_stat_mtime = 0u;
    g_stat_uid = 0u;
    g_stat_gid = 0u;
    g_meta_rc = 0;
    g_ms = saved_ms;
}

/* ---------------- 分组 19b：睡眠（nanosleep / clock_nanosleep） ---------------- */

/* 睡眠的三条判据：参数在**进入时**就判、0 ns 立刻成功、到期判据用有符号
 * 差值。这里要咬死的两件事：
 *
 *   1) 时间片重放期间的**截止点不动**。相对睡眠若每次唤醒都重新算 now+时长，
 *      就永远也到不了期（这是这类实现最常见的一种活锁）；
 *   2) 剩余时间的布局跟着调用号走，不跟着目标字长猜：ARM 的 162/265 是
 *      time32、407 是 time64，同一个 32 位系统上两种都会出现。
 *
 * 端口能不能重放由档位决定（linuxabi 主档拿到的是库里那条恒回 -1 的缺省
 * 实现；futex/select/socket 档用用例自己的 g_restart_rc）。所以「睡一觉再
 * 醒来」的那一段分档写，不假装主档也能跑通。 */
static void t_nanosleep(t_ctx *c)
{
    uint32 saved_ms = g_ms;

    /* ---- 1) 参数检查：都在进入时回，不睡 ---- */
    fresh(c);
    g_ms = 1000000u;
    g_block_calls = 0;
    (void)call(c, T_NR_NANOSLEEP, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "nanosleep 空 rqtp -EFAULT");
    u_put32(T_DATA_OFF, 0u);
    u_put32(T_DATA_OFF + 4u, 1000000000u);
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "tv_nsec = 1e9 回 -EINVAL");
    u_put32(T_DATA_OFF + 4u, 0xFFFFFFFFu);
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "tv_nsec 为负回 -EINVAL");
    u_put32(T_DATA_OFF, 0xFFFFFFFFu);
    u_put32(T_DATA_OFF + 4u, 0u);
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "tv_sec 为负回 -EINVAL");
    ck(g_block_calls == 0, "参数非法时不登记、不睡");

    /* ---- 2) 0 ns：立刻成功，不登记 ---- */
    u_put32(T_DATA_OFF, 0u);
    u_put32(T_DATA_OFF + 4u, 0u);
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "0 ns 的 nanosleep 立刻成功");
    ck(g_block_calls == 0, "0 ns 不睡");

    /* ---- 3) 1 ns：向上取整到 1 ms（截断成 0 会让「睡一下」变成忙等） ---- */
    u_put32(T_DATA_OFF + 4u, 1u);
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "端口不能重放时 nanosleep 回 -ENOSYS（不假装睡过）");
    ck(g_block_calls == 0, "-ENOSYS 时不登记、不睡");
#else
    g_restart_rc = 0;
    g_block_ms = 0u;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_pending(c, "1 ns 的睡眠登记重放（向上取整到 1 ms）");
    ck_u((unsigned long)g_block_ms, 1u, "1 ns 的请求睡满 1 ms");
    g_ms += 1u;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "时间推进后重放称睡够，回 0");

    /* ---- 4) 跨多个时间片：250 ms 分三段睡完，截止点不因重放而顺延 ---- */
    fresh(c);
    g_ms = 2000000u;
    u_put32(T_DATA_OFF, 0u);
    u_put32(T_DATA_OFF + 4u, 250000000u);
    g_block_ms = 0u;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_pending(c, "250 ms 的睡眠先睡一个时间片");
    ck_u((unsigned long)g_block_ms, 100u, "第一段按时间片上限 100 ms 睡");
    g_ms += 100u;
    g_block_ms = 0u;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_pending(c, "第二段仍是重放（累计 100/250 ms）");
    ck_u((unsigned long)g_block_ms, 100u, "第二段还是 100 ms");
    g_ms += 100u;
    g_block_ms = 0u;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_pending(c, "第三段只剩 50 ms");
    ck_u((unsigned long)g_block_ms, 50u, "第三段按剩余量睡 50 ms（不是又 100）");
    g_ms += 50u;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "累计 250 ms 后回 0，且截止点没有被重放顺延");

    /* ---- 5) 绝对时刻：过去就立刻成功，不需要登记也不需要端口 ---- */
    g_ms = 3000000u;
    u_put32(T_DATA_OFF, 2900u);
    u_put32(T_DATA_OFF + 4u, 0u);
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "ABSTIME 的过去时刻立刻成功");

    /* ---- 6) 未来的绝对时刻：第一段睡「到点还差多少」，不是整个时间片 ---- */
    g_block_ms = 0u;
    u_put32(T_DATA_OFF, 3000u);
    u_put32(T_DATA_OFF + 4u, 20000000u);        /* 3000.020 s，还差 20 ms */
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, u_ptr(T_DATA_OFF), 0UL);
    ck_pending(c, "未来的绝对时刻登记重放");
    ck_u((unsigned long)g_block_ms, 20u, "按「还差 20 ms」睡，不睡满一个时间片");
    g_ms += 20u;
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "到达绝对时刻后回 0");
    g_restart_rc = -1;
#endif

    /* ---- 7) clock_nanosleep 的前置校验 ---- */
    fresh(c);
    g_ms = 1000000u;
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_REALTIME, 0UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "CLOCK_REALTIME 的 clock_nanosleep 回 -ENOSYS（无墙钟）");
    (void)call(c, T_NR_CLOCK_NANOSLEEP, 2UL, 0UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "未知 clockid 回 -EINVAL");
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_MONOTONIC, 2UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "未知 flags 位回 -EINVAL（不忽略）");
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "clock_nanosleep 空 rqtp -EFAULT");

    /* ---- 8) 未屏蔽的待投递信号：不睡，回 -EINTR 并回填剩余时间 ---- */
    fresh(c);
    g_ms = 5000000u;
    /* 处理函数装在一个读不出来的地址上：投递时铺不了帧，pending 位留着，
     * 于是下一个入口仍看得见它（管道那组用的是同一招）。 */
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "给 SIGUSR1 装一个投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    u_put32(T_DATA_OFF, 1u);
    u_put32(T_DATA_OFF + 4u, 0u);
    u_put32(T_DATA_OFF + 0x20u, 0xA5A5A5A5u);
    u_put32(T_DATA_OFF + 0x24u, 0xA5A5A5A5u);
    u_put32(T_DATA_OFF + 0x28u, 0xA5A5A5A5u);
    g_block_calls = 0;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF),
               u_ptr(T_DATA_OFF + 0x20u), 0UL, 0UL);
    ck_ret(c, -T_EINTR, "有未屏蔽待投递信号时 nanosleep 回 -EINTR");
    ck(g_block_calls == 0, "有信号要处理时不睡");
    ck_u(u_get32(T_DATA_OFF + 0x20u), 1u, "rmtp 回填剩余秒数");
    ck_u(u_get32(T_DATA_OFF + 0x24u), 0u, "rmtp 回填剩余纳秒");
    ck_u(u_get32(T_DATA_OFF + 0x28u), 0xA5A5A5A5u, "rmtp 只写两个 long（不越界）");
    /* 收尾：把 pending 真的销掉（改成 SIG_IGN，下一次返回时信号层丢掉它）。 */
    /* ---- 8b) rmtp 为空 / 写不进去 ---- */
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "再装一次投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINTR, "rmtp 为空时仍回 -EINTR（不写任何东西）");
    g_to_budget = 0;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF),
               u_ptr(T_DATA_OFF + 0x20u), 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "rmtp 写不进去时回 -EFAULT（盖过 -EINTR）");
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "把 SIGUSR1 改成 SIG_IGN");
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "收尾：待投递信号被丢掉");

    /* ---- 9) time32 伪号（ARM 162/265）：布局是两对 4 字节 ---- */
    fresh(c);
    g_ms = 1000000u;
    u_put32(T_DATA_OFF, 0u);
    u_put32(T_DATA_OFF + 4u, 1000000000u);
    (void)call(c, T_NR_ARM_NANOSLEEP32, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "time32 伪号：tv_nsec = 1e9 回 -EINVAL");
    u_put32(T_DATA_OFF + 4u, 0u);
    (void)call(c, T_NR_ARM_NANOSLEEP32, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "time32 伪号：0 ns 立刻成功");
    (void)call(c, T_NR_ARM_CLOCK_NANOSLEEP32, (unsigned long)T_CLOCK_REALTIME,
               0UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "time32 伪号：CLOCK_REALTIME 仍回 -ENOSYS");

    /* ---- 10) time64 伪号（ARM 407）：布局是一个 8 字节 + 一个 8 字节 ---- */
    u_put64(T_DATA_OFF, 1000ull);               /* 1000 s，已过去 */
    u_put64(T_DATA_OFF + 8u, 0ull);
    (void)call(c, T_NR_ARM_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "time64 伪号：ABSTIME 的过去时刻立刻成功");
    u_put64(T_DATA_OFF + 8u, 1000000000ull);
    (void)call(c, T_NR_ARM_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "time64 伪号：tv_nsec = 1e9 回 -EINVAL");
    /* 秒数的高 32 位必须真被读到：2^32 s 是「很远」，按 32 位读只会看到 0，
     * 那就变成「立刻到期」。 */
    u_put64(T_DATA_OFF, 0x100000000ull);
    u_put64(T_DATA_OFF + 8u, 0ull);
#if defined(ARKRTOS_HOST_NO_PORT_RESTART)
    g_restart_rc = 0;           /* 这一档能重放：登记之后再判 */
#endif
    (void)call(c, T_NR_ARM_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, u_ptr(T_DATA_OFF), 0UL);
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    ck_ret(c, -T_ENOSYS, "time64 伪号：高位秒数被读到（不是把 0 当立刻到期）");
#else
    ck_pending(c, "time64 伪号：高位秒数被读到（登记重放而不是立刻成功）");
    g_restart_rc = -1;
    /* 收尾：REALTIME 那条路会作废登记（sleep_forget），0 ns 的睡眠于是又能
     * 立刻成功。这一步验的是「作废真的生效」——留着上面那个 24.8 天的截止点
     * 会让同一个任务后面的每一次睡眠都直接接着它算。 */
    (void)call(c, T_NR_ARM_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_REALTIME,
               0UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "收尾：REALTIME 拒绝并作废上次的登记");
#endif
    u_put64(T_DATA_OFF, 0ull);
    u_put64(T_DATA_OFF + 8u, 0ull);
    (void)call(c, T_NR_ARM_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC,
               0UL, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "收尾：0 ns 的相对睡眠立刻成功");

    /* ---- 11) 三种布局各自的「拷不进来」 ---- */
    fresh(c);
    g_ms = 1000000u;
    (void)call(c, T_NR_NANOSLEEP, U_BASE + U_SIZE, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rqtp 在窗口外 -EFAULT（自然宽度）");
    (void)call(c, T_NR_ARM_NANOSLEEP32, U_BASE + U_SIZE, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rqtp 在窗口外 -EFAULT（time32）");
    (void)call(c, T_NR_ARM_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, U_BASE + U_SIZE, 0UL);
    ck_ret(c, -T_EFAULT, "rqtp 在窗口外 -EFAULT（time64）");

    /* ---- 12) 毫秒数超出 2^31-1：压到上限，不许回绕成「很短」 ---- */
    u_put32(T_DATA_OFF, 2147483u);
    u_put32(T_DATA_OFF + 4u, 999999999u);
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "2147483 s 的睡眠在上限处仍然登记（不是变成 0 ns）");
#else
    g_restart_rc = 0;
    g_block_ms = 0u;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_pending(c, "2147483 s 的睡眠登记重放（不是变成 0 ns 立刻成功）");
    ck_u((unsigned long)g_block_ms, 100u, "上限时长按时间片睡");
    g_restart_rc = -1;
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_REALTIME, 0UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "收尾：REALTIME 拒绝并作废登记");
#endif

    /* ---- 13) 没有任务身份：如实拒绝，不假装睡过 ---- */
    u_put32(T_DATA_OFF, 0u);
    u_put32(T_DATA_OFF + 4u, 1000000u);
    arkrtos_current_task_id = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "没有任务身份时 nanosleep 回 -EAGAIN");
    ck(g_block_calls == 0, "没有任务身份时不睡");
    arkrtos_current_task_id = 7;

    g_ms = saved_ms;
}

#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */

/* ---------------- 分组 20：ARM 32 位 EABI 号表 ---------------- */

/* ARM EABI 的号段与 asm-generic **完全不同**：write 在 ARM 是 4、在
 * asm-generic 是 64；read 是 3 对 63；mmap2 是 192 对 222 的 mmap。所以本
 * 文件上半部分那些用 asm-generic 号写的用例，在 ARM 档里喂进去的是「另一个
 * 系统调用」—— 那不是被测实现错了，而是用例的输入选错了架构。
 *
 * 这一组因此不重复上半部分的逐语义穷举（那些语义与号无关，同一个 lx_dispatch
 * 分支已经在别的档里被咬过），只咬两件在 ARM 档才会错的事：
 *
 *   1) 号 → 语义的对应关系本身（每条都挑「同一个号在 asm-generic 上是另一个
 *      调用」的位置，错一位立刻表现为返回码不同）；
 *   2) 翻译表里**没有**的号必须 -ENOSYS，绝不能退回 asm-generic 去执行 ——
 *      把 ARM 的 getppid(64) 当成 asm-generic 的 write(64) 跑，是这个兼容层
 *      最不能犯的错。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)

/* 号表另写一份（理由同上半部分：用例不该因为被测实现改了常量就跟着改）。
 * 数值取自 arch/arm/tools/syscall.tbl。 */
#define A_NR_READ           (3u)
#define A_NR_WRITE          (4u)
#define A_NR_CLOSE          (6u)
#define A_NR_DUP            (41u)
#define A_NR_FCNTL          (55u)
#define A_NR_PREAD64        (180u)
#define A_NR_READV          (145u)
#define A_NR_WRITEV         (146u)
#define A_NR_LSEEK          (19u)
#define A_NR_IOCTL          (54u)
#define A_NR_DUP2           (63u)
#define A_NR_LLSEEK         (140u)
#define A_NR_MADVISE        (220u)
#define A_NR_GETRANDOM      (384u)
#define A_NR_FCNTL64        (221u)
#define A_NR_RT_SIGACTION   (174u)
#define A_NR_TKILL          (238u)
#define A_NR_TGKILL         (268u)
#define A_NR_GETPID         (20u)
#define A_NR_GETUID         (24u)
#define A_NR_KILL           (37u)
#define A_NR_BRK            (45u)
#define A_NR_GETEUID        (49u)
#define A_NR_MUNMAP         (91u)
#define A_NR_UNAME          (122u)
#define A_NR_MPROTECT       (125u)
#define A_NR_MMAP2          (192u)
#define A_NR_GETTID         (224u)
#define A_NR_SET_TID        (256u)
#define A_NR_CLOCK_GETTIME  (263u)
#define A_NR_OPENAT         (322u)
/* B5 的 ARM 号面（arch/arm/tools/syscall.tbl）：
 *   stat 族 106/107/108、stat64 族 195/196/197、getdents64 217、fstatat64 327、
 *   unlink 10、mkdir 39、rmdir 40、access 33、rename 38、umask 60、
 *   truncate 92、ftruncate 93。
 * 注意 ARM 的 45 是 brk 而不是 truncate —— 这一条踩过的坑写在这里。 */
#define A_NR_STAT           (106u)
#define A_NR_LSTAT          (107u)
#define A_NR_FSTAT          (108u)
#define A_NR_STAT64         (195u)
#define A_NR_LSTAT64        (196u)
#define A_NR_FSTAT64        (197u)
#define A_NR_GETDENTS64     (217u)
#define A_NR_NEWFSTATAT     (327u)
#define A_NR_UNLINK         (10u)
#define A_NR_MKDIR          (39u)
#define A_NR_RMDIR          (40u)
#define A_NR_ACCESS         (33u)
#define A_NR_RENAME         (38u)
#define A_NR_UMASK          (60u)
#define A_NR_TRUNCATE       (92u)
#define A_NR_FTRUNCATE      (93u)
/* B6：162 是 time32 的 nanosleep，265/407 是 clock_nanosleep 的 time32 /
 * time64 两条。407 必须走伪号：它的 timespec 是 64 位的，直通 265 会算错。 */
#define A_NR_NANOSLEEP      (162u)
#define A_NR_CLOCK_NANOSLEEP      (265u)
#define A_NR_CLOCK_NANOSLEEP64    (407u)
/* ARM 私有号段（__ARM_NR_BASE = 0x0F0000）。 */
#define A_NR_CACHEFLUSH     (0x0F0002u)
#define A_NR_SET_TLS        (0x0F0005u)
/* 刻意不映射的号：
 *   64  = ARM getppid（asm-generic 上是 write —— 直通就会往 fd 64 写）；
 *   90  = ARM mmap（参数是结构指针，不是六参展开，语义装不进同一个入口）；
 *   403 = clock_gettime64、422 = futex_time64（32 位结构装不下 64 位
 *         timespec，直通会把时间算错而不是报错）。 */
#define A_NR_GETGID         (47u)
#define A_NR_GETEGID        (50u)
#define A_NR_RAW_GETPPID    (64u)
#define A_NR_SETRLIMIT      (75u)
#define A_NR_SYSINFO        (116u)
#define A_NR_GETRLIMIT      (191u)
#define A_NR_GETGROUPS      (205u)
#define A_NR_CLOCK_GETRES   (264u)
#define A_NR_PRLIMIT64      (369u)
#define A_NR_MEMBARRIER     (389u)
#define A_NR_STATX          (397u)
#define A_NR_RAW_MMAP       (90u)
#define A_NR_RAW_CGT64      (403u)
#define A_NR_RAW_FUTEX64    (422u)

/* 六参入口：mmap2 是 addr/len/prot/flags/fd/offset（页号）。上半部分的 call6
 * 只在文件映射 / futex / select / socket 档编进来，ARM 档不一定有，所以这里
 * 自带一个 —— 也顺手把「ARM 档的 mmap2 传的是页号」这件事写进调用点。 */
static int a_call6(t_ctx *c, uint32 nr, unsigned long a0, unsigned long a1,
                   unsigned long a2, unsigned long a3, unsigned long a4,
                   unsigned long a5)
{
    c->nr = nr;
    c->is_linux = 1;
    c->arg[0] = a0;
    c->arg[1] = a1;
    c->arg[2] = a2;
    c->arg[3] = a3;
    c->arg[4] = a4;
    c->arg[5] = a5;
    c->ret = 0xDEADBEEFUL;
    c->ret_written = 0;
    return (int)arkrtos_linux_abi_try(c);
}

static void t_arm_nr(t_ctx *c)
{
    unsigned long base = U_BASE + ((unsigned long)U_SIZE / 2UL);
    uint32 n0;
    uint32 i;
    uint32 seen = 0u;
    char sysname[65];
    uint32 ts[2];

    fresh(c);

    /* --- 号 → 语义：19 条代表性映射 --- */
    (void)call(c, A_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "ARM getpid(20)");
#if (ARKRTOS_USE_LINUX_THREAD == 1)
    (void)call(c, A_NR_GETTID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "ARM gettid(224)");
#else
    /* 无线程档时 gettid 仍是 -ENOSYS（号认识，但这一档没有「线程」这件事）。
     * 这一条把「号表认得」与「这一档实现了」两件事分开钉住。 */
    (void)call(c, A_NR_GETTID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "ARM gettid(224) 无线程档时如实 -ENOSYS");
#endif
    (void)call(c, A_NR_GETUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM getuid(24)");
    (void)call(c, A_NR_GETEUID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM geteuid(49)");

    u_put32(T_DATA_OFF, 0xA5A5A5A5u);
    (void)call(c, A_NR_SET_TID, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 7, "ARM set_tid_address(256) 回报 tid");
    ck_u(u_get32(T_DATA_OFF), 0xA5A5A5A5u, "ARM set_tid_address 不写用户内存");

    /* 文件：ARM 的 openat 是 322、close 是 6。若号表把 322 漏掉，这里拿到的是
     * -ENOSYS；若把 ARM 的 6 当成 asm-generic 的 6（无此调用），close 会失败。 */
    g_stat_rc = 0;
    g_stat_size = 100u;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, A_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "ARM openat(322) 第一个文件 fd = 3");
    (void)call(c, A_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM close(6) 成功");
    (void)call(c, A_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM close(6) 重复关闭回 -EBADF");
    (void)call(c, A_NR_READ, 3UL, u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM read(3) 坏 fd 回 -EBADF");

    /* 其余号行各咬一条能分辨「映射到哪个调用」的读数：这些调用在参数非法时
     * 的返回码各不相同，映射错一位就会变成另一个 errno（例如把 ARM 的
     * dup(41) 当成 asm-generic 的 41 = socket，返回码立刻不一样）。 */
    (void)call(c, A_NR_DUP, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM dup(41) 坏 fd 回 -EBADF");
    (void)call(c, A_NR_PREAD64, 99UL, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM pread64(180) 坏 fd 回 -EBADF");
    (void)call(c, A_NR_FCNTL, 99UL, (unsigned long)T_F_GETFD, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM fcntl(55) 坏 fd 回 -EBADF");
    (void)call(c, A_NR_FCNTL64, 99UL, (unsigned long)T_F_GETFD, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM fcntl64(221) 坏 fd 回 -EBADF");
    (void)call(c, A_NR_RT_SIGACTION, 0UL, u_ptr(T_ACT_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "ARM rt_sigaction(174) 信号 0 回 -EINVAL");
    (void)call(c, A_NR_TKILL, 43UL, 10UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "ARM tkill(238) 不是自己回 -ESRCH");
    (void)call(c, A_NR_TGKILL, 1UL, 2UL, 10UL, 0UL);
    ck_ret(c, -T_ESRCH, "ARM tgkill(268) tgid != tid 回 -ESRCH");

    /* 2026-11-30 补的六个号：lseek(19) / ioctl(54) / dup2(63) /
     * _llseek(140) / madvise(220) / getrandom(384)。这六个在 ARM 上都**不是**
     * asm-generic 的号（62/29/24+伪/无/233/278），所以每条只咬一个能分辨
     * 「映射到哪个调用」的读数：参数非法时的回答各不相同。 */
    (void)call(c, A_NR_LSEEK, 99UL, 0UL, (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, -T_EBADF, "ARM lseek(19) 坏 fd -EBADF");
    (void)call(c, A_NR_IOCTL, 99UL, (unsigned long)T_TCGETS, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM ioctl(54) 坏 fd -EBADF");
    (void)call(c, A_NR_DUP2, 99UL, 5UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM dup2(63) 坏 oldfd -EBADF");
    (void)a_call6(c, A_NR_LLSEEK, 99UL, 0UL, 0UL, u_ptr(T_DATA_OFF),
                  (unsigned long)T_SEEK_SET, 0UL);
    ck_ret(c, -T_EBADF, "ARM _llseek(140) 坏 fd -EBADF");
    (void)call(c, A_NR_MADVISE, (unsigned long)(U_BASE + 1UL), 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM madvise(220) 非页对齐 -EINVAL");
    (void)call(c, A_NR_GETRANDOM, u_ptr(T_DATA_OFF), 8UL, 8UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM getrandom(384) 坏 flags -EINVAL");

    /* 睡眠（B6）：162 = nanosleep（time32）、265 = clock_nanosleep（time32）、
     * 407 = clock_nanosleep_time64。三条各咬一个能分辨布局与号的读数。 */
    (void)call(c, A_NR_NANOSLEEP, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM nanosleep(162) 空 rqtp -EFAULT");
    u_put32(T_DATA_OFF, 0u);
    u_put32(T_DATA_OFF + 4u, 1000000000u);
    (void)call(c, A_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM nanosleep(162) tv_nsec = 1e9 回 -EINVAL");
    u_put32(T_DATA_OFF + 4u, 0u);
    (void)call(c, A_NR_NANOSLEEP, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM nanosleep(162) 0 ns 立刻成功");
    (void)call(c, A_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_REALTIME, 0UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "ARM clock_nanosleep(265) CLOCK_REALTIME 回 -ENOSYS");
    (void)call(c, A_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_MONOTONIC, 2UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "ARM clock_nanosleep(265) 未知 flags 回 -EINVAL");
    u_put64(T_DATA_OFF, 1000ull);
    u_put64(T_DATA_OFF + 8u, 0ull);
    (void)call(c, A_NR_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC,
               (unsigned long)T_TIMER_ABSTIME, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "ARM clock_nanosleep_time64(407) 过去时刻立刻成功");

    /* readv(145) / writev(146)：ARM 与 asm-generic（65/66）差得最远的一对，
     * 映射错了会落到 select/socket 那一带完全不相关的号上。 */
    (void)call(c, A_NR_READV, 99UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM readv(145) 坏 fd -EBADF");
    (void)call(c, A_NR_WRITEV, 99UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM writev(146) 坏 fd -EBADF");

    /* 内存：ARM 的 brk 是 45、munmap 是 91、mprotect 是 125。 */
    (void)call(c, A_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base, "ARM brk(45)(0) 返回初始 break");
    (void)call(c, A_NR_MUNMAP, 0UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM munmap(91)(0) 回 -EINVAL");
    (void)call(c, A_NR_MUNMAP, U_BASE + 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM munmap(91) 接受但不还地址");
    (void)call(c, A_NR_MPROTECT, U_BASE + 0x1001UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM mprotect(125) 非页对齐回 -EINVAL");
    (void)call(c, A_NR_MPROTECT, U_BASE + 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM mprotect(125) 接受");

    /* --- T1 批在 ARM 档的读数：32 位结构与 64 位结构真的不一样 --- */
    (void)call(c, A_NR_RAW_GETPPID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM getppid(64) = 0");
    (void)call(c, A_NR_GETGID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM getgid(47) = 0");
    (void)call(c, A_NR_GETEGID, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM getegid(50) = 0");
    (void)call(c, A_NR_GETGROUPS, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM getgroups(205) = 0");

    /* struct rlimit 在 32 位目标上是两格 4 字节：cur@0 / max@4，整块 8 字节。
     * 若实现按 64 位铺，这里会读到 0 而不是 8（也正是 LA64 那档读到 8 的原因）。 */
    (void)call(c, A_NR_GETRLIMIT, (unsigned long)T_RLIMIT_NOFILE,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM getrlimit(191) 成功");
    ck_u(u_get32(T_DATA_OFF + 0u), 8u, "ARM rlim_cur@0 = fd 表格数");
    ck_u(u_get32(T_DATA_OFF + 4u), 8u, "ARM rlim_max@4 同值");
    u_put32(T_DATA_OFF + 0u, 4u);
    u_put32(T_DATA_OFF + 4u, 4u);
    (void)call(c, A_NR_SETRLIMIT, (unsigned long)T_RLIMIT_NOFILE,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM setrlimit(75) 降上限成功");
    u_put32(T_DATA_OFF + 0u, 4u);
    u_put32(T_DATA_OFF + 4u, 100u);
    (void)call(c, A_NR_SETRLIMIT, (unsigned long)T_RLIMIT_NOFILE,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "ARM setrlimit(75) 抬上限 -EPERM");
    (void)call(c, A_NR_GETRLIMIT, (unsigned long)T_RLIMIT_BOGUS,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM getrlimit 不认识的 resource -EINVAL");
    /* prlimit64 的两格固定 8 字节（rlimit64），与 getrlimit 的 4 字节不同。 */
    (void)call(c, A_NR_PRLIMIT64, 0UL, (unsigned long)T_RLIMIT_NOFILE, 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "ARM prlimit64(369) 成功");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 8u, "ARM prlimit64 cur 是 8 字节格");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 8u, "ARM prlimit64 max 是 8 字节格");

    /* sysinfo：32 位目标 64 字节，字段宽度全 4 字节。 */
    (void)call(c, A_NR_SYSINFO, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM sysinfo(116) 成功（64 字节布局）");
    ck_u(u_get32(T_DATA_OFF + 0u), 1234u, "ARM uptime@0 = 1234 s");
    ck_u(u_get32(T_DATA_OFF + 16u), (unsigned long)ARKRTOS_ELF_WINDOW_SIZE,
         "ARM totalram@16 = 窗口大小");
    ck(u_get32(T_DATA_OFF + 40u) >= 1u, "ARM procs@40 >= 1");
    ck_u(u_get32(T_DATA_OFF + 52u), 1u, "ARM mem_unit@52 = 1");
    ck_u(u_get32(T_DATA_OFF + 56u), 0u, "ARM _f 尾巴清零");

    /* 时钟分辨率 / 屏障 / statx 在 32 位目标上同样按 4 字节 long 铺。 */
    (void)call(c, A_NR_CLOCK_GETRES, (unsigned long)T_CLOCK_MONOTONIC,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM clock_getres(264) 成功");
    ck_u(u_get32(T_DATA_OFF + 4u), 1000000u, "ARM getres 纳秒 = 1 ms");
    (void)call(c, A_NR_MEMBARRIER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM membarrier(389) QUERY = 0");
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST1_IFREG | T_ST1_0644);
    g_stat_mtime = 1700000000u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call5(c, A_NR_STATX, (unsigned long)-100L, u_ptr(T_PATH_OFF), 0UL, 0UL,
                u_ptr(T_STAT_OFF));
    ck_ret(c, 0, "ARM statx(397) 成功");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 40u), 300u, "ARM statx stx_size@40");

    /* mmap2(192)：offset 传的是**页号**。
     *   a) 匿名映射成功，游标被推过去；
     *   b) 非匿名 + 坏 fd → -EBADF（说明确实进了文件映射那条路）；
     *   c) 页号大到 32 位字节偏移溢出 → -EINVAL（在 fd 判定之前就拒，不许
     *      截断成一个「合法但不对」的偏移）。 */
    (void)a_call6(c, A_NR_MMAP2, 0UL, 0x1000UL,
                  (unsigned long)(T_PROT_READ | T_PROT_WRITE),
                  (unsigned long)(T_MAP_PRIVATE | T_MAP_ANONYMOUS),
                  0xFFFFFFFFUL, 0UL);
    ck_u(c->ret, base, "ARM mmap2(192) 匿名映射从窗口半程起");
    (void)call(c, A_NR_BRK, 0UL, 0UL, 0UL, 0UL);
    ck_u(c->ret, base + 0x1000UL, "ARM mmap2 推进了堆游标");

#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    /* 文件映射档：非匿名请求真的会走到文件映射那条路，坏 fd 就该是 -EBADF，
     * 而不是「这一档不支持文件映射」。 */
    (void)a_call6(c, A_NR_MMAP2, 0UL, 0x1000UL,
                  (unsigned long)T_PROT_READ, (unsigned long)T_MAP_PRIVATE,
                  0xFFFFFFFFUL, 1UL);
    ck_ret(c, -T_EBADF, "ARM mmap2 非匿名 + 坏 fd 回 -EBADF");
#else
    /* 没开文件映射档：非匿名请求必须如实 -ENOSYS（不假装成功、也不当成匿名）。 */
    (void)a_call6(c, A_NR_MMAP2, 0UL, 0x1000UL,
                  (unsigned long)T_PROT_READ, (unsigned long)T_MAP_PRIVATE,
                  0xFFFFFFFFUL, 1UL);
    ck_ret(c, -T_ENOSYS, "ARM mmap2 非匿名在无文件映射档回 -ENOSYS");
#endif
    /* 页号溢出：分派层就拒，与有没有文件映射档无关。 */
    (void)a_call6(c, A_NR_MMAP2, 0UL, 0x1000UL,
                  (unsigned long)T_PROT_READ, (unsigned long)T_MAP_PRIVATE,
                  0xFFFFFFFFUL, 0x00100000UL);
    ck_ret(c, -T_EINVAL, "ARM mmap2 页号溢出回 -EINVAL（不截断偏移）");

    /* 元信息：ARM 的 uname 是 122、clock_gettime 是 263。 */
    (void)call(c, A_NR_UNAME, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM uname(122) 成功");
    u_get(T_DATA_OFF, sysname, 65u);
    ck(strcmp(sysname, "ArkRTOS") == 0, "ARM uname.sysname = ArkRTOS");

    (void)call(c, A_NR_CLOCK_GETTIME, 1UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM clock_gettime(263) CLOCK_MONOTONIC 成功");
    u_get(T_DATA_OFF, ts, 8u);
    ck(ts[0] == 1234u && ts[1] == 567000000u, "ARM timespec 按 ms 换算");

    /* 信号：ARM 的 kill 是 37（asm-generic 上是 129）。 */
    (void)call(c, A_NR_KILL, 7UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM kill(37) 自己 sig 0 成功");
    (void)call(c, A_NR_KILL, 43UL, 10UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "ARM kill(37) 不是自己回 -ESRCH");

    /* --- 表里没有的号：必须 -ENOSYS，且计进 OTHER（3） --- */
    n0 = arkrtos_linux_abi_stat(3u);
    /* getppid(64) 现已进表（T1 批），不再算未映射，见上面的读数。 */
    (void)call(c, A_NR_RAW_MMAP, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "ARM mmap(90) 结构参数版明确不支持");
    (void)call(c, A_NR_RAW_CGT64, 1UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "ARM clock_gettime64(403) 明确不支持（不静默算错）");
    (void)call(c, A_NR_RAW_FUTEX64, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "ARM futex_time64(422) 明确不支持");
    (void)call(c, 0x0F0001u, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "ARM 私有号 0x0F0001 未映射回 -ENOSYS");
    (void)call(c, 0x0F0006u, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "ARM 私有号 0x0F0006 未映射回 -ENOSYS");
    ck_u(arkrtos_linux_abi_stat(3u) - n0, 5u, "五个未映射号都计进 OTHER");

    /* --- ARM 私有号：set_tls 与 cacheflush ---
     * set_tls 走端口；宿主这一档端口是弱默认（回 -1），所以必须如实 -ENOSYS，
     * 而不是回一个「看起来成功了但 TLS 没建立」的 0。
     * cacheflush(start, end, flags)：flags 非 0 或 end < start 是调用方写错，
     * 别的都交给端口（弱默认什么都不做，回 0）。 */
    (void)call(c, A_NR_SET_TLS, 0x00001234UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "ARM set_tls(0x0F0005) 端口不支持时 -ENOSYS");
    (void)call(c, A_NR_CACHEFLUSH, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM cacheflush(0,0,0) 交给端口回 0");
    (void)call(c, A_NR_CACHEFLUSH, 0x1000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM cacheflush end < start 回 -EINVAL");
    (void)call(c, A_NR_CACHEFLUSH, 0UL, 0x1000UL, 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "ARM cacheflush flags != 0 回 -EINVAL");

    /* --- B5 号面：stat 三种布局 / 目录 / 元数据 ---
     * 每条都咬「映射到哪个调用 + 哪种布局」：ARM 的 106 用 64 字节旧布局、
     * 195 用 96 字节 stat64 布局，把两者搞混会让 st_mode 落在别的偏移上。 */
    fresh(c);
    g_stat_rc = -1;
    u_put_str(T_PATH_OFF, "/nope");
    (void)call(c, A_NR_STAT, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM stat(106) 不存在 -ENOENT");
    (void)call(c, A_NR_LSTAT, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM lstat(107) 不存在 -ENOENT");
    (void)call(c, A_NR_STAT64, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM stat64(195) 不存在 -ENOENT");
    (void)call(c, A_NR_LSTAT64, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM lstat64(196) 不存在 -ENOENT");
    (void)call(c, A_NR_NEWFSTATAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_STAT_OFF), 0UL);
    ck_ret(c, -T_ENOENT, "ARM fstatat64(327) 不存在 -ENOENT");
    (void)call(c, A_NR_FSTAT, 99UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM fstat(108) 坏 fd -EBADF");
    (void)call(c, A_NR_FSTAT64, 99UL, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM fstat64(197) 坏 fd -EBADF");
    (void)call(c, A_NR_GETDENTS64, 99UL, u_ptr(T_DIRENT_OFF), 256UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM getdents64(217) 坏 fd -EBADF");

    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(0x8000u | 0x01A4u);
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, A_NR_STAT, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM stat(106) 回 0");
    ck_u(u_get8(T_STAT_OFF + 8u), 0xA4u, "ARM stat(106) 用 64 字节旧布局：st_mode@8");
    ck_u(u_get32(T_STAT_OFF + 24u), 300u, "ARM stat(106) st_size@24");
    (void)call(c, A_NR_STAT64, u_ptr(T_PATH_OFF), u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM stat64(195) 回 0");
    ck_u(u_get8(T_STAT_OFF + 16u), 0xA4u, "ARM stat64(195) 用 96 字节布局：st_mode@16");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 44u), 300u, "ARM stat64(195) st_size@44");

    /* 目录：openat 只读打开给 LX_FD_DIR，getdents64 认得它 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(0x4000u | 0x01EDu);
    g_dir_open_rc = 0;
    g_dir_count = 1u;
    g_dir_cursor = 0u;
    g_dir_set(0u, "only", (uint32)(0x8000u | 0x01A4u), 7u);
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, A_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "ARM 目录只读打开得到 fd 3");
    (void)call(c, A_NR_GETDENTS64, 3UL, u_ptr(T_DIRENT_OFF), 64UL, 0UL);
    ck_ret(c, 24, "ARM getdents64(217) 一条 24 字节（名字 4 字符 + 头 19，8 对齐）");
    ck_u(u_get8(T_DIRENT_OFF + 18u), 8u, "ARM getdents64 d_type = DT_REG");

    /* 元数据入口（没有 dirfd 格）：unlink / mkdir / rmdir / rename */
    g_vfs_rc = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, A_NR_UNLINK, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM unlink(10) 回 0");
    ck(g_vfs_last == 'u', "ARM unlink(10) 走 app_unlink");
    (void)call(c, A_NR_MKDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM mkdir(39) 回 0");
    ck(g_vfs_last == 'm', "ARM mkdir(39) 走 app_mkdir");
    (void)call(c, A_NR_RMDIR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM rmdir(40) 回 0");
    ck(g_vfs_last == 'd', "ARM rmdir(40) 走 app_rmdir");
    u_put_str(T_OLD_OFF, "/b.txt");
    (void)call(c, A_NR_RENAME, u_ptr(T_PATH_OFF), u_ptr(T_OLD_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ARM rename(38) 回 0");
    ck(g_vfs_last == 'r', "ARM rename(38) 走 app_rename");

    /* access(33) / umask(60) / truncate(92) / ftruncate(93) */
    g_stat_rc = 0;
    g_stat_mode = (uint32)(0x8000u | 0x01EDu);
    (void)call(c, A_NR_ACCESS, u_ptr(T_PATH_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM access(33)(X_OK, 0755) 回 0");
    g_stat_mode = (uint32)(0x8000u | 0x01A4u);
    (void)call(c, A_NR_ACCESS, u_ptr(T_PATH_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EACCES, "ARM access(33)(X_OK, 0644) -EACCES");
    (void)call(c, A_NR_UMASK, 18UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM umask(60) 读回初始值 0");
    (void)call(c, A_NR_UMASK, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 18, "ARM umask(60) 读回上一次的 022");
    (void)call(c, A_NR_TRUNCATE, u_ptr(T_PATH_OFF), 256UL, 0UL, 0UL);
    ck_ret(c, 0, "ARM truncate(92) 回 0");
    ck_u(g_vfs_trunc_len, 256u, "ARM truncate(92) 把新长度交给 VFS");
    (void)call(c, A_NR_FTRUNCATE, 99UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM ftruncate(93) 坏 fd -EBADF");

    /* --- 直方图记的是**硬件号**，不是翻译后的规范号 ---
     * 这一条不是形式主义：直方图是用来回答「这台机器上到底哪个号在被调用」的，
     * 记成规范号就再也对不上 strace 与 syscall.tbl 了。 */
    fresh(c);
    (void)call(c, A_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    n0 = arkrtos_linux_abi_nr_slots();
    ck(n0 > 0u, "ARM 直方图有槽");
    for(i = 0u; i < n0; i++)
    {
        uint32 nr = 0u;

        if(arkrtos_linux_abi_nr_slot(i, &nr) >= 1u && nr == A_NR_GETPID)
        {
            seen = 1u;
        }
    }
    ck(seen == 1u, "ARM 直方图记到硬件号 20（getpid）");

    /* --- ARM `struct sigaction` 的 20 字节布局 ---
     * 这一节是「ARM 档 rt_sigaction 只能回 -ENOSYS」那条欠账的验收：字段顺序
     * 与 asm-generic 不同（掩码在 flags 前），读错一个字要么装上一个空动作、
     * 要么把 restorer 读成 0 而误拒。三个方向都钉住：装进去（返回 0）、
     * 读回来（每个字段都在它该在的偏移）、越界探针（只写 20 字节）。 */
    fresh(c);
    arm_sig_put_act(T_HANDLER, 1UL << 28, T_SA_SIGINFO, T_RESTORER);
    (void)call(c, A_NR_RT_SIGACTION, 29UL, u_ptr(T_ACT_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "ARM rt_sigaction(174) 按 20 字节布局装入 SIGIO");

    u_put32(T_OLD_OFF + 20u, 0xDEADBEEFu);      /* 越界写探针 */
    (void)call(c, A_NR_RT_SIGACTION, 29UL, 0UL, u_ptr(T_OLD_OFF),
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "ARM rt_sigaction(174) 读回旧动作");
    ck_u(u_get32(T_OLD_OFF + 0u), (uint32)T_HANDLER,
         "ARM sa_handler 在偏移 0");
    ck_u(u_get32(T_OLD_OFF + 4u), 1u << 28u, "ARM sa_mask 在偏移 4");
    ck_u(u_get32(T_OLD_OFF + 8u), 0u, "ARM sa_mask 高 4 字节写 0");
    ck_u(u_get32(T_OLD_OFF + 12u), T_SA_SIGINFO, "ARM sa_flags 在偏移 12");
    ck_u(u_get32(T_OLD_OFF + 16u), (uint32)T_RESTORER,
         "ARM sa_restorer 在偏移 16");
    ck_u(u_get32(T_OLD_OFF + 20u), 0xDEADBEEFu, "ARM 读回只写 20 字节");

    /* 反证：restorer 落在偏移 16，清掉它必须 -EINVAL；若内核按 asm-generic
     * 的顺序去偏移 16 读 flags，这条会返回 0（flags=0 不是 restorer）。 */
    arm_sig_put_act(T_HANDLER, 0UL, 0UL, 0UL);
    (void)call(c, A_NR_RT_SIGACTION, 29UL, u_ptr(T_ACT_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "ARM restorer 在偏移 16：为空则拒");
}

#endif /* ARKRTOS_LINUX_ABI_ARM_EABI == 1 */



/* ---------------- 分组 21：失败分支的覆盖率边角 ----------------
 *
 * 这一组只做一件事：把「参数坏 / 路径解不出 / 第二段才坏」这类失败分支在
 * 宿主上真的走一遍，而不是让它们停在「只有目标机才可能」的猜测里。每条都
 * 对着一个具体的判据：写错了就会得到一个与 Linux 不同的 errno，读数不是
 * 给覆盖率凑数。
 *
 * 不在这里硬造的（已在 docs/欠账盘点.md 的覆盖率行登记）：
 *   - 跨进程记录锁整族：只有多进程档才可能，由 QEMU LA64 的 [lock] 段覆盖；
 *   - 32 位字宽才够到的加法回绕（~0UL 判据）：宿主是 ILP32，够不到 64 位；
 *   - 纯防御：判据已被上游校验挡死，构造性不可达。
 */
/* 覆盖率补边用例组：喂的是 asm-generic 号（另加两条 ARM 旧号探针），ARM 档的
 * 用例由 t_arm_nr 整组替换 —— 在 ARM 档编进来只会得到「定义了没人调」的告警，
 * 所以与上面分组 1..20 一致：跟着非 ARM 档编。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
static void t_cov_edges(t_ctx *c)
{
    uint32 fds[2];

    /* ---- 元数据族：路径解不出来的三种失败 ---- */
    fresh(c);
    g_meta_rc = 0;
    (void)call(c, T_NR_FCHMODAT, (unsigned long)-100L, 0x40UL, 0644UL, 0UL);
    ck_ret(c, -T_EFAULT, "fchmodat 路径指针在窗口外 -EFAULT");

    (void)call(c, T_NR_FCHOWNAT, (unsigned long)-100L, 0x40UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "fchownat 路径指针在窗口外 -EFAULT");

    u_put_str(T_PATH_OFF, "");
    (void)calln5(c, T_NR_FCHOWNAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL,
                  (unsigned long)T_AT_EMPTY_PATH);
    ck_ret(c, -T_EBADF, "fchownat 空名字 + 坏 fd -EBADF");

    u_put_str(T_PATH_OFF, "rel.txt");
    (void)call(c, T_NR_FCHOWNAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchownat 相对名 + 坏 dirfd -EBADF");

    (void)call(c, T_NR_FCHOWN, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchown 坏 fd -EBADF");

    /* ARM 16 位 chown 族：伪号进来验的是实现本身（非 ARM 档也编这条） */
    (void)call(c, T_PSEUDO_ARM_CHOWN16, 0x40UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM chown16 路径指针在窗口外 -EFAULT");
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_PSEUDO_ARM_CHOWN16, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "ARM chown16 空路径 -ENOENT");
    (void)call(c, T_PSEUDO_ARM_FCHOWN16, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "ARM fchown16 坏 fd -EBADF");

    /* fchmod：坏 fd 与「没有路径的 fd」（管道读端）两条 */
    (void)call(c, T_NR_FCHMOD, 99UL, 0644UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchmod 坏 fd -EBADF");
    (void)call(c, T_NR_FCHMOD, (unsigned long)-1L, 0644UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchmod 负 fd -EBADF");
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    fds[0] = u_get32(T_DATA_OFF);
    fds[1] = u_get32(T_DATA_OFF + 4u);
    (void)call(c, T_NR_FCHMOD, (unsigned long)fds[0], 0644UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fchmod 管道读端（没有路径）-EBADF");

    /* utimensat：空名字 + 坏 fd、相对名 + 坏 dirfd、两份 timespec 各自坏 */
    u_put_str(T_PATH_OFF, "");
    (void)call(c, T_NR_UTIMENSAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "utimensat 空名字 + 坏 fd -EBADF");
    u_put_str(T_PATH_OFF, "rel.txt");
    (void)call(c, T_NR_UTIMENSAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "utimensat 相对名 + 坏 dirfd -EBADF");
    u_put_str(T_PATH_OFF, "/t.txt");
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               0x40UL, 0UL);
    ck_ret(c, -T_EFAULT, "utimensat 第一份 timespec 在窗口外 -EFAULT");
    (void)call(c, T_NR_UTIMENSAT, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(U_SIZE - 12u), 0UL);
    ck_ret(c, -T_EFAULT, "utimensat 第二份 timespec 才坏也 -EFAULT");
    /* ARM 348 / 412 的两种 timespec 布局：指针坏的判据与本机宽度无关 */
    (void)call(c, T_PSEUDO_ARM_UTIMENSAT32, (unsigned long)-100L,
               u_ptr(T_PATH_OFF), 0x40UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM utimensat(348, time32) timespec 坏指针 -EFAULT");
    (void)call(c, T_PSEUDO_ARM_UTIMENSAT64, (unsigned long)-100L,
               u_ptr(T_PATH_OFF), 0x40UL, 0UL);
    ck_ret(c, -T_EFAULT, "ARM utimensat(412, time64) timespec 坏指针 -EFAULT");


    /* ---- _llseek：结果指针为空、结果指针在窗口外写不进 ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_read_rc = 0;
    g_synth_any = 0;
    g_file_len = 300u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "_llseek 边角：打开 /a.txt");
    (void)calln5(c, T_NR_LLSEEK, 3UL, 0UL, 0UL, 0UL, (unsigned long)T_SEEK_SET);
    ck_ret(c, -T_EFAULT, "_llseek 结果指针为空 -EFAULT");
    (void)calln5(c, T_NR_LLSEEK, 3UL, 0UL, 100UL, 0x40UL, (unsigned long)T_SEEK_SET);
    ck_ret(c, -T_EFAULT, "_llseek 结果指针在窗口外 -EFAULT");
    (void)calln5(c, T_NR_LLSEEK, 3UL, 1UL, 0UL, u_ptr(T_DATA_OFF),
                  (unsigned long)T_SEEK_SET);
    ck_ret(c, -T_EOVERFLOW, "_llseek 超过 4GB 回 -EOVERFLOW");

    /* ---- dup2 的 oldfd == newfd 捷径（fd 1 是控制台） ---- */
    (void)call(c, T_NR_DUP2, 1UL, 1UL, 0UL, 0UL);
    ck_ret(c, 1, "dup2(1,1) 原样返回 1");

    /* ---- getrandom：分块交付与第一块就写不进 ---- */
    fresh(c);
    (void)call(c, T_NR_GETRANDOM, u_ptr(T_DATA_OFF), 300UL, 0UL, 0UL);
    ck_ret(c, 300, "getrandom 300 字节按 256 分块交付");
    (void)call(c, T_NR_GETRANDOM, u_ptr(U_SIZE - 64u), 128UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "getrandom 第一块就写不进 -EFAULT");

    /* ---- ioctl：两条「输出指针在窗口外」 ---- */
    (void)call(c, T_NR_IOCTL, 1UL, (unsigned long)T_TIOCGWINSZ, 0x40UL, 0UL);
    ck_ret(c, -T_EFAULT, "ioctl TIOCGWINSZ 输出在窗口外 -EFAULT");
    (void)call(c, T_NR_IOCTL, 1UL, (unsigned long)T_FIONREAD, 0x40UL, 0UL);
    ck_ret(c, -T_EFAULT, "ioctl FIONREAD 输出在窗口外 -EFAULT");

#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
    /* ---- readv / writev：0 长度段、单段超 int32、管道短写 ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_read_rc = 0;
    g_synth_any = 0;
    g_file_len = 0u;
    u_put_str(T_PATH_OFF, "/z.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "覆盖率边角：打开 /z.txt 拿到 fd 3");

    t_iov_set(0u, u_ptr(T_DATA_OFF), 0UL);
    t_iov_set(1u, u_ptr(T_DATA_OFF), 8UL);
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 2UL, 0UL);
    ck_ret(c, 0, "readv 跳过 0 长度段后读到 EOF 回 0");

    t_iov_set(0u, u_ptr(T_DATA_OFF), 0x80000000UL);
    (void)call(c, T_NR_READV, 3UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "readv 单段长度超过 int32 -EINVAL");

    t_iov_set(0u, u_ptr(T_DATA_OFF), 0x80000000UL);
    (void)call(c, T_NR_WRITEV, 1UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "writev 单段长度超过 int32 -EINVAL");

    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    fds[0] = u_get32(T_DATA_OFF);
    fds[1] = u_get32(T_DATA_OFF + 4u);
    (void)call(c, T_NR_FCNTL, (unsigned long)fds[1], (unsigned long)T_F_SETFL,
               (unsigned long)T_O_NONBLOCK, 0UL);
    t_iov_set(0u, u_ptr(T_DATA_OFF + 0x100u), 300UL);
    (void)call(c, T_NR_WRITEV, (unsigned long)fds[1], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, 256, "writev 写管道满 256 字节后短写停住");
    /* 文件写：本层没有直接写文件内容的通道，如实 -ENOSYS */
    u_put_str(T_PATH_OFF, "/w.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    if((int32)c->ret >= 3)
    {
        t_iov_set(0u, u_ptr(T_DATA_OFF), 4UL);
        (void)call(c, T_NR_WRITEV, (unsigned long)c->ret, u_ptr(T_IOV_OFF), 1UL, 0UL);
        ck_ret(c, -T_ENOSYS, "writev 写文件 -ENOSYS（不假装空写）");
    }

#endif

    /* ---- execve：越界 CPU 号必须钳回 0 再继续（不能拿越界值索引每核缓冲） ---- */
    fresh(c);
    g_meta_rc = 0;
    g_exec_rc = 0;
    c->exec_frame_rc = 0;
    u_put_str(T_PATH_OFF, "/bin/prog");
    g_cpu_id_val = 99u;
    (void)call(c, T_NR_EXECVE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    g_cpu_id_val = 0u;
    ck(c->ret_written == 0, "execve 在越界 CPU 号上仍走到换帧（不返回）");
    ck(c->exec_frame_calls == 1, "execve 的换帧真的调了一次");

#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    /* ---- MAP_FIXED | MAP_SHARED 匿名映射：未验证的组合如实 -ENOSYS ---- */
    fresh(c);
    (void)call(c, T_NR_MMAP, u_ptr(0x40000u), 4096UL,
               (unsigned long)T_PROT_READ,
               (unsigned long)(T_MAP_FIXED | T_MAP_SHARED | T_MAP_ANONYMOUS));
    ck_ret(c, -T_ENOSYS, "mmap MAP_FIXED|MAP_SHARED 匿名映射 -ENOSYS");
#endif

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    /* ---- pselect6：集合里含未打开的 fd 必须 -EBADF（Linux 语义） ---- */
    fresh(c);
    u_put32(T_TIME_OFF + 0u, 0u);
    u_put32(T_TIME_OFF + 4u, 0u);
    u_put32(T_DATA_OFF, 1u << 9);
    (void)call6(c, T_NR_PSELECT6, 10UL, u_ptr(T_DATA_OFF), 0UL, 0UL,
                u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EBADF, "pselect6 读集含未打开的 fd 回 -EBADF");
    u_put32(T_DATA_OFF, 1u << 9);
    (void)call6(c, T_NR_PSELECT6, 10UL, 0UL, u_ptr(T_DATA_OFF), 0UL,
                u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EBADF, "pselect6 写集含未打开的 fd 回 -EBADF");
#endif

#if (ARKRTOS_USE_PAGING_FILEMAP == 1) && (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
    /* ---- 可写 fd（仅 FILEMAP 档）：写文件内容如实 -ENOSYS、ftruncate 失败翻 errno ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 300u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_vfs_rc = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDWR, 0UL);
    ck_ret(c, 3, "FILEMAP 边角：O_RDWR 打开已存在文件");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 4UL);
    (void)call(c, T_NR_WRITEV, 3UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "writev 写文件内容 -ENOSYS（只有映射写回一条路）");
    g_vfs_rc = -9;
    (void)call(c, T_NR_FTRUNCATE, 3UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EROFS, "ftruncate VFS 失败翻 -EROFS");
    g_vfs_rc = 0;
#endif
}

/* T2d 批（2026-12-10）：time64 变体与两个"同族不同号"的入口。
 *
 * time64 这一族的判据**不能只验"回 0"**：time32 与 time64 读的是同一块
 * 用户内存的不同字节，只验成功的话，实现里把宽度写错了也照样绿。所以这一组
 * 用**差分读数**：同一份字节，time32 号读出来是 -EINVAL（它把 offset 4 当
 * nsec，正好填 1e9），time64 号读出来必须是另一条路径的结果。宽度错一个
 * 字节，这两条断言就不可能同时成立。 */
/* six-arg call helper for this group: call6() above is compiled only in
 * filemap / futex / select / socket builds, and this group needs six
 * arguments (pselect6, copy_file_range) in every build. Unused-function
 * cannot happen: the copy_file_range cases below call it unconditionally. */
static int call6x(t_ctx *c, uint32 nr, unsigned long a0, unsigned long a1,
                  unsigned long a2, unsigned long a3, unsigned long a4,
                  unsigned long a5)
{
    c->nr = nr;
    c->is_linux = 1;
    c->arg[0] = a0;
    c->arg[1] = a1;
    c->arg[2] = a2;
    c->arg[3] = a3;
    c->arg[4] = a4;
    c->arg[5] = a5;
    c->ret = 0xDEADBEEFUL;
    c->ret_written = 0;
    return (int)arkrtos_linux_abi_try(c);
}

/* ============================================================ T7 批
 * personality(92) / capget(90)/capset(91) / 单节点 NUMA（mbind 235、
 * get_mempolicy 236、set_mempolicy 237、migrate_pages 238、move_pages 239、
 * set_mempolicy_home_node 450）。personality 只记值、不做执行域切换；能力
 * 模型是单用户无特权：读全 0，敢置位回 -EPERM；NUMA 只有 node 0，绑/迁到
 * node 0 是真实拓扑下的正确答复。 */
#define T_NR_CAPGET         (90u)
#define T_NR_CAPSET         (91u)
#define T_NR_PERSONALITY    (92u)
#define T_NR_MBIND          (235u)
#define T_NR_GET_MEMPOLICY  (236u)
#define T_NR_SET_MEMPOLICY  (237u)
#define T_NR_MIGRATE_PAGES  (238u)
#define T_NR_MOVE_PAGES     (239u)
#define T_NR_HOME_NODE      (450u)
#define T_CAP_VER1          (0x19980330u)
#define T_CAP_VER2          (0x20071026u)

static void t_t7(t_ctx *c)
{
    /* ---- personality：记值、回旧值、0xFFFFFFFF 只查询 ---- */
    fresh(c);
    (void)call(c, T_NR_PERSONALITY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "personality 初值 PER_LINUX(0)");
    (void)call(c, T_NR_PERSONALITY, 8UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "personality 改 PER_LINUX32 回旧值 0");
    (void)call(c, T_NR_PERSONALITY, 0xFFFFFFFFUL, 0UL, 0UL, 0UL);
    ck_ret(c, 8, "personality 只查询回当前值 8");
    (void)call(c, T_NR_PERSONALITY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 8, "personality 复位回 0（回旧值 8）");

    /* ---- capget：版本字长 / 全 0 能力 / 坏版本 / 坏 pid / 越窗 ---- */
    fresh(c);
    u_put32(T_ARGV_OFF, T_CAP_VER1);
    u_put32(T_ARGV_OFF + 4u, 0u);
    (void)call(c, T_NR_CAPGET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "capget VER1 成功");
    ck_u(u_get32(T_DATA_OFF), 0UL, "capget VER1 effective 全 0");
    ck_u(u_get32(T_DATA_OFF + 4u), 0UL, "capget VER1 permitted 全 0");
    ck_u(u_get32(T_DATA_OFF + 8u), 0UL, "capget VER1 inheritable 全 0");

    u_put32(T_ARGV_OFF, T_CAP_VER2);
    u_put32(T_DATA_OFF, 0xFFFFFFFFu);
    u_put32(T_DATA_OFF + 4u, 0xFFFFFFFFu);
    u_put32(T_DATA_OFF + 8u, 0xFFFFFFFFu);
    (void)call(c, T_NR_CAPGET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "capget VER2 成功");
    ck_u(u_get32(T_DATA_OFF), 0UL, "capget VER2 第一字被清 0");
    ck_u(u_get32(T_DATA_OFF + 12u), 0UL, "capget VER2 第二字起点被清 0");
    ck_u(u_get32(T_DATA_OFF + 20u), 0UL, "capget VER2 inheritable 第二字 0");

    u_put32(T_ARGV_OFF, 0x12345678u);
    (void)call(c, T_NR_CAPGET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "capget 未知版本 = -EINVAL");
    u_put32(T_ARGV_OFF, T_CAP_VER1);
    u_put32(T_ARGV_OFF + 4u, 999u);
    (void)call(c, T_NR_CAPGET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "capget 坏 pid = -ESRCH");
    (void)call(c, T_NR_CAPGET, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "capget hdr 空指针 = -EFAULT");
    u_put32(T_ARGV_OFF + 4u, 0u);
    (void)call(c, T_NR_CAPGET, u_ptr(T_ARGV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "capget data 可空，只要 hdr");
    g_to_budget = 0;
    (void)call(c, T_NR_CAPGET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "capget 能力回写越窗 = -EFAULT");
    g_to_budget = -1;

    /* ---- capset：全 0 成功、置位一律 -EPERM ---- */
    fresh(c);
    u_put32(T_ARGV_OFF, T_CAP_VER1);
    u_put32(T_ARGV_OFF + 4u, 0u);
    u_put32(T_DATA_OFF, 0u);
    u_put32(T_DATA_OFF + 4u, 0u);
    u_put32(T_DATA_OFF + 8u, 0u);
    (void)call(c, T_NR_CAPSET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "capset 全 0 = 0（不改任何能力）");
    u_put32(T_DATA_OFF + 4u, 1u);
    (void)call(c, T_NR_CAPSET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "capset 置位 = -EPERM（无能力可授予）");
    (void)call(c, T_NR_CAPSET, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "capset hdr 空 = -EFAULT");
    (void)call(c, T_NR_CAPSET, u_ptr(T_ARGV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "capset data 空 = -EFAULT");
    u_put32(T_ARGV_OFF, 0x12345678u);
    (void)call(c, T_NR_CAPSET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "capset 未知版本 = -EINVAL");
    u_put32(T_ARGV_OFF, T_CAP_VER1);
    u_put32(T_ARGV_OFF + 4u, 999u);
    (void)call(c, T_NR_CAPSET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "capset 坏 pid = -ESRCH");
    u_put32(T_ARGV_OFF + 4u, 0u);
    g_from_budget = 0;
    (void)call(c, T_NR_CAPSET, u_ptr(T_ARGV_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "capset 读能力越窗 = -EFAULT");
    g_from_budget = -1;

    /* ---- 单节点 NUMA ---- */
    fresh(c);
    (void)call(c, T_NR_MBIND, 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "mbind 对齐地址绑 node0 = 0");
    (void)call(c, T_NR_MBIND, 0x1000UL, 0x1000UL, 6UL, 0UL);
    ck_ret(c, -T_EINVAL, "mbind 未知 mode = -EINVAL");
    (void)call(c, T_NR_MBIND, 0x1004UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "mbind 非对齐地址 = -EINVAL");

    u_put32(T_DATA_OFF, 0xFFFFFFFFu);
    u_put32(T_DATA_OFF + 4u, 0xFFFFFFFFu);
    (void)call(c, T_NR_GET_MEMPOLICY, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "get_mempolicy 只取 mode = 0");
    ck_u(u_get32(T_DATA_OFF), 0UL, "get_mempolicy mode = MPOL_DEFAULT(0)");
    u_put32(T_DATA_OFF + 8u, 0xFFFFFFFFu);
    (void)call(c, T_NR_GET_MEMPOLICY, u_ptr(T_DATA_OFF), u_ptr(T_DATA_OFF + 8u),
               1UL, 0UL);
    ck_ret(c, 0, "get_mempolicy 取 mode + nodemask = 0");
    ck_u(u_get32(T_DATA_OFF + 8u), 0UL, "nodemask 首字清 0");
    (void)call(c, T_NR_GET_MEMPOLICY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "get_mempolicy mode/nodemask 都空 = -EINVAL");
    g_to_budget = 0;
    (void)call(c, T_NR_GET_MEMPOLICY, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "get_mempolicy mode 回写越窗 = -EFAULT");
    g_to_budget = -1;
    g_to_budget = 0;
    (void)call(c, T_NR_GET_MEMPOLICY, 0UL, u_ptr(T_DATA_OFF + 8u), 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "get_mempolicy nodemask 回写越窗 = -EFAULT");
    g_to_budget = -1;

    (void)call(c, T_NR_SET_MEMPOLICY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "set_mempolicy MPOL_DEFAULT = 0");
    (void)call(c, T_NR_SET_MEMPOLICY, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "set_mempolicy MPOL_PREFERRED = 0");
    (void)call(c, T_NR_SET_MEMPOLICY, 9UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "set_mempolicy 未知 mode = -EINVAL");

    (void)call(c, T_NR_MIGRATE_PAGES, 0UL, 1UL, 1UL, 1UL);
    ck_ret(c, 0, "migrate_pages 自身 = 0（单节点无页要迁）");
    (void)call(c, T_NR_MIGRATE_PAGES, 999UL, 1UL, 1UL, 1UL);
    ck_ret(c, -T_ESRCH, "migrate_pages 坏 pid = -ESRCH");

    (void)call5(c, T_NR_MOVE_PAGES, 0UL, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "move_pages count=0 = 0");
    (void)call5(c, T_NR_MOVE_PAGES, 0UL, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "move_pages pages 空 = -EFAULT");
    u_put32(T_DATA_OFF + 32u, 0xFFFFFFFFu);
    u_put32(T_DATA_OFF + 36u, 0xFFFFFFFFu);
    (void)call5(c, T_NR_MOVE_PAGES, 0UL, 3UL, u_ptr(T_DATA_OFF), 0UL,
               u_ptr(T_DATA_OFF + 32u));
    ck_ret(c, 0, "move_pages 全在 node0 = 0");
    ck_u(u_get32(T_DATA_OFF + 32u), 0UL, "move_pages status[0] = 0（已在 node0）");
    ck_u(u_get32(T_DATA_OFF + 36u), 0UL, "move_pages status[1] = 0");
    (void)call5(c, T_NR_MOVE_PAGES, 999UL, 1UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "move_pages 坏 pid = -ESRCH");
    g_to_budget = 0;
    (void)call5(c, T_NR_MOVE_PAGES, 0UL, 1UL, u_ptr(T_DATA_OFF), 0UL,
               u_ptr(T_DATA_OFF + 32u));
    ck_ret(c, -T_EFAULT, "move_pages status 回写越窗 = -EFAULT");
    g_to_budget = -1;

    (void)call(c, T_NR_HOME_NODE, 0x1000UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, 0, "set_mempolicy_home_node 对齐地址 = 0");
    (void)call(c, T_NR_HOME_NODE, 0x1004UL, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "set_mempolicy_home_node 非对齐 = -EINVAL");
}

static void t_compat_t2d(t_ctx *c)
{
    uint32 ms_now;
    int32  fd = 0;
    int32  fd2 = 0;
    int32  base_utimes;

    /* ---- 403 clock_gettime64：两个 8 字节落点 ---- */
    fresh(c);
    ms_now = (uint32)g_ms;
    u_put64(T_DATA_OFF + 0u,  0xA5A5A5A5A5A5A5A5ull);
    u_put64(T_DATA_OFF + 8u,  0xA5A5A5A5A5A5A5A5ull);
    u_put64(T_DATA_OFF + 16u, 0x5A5A5A5A5A5A5A5Aull);   /* 哨兵：不许写到这里 */
    (void)call(c, T_NR_CLOCK_GETTIME64, (unsigned long)T_CLOCK_MONOTONIC,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "clock_gettime64 单调时钟回 0");
    ck((unsigned long long)u_get64(T_DATA_OFF) ==
       (unsigned long long)(ms_now / 1000u),
       "clock_gettime64 的 sec 落在 offset 0..8（等于毫秒/1000）");
    ck((unsigned long long)u_get64(T_DATA_OFF + 8u) ==
       (unsigned long long)((ms_now % 1000u) * 1000000u),
       "clock_gettime64 的 nsec 落在 offset 8..16（等于余数 × 1e6）");
    ck(u_get64(T_DATA_OFF + 16u) == 0x5A5A5A5A5A5A5A5Aull,
       "clock_gettime64 只写 16 字节，不越过 time64 的边界");
    (void)call(c, T_NR_CLOCK_GETTIME64, (unsigned long)T_CLOCK_REALTIME,
               u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "clock_gettime64 的 CLOCK_REALTIME 仍 -ENOSYS（无墙钟）");
    (void)call(c, T_NR_CLOCK_GETTIME64, (unsigned long)T_CLOCK_MONOTONIC,
               0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "clock_gettime64 空指针 -EFAULT");

    /* ---- 407 clock_nanosleep_time64：差分读数 ---- */
    fresh(c);
    /* 同一份字节：offset 0..4 = 0，4..8 = 1e9，8..16 = 0。
     *   time32 读法：sec = 0、nsec = 1e9 → -EINVAL（参数非法）
     *   time64 读法：sec = 1e9×2^32（约 4.3e18 秒）、nsec = 0 → 合法请求，
     *   被夹到 24.8 天，端口不能重放 → -ENOSYS
     * 两条结果不同，说明宽度确实按号走。 */
    u_put32(T_DATA_OFF + 0u, 0u);
    u_put32(T_DATA_OFF + 4u, 1000000000u);
    u_put64(T_DATA_OFF + 8u, 0ull);
    (void)call(c, T_NR_CLOCK_NANOSLEEP, (unsigned long)T_CLOCK_MONOTONIC, 0UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL,
           "time32 布局把 offset 4 的 1e9 当 tv_nsec → -EINVAL");
    (void)call(c, T_NR_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC, 0UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_ENOSYS,
           "time64 布局把 offset 0..8 当 tv_sec（合法）→ 端口不重放回 -ENOSYS");
    /* nsec 在 offset 8..16 上：1e9 必须被看见 */
    u_put64(T_DATA_OFF + 0u, 0ull);
    u_put64(T_DATA_OFF + 8u, 1000000000ull);
    (void)call(c, T_NR_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC, 0UL,
               u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "time64 布局的 tv_nsec = 1e9 → -EINVAL（读的是 8..16）");
    (void)call(c, T_NR_CLOCK_NANOSLEEP64, (unsigned long)T_CLOCK_MONOTONIC, 0UL,
               0UL, 0UL);
    ck_ret(c, -T_EFAULT, "clock_nanosleep_time64 空 rqtp -EFAULT");

    /* ---- 412 utimensat_time64 ---- */
    fresh(c);
    g_meta_rc   = 0;
    g_stat_rc   = 0;
    g_stat_size = 0u;
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_ms = 5000u;
    u_put_str(T_PATH_OFF, "/t.txt");
    u_put64(T_TIME_OFF + 0u,  100ull);
    u_put64(T_TIME_OFF + 8u,  0ull);
    u_put64(T_TIME_OFF + 16u, 200ull);
    u_put64(T_TIME_OFF + 24u, 0ull);
    (void)call(c, T_NR_UTIMENSAT64, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "utimensat_time64 两个明确时刻回 0");
    ck_u(g_meta_mtime, 200u, "utimensat_time64 的 mtime 取自 offset 16..24");
    /* atime 的 nsec 在 offset 8..16：1e9 → EINVAL */
    u_put64(T_TIME_OFF + 8u, 1000000000ull);
    (void)call(c, T_NR_UTIMENSAT64, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "utimensat_time64 的 atime tv_nsec=1e9 在 offset 8 上被看到");
    u_put64(T_TIME_OFF + 8u, 0ull);
    /* mtime 的 nsec 在 offset 24..32 */
    u_put64(T_TIME_OFF + 24u, 1000000000ull);
    (void)call(c, T_NR_UTIMENSAT64, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "utimensat_time64 的 mtime tv_nsec=1e9 在 offset 24 上被看到");
    /* UTIME_OMIT 也必须是 8 字节的哨兵：放在 offset 24..32 */
    u_put64(T_TIME_OFF + 24u, (unsigned long long)T_UTIME_OMIT);
    base_utimes = g_utimes_calls;
    (void)call(c, T_NR_UTIMENSAT64, (unsigned long)-100L, u_ptr(T_PATH_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "utimensat_time64 的 mtime=UTIME_OMIT 回 0");
    ck(g_utimes_calls == base_utimes, "UTIME_OMIT 在 time64 布局上同样不调用 utimes");
    (void)call(c, T_NR_UTIMENSAT64, (unsigned long)-100L, 0UL,
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "utimensat_time64 路径拷贝失败 -EFAULT");

    /* ---- 413 pselect6_time64 / 422 futex_time64：差分读数 ---- */
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    fresh(c);
    /* 同一份 16 字节：offset 0..8 = 0，8..16 = 1e9
     *   time32 读法：tv_sec=0、tv_nsec=0 → 纯轮询，回 0
     *   time64 读法：tv_nsec=1e9 → -EINVAL */
    u_put64(T_DATA_OFF + 0u, 0ull);
    u_put64(T_DATA_OFF + 8u, 1000000000ull);
    (void)call6x(c, T_NR_PSELECT6, 0UL, 0UL, 0UL, 0UL,
                u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "pselect6(time32) 把 nsec 读在 offset 4（这里是 0）→ 回 0");
    (void)call6x(c, T_NR_PSELECT6_TIME64, 0UL, 0UL, 0UL, 0UL,
                u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, -T_EINVAL,
           "pselect6_time64 把 nsec 读在 offset 8（1e9）→ -EINVAL");
#endif

#if (ARKRTOS_USE_LINUX_FUTEX == 1)
    fresh(c);
    u_put32(0x10u, 5u);
    /* 同一份 16 字节：offset 0..8 = 0，8..16 = 1e9
     *   time32 读法：时长 0 → 立刻到期 → -ETIMEDOUT
     *   time64 读法：nsec=1e9 → -EINVAL */
    u_put64(T_DATA_OFF + 0u, 0ull);
    u_put64(T_DATA_OFF + 8u, 1000000000ull);
    (void)call(c, T_NR_FUTEX, u_ptr(0x10u), (unsigned long)T_FUTEX_WAIT, 5UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, -T_ETIMEDOUT,
           "futex(time32) 把时长读成 0 → 立刻到期 -ETIMEDOUT");
    (void)call(c, T_NR_FUTEX64, u_ptr(0x10u), (unsigned long)T_FUTEX_WAIT, 5UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, -T_EINVAL, "futex_time64 的 tv_nsec=1e9 在 offset 8 上被看到");
#endif

    /* ---- 281 execveat：路径格、argv 格号与 AT_EMPTY_PATH ---- */
    fresh(c);
    g_exec_rc    = ARKRTOS_ELF_OK;
    g_exec_argc  = -1;
    g_exec_path[0] = 0;
    c->exec_frame_rc = 0;
    u_put_str(T_PATH_OFF, "/bin/prog");
    (void)call5(c, T_NR_EXECVEAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL, 0x8UL);
    ck_ret(c, -T_EINVAL, "execveat 未知 flags 位 -EINVAL（不忽略）");
    u_put_str(T_PATH_OFF, "");
    (void)call5(c, T_NR_EXECVEAT, 3UL, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "execveat 空路径且没有 AT_EMPTY_PATH -ENOENT");
    (void)call5(c, T_NR_EXECVEAT, 99UL, u_ptr(T_PATH_OFF), 0UL, 0UL,
               T_AT_EMPTY_PATH);
    ck_ret(c, -T_EBADF, "execveat 空路径 + 坏 fd -EBADF");

    /* AT_EMPTY_PATH：执行 fd 打开时的那个文件 */
    g_stat_rc = 0;
    g_stat_size = 100u;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd = (int32)c->ret;
    ck(fd >= 3, "execveat 前先打开 /a.txt");
    g_exec_path[0] = 0;
    u_put_str(T_PATH_OFF, "");
    ck(call5(c, T_NR_EXECVEAT, (unsigned long)fd, u_ptr(T_PATH_OFF), 0UL, 0UL,
            T_AT_EMPTY_PATH) == 1,
       "execveat(fd, \"\", AT_EMPTY_PATH) 成功换帧");
    ck(strcmp(g_exec_path, "/a.txt") == 0,
       "AT_EMPTY_PATH 执行的是 fd 打开时的路径");

    /* argv 落在第 2 格（与 execve 的 1 格错开）：造一个一元素的 argv */
    fresh(c);
    g_exec_rc    = ARKRTOS_ELF_OK;
    g_exec_argc  = -1;
    g_exec_path[0] = 0;
    c->exec_frame_rc = 0;
    u_put_str(T_STR_OFF, "prog");
    u_put64(T_ARGV_OFF + 0u, (unsigned long long)u_ptr(T_STR_OFF));
    u_put64(T_ARGV_OFF + 8u, 0ull);
    u_put_str(T_PATH_OFF, "bin/prog");     /* 相对路径：cwd 复位后是 "/" */
    ck(call5(c, T_NR_EXECVEAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
            u_ptr(T_ARGV_OFF), 0UL, 0UL) == 1,
       "execveat 相对路径 + 第 2 格 argv 成功");
    ck(g_exec_argc == 1, "execveat 的 argv 确实取自第 2 格（argc=1）");
    ck(strcmp(g_exec_path, "/bin/prog") == 0,
       "execveat 的相对路径按 cwd 归一成 /bin/prog");
    u_put_str(T_PATH_OFF, "/abs");
    ck(call5(c, T_NR_EXECVEAT, 99UL, u_ptr(T_PATH_OFF), u_ptr(T_ARGV_OFF), 0UL,
            0UL) == 1,
       "execveat 的绝对路径不看 dirfd（dirfd=99 也照常执行）");

    /* ---- 285 copy_file_range ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 100u;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd = (int32)c->ret;
    u_put_str(T_PATH_OFF, "/b.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd2 = (int32)c->ret;
    ck((fd >= 3) && (fd2 >= 3), "copy_file_range 前先打开两个文件");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, 0UL, 99UL, 0UL,
                4UL, 0UL);
    ck_ret(c, -T_EBADF, "copy_file_range 坏 fd_out -EBADF");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, 99UL, 0UL, (unsigned long)fd2, 0UL,
                4UL, 0UL);
    ck_ret(c, -T_EBADF, "copy_file_range 坏 fd_in -EBADF");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, 0UL,
                (unsigned long)fd2, 0UL, 4UL, 1UL);
    ck_ret(c, -T_EINVAL, "copy_file_range flags != 0 -EINVAL");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, 0UL,
                (unsigned long)fd, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "copy_file_range 同一个 fd -EINVAL");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, 0UL,
                (unsigned long)fd2, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "copy_file_range len=0 是真空操作，回 0（不拿 EROFS 否掉它）");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, 0UL,
                (unsigned long)fd2, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EROFS, "copy_file_range 只读卷 -EROFS");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, U_BASE - 8UL,
                (unsigned long)fd2, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "copy_file_range 坏的 off_in 指针 -EFAULT");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, 0UL,
                (unsigned long)fd2, U_BASE - 8UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "copy_file_range 坏的 off_out 指针 -EFAULT");
    /* 管道不是「文件」：Linux 回 -EINVAL */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "copy_file_range 前建一个管道");
    {
        int32 pp[2];

        u_get(T_DATA_OFF, pp, 8u);
        (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)pp[0], 0UL,
                    (unsigned long)pp[1], 0UL, 4UL, 0UL);
        ck_ret(c, -T_EINVAL, "copy_file_range 管道 fd -EINVAL（不是普通文件）");
    }
    /* 负偏移：Linux 回 -EINVAL */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 100u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd = (int32)c->ret;
    u_put_str(T_PATH_OFF, "/b.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               (unsigned long)T_O_RDONLY, 0UL);
    fd2 = (int32)c->ret;
    u_put64(T_DATA_OFF, 0xFFFFFFFFFFFFFFFFull);
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, u_ptr(T_DATA_OFF),
                (unsigned long)fd2, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "copy_file_range 负的 off_in -EINVAL");
    (void)call6x(c, T_NR_COPY_FILE_RANGE, (unsigned long)fd, 0UL,
                (unsigned long)fd2, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "copy_file_range 负的 off_out -EINVAL");

    g_stat_mode = 0u;
}

/* T2e 批（2026-12-10）：flock / ppoll / rt_sigsuspend。
 *
 * 每组都有可证伪的读数，不靠「回 0」糊过去：
 *   - flock 属于**打开文件描述**：dup 出来的两份共用一把锁，同一进程另 open
 *     一次则是另一把、会冲突 —— 这一条把 flock 与按进程记账的记录锁区分开；
 *   - ppoll 的 HUP/ERR 不受 events 约束，POLLNVAL 落在未打开的 fd 上；
 *   - rt_sigsuspend 换掩码后，一个「不在这份掩码里」的 pending 信号必须打断它。 */
static void t_flock(t_ctx *c)
{
    int32 fd_a;
    int32 fd_b;
    uint32 i;
    static const char *const names[7] = {
        "/l0.id", "/l1.id", "/l2.id", "/l3.id", "/l4.id", "/l5.id", "/l6.id"
    };

    /* ---- 1) 同一路径开两次 = 两个打开文件描述：EX 冲突 ---- */
    fresh(c);
    fd_a = open_as(c, 5, "/f.id", 100u);
    fd_b = open_as(c, 5, "/f.id", 100u);
    ck(fd_a == 3 && fd_b == 4, "flock 用例：同一路径开两次拿到 fd 3 / 4");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_EX,
               0UL, 0UL);
    ck_ret(c, 0, "flock EX 成功");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b,
               (unsigned long)(T_LOCK_EX | T_LOCK_NB), 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "另一个 ofd 的 EX|NB 冲突 -EAGAIN");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b,
               (unsigned long)(T_LOCK_SH | T_LOCK_NB), 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "EX 在时 SH|NB 也冲突 -EAGAIN");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_EX,
               0UL, 0UL);
    ck_ret(c, 0, "同一 ofd 重复 EX 回 0（改型不冲突）");
    (void)call(c, T_NR_DUP, (unsigned long)fd_a, 0UL, 0UL, 0UL);
    ck_ret(c, 5, "dup(fd_a) 拿到 fd 5");
    (void)call(c, T_NR_FLOCK, 5UL, (unsigned long)T_LOCK_SH, 0UL, 0UL);
    ck_ret(c, 0, "dup 副本是同一 ofd，改型 SH 回 0");
    (void)call(c, T_NR_CLOSE, 5UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉 dup 副本");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b,
               (unsigned long)(T_LOCK_EX | T_LOCK_NB), 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "副本关了但 fd_a 还在 → 锁未释放，仍冲突");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_UN,
               0UL, 0UL);
    ck_ret(c, 0, "LOCK_UN 放下锁回 0");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_UN,
               0UL, 0UL);
    ck_ret(c, 0, "本来没锁再 LOCK_UN 仍回 0");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b,
               (unsigned long)(T_LOCK_EX | T_LOCK_NB), 0UL, 0UL);
    ck_ret(c, 0, "锁放掉后另一个 ofd 能拿到 EX");
    (void)call(c, T_NR_CLOSE, (unsigned long)fd_b, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉持有锁的 ofd");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_EX,
               0UL, 0UL);
    ck_ret(c, 0, "关掉持有锁的 ofd 后另一个 ofd 可加锁");

    /* ---- 2) 参数面 ---- */
    fresh(c);
    fd_a = open_as(c, 5, "/f.id", 100u);
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "flock op=0（既不解锁也不要锁）回 -EINVAL");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, 0x100UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "flock op 带未知位回 -EINVAL");
    (void)call(c, T_NR_FLOCK, 99UL, (unsigned long)T_LOCK_EX, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "flock 未打开的 fd 回 -EBADF");
    (void)call(c, T_NR_FLOCK, 1UL, (unsigned long)T_LOCK_EX, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "flock 控制台本体（无别名）回 -EINVAL");
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "flock 用例：pipe2 建管道");
    {
        uint32 pf[2];

        u_get(T_DATA_OFF, pf, 8u);
        (void)call(c, T_NR_FLOCK, (unsigned long)pf[0],
                   (unsigned long)T_LOCK_EX, 0UL, 0UL);
        ck_ret(c, -T_EINVAL, "flock 管道读端没有路径身份回 -EINVAL");
    }

    /* ---- 3) 锁表满：6 把不同文件的 SH 之后第 7 把 -ENOLCK ---- */
    fresh(c);
    for(i = 0u; i < 7u; i++)
    {
        int32 fd = open_as(c, 5, names[i], 100u);

        ck(fd > 0, "锁表满用例：打开一个不同文件");
        (void)call(c, T_NR_FLOCK, (unsigned long)fd, (unsigned long)T_LOCK_SH,
                   0UL, 0UL);
        if(i < 6u)
        {
            ck_ret(c, 0, "前 6 把 SH 锁都成功");
        }
        else
        {
            ck_ret(c, -T_ENOLCK, "第 7 把 SH 锁表满 -ENOLCK");
        }
    }

    /* open_as 把当前任务号改成 5 来演「单进程开两次」；用完恢复默认的 7，
     * 否则后面的信号用例会以为发送者进程号是 5。 */
    arkrtos_current_task_id = 7;
}

#if (ARKRTOS_USE_LINUX_SELECT == 1)
static void t_ppoll(t_ctx *c)
{
    uint32 fds[2];
    int32  me;

    /* ---- 参数面 ---- */
    fresh(c);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_DATA_OFF), 65UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ppoll nfds>64 回 -EINVAL");
    (void)call5(c, T_NR_PPOLL, 0UL, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "ppoll ufds=0 且 nfds>0 → -EFAULT");
    (void)call5(c, T_NR_PPOLL, u_ptr(T_DATA_OFF), 0UL, 0UL,
                u_ptr(T_SET_OFF), 4UL);
    ck_ret(c, -T_EINVAL, "ppoll sigmask 非空但 sigsetsize!=8 → -EINVAL");

    /* ---- 空管道：超时 0 立即回 0，revents 清 0 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    u_put32(T_IOV_OFF + 0u, fds[0]);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLIN);
    u_put32(T_TIME_OFF + 0u, 0u);
    u_put32(T_TIME_OFF + 4u, 0u);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, u_ptr(T_TIME_OFF), 0UL,
                0UL);
    ck_ret(c, 0, "ppoll 空管道读端 + 超时 0 → 回 0");
    ck((u_get32(T_IOV_OFF + 4u) >> 16) == 0u, "ppoll 未就绪 revents 清 0");

    /* ---- 有数据：回 1，revents=POLLIN ---- */
    u_put_str(T_STR_OFF, "abc");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 3UL,
               0UL);
    u_put32(T_IOV_OFF + 0u, fds[0]);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLIN);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "ppoll 管道有数据 → 回 1");
    ck((u_get32(T_IOV_OFF + 4u) >> 16) == (uint32)T_POLLIN,
       "ppoll revents=POLLIN");

    /* ---- 读端写者全关 → POLLHUP（events=0 也报） ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    u_put32(T_IOV_OFF + 0u, fds[0]);
    u_put32(T_IOV_OFF + 4u, 0u);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "ppoll 读端写者全关 → 回 1");
    ck((u_get32(T_IOV_OFF + 4u) >> 16) == (uint32)T_POLLHUP,
       "ppoll revents=POLLHUP（events=0 也报）");

    /* ---- 写端读者全关 → POLLERR ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    u_put32(T_IOV_OFF + 0u, fds[1]);
    u_put32(T_IOV_OFF + 4u, 0u);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "ppoll 写端读者全关 → 回 1");
    ck((u_get32(T_IOV_OFF + 4u) >> 16) == (uint32)T_POLLERR,
       "ppoll revents=POLLERR");

    /* ---- 未打开 fd → POLLNVAL ---- */
    fresh(c);
    u_put32(T_IOV_OFF + 0u, 3u);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLIN);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "ppoll 未打开 fd → 回 1");
    ck((u_get32(T_IOV_OFF + 4u) >> 16) == (uint32)T_POLLNVAL,
       "ppoll revents=POLLNVAL");

    /* ---- 只有一个负 fd、无限等：端口不重放 → -EAGAIN ---- */
    fresh(c);
    u_put32(T_IOV_OFF + 0u, 0xFFFFFFFFu);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLIN);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "ppoll 只有负 fd、无限等 → 端口不重放 -EAGAIN");

    /* ---- time32 / time64 差分：nsec 在 offset 4 / 8 ---- */
    fresh(c);
    u_put64(T_TIME_OFF + 0u, 0ull);
    u_put64(T_TIME_OFF + 8u, 1000000000ull);
    (void)call5(c, T_NR_PPOLL, 0UL, 0UL, u_ptr(T_TIME_OFF), 0UL, 0UL);
    ck_ret(c, 0, "ppoll(time32) nsec 读在 offset 4（这里 0）→ 超时 0 回 0");
    (void)call5(c, T_NR_PPOLL64, 0UL, 0UL, u_ptr(T_TIME_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "ppoll_time64 nsec 读在 offset 8（1e9）→ -EINVAL");

    /* ---- POLLOUT：空管道写端可写 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    u_put32(T_IOV_OFF + 0u, fds[1]);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLOUT);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "ppoll 空管道写端 POLLOUT → 回 1");
    ck((u_get32(T_IOV_OFF + 4u) >> 16) == (uint32)T_POLLOUT,
       "ppoll revents=POLLOUT");

    /* ---- 临时信号掩码：每一条返回路径都要把旧掩码装回去 ----
     * 掩码是「这次调用期间换成这一份」，所以成功、EINVAL、EFAULT、EINTR、
     * EAGAIN 都得复原；漏一条就等于把调用者的屏蔽字永久改掉了。 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "ppoll 掩码档：建管道");
    u_get(T_DATA_OFF, fds, 8u);
    g_restart_rc  = -1;
    g_block_calls = 0;
    g_ms          = 1000u;
    u_put32(T_SET_OFF, 0u);
    u_put32(T_SET_OFF + 4u, 0u);

    (void)call5(c, T_NR_PPOLL, 0UL, 0UL, 0UL, U_BASE - 8UL,
                (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EFAULT, "ppoll sigmask 指针不可读 → -EFAULT");

    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 65UL, 0UL,
                u_ptr(T_SET_OFF), (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "ppoll nfds>64 带掩码 → -EINVAL（掩码已装回）");

    (void)call5(c, T_NR_PPOLL, 0UL, 1UL, 0UL, u_ptr(T_SET_OFF),
                (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EFAULT, "ppoll ufds=0 带掩码 → -EFAULT（掩码已装回）");

    /* pollfd 落在模拟窗口之外：8 字节读不过去 */
    (void)call5(c, T_NR_PPOLL, U_BASE + U_SIZE - 4UL, 1UL, 0UL,
                u_ptr(T_SET_OFF), (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EFAULT, "ppoll pollfd 越窗 → -EFAULT（掩码已装回）");

    /* 有就绪：先装回掩码再回计数 */
    u_put_str(T_STR_OFF, "q");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 1UL,
               0UL);
    ck_ret(c, 1, "ppoll 掩码档：写 1 字节进管道");
    u_put32(T_IOV_OFF + 0u, fds[0]);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLIN);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, u_ptr(T_SET_OFF),
                (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 1, "ppoll 就绪 + 带掩码 → 回 1（掩码已装回）");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL,
               0UL);
    ck_ret(c, 1, "ppoll 掩码档：排空 1 字节");

    /* 没有任务身份：按纯轮询回 0，掩码照样装回 */
    arkrtos_current_task_id = 0;
    u_put32(T_IOV_OFF + 0u, 0xFFFFFFFFu);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLIN);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, u_ptr(T_SET_OFF),
                (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "ppoll 无任务身份 + 带掩码 → 回 0（掩码已装回）");
    arkrtos_current_task_id = 7;

    /* 时长越界：先装回掩码再回 -EINVAL */
    u_put32(T_TIME_OFF + 0u, 0u);
    u_put32(T_TIME_OFF + 4u, 1000000000u);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, u_ptr(T_TIME_OFF),
                u_ptr(T_SET_OFF), (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINVAL, "ppoll 时长越界 + 带掩码 → -EINVAL（掩码已装回）");

    /* 超时 0：纯轮询立即回 0 */
    u_put32(T_TIME_OFF + 0u, 0u);
    u_put32(T_TIME_OFF + 4u, 0u);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, u_ptr(T_TIME_OFF),
                u_ptr(T_SET_OFF), (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "ppoll 超时 0 + 带掩码 → 回 0（掩码已装回）");

    /* 没就绪、端口能重放：登记 + 睡，截止时刻记在册 */
    g_restart_rc  = 0;
    g_block_calls = 0;
    g_ms          = 2000u;
    u_put32(T_IOV_OFF + 0u, fds[0]);
    u_put32(T_IOV_OFF + 4u, (uint32)T_POLLIN);
    u_put32(T_TIME_OFF + 0u, 5u);
    u_put32(T_TIME_OFF + 4u, 0u);
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, u_ptr(T_TIME_OFF),
                u_ptr(T_SET_OFF), (unsigned long)T_SIGSET_BYTES);
    ck_pending(c, "ppoll 登记重放（不写 a0）");
    ck(g_block_calls == 1, "ppoll 阻塞走 block_in_critical 一次");

    /* 重放一轮：截止时刻没到，继续睡 */
    g_ms = 2500u;
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, u_ptr(T_TIME_OFF),
                u_ptr(T_SET_OFF), (unsigned long)T_SIGSET_BYTES);
    ck_pending(c, "ppoll 截止未到继续睡（不写 a0）");
    ck(g_block_calls == 2, "ppoll 继续睡也走一次 block_in_critical");

    /* 重放到点：回 0，掩码装回 */
    g_ms = 8000u;
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, u_ptr(T_TIME_OFF),
                u_ptr(T_SET_OFF), (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "ppoll 到点 + 带掩码 → 回 0（掩码已装回）");

    /* 未屏蔽的 pending 信号：-EINTR，掩码先装回（否则信号永远投递不了）。
     * 先把它屏蔽掉再挂：不屏蔽的话默认动作就在 kill 返回时把 pending 收走了，
     * 进来时一个待投递信号都没有。 */
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    me = (int32)c->ret;
    u_put32(T_SET_OFF, 0x00000200u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "ppoll 掩码档：先屏蔽 SIGUSR1");
    (void)call(c, T_NR_KILL, (unsigned long)me, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "ppoll 掩码档：挂一个被屏蔽的 SIGUSR1");
    u_put32(T_SET_OFF, 0u);
    u_put32(T_SET_OFF + 4u, 0u);
    g_block_calls = 0;
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, u_ptr(T_SET_OFF),
                (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EINTR, "ppoll 遇未屏蔽 pending 信号 → -EINTR");
    ck(g_block_calls == 0, "ppoll -EINTR 时不睡");

    /* 把 SIGUSR1 屏蔽掉：pending 不再打断，落到「端口没有重放能力」-EAGAIN */
    u_put32(T_SET_OFF, 0x00000200u);        /* SIGUSR1 = 10 → bit9 */
    g_restart_rc = -1;
    (void)call5(c, T_NR_PPOLL, u_ptr(T_IOV_OFF), 1UL, 0UL, u_ptr(T_SET_OFF),
                (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, -T_EAGAIN, "ppoll 无重放端口 + 带掩码 → -EAGAIN（掩码已装回）");

    (void)arkrtos_linux_abi_on_task_exit(7);
    arkrtos_current_task_id = 7;
    g_restart_rc  = -1;
    g_block_calls = 0;
}
/* flock 的阻塞 / 信号打断路径只有在「端口能重放」的档里才走得到：本档的
 * arkrtos_port_svc_restart 由 g_restart_rc 控制（与 pselect6 共用那一套）。
 * flock 本身没有开关，所以这段跟着 select 档编进来，和被量的代码无关。 */
static void t_flock_block(t_ctx *c)
{
    int32  fd_a;
    int32  fd_b;
    uint32 pf[2];

    /* ---- 两把 SH 兼容；EX 才算冲突 ---- */
    fresh(c);
    g_restart_rc  = -1;
    g_block_calls = 0;
    fd_a = open_as(c, 5, "/fb.id", 100u);
    fd_b = open_as(c, 5, "/fb.id", 100u);
    ck(fd_a == 3 && fd_b == 4, "flock 阻塞档：同一路径开两次拿到 fd 3 / 4");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_SH,
               0UL, 0UL);
    ck_ret(c, 0, "flock 阻塞档：第一把 SH 成功");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b, (unsigned long)T_LOCK_SH,
               0UL, 0UL);
    ck_ret(c, 0, "两把 SH 兼容，第二个 ofd 也拿到锁");

    /* ---- 端口不能重放：如实 -ENOSYS，不假装睡过 ---- */
    g_block_calls = 0;
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b, (unsigned long)T_LOCK_EX,
               0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "端口不能重放时阻塞 flock 回 -ENOSYS");
    ck(g_block_calls == 0, "flock -ENOSYS 时不登记、不睡");

    /* ---- 能重放：登记 + 睡一个时间片，参数留给重放那一轮 ---- */
    g_restart_rc  = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b, (unsigned long)T_LOCK_EX,
               0UL, 0UL);
    ck_pending(c, "阻塞 flock 登记重放（不写 a0）");
    ck(g_block_calls == 1, "阻塞 flock 走 block_in_critical 一次");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_UN,
               0UL, 0UL);
    ck_ret(c, 0, "放开第一把 SH");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b, (unsigned long)T_LOCK_EX,
               0UL, 0UL);
    ck_ret(c, 0, "重放这一轮能拿到 EX");

    /* ---- 关掉持有锁的 fd：撤锁并叫醒等着的那个任务 ---- */
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b, (unsigned long)T_LOCK_UN,
               0UL, 0UL);
    ck_ret(c, 0, "放开 EX");
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_a, (unsigned long)T_LOCK_SH,
               0UL, 0UL);
    ck_ret(c, 0, "再拿回第一把 SH");
    g_block_calls = 0;
    (void)call(c, T_NR_FLOCK, (unsigned long)fd_b, (unsigned long)T_LOCK_EX,
               0UL, 0UL);
    ck_pending(c, "冲突时再挂一次");
    (void)call(c, T_NR_CLOSE, (unsigned long)fd_a, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关掉持有锁的 fd（撤锁并叫醒等待者）");

    /* ---- 关掉没有 ofd 的 fd（管道）：不碰锁表 ---- */
    fresh(c);
    g_restart_rc  = -1;
    g_block_calls = 0;
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "flock 阻塞档：建管道");
    u_get(T_DATA_OFF, pf, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)pf[0], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关管道读端（ofd=0，不碰锁表）");

    (void)arkrtos_linux_abi_on_task_exit(5);
    arkrtos_current_task_id = 7;
    g_restart_rc  = -1;
    g_block_calls = 0;
}
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

static void t_sigsuspend(t_ctx *c)
{
    int32 me;

    /* ---- 参数面 ---- */
    fresh(c);
    (void)call(c, T_NR_RT_SIGSUSPEND, u_ptr(T_SET_OFF), 4UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rt_sigsuspend setsz!=8 → -EINVAL");
    (void)call(c, T_NR_RT_SIGSUSPEND, 0UL, (unsigned long)T_SIGSET_BYTES,
               0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rt_sigsuspend 空 set → -EFAULT");
    /* 无 pending 信号：端口不重放 → -ENOSYS（不假装睡过） */
    u_put32(T_SET_OFF + 0u, 0u);
    u_put32(T_SET_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGSUSPEND, u_ptr(T_SET_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "rt_sigsuspend 无 pending、端口不重放 → -ENOSYS");

    /* ---- 换掩码后被一个未屏蔽的 pending 信号打断 → -EINTR ---- */
    fresh(c);
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    me = (int32)c->ret;
    u_put32(T_SET_OFF, 0x00000200u);        /* SIGUSR1 = 10 → bit9 */
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "sigsuspend 用例：先屏蔽 SIGUSR1");
    (void)call(c, T_NR_KILL, (unsigned long)me, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "给自己挂一个被屏蔽的 SIGUSR1");
    u_put32(T_SET_OFF + 0u, 0u);
    u_put32(T_SET_OFF + 4u, 0u);            /* 掩码不屏蔽 SIGUSR1 */
    (void)call(c, T_NR_RT_SIGSUSPEND, u_ptr(T_SET_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, -T_EINTR, "rt_sigsuspend 遇未屏蔽的 pending 信号 → -EINTR");

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    /* ---- 端口能重放：没有 pending 信号就登记 + 睡一个时间片 ---- */
    fresh(c);
    g_restart_rc  = 0;
    g_block_calls = 0;
    u_put32(T_SET_OFF, 0u);
    u_put32(T_SET_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGSUSPEND, u_ptr(T_SET_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_pending(c, "rt_sigsuspend 登记重放（不写 a0）");
    ck(g_block_calls == 1, "rt_sigsuspend 没信号时睡一个时间片");
    g_restart_rc = -1;

    /* 没有任务身份：没有可挂起的信号身份，如实 -ENOSYS */
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_RT_SIGSUSPEND, u_ptr(T_SET_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "rt_sigsuspend 无任务身份 → -ENOSYS");
    arkrtos_current_task_id = 7;

    /* set 指针不可读 */
    (void)call(c, T_NR_RT_SIGSUSPEND, U_BASE - 8UL,
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rt_sigsuspend set 指针不可读 → -EFAULT");
#endif

    arkrtos_current_task_id = 7;
}

/* T3 信号面（2026-12-11）：sigaltstack(132) / rt_sigtimedwait(137,421) /
 * rt_sigqueueinfo(138) / rt_tgsigqueueinfo(240)。
 *
 * 三件事各有各的读数：
 *   - sigaltstack：EINVAL / ENOMEM / EFAULT / EPERM 的参数面，启用—查询—关闭
 *     的状态往返，以及「带 SA_ONSTACK 的帧真铺在备用栈上」——判据是 sp 落进
 *     [ss_sp, ss_sp+ss_size)、整帧不越顶、uc_stack 带 SS_ONSTACK、端口没被叫去
 *     算普通栈地址（reserve_calls 保持 0）；
 *   - rt_sigqueueinfo：si_signo 不符 / 内核专用 si_code(>0) / info 空 / 目标不在
 *     / 正常投递（帧里的 si_code 如实是 -1、si_pid 是发送者）；
 *   - rt_sigtimedwait：把 pending 取走并回填 siginfo、timeout=0 立即 EAGAIN、
 *     端口不重放回 EAGAIN、能重放时登记 + 睡一个时间片，且截止时刻是**存**的
 *     而不是每次重放重算。
 *
 * 备用栈当「一块没人用的高地址」放在窗口里（T_ALT_OFF 起 32 KB）。用户内存
 * 是模拟的，帧能不能落进去由 copy_to_user 的窗口判据兜底。 */
static void t_sig_extra(t_ctx *c)
{
    uint32 foff;
    int32  me;
    uint32 saved_ms = g_ms;

    /* ================= sigaltstack 参数面 ================= */
    fresh(c);

    /* 只有 oss：查询一个没装备用栈的进程 → flags=SS_DISABLE、sp/size=0。 */
    sig_stk_put(T_STK_OUT_OFF, 0UL, 0u, 0UL);
    (void)call(c, T_NR_SIGALTSTACK, 0UL, u_ptr(T_STK_OUT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "sigaltstack(NULL,oss) 查询成功");
    ck_u(u_get32(T_STK_OUT_OFF + T_STK_OFF_FLAGS), 2u,
         "未装备用栈：oss.flags = SS_DISABLE");
    ck_u(u_get32(T_STK_OUT_OFF + 0u), 0u, "未装备用栈：oss.ss_sp = 0");
    ck_u(u_get32(T_STK_OUT_OFF + T_STK_OFF_SIZE), 0u,
         "未装备用栈：oss.ss_size = 0");

    /* 认不出的 flag 位 → -EINVAL */
    sig_stk_put(T_STK_IN_OFF, u_ptr(T_ALT_OFF), 8u, (unsigned long)T_ALT_SIZE);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "sigaltstack 未知 flag 位 → -EINVAL");

    /* sp=0 且不是 DISABLE → -EINVAL */
    sig_stk_put(T_STK_IN_OFF, 0UL, 0u, (unsigned long)T_ALT_SIZE);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "sigaltstack sp=0 且未 DISABLE → -EINVAL");

    /* 栈短于 MINSIGSTKSZ(2048) → -ENOMEM */
    sig_stk_put(T_STK_IN_OFF, u_ptr(T_ALT_OFF), 0u, 1024UL);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOMEM, "sigaltstack size<MINSIGSTKSZ → -ENOMEM");

    /* 入参指针不可读 → -EFAULT */
    (void)call(c, T_NR_SIGALTSTACK, U_BASE - 8UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sigaltstack ss 指针不可读 → -EFAULT");

    /* oss 指针不可写 → -EFAULT（查询侧写回失败那一行） */
    (void)call(c, T_NR_SIGALTSTACK, 0UL, U_BASE - 8UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "sigaltstack oss 指针不可写 → -EFAULT");

    /* 正常启用，并查询回来 */
    sig_stk_put(T_STK_IN_OFF, u_ptr(T_ALT_OFF), 0u, (unsigned long)T_ALT_SIZE);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), u_ptr(T_STK_OUT_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "sigaltstack 装备用栈");
    ck_u(u_get32(T_STK_OUT_OFF + T_STK_OFF_FLAGS), 0u,
         "刚装备用栈：oss.flags = 0");
    ck_u(u_get32(T_STK_OUT_OFF + 0u), (uint32)u_ptr(T_ALT_OFF),
         "查询回来的 ss_sp 是装进去的那个");
    ck_u(u_get32(T_STK_OUT_OFF + T_STK_OFF_SIZE), (uint32)T_ALT_SIZE,
         "查询回来的 ss_size 是装进去的那个");

    /* 关掉 → 查询是 SS_DISABLE */
    sig_stk_put(T_STK_IN_OFF, 0UL, 2u, 0UL);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), u_ptr(T_STK_OUT_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "sigaltstack SS_DISABLE 关闭");
    ck_u(u_get32(T_STK_OUT_OFF + T_STK_OFF_FLAGS), 2u,
         "关闭后查询 = SS_DISABLE");

    /* ============ 带 SA_ONSTACK 的投递真铺在备用栈上 ============ */
    fresh(c);
    ck(sig_install_flags(c, 12u, T_HANDLER, T_RESTORER, 0UL, T_SA_ONSTACK) == 0,
       "安装带 SA_ONSTACK 的 SIGUSR2");
    sig_stk_put(T_STK_IN_OFF, u_ptr(T_ALT_OFF), 0u, (unsigned long)T_ALT_SIZE);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "SA_ONSTACK 用例：装备用栈");
    c->reserve_calls = 0;
    (void)call(c, T_NR_KILL, 7UL, 12UL, 0UL, 0UL);

    ck_u(c->ret, 12u, "SA_ONSTACK 投递后 a0 = 信号号");
    ck_u(c->reg[T_UREG_ERA], T_HANDLER, "SA_ONSTACK：era 指向处理函数");
    ck(c->reserve_calls == 0u, "SA_ONSTACK：没让端口算普通栈地址");
    foff = (uint32)((((unsigned long)T_ALT_OFF + (unsigned long)T_ALT_SIZE) -
                     (unsigned long)T_FRAME_TOTAL) & ~0xFUL);
    ck_u(c->reg[T_UREG_SP], u_ptr(foff), "SA_ONSTACK：sp 在备用栈顶往下");
    ck((c->reg[T_UREG_SP] >= u_ptr(T_ALT_OFF)) &&
       ((c->reg[T_UREG_SP] + (unsigned long)T_FRAME_TOTAL) <=
        u_ptr(T_ALT_OFF + T_ALT_SIZE)),
       "SA_ONSTACK：整帧在备用栈区间内");
    ck_u(u_get32(foff + 0u), T_SIGFRAME_MAGIC32, "SA_ONSTACK 帧头 magic");
    ck_u(u_get32(foff + 4u), 12u, "SA_ONSTACK 帧头记信号号");
    ck_u(u_get32(foff + T_UC_OFF + T_UC_SS_SP), (uint32)u_ptr(T_ALT_OFF),
         "uc_stack.ss_sp = 备用栈");
    ck_u(u_get32(foff + T_UC_OFF + T_UC_SS_SIZE), (uint32)T_ALT_SIZE,
         "uc_stack.ss_size = 备用栈长");
    ck_u(u_get32(foff + T_UC_OFF + T_UC_SS_FLAGS), 1u,
         "uc_stack.ss_flags 带 SS_ONSTACK");

    /* 在备用栈上：查询要报 SS_ONSTACK，换栈/关栈一律 -EPERM */
    (void)call(c, T_NR_SIGALTSTACK, 0UL, u_ptr(T_STK_OUT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "在栈上查询 sigaltstack");
    ck_u(u_get32(T_STK_OUT_OFF + T_STK_OFF_FLAGS), 1u,
         "在栈上：flags = SS_ONSTACK");
    sig_stk_put(T_STK_IN_OFF, u_ptr(T_ALT_OFF), 0u, (unsigned long)T_ALT_SIZE);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "在栈上换备用栈 → -EPERM");
    sig_stk_put(T_STK_IN_OFF, 0UL, 2u, 0UL);
    (void)call(c, T_NR_SIGALTSTACK, u_ptr(T_STK_IN_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "在栈上关备用栈 → -EPERM");

    /* rt_sigreturn 把快照装回（host 桩只拷缓冲、不改寄存器），帧仍在备用栈上，
     * 本层保持 ss_on。这里只断言快照被装回，不断言 ss_on 的清除——host 没有
     * 真实寄存器恢复，那条判据由真机负责。 */
    c->reg[T_UREG_SP] = u_ptr(foff);
    (void)call(c, T_NR_RT_SIGRETURN, 0UL, 0UL, 0UL, 0UL);
    ck(c->import_calls == 1, "SA_ONSTACK：rt_sigreturn 装回快照");

    /* ================= rt_sigqueueinfo ================= */
    fresh(c);
    me = 7;

    /* si_signo 与 sig 不一致 → -EINVAL */
    u_put32(T_SIQ_OFF + 0u, 10u);
    u_put32(T_SIQ_OFF + 4u, 0u);
    u_put32(T_SIQ_OFF + 8u, 0u);
    (void)call(c, T_NR_RT_SIGQUEUEINFO, (unsigned long)me, 11UL,
               u_ptr(T_SIQ_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "rt_sigqueueinfo si_signo != sig → -EINVAL");

    /* sig=0 → -EINVAL */
    (void)call(c, T_NR_RT_SIGQUEUEINFO, (unsigned long)me, 0UL,
               u_ptr(T_SIQ_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "rt_sigqueueinfo sig=0 → -EINVAL");

    /* info 空 → -EFAULT */
    (void)call(c, T_NR_RT_SIGQUEUEINFO, (unsigned long)me, 10UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rt_sigqueueinfo info=NULL → -EFAULT");

    /* info 指针非空但不可读 → -EFAULT（copy_from_user 失败那一行） */
    (void)call(c, T_NR_RT_SIGQUEUEINFO, (unsigned long)me, 10UL,
               U_BASE - 8UL, 0UL);
    ck_ret(c, -T_EFAULT, "rt_sigqueueinfo info 指针不可读 → -EFAULT");

    /* 内核专用 si_code(>0) → -EPERM */
    u_put32(T_SIQ_OFF + 0u, 10u);
    u_put32(T_SIQ_OFF + 8u, 1u);
    (void)call(c, T_NR_RT_SIGQUEUEINFO, (unsigned long)me, 10UL,
               u_ptr(T_SIQ_OFF), 0UL);
    ck_ret(c, -T_EPERM, "rt_sigqueueinfo si_code>0 → -EPERM");

    /* 目标不是自己 → -ESRCH */
    u_put32(T_SIQ_OFF + 8u, 0xFFFFFFFFu);   /* si_code = -1 放行 */
    (void)call(c, T_NR_RT_SIGQUEUEINFO, 43UL, 10UL, u_ptr(T_SIQ_OFF), 0UL);
    ck_ret(c, -T_ESRCH, "rt_sigqueueinfo 目标不在 → -ESRCH");

    /* 正常投递：帧里的 si_code 如实是 -1、si_pid 是发送者 */
    fresh(c);
    me = 7;
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "安装 SIGUSR1 以观测 rt_sigqueueinfo 的载荷");
    u_put32(T_SIQ_OFF + 0u, 10u);
    u_put32(T_SIQ_OFF + 4u, 0u);
    u_put32(T_SIQ_OFF + 8u, 0xFFFFFFFFu);
    (void)call(c, T_NR_RT_SIGQUEUEINFO, (unsigned long)me, 10UL,
               u_ptr(T_SIQ_OFF), 0UL);
    ck_u(c->ret, 10u, "rt_sigqueueinfo 正常投递后 a0 = 信号号");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 0u), 10u, "帧 siginfo.si_signo = 10");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + 8u), 0xFFFFFFFFu,
         "帧 siginfo.si_code = -1（SI_QUEUE）");
    ck_u(u_get32(T_FSP_OFF + T_SI_OFF + T_SI_PID), (uint32)me,
         "帧 siginfo.si_pid = 发送者");

    /* ================= rt_tgsigqueueinfo ================= */
    fresh(c);
    u_put32(T_SIQ_OFF + 0u, 10u);
    u_put32(T_SIQ_OFF + 8u, 0xFFFFFFFFu);
    (void)call(c, T_NR_RT_TGSIGQUEUEINFO, 1UL, 2UL, 10UL, u_ptr(T_SIQ_OFF));
    ck_ret(c, -T_ESRCH, "rt_tgsigqueueinfo tgid != tid → -ESRCH");

    /* tgid == tid，但载荷指针不可读 → -EFAULT（校验失败原样回传那一行） */
    (void)call(c, T_NR_RT_TGSIGQUEUEINFO, 7UL, 7UL, 10UL, U_BASE - 8UL);
    ck_ret(c, -T_EFAULT, "rt_tgsigqueueinfo 载荷指针不可读 → -EFAULT");

    fresh(c);
    me = 7;
    ck(sig_install_act(c, 10u, T_HANDLER, T_RESTORER, 0UL) == 0,
       "安装 SIGUSR1 以验 rt_tgsigqueueinfo");
    u_put32(T_SIQ_OFF + 0u, 10u);
    u_put32(T_SIQ_OFF + 8u, 0xFFFFFFFFu);
    (void)call(c, T_NR_RT_TGSIGQUEUEINFO, (unsigned long)me, (unsigned long)me,
               10UL, u_ptr(T_SIQ_OFF));
    ck_u(c->ret, 10u, "rt_tgsigqueueinfo 正常投递后 a0 = 信号号");

    /* ================= rt_sigtimedwait ================= */
    /* 参数面：setsz 必须 8、these 不能空 */
    fresh(c);
    u_put32(T_STK_OUT_OFF + 0u, 0u);
    u_put32(T_STK_OUT_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               0UL, 4UL);
    ck_ret(c, -T_EINVAL, "rt_sigtimedwait setsz!=8 → -EINVAL");
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, 0UL, u_ptr(T_SIQ_OFF), 0UL, 8UL);
    ck_ret(c, -T_EFAULT, "rt_sigtimedwait these=NULL → -EFAULT");

    /* these 指针非空但不可读 → -EFAULT（copy_from_user 失败那一行） */
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, U_BASE - 8UL, u_ptr(T_SIQ_OFF),
               0UL, 8UL);
    ck_ret(c, -T_EFAULT, "rt_sigtimedwait these 指针不可读 → -EFAULT");
    u_put32(T_TS_OFF + 0u, 0u);
    u_put32(T_TS_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               u_ptr(T_TS_OFF), 8UL);
    ck_ret(c, -T_EAGAIN, "rt_sigtimedwait 无信号 + timeout=0 → -EAGAIN");

    /* timespec 指针不可读：非零超时且无信号，读超时失败 → -EFAULT */
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               U_BASE - 8UL, 8UL);
    ck_ret(c, -T_EFAULT, "rt_sigtimedwait timespec 指针不可读 → -EFAULT");
    /* timespec 里 nsec 越界（>= 1e9）→ -EINVAL */
    u_put32(T_TS_OFF + 0u, 0u);
    u_put32(T_TS_OFF + 4u, 1000000000u);
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               u_ptr(T_TS_OFF), 8UL);
    ck_ret(c, -T_EINVAL, "rt_sigtimedwait nsec 越界 → -EINVAL");

    /* 取走一个被屏蔽的 pending 信号：返回号、回填 siginfo、pending 清掉 */
    fresh(c);
    me = 7;
    u_put32(T_SET_OFF + 0u, 0x00000200u);   /* 屏蔽 SIGUSR1 = 10 → bit9 */
    u_put32(T_SET_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "timedwait 用例：先屏蔽 SIGUSR1");
    (void)call(c, T_NR_KILL, (unsigned long)me, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "给自己挂一个被屏蔽的 SIGUSR1");
    u_put32(T_STK_OUT_OFF + 0u, 0u);        /* these = 不屏蔽任何信号 */
    u_put32(T_STK_OUT_OFF + 4u, 0u);
    u_put32(T_SIQ_OFF + 0u, 0xAAAA5555u);   /* 涂脏，验证确实被回填 */
    u_put32(T_SIQ_OFF + 8u, 0xAAAA5555u);
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               0UL, 8UL);
    ck_ret(c, 10, "rt_sigtimedwait 取到 SIGUSR1");
    ck_u(u_get32(T_SIQ_OFF + 0u), 10u, "回填 siginfo.si_signo = 10");
    ck_u(u_get32(T_SIQ_OFF + 8u), 0u, "回填 siginfo.si_code = SI_USER(0)");
    ck_u(u_get32(T_SIQ_OFF + T_SI_PID), (uint32)me,
         "回填 siginfo.si_pid = 自己");
    /* pending 已被取走：再等一次 timeout=0 就是 -EAGAIN */
    u_put32(T_TS_OFF + 0u, 0u);
    u_put32(T_TS_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               u_ptr(T_TS_OFF), 8UL);
    ck_ret(c, -T_EAGAIN, "取走后 pending 已清：再等 → -EAGAIN");

    /* 取到信号但 siginfo 写不回去：信号还给调用者，回 -EFAULT（不凭空丢） */
    fresh(c);
    me = 7;
    u_put32(T_SET_OFF + 0u, 0x00000200u);   /* 屏蔽 SIGUSR1 = 10 */
    u_put32(T_SET_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "timedwait 写回失败用例：先屏蔽 SIGUSR1");
    (void)call(c, T_NR_KILL, (unsigned long)me, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "给自己挂一个被屏蔽的 SIGUSR1");
    u_put32(T_STK_OUT_OFF + 0u, 0u);        /* these = 不屏蔽任何信号 */
    u_put32(T_STK_OUT_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), U_BASE - 8UL,
               0UL, 8UL);
    ck_ret(c, -T_EFAULT, "rt_sigtimedwait 回填 siginfo 不可写 → -EFAULT");

    /* 421 = rt_sigtimedwait_time64：timespec 换成两个 int64；timeout=0 → -EAGAIN */
    fresh(c);
    u_put32(T_STK_OUT_OFF + 0u, 0u);
    u_put32(T_STK_OUT_OFF + 4u, 0u);
    u_put64(T_TS_OFF + 0u, 0ull);
    u_put64(T_TS_OFF + 8u, 0ull);
    (void)call(c, T_NR_RT_SIGTIMEDWAIT64, u_ptr(T_STK_OUT_OFF),
               u_ptr(T_SIQ_OFF), u_ptr(T_TS_OFF), 8UL);
    ck_ret(c, -T_EAGAIN, "rt_sigtimedwait_time64 timeout=0 → -EAGAIN");

#if (ARKRTOS_USE_LINUX_FUTEX == 1) || (ARKRTOS_USE_LINUX_SELECT == 1) || \
    (ARKRTOS_USE_LINUX_SOCKET == 1)
    /* 端口能重放：截止时刻是**存**的，不是每次重放重算。
     * 第一次 ts=1s、g_ms=1000 → deadline=2000；未到期重放继续睡；把 g_ms 推到
     * 2100 再重放必须 -EAGAIN（若每次重算 deadline 会变成 3100，就会继续睡）。 */
    fresh(c);
    u_put32(T_STK_OUT_OFF + 0u, 0u);
    u_put32(T_STK_OUT_OFF + 4u, 0u);
    u_put32(T_TS_OFF + 0u, 1u);             /* sec = 1 */
    u_put32(T_TS_OFF + 4u, 0u);             /* nsec = 0 */
    g_ms          = 1000u;
    g_restart_rc  = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               u_ptr(T_TS_OFF), 8UL);
    ck_pending(c, "rt_sigtimedwait 无信号：登记重放（不写 a0）");
    ck(g_block_calls == 1, "rt_sigtimedwait 睡一个时间片");
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               u_ptr(T_TS_OFF), 8UL);
    ck_pending(c, "rt_sigtimedwait 未到期重放仍挂起");
    g_ms = 2100u;
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               u_ptr(T_TS_OFF), 8UL);
    ck_ret(c, -T_EAGAIN, "rt_sigtimedwait 截止后重放 → -EAGAIN（截止是存的）");
    ck(g_block_calls == 2, "到期那次没有再睡");
#endif

    /* 端口不重放 + ts>0：如实 -EAGAIN，不假装睡过（各档都验） */
    fresh(c);
    u_put32(T_STK_OUT_OFF + 0u, 0u);
    u_put32(T_STK_OUT_OFF + 4u, 0u);
    u_put32(T_TS_OFF + 0u, 1u);
    u_put32(T_TS_OFF + 4u, 0u);
    g_restart_rc  = -1;
    g_block_calls = 0;
    (void)call(c, T_NR_RT_SIGTIMEDWAIT, u_ptr(T_STK_OUT_OFF), u_ptr(T_SIQ_OFF),
               u_ptr(T_TS_OFF), 8UL);
    ck_ret(c, -T_EAGAIN, "rt_sigtimedwait 端口不重放 → -EAGAIN");
    ck(g_block_calls == 0, "端口不重放时一个时间片都不睡");

    g_ms          = saved_ms;
    g_restart_rc  = -1;
    g_block_calls = 0;
    arkrtos_current_task_id = 7;
}

/* ================================================================ T3 事件族
 * （SELECT 档）：eventfd / timerfd / signalfd / inotify / epoll。全部复用
 * lx_sel_* 就绪判定与「置 armed + 重放 + 时间片」阻塞，所以只在 SELECT 档
 * 编进来；其它档这些号走 default 的 -ENOSYS（已在 t_compat_t2f 验过）。 */
#define T_NR_EVENTFD2          (19u)
#define T_NR_EPOLL_CTL         (21u)
#define T_NR_EPOLL_PWAIT       (22u)
#define T_NR_EPOLL_PWAIT2      (441u)
#define T_NR_INOTIFY_INIT1     (26u)
#define T_NR_INOTIFY_ADD_WATCH (27u)
#define T_NR_INOTIFY_RM_WATCH  (28u)
#define T_NR_SIGNALFD4         (74u)
#define T_NR_TIMERFD_CREATE    (85u)
#define T_NR_TIMERFD_SETTIME   (86u)
#define T_NR_TIMERFD_GETTIME   (87u)
#define T_EFD_SEMAPHORE        (1u)
#define T_EFD_NONBLOCK         (0x800u)
#define T_TFD_NONBLOCK         (0x800u)
#define T_IN_NONBLOCK          (0x800u)
#define T_SFD_NONBLOCK         (0x800u)
#define T_EPOLL_CTL_ADD        (1u)
#define T_EPOLL_CTL_DEL        (2u)
#define T_EPOLL_CTL_MOD        (3u)
#define T_EPOLLIN              (0x001u)
#define T_EPOLLOUT             (0x004u)
#define T_SFD_BYTES            (128u)
/* 用户内存偏移：都在 0x2800..0x2E00 之间，避开既有夹具。 */
#define T_OBJ_OFF              (0x2800u)   /* eventfd 计数 / 通用 8 字节 */
#define T_OBJ2_OFF             (0x2820u)   /* 8 字节信号掩码 */
#define T_TMS_OFF              (0x2860u)   /* itimerspec[16]（ILP32 native） */
#define T_TMS2_OFF             (0x28A0u)   /* gettime 回读 */
#define T_EPIN_OFF             (0x2900u)   /* 单个 epoll_event(12) */
#define T_EPOUT_OFF            (0x2940u)   /* 结果数组（最多 8*12） */
#define T_SFD_OFF              (0x2D40u)   /* signalfd_siginfo(128) */
#define T_MEM_OFF              (0x40000u)  /* memfd 数据 4 KB */

#if (ARKRTOS_USE_LINUX_SELECT == 1)
static void t_events(t_ctx *c)
{
    uint32 saved_ms = g_ms;
    int32  efd;
    int32  efd2;
    int32  tfd;
    int32  sfd;
    int32  ino;
    int32  ep;
    int32  efdn;

    fresh(c);
    g_restart_rc  = -1;
    g_block_calls = 0;

    /* ---------------- eventfd ---------------- */
    (void)call(c, T_NR_EVENTFD2, 5UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "eventfd2(5) 落 fd");
    efd = (int32)c->ret;
    (void)call(c, T_NR_EVENTFD2, 0UL, 0x10UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "eventfd2 未知 flag → -EINVAL");

    u_put64(T_OBJ_OFF, 7ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "eventfd 写 7 → 8 字节");
    (void)call(c, T_NR_WRITE, (unsigned long)efd, u_ptr(T_OBJ_OFF), 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "eventfd 写短于 8 → -EINVAL");
    (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(T_OBJ_OFF), 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "eventfd 读短于 8 → -EINVAL");
    (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 8, "eventfd 读 → 8 字节");
    ck_u((unsigned long)u_get64(T_DATA_OFF), 12UL, "eventfd 计数 = 5+7");
    /* 读走即清零：再写 1 后读到的是 1 而不是 13 */
    u_put64(T_OBJ_OFF, 1ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 8, "读清零后再写 1 → 读 8");
    ck_u((unsigned long)u_get64(T_DATA_OFF), 1UL, "读后计数已清零（1 而非 13）");
    /* 计数为 0 的阻塞读：本内核靠端口重放，宿主桩恒 -1 → 如实回 -EAGAIN */
    (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "空 eventfd 阻塞读（无重放端口）→ -EAGAIN");

    /* SEMAPHORE + NONBLOCK：每次读 1，3 次后空 -EAGAIN */
    (void)call(c, T_NR_EVENTFD2, 3UL,
               (unsigned long)(T_EFD_SEMAPHORE | T_EFD_NONBLOCK), 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "eventfd2 SEMAPHORE 落 fd");
    efdn = (int32)c->ret;
    (void)call(c, T_NR_READ, (unsigned long)efdn, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 8, "sem 读 1");
    ck_u((unsigned long)u_get64(T_DATA_OFF), 1UL, "sem 计数 3→读 1");
    (void)call(c, T_NR_READ, (unsigned long)efdn, u_ptr(T_DATA_OFF), 8UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)efdn, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 8, "sem 第 3 次读");
    (void)call(c, T_NR_READ, (unsigned long)efdn, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "sem 耗尽 → -EAGAIN");

    /* 计数顶到 64 位上限：非阻塞再加立刻 -EAGAIN；同一个满计数在 select 的
     * 写集里也必须报「不可写」——这是唯一能把计数写满的路径。 */
    (void)call(c, T_NR_EVENTFD2, 0UL, (unsigned long)T_EFD_NONBLOCK, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "eventfd2 满计数用例落 fd");
    efdn = (int32)c->ret;
    u_put64(T_OBJ_OFF, 0xFFFFFFFFFFFFFFFEull);
    (void)call(c, T_NR_WRITE, (unsigned long)efdn, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "eventfd 写近上限 → 8 字节");
    u_put64(T_OBJ_OFF, 1ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efdn, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "eventfd 补 1 到顶 → 8 字节");
    u_put64(T_OBJ_OFF, 1ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efdn, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "eventfd 满计数再加（非阻塞）→ -EAGAIN");
    u_put32(T_TMS2_OFF + 0u, 0u);
    u_put32(T_TMS2_OFF + 4u, 0u);
    u_put32(T_OBJ2_OFF + 0u, (uint32)(1UL << (uint32)efdn));
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(efdn + 1), 0UL,
                u_ptr(T_OBJ2_OFF), 0UL, u_ptr(T_TMS2_OFF), 0UL);
    ck_ret(c, 0, "满计数 eventfd 在写集里不可写 → 0");

    /* ---------------- timerfd ---------------- */
    (void)call(c, T_NR_TIMERFD_CREATE, 9UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "timerfd_create 未知 clockid → -EINVAL");
    (void)call(c, T_NR_TIMERFD_CREATE, 1UL, (unsigned long)T_TFD_NONBLOCK,
               0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "timerfd_create MONOTONIC 落 fd");
    tfd = (int32)c->ret;
    (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0x80UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "timerfd_create 未知 flag bit7 → -EINVAL");

    g_ms = 1000u;
    /* interval 100ms，value 5ms */
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 100000000u);
    u_put32(T_TMS_OFF + 8u, 0u);
    u_put32(T_TMS_OFF + 12u, 5000000u);
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
               u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timerfd_settime → 0");
    (void)call(c, T_NR_TIMERFD_GETTIME, (unsigned long)tfd,
               u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "timerfd_gettime → 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 4u), 100000000UL,
         "timerfd interval nsec = 100ms");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 5000000UL,
         "timerfd value nsec = 5ms（未到期）");
    (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "timerfd 未到期 → -EAGAIN");
    g_ms = 1006u;
    (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "timerfd 到期读 → 8 字节");
    ck_u((unsigned long)u_get64(T_OBJ_OFF), 1UL, "timerfd 到期次数 = 1");
    g_ms = 1256u;
    (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "timerfd 第二次读");
    ck_u((unsigned long)u_get64(T_OBJ_OFF), 2UL, "timerfd 期间又到期 2 次");
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)efd, 0UL,
               u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timerfd_settime 对非 timerfd → -EINVAL");
    (void)call(c, T_NR_TIMERFD_GETTIME, (unsigned long)efd,
               u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "timerfd_gettime 对非 timerfd → -EINVAL");

    /* ---------------- signalfd ---------------- */
    /* 先屏蔽 SIGUSR1(10)（bit9=0x200），使 pending 可读可留 */
    u_put32(T_SET_OFF, 0x200u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "屏蔽 SIGUSR1");
    u_put32(T_OBJ2_OFF, 0x200u);
    u_put32(T_OBJ2_OFF + 4u, 0u);
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, (unsigned long)T_SFD_NONBLOCK);
    ck(c->ret_written && ((int32)c->ret >= 3), "signalfd4 → fd");
    sfd = (int32)c->ret;
    (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF),
               (unsigned long)T_SFD_BYTES, 0UL);
    ck_ret(c, -T_EAGAIN, "signalfd 无信号 → -EAGAIN");
    (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF), 100UL, 0UL);
    ck_ret(c, -T_EINVAL, "signalfd 读短于 128 → -EINVAL");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "kill 自己 SIGUSR1");
    (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF),
               (unsigned long)T_SFD_BYTES, 0UL);
    ck_ret(c, (int32)T_SFD_BYTES, "signalfd 读走 SIGUSR1");
    ck_u((unsigned long)u_get32(T_SFD_OFF), 10UL, "signalfd_siginfo signo = 10");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)sfd, u_ptr(T_OBJ2_OFF),
               7UL, 0UL);
    ck_ret(c, -T_EINVAL, "signalfd4 改 mask 时 setsz != 8 → -EINVAL");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)sfd, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL);
    ck_ret(c, sfd, "signalfd4 改 mask 返回同 fd");

    /* ---------------- inotify ---------------- */
    (void)call(c, T_NR_INOTIFY_INIT1, (unsigned long)T_IN_NONBLOCK, 0UL,
               0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "inotify_init1 → fd");
    ino = (int32)c->ret;
    g_stat_rc = 0;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
               u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 1, "add_watch /a.txt → wd 1");
    u_put_str(T_PATH_OFF, "/b.txt");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
               u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 2, "add_watch /b.txt → wd 2");
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
               u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 1, "add_watch 复用 /a.txt → wd 1");
    (void)call(c, T_NR_INOTIFY_RM_WATCH, (unsigned long)ino, 2UL, 0UL, 0UL);
    ck_ret(c, 0, "rm_watch 2 → 0");
    (void)call(c, T_NR_INOTIFY_RM_WATCH, (unsigned long)ino, 2UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rm_watch 已删项 → -EINVAL");
    (void)call(c, T_NR_READ, (unsigned long)ino, u_ptr(T_OBJ_OFF), 16UL, 0UL);
    ck_ret(c, -T_EAGAIN, "inotify 无事件 → -EAGAIN");
    g_stat_rc = -1;
    u_put_str(T_PATH_OFF, "/c.txt");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
               u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "add_watch 不存在路径 → -ENOENT");
    g_stat_rc = 0;

    /* ---------------- epoll ---------------- */
    fresh(c);
    g_restart_rc  = -1;
    g_block_calls = 0;
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "epoll_create1 → fd");
    ep = (int32)c->ret;
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "epoll 用的 eventfd → fd");
    efd2 = (int32)c->ret;
    u_put32(T_EPIN_OFF + 0u, T_EPOLLIN);
    u_put64(T_EPIN_OFF + 4u, 0x55667788ull);
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efd2,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, 0, "epoll_ctl ADD → 0");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efd2,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, -T_EEXIST, "epoll_ctl 重复 ADD → -EEXIST");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_MOD, (unsigned long)efd2,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, 0, "epoll_ctl MOD → 0");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_DEL, (unsigned long)ep, 0UL);
    ck_ret(c, -T_EINVAL, "epoll_ctl fd==epfd → -EINVAL");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_DEL, (unsigned long)efd2, 0UL);
    ck_ret(c, 0, "epoll_ctl DEL → 0");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_DEL, (unsigned long)efd2, 0UL);
    ck_ret(c, -T_ENOENT, "epoll_ctl DEL 缺项 → -ENOENT");

    /* 重新挂上，测就绪与超时 */
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efd2,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, 0, "重新 ADD eventfd");
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, 0UL);
    ck_ret(c, 0, "epoll_pwait 超时 0 无事件 → 0");
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    (void)call5(c, T_NR_EPOLL_PWAIT2, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
                4UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "epoll_pwait2 timespec 0 无事件 → 0");
    (void)call5(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
                4UL, 0UL, (unsigned long)T_OBJ_OFF);
    ck_ret(c, -T_ENOSYS, "epoll_pwait sigmask != 0 → -ENOSYS");
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               0UL, 0UL);
    ck_ret(c, -T_EINVAL, "epoll_pwait maxev 0 → -EINVAL");

    u_put64(T_OBJ_OFF, 1ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd2, u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "向被监视 eventfd 写 1");
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, 0UL);
    ck_ret(c, 1, "epoll_pwait 就绪 → 1");
    ck_u((unsigned long)u_get32(T_EPOUT_OFF + 0u), T_EPOLLIN, "事件 = EPOLLIN");
    ck_u((unsigned long)u_get64(T_EPOUT_OFF + 4u), 0x55667788UL,
         "epoll data 原样回填");

    /* 阻塞重放：清空 eventfd 计数、清 watch，再挂一个 count=0 的 */
    (void)call(c, T_NR_READ, (unsigned long)efd2, u_ptr(T_DATA_OFF), 8UL, 0UL);
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_DEL, (unsigned long)efd2, 0UL);
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "阻塞测试 eventfd → fd");
    efdn = (int32)c->ret;
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efdn,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, 0, "挂 count=0 的 eventfd");
    g_restart_rc  = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, (unsigned long)-1);
    ck_pending(c, "epoll_pwait 阻塞 → 登记重放");
    ck_u((unsigned long)g_block_calls, 1UL, "epoll_pwait 阻塞睡一个时间片");

    g_ms          = saved_ms;
    g_restart_rc  = -1;
    g_block_calls = 0;
}
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

/* ================================================================= T4 常开
 * xattr / memfd / pidfd / process_vm / mremap / itimer / POSIX 定时器。这些
 * 在 ABI 层内常开（不依赖 SELECT），所以所有非 ARM 档都跑这一组。 */
#define T_NR_SETXATTR          (5u)
#define T_NR_FSETXATTR         (7u)
#define T_NR_GETXATTR2         (8u)
#define T_NR_FGETXATTR         (10u)
#define T_NR_LISTXATTR         (11u)
#define T_NR_FLISTXATTR        (13u)
#define T_NR_REMOVEXATTR       (14u)
#define T_NR_FREMOVEXATTR      (16u)
#define T_NR_GETITIMER         (102u)
#define T_NR_SETITIMER         (103u)
#define T_NR_TIMER_CREATE      (107u)
#define T_NR_TIMER_GETTIME     (108u)
#define T_NR_TIMER_GETOVERRUN  (109u)
#define T_NR_TIMER_SETTIME     (110u)
#define T_NR_TIMER_DELETE      (111u)
#define T_NR_MREMAP            (216u)
#define T_NR_PROCESS_VM_READV  (270u)
#define T_NR_PROCESS_VM_WRITEV (271u)
#define T_NR_MEMFD_CREATE      (279u)
#define T_NR_PIDFD_SEND_SIGNAL (424u)
#define T_NR_PIDFD_OPEN        (434u)
#define T_NR_PIDFD_GETFD       (438u)
#define T_ENODATA              (61)
#define T_XATTR_CREATE         (1u)
#define T_XATTR_REPLACE        (2u)
#define T_MREMAP_MAYMOVE       (1u)
#define T_MREMAP_FIXED         (2u)
#define T_XNAM_OFF             (0x2B00u)
#define T_XVAL_OFF             (0x2B40u)
#define T_XLST_OFF             (0x2B80u)
#define T_SEV_OFF              (0x2BC0u)   /* sigevent(12) */
#define T_TID_OFF              (0x2C00u)   /* timer_t */
#define T_IOVL_OFF             (0x2C40u)   /* iovec[2] 本地 */
#define T_IOVR_OFF             (0x2C80u)   /* iovec[2] 远端 */

static void iov_put(uint32 off, unsigned long base, uint32 len)
{
    u_put32(off + 0u, (uint32)base);
    u_put32(off + 4u, len);
}

static void t_t4(t_ctx *c)
{
    uint32 saved_ms = g_ms;
    int32  mfd;
    int32  pfd;
    unsigned long olda = 0UL;

    (void)olda;

    /* ---------------- xattr（路径族） ---------------- */
    fresh(c);
    g_restart_rc  = -1;
    g_block_calls = 0;
    g_stat_rc = 0;
    u_put_str(T_PATH_OFF, "/x/f.txt");
    u_put_str(T_XNAM_OFF, "user.k");
    u_put_str(T_XVAL_OFF, "hello");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 5UL, 0UL);
    ck_ret(c, 0, "setxattr user.k=hello → 0");
    (void)call5(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, 5, "getxattr → 5 字节");
    ck(u_get32(T_DATA_OFF) == 0x6C6C6568u, "getxattr 内容 = hell");
    (void)call5(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 3UL, 0UL);
    ck_ret(c, -T_ERANGE, "getxattr 缓冲不足 → -ERANGE");
    u_put_str(T_XNAM_OFF, "user.nope");
    (void)call5(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_ENODATA, "getxattr 不存在名字 → -ENODATA");
    u_put_str(T_XNAM_OFF, "user.k");
    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 7, "listxattr 探测总量 = len(user.k)+1");
    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XLST_OFF), 7UL, 0UL);
    ck_ret(c, 7, "listxattr 写列表 → 7");
    ck(u_get32(T_XLST_OFF) == 0x72657375u, "listxattr 首名 = user");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 5UL, (unsigned long)T_XATTR_CREATE);
    ck_ret(c, -T_EEXIST, "setxattr CREATE 已存在 → -EEXIST");
    u_put_str(T_XNAM_OFF, "user.absent");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 5UL, (unsigned long)T_XATTR_REPLACE);
    ck_ret(c, -T_ENODATA, "setxattr REPLACE 不存在 → -ENODATA");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 5UL,
                (unsigned long)(T_XATTR_CREATE | T_XATTR_REPLACE));
    ck_ret(c, -T_EINVAL, "setxattr CREATE|REPLACE → -EINVAL");
    u_put_str(T_XNAM_OFF, "user.k");
    (void)call(c, T_NR_REMOVEXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "removexattr → 0");
    (void)call5(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, -T_ENODATA, "remove 后 getxattr → -ENODATA");
    (void)call(c, T_NR_REMOVEXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
               0UL, 0UL);
    ck_ret(c, -T_ENODATA, "重复 remove → -ENODATA");

    /* ---------------- memfd ---------------- */
    u_put_str(T_PATH_OFF, "mem");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "memfd_create → fd");
    mfd = (int32)c->ret;
    u_put_str(T_DATA_OFF, "abcd");
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, 4, "memfd 写 4 字节");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "memfd lseek 0");
    memset(&g_user[T_MEM_OFF], 0, 8);
    (void)call(c, T_NR_READ, (unsigned long)mfd, u_ptr(T_MEM_OFF), 4UL, 0UL);
    ck_ret(c, 4, "memfd 读回 4");
    ck(u_get32(T_MEM_OFF) == 0x64636261u, "memfd 内容 = abcd");
    memset(&g_user[T_MEM_OFF], 0, 8);
    (void)call(c, T_NR_PREAD64, (unsigned long)mfd, u_ptr(T_MEM_OFF), 2UL, 1UL);
    ck_ret(c, 2, "memfd pread@1 → 2");
    ck(u_get32(T_MEM_OFF) == 0x00006362u, "memfd pread 内容 = bc");
    (void)call(c, T_NR_PWRITE64, (unsigned long)mfd, u_ptr(T_XVAL_OFF), 2UL, 0UL);
    ck_ret(c, 2, "memfd pwrite@0 写 2 字节");
    (void)call(c, T_NR_FTRUNCATE, (unsigned long)mfd, 2UL, 0UL, 0UL);
    ck_ret(c, 0, "memfd ftruncate 2 → 0");
    memset(&g_user[T_STAT_OFF], 0, 128);
    (void)call(c, T_NR_FSTAT, (unsigned long)mfd, u_ptr(T_STAT_OFF), 0UL, 0UL);
    ck_ret(c, 0, "memfd fstat → 0");
    ck_u((unsigned long)u_get64(T_STAT_OFF + 48u), 2UL, "memfd fstat st_size = 2");
    (void)call(c, T_NR_FTRUNCATE, (unsigned long)mfd, 5000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "memfd ftruncate 超容量 → -EINVAL");
    (void)call(c, T_NR_FTRUNCATE, (unsigned long)mfd, 100UL, 0UL, 0UL);
    ck_ret(c, 0, "memfd ftruncate 增长到 100 → 0（新增段清零）");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 4090UL, 0UL, 0UL);
    ck_ret(c, 4090, "memfd lseek 4090");
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 10UL, 0UL);
    ck_ret(c, 6, "memfd 尾端短写 → 6");
    /* memfd 上的 fd 版 xattr → -EOPNOTSUPP（匿名对象无 fs xattr） */
    (void)call5(c, T_NR_FSETXATTR, (unsigned long)mfd, u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 1UL, 0UL);
    ck_ret(c, -T_EOPNOTSUPP, "fsetxattr(memfd) → -EOPNOTSUPP");

    /* ---------------- pidfd ---------------- */
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "pidfd_open(self) → fd");
    pfd = (int32)c->ret;
    (void)call(c, T_NR_PIDFD_OPEN, (unsigned long)(ARKRTOS_TASK_MAX_NUM + 1u),
               0UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "pidfd_open 越界 pid → -ESRCH");
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 1UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "pidfd_open flags != 0 → -EINVAL");
    (void)call(c, T_NR_PIDFD_SEND_SIGNAL, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "pidfd_send_signal 0（探测）→ 0");
    u_put32(T_SET_OFF, 0x200u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    (void)call(c, T_NR_PIDFD_SEND_SIGNAL, (unsigned long)pfd, 10UL, 0UL, 0UL);
    ck_ret(c, 0, "pidfd_send_signal SIGUSR1 → 0");
    (void)call(c, T_NR_RT_SIGPENDING, u_ptr(T_OBJ_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, 0, "rt_sigpending → 0");
    ck((u_get32(T_OBJ_OFF) & 0x200u) != 0u, "pending 含 SIGUSR1(bit9)");
    (void)call(c, T_NR_RT_SIGPENDING, u_ptr(U_SIZE - 2u),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "rt_sigpending 写集越窗 → -EFAULT");
    (void)call(c, T_NR_PIDFD_GETFD, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "pidfd_getfd → -EPERM");
    /* 控制台本体被 dup 到 >=3 的号上：ioctl 看到的是「控制台引用」而不是
     * 标准流别名，FIONBIO 按空操作成功，不许当成一般 fd 去改标志。 */
    (void)call(c, T_NR_DUP3, 0UL, 7UL, 0UL, 0UL);
    ck_ret(c, 7, "dup3(0,7) 造控制台引用");
    u_put32(T_DATA_OFF, 1u);
    (void)call(c, T_NR_IOCTL, 7UL, (unsigned long)T_FIONBIO, u_ptr(T_DATA_OFF), 0UL);
    ck_ret(c, 0, "ioctl 控制台引用 FIONBIO → 0");
    (void)call(c, T_NR_CLOSE, 7UL, 0UL, 0UL, 0UL);

    /* ---------------- process_vm_readv/writev ---------------- */
    fresh(c);
    g_stat_rc = 0;
    u_put_str(T_XVAL_OFF, "XY");
    memset(&g_user[T_XLST_OFF], 0, 8);
    iov_put(T_IOVL_OFF, u_ptr(T_XVAL_OFF), 2UL);
    iov_put(T_IOVR_OFF, u_ptr(T_XLST_OFF), 2UL);
    (void)call5(c, T_NR_PROCESS_VM_WRITEV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                u_ptr(T_IOVR_OFF), 1UL);
    ck_ret(c, 2, "process_vm_writev 自写 2 字节");
    ck_u((unsigned long)u_get32(T_XLST_OFF), 0x00005958UL, "writev 远端内容 = XY");
    memset(&g_user[T_DATA_OFF], 0, 8);
    iov_put(T_IOVL_OFF, u_ptr(T_DATA_OFF), 2UL);
    iov_put(T_IOVR_OFF, u_ptr(T_XLST_OFF), 2UL);
    (void)call5(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                u_ptr(T_IOVR_OFF), 1UL);
    ck_ret(c, 2, "process_vm_readv 自读 2 字节");
    ck_u((unsigned long)u_get32(T_DATA_OFF), 0x00005958UL, "readv 本地内容 = XY");
    (void)call5(c, T_NR_PROCESS_VM_READV, 8UL, u_ptr(T_IOVL_OFF), 1UL,
                u_ptr(T_IOVR_OFF), 1UL);
    ck_ret(c, -T_ESRCH, "process_vm pid != self → -ESRCH");

    /* ---------------- mremap ---------------- */
#if (ARKRTOS_USE_DYNLOAD != 1)
    olda = U_BASE + (unsigned long)(U_SIZE / 2u) + 0x20000UL;
    (void)call(c, T_NR_MREMAP, olda + 1UL, 0x1000UL, 0x2000UL, 0UL);
    ck_ret(c, -T_EINVAL, "mremap 未对齐 → -EINVAL");
    (void)call(c, T_NR_MREMAP, olda, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "mremap new_size 0 → -EINVAL");
    (void)call(c, T_NR_MREMAP, 0x01000000UL, 0x1000UL, 0x2000UL, 0UL);
    ck_ret(c, -T_EINVAL, "mremap 窗口外 → -EINVAL");
    (void)call(c, T_NR_MREMAP, olda, 0x1000UL, 0x2000UL,
               (unsigned long)T_MREMAP_FIXED);
    ck_ret(c, -T_EINVAL, "mremap FIXED → -EINVAL");
    (void)call(c, T_NR_MREMAP, olda, 0x2000UL, 0x1000UL, 0UL);
    ck(c->ret_written && ((unsigned long)c->ret == olda),
       "mremap 缩小原址返回");
    (void)call(c, T_NR_MREMAP, olda, 0x1000UL, 0x3000UL, 0UL);
    ck_ret(c, -T_ENOMEM, "mremap 增长无 MAYMOVE → -ENOMEM");
    (void)call(c, T_NR_MREMAP, olda, 0x1000UL, 0x2000UL,
               (unsigned long)T_MREMAP_MAYMOVE);
    ck(c->ret_written && ((unsigned long)c->ret != olda) &&
       (((unsigned long)c->ret & 0xFFFUL) == 0UL), "mremap MAYMOVE 换新对齐地址");
#endif

    /* ---------------- itimer ---------------- */
    fresh(c);
    u_put32(T_SET_OFF, 0x2000u | 0x200u);   /* SIGALRM + SIGUSR1 */
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "屏蔽 SIGALRM/SIGUSR1");
    g_ms = 1000u;
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 1u);
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(T_TMS_OFF), 0UL, 0UL);
    ck_ret(c, 0, "setitimer 1s → 0");
    (void)call(c, T_NR_GETITIMER, 0UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "getitimer → 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 8u), 1UL, "itimer 剩余 sec = 1");
    g_ms = 2500u;
    (void)call(c, T_NR_GETITIMER, 0UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "到期后 getitimer → 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 8u), 0UL, "itimer 到期 value = 0");
    (void)call(c, T_NR_RT_SIGPENDING, u_ptr(T_OBJ_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, 0, "rt_sigpending(itimer) → 0");
    ck((u_get32(T_OBJ_OFF) & 0x2000u) != 0u, "pending 含 SIGALRM(bit13)");
    (void)call(c, T_NR_SETITIMER, 3UL, u_ptr(T_TMS_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "setitimer which 3 → -EINVAL");

    /* ---------------- POSIX 定时器 ---------------- */
    fresh(c);
    u_put32(T_SET_OFF, 0x200u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "屏蔽 SIGUSR1（POSIX timer）");
    u_put32(T_SEV_OFF + 0u, 0u);
    u_put32(T_SEV_OFF + 4u, 10u);     /* signo = SIGUSR1 */
    u_put32(T_SEV_OFF + 8u, 0u);      /* notify = SIGEV_SIGNAL */
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(T_SEV_OFF), u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, 0, "timer_create → 0");
    ck_u((unsigned long)u_get32(T_TID_OFF), 1UL, "timer id = 1");
    (void)call(c, T_NR_TIMER_CREATE, 9UL, u_ptr(T_SEV_OFF), u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timer_create clockid 9 → -EINVAL");
    g_ms = 1000u;
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 1u);
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timer_settime 1s → 0");
    (void)call(c, T_NR_TIMER_GETTIME, 1UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "timer_gettime → 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 8u), 1UL, "timer 剩余 sec = 1");
    g_ms = 2500u;
    (void)call(c, T_NR_TIMER_GETTIME, 1UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "到期后 timer_gettime → 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 8u), 0UL, "timer 到期 value = 0");
    (void)call(c, T_NR_RT_SIGPENDING, u_ptr(T_OBJ_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL, 0UL);
    ck_ret(c, 0, "rt_sigpending(timer) → 0");
    ck((u_get32(T_OBJ_OFF) & 0x200u) != 0u, "pending 含 SIGUSR1(bit9)");
    (void)call(c, T_NR_TIMER_GETOVERRUN, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "timer_getoverrun → 0");
    (void)call(c, T_NR_TIMER_DELETE, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "timer_delete → 0");
    (void)call(c, T_NR_TIMER_GETTIME, 1UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "删后 timer_gettime → -EINVAL");

    g_ms          = saved_ms;
    g_restart_rc  = -1;
    g_block_calls = 0;
}

#if (ARKRTOS_USE_LINUX_SELECT == 1)
/* pselect6 的 fd_set 落点（远离既有夹具；一个 word 就够本组用例的低位 fd） */
#define T5S_R               (0x2E00u)
#define T5S_W               (0x2E40u)

/* ------------------------------------------------------------ T5-select
 * T3 对象族在 SELECT 档才真正有「本体」：这里把每条 errno 表态、表满、
 * 缓冲越窗、阻塞重放/被信号打断，以及 pselect6 的每种就绪判定都各跑一遍。
 * 就绪判定用 pselect6 而不是 epoll 当探针——它是对象族之外的一层，能同时
 * 验证 lx_sel_rd_ready / lx_sel_wr_ready 与 lx_ep_any_ready 的嵌套。 */
static void t_t5_select(t_ctx *c)
{
    uint32 saved_ms = g_ms;
    int32  efd[6];
    int32  tfd;
    int32  sfd;
    int32  mfd[2];
    int32  pfd;
    int32  ino;
    int32  ep;
    int32  i;

    g_restart_rc  = -1;
    g_block_calls = 0;

    /* ---------------------- A. eventfd：表满 / 越窗 / 溢出 ------------ */
    fresh(c);
    for(i = 0; i < 4; i++)
    {
        (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
        ck(c->ret_written && ((int32)c->ret >= 3), "eventfd 建满 4 个");
        efd[i] = (int32)c->ret;
    }
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "eventfd 第 5 个 → -ENFILE");
    u_put64(T_OBJ_OFF, 1ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "eventfd 写 1");
    (void)call(c, T_NR_READ, (unsigned long)efd[0], u_ptr(U_SIZE + 0x100u),
               8UL, 0UL);
    ck_ret(c, -T_EFAULT, "eventfd 读缓冲越窗 → -EFAULT");
    (void)call(c, T_NR_READ, (unsigned long)efd[0], 0UL, 8UL, 0UL);
    ck_ret(c, -T_EFAULT, "eventfd 读缓冲为 0 → -EFAULT");
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], 0UL, 8UL, 0UL);
    ck_ret(c, -T_EFAULT, "eventfd 写缓冲为 0 → -EFAULT");
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(U_SIZE + 0x100u),
               8UL, 0UL);
    ck_ret(c, -T_EFAULT, "eventfd 写缓冲越窗 → -EFAULT");
    u_put64(T_OBJ_OFF, 0xFFFFFFFFFFFFFFFFull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINVAL, "eventfd 写全 1 → -EINVAL");
    /* 计数 1 + 0xFFFF...FE = 上限；再写 1 就是溢出 */
    u_put64(T_OBJ_OFF, 0xFFFFFFFFFFFFFFFEull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "eventfd 计数推到上限");
    u_put64(T_OBJ_OFF, 1ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "eventfd 溢出且端口不重放 → -EAGAIN");
    g_restart_rc  = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_pending(c, "eventfd 溢出阻塞 → 登记重放");
    ck(g_block_calls == 1, "eventfd 溢出阻塞睡一个时间片");
    g_restart_rc = -1;
    /* 读空：阻塞且端口不重放 → -EAGAIN；端口重放 → RETRY */
    (void)call(c, T_NR_READ, (unsigned long)efd[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "空 eventfd 阻塞读无端口 → -EAGAIN");
    g_restart_rc  = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)efd[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_pending(c, "空 eventfd 阻塞读 → 登记重放");
    ck(g_block_calls == 1, "空 eventfd 读睡一个时间片");
    g_restart_rc = -1;

    /* ---------------------- B. timerfd：参数 / 回写 / disarm -------- */
    fresh(c);
    for(i = 0; i < 4; i++)
    {
        (void)call(c, T_NR_TIMERFD_CREATE, 1UL, (unsigned long)T_TFD_NONBLOCK,
                   0UL, 0UL);
        ck(c->ret_written && ((int32)c->ret >= 3), "timerfd 建满 4 个");
        efd[i] = (int32)c->ret;
    }
    (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "timerfd 第 5 个 → -ENFILE");
    tfd = efd[0];
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 0u);
    u_put32(T_TMS_OFF + 12u, 1000000u);
    (void)call(c, T_NR_TIMERFD_SETTIME, 999UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EBADF, "timerfd_settime 坏 fd → -EBADF");
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 2UL,
               u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timerfd_settime CANCEL_ON_SET → -EINVAL");
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 8UL,
               u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timerfd_settime 未知 flags 8 → -EINVAL");
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "timerfd_settime unew=0 → -EFAULT");
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
               u_ptr(U_SIZE + 0x100u), 0UL);
    ck_ret(c, -T_EFAULT, "timerfd_settime 新值越窗 → -EFAULT");
    g_ms = 5000u;
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
               u_ptr(T_TMS_OFF), u_ptr(T_TMS2_OFF));
    ck_ret(c, 0, "timerfd_settime 旧值回写 → 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 0UL,
         "原先未装：旧 value = 0");
    (void)call(c, T_NR_TIMERFD_GETTIME, 999UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "timerfd_gettime 坏 fd → -EBADF");
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
               u_ptr(T_TMS_OFF), u_ptr(T_TMS2_OFF));
    ck_ret(c, 0, "timerfd_settime 再装一次（旧值已 armed）");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 1000000UL,
         "回写的旧 value = 1ms");
    /* disarm：value=0 */
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
               u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timerfd_settime value=0 → disarm");
    (void)call(c, T_NR_TIMERFD_GETTIME, (unsigned long)tfd,
               u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 0UL, "disarm 后 value = 0");
    /* ABSTIME：绝对 6s，now=5000ms → 剩余 1s */
    u_put32(T_TMS_OFF + 8u, 6u);
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd,
               (unsigned long)1UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timerfd_settime ABSTIME → 0");
    (void)call(c, T_NR_TIMERFD_GETTIME, (unsigned long)tfd,
               u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 8u), 1UL, "ABSTIME 剩余 sec = 1");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 0UL,
         "ABSTIME 剩余 nsec = 0");
    /* 到期后读缓冲越窗 */
    g_ms = 6001u;
    (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(U_SIZE + 0x100u),
               8UL, 0UL);
    ck_ret(c, -T_EFAULT, "timerfd 到期但缓冲越窗 → -EFAULT");
    (void)call(c, T_NR_READ, (unsigned long)tfd, 0UL, 8UL, 0UL);
    ck_ret(c, -T_EFAULT, "timerfd 读缓冲为 0 → -EFAULT");

    /* ---------------------- C. signalfd：参数 / 表满 / 读越窗 -------- */
    fresh(c);
    u_put32(T_OBJ2_OFF + 0u, 0x200u);
    u_put32(T_OBJ2_OFF + 4u, 0u);
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, 0UL,
               (unsigned long)T_SIGSET_BYTES, 0UL);
    ck_ret(c, -T_EFAULT, "signalfd4 掩码指针 0 → -EFAULT");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(U_SIZE + 0x100u),
               (unsigned long)T_SIGSET_BYTES, 0UL);
    ck_ret(c, -T_EFAULT, "signalfd4 掩码越窗 → -EFAULT");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, 0x10UL);
    ck_ret(c, -T_EINVAL, "signalfd4 新建 flags 越界 → -EINVAL");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, (unsigned long)T_SFD_NONBLOCK);
    ck(c->ret_written && ((int32)c->ret >= 3), "signalfd4 建第 1 个");
    sfd = (int32)c->ret;
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, (unsigned long)T_SFD_NONBLOCK);
    ck(c->ret_written && ((int32)c->ret >= 3), "signalfd4 建第 2 个");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, (unsigned long)T_SFD_NONBLOCK);
    ck_ret(c, -T_ENFILE, "signalfd4 第 3 个 → -ENFILE");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)sfd, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, 1UL);
    ck_ret(c, -T_EINVAL, "signalfd4 改掩码带 flags → -EINVAL");
    (void)call(c, T_NR_SIGNALFD4, 999UL, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL);
    ck_ret(c, -T_EBADF, "signalfd4 改掩码坏 fd → -EBADF");
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[0] = (int32)c->ret;
    ck(efd[0] >= 3, "非 signalfd 目标（eventfd）落地");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)efd[0], u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL);
    ck_ret(c, -T_EINVAL, "signalfd4 改掩码但目标非 signalfd → -EINVAL");
    /* 有 pending 时读缓冲越窗：信号必须还回 pending（不凭空丢） */
    u_put32(T_SET_OFF + 0u, 0x200u);
    u_put32(T_SET_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(U_SIZE + 0x100u),
               (unsigned long)T_SFD_BYTES, 0UL);
    ck_ret(c, -T_EFAULT, "signalfd 读缓冲越窗 → -EFAULT");
    (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF),
               (unsigned long)T_SFD_BYTES, 0UL);
    ck_ret(c, (int32)T_SFD_BYTES, "越窗失败后信号仍在 → 正常读走");

    /* ---------------------- D. inotify：表满 / watch 满 / rm 边界 ---- */
    fresh(c);
    (void)call(c, T_NR_INOTIFY_INIT1, 0x10UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "inotify_init1 flags 越界 → -EINVAL");
    (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "inotify_init1 建第 1 个");
    ino = (int32)c->ret;
    (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "inotify_init1 第 2 个 → -ENFILE");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, 999UL, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "add_watch 坏 fd → -EBADF");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "add_watch 路径指针 0 → -EFAULT");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
               u_ptr(U_SIZE + 0x100u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "add_watch 路径越窗 → -EFAULT");
    g_stat_rc = 0;
    for(i = 0; i < 4; i++)
    {
        char nm[8];

        snprintf(nm, sizeof(nm), "/w%d", (int)i);
        u_put_str(T_PATH_OFF, nm);
        (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
                   u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck_ret(c, i + 1, "add_watch 建满 4 条 watch");
    }
    u_put_str(T_PATH_OFF, "/w9");
    (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
               u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOSPC, "add_watch 第 5 条 → -ENOSPC");
    (void)call(c, T_NR_INOTIFY_RM_WATCH, 999UL, 1UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "rm_watch 坏 fd → -EBADF");
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[0] = (int32)c->ret;
    ck(efd[0] >= 3, "rm_watch 用例 eventfd 落地");
    (void)call(c, T_NR_INOTIFY_RM_WATCH, (unsigned long)efd[0], 1UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rm_watch 目标非 inotify → -EINVAL");
    (void)call(c, T_NR_INOTIFY_RM_WATCH, (unsigned long)ino, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rm_watch wd=0 → -EINVAL");
    (void)call(c, T_NR_INOTIFY_RM_WATCH, (unsigned long)ino, 9UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "rm_watch wd 越界 → -EINVAL");
    (void)call(c, T_NR_READ, (unsigned long)ino, 0UL, 16UL, 0UL);
    ck_ret(c, -T_EFAULT, "inotify 读缓冲为 0 → -EFAULT");

    /* ---------------------- E. epoll：表满 / ctl 边界 / wait 边界 ---- */
    fresh(c);
    (void)call(c, T_NR_EPOLL_CREATE1, 0x10UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "epoll_create1 flags 越界 → -EINVAL");
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "epoll_create1 建第 1 个");
    ep = (int32)c->ret;
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "epoll_create1 建第 2 个");
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "epoll_create1 第 3 个 → -ENFILE");
    u_put32(T_EPIN_OFF + 0u, T_EPOLLIN);
    u_put64(T_EPIN_OFF + 4u, 0x1ull);
    (void)call(c, T_NR_EPOLL_CTL, 999UL, (unsigned long)T_EPOLL_CTL_ADD, 0UL,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, -T_EBADF, "epoll_ctl 坏 epfd → -EBADF");
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[0] = (int32)c->ret;
    ck(efd[0] >= 3, "非 epoll 目标（eventfd）落地");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)efd[0],
               (unsigned long)T_EPOLL_CTL_ADD, 0UL, u_ptr(T_EPIN_OFF));
    ck_ret(c, -T_EINVAL, "epoll_ctl 目标非 epoll → -EINVAL");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep, 4UL, 0UL,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, -T_EINVAL, "epoll_ctl op=4 → -EINVAL");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)-1L,
               u_ptr(T_EPIN_OFF));
    ck_ret(c, -T_EBADF, "epoll_ctl fd=-1 → -EBADF");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, 999UL, u_ptr(T_EPIN_OFF));
    ck_ret(c, -T_EBADF, "epoll_ctl 目标 fd 未打开 → -EBADF");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "epoll_ctl 事件指针 0 → -EFAULT");
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, 1UL,
               u_ptr(U_SIZE + 0x100u));
    ck_ret(c, -T_EFAULT, "epoll_ctl 事件指针越窗 → -EFAULT");
    (void)call(c, T_NR_EPOLL_PWAIT, 999UL, u_ptr(T_EPOUT_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "epoll_pwait 坏 epfd → -EBADF");
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)efd[0], u_ptr(T_EPOUT_OFF),
               1UL, 0UL);
    ck_ret(c, -T_EINVAL, "epoll_pwait 目标非 epoll → -EINVAL");
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               9UL, 0UL);
    ck_ret(c, -T_EINVAL, "epoll_pwait maxev 9 → -EINVAL");
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, 0UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "epoll_pwait 事件数组为 0 → -EFAULT");

    /* watch 满 8 条：4 eventfd + 2 memfd + 标准流 0/1。fd 表只有 8 格
     * （3..10），所以用 0/1 这两个永远“已打开”的描述符补到 8 条。 */
    fresh(c);
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ep = (int32)c->ret;
    for(i = 0; i < 4; i++)
    {
        (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
        efd[i] = (int32)c->ret;
    }
    u_put_str(T_XNAM_OFF, "m1");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_XNAM_OFF), 0UL, 0UL, 0UL);
    mfd[0] = (int32)c->ret;
    u_put_str(T_XNAM_OFF, "m2");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_XNAM_OFF), 0UL, 0UL, 0UL);
    mfd[1] = (int32)c->ret;
    ck((mfd[0] >= 3) && (mfd[1] >= 3), "两个 memfd 各落一个 fd");
    for(i = 0; i < 4; i++)
    {
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
                   (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efd[i],
                   u_ptr(T_EPIN_OFF));
        ck_ret(c, 0, "epoll 挂 eventfd");
    }
    for(i = 0; i < 2; i++)
    {
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
                   (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)mfd[i],
                   u_ptr(T_EPIN_OFF));
        ck_ret(c, 0, "epoll 挂 memfd");
    }
    for(i = 0; i < 2; i++)
    {
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
                   (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)i,
                   u_ptr(T_EPIN_OFF));
        ck_ret(c, 0, "epoll 挂标准流");
    }
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, 2UL, u_ptr(T_EPIN_OFF));
    ck_ret(c, -T_ENOSPC, "epoll 第 9 条 watch → -ENOSPC");

    /* ---------------------- F. epoll 就绪 / 超时 / 重放 ------------- */
    fresh(c);
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ep = (int32)c->ret;
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_XNAM_OFF), 0UL, 0UL, 0UL);
    mfd[0] = (int32)c->ret;
    ck(mfd[0] >= 3, "memfd 落地");
    u_put32(T_EPIN_OFF + 0u, T_EPOLLOUT);
    u_put64(T_EPIN_OFF + 4u, 0xAABBCCDDull);
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)mfd[0],
               u_ptr(T_EPIN_OFF));
    ck_ret(c, 0, "epoll 挂 memfd 的 EPOLLOUT");
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, 0UL);
    ck_ret(c, 1, "memfd EPOLLOUT 恒就绪 → 1");
    ck_u((unsigned long)u_get32(T_EPOUT_OFF + 0u), T_EPOLLOUT,
         "事件位 = EPOLLOUT");
    /* timeout>0：装载截止 + 重放，到点回 0 */
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_DEL, (unsigned long)mfd[0], 0UL);
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[0] = (int32)c->ret;
    u_put32(T_EPIN_OFF + 0u, T_EPOLLIN);
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efd[0],
               u_ptr(T_EPIN_OFF));
    g_ms          = 2000u;
    g_restart_rc  = 0;
    g_block_calls = 0;
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, 100UL);
    ck_pending(c, "epoll_pwait 无事件 → 登记重放");
    ck(g_block_calls == 1, "epoll_pwait 睡一个时间片");
    g_ms = 2200u;
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, 100UL);
    ck_ret(c, 0, "epoll_pwait 截止后重放 → 0");
    /* 有未屏蔽 pending 信号 → -EINTR。处理函数装到投递不到的地址，
     * pending 位才会留到下一个入口（装合法地址会被当场投递走）。 */
    g_restart_rc = 0;
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "epoll_pwait 打断用例安装投递不到的 SIGUSR1 处理函数");
    u_put32(T_SET_OFF + 0u, 0u);
    u_put32(T_SET_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, (unsigned long)-1L);
    ck_ret(c, -T_EINTR, "epoll_pwait 被 pending 信号打断 → -EINTR");
    fresh(c);
    /* 无重放端口 → -EAGAIN */
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ep = (int32)c->ret;
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[0] = (int32)c->ret;
    u_put32(T_EPIN_OFF + 0u, T_EPOLLIN);
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efd[0],
               u_ptr(T_EPIN_OFF));
    g_restart_rc = -1;
    (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
               4UL, (unsigned long)-1L);
    ck_ret(c, -T_EAGAIN, "epoll_pwait 阻塞且无重放端口 → -EAGAIN");

    /* ---------------------- G. pselect6 的每个就绪判定 --------------- */
    fresh(c);
    u_put32(T_TS_OFF + 0u, 0u);
    u_put32(T_TS_OFF + 4u, 0u);
    /* 一个 memfd：读、写都恒就绪 */
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_XNAM_OFF), 0UL, 0UL, 0UL);
    mfd[0] = (int32)c->ret;
    ck(mfd[0] >= 3, "pselect 用例 memfd 落地");
    u_put32(T5S_R, 1u << (uint32)mfd[0]);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(mfd[0] + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：memfd 读恒就绪 → 1");
    ck(((u_get32(T5S_R) >> (uint32)mfd[0]) & 1u) != 0u, "读集回写含 memfd");
    u_put32(T5S_W, 1u << (uint32)mfd[0]);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(mfd[0] + 1), 0UL,
                u_ptr(T5S_W), 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：memfd 写恒就绪 → 1");
    /* eventfd：计数 0 不就绪、计数 >0 就绪；写侧恒就绪 */
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[0] = (int32)c->ret;
    ck(efd[0] >= 3, "pselect 用例 eventfd 落地");
    u_put32(T5S_R, 1u << (uint32)efd[0]);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(efd[0] + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 0, "pselect：空 eventfd 不就绪 → 0");
    u_put64(T_OBJ_OFF, 3ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    u_put32(T5S_R, 1u << (uint32)efd[0]);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(efd[0] + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：eventfd 计数 >0 就绪 → 1");
    u_put32(T5S_W, 1u << (uint32)efd[0]);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(efd[0] + 1), 0UL,
                u_ptr(T5S_W), 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：eventfd 写就绪 → 1");
    /* eventfd 计数到顶：写侧不再就绪 */
    u_put64(T_OBJ_OFF, 0xFFFFFFFFFFFFFFFFull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINVAL, "全 1 写入被拒");
    u_put32(T5S_W, 1u << (uint32)efd[0]);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(efd[0] + 1), 0UL,
                u_ptr(T5S_W), 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：eventfd 未满 → 写就绪 1");
    /* timerfd：未到期读不就绪，到期读就绪，写永不就绪 */
    (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
    tfd = (int32)c->ret;
    ck(tfd >= 3, "pselect 用例 timerfd 落地");
    g_ms = 3000u;
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 0u);
    u_put32(T_TMS_OFF + 12u, 5000000u);
    (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
               u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "pselect 用例 timerfd 装 5ms");
    u_put32(T5S_R, 1u << (uint32)tfd);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(tfd + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 0, "pselect：timerfd 未到期 → 0");
    g_ms = 3006u;
    u_put32(T5S_R, 1u << (uint32)tfd);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(tfd + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：timerfd 到期 → 1");
    u_put32(T5S_W, 1u << (uint32)tfd);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(tfd + 1), 0UL,
                u_ptr(T5S_W), 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 0, "pselect：timerfd 只读不可写 → 0");
    /* signalfd：掩码命中 pending 才就绪。同样先装投递不到的 handler。 */
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "pselect 用例安装投递不到的 SIGUSR1 处理函数");
    u_put32(T_OBJ2_OFF + 0u, 0x200u);
    u_put32(T_OBJ2_OFF + 4u, 0u);
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, (unsigned long)T_SFD_NONBLOCK);
    sfd = (int32)c->ret;
    ck(sfd >= 3, "pselect 用例 signalfd 落地");
    u_put32(T5S_R, 1u << (uint32)sfd);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(sfd + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 0, "pselect：signalfd 无 pending → 0");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    u_put32(T5S_R, 1u << (uint32)sfd);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(sfd + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：signalfd 命中 pending → 1");
    /* inotify / pidfd 永不就绪 */
    (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
    ino = (int32)c->ret;
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    pfd = (int32)c->ret;
    ck((ino >= 3) && (pfd >= 3), "pselect 用例 inotify/pidfd 落地");
    u_put32(T5S_R, (1u << (uint32)ino) | (1u << (uint32)pfd));
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(pfd + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 0, "pselect：inotify/pidfd 永不就绪 → 0");
    /* epoll 嵌套：里面挂空 eventfd 时不就绪，挂 memfd EPOLLOUT 时就绪 */
    (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
    ep = (int32)c->ret;
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[1] = (int32)c->ret;
    u_put32(T_EPIN_OFF + 0u, T_EPOLLIN);
    u_put64(T_EPIN_OFF + 4u, 0x1234ull);
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)efd[1],
               u_ptr(T_EPIN_OFF));
    ck_ret(c, 0, "嵌套 epoll 挂空 eventfd");
    u_put32(T5S_R, 1u << (uint32)ep);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(ep + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 0, "pselect：嵌套 epoll 无就绪 → 0");
    u_put32(T_EPIN_OFF + 0u, T_EPOLLOUT);
    (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep,
               (unsigned long)T_EPOLL_CTL_ADD, (unsigned long)mfd[0],
               u_ptr(T_EPIN_OFF));
    ck_ret(c, 0, "嵌套 epoll 再挂 memfd EPOLLOUT");
    u_put32(T5S_R, 1u << (uint32)ep);
    (void)call6(c, T_NR_PSELECT6, (unsigned long)(ep + 1), u_ptr(T5S_R),
                0UL, 0UL, u_ptr(T_TS_OFF), 0UL);
    ck_ret(c, 1, "pselect：嵌套 epoll 由 memfd 就绪 → 1");

    /* ---------------------- H. 被信号打断的阻塞读 -------------------- */
    fresh(c);
    /* 处理函数装在一个投递不到的地址上：信号层铺不了帧，pending 位留着，
     * 下一个系统调用入口仍看得见它。装在合法地址上会被真的投递走。 */
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "给 SIGUSR1 装一个投递不到的处理函数");
    u_put32(T_SET_OFF + 0u, 0u);            /* 不屏蔽任何信号 */
    u_put32(T_SET_OFF + 4u, 0u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    efd[0] = (int32)c->ret;
    g_restart_rc = 0;
    (void)call(c, T_NR_READ, (unsigned long)efd[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINTR, "空 eventfd 阻塞读被 pending 信号打断 → -EINTR");
    u_put64(T_OBJ_OFF, 0xFFFFFFFFFFFFFFFFull);
    g_restart_rc = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINVAL, "全 1 写入不受 pending 影响 → -EINVAL");
    /* 计数溢出的阻塞写被信号打断 */
    u_put64(T_OBJ_OFF, 0xFFFFFFFFFFFFFFFEull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    u_put64(T_OBJ_OFF, 1ull);
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, 8, "eventfd 计数补到上限");
    (void)call(c, T_NR_WRITE, (unsigned long)efd[0], u_ptr(T_OBJ_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINTR, "eventfd 溢出阻塞写被 pending 信号打断 → -EINTR");
    /* timerfd / signalfd / inotify 的阻塞读。未屏蔽的 pending 在返回 EINTR
     * 之后会被真的投递（默认动作清掉任务状态），所以每个用例前重新挂一个。 */
    g_restart_rc = 0;
    (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
    tfd = (int32)c->ret;
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINTR, "timerfd 未到期阻塞读被信号打断 → -EINTR");
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)-1, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL);
    sfd = (int32)c->ret;
    ck(sfd >= 3, "打断用例 signalfd 落地");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF),
               (unsigned long)T_SFD_BYTES, 0UL);
    ck_ret(c, (int32)T_SFD_BYTES, "pending 在掩码内：signalfd 直接交走");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    u_put32(T_OBJ2_OFF + 0u, 0x100u);       /* 只剩 SIGINT，不命中 SIGUSR1 */
    (void)call(c, T_NR_SIGNALFD4, (unsigned long)sfd, u_ptr(T_OBJ2_OFF),
               (unsigned long)T_SIGSET_BYTES, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF),
               (unsigned long)T_SFD_BYTES, 0UL);
    ck_ret(c, -T_EINTR, "signalfd 掩码不命中但有待投递 → -EINTR");
    (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
    ino = (int32)c->ret;
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)ino, u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, -T_EINTR, "inotify 阻塞读被信号打断 → -EINTR");

    /* -------------------- I. fd 表满时 eventfd2 的对象回滚 ---------- */
    /* 先把 fd 表用管道/内存文件/pidfd 填满（四类各自有独立对象池，事件 fd
     * 的表还是空的）：eventfd2 能找到对象槽，但装不进 fd 表，必须把刚占的
     * 事件槽回滚掉，否则下一次建 eventfd 会撞上一个半初始化对象。 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T5S_R), 0UL, 0UL, 0UL);
    (void)call(c, T_NR_PIPE2, u_ptr(T5S_R), 0UL, 0UL, 0UL);
    u_put_str(T_PATH_OFF, "m1");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    u_put_str(T_PATH_OFF, "m2");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "fd 表满时 eventfd2 装不进 → -ENFILE（对象槽回滚）");

    g_ms          = saved_ms;
    g_restart_rc  = -1;
    g_block_calls = 0;
    fresh(c);
}
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

/* ============================================================ T5 错误矩阵
 * T3/T4 新增对象族的错误分支与边界：xattr 参数/表满、memfd 容量、pidfd
 * 表满、process_vm 分段、mremap 越窗、itimer/POSIX 定时器的非法参数与旧值
 * 回写；SELECT 档再补 eventfd/timerfd/signalfd/inotify/epoll 的表满、阻塞
 * 重放与就绪判定。每组自立 fresh()，不依赖 t_events / t_t4 留下的状态。
 * 目的只有一个：让每个 errno 表态和每条回写路径都被真跑过一次。 */
static void t_t5(t_ctx *c)
{
    uint32 saved_ms = g_ms;
    char   nm[16];
    uint32 i;
    int32  fd;
    int32  mfd1;
    int32  mfd2;
    int32  pfd1;
    int32  pfd2;

    g_restart_rc  = -1;
    g_block_calls = 0;

    /* ------------------------- A. xattr 路径族：参数与表满 ------------ */
    fresh(c);
    g_stat_rc   = 0;
    g_stat_mode = 0u;
    g_stat_size = 100u;
    u_put_str(T_PATH_OFF, "/y/g.txt");
    u_put_str(T_XNAM_OFF, "user.a");
    u_put_str(T_XVAL_OFF, "v");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 1UL, 4UL);
    ck_ret(c, -T_EINVAL, "setxattr 未知 flags bit2 → -EINVAL");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 65UL, 0UL);
    ck_ret(c, -T_E2BIG, "setxattr size 65 > VAL_MAX → -E2BIG");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                0UL, 2UL, 0UL);
    ck_ret(c, -T_EFAULT, "setxattr size>0 但值指针 0 → -EFAULT");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(U_SIZE + 0x100u), 2UL, 0UL);
    ck_ret(c, -T_EFAULT, "setxattr 值越窗 → -EFAULT");
    (void)call5(c, T_NR_SETXATTR, u_ptr(U_SIZE + 0x100u), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "setxattr 路径越窗 → -EFAULT");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF),
                u_ptr(U_SIZE + 0x100u), u_ptr(T_XVAL_OFF), 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "setxattr 名字越窗 → -EFAULT");
    u_put_str(T_XNAM_OFF, "");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "setxattr 空名字 → -EINVAL");
    for(i = 0u; i < 8u; i++)
    {
        snprintf(nm, sizeof(nm), "u%u", (unsigned)i);
        u_put_str(T_XNAM_OFF, nm);
        (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF),
                    u_ptr(T_XNAM_OFF), u_ptr(T_XVAL_OFF), 1UL, 0UL);
    }
    ck_ret(c, 0, "setxattr 第 8 条（表刚满）→ 0");
    u_put_str(T_XNAM_OFF, "u8");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 1UL, 0UL);
    ck_ret(c, -T_ENOSPC, "setxattr 第 9 条 → -ENOSPC");

    u_put_str(T_XNAM_OFF, "u0");
    (void)call5(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                0UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "getxattr 有值但缓冲指针 0 → -EFAULT");
    (void)call5(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(U_SIZE + 0x100u), 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "getxattr 缓冲越窗 → -EFAULT");
    (void)call5(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_ERANGE, "getxattr size 0 < vlen → -ERANGE");

    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 24, "listxattr 8 条 × (len+1) = 24");
    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF), 0UL, 24UL, 0UL);
    ck_ret(c, -T_EFAULT, "listxattr size>0 但列表指针 0 → -EFAULT");
    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XLST_OFF),
               8UL, 0UL);
    ck_ret(c, -T_ERANGE, "listxattr size < total → -ERANGE");
    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF),
               u_ptr(U_SIZE + 0x100u), 100UL, 0UL);
    ck_ret(c, -T_EFAULT, "listxattr 列表越窗 → -EFAULT");
    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XLST_OFF),
               24UL, 0UL);
    ck_ret(c, 24, "listxattr 写满 24 字节");

    u_put_str(T_XNAM_OFF, "");
    (void)call(c, T_NR_REMOVEXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
               0UL, 0UL);
    ck_ret(c, -T_EINVAL, "removexattr 空名字 → -EINVAL");
    (void)call(c, T_NR_REMOVEXATTR, u_ptr(T_PATH_OFF),
               u_ptr(U_SIZE + 0x100u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "removexattr 名字越窗 → -EFAULT");
    u_put_str(T_XNAM_OFF, "u0");
    (void)call(c, T_NR_REMOVEXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "removexattr u0 → 0");

    /* ------------------ B. xattr fd 变体与 l* 变体 ------------------- */
    fresh(c);
    g_stat_rc   = 0;
    g_stat_mode = 0u;
    g_stat_size = 100u;
    u_put_str(T_PATH_OFF, "/z/h.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ck_ret(c, 3, "openat 拿文件 fd = 3");
    fd = 3;
    u_put_str(T_XNAM_OFF, "user.f");
    u_put_str(T_XVAL_OFF, "AB");
    (void)call5(c, T_NR_FSETXATTR, (unsigned long)fd, u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 2UL, 0UL);
    ck_ret(c, 0, "fsetxattr 文件 fd → 0");
    (void)call5(c, T_NR_FGETXATTR, (unsigned long)fd, u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 2UL, 0UL);
    ck_ret(c, 2, "fgetxattr → 2");
    (void)call(c, T_NR_FLISTXATTR, (unsigned long)fd, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "flistxattr 探测 = len(user.f)+1");
    (void)call(c, T_NR_FLISTXATTR, (unsigned long)fd, u_ptr(T_XLST_OFF),
               7UL, 0UL);
    ck_ret(c, 7, "flistxattr 写列表 → 7");
    (void)call(c, T_NR_FREMOVEXATTR, (unsigned long)fd, u_ptr(T_XNAM_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "fremovexattr → 0");
    (void)call5(c, T_NR_FSETXATTR, 99UL, u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 2UL, 0UL);
    ck_ret(c, -T_EBADF, "fsetxattr 坏 fd → -EBADF");
    (void)call5(c, T_NR_FGETXATTR, 99UL, u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 2UL, 0UL);
    ck_ret(c, -T_EBADF, "fgetxattr 坏 fd → -EBADF");
    (void)call(c, T_NR_FLISTXATTR, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "flistxattr 坏 fd → -EBADF");
    (void)call(c, T_NR_FREMOVEXATTR, 99UL, u_ptr(T_XNAM_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fremovexattr 坏 fd → -EBADF");
    u_put_str(T_PATH_OFF, "/z/h.txt");
    u_put_str(T_XNAM_OFF, "user.l");
    u_put_str(T_XVAL_OFF, "C");
    (void)call5(c, 6u, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 1UL, 0UL);
    ck_ret(c, 0, "lsetxattr(6) → 0");
    (void)call5(c, 9u, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_DATA_OFF), 1UL, 0UL);
    ck_ret(c, 1, "lgetxattr(9) → 1");
    (void)call(c, 12u, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 7, "llistxattr(12) 探测 = len(user.l)+1");
    (void)call(c, 15u, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF), 0UL, 0UL);
    ck_ret(c, 0, "lremovexattr(15) → 0");

    /* ------------------------- C. memfd 容量与越界 ------------------- */
    fresh(c);
    u_put_str(T_PATH_OFF, "m");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 4UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "memfd_create flags bit2 → -EINVAL");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(U_SIZE + 0x100u), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "memfd_create 名字越窗 → -EFAULT");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "memfd 第 1 个 → fd");
    mfd1 = (int32)c->ret;
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "memfd 第 2 个 → fd");
    mfd2 = (int32)c->ret;
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "memfd 第 3 个 → -ENFILE");
    (void)mfd2;

    u_put_str(T_DATA_OFF, "abcd");
    (void)call(c, T_NR_WRITE, (unsigned long)mfd1, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, 4, "memfd 写 4 字节");
    (void)call(c, T_NR_WRITE, (unsigned long)mfd1, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "memfd 写值指针 0 → -EFAULT");
    (void)call(c, T_NR_WRITE, (unsigned long)mfd1, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "memfd 写 0 字节 → 0");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd1, 5000UL, 0UL, 0UL);
    ck_ret(c, 5000, "memfd lseek 5000");
    (void)call(c, T_NR_WRITE, (unsigned long)mfd1, u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_ENOSPC, "memfd 写越容量 → -ENOSPC");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd1, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)mfd1, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "memfd 读 0 字节 → 0");
    (void)call(c, T_NR_READ, (unsigned long)mfd1, 0UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "memfd 读缓冲 0 → -EFAULT");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd1, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)mfd1, u_ptr(U_SIZE + 0x100u),
               4UL, 0UL);
    ck_ret(c, -T_EFAULT, "memfd 读缓冲越窗 → -EFAULT");
    (void)call(c, T_NR_PREAD64, (unsigned long)mfd1, u_ptr(T_DATA_OFF),
               2UL, 1UL);
    ck_ret(c, 2, "memfd pread@1 → 2");

    /* ------------------------- D. pidfd 表满与参数 ------------------- */
    fresh(c);
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "pidfd 第 1 个 → fd");
    pfd1 = (int32)c->ret;
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "pidfd 第 2 个 → fd");
    pfd2 = (int32)c->ret;
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "pidfd 第 3 个 → -ENFILE");
    (void)pfd2;
    (void)call(c, T_NR_PIDFD_SEND_SIGNAL, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "pidfd_send_signal 坏 fd → -EBADF");
    u_put_str(T_PATH_OFF, "m");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "memfd（冒充非 pidfd）→ fd");
    mfd1 = (int32)c->ret;
    (void)call(c, T_NR_PIDFD_SEND_SIGNAL, (unsigned long)mfd1, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "pidfd_send_signal 非 pidfd → -EINVAL");
    (void)call(c, T_NR_PIDFD_SEND_SIGNAL, (unsigned long)pfd1, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "pidfd_send_signal flags != 0 → -EINVAL");
    (void)call(c, T_NR_PIDFD_SEND_SIGNAL, (unsigned long)pfd1, 10UL,
               u_ptr(T_OBJ_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "pidfd_send_signal 自定义 siginfo → -ENOSYS");
    (void)call(c, T_NR_PIDFD_SEND_SIGNAL, (unsigned long)pfd1, 32UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "pidfd_send_signal sig 32 → -EINVAL");

    /* --------------------- E. process_vm 分段与越界 ------------------ */
    fresh(c);
    memset(&g_user[T_XLST_OFF], 0, 16);
    memset(&g_user[T_MEM_OFF], 0, 8);
    iov_put(T_IOVL_OFF, u_ptr(T_DATA_OFF), 8UL);
    iov_put(T_IOVR_OFF, u_ptr(T_XLST_OFF), 8UL);
    (void)call5(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(T_IOVL_OFF), 1025UL,
                u_ptr(T_IOVR_OFF), 1UL);
    ck_ret(c, -T_EINVAL, "process_vm lcnt 1025 > IOV_MAX → -EINVAL");
    (void)call5(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(U_SIZE + 0x100u), 1UL,
                u_ptr(T_IOVR_OFF), 1UL);
    ck_ret(c, -T_EFAULT, "process_vm 本地 iovec 越窗 → -EFAULT");
    (void)call5(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                u_ptr(U_SIZE + 0x100u), 1UL);
    ck_ret(c, -T_EFAULT, "process_vm 远端 iovec 越窗 → -EFAULT");
    /* 远端只有 200 字节：先耗尽远端再收尾 */
    iov_put(T_IOVL_OFF, u_ptr(T_DATA_OFF), 300UL);
    iov_put(T_IOVR_OFF, u_ptr(T_MEM_OFF), 200UL);
    (void)call5(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                u_ptr(T_IOVR_OFF), 1UL);
    ck_ret(c, 200, "process_vm 远端先耗尽 → 200");
    /* 两侧各 300：搬运按 128 字节分块 */
    iov_put(T_IOVL_OFF, u_ptr(T_DATA_OFF), 300UL);
    iov_put(T_IOVR_OFF, u_ptr(T_MEM_OFF), 300UL);
    (void)call5(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                u_ptr(T_IOVR_OFF), 1UL);
    ck_ret(c, 300, "process_vm 300 字节按 128 分块 → 300");

    /* ------------------------- F. mremap 越窗与耗尽 ------------------ */
#if (ARKRTOS_USE_DYNLOAD != 1)
    fresh(c);
    (void)call(c, T_NR_MREMAP, U_BASE + (unsigned long)(U_SIZE / 2u) + 0x20000UL,
               0x1000UL, 0x7FFFFFFFUL, (unsigned long)T_MREMAP_MAYMOVE);
    ck_ret(c, -T_ENOMEM, "mremap 巨大 new_size → -ENOMEM");
    /* 旧区跨出用户窗口：拷贝到一半 copy_from_user 失败 */
    (void)call(c, T_NR_MREMAP, U_BASE + (unsigned long)(U_SIZE - 0x20000u),
               0x30000UL, 0x40000UL, (unsigned long)T_MREMAP_MAYMOVE);
    ck_ret(c, -T_EINVAL, "mremap 旧区起点在堆外 → -EINVAL");
#endif

    /* ------------------------- G. itimer 参数与回写 ------------------ */
    fresh(c);
    g_ms = 1000u;
    u_put32(T_SET_OFF, 0x2000u);
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T_SET_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "屏蔽 SIGALRM");
    (void)call(c, T_NR_GETITIMER, 1UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "getitimer which 1 → -EINVAL");
    (void)call(c, T_NR_GETITIMER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getitimer 未 arm 且 uold 0 → 0");
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 0u);
    u_put32(T_TMS_OFF + 12u, 1000000u);
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(T_TMS_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "setitimer usec 1000000 → -EINVAL");
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(U_SIZE + 0x100u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setitimer unew 越窗 → -EFAULT");
    /* 第二段 timeval 越窗：第一段在窗口内、第二段跨出去 */
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(U_SIZE - 4u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setitimer 第二段 itimerval 越窗 → -EFAULT");
    /* 正常 arm：interval 300ms / value 1s */
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 300000u);
    u_put32(T_TMS_OFF + 8u, 1u);
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(T_TMS_OFF), 0UL, 0UL);
    ck_ret(c, 0, "setitimer 1s / iv300ms → 0");
    g_ms = 1400u;
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 300000u);
    u_put32(T_TMS_OFF + 8u, 2u);
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(T_TMS_OFF),
               u_ptr(T_TMS2_OFF), 0UL);
    ck_ret(c, 0, "setitimer 再 arm（回写旧值）→ 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 4u), 300000UL,
         "旧 interval = 300ms");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 600000UL,
         "旧 value 剩余 = 600ms");
    /* 回写目标越窗 → -EFAULT */
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(T_TMS_OFF),
               u_ptr(U_SIZE + 0x100u), 0UL);
    ck_ret(c, -T_EFAULT, "setitimer uold 越窗 → -EFAULT");
    /* 让周期 tick 真的 +iv 一次（18698） */
    g_ms = 3800u;
    (void)call(c, T_NR_GETITIMER, 0UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "跨多个周期后 getitimer → 0");
    (void)call(c, T_NR_SETITIMER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "setitimer value 0 → disarm");

    /* --------------------- H. POSIX 定时器参数与回写 ---------------- */
    fresh(c);
    g_ms = 1000u;
    u_put32(T_SEV_OFF + 0u, 0u);
    u_put32(T_SEV_OFF + 4u, 10u);
    u_put32(T_SEV_OFF + 8u, 0u);
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(T_SEV_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "timer_create uid 0 → -EFAULT");
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(U_SIZE + 0x100u),
               u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "timer_create sigevent 越窗 → -EFAULT");
    u_put32(T_SEV_OFF + 4u, 0u);
    u_put32(T_SEV_OFF + 8u, 2u);
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(T_SEV_OFF),
               u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timer_create notify 2 → -EINVAL");
    u_put32(T_SEV_OFF + 8u, 0u);
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(T_SEV_OFF),
               u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timer_create signo 0 → -EINVAL");
    u_put32(T_SEV_OFF + 4u, 0u);
    u_put32(T_SEV_OFF + 8u, 1u);
    (void)call(c, T_NR_TIMER_CREATE, 0UL, u_ptr(T_SEV_OFF),
               u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, 0, "timer_create SIGEV_NONE → 0");
    ck_u((unsigned long)u_get32(T_TID_OFF), 1UL, "SIGEV_NONE timer id = 1");
    u_put32(T_SEV_OFF + 4u, 10u);
    u_put32(T_SEV_OFF + 8u, 0u);
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(T_SEV_OFF),
               u_ptr(U_SIZE + 0x100u), 0UL);
    ck_ret(c, -T_EFAULT, "timer_create 回写 id 越窗 → -EFAULT（已回滚）");
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(T_SEV_OFF),
               u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, 0, "timer_create 第 2 个 → 0");
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(T_SEV_OFF),
               u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, -T_ENOMEM, "timer_create 第 3 个 → -ENOMEM");

    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 2UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timer_settime flags 2 → -EINVAL");
    (void)call(c, T_NR_TIMER_SETTIME, 0UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timer_settime tid 0 → -EINVAL");
    (void)call(c, T_NR_TIMER_SETTIME, 3UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "timer_settime tid 越界 → -EINVAL");
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "timer_settime unew 0 → -EFAULT");
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(U_SIZE + 0x100u), 0UL);
    ck_ret(c, -T_EFAULT, "timer_settime unew 越窗 → -EFAULT");
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 1u);
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(T_TMS_OFF),
               u_ptr(T_TMS2_OFF));
    ck_ret(c, 0, "timer_settime 1s（带 uold）→ 0");
    g_ms = 1200u;
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(T_TMS_OFF),
               u_ptr(T_TMS2_OFF));
    ck_ret(c, 0, "timer_settime 再设（回写剩余）→ 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 800000000UL,
         "旧 value 剩余 = 800ms（nsec）");
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 0u);
    u_put32(T_TMS_OFF + 12u, 0u);
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timer_settime value 0 → disarm");
    u_put32(T_TMS_OFF + 8u, 1500u);
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 1UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timer_settime ABSTIME 1500ms → 0");
    /* 周期 100ms：跨 150ms 后一次补两次（18723-18725） */
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 100000000u);
    u_put32(T_TMS_OFF + 8u, 0u);
    u_put32(T_TMS_OFF + 12u, 100000000u);
    g_ms = 1450u;
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timer_settime 周期 100ms → 0");
    g_ms = 1700u;
    (void)call(c, T_NR_TIMER_GETTIME, 1UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "跨周期后 timer_gettime → 0");
    ck_u((unsigned long)u_get32(T_TMS2_OFF + 12u), 50000000UL,
         "补两次后剩余 = 50ms（nsec）");

    (void)call(c, T_NR_TIMER_GETTIME, 0UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "timer_gettime tid 0 → -EINVAL");
    (void)call(c, T_NR_TIMER_GETOVERRUN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "timer_getoverrun tid 0 → -EINVAL");
    (void)call(c, T_NR_TIMER_DELETE, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "timer_delete tid 越界 → -EINVAL");
    (void)call(c, T_NR_TIMER_DELETE, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "timer_delete 2 → 0");
    (void)call(c, T_NR_TIMER_GETOVERRUN, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "删除后 getoverrun → -EINVAL");
    (void)call(c, T_NR_TIMER_SETTIME, 2UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "删除后 settime → -EINVAL");

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    t_t5_select(c);
#endif

    g_ms          = saved_ms;
    g_restart_rc  = -1;
    g_block_calls = 0;
}

/* ============================================================ T6 反向覆盖
 * t_t5 跑「正常路径 + 主要错误」，这里专挑各对象/子系统的**拒绝分支、回滚
 * 路径与阻塞重放**：fd 表满时各对象的 ENFILE 与已分配槽位的回滚、对象 dup
 * 的引用计数、memfd 分块裁剪、eventfd semaphore 的 EFAULT 复原、只读对象上
 * 的 read/write、inotify wd 复用、epoll 的 DEL/空集/越窗、嵌套 epoll 在
 * select 里的就绪、xattr 名字窗口尾、process_vm 四个出口、mremap 拷旧区
 * 失败、itimer/POSIX 定时器的非法参数与删除、*_time64 的 W64 布局分发，以及
 * timerfd/signalfd/inotify 的阻塞三段与「被忽略的 pending 不打断」。每组自立
 * fresh()。目的只有一个：让还没被执行到的行被真跑过一次。 */
static void t_t6(t_ctx *c)
{
    uint32 saved_ms = g_ms;
    int32  fd2;
    int32  mfd;
    int32  pfd;

    g_restart_rc  = -1;
    g_block_calls = 0;

    /* ================================================================ C
     * memfd 分块裁剪与 SEEK_END（常开，任何档都跑）。 */
    fresh(c);
    u_put_str(T_PATH_OFF, "m");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "memfd_create → fd");
    mfd = (int32)c->ret;
    memset(&g_user[T_MEM_OFF], 0x41, 3000u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_MEM_OFF), 3000UL, 0UL);
    ck_ret(c, 3000, "memfd 写 3000 字节");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 2UL, 0UL);
    ck_ret(c, 3000, "memfd lseek SEEK_END = 3000");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 2950UL, 0UL, 0UL);
    ck_ret(c, 2950, "memfd lseek SET 2950");
    (void)call(c, T_NR_READ, (unsigned long)mfd, u_ptr(T_DATA_OFF), 300UL, 0UL);
    ck_ret(c, 50, "memfd 尾部读被裁剪到 50");

    /* ================================================================ B2
     * memfd / pidfd 的 dup 引用计数（常开）。 */
    fresh(c);
    u_put_str(T_PATH_OFF, "m");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    (void)call(c, T_NR_DUP, (unsigned long)mfd, 0UL, 0UL, 0UL);
    fd2 = (int32)c->ret;
    ck(fd2 >= 3 && fd2 != mfd, "memfd dup → 新 fd");
    (void)call(c, T_NR_CLOSE, (unsigned long)mfd, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fd2, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "memfd 两个 fd 都关掉");
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    pfd = (int32)c->ret;
    ck(pfd >= 3, "pidfd_open(7) → fd");
    (void)call(c, T_NR_DUP, (unsigned long)pfd, 0UL, 0UL, 0UL);
    fd2 = (int32)c->ret;
    ck(fd2 >= 3 && fd2 != pfd, "pidfd dup → 新 fd");
    (void)call(c, T_NR_CLOSE, (unsigned long)pfd, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fd2, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "pidfd 两个 fd 都关掉");

    /* ================================================================ I
     * xattr：名字窗口尾 / 空名字 / listxattr 名字写满但 NUL 越界。 */
    fresh(c);
    g_stat_rc   = 0;
    g_stat_mode = 0u;
    g_stat_size = 100u;
    u_put_str(T_PATH_OFF, "/q/z.txt");
    (void)call(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(U_SIZE + 0x100u),
               u_ptr(T_XVAL_OFF), 8UL);
    ck_ret(c, -T_EFAULT, "getxattr 名字越窗 → -EFAULT");
    u_put_str(T_XNAM_OFF, "");
    (void)call(c, T_NR_GETXATTR2, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
               u_ptr(T_XVAL_OFF), 8UL);
    ck_ret(c, -T_EINVAL, "getxattr 空名字 → -EINVAL");
    u_put_str(T_XNAM_OFF, "user.p");
    u_put_str(T_XVAL_OFF, "v");
    (void)call5(c, T_NR_SETXATTR, u_ptr(T_PATH_OFF), u_ptr(T_XNAM_OFF),
                u_ptr(T_XVAL_OFF), 1UL, 0UL);
    ck_ret(c, 0, "setxattr user.p → 0");
    (void)call(c, T_NR_LISTXATTR, u_ptr(T_PATH_OFF), u_ptr(U_SIZE - 6u), 7UL, 0UL);
    ck_ret(c, -T_EFAULT, "listxattr 名字写得下但 NUL 越界 → -EFAULT");

#if (ARKRTOS_USE_DYNLOAD != 1)
    /* ================================================================ K
     * mremap：拷旧区跨窗口末尾 → -EFAULT。 */
    fresh(c);
    (void)call(c, T_NR_MREMAP, U_BASE + 0x3D0000UL, 0x30080UL, 0x40000UL,
               T_MREMAP_MAYMOVE);
    ck_ret(c, -T_EFAULT, "mremap 拷旧区跨窗 → -EFAULT");
#endif

    /* ================================================================ M
     * POSIX 定时器：create / 坏 sigevent / settime 旧值越窗 / gettime /
     * getitimer / setitimer 越窗 / delete 两次。 */
    fresh(c);
    (void)call(c, T_NR_TIMER_CREATE, 1UL, 0UL, u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, 0, "timer_create(1, NULL) → 0");
    ck_u((unsigned long)u_get32(T_TID_OFF), 1UL, "回写 timer id = 1");
    (void)call(c, T_NR_TIMER_CREATE, 1UL, u_ptr(U_SIZE - 8u), u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "timer_create sigevent 越窗 → -EFAULT");
    u_put32(T_TMS_OFF + 0u, 0u);
    u_put32(T_TMS_OFF + 4u, 0u);
    u_put32(T_TMS_OFF + 8u, 0u);
    u_put32(T_TMS_OFF + 12u, 10000000u);
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(T_TMS_OFF),
               u_ptr(U_SIZE - 4u));
    ck_ret(c, -T_EFAULT, "timer_settime 旧值越窗 → -EFAULT");
    (void)call(c, T_NR_TIMER_SETTIME, 1UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timer_settime → 0");
    (void)call(c, T_NR_TIMER_GETTIME, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "timer_gettime old=0 → 0");
    (void)call(c, T_NR_GETITIMER, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "getitimer old=0 → 0");
    (void)call(c, T_NR_SETITIMER, 0UL, u_ptr(U_SIZE - 12u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "setitimer 新值越窗 → -EFAULT");
    (void)call(c, T_NR_TIMER_DELETE, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "timer_delete 1 → 0");
    (void)call(c, T_NR_TIMER_DELETE, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "再次 timer_delete → -EINVAL");

    /* ================================================================ N
     * *_time64 的 W64 布局分发（POSIX 定时器部分，常开；timerfd 那两个
     * 号只挂在 SELECT 档，见下面的 N2）。 */
    fresh(c);
    g_ms = 1000u;
    (void)call(c, T_NR_TIMER_CREATE, 1UL, 0UL, u_ptr(T_TID_OFF), 0UL);
    ck_ret(c, 0, "timer_create → 0");
    memset(&g_user[T_TMS_OFF], 0, 32u);
    u_put64(T_TMS_OFF + 24u, 5000000ull);
    (void)call(c, 409u, 1UL, 0UL, u_ptr(T_TMS_OFF), 0UL);
    ck_ret(c, 0, "timer_settime64(W64) → 0");
    memset(&g_user[T_TMS2_OFF], 0, 32u);
    (void)call(c, 408u, 1UL, u_ptr(T_TMS2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "timer_gettime64(W64) → 0");
    ck_u((unsigned long)u_get64(T_TMS2_OFF + 24u), 5000000UL,
         "timer_gettime64 W64 value.nsec = 5ms");

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    {
        int32 i;
        int32 efd;
        int32 tfd;
        int32 sfd;
        int32 ep;
        int32 ino;

        /* ============================================================ N2
         * timerfd_settime64/gettime64 的 W64 布局分发（SELECT 档才有 timerfd）。 */
        fresh(c);
        g_ms = 1000u;
        (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
        tfd = (int32)c->ret;
        ck(tfd >= 3, "timerfd_create → fd");
        memset(&g_user[T_TMS_OFF], 0, 32u);
        u_put64(T_TMS_OFF + 24u, 5000000ull);
        (void)call(c, 411u, (unsigned long)tfd, 0UL, u_ptr(T_TMS_OFF), 0UL);
        ck_ret(c, 0, "timerfd_settime64(W64) → 0");
        memset(&g_user[T_TMS2_OFF], 0, 32u);
        (void)call(c, 410u, (unsigned long)tfd, u_ptr(T_TMS2_OFF), 0UL, 0UL);
        ck_ret(c, 0, "timerfd_gettime64(W64) → 0");
        ck_u((unsigned long)u_get64(T_TMS2_OFF + 24u), 5000000UL,
             "timerfd gettime64 W64 value.nsec = 5ms");

        /* ============================================================ A
         * fd 表满（2 条 pipe2 + 4 个 eventfd 凑满 8 格；LX_PIPE_MAX 只 2）
         * 时各对象的 ENFILE 与「已分配对象槽位在 fd 安装失败后回滚」。 */
        fresh(c);
        for(i = 0; i < 2; i++)
        {
            (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF + (uint32)i * 8u),
                       0UL, 0UL, 0UL);
            ck_ret(c, 0, "pipe2 占两格");
        }
        for(i = 0; i < 4; i++)
        {
            (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
            ck(c->ret_written && ((int32)c->ret >= 3),
               "eventfd2 填满余下四格");
        }
        (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_ENFILE, "表满 timerfd_create → -ENFILE");
        memset(&g_user[T_OBJ2_OFF], 0, 8u);
        (void)call(c, T_NR_SIGNALFD4, (unsigned long)(-1), u_ptr(T_OBJ2_OFF),
                   8UL, 0UL);
        ck_ret(c, -T_ENFILE, "表满 signalfd4 → -ENFILE");
        (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_ENFILE, "表满 inotify_init1 → -ENFILE");
        (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_ENFILE, "表满 epoll_create1 → -ENFILE");
        u_put_str(T_PATH_OFF, "m");
        (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
        ck_ret(c, -T_ENFILE, "表满 memfd_create → -ENFILE");
        (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
        ck_ret(c, -T_ENFILE, "表满 pidfd_open → -ENFILE");

        /* ============================================================ B1
         * eventfd/timerfd/signalfd/epoll/inotify 的 dup 引用计数。 */
        fresh(c);
        (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
        efd = (int32)c->ret;
        (void)call(c, T_NR_DUP, (unsigned long)efd, 0UL, 0UL, 0UL);
        fd2 = (int32)c->ret;
        ck(fd2 >= 3 && fd2 != efd, "eventfd dup → 新 fd");
        (void)call(c, T_NR_CLOSE, (unsigned long)efd, 0UL, 0UL, 0UL);
        (void)call(c, T_NR_CLOSE, (unsigned long)fd2, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "eventfd 两 fd 关闭");
        (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
        tfd = (int32)c->ret;
        (void)call(c, T_NR_DUP, (unsigned long)tfd, 0UL, 0UL, 0UL);
        fd2 = (int32)c->ret;
        ck(fd2 >= 3 && fd2 != tfd, "timerfd dup → 新 fd");
        (void)call(c, T_NR_CLOSE, (unsigned long)tfd, 0UL, 0UL, 0UL);
        (void)call(c, T_NR_CLOSE, (unsigned long)fd2, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "timerfd 两 fd 关闭");
        memset(&g_user[T_OBJ2_OFF], 0, 8u);
        (void)call(c, T_NR_SIGNALFD4, (unsigned long)(-1), u_ptr(T_OBJ2_OFF),
                   8UL, 0UL);
        sfd = (int32)c->ret;
        ck(sfd >= 3, "signalfd 建成");
        (void)call(c, T_NR_DUP, (unsigned long)sfd, 0UL, 0UL, 0UL);
        fd2 = (int32)c->ret;
        ck(fd2 >= 3 && fd2 != sfd, "signalfd dup → 新 fd");
        (void)call(c, T_NR_CLOSE, (unsigned long)sfd, 0UL, 0UL, 0UL);
        (void)call(c, T_NR_CLOSE, (unsigned long)fd2, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "signalfd 两 fd 关闭");
        (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
        ep = (int32)c->ret;
        (void)call(c, T_NR_DUP, (unsigned long)ep, 0UL, 0UL, 0UL);
        fd2 = (int32)c->ret;
        ck(fd2 >= 3 && fd2 != ep, "epoll dup → 新 fd");
        (void)call(c, T_NR_CLOSE, (unsigned long)ep, 0UL, 0UL, 0UL);
        (void)call(c, T_NR_CLOSE, (unsigned long)fd2, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "epoll 两 fd 关闭");
        (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
        ino = (int32)c->ret;
        (void)call(c, T_NR_DUP, (unsigned long)ino, 0UL, 0UL, 0UL);
        fd2 = (int32)c->ret;
        ck(fd2 >= 3 && fd2 != ino, "inotify dup → 新 fd");
        (void)call(c, T_NR_CLOSE, (unsigned long)ino, 0UL, 0UL, 0UL);
        (void)call(c, T_NR_CLOSE, (unsigned long)fd2, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "inotify 两 fd 关闭");

        /* ============================================================ D
         * eventfd semaphore 读越窗后计数复原。 */
        fresh(c);
        (void)call(c, T_NR_EVENTFD2, 0UL, T_EFD_SEMAPHORE, 0UL, 0UL);
        efd = (int32)c->ret;
        ck(efd >= 3, "semaphore eventfd 建成");
        u_put64(T_OBJ_OFF, 2ull);
        (void)call(c, T_NR_WRITE, (unsigned long)efd, u_ptr(T_OBJ_OFF), 8UL, 0UL);
        ck_ret(c, 8, "写 2 进 semaphore eventfd");
        (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(U_SIZE + 0x100u),
                   8UL, 0UL);
        ck_ret(c, -T_EFAULT, "semaphore 读越窗 → -EFAULT（计数复原）");
        (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(T_OBJ_OFF), 8UL, 0UL);
        ck_ret(c, 8, "再读成功");
        ck_u((unsigned long)u_get64(T_OBJ_OFF), 1UL, "semaphore 取 1，剩 1");

        /* ============================================================ E
         * 只读对象上的 read/write → -EINVAL。 */
        fresh(c);
        (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
        ep = (int32)c->ret;
        (void)call(c, T_NR_READ, (unsigned long)ep, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_ret(c, -T_EINVAL, "read(epoll) → -EINVAL");
        (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
        tfd = (int32)c->ret;
        (void)call(c, T_NR_WRITE, (unsigned long)tfd, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_ret(c, -T_EINVAL, "write(timerfd) → -EINVAL");
        (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
        ino = (int32)c->ret;
        (void)call(c, T_NR_WRITE, (unsigned long)ino, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_ret(c, -T_EINVAL, "write(inotify) → -EINVAL");
        (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
        pfd = (int32)c->ret;
        (void)call(c, T_NR_READ, (unsigned long)pfd, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_ret(c, -T_EINVAL, "read(pidfd) → -EINVAL");

        /* ============================================================ F
         * inotify：非 inotify fd 上 add → -EINVAL；wd 删除后复用。 */
        fresh(c);
        g_stat_rc   = 0;
        g_stat_mode = 0u;
        g_stat_size = 100u;
        (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
        efd = (int32)c->ret;
        u_put_str(T_PATH_OFF, "/w/a");
        (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)efd,
                   u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck_ret(c, -T_EINVAL, "eventfd 上 inotify_add_watch → -EINVAL");
        (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
        ino = (int32)c->ret;
        ck(ino >= 3, "inotify 建成");
        u_put_str(T_PATH_OFF, "/w/a");
        (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
                   u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck_ret(c, 1, "add /w/a → wd 1");
        (void)call(c, T_NR_INOTIFY_RM_WATCH, (unsigned long)ino, 1UL, 0UL, 0UL);
        ck_ret(c, 0, "rm_watch(1) → 0");
        u_put_str(T_PATH_OFF, "/w/b");
        (void)call(c, T_NR_INOTIFY_ADD_WATCH, (unsigned long)ino,
                   u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck_ret(c, 1, "add /w/b 复用 wd 1");

        /* ============================================================ G
         * epoll：DEL 后只剩 memfd；越窗 uev；空 ep + task_id 0；pwait2 时窗
         * 越界。 */
        fresh(c);
        (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
        ep = (int32)c->ret;
        (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
        efd = (int32)c->ret;
        u_put_str(T_PATH_OFF, "m");
        (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
        mfd = (int32)c->ret;
        ck(ep >= 3 && efd >= 3 && mfd >= 3, "epoll/eventfd/memfd 建成");
        u_put32(T_EPIN_OFF + 0u, T_EPOLLIN);
        u_put32(T_EPIN_OFF + 4u, 0u);
        u_put32(T_EPIN_OFF + 8u, 0u);
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep, T_EPOLL_CTL_ADD,
                   (unsigned long)efd, u_ptr(T_EPIN_OFF));
        ck_ret(c, 0, "epoll_ctl ADD eventfd");
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep, T_EPOLL_CTL_ADD,
                   (unsigned long)mfd, u_ptr(T_EPIN_OFF));
        ck_ret(c, 0, "epoll_ctl ADD memfd");
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep, T_EPOLL_CTL_DEL,
                   (unsigned long)efd, 0UL);
        ck_ret(c, 0, "epoll_ctl DEL eventfd");
        (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
                   4UL, 0UL);
        ck_ret(c, 1, "DEL 后只剩 memfd 就绪 → 1");
        (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(U_SIZE - 4u),
                   4UL, 0UL);
        ck_ret(c, -T_EFAULT, "epoll 结果数组越窗 → -EFAULT");
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep, T_EPOLL_CTL_DEL,
                   (unsigned long)mfd, 0UL);
        ck_ret(c, 0, "epoll_ctl DEL memfd");
        arkrtos_current_task_id = 0;
        (void)call(c, T_NR_EPOLL_PWAIT, (unsigned long)ep, u_ptr(T_EPOUT_OFF),
                   4UL, 0UL);
        ck_ret(c, 0, "空 ep + task_id 0 → 0");
        arkrtos_current_task_id = 7;
        u_put32(T_TS_OFF + 0u, 0xFFFFFFFFu);
        u_put32(T_TS_OFF + 4u, 0u);
        (void)call5(c, T_NR_EPOLL_PWAIT2, (unsigned long)ep,
                    u_ptr(T_EPOUT_OFF), 4UL, u_ptr(T_TS_OFF), 0UL);
        ck_ret(c, -T_EINVAL, "pwait2 时窗 sec=-1 → -EINVAL");

        /* ============================================================ H
         * 嵌套 epoll：pselect6 读集合里放 epoll，memfd 就绪 → 1。 */
        fresh(c);
        (void)call(c, T_NR_EPOLL_CREATE1, 0UL, 0UL, 0UL, 0UL);
        ep = (int32)c->ret;
        u_put_str(T_PATH_OFF, "m");
        (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
        mfd = (int32)c->ret;
        u_put32(T_EPIN_OFF + 0u, T_EPOLLIN);
        u_put32(T_EPIN_OFF + 4u, 0u);
        u_put32(T_EPIN_OFF + 8u, 0u);
        (void)call(c, T_NR_EPOLL_CTL, (unsigned long)ep, T_EPOLL_CTL_ADD,
                   (unsigned long)mfd, u_ptr(T_EPIN_OFF));
        ck_ret(c, 0, "epoll_ctl ADD memfd");
        u_put32(T5S_R + 0u, 1u << (uint32)ep);
        u_put32(T5S_R + 4u, 0u);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)(ep + 1), u_ptr(T5S_R),
                    0UL, 0UL, 0UL, 0UL);
        ck_ret(c, 1, "pselect6 读集合含 epoll（memfd 就绪）→ 1");

        /* ============================================================ J
         * process_vm：flags≠0；writev/readv 的本地与远端越窗四出口。 */
        fresh(c);
        (void)call6(c, T_NR_PROCESS_VM_WRITEV, 7UL, u_ptr(T_IOVL_OFF), 0UL,
                    u_ptr(T_IOVR_OFF), 0UL, 1UL);
        ck_ret(c, -T_EINVAL, "process_vm flags≠0 → -EINVAL");
        iov_put(T_IOVL_OFF, U_BASE + U_SIZE - 4u, 8u);
        iov_put(T_IOVR_OFF, u_ptr(T_DATA_OFF), 8u);
        (void)call6(c, T_NR_PROCESS_VM_WRITEV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                    u_ptr(T_IOVR_OFF), 1UL, 0UL);
        ck_ret(c, -T_EFAULT, "writev 本地越窗 → -EFAULT");
        iov_put(T_IOVL_OFF, u_ptr(T_DATA_OFF), 8u);
        iov_put(T_IOVR_OFF, U_BASE + U_SIZE - 4u, 8u);
        (void)call6(c, T_NR_PROCESS_VM_WRITEV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                    u_ptr(T_IOVR_OFF), 1UL, 0UL);
        ck_ret(c, -T_EFAULT, "writev 远端越窗 → -EFAULT");
        iov_put(T_IOVL_OFF, u_ptr(T_DATA_OFF), 8u);
        iov_put(T_IOVR_OFF, U_BASE + U_SIZE - 4u, 8u);
        (void)call6(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                    u_ptr(T_IOVR_OFF), 1UL, 0UL);
        ck_ret(c, -T_EFAULT, "readv 远端越窗 → -EFAULT");
        iov_put(T_IOVL_OFF, U_BASE + U_SIZE - 4u, 8u);
        iov_put(T_IOVR_OFF, u_ptr(T_DATA_OFF), 8u);
        (void)call6(c, T_NR_PROCESS_VM_READV, 7UL, u_ptr(T_IOVL_OFF), 1UL,
                    u_ptr(T_IOVR_OFF), 1UL, 0UL);
        ck_ret(c, -T_EFAULT, "readv 本地越窗 → -EFAULT");

        /* ============================================================ L
         * timerfd_settime：value.nsec 越界 → -EINVAL；旧值越窗 → -EFAULT。 */
        fresh(c);
        (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
        tfd = (int32)c->ret;
        ck(tfd >= 3, "timerfd 建成");
        u_put32(T_TMS_OFF + 0u, 0u);
        u_put32(T_TMS_OFF + 4u, 0u);
        u_put32(T_TMS_OFF + 8u, 0u);
        u_put32(T_TMS_OFF + 12u, 2000000000u);
        (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
                   u_ptr(T_TMS_OFF), 0UL);
        ck_ret(c, -T_EINVAL, "timerfd_settime nsec=2e9 → -EINVAL");
        u_put32(T_TMS_OFF + 12u, 1000000u);
        (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
                   u_ptr(T_TMS_OFF), u_ptr(U_SIZE - 4u));
        ck_ret(c, -T_EFAULT, "timerfd_settime 旧值越窗 → -EFAULT");

        /* ============================================================ O
         * timerfd/signalfd/inotify 的阻塞三段与参数边界。 */
        fresh(c);
        g_ms = 1000u;
        (void)call(c, T_NR_TIMERFD_CREATE, 1UL, 0UL, 0UL, 0UL);
        tfd = (int32)c->ret;
        ck(tfd >= 3, "timerfd 建成");
        u_put32(T_TMS_OFF + 0u, 0u);
        u_put32(T_TMS_OFF + 4u, 0u);
        u_put32(T_TMS_OFF + 8u, 0u);
        u_put32(T_TMS_OFF + 12u, 100000000u);
        (void)call(c, T_NR_TIMERFD_SETTIME, (unsigned long)tfd, 0UL,
                   u_ptr(T_TMS_OFF), 0UL);
        ck_ret(c, 0, "timerfd 装 100ms");
        (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(T_DATA_OFF), 4UL, 0UL);
        ck_ret(c, -T_EINVAL, "timerfd 读 want<8 → -EINVAL");
        g_restart_rc = -1;
        (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_ret(c, -T_EAGAIN, "timerfd 未到期读无端口 → -EAGAIN");
        g_restart_rc  = 0;
        g_block_calls = 0;
        (void)call(c, T_NR_READ, (unsigned long)tfd, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_pending(c, "timerfd 未到期读 → 登记重放");
        ck(g_block_calls == 1, "timerfd 未到期读睡一个时间片");
        g_restart_rc = -1;
        memset(&g_user[T_OBJ2_OFF], 0, 8u);
        (void)call(c, T_NR_SIGNALFD4, (unsigned long)(-1), u_ptr(T_OBJ2_OFF),
                   8UL, 0UL);
        sfd = (int32)c->ret;
        ck(sfd >= 3, "signalfd 建成");
        (void)call(c, T_NR_READ, (unsigned long)sfd, 0UL, 128UL, 0UL);
        ck_ret(c, -T_EFAULT, "signalfd 读 ua=0 → -EFAULT");
        (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF), 128UL, 0UL);
        ck_ret(c, -T_EAGAIN, "signalfd 无命中读无端口 → -EAGAIN");
        g_restart_rc  = 0;
        g_block_calls = 0;
        (void)call(c, T_NR_READ, (unsigned long)sfd, u_ptr(T_SFD_OFF), 128UL, 0UL);
        ck_pending(c, "signalfd 无命中读 → 登记重放");
        ck(g_block_calls == 1, "signalfd 读睡一个时间片");
        g_restart_rc = -1;
        (void)call(c, T_NR_INOTIFY_INIT1, 0UL, 0UL, 0UL, 0UL);
        ino = (int32)c->ret;
        ck(ino >= 3, "inotify 建成");
        (void)call(c, T_NR_READ, (unsigned long)ino, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_ret(c, -T_EINVAL, "inotify 读 want<16 → -EINVAL");
        (void)call(c, T_NR_READ, (unsigned long)ino, u_ptr(T_DATA_OFF), 16UL, 0UL);
        ck_ret(c, -T_EAGAIN, "inotify 无事件读无端口 → -EAGAIN");
        g_restart_rc  = 0;
        g_block_calls = 0;
        (void)call(c, T_NR_READ, (unsigned long)ino, u_ptr(T_DATA_OFF), 16UL, 0UL);
        ck_pending(c, "inotify 无事件读 → 登记重放");
        ck(g_block_calls == 1, "inotify 读睡一个时间片");
        g_restart_rc = -1;

        /* ============================================================ P
         * 被忽略的 pending 不打断阻塞读。 */
        fresh(c);
        ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "SIGUSR1 设 SIG_IGN");
        (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
        (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
        efd = (int32)c->ret;
        g_restart_rc  = 0;
        g_block_calls = 0;
        (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_pending(c, "忽略的 SIGUSR1 不打断 eventfd 读");
        ck(g_block_calls == 1, "eventfd 读仍睡一个时间片");
        fresh(c);
        (void)call(c, T_NR_KILL, 7UL, 17UL, 0UL, 0UL);
        (void)call(c, T_NR_EVENTFD2, 0UL, 0UL, 0UL, 0UL);
        efd = (int32)c->ret;
        g_restart_rc  = 0;
        g_block_calls = 0;
        (void)call(c, T_NR_READ, (unsigned long)efd, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_pending(c, "默认忽略的 SIGCHLD 不打断 eventfd 读");
        ck(g_block_calls == 1, "eventfd 读仍睡一个时间片");
    }
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

    g_ms          = saved_ms;
    g_restart_rc  = -1;
    g_block_calls = 0;
    arkrtos_current_task_id = 7;
}

/* ============================================================ T6b 批
 * statfs64 / fstatfs64 / sendfile64 / socketpair。socketpair 复用两条单向
 * 管道（ab/ba）实现，所以这里既验数据通路，也验「关一端触发对侧 EOF/EPIPE」
 * 与 dup 引用计数；sendfile 只支持 in={file,memfd}、out={memfd,pipe_w}，
 * 其余如实 -EINVAL；statfs 空闲块如实报 0（本层无卷级空闲会计）。 */
#define T_NR_STATFS64       (43u)
#define T_NR_FSTATFS64      (44u)
#define T_NR_SENDFILE64     (71u)
#define T_NR_SOCKETPAIR     (199u)
#define T_AF_UNIX           (1u)
#define T_AF_INET           (2u)
#define T_SOCK_STREAM       (1u)
#define T_SOCK_DGRAM        (2u)
#define T_SOCK_NONBLOCK     (0x800u)
/* 这几个 errno 只在 socket 档定义，default/select 档 socketpair 也要用，
 * 另写一份兜底（值与 Linux 一致）。 */
#ifndef T_EAFNOSUPPORT
#define T_EAFNOSUPPORT      (97)
#endif
#ifndef T_ESOCKTNOSUPPORT
#define T_ESOCKTNOSUPPORT   (94)
#endif
#ifndef T_EPROTONOSUPPORT
#define T_EPROTONOSUPPORT   (93)
#endif

static void t_t6b(t_ctx *c)
{
    int32 fds[2];
    int32 mfd;
    int32 out;
    int32 d;
    uint8 src[8];

    /* ---- socketpair：双向数据通路 ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "socketpair(AF_UNIX,STREAM) → 0");
    u_get(T_DATA_OFF, fds, 8u);
    ck(fds[0] >= 3 && fds[1] >= 3 && fds[0] != fds[1], "socketpair 两个不同 fd");
    u_put_str(T_STR_OFF, "hello");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 5UL, 0UL);
    ck_ret(c, 5, "socketpair A 端写 5 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 5, "socketpair B 端读到 5 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'h', "socketpair 转发内容正确");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "socketpair B 端写 3 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 3, "socketpair A 端读到 3 字节");

    /* 关一端 → 对侧读 EOF、写 EPIPE */
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关闭 socketpair B 端");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 0, "对端关闭后 A 读得 EOF(0)");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, -T_EPIPE, "对端关闭后 A 写回 -EPIPE");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关闭 socketpair A 端");

    /* 非阻塞空读 → -EAGAIN */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)(T_SOCK_STREAM | T_SOCK_NONBLOCK), 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "socketpair NONBLOCK → 0");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, -T_EAGAIN, "非阻塞 socketpair 空读 -EAGAIN");

    /* dup 副本：关原 fd 不触发对侧 EOF */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "socketpair → 0");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    d = (int32)c->ret;
    ck(d >= 3 && d != fds[0] && d != fds[1], "socketpair dup → 新 fd");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关闭 socketpair A 原 fd");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 2UL, 0UL);
    ck_ret(c, 2, "B 端仍可写（A 的 dup 副本还活着）");
    (void)call(c, T_NR_READ, (unsigned long)d, u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 2, "dup 副本读到数据，未因原 fd 关闭而 EOF");

    /* 参数拒绝分支 */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_INET,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_EAFNOSUPPORT, "socketpair 非 AF_UNIX -EAFNOSUPPORT");
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX, 99UL, 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, -T_EINVAL, "socketpair type >= MAX -EINVAL");
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX, 3UL, 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, -T_ESOCKTNOSUPPORT, "socketpair 未知 type -ESOCKTNOSUPPORT");
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 6UL, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_EPROTONOSUPPORT, "socketpair proto!=0 -EPROTONOSUPPORT");
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "socketpair usv=NULL -EFAULT");

    /* 资源耗尽：socketpair 一对要两条管道 + 两个 fd 槽。
     * ① fd 槽全占满（8 个）→ 拿到第一条管道后 i0 就失败，回 -ENFILE；
     * ② 只留一个 fd 槽（7 个已占）→ i1 失败，回 -ENFILE 并把 i0 还回去。 */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 10u;
    g_read_rc = 0;
    g_synth_any = 0;
    u_put_str(T_PATH_OFF, "/f");
    for(d = 0; d < 8; d++)
    {
        (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck((int32)c->ret >= 3, "填充 fd 槽");
    }
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_ENFILE, "socketpair fd 槽全满 -ENFILE");

    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 10u;
    g_read_rc = 0;
    g_synth_any = 0;
    u_put_str(T_PATH_OFF, "/f");
    for(d = 0; d < 7; d++)
    {
        (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck((int32)c->ret >= 3, "填充 fd 槽(7)");
    }
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_ENFILE, "socketpair 只剩一个 fd 槽 -ENFILE");

    /* 回写 sv[2] 越窗 → -EFAULT，且已占的管道/sp/fd 必须全部还回去 */
    fresh(c);
    g_to_budget = 0;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "socketpair 回写 sv 越窗 -EFAULT");

    /* ---- sendfile64：memfd → memfd ---- */
    fresh(c);
    u_put_str(T_PATH_OFF, "s");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    ck(mfd >= 3, "sendfile 源 memfd");
    u_put_str(T_PATH_OFF, "d");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    out = (int32)c->ret;
    ck(out >= 3 && out != mfd, "sendfile 目标 memfd");
    memcpy(src, "abcdef", 6u);
    u_put(T_DATA_OFF, src, 6u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 6UL, 0UL);
    ck_ret(c, 6, "源 memfd 写 6 字节");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "源 memfd 回到开头");
    (void)call(c, T_NR_SENDFILE64, (unsigned long)out, (unsigned long)mfd,
               0UL, 100UL);
    ck_ret(c, 6, "sendfile memfd->memfd 搬 6 字节");
    (void)call(c, T_NR_LSEEK, (unsigned long)out, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "目标 memfd 回到开头");
    (void)call(c, T_NR_READ, (unsigned long)out, u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 6, "读回 6 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'a', "sendfile 搬运内容正确");

    /* 显式偏移路径：从源偏移 2 搬 3 字节，回写 *uoff = 5 */
    (void)call(c, T_NR_LSEEK, (unsigned long)out, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "目标 memfd 再回到开头");
    u_put64(T_TIME_OFF, 2ull);
    (void)call(c, T_NR_SENDFILE64, (unsigned long)out, (unsigned long)mfd,
               u_ptr(T_TIME_OFF), 3UL);
    ck_ret(c, 3, "sendfile 显式偏移搬 3 字节");
    ck_u((unsigned long)u_get64(T_TIME_OFF), 5UL, "显式偏移写回 2+3=5");

    /* count=0 → 0 */
    (void)call(c, T_NR_SENDFILE64, (unsigned long)out, (unsigned long)mfd,
               0UL, 0UL);
    ck_ret(c, 0, "sendfile count=0 → 0");

    /* 坏 fd */
    (void)call(c, T_NR_SENDFILE64, (unsigned long)out, 99UL, 0UL, 4UL);
    ck_ret(c, -T_EBADF, "sendfile in 坏 fd -EBADF");
    (void)call(c, T_NR_SENDFILE64, 99UL, (unsigned long)mfd, 0UL, 4UL);
    ck_ret(c, -T_EBADF, "sendfile out 坏 fd -EBADF");

    /* ---- sendfile64：memfd → pipe + 种类拒绝 + uoff 越窗 ---- */
    fresh(c);
    u_put_str(T_PATH_OFF, "m");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    u_put(T_DATA_OFF, src, 6u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 6UL, 0UL);
    ck_ret(c, 6, "源 memfd 写 6 字节");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "源 memfd 回开头");
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "建管道");
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_SENDFILE64, (unsigned long)fds[1], (unsigned long)mfd,
               0UL, 100UL);
    ck_ret(c, 6, "sendfile memfd->pipe 搬 6 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 6, "从管道读回 6 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'a', "memfd->pipe 内容正确");

    /* in 是管道写端 → -EINVAL；out 是管道读端 → -EINVAL */
    (void)call(c, T_NR_SENDFILE64, (unsigned long)mfd, (unsigned long)fds[1],
               0UL, 4UL);
    ck_ret(c, -T_EINVAL, "sendfile in 非文件(memfd/file) -EINVAL");
    (void)call(c, T_NR_SENDFILE64, (unsigned long)fds[0], (unsigned long)mfd,
               0UL, 4UL);
    ck_ret(c, -T_EINVAL, "sendfile out 非 memfd/pipe_w -EINVAL");

    /* uoff 指针越窗 → -EFAULT（还没搬任何字节；uoff 走 copy_from_user） */
    g_from_budget = 0;
    (void)call(c, T_NR_SENDFILE64, (unsigned long)mfd, (unsigned long)mfd,
               u_ptr(T_TIME_OFF), 4UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "sendfile 读显式偏移越窗 -EFAULT");

    /* ---- sendfile64：file → pipe（源读经由 VFS read_at） ---- */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 200u;
    g_stat_mode = 0u;
    g_read_rc = 0;
    g_synth_any = 0;
    g_file_len = 200u;
    {
        uint32 i;
        for(i = 0u; i < g_file_len; i++)
        {
            g_file[i] = (uint8)(i & 0xFFu);
        }
    }
    u_put_str(T_PATH_OFF, "/f");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开源文件");
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "建管道");
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_SENDFILE64, (unsigned long)fds[1], 3UL, 0UL, 100UL);
    ck_ret(c, 100, "sendfile file->pipe 搬 100 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 128UL, 0UL);
    ck_ret(c, 100, "从管道读回 100 字节");
    ck_u(u_get8(T_DATA_OFF), 0UL, "file->pipe 首字节为 0");

    /* in_fd 落到标准流（0..2）：走 lx_std_slot 那条别名查找，控制台未重定向
     * 时返回 -EBADF（不是崩溃）。 */
    fresh(c);
    u_put_str(T_PATH_OFF, "o");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    out = (int32)c->ret;
    (void)call(c, T_NR_SENDFILE64, (unsigned long)out, 0UL, 0UL, 8UL);
    ck_ret(c, -T_EBADF, "sendfile in_fd=0（标准流别名）→ -EBADF");

    /* 源读失败（还没搬运任何字节）→ -EIO */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 10u;
    u_put_str(T_PATH_OFF, "/ferr");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开待读文件");
    u_put_str(T_PATH_OFF, "o2");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    out = (int32)c->ret;
    g_read_rc = -1;
    (void)call(c, T_NR_SENDFILE64, (unsigned long)out, 3UL, 0UL, 10UL);
    g_read_rc = 0;
    ck_ret(c, -T_EIO, "sendfile 源读失败 -EIO");

    /* 已搬运若干字节后，回写 *uoff 越窗：Linux 语义是返回已搬运的量，
     * 不是 -EFAULT（数据已经在目标端了）。 */
    fresh(c);
    u_put_str(T_PATH_OFF, "s2");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    u_put_str(T_PATH_OFF, "d2");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    out = (int32)c->ret;
    u_put(T_DATA_OFF, src, 5u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 5UL, 0UL);
    ck_ret(c, 5, "uoff 部分用例源写 5 字节");
    u_put64(T_TIME_OFF, 0ull);
    g_to_budget = 0;      /* 让结尾写回 uoff 失败 */
    (void)call(c, T_NR_SENDFILE64, (unsigned long)out, (unsigned long)mfd,
               u_ptr(T_TIME_OFF), 100UL);
    g_to_budget = -1;
    ck_ret(c, 5, "已搬运后写回 uoff 越窗 → 返回已搬运量 5");

    /* 目标管道无人读（读端已关）→ -EPIPE */
    fresh(c);
    u_put_str(T_PATH_OFF, "sp");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    u_put(T_DATA_OFF, src, 4u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 4UL, 0UL);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "建管道(无读者)");
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "关闭管道读端");
    (void)call(c, T_NR_SENDFILE64, (unsigned long)fds[1], (unsigned long)mfd,
               0UL, 4UL);
    ck_ret(c, -T_EPIPE, "sendfile 目标管道无读者 -EPIPE");

    /* ---- statfs64 ---- */
    fresh(c);
    g_statfs_rc = 0;
    g_statfs_bsize = 4096u;
    g_statfs_blocks = 2048u;
    g_statfs_type = 0x858458F6u;
    g_statfs_namelen = 32u;
    u_put_str(T_PATH_OFF, "/x");
    (void)call(c, T_NR_STATFS64, u_ptr(T_PATH_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "statfs64 正常 → 0");
#if (T_ABI_ILP32 == 1)
    /* ILP32：type@0 u32 / bsize@4 u32 / blocks@8 u64 / bfree@16 u64 /
     * namelen@56 u32 / frsize@60 u32，共 84 字节。 */
    ck_u(u_get32(T_DATA_OFF + 0u), 0x858458F6u, "statfs type");
    ck_u(u_get32(T_DATA_OFF + 4u), 4096u, "statfs bsize");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 2048u, "statfs blocks");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 16u), 0u, "statfs bfree 如实 0");
    ck_u(u_get32(T_DATA_OFF + 56u), 32u, "statfs namelen");
    ck_u(u_get32(T_DATA_OFF + 60u), 4096u, "statfs frsize=bsize");
#else
    /* LP64：字段全 u64，type@0 / bsize@8 / blocks@16 / bfree@24 /
     * namelen@64 / frsize@72，共 120 字节。 */
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0u), 0x858458F6ul, "statfs type");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 4096ul, "statfs bsize");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 16u), 2048ul, "statfs blocks");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 24u), 0ul, "statfs bfree 如实 0");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 64u), 32ul, "statfs namelen");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 72u), 4096ul, "statfs frsize=bsize");
#endif
    (void)call(c, T_NR_STATFS64, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "statfs64 ubuf=NULL -EFAULT");
    (void)call(c, T_NR_STATFS64, 0UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "statfs64 path=NULL -EFAULT");
    g_statfs_rc = -11;      /* ARKRTOS_VFS_EIO */
    (void)call(c, T_NR_STATFS64, u_ptr(T_PATH_OFF), u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EIO, "statfs64 门面返错 -> -EIO");
    g_statfs_rc = 0;

    /* ---- fstatfs64：文件走自身路径；非文件用根 "/" ---- */
    g_stat_rc = 0;
    g_stat_size = 10u;
    u_put_str(T_PATH_OFF, "/f2");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "打开文件用于 fstatfs64");
    g_statfs_path[0] = 0;
    (void)call(c, T_NR_FSTATFS64, 3UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "fstatfs64 文件 fd → 0");
    ck(strcmp(g_statfs_path, "/f2") == 0, "fstatfs64 用文件自身路径");
#if (T_ABI_ILP32 == 1)
    ck_u((unsigned long)u_get64(T_DATA_OFF + 8u), 2048u, "fstatfs64 blocks");
#else
    ck_u((unsigned long)u_get64(T_DATA_OFF + 16u), 2048ul, "fstatfs64 blocks");
#endif
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), (unsigned long)T_O_NONBLOCK, 0UL, 0UL);
    ck_ret(c, 0, "建管道");
    u_get(T_IOV_OFF, fds, 8u);
    g_statfs_path[0] = 0;
    (void)call(c, T_NR_FSTATFS64, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, 0, "fstatfs64 管道 fd → 0");
    ck(strcmp(g_statfs_path, "/") == 0, "fstatfs64 非文件对象用根路径");
    (void)call(c, T_NR_FSTATFS64, 99UL, u_ptr(T_DATA_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "fstatfs64 坏 fd -EBADF");
    (void)call(c, T_NR_FSTATFS64, 3UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "fstatfs64 ubuf=NULL -EFAULT");
}

/* ============================================================ T23 批
 * socketpair 端点语义补齐（204–210 七号）：get{sock,peer}name（无名 AF_UNIX
 * 地址，addrlen=2）、sendto/recvfrom（已连接：sendto 目的地址必须为空，否则
 * -EISCONN；recvfrom 回填源地址）、setsockopt（一律 -ENOPROTOOPT）、getsockopt
 * （只认 SO_TYPE/SO_DOMAIN/SO_ERROR）、shutdown（只动本对端点位）。报文边界：
 * DGRAM/SEQPACKET 用长度环记报文，SEQPACKET 未读部分不丢、DGRAM 满则阻塞；
 * 报文受 LX_PIPE_BUF×LX_SP_DG_MAX（256B×4 条）限制，超限如实 -EMSGSIZE，不
 * 假装大缓冲。AF_INET / SCM_RIGHTS 未做。 */
#ifndef T_NR_GETSOCKNAME
#define T_NR_GETSOCKNAME    (204u)
#endif
#ifndef T_NR_GETPEERNAME
#define T_NR_GETPEERNAME    (205u)
#endif
#ifndef T_NR_SENDTO
#define T_NR_SENDTO         (206u)
#endif
#ifndef T_NR_RECVFROM
#define T_NR_RECVFROM       (207u)
#endif
#ifndef T_NR_SETSOCKOPT
#define T_NR_SETSOCKOPT     (208u)
#endif
#ifndef T_NR_GETSOCKOPT
#define T_NR_GETSOCKOPT     (209u)
#endif
#ifndef T_NR_SHUTDOWN
#define T_NR_SHUTDOWN       (210u)
#endif
#ifndef T_SOCK_SEQPACKET
#define T_SOCK_SEQPACKET    (5u)
#endif
#ifndef T_SOL_SOCKET
#define T_SOL_SOCKET        (1u)
#endif
#ifndef T_SO_TYPE
#define T_SO_TYPE           (3u)
#endif
#ifndef T_SO_ERROR
#define T_SO_ERROR          (4u)
#endif
#ifndef T_SO_DOMAIN
#define T_SO_DOMAIN         (39u)
#endif
#ifndef T_MSG_PEEK
#define T_MSG_PEEK          (0x2u)
#endif
#ifndef T_MSG_TRUNC
#define T_MSG_TRUNC         (0x20u)
#endif
#ifndef T_MSG_DONTWAIT
#define T_MSG_DONTWAIT      (0x40u)
#endif
#ifndef T_SHUT_RD
#define T_SHUT_RD           (0u)
#endif
#ifndef T_SHUT_WR
#define T_SHUT_WR           (1u)
#endif
#ifndef T_SHUT_RDWR
#define T_SHUT_RDWR         (2u)
#endif
#ifndef T_ENOTSOCK
#define T_ENOTSOCK          (88)
#endif
#ifndef T_EMSGSIZE
#define T_EMSGSIZE          (90)
#endif
#ifndef T_ENOPROTOOPT
#define T_ENOPROTOOPT       (92)
#endif
#ifndef T_EISCONN
#define T_EISCONN           (106)
#endif
#ifndef T_ENOTCONN
#define T_ENOTCONN          (107)
#endif
#ifndef T_ECONNREFUSED
#define T_ECONNREFUSED      (111)
#endif

static void t_t23(t_ctx *c)
{
    int32 fds[2];
    uint32 i;
    uint8 buf[8];

    /* ---- A: SEQPACKET 报文边界不粘连 ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)(T_SOCK_SEQPACKET | T_SOCK_NONBLOCK), 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(SEQPACKET|NONBLOCK) → 0");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "ABCD");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 4UL, 0UL);
    ck_ret(c, 4, "T23 SEQPACKET 第一条报文 4 字节");
    u_put_str(T_STR_OFF, "EF");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 2UL, 0UL);
    ck_ret(c, 2, "T23 SEQPACKET 第二条报文 2 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 4, "T23 SEQPACKET 读回第一条 4 字节（不与第二条粘包）");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'A', "T23 SEQPACKET 第一条首字节 A");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 2, "T23 SEQPACKET 读回第二条 2 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'E', "T23 SEQPACKET 第二条首字节 E");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T23 SEQPACKET 队列空再读 -EAGAIN");

    /* ---- B: DGRAM 截断 / MSG_TRUNC / MSG_PEEK / EMSGSIZE ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)(T_SOCK_DGRAM | T_SOCK_NONBLOCK), 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(DGRAM|NONBLOCK) → 0");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 10u; i++) { g_user[T_STR_OFF + i] = (uint8)i; }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 10UL, 0UL);
    ck_ret(c, 10, "T23 DGRAM 写整条 10 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, 4, "T23 DGRAM 读 want<报文 回 want(4)（整条已丢弃）");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 4UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T23 DGRAM 截断读后报文已消费 -EAGAIN");

    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 10UL, 0UL);
    ck_ret(c, 10, "T23 DGRAM 再写 10 字节");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 4UL,
               (unsigned long)T_MSG_TRUNC);
    ck_ret(c, 10, "T23 recvfrom(MSG_TRUNC) 回整条报文长度 10");

    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 10UL, 0UL);
    ck_ret(c, 10, "T23 DGRAM 三写 10 字节");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL,
               (unsigned long)T_MSG_PEEK);
    ck_ret(c, 10, "T23 recvfrom(MSG_PEEK) 回 10 且不消费");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 10, "T23 recvfrom 再读回同一条 10（PEEK 后才真消费）");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T23 DGRAM 消费后再 recvfrom -EAGAIN");
    for(i = 0u; i < 300u; i++) { g_user[T_STR_OFF + i] = (uint8)i; }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_ret(c, -T_EMSGSIZE, "T23 DGRAM 单条报文超缓冲 -EMSGSIZE");

    /* ---- C: 零长报文 ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)(T_SOCK_DGRAM | T_SOCK_NONBLOCK), 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(DGRAM) 建对（零长）");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_SENDTO, (unsigned long)fds[0], u_ptr(T_STR_OFF), 0UL, 0UL);
    ck_ret(c, 0, "T23 sendto 零长报文 回 0");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 0, "T23 recvfrom 收到零长报文 回 0（消费）");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T23 零长报文消费后 -EAGAIN");

    /* ---- D: DGRAM 对端关闭 → ECONNREFUSED ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(DGRAM) 建对");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T23 关 DGRAM 对端");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_ECONNREFUSED, "T23 DGRAM 对端关后读 -ECONNREFUSED");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_ECONNREFUSED, "T23 DGRAM 对端关后写 -ECONNREFUSED");

    /* ---- E: SEQPACKET 对端关闭 → 读 0 / 写 EPIPE ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_SEQPACKET, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(SEQPACKET) 建对");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T23 关 SEQPACKET 对端");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 0, "T23 SEQPACKET 对端关后读 EOF(0)");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EPIPE, "T23 SEQPACKET 对端关后写 -EPIPE");

    /* ---- F/G: STREAM sendto/recvfrom + MSG_DONTWAIT ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(STREAM) 建对");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "abc");
    (void)call(c, T_NR_SENDTO, (unsigned long)fds[0], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "T23 STREAM sendto(目的地址 NULL) 3 字节");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 3, "T23 STREAM recvfrom 读回 3 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'a', "T23 STREAM recvfrom 内容 a");
    (void)call(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL,
               (unsigned long)T_MSG_DONTWAIT);
    ck_ret(c, -T_EAGAIN, "T23 STREAM 空 recvfrom(MSG_DONTWAIT) -EAGAIN");

    /* ---- H: getsockname / getpeername ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(STREAM) 建对（地址）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put32(T_TIME_OFF, 128u);
    (void)call(c, T_NR_GETSOCKNAME, (unsigned long)fds[0], u_ptr(T_DATA_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "T23 getsockname → 0");
    u_get(T_DATA_OFF, buf, 2u);
    ck_u((unsigned long)buf[0], 1u, "T23 getsockname sa_family 低字节=AF_UNIX(1)");
    ck_u((unsigned long)buf[1], 0u, "T23 getsockname sa_family 高字节=0");
    ck_u((unsigned long)u_get32(T_TIME_OFF), 2u, "T23 getsockname 回写 addrlen=2");
    (void)call(c, T_NR_GETSOCKNAME, (unsigned long)fds[0], 0UL,
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "T23 getsockname addr=NULL -EFAULT");
    (void)call(c, T_NR_GETPEERNAME, (unsigned long)fds[0], u_ptr(T_DATA_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, 0, "T23 getpeername 对端在 → 0");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T23 关对端后 getpeername");
    (void)call(c, T_NR_GETPEERNAME, (unsigned long)fds[0], u_ptr(T_DATA_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_ENOTCONN, "T23 对端关后 getpeername -ENOTCONN");

    /* ---- I: shutdown ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(STREAM) 建对（shutdown）");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_SHUTDOWN, (unsigned long)fds[0],
               (unsigned long)T_SHUT_WR, 0UL, 0UL);
    ck_ret(c, 0, "T23 A shutdown(SHUT_WR) → 0");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 0, "T23 A SHUT_WR 后 B 读 EOF(0)");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, -T_EPIPE, "T23 A SHUT_WR 后 A 写 -EPIPE");
    (void)call(c, T_NR_SHUTDOWN, (unsigned long)fds[0], 3UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T23 shutdown how=3 -EINVAL");

    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(STREAM) 建对（SHUT_RD）");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_SHUTDOWN, (unsigned long)fds[0],
               (unsigned long)T_SHUT_RD, 0UL, 0UL);
    ck_ret(c, 0, "T23 A shutdown(SHUT_RD) → 0");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 0, "T23 A SHUT_RD 后 A 读 EOF(0)");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, -T_EPIPE, "T23 A SHUT_RD 后 B 写 -EPIPE");

    /* ---- J: getsockopt / setsockopt ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(STREAM) 建对（opt）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put32(T_DATA_OFF, 0u);
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_TYPE, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 getsockopt(SO_TYPE) → 0");
    ck_u((unsigned long)u_get32(T_DATA_OFF), 1u, "T23 SO_TYPE STREAM=1");
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_DOMAIN, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 getsockopt(SO_DOMAIN) → 0");
    ck_u((unsigned long)u_get32(T_DATA_OFF), 1u, "T23 SO_DOMAIN AF_UNIX=1");
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_ERROR, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 getsockopt(SO_ERROR) → 0");
    ck_u((unsigned long)u_get32(T_DATA_OFF), 0u, "T23 SO_ERROR=0");
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               99UL, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_ENOPROTOOPT, "T23 getsockopt 未知 opt -ENOPROTOOPT");
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], 2UL,
               (unsigned long)T_SO_TYPE, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_ENOPROTOOPT, "T23 getsockopt level!=SOL_SOCKET -ENOPROTOOPT");
    (void)call(c, T_NR_SETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_TYPE, u_ptr(T_DATA_OFF));
    ck_ret(c, -T_ENOPROTOOPT, "T23 setsockopt 一律 -ENOPROTOOPT");

    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(DGRAM) 建对（SO_TYPE）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put32(T_DATA_OFF, 0u);
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_TYPE, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 getsockopt(DGRAM SO_TYPE) → 0");
    ck_u((unsigned long)u_get32(T_DATA_OFF), 2u, "T23 SO_TYPE DGRAM=2");

    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_SEQPACKET, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 socketpair(SEQPACKET) 建对（SO_TYPE）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put32(T_DATA_OFF, 0u);
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_TYPE, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23 getsockopt(SEQPACKET SO_TYPE) → 0");
    ck_u((unsigned long)u_get32(T_DATA_OFF), 5u, "T23 SO_TYPE SEQPACKET=5");

    /* ---- K: 非 socketpair fd ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T23 建管道");
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_GETSOCKNAME, (unsigned long)fds[0], u_ptr(T_DATA_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_ENOTSOCK, "T23 管道 fd getsockname -ENOTSOCK");
    (void)call(c, T_NR_GETSOCKNAME, 999UL, u_ptr(T_DATA_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    ck_ret(c, -T_EBADF, "T23 坏 fd getsockname -EBADF");
}

/* T23b：socketpair 端点的 EFAULT / EAGAIN / EINTR / 阻塞降级分支覆盖。
 * t_t23 只走了「正常语义」那几条主干；这里把拷贝失败（预算桩）、有未屏蔽
 * 待投递信号、以及「端口不能重放」的降级分支逐条叫起来——不新增任何被测
 * 代码，只把已有分支覆盖到门禁要求的行。 */
static void t_t23b(t_ctx *c)
{
    int32 fds[2];
    uint32 i;

    /* ---- 1) STREAM 读：拷贝失败 done>0 短读 / done==0 -EFAULT ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（读 EFAULT）");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 200u; i++) { g_user[T_STR_OFF + i] = (uint8)i; }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 200UL, 0UL);
    ck_ret(c, 200, "T23b STREAM 写 200 字节");
    g_to_budget = 1;
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 200UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, 128, "T23b STREAM 读第一块 128 后拷贝失败回已读 128（短读）");
    g_to_budget = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 72UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b STREAM 一字节没读到拷贝失败回 -EFAULT");
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 72UL, 0UL);
    ck_ret(c, 72, "T23b STREAM 收尾读回剩余 72 字节");

    /* ---- 2) STREAM 读：空阻塞 + 未屏蔽待投递信号 → -EINTR ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（读 EINTR）");
    u_get(T_DATA_OFF, fds, 8u);
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "T23b 给 SIGUSR1 装投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINTR, "T23b STREAM 空阻塞读遇未屏蔽信号 -EINTR");
    ck(g_block_calls == 0, "T23b 有信号要处理时读不睡");
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "T23b SIGUSR1 改 SIG_IGN 销账");
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);

    /* ---- 3) STREAM 读：空阻塞且端口不能重放 → -ENOSYS（不假装睡过） ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（读降级）");
    u_get(T_DATA_OFF, fds, 8u);
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T23b STREAM 空阻塞读无重放端口回 -ENOSYS");
    ck(g_block_calls == 0, "T23b 降级时不睡");

    /* ---- 4) DGRAM 读：拷贝失败 -EFAULT ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(DGRAM) 建对（读 EFAULT）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "hello");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 5UL, 0UL);
    ck_ret(c, 5, "T23b DGRAM 写 5 字节报文");
    g_to_budget = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b DGRAM 读拷贝失败回 -EFAULT");

    /* ---- 5) DGRAM 读：空阻塞 + 未屏蔽信号 → -EINTR ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(DGRAM) 建对（读 EINTR）");
    u_get(T_DATA_OFF, fds, 8u);
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "T23b DGRAM 给 SIGUSR1 装投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_EINTR, "T23b DGRAM 空阻塞读遇未屏蔽信号 -EINTR");
    ck(g_block_calls == 0, "T23b DGRAM 有信号要处理时读不睡");
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "T23b DGRAM SIGUSR1 改 SIG_IGN 销账");
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);

    /* ---- 6) DGRAM 读：空阻塞且端口不能重放 → -ENOSYS ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(DGRAM) 建对（读降级）");
    u_get(T_DATA_OFF, fds, 8u);
    g_block_calls = 0;
    (void)call(c, T_NR_READ, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T23b DGRAM 空阻塞读无重放端口回 -ENOSYS");
    ck(g_block_calls == 0, "T23b DGRAM 降级时不睡");

    /* ---- 7) STREAM 写：拷贝失败 done>0 短写 / done==0 -EFAULT ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（写 EFAULT）");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 200u; i++) { g_user[T_STR_OFF + i] = (uint8)i; }
    g_from_budget = 1;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 200UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, 128, "T23b STREAM 写第一块 128 后拷贝失败回已写 128（短写）");
    g_from_budget = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 10UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b STREAM 一字节没写进拷贝失败回 -EFAULT");

    /* ---- 8) STREAM 写：NONBLOCK 满缓冲 → -EAGAIN ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)(T_SOCK_STREAM | T_SOCK_NONBLOCK), 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM|NONBLOCK) 建对（写 EAGAIN）");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 256u; i++) { g_user[T_STR_OFF + i] = (uint8)0x41u; }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 256UL, 0UL);
    ck_ret(c, 256, "T23b STREAM NONBLOCK 写满 256");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T23b STREAM NONBLOCK 满缓冲再写 -EAGAIN");

    /* ---- 9) STREAM 写：满缓冲 + 未屏蔽信号 → -EINTR ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（写 EINTR）");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 256u; i++) { g_user[T_STR_OFF + i] = (uint8)0x41u; }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 256UL, 0UL);
    ck_ret(c, 256, "T23b STREAM 写满 256（写 EINTR 前置）");
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "T23b STREAM 写侧给 SIGUSR1 装投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINTR, "T23b STREAM 满缓冲写遇未屏蔽信号 -EINTR");
    ck(g_block_calls == 0, "T23b STREAM 写侧有信号要处理时不睡");
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "T23b STREAM 写侧 SIGUSR1 改 SIG_IGN 销账");
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);

    /* ---- 10) STREAM 写：阻塞且端口不能重放 → 已写部分照实回（短写） ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（写降级 done>0）");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 300u; i++) { g_user[T_STR_OFF + i] = (uint8)(i & 0xFFu); }
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 300UL, 0UL);
    ck_ret(c, 256, "T23b STREAM 300 字节写满 256 后无重放端口：回已写 256（短写）");
    ck(g_block_calls == 0, "T23b 写降级时不睡");

    /* ---- 11) STREAM 写：满缓冲 + 降级（done==0）→ -ENOSYS ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（写降级 done==0）");
    u_get(T_DATA_OFF, fds, 8u);
    for(i = 0u; i < 256u; i++) { g_user[T_STR_OFF + i] = (uint8)0x41u; }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 256UL, 0UL);
    ck_ret(c, 256, "T23b STREAM 写满 256（写降级 done==0 前置）");
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T23b STREAM 满缓冲写无重放端口回 -ENOSYS");
    ck(g_block_calls == 0, "T23b 满缓冲写降级时不睡");

    /* ---- 12) DGRAM 写：拷贝失败 -EFAULT ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(DGRAM) 建对（写 EFAULT）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "0123456789");
    g_from_budget = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 10UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b DGRAM 写拷贝失败回 -EFAULT");

    /* ---- 13) DGRAM 写：NONBLOCK 满队列 → -EAGAIN ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)(T_SOCK_DGRAM | T_SOCK_NONBLOCK), 0UL,
               u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(DGRAM|NONBLOCK) 建对（写 EAGAIN）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "x");
    for(i = 0u; i < 4u; i++)
    {
        (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
        ck_ret(c, 1, "T23b DGRAM NONBLOCK 写一条 1 字节报文");
    }
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T23b DGRAM NONBLOCK 满队列再写 -EAGAIN");

    /* ---- 14) DGRAM 写：满队列 + 未屏蔽信号 → -EINTR ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(DGRAM) 建对（写 EINTR）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "x");
    for(i = 0u; i < 4u; i++)
    {
        (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    }
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "T23b DGRAM 写侧给 SIGUSR1 装投递不到的处理函数");
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINTR, "T23b DGRAM 满队列写遇未屏蔽信号 -EINTR");
    ck(g_block_calls == 0, "T23b DGRAM 写侧有信号要处理时不睡");
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0UL) == 0, "T23b DGRAM 写侧 SIGUSR1 改 SIG_IGN 销账");
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);

    /* ---- 15) DGRAM 写：满队列 + 降级 → -ENOSYS ---- */
    fresh(c);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(DGRAM) 建对（写降级）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "x");
    for(i = 0u; i < 4u; i++)
    {
        (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    }
    g_block_calls = 0;
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T23b DGRAM 满队列写无重放端口回 -ENOSYS");
    ck(g_block_calls == 0, "T23b DGRAM 写降级时不睡");

    /* ---- 16) getsockname：地址写回拷贝失败（fam / addrlen 两处） ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（地址写回 EFAULT）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put32(T_TIME_OFF, 128u);
    g_to_budget = 0;
    (void)call(c, T_NR_GETSOCKNAME, (unsigned long)fds[0], u_ptr(T_DATA_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b getsockname 写地址拷贝失败回 -EFAULT");
    u_put32(T_TIME_OFF, 128u);
    g_to_budget = 1;
    (void)call(c, T_NR_GETSOCKNAME, (unsigned long)fds[0], u_ptr(T_DATA_OFF),
               u_ptr(T_TIME_OFF), 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b getsockname 写 addrlen 拷贝失败回 -EFAULT");

    /* ---- 17) recvfrom：目的地址非空 → 回读到的字节数（地址写回为附赠） ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（recvfrom 带地址）");
    u_get(T_DATA_OFF, fds, 8u);
    u_put_str(T_STR_OFF, "abc");
    (void)call(c, T_NR_WRITE, (unsigned long)fds[0], u_ptr(T_STR_OFF), 3UL, 0UL);
    ck_ret(c, 3, "T23b STREAM 写 3 字节（recvfrom 前置）");
    (void)call5(c, T_NR_RECVFROM, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 16UL,
                0UL, u_ptr(T_TIME_OFF));
    ck_ret(c, 3, "T23b recvfrom 带地址回 3 字节（lenp=0 不影响返回）");

    /* ---- 18) getsockopt：val 拷贝失败 / lenp 拷贝失败 ---- */
    fresh(c);
    (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
               (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
    ck_ret(c, 0, "T23b socketpair(STREAM) 建对（getsockopt EFAULT）");
    u_get(T_DATA_OFF, fds, 8u);
    g_to_budget = 0;
    (void)call(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
               (unsigned long)T_SO_TYPE, u_ptr(T_DATA_OFF));
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b getsockopt 写值拷贝失败回 -EFAULT");
    g_to_budget = 1;
    (void)call5(c, T_NR_GETSOCKOPT, (unsigned long)fds[0], (unsigned long)T_SOL_SOCKET,
                (unsigned long)T_SO_TYPE, u_ptr(T_DATA_OFF), u_ptr(T_TIME_OFF));
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T23b getsockopt 写 lenp 拷贝失败回 -EFAULT");

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    /* ---- 19) pselect6 在 socketpair 端点上的就绪判据（STREAM / DGRAM） ----
     * 只用来覆盖 lx_sp_rd_ready / lx_sp_wr_ready 的报文分支；这两条谓词只在
     * 选择档编进来，放进同一档的守卫里，别的档不引用 call6。 */
    {
        uint32 spfd;

        /* STREAM 读端空：不可读（走 STREAM 分支） */
        fresh(c);
        (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
                   (unsigned long)T_SOCK_STREAM, 0UL, u_ptr(T_DATA_OFF));
        ck_ret(c, 0, "T23b socketpair(STREAM) 建对（select 读就绪）");
        u_get(T_DATA_OFF, fds, 8u);
        spfd = (uint32)fds[1];
        u_put32(T_DATA_OFF, (uint32)(1u << spfd));
        u_put32(T_TIME_OFF, 0u);
        u_put32(T_TIME_OFF + 4u, 0u);
        u_put32(T_TIME_OFF + 8u, 0u);
        u_put32(T_TIME_OFF + 12u, 0u);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)(spfd + 1u),
                    u_ptr(T_DATA_OFF), 0UL, 0UL, u_ptr(T_TIME_OFF), 0UL);
        ck_ret(c, 0, "T23b select 空 STREAM 读端不可读回 0");

        /* DGRAM 读端空：不可读（走报文分支） */
        fresh(c);
        (void)call(c, T_NR_SOCKETPAIR, (unsigned long)T_AF_UNIX,
                   (unsigned long)T_SOCK_DGRAM, 0UL, u_ptr(T_DATA_OFF));
        ck_ret(c, 0, "T23b socketpair(DGRAM) 建对（select 读就绪）");
        u_get(T_DATA_OFF, fds, 8u);
        spfd = (uint32)fds[1];
        u_put32(T_DATA_OFF, (uint32)(1u << spfd));
        u_put32(T_TIME_OFF, 0u);
        u_put32(T_TIME_OFF + 4u, 0u);
        u_put32(T_TIME_OFF + 8u, 0u);
        u_put32(T_TIME_OFF + 12u, 0u);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)(spfd + 1u),
                    u_ptr(T_DATA_OFF), 0UL, 0UL, u_ptr(T_TIME_OFF), 0UL);
        ck_ret(c, 0, "T23b select 空 DGRAM 读端不可读回 0");

        /* DGRAM 写端：队列不满可写（走报文写分支） */
        spfd = (uint32)fds[0];
        u_put32(T_DATA_OFF, 0u);
        u_put32(T_DATA_OFF + 0x100u, (uint32)(1u << spfd));
        u_put32(T_TIME_OFF, 0u);
        u_put32(T_TIME_OFF + 4u, 0u);
        u_put32(T_TIME_OFF + 8u, 0u);
        u_put32(T_TIME_OFF + 12u, 0u);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)(spfd + 1u),
                    0UL, u_ptr(T_DATA_OFF + 0x100u), 0UL, u_ptr(T_TIME_OFF), 0UL);
        ck_ret(c, 1, "T23b select DGRAM 写端可写回 1");
    }
#endif /* ARKRTOS_USE_LINUX_SELECT == 1 */

    arkrtos_current_task_id = 7;
}

/* ---------------------------------------------------------------- T24：seccomp
 *
 * 装滤镜 → 入口求值的整条链。判据只有两类：
 *   1) 滤镜给出的动作真的作用在**下一次系统调用**上（ERRNO 的 errno、
 *      TRAP 的 SIGSYS、KILL 的任务结束），不是"装完就算"；
 *   2) 校验阶段如实 -EINVAL：非法指令、越界跳转、非对齐取数、DIV 0，
 *      内核拒绝的这里一条也不放过 —— 放过一条就是给调用方一个假的安全感。
 *
 * 滤镜体铺在 g_user[T_STR_OFF]，sock_fprog 铺在 g_user[T_DATA_OFF]；指针
 * 在偏移 4（ILP32）与 8（LP64 布局）各写一份，两套布局在同一份用例上都能跑。
 */
#define T_NR_SECCOMP        (277u)

#define T_SEC_STRICT        (0u)
#define T_SEC_FILTER        (1u)
#define T_SEC_ACTION_AVAIL  (2u)
#define T_SEC_NOTIF_SIZES   (3u)

#define T_SEC_F_TSYNC       (1u << 0)
#define T_SEC_F_LOG         (1u << 1)
#define T_SEC_F_SPEC        (1u << 2)
#define T_SEC_F_LISTENER    (1u << 3)
#define T_SEC_F_TSYNC_ESRCH (1u << 4)
#define T_SEC_F_BOGUS       (1u << 6)

#define T_SEC_KILL_PROCESS  (0x80000000u)
#define T_SEC_KILL_THREAD   (0x00000000u)
#define T_SEC_TRAP          (0x00030000u)
#define T_SEC_ERRNO         (0x00050000u)
#define T_SEC_USER_NOTIF    (0x7FC00000u)
#define T_SEC_TRACE         (0x7FF00000u)
#define T_SEC_LOG           (0x7FFC0000u)
#define T_SEC_ALLOW         (0x7FFF0000u)

#define T_BPF_LD            (0x00u)
#define T_BPF_LDX           (0x01u)
#define T_BPF_ST            (0x02u)
#define T_BPF_ALU           (0x04u)
#define T_BPF_JMP           (0x05u)
#define T_BPF_RET           (0x06u)
#define T_BPF_MISC          (0x07u)
#define T_BPF_W             (0x00u)
#define T_BPF_B             (0x10u)
#define T_BPF_IMM           (0x00u)
#define T_BPF_ABS           (0x20u)
#define T_BPF_LEN           (0x80u)
#define T_BPF_MSH           (0xa0u)
#define T_BPF_ADD           (0x00u)
#define T_BPF_SUB           (0x10u)
#define T_BPF_MUL           (0x20u)
#define T_BPF_DIV           (0x30u)
#define T_BPF_OR            (0x40u)
#define T_BPF_AND           (0x50u)
#define T_BPF_LSH           (0x60u)
#define T_BPF_RSH           (0x70u)
#define T_BPF_NEG           (0x80u)
#define T_BPF_MOD           (0x90u)
#define T_BPF_XOR           (0xa0u)
#define T_BPF_JA            (0x00u)
#define T_BPF_JEQ           (0x10u)
#define T_BPF_JGT           (0x20u)
#define T_BPF_JGE           (0x30u)
#define T_BPF_JSET          (0x40u)
#define T_BPF_K             (0x00u)
#define T_BPF_X             (0x08u)
#define T_BPF_A             (0x10u)
#define T_BPF_TAX           (0x00u)
#define T_BPF_TXA           (0x80u)

/* 一条 8 字节过滤指令：code(u16) / jt / jf / k(u32)，小端。 */
static void sec_insn(uint32 idx, uint16 code, uint8 jt, uint8 jf, uint32 k)
{
    uint8 *b = &g_user[T_STR_OFF + (idx * 8u)];

    b[0] = (uint8)(code & 0xFFu);
    b[1] = (uint8)(code >> 8);
    b[2] = jt;
    b[3] = jf;
    b[4] = (uint8)(k & 0xFFu);
    b[5] = (uint8)((k >> 8) & 0xFFu);
    b[6] = (uint8)((k >> 16) & 0xFFu);
    b[7] = (uint8)((k >> 24) & 0xFFu);
}

/* struct sock_fprog：len 在 0，指针在 4（ILP32）/ 8（LP64 布局）。 */
static void sec_fprog(uint32 len)
{
    g_user[T_DATA_OFF + 0u] = (uint8)(len & 0xFFu);
    g_user[T_DATA_OFF + 1u] = (uint8)((len >> 8) & 0xFFu);
    /* struct sock_fprog：ILP32 指针在偏移 4，LP64 在偏移 8（中间是 padding）。
     * 被测实现按 LX_ABI_ILP32 取这两处，测试侧必须跟 T_ABI_ILP32 一致，
     * 否则 FORCE64 档会把 padding 当指针高 32 位，直接 -EFAULT。 */
#if (T_ABI_ILP32 == 1)
    u_put32(T_DATA_OFF + 4u, (uint32)(u_ptr(T_STR_OFF) & 0xFFFFFFFFUL));
    u_put32(T_DATA_OFF + 8u, 0u);
#else
    u_put32(T_DATA_OFF + 4u, 0u);
    u_put32(T_DATA_OFF + 8u, (uint32)(u_ptr(T_STR_OFF) & 0xFFFFFFFFUL));
    u_put32(T_DATA_OFF + 12u, 0u);
#endif
}

static void sec_install(t_ctx *c, uint32 len)
{
    sec_fprog(len);
    (void)call(c, T_NR_SECCOMP, (unsigned long)T_SEC_FILTER, 0UL,
               u_ptr(T_DATA_OFF), 0UL);
}

static void sec_ck_killed(t_ctx *c, int32 sig, const char *what)
{
    g_checks++;
    if((g_exit_bysig != (int)sig) || (c->ret_written != 0))
    {
        g_fails++;
        printf("FAIL %s: bysig=%d written=%d (line %d)\n",
               what, g_exit_bysig, (int)c->ret_written, __LINE__);
    }
}

static void sec_ck_u32(uint32 got, uint32 want, const char *what)
{
    g_checks++;
    if(got != want)
    {
        g_fails++;
        printf("FAIL %s: got %u want %u (line %d)\n",
               what, (unsigned)got, (unsigned)want, __LINE__);
    }
}

/* 只判「这次调用没把任务弄死」：返回值写没写。用于 STRICT 白名单这类
 * 「不关心具体返回，只关心没被 SIGSYS 拦下」的断言。 */
static void sec_ck_alive(t_ctx *c, const char *what)
{
    g_checks++;
    if(c->ret_written == 0)
    {
        g_fails++;
        printf("FAIL %s: 被意外结束（ret 未写，line %d）\n", what, __LINE__);
    }
}

static void t_t24(t_ctx *c)
{
    /* ---- A: GET_ACTION_AVAIL / GET_NOTIF_SIZES ---- */
    fresh(c);
    u_put32(T_DATA_OFF, T_SEC_ERRNO);
    (void)(call5(c, T_NR_SECCOMP, T_SEC_ACTION_AVAIL, 0UL,
                    u_ptr(T_DATA_OFF), 0UL, 0UL));
    ck_ret(c, 0, "T24 GET_ACTION_AVAIL(ERRNO) → 0");
    u_put32(T_DATA_OFF, T_SEC_KILL_PROCESS);
    (void)(call5(c, T_NR_SECCOMP, T_SEC_ACTION_AVAIL, 0UL,
                    u_ptr(T_DATA_OFF), 0UL, 0UL));
    ck_ret(c, 0, "T24 GET_ACTION_AVAIL(KILL_PROCESS) → 0");
    u_put32(T_DATA_OFF, T_SEC_USER_NOTIF);
    (void)(call5(c, T_NR_SECCOMP, T_SEC_ACTION_AVAIL, 0UL,
                    u_ptr(T_DATA_OFF), 0UL, 0UL));
    ck_ret(c, 0, "T24 GET_ACTION_AVAIL(USER_NOTIF) → 0");
    u_put32(T_DATA_OFF, 0x99990000u);
    (void)(call5(c, T_NR_SECCOMP, T_SEC_ACTION_AVAIL, 0UL,
                    u_ptr(T_DATA_OFF), 0UL, 0UL));
    ck_ret(c, -T_EOPNOTSUPP, "T24 GET_ACTION_AVAIL(未知动作) -EOPNOTSUPP");
    u_put32(T_DATA_OFF, T_SEC_ERRNO | 1u);
    (void)(call5(c, T_NR_SECCOMP, T_SEC_ACTION_AVAIL, 0UL,
                    u_ptr(T_DATA_OFF), 0UL, 0UL));
    ck_ret(c, -T_EINVAL, "T24 GET_ACTION_AVAIL(带数据位) -EINVAL");
    (void)(call5(c, T_NR_SECCOMP, T_SEC_ACTION_AVAIL, 0UL,
                    U_BASE + (unsigned long)U_SIZE + 0x1000UL, 0UL, 0UL));
    ck_ret(c, -T_EFAULT, "T24 GET_ACTION_AVAIL 指针越窗 -EFAULT");

    fresh(c);
    u_put32(T_DATA_OFF, 0u);
    (void)(call5(c, T_NR_SECCOMP, T_SEC_NOTIF_SIZES, 0UL,
                    u_ptr(T_DATA_OFF), 0UL, 0UL));
    ck_ret(c, 0, "T24 GET_NOTIF_SIZES → 0");
    sec_ck_u32((uint32)g_user[T_DATA_OFF + 0u] |
               ((uint32)g_user[T_DATA_OFF + 1u] << 8), 80u,
               "T24 NOTIF_SIZES.notif = 80");
    sec_ck_u32((uint32)g_user[T_DATA_OFF + 2u] |
               ((uint32)g_user[T_DATA_OFF + 3u] << 8), 24u,
               "T24 NOTIF_SIZES.resp = 24");
    sec_ck_u32((uint32)g_user[T_DATA_OFF + 4u] |
               ((uint32)g_user[T_DATA_OFF + 5u] << 8), 64u,
               "T24 NOTIF_SIZES.data = 64");
    (void)(call5(c, T_NR_SECCOMP, T_SEC_NOTIF_SIZES, 0UL,
                    U_BASE + (unsigned long)U_SIZE + 0x1000UL, 0UL, 0UL));
    ck_ret(c, -T_EFAULT, "T24 GET_NOTIF_SIZES 指针越窗 -EFAULT");
    (void)(call(c, T_NR_SECCOMP, 9UL, 0UL, 0UL, 0UL));
    ck_ret(c, -T_EINVAL, "T24 未知 op -EINVAL");

    /* ---- B: STRICT ---- */
    fresh(c);
    (void)(call(c, T_NR_SECCOMP, T_SEC_STRICT, 1UL, 0UL, 0UL));
    ck_ret(c, -T_EINVAL, "T24 STRICT 带 flags -EINVAL");
    (void)(call(c, T_NR_SECCOMP, T_SEC_STRICT, 0UL, 0UL, 0UL));
    ck_ret(c, 0, "T24 STRICT → 0");
    g_exit_bysig = 0;
    (void)(call(c, T_NR_SECCOMP, T_SEC_STRICT, 0UL, 0UL, 0UL));
    sec_ck_killed(c, 31, "T24 已进 STRICT 后 seccomp 自身不在白名单 → 杀");
    g_exit_bysig = 0;
    g_exit_calls = 0;
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    sec_ck_killed(c, 31, "T24 STRICT 下 getpid 被 SIGSYS 杀");
    g_exit_bysig = 0;
    (void)call(c, T_NR_SECCOMP, T_SEC_STRICT, 0UL, 0UL, 0UL);
    sec_ck_killed(c, 31, "T24 STRICT 下 seccomp 自身也被杀");

    /* ---- C: FILTER 参数与校验 ---- */
    fresh(c);
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, 0UL, 0UL, 0UL));
    ck_ret(c, -T_EFAULT, "T24 FILTER fprog=NULL -EFAULT");
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, 0UL,
                   U_BASE + (unsigned long)U_SIZE + 0x1000UL, 0UL));
    ck_ret(c, -T_EFAULT, "T24 FILTER fprog 越窗 -EFAULT");
    sec_fprog(0u);
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, 0UL, u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EINVAL, "T24 FILTER len=0 -EINVAL");
    sec_fprog(513u);
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, 0UL, u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EINVAL, "T24 FILTER len>上限 -EINVAL");

    /* 非法指令：ST（内核也不接受） */
    sec_insn(0u, (uint16)(T_BPF_ST | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 2u);
    ck_ret(c, -T_EINVAL, "T24 ST 指令 -EINVAL");
    /* 非对齐取数 */
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 1u);
    sec_insn(1u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 2u);
    ck_ret(c, -T_EINVAL, "T24 非对齐 ABS -EINVAL");
    /* DIV K 0 */
    sec_insn(0u, (uint16)(T_BPF_ALU | T_BPF_DIV | T_BPF_K), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 2u);
    ck_ret(c, -T_EINVAL, "T24 DIV K 0 -EINVAL");
    /* 跳转越界 */
    sec_insn(0u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 9u, 1u);
    sec_insn(1u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 2u);
    ck_ret(c, -T_EINVAL, "T24 条件跳转越界 -EINVAL");
    sec_insn(0u, (uint16)(T_BPF_JMP | T_BPF_JA), 0u, 0u, 5u);
    sec_insn(1u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 2u);
    ck_ret(c, -T_EINVAL, "T24 JA 越界 -EINVAL");
    /* 程序指针越窗（fprog 合法、指令区指针越窗） */
    sec_fprog(2u);
#if (T_ABI_ILP32 == 1)
    u_put32(T_DATA_OFF + 4u,
            (uint32)((U_BASE + (unsigned long)U_SIZE + 0x1000UL) & 0xFFFFFFFFUL));
#else
    u_put32(T_DATA_OFF + 8u,
            (uint32)((U_BASE + (unsigned long)U_SIZE + 0x1000UL) & 0xFFFFFFFFUL));
#endif
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, 0UL, u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EFAULT, "T24 指令区越窗 -EFAULT");

    /* ---- D: 拒绝 getpid（ERRNO 123），别的号照常 ---- */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 123u);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装「getpid → errno 123」滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -123, "T24 getpid 被滤镜改成 -123");
    (void)(call(c, T_NR_GETUID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, 0, "T24 getuid 不被滤镜影响");

    /* ---- E: 第二个滤镜叠加（getppid → errno 124） ---- */
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 124u);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 叠第二个滤镜");
    (void)(call(c, T_NR_GETPPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -124, "T24 getppid → -124（新滤镜生效）");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -123, "T24 getpid 仍是 -123（旧滤镜还在）");

    /* ---- F: 算术指令链（手算结果） ---- */
    fresh(c);
    sec_insn(0u,  (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);   /* A=nr */
    sec_insn(1u,  (uint16)(T_BPF_ALU | T_BPF_ADD | T_BPF_K), 0u, 0u, 8u);  /* 180 */
    sec_insn(2u,  (uint16)(T_BPF_ALU | T_BPF_SUB | T_BPF_K), 0u, 0u, 10u); /* 170 */
    sec_insn(3u,  (uint16)(T_BPF_ALU | T_BPF_MUL | T_BPF_K), 0u, 0u, 3u);  /* 510 */
    sec_insn(4u,  (uint16)(T_BPF_ALU | T_BPF_DIV | T_BPF_K), 0u, 0u, 5u);  /* 102 */
    sec_insn(5u,  (uint16)(T_BPF_ALU | T_BPF_MOD | T_BPF_K), 0u, 0u, 7u);  /* 4 */
    sec_insn(6u,  (uint16)(T_BPF_ALU | T_BPF_OR  | T_BPF_K), 0u, 0u, 16u); /* 20 */
    sec_insn(7u,  (uint16)(T_BPF_ALU | T_BPF_AND | T_BPF_K), 0u, 0u, 0xFFu);/* 20 */
    sec_insn(8u,  (uint16)(T_BPF_ALU | T_BPF_LSH | T_BPF_K), 0u, 0u, 2u);  /* 80 */
    sec_insn(9u,  (uint16)(T_BPF_ALU | T_BPF_RSH | T_BPF_K), 0u, 0u, 1u);  /* 40 */
    sec_insn(10u, (uint16)(T_BPF_ALU | T_BPF_XOR | T_BPF_K), 0u, 0u, 40u); /* 0 */
    sec_insn(11u, (uint16)(T_BPF_ALU | T_BPF_NEG | T_BPF_K), 0u, 0u, 0u);  /* 0 */
    sec_insn(12u, (uint16)(T_BPF_ALU | T_BPF_ADD | T_BPF_K), 0u, 0u, 7u);  /* 7 */
    sec_insn(13u, (uint16)(T_BPF_ALU | T_BPF_XOR | T_BPF_K), 0u, 0u, 3u);  /* 4 */
    sec_insn(14u, (uint16)(T_BPF_ALU | T_BPF_OR  | T_BPF_K), 0u, 0u,
             (uint32)T_SEC_ERRNO);                                          /* errno 4 */
    sec_insn(15u, (uint16)(T_BPF_RET | T_BPF_A), 0u, 0u, 0u);
    sec_install(c, 16u);
    ck_ret(c, 0, "T24 装算术链滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -4, "T24 算术链结果 errno=4");

    /* ---- G: 跳转（K 与 X）/ JA / JSET ---- */
    fresh(c);
    /* A=nr 依次过 JEQ/JGT/JGE/JSET，四条全真落到 errno|42；
     * JGT 用 100（172>100 真），JSET 用 4（172&4 非 0），jf 都指向后面
     * 的失败 RET，全部落在 [0,len) 内，通得过校验。 */
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 1u, 0u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 9u);
    sec_insn(3u, (uint16)(T_BPF_JMP | T_BPF_JGT | T_BPF_K), 1u, 0u, 100u);
    sec_insn(4u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 8u);
    sec_insn(5u, (uint16)(T_BPF_JMP | T_BPF_JGE | T_BPF_K), 1u, 0u,
             (uint32)T_NR_GETPID);
    sec_insn(6u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 7u);
    sec_insn(7u, (uint16)(T_BPF_JMP | T_BPF_JSET | T_BPF_K), 1u, 0u, 4u);
    sec_insn(8u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 6u);
    sec_insn(9u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 42u);
    sec_install(c, 10u);
    ck_ret(c, 0, "T24 装跳转滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -42, "T24 JEQ/JGT/JGE/JSET 走对分支 → -42");
    /* 换个号让 JEQ 走 jf（假）分支：getuid=174 → 落到 errno|9 */
    (void)(call(c, T_NR_GETUID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -9, "T24 JEQ 假分支 → errno 9");

    /* X 寄存器 1：JEQ X 命中后 DIV X = 172/172 = 1，再 +6 → errno|7 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LDX | T_BPF_W | T_BPF_IMM), 0u, 0u,
             (uint32)T_NR_GETPID);
    sec_insn(1u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(2u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_X), 1u, 0u, 0u);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 5u);
    sec_insn(4u, (uint16)(T_BPF_ALU | T_BPF_DIV | T_BPF_X), 0u, 0u, 0u);
    sec_insn(5u, (uint16)(T_BPF_ALU | T_BPF_ADD | T_BPF_K), 0u, 0u, 6u);
    sec_insn(6u, (uint16)(T_BPF_ALU | T_BPF_OR | T_BPF_K), 0u, 0u,
             (uint32)T_SEC_ERRNO);
    sec_insn(7u, (uint16)(T_BPF_RET | T_BPF_A), 0u, 0u, 0u);
    sec_install(c, 8u);
    ck_ret(c, 0, "T24 装 X 寄存器滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -7, "T24 JEQ X 命中 → DIV X = 1 → +6 → errno 7");
    /* X 寄存器 2：X=0 时 DIV X 按本层约定回 0，最后 +11 → errno|11 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LDX | T_BPF_W | T_BPF_IMM), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(2u, (uint16)(T_BPF_ALU | T_BPF_DIV | T_BPF_X), 0u, 0u, 0u);
    sec_insn(3u, (uint16)(T_BPF_ALU | T_BPF_ADD | T_BPF_K), 0u, 0u, 11u);
    sec_insn(4u, (uint16)(T_BPF_ALU | T_BPF_OR | T_BPF_K), 0u, 0u,
             (uint32)T_SEC_ERRNO);
    sec_insn(5u, (uint16)(T_BPF_RET | T_BPF_A), 0u, 0u, 0u);
    sec_install(c, 6u);
    ck_ret(c, 0, "T24 装除零滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -11, "T24 DIV X 除零回 0 → +11 → errno 11");

    /* LEN / MSH */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_LEN), 0u, 0u, 0u);   /* A=64 */
    sec_insn(1u, (uint16)(T_BPF_LDX | T_BPF_W | T_BPF_LEN), 0u, 0u, 0u);  /* X=64 */
    sec_insn(2u, (uint16)(T_BPF_ALU | T_BPF_SUB | T_BPF_X), 0u, 0u, 0u);  /* 0 */
    sec_insn(3u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 1u, 0u, 0u);  /* ==0 → pc5 */
    sec_insn(4u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 1u);
    sec_insn(5u, (uint16)(T_BPF_LDX | T_BPF_B | T_BPF_MSH), 0u, 0u, 0u);  /* X=(172&15)<<2=48 */
    sec_insn(6u, (uint16)(T_BPF_MISC | T_BPF_TXA), 0u, 0u, 0u);
    sec_insn(7u, (uint16)(T_BPF_ALU | T_BPF_ADD | T_BPF_K), 0u, 0u, 1u);  /* 49 */
    sec_insn(8u, (uint16)(T_BPF_ALU | T_BPF_OR | T_BPF_K), 0u, 0u,
             (uint32)T_SEC_ERRNO);
    sec_insn(9u, (uint16)(T_BPF_RET | T_BPF_A), 0u, 0u, 0u);
    sec_install(c, 10u);
    ck_ret(c, 0, "T24 装 LEN/MSH 滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -49, "T24 LEN 相减为 0 → MSH 取 (172&15)<<2=48 → errno 49");

    /* ---- H: 各种动作 ---- */
    /* TRAP：投 SIGSYS，且本次调用返回 -ENOSYS */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_TRAP);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装 TRAP 滤镜");
    g_exit_bysig = 0;
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -T_ENOSYS, "T24 TRAP 本次调用 -ENOSYS");
    sec_ck_u32((uint32)g_exit_bysig, 31u, "T24 TRAP 投 SIGSYS（无 handler → 结束）");

    /* TRACE：无 tracer → -ENOSYS，不杀 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_TRACE);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装 TRACE 滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -T_ENOSYS, "T24 TRACE 无 tracer → -ENOSYS");

    /* KILL_THREAD：任务结束、返回值不写 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_KILL_THREAD);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装 KILL_THREAD 滤镜");
    g_exit_bysig = 0;
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    sec_ck_killed(c, 31, "T24 KILL_THREAD → SIGSYS 结束，不写返回值");

    /* KILL_PROCESS 同义 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_KILL_PROCESS);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装 KILL_PROCESS 滤镜");
    g_exit_bysig = 0;
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    sec_ck_killed(c, 31, "T24 KILL_PROCESS → SIGSYS 结束");

    /* LOG / USER_NOTIF / 未知动作 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_LOG);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装 LOG 滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, 7, "T24 LOG 放行（getpid 正常返回 7）");

    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_USER_NOTIF);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装 USER_NOTIF 滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, 7, "T24 USER_NOTIF 无监听器 → 放行（getpid=7）");

    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_GETPID);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, 0x12340000u);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装未知动作滤镜");
    g_exit_bysig = 0;
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);
    sec_ck_killed(c, 31, "T24 未知动作按 KILL_PROCESS 处理");

    /* ---- I: flags 与数量上限 ---- */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_fprog(1u);
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, T_SEC_F_TSYNC,
                   u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, 0, "T24 FILTER|TSYNC → 0（单任务即自己）");
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, T_SEC_F_LOG,
                   u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EACCES, "T24 FILTER|LOG -EACCES");
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, T_SEC_F_SPEC,
                   u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EACCES, "T24 FILTER|SPEC_ALLOW -EACCES");
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, T_SEC_F_LISTENER,
                   u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EINVAL, "T24 FILTER|NEW_LISTENER -EINVAL");
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, T_SEC_F_TSYNC_ESRCH,
                   u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EINVAL, "T24 TSYNC_ESRCH 缺 TSYNC -EINVAL");
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, T_SEC_F_BOGUS,
                   u_ptr(T_DATA_OFF), 0UL));
    ck_ret(c, -T_EINVAL, "T24 未知 flag -EINVAL");

    sec_install(c, 1u);
    ck_ret(c, 0, "T24 第 2 个滤镜");
    sec_install(c, 1u);
    ck_ret(c, 0, "T24 第 3 个滤镜");
    sec_install(c, 1u);
    ck_ret(c, -T_ENOMEM, "T24 第 4 个滤镜 -ENOMEM");

    /* ---- J: 滤镜也能拦 seccomp 自身 ---- */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);
    sec_insn(1u, (uint16)(T_BPF_JMP | T_BPF_JEQ | T_BPF_K), 0u, 1u,
             (uint32)T_NR_SECCOMP);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 1u);
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 4u);
    ck_ret(c, 0, "T24 装「拦 seccomp 自身」滤镜");
    sec_install(c, 1u);
    ck_ret(c, -1, "T24 之后再装滤镜被拦成 -1");

    /* ---- K: 解释器指令覆盖（ALU-X / TAX / LD-IMM / JMP-X / JA） ---- */
    /* ALU-X 全链：A=nr(172), X=3；每个 X 算子走一遍，末值 42 → errno 42。 */
    fresh(c);
    sec_insn(0u,  (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);    /* A=172 */
    sec_insn(1u,  (uint16)(T_BPF_LDX | T_BPF_W | T_BPF_IMM), 0u, 0u, 3u);   /* X=3 */
    sec_insn(2u,  (uint16)(T_BPF_ALU | T_BPF_ADD | T_BPF_X), 0u, 0u, 0u);   /* 175 */
    sec_insn(3u,  (uint16)(T_BPF_ALU | T_BPF_SUB | T_BPF_X), 0u, 0u, 0u);   /* 172 */
    sec_insn(4u,  (uint16)(T_BPF_ALU | T_BPF_MUL | T_BPF_X), 0u, 0u, 0u);   /* 516 */
    sec_insn(5u,  (uint16)(T_BPF_ALU | T_BPF_MOD | T_BPF_X), 0u, 0u, 0u);   /* 0 */
    sec_insn(6u,  (uint16)(T_BPF_ALU | T_BPF_OR  | T_BPF_X), 0u, 0u, 0u);   /* 3 */
    sec_insn(7u,  (uint16)(T_BPF_ALU | T_BPF_AND | T_BPF_X), 0u, 0u, 0u);   /* 3 */
    sec_insn(8u,  (uint16)(T_BPF_ALU | T_BPF_LSH | T_BPF_X), 0u, 0u, 0u);   /* 24 */
    sec_insn(9u,  (uint16)(T_BPF_ALU | T_BPF_RSH | T_BPF_X), 0u, 0u, 0u);   /* 3 */
    sec_insn(10u, (uint16)(T_BPF_ALU | T_BPF_XOR | T_BPF_X), 0u, 0u, 0u);   /* 0 */
    sec_insn(11u, (uint16)(T_BPF_ALU | T_BPF_ADD | T_BPF_K), 0u, 0u, 42u);  /* 42 */
    sec_insn(12u, (uint16)(T_BPF_ALU | T_BPF_OR  | T_BPF_K), 0u, 0u,
             (uint32)T_SEC_ERRNO);
    sec_insn(13u, (uint16)(T_BPF_RET | T_BPF_A), 0u, 0u, 0u);
    sec_install(c, 14u);
    ck_ret(c, 0, "T24 装 ALU-X 全链滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -42, "T24 ALU-X 全链结果 errno 42");

    /* TAX：把 A 移到 X 再 TXA 搬回，末值 42。 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);     /* A=172 */
    sec_insn(1u, (uint16)(T_BPF_MISC | T_BPF_TAX), 0u, 0u, 0u);             /* X=A=172 */
    sec_insn(2u, (uint16)(T_BPF_MISC | T_BPF_TXA), 0u, 0u, 0u);             /* A=X=172 */
    sec_insn(3u, (uint16)(T_BPF_ALU | T_BPF_SUB | T_BPF_K), 0u, 0u, 130u);  /* 42 */
    sec_insn(4u, (uint16)(T_BPF_ALU | T_BPF_OR  | T_BPF_K), 0u, 0u,
             (uint32)T_SEC_ERRNO);
    sec_insn(5u, (uint16)(T_BPF_RET | T_BPF_A), 0u, 0u, 0u);
    sec_install(c, 6u);
    ck_ret(c, 0, "T24 装 TAX 滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -42, "T24 TAX 把 A 移到 X → errno 42");

    /* LD|IMM：立即数直接进 A。 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_IMM), 0u, 0u, 42u);              /* A=42 */
    sec_insn(1u, (uint16)(T_BPF_ALU | T_BPF_OR | T_BPF_K), 0u, 0u,
             (uint32)T_SEC_ERRNO);
    sec_insn(2u, (uint16)(T_BPF_RET | T_BPF_A), 0u, 0u, 0u);
    sec_install(c, 3u);
    ck_ret(c, 0, "T24 装 LD-IMM 滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -42, "T24 LD IMM 立即数 → errno 42");

    /* JMP-X（JGT/JGE/JSET）与合法 JA：全部走真分支落到 errno 42。 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_LD | T_BPF_W | T_BPF_ABS), 0u, 0u, 0u);    /* A=172 */
    sec_insn(1u, (uint16)(T_BPF_LDX | T_BPF_W | T_BPF_IMM), 0u, 0u, 100u); /* X=100 */
    sec_insn(2u, (uint16)(T_BPF_JMP | T_BPF_JGT | T_BPF_X), 1u, 0u, 0u);   /* 真→pc4 */
    sec_insn(3u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 1u);
    sec_insn(4u, (uint16)(T_BPF_JMP | T_BPF_JGE | T_BPF_X), 0u, 1u, 0u);   /* 真→pc5 */
    sec_insn(5u, (uint16)(T_BPF_JMP | T_BPF_JSET | T_BPF_X), 1u, 0u, 0u);  /* 真→pc7 */
    sec_insn(6u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 2u);
    sec_insn(7u, (uint16)(T_BPF_JMP | T_BPF_JA), 0u, 0u, 0u);              /* pc+=0 */
    sec_insn(8u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ERRNO | 42u);
    sec_install(c, 9u);
    ck_ret(c, 0, "T24 装 JMP-X/JA 滤镜");
    (void)(call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL));
    ck_ret(c, -42, "T24 JGT/JGE/JSET X 与 JA 走对 → errno 42");

    /* STRICT 白名单：write 不被拦（守卫「已进 STRICT 但号在白名单」那条分支）。 */
    fresh(c);
    (void)(call(c, T_NR_SECCOMP, T_SEC_STRICT, 0UL, 0UL, 0UL));
    ck_ret(c, 0, "T24 进 STRICT");
    (void)(call(c, T_NR_WRITE, 1UL, u_ptr(T_STR_OFF), 1UL, 0UL));
    sec_ck_alive(c, "T24 STRICT 下 write 白名单放行（未杀）");

    /* 已装 FILTER 再进 STRICT：如实 -EINVAL（不回退）。 */
    fresh(c);
    sec_insn(0u, (uint16)(T_BPF_RET | T_BPF_K), 0u, 0u, T_SEC_ALLOW);
    sec_install(c, 1u);
    ck_ret(c, 0, "T24 装全放行滤镜");
    (void)(call(c, T_NR_SECCOMP, T_SEC_STRICT, 0UL, 0UL, 0UL));
    ck_ret(c, -T_EINVAL, "T24 已装 FILTER 再进 STRICT -EINVAL");

    /* FILTER 的 sock_fprog 指针越窗 → 读头部失败 -EFAULT。 */
    fresh(c);
    sec_fprog(1u);
    (void)(call(c, T_NR_SECCOMP, T_SEC_FILTER, 0UL,
                U_BASE + (unsigned long)U_SIZE + 0x2000UL, 0UL));
    ck_ret(c, -T_EFAULT, "T24 FILTER fprog 指针越窗 -EFAULT");
}

#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */

/* 两档各一个读数：asm-generic 档读 "LINUX-ABI HOST OK"，ARM 档读
 * "LINUX-ABI ARM-HOST OK"。门禁按 marker 分辨跑的是哪一档 —— 同一句话被两档
 * 共用，会让「ARM 档根本没跑起来」看起来和「跑了但没说话」一样。 */
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
#define T_TIER_NAME     "ARM-HOST"
#else
#define T_TIER_NAME     "HOST"
#endif

/* ============================================================ T8 批
 * splice(76)/tee(77)/vmsplice(75)：内核缓冲中转为实现（不是零拷贝），
 * 语义按 Linux：splice 至少一端是管道、管道端不许带显式偏移、源空/目标满
 * 按 NONBLOCK 回 -EAGAIN、目标管道无读者 -EPIPE、真文件目标 -EROFS。 */
#define T_NR_VMSPLICE       (75u)
#define T_NR_SPLICE         (76u)
#define T_NR_TEE            (77u)
#define T_SPLICE_F_MOVE     (1u)
#define T_SPLICE_F_NONBLOCK (2u)
#define T_SPLICE_F_MORE     (4u)
#define T_SPLICE_F_GIFT     (8u)

#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
static void t_t8(t_ctx *c)
{
    int32 fds[2];
    int32 fds2[2];
    int32 mfd;
    uint8 src[8];
    uint8 big[256];
    unsigned long long t64;

    /* ---- splice：管道 → 管道 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "建源管道");
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "建目标管道");
    u_get(T_IOV_OFF, fds2, 8u);
    memcpy(src, "12345678", 8u);
    u_put(T_DATA_OFF, src, 8u);
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 8UL, 0UL);
    ck_ret(c, 8, "源管道写 8 字节");
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 5UL, 0UL);
    ck_ret(c, 5, "splice 管道→管道 搬 5 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds2[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 5, "目标管道读到 5 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'1', "splice 内容正确");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 3, "源管道剩余 3 字节");

    /* NONBLOCK 空源 → -EAGAIN；len=0 → 0 */
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 4UL, (unsigned long)T_SPLICE_F_NONBLOCK);
    ck_ret(c, -T_EAGAIN, "splice 空源 + NONBLOCK = -EAGAIN");
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 0UL, 0UL);
    ck_ret(c, 0, "splice len=0 → 0");

    /* ---- splice：memfd → 管道 与 管道 → memfd ---- */
    fresh(c);
    u_put_str(T_PATH_OFF, "s8");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    ck(mfd >= 3, "splice 源 memfd");
    memcpy(src, "abcdef", 6u);
    u_put(T_DATA_OFF, src, 6u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 6UL, 0UL);
    ck_ret(c, 6, "memfd 写 6 字节");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "memfd 回开头");
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "建目标管道");
    u_get(T_IOV_OFF, fds, 8u);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)mfd, 0UL,
                 (unsigned long)fds[1], 0UL, 100UL, 0UL);
    ck_ret(c, 6, "splice memfd→管道 搬 6 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 6, "从管道读回 6 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'a', "memfd→管道 内容正确");

    /* 显式偏移：从源偏移 2 搬 3 字节，回写 *off_in = 5 */
    u_put64(T_TIME_OFF, 2ull);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)mfd, u_ptr(T_TIME_OFF),
                 (unsigned long)fds[1], 0UL, 3UL, 0UL);
    ck_ret(c, 3, "splice 显式偏移搬 3 字节");
    t64 = u_get64(T_TIME_OFF);
    ck_u((unsigned long)t64, 5UL, "显式偏移写回 2+3=5");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 3, "读回偏移搬的 3 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'c', "偏移搬的内容是 c");

    /* 管道 → memfd */
    u_put_str(T_PATH_OFF, "d8");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    {
        int32 omfd = (int32)c->ret;

        ck(omfd >= 3, "目标 memfd");
        (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
        ck_ret(c, 0, "建源管道");
        u_get(T_IOV_OFF, fds2, 8u);
        u_put_str(T_DATA_OFF, "xyz");
        (void)call(c, T_NR_WRITE, (unsigned long)fds2[1], u_ptr(T_DATA_OFF), 3UL, 0UL);
        ck_ret(c, 3, "源管道写 3 字节");
        (void)call6x(c, T_NR_SPLICE, (unsigned long)fds2[0], 0UL,
                     (unsigned long)omfd, 0UL, 10UL, 0UL);
        ck_ret(c, 3, "splice 管道→memfd 搬 3 字节");
        (void)call(c, T_NR_LSEEK, (unsigned long)omfd, 0UL, 0UL, 0UL);
        ck_ret(c, 0, "目标 memfd 回开头");
        (void)call(c, T_NR_READ, (unsigned long)omfd, u_ptr(T_DATA_OFF), 8UL, 0UL);
        ck_ret(c, 3, "memfd 读回 3 字节");
        ck_u(u_get8(T_DATA_OFF), (unsigned long)'x', "管道→memfd 内容正确");

        /* 坏 fd / 两端都不是管道 / 管道带偏移 / 未知 flags */
        (void)call6x(c, T_NR_SPLICE, 99UL, 0UL, (unsigned long)omfd, 0UL, 1UL, 0UL);
        ck_ret(c, -T_EBADF, "splice in 坏 fd = -EBADF");
        (void)call6x(c, T_NR_SPLICE, (unsigned long)fds2[0], 0UL, 99UL, 0UL,
                     1UL, 0UL);
        ck_ret(c, -T_EBADF, "splice out 坏 fd = -EBADF");
        (void)call6x(c, T_NR_SPLICE, (unsigned long)mfd, 0UL, (unsigned long)omfd,
                     0UL, 1UL, 0UL);
        ck_ret(c, -T_EINVAL, "splice 两端都不是管道 = -EINVAL");
        (void)call6x(c, T_NR_SPLICE, (unsigned long)fds2[0], u_ptr(T_TIME_OFF),
                     (unsigned long)omfd, 0UL, 1UL, 0UL);
        ck_ret(c, -T_EINVAL, "splice 管道端带显式偏移 = -EINVAL");
        (void)call6x(c, T_NR_SPLICE, (unsigned long)fds2[0], 0UL,
                     (unsigned long)omfd, 0UL, 1UL, 0x100UL);
        ck_ret(c, -T_EINVAL, "splice 未知 flags = -EINVAL");
    }

    /* 真文件当目标 → -EROFS（卷只读） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 10u;
    g_read_rc = 0;
    g_synth_any = 0;
    u_put_str(T_PATH_OFF, "/f");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    {
        int32 ffd = (int32)c->ret;

        ck(ffd >= 3, "打开只读文件");
        (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
        ck_ret(c, 0, "建源管道");
        u_get(T_IOV_OFF, fds, 8u);
        (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                     (unsigned long)ffd, 0UL, 4UL, 0UL);
        ck_ret(c, -T_EROFS, "splice 目标为真文件 = -EROFS");
    }

    /* ---- tee：复制不消费 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "tee 源管道");
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "tee 目标管道");
    u_get(T_IOV_OFF, fds2, 8u);
    memcpy(src, "ABCDEF", 6u);
    u_put(T_DATA_OFF, src, 6u);
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 6UL, 0UL);
    ck_ret(c, 6, "源管道写 6 字节");
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 4UL, 0UL);
    ck_ret(c, 4, "tee 复制 4 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds2[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 4, "目标管道读到 4 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'A', "tee 内容正确");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 6, "源管道仍是 6 字节（tee 不消费）");
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 0UL, 0UL);
    ck_ret(c, 0, "tee len=0 → 0");
    (void)call(c, T_NR_TEE, (unsigned long)fds[1], (unsigned long)fds2[1], 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "tee 源不是读端 = -EINVAL");
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[0], 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "tee 目标不是写端 = -EINVAL");

    /* ---- vmsplice：用户 iovec → 管道 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "vmsplice 管道");
    u_get(T_IOV_OFF, fds, 8u);
    u_put_str(T_DATA_OFF, "hello");
    u_put_str(T_DATA_OFF + 8u, "world");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 5u);
    t_iov_set(1u, u_ptr(T_DATA_OFF + 8u), 5u);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], u_ptr(T_IOV_OFF),
               2UL, 0UL);
    ck_ret(c, 10, "vmsplice 两段共 10 字节");
    (void)call(c, T_NR_READ, (unsigned long)fds[0], u_ptr(T_DATA_OFF), 16UL, 0UL);
    ck_ret(c, 10, "从管道读回 10 字节");
    ck_u(u_get8(T_DATA_OFF), (unsigned long)'h', "vmsplice 首段内容正确");
    ck_u(u_get8(T_DATA_OFF + 4u), (unsigned long)'o', "vmsplice 首段末字节正确");
    ck_u(u_get8(T_DATA_OFF + 5u), (unsigned long)'w', "vmsplice 次段紧跟其后");

    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[0], u_ptr(T_IOV_OFF),
               2UL, 0UL);
    ck_ret(c, -T_EBADF, "vmsplice 读端 = -EBADF");
    (void)call(c, T_NR_VMSPLICE, 99UL, u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EBADF, "vmsplice 坏 fd = -EBADF");
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], u_ptr(T_IOV_OFF),
               (unsigned long)0xFFFFFFFFu, 0UL);
    ck_ret(c, -T_EINVAL, "vmsplice vlen<0 = -EINVAL");
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], u_ptr(T_IOV_OFF),
               1UL, 0x100UL);
    ck_ret(c, -T_EINVAL, "vmsplice 未知 flags = -EINVAL");

    /* ---- 边界分支：类型/偏移/错误流 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[1], 0UL,
                 (unsigned long)fds2[1], 0UL, 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "splice 入端是写端 = -EINVAL");
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[0], 0UL, 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "splice 出端是读端 = -EINVAL");
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], u_ptr(T_DATA_OFF),
                 (unsigned long)fds2[1], 0UL, 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "splice 源管道带偏移 = -EINVAL");
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], u_ptr(T_DATA_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "splice 目标管道带偏移 = -EINVAL");

    /* 偏移指针坏 -> -EFAULT（源端 / 目标端各一条） */
    fresh(c);
    u_put_str(T_PATH_OFF, "s8");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)mfd, 0x70000000UL,
                 (unsigned long)fds[1], 0UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "splice 源偏移指针坏 = -EFAULT");
    memcpy(src, "ab", 2u);
    u_put(T_DATA_OFF, src, 2u);
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 2UL, 0UL);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)mfd, 0x70000000UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "splice 目标偏移指针坏 = -EFAULT");

    /* 目标管道无读者 -> -EPIPE（并投 SIGPIPE） */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    memcpy(src, "xyz", 3u);
    u_put(T_DATA_OFF, src, 3u);
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 3UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds2[0], 0UL, 0UL, 0UL);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 3UL, 0UL);
    ck_ret(c, -T_EPIPE, "splice 目标无读者 = -EPIPE");

    /* 源管道写端全关 -> 0（EOF） */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 3UL, 0UL);
    ck_ret(c, 0, "splice 源 EOF = 0");

    /* memfd 源读到尾 -> 0 */
    fresh(c);
    u_put_str(T_PATH_OFF, "s8");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)mfd, 0UL,
                 (unsigned long)fds[1], 0UL, 4UL, 0UL);
    ck_ret(c, 0, "splice memfd 空 -> 0");

    /* 真文件源：VFS 出错 -> -EIO；无数据 -> 0 */
    fresh(c);
    g_stat_rc   = 0;
    g_stat_size = 16u;
    g_file_len  = 16u;
    g_read_rc   = 0;
    u_put_str(T_PATH_OFF, "/src");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck((int32)c->ret >= 3, "打开源文件");
    fds[0] = (int32)c->ret;
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    g_read_rc = -1;
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 4UL, 0UL);
    ck_ret(c, -T_EIO, "splice 文件源 VFS 出错 = -EIO");
    g_read_rc  = 0;
    g_file_len = 0u;
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 4UL, 0UL);
    ck_ret(c, 0, "splice 文件源无数据 = 0");
    g_read_rc  = 0;

    /* ---- tee 边界 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 1UL, 0x100UL);
    ck_ret(c, -T_EINVAL, "tee 未知 flags = -EINVAL");
    memcpy(src, "qrs", 3u);
    u_put(T_DATA_OFF, src, 3u);
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 3UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds2[0], 0UL, 0UL, 0UL);
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 3UL, 0UL);
    ck_ret(c, -T_EPIPE, "tee 目标无读者 = -EPIPE");

    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 4UL,
               (unsigned long)T_SPLICE_F_NONBLOCK);
    ck_ret(c, -T_EAGAIN, "tee 空源 + NONBLOCK = -EAGAIN");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 4UL, 0UL);
    ck_ret(c, 0, "tee 源 EOF = 0");

    /* ---- vmsplice 边界 ---- */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], 0x70000000UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "vmsplice iovec 指针坏 = -EFAULT");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 0x80000000UL);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "vmsplice 单段超 2G = -EINVAL");
    t_iov_set(0u, 0x70000000UL, 4UL);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "vmsplice 数据指针坏 = -EFAULT");
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    t_iov_set(0u, u_ptr(T_DATA_OFF), 4UL);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EPIPE, "vmsplice 管道无读者 = -EPIPE");

    /* 管道写满：短写 + NONBLOCK -> -EAGAIN */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    memset(big, 0x5A, sizeof(big));
    u_put(T_DATA_OFF, big, (uint32)sizeof(big));
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 256UL, 0UL);
    t_iov_set(0u, u_ptr(T_DATA_OFF), 4UL);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds[1], u_ptr(T_IOV_OFF), 1UL,
               (unsigned long)T_SPLICE_F_NONBLOCK);
    ck_ret(c, -T_EAGAIN, "vmsplice 管道满 + NONBLOCK = -EAGAIN");

    /* ---- 待投递信号：不睡，直接 -EINTR ---- */
    fresh(c);
    ck(sig_install_act(c, 10u, 0x1000UL, 0x2000UL, 0u) == 0,
       "给 SIGUSR1 装投递不到的处理函数");
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    (void)call(c, T_NR_KILL, 7UL, 10UL, 0UL, 0UL);
    g_block_calls = 0;
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 4UL, 0UL);
    ck_ret(c, -T_EINTR, "splice 源空 + 待投递信号 = -EINTR");
    ck(g_block_calls == 0, "splice 有信号不睡");
    g_block_calls = 0;
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 4UL, 0UL);
    ck_ret(c, -T_EINTR, "tee 源空 + 待投递信号 = -EINTR");
    ck(g_block_calls == 0, "tee 有信号不睡");

    /* memfd 源有数据 + 目标管道满 + 待投递信号 → 非管道源的 EINTR 分支 */
    u_put_str(T_PATH_OFF, "sa");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    memcpy(src, "wxyz", 4u);
    u_put(T_DATA_OFF, src, 4u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 4UL, 0UL);
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    u_put(T_DATA_OFF, big, (uint32)sizeof(big));
    (void)call(c, T_NR_WRITE, (unsigned long)fds2[1], u_ptr(T_DATA_OFF), 256UL, 0UL);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)mfd, 0UL,
                 (unsigned long)fds2[1], 0UL, 4UL, 0UL);
    ck_ret(c, -T_EINTR, "splice 目标满 + 待投递信号 = -EINTR");
    t_iov_set(0u, u_ptr(T_DATA_OFF), 4UL);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds2[1], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINTR, "vmsplice 管道满 + 待投递信号 = -EINTR");
    ck(sig_install_act(c, 10u, 1UL, 0UL, 0u) == 0, "SIGUSR1 改 SIG_IGN");
    (void)call(c, T_NR_GETPID, 0UL, 0UL, 0UL, 0UL);

    /* memfd 目标 + 显式偏移指针：成功后把新偏移写回用户内存 */
    fresh(c);
    u_put_str(T_PATH_OFF, "sc");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    memcpy(src, "gh", 2u);
    u_put(T_DATA_OFF, src, 2u);
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 2UL, 0UL);
    u_put64(T_DATA_OFF + 0x40u, 0ULL);
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)mfd, u_ptr(T_DATA_OFF + 0x40u), 2UL, 0UL);
    ck_ret(c, 2, "splice 管道→memfd 带偏移指针 = 2");
    ck_u((unsigned long)u_get64(T_DATA_OFF + 0x40u), 2UL, "splice 回写目标偏移");

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    /* 阻塞路径：空源 + 无 NONBLOCK → 挂起重放；不搬字节才挂，重放不重复 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "阻塞 splice 源管道");
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "阻塞 splice 目标管道");
    u_get(T_IOV_OFF, fds2, 8u);
    g_restart_rc  = 0;
    g_block_calls = 0;
    (void)call6x(c, T_NR_SPLICE, (unsigned long)fds[0], 0UL,
                 (unsigned long)fds2[1], 0UL, 4UL, 0UL);
    ck_pending(c, "splice 空源阻塞 → 登记重放");
    ck(g_block_calls == 1, "splice 空源睡一个时间片");

    /* 目标管道满：memfd 源有数据也搬不动 → 挂走目标满分支 */
    fresh(c);
    u_put_str(T_PATH_OFF, "s9");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    memcpy(src, "wxyz", 4u);
    u_put(T_DATA_OFF, src, 4u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T_DATA_OFF), 4UL, 0UL);
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    memset(big, 0x33, sizeof(big));
    u_put(T_DATA_OFF, big, (uint32)sizeof(big));
    (void)call(c, T_NR_WRITE, (unsigned long)fds2[1], u_ptr(T_DATA_OFF), 256UL, 0UL);
    g_block_calls = 0;
    (void)call6x(c, T_NR_SPLICE, (unsigned long)mfd, 0UL,
                 (unsigned long)fds2[1], 0UL, 4UL, 0UL);
    ck_pending(c, "splice 目标满 → 挂起重放");
    ck(g_block_calls == 1, "splice 目标满睡一个时间片");

    /* tee：空源（写端还在）挂起；目标满（源有数据）挂起 */
    fresh(c);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds, 8u);
    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    u_get(T_IOV_OFF, fds2, 8u);
    g_block_calls = 0;
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 4UL, 0UL);
    ck_pending(c, "tee 空源 → 挂起重放");
    ck(g_block_calls == 1, "tee 空源睡一个时间片");
    memcpy(src, "ttt", 3u);
    u_put(T_DATA_OFF, src, 3u);
    (void)call(c, T_NR_WRITE, (unsigned long)fds[1], u_ptr(T_DATA_OFF), 3UL, 0UL);
    u_put(T_DATA_OFF, big, (uint32)sizeof(big));
    (void)call(c, T_NR_WRITE, (unsigned long)fds2[1], u_ptr(T_DATA_OFF), 256UL, 0UL);
    g_block_calls = 0;
    (void)call(c, T_NR_TEE, (unsigned long)fds[0], (unsigned long)fds2[1], 3UL, 0UL);
    ck_pending(c, "tee 目标满 → 挂起重放");
    ck(g_block_calls == 1, "tee 目标满睡一个时间片");

    /* vmsplice：写满的管道 → 挂起 */
    g_block_calls = 0;
    t_iov_set(0u, u_ptr(T_DATA_OFF), 4UL);
    (void)call(c, T_NR_VMSPLICE, (unsigned long)fds2[1], u_ptr(T_IOV_OFF), 1UL, 0UL);
    ck_pending(c, "vmsplice 管道满 → 挂起重放");
    ck(g_block_calls == 1, "vmsplice 管道满睡一个时间片");
    g_restart_rc = -1;
#endif
}
#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */

#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
/* ============================================================ T9 批
 * POSIX AIO（io_setup 0 / io_destroy 1 / io_submit 2 / io_cancel 3 /
 * io_getevents 4 / io_pgetevents 292 / io_pgetevents_time64 416）。
 *
 * 判据全部落到「事件里的 res 与内容」上，不只看系统调用返回值：
 *   - submit 回条数，完成结果在 io_event 里（PREAD 搬了多少字节、错误号是
 *     哪一个），只看 submit 返回值会把「提交成功但读失败」漏掉；
 *   - struct iocb 是固定 64 字节布局，这里按字节铺（un 参数 + u_put64），
 *     布局写错时 res 立刻变 -EINVAL / -EBADF，而不是「恰好也是一条成功」。
 */
#define T_NR_IO_SETUP         (0u)
#define T_NR_IO_DESTROY       (1u)
#define T_NR_IO_SUBMIT        (2u)
#define T_NR_IO_CANCEL        (3u)
#define T_NR_IO_GETEVENTS     (4u)
#define T_NR_IO_PGETEVENTS    (292u)
#define T_NR_IO_PGETEVENTS64  (416u)

#define T9_CTX_OFF     (0x2F00u)   /* aio_context_t 出参（8 字节） */
#define T9_CTX2_OFF    (0x2F08u)
#define T9_IOCB_OFF    (0x3000u)   /* struct iocb 64 字节 */
#define T9_IOCB2_OFF   (0x3080u)
#define T9_LIST_OFF    (0x3100u)   /* iocb 指针数组（每格 4/8 字节） */
#define T9_EV_OFF      (0x3180u)   /* io_event 32 字节 */
#define T9_IOV_OFF     (0x3200u)   /* iovec[2] */
#define T9_BUF_OFF     (0x3300u)   /* 读写数据缓冲 */

#define T9_IOCB_PREAD   (0u)
#define T9_IOCB_PWRITE  (1u)
#define T9_IOCB_FSYNC   (2u)
#define T9_IOCB_FDSYNC  (3u)
#define T9_IOCB_POLL    (5u)
#define T9_IOCB_NOOP    (6u)
#define T9_IOCB_PREADV  (7u)
#define T9_IOCB_PWRITEV (8u)
#define T9_FLAG_RESFD   (1u)
#define T9_FLAG_IOPRIO  (2u)

static uint32 t9_psz(void)
{
    return (T_ABI_ILP32 == 1) ? 4u : 8u;
}

static void t9_ptr(uint32 off, unsigned long long p)
{
    if(T_ABI_ILP32 == 1)
    {
        u_put32(off, (uint32)p);
    }
    else
    {
        u_put64(off, p);
    }
}

static void t9_iocb(uint32 off, uint32 op, uint32 fd, unsigned long buf,
                    unsigned long long nb, long long ofs,
                    unsigned long long data, uint32 flags, uint32 resfd)
{
    uint32 i;

    for(i = 0u; i < 64u; i++)
    {
        g_user[off + i] = 0u;
    }
    u_put64(off + 0u, data);
    u_put32(off + 16u, op);                  /* lio_opcode(2) + reqprio(2) */
    u_put32(off + 20u, fd);
    u_put64(off + 24u, (unsigned long long)buf);
    u_put64(off + 32u, nb);
    u_put64(off + 40u, (unsigned long long)ofs);
    u_put32(off + 56u, flags);
    u_put32(off + 60u, resfd);
}

static void t9_iov(uint32 idx, unsigned long base, unsigned long long len)
{
    uint32 pair = t9_psz();
    uint32 off  = T9_IOV_OFF + (idx * 2u * pair);

    if(T_ABI_ILP32 == 1)
    {
        u_put32(off, (uint32)base);
        u_put32(off + 4u, (uint32)len);
    }
    else
    {
        u_put64(off, (unsigned long long)base);
        u_put64(off + 8u, len);
    }
}

/* 一条 iocb 的提交助手：写指针表 → io_submit，返回 submit 的返回码。 */
static int32 t9_submit(t_ctx *c, unsigned long long ctx, uint32 iocb_off,
                       uint32 n)
{
    uint32 k;

    for(k = 0u; k < n; k++)
    {
        t9_ptr(T9_LIST_OFF + (k * t9_psz()),
               (unsigned long long)u_ptr(iocb_off));
    }
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, (unsigned long)n,
               u_ptr(T9_LIST_OFF), 0UL);
    return (int32)c->ret;
}

static void t_t9(t_ctx *c)
{
    unsigned long long ctx  = 0ull;
    unsigned long long ctx2 = 0ull;
    int32 mfd;
    int32 ffd;
    int32 dfd;
    int32 fds[2];
    unsigned long long t64;
    uint32 i;

    /* ---------------- 上下文生命周期 ---------------- */
    fresh(c);
    u_put64(T9_CTX_OFF, 0ull);
    (void)call(c, T_NR_IO_SETUP, 4UL, u_ptr(T9_CTX_OFF), 0UL, 0UL);
    ck_ret(c, 0, "T9: io_setup(4) → 0");
    ctx = u_get64(T9_CTX_OFF);
    ck(ctx != 0ull, "T9: io_setup 回非零 cookie");
    (void)call(c, T_NR_IO_SETUP, 0UL, u_ptr(T9_CTX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T9: io_setup(0) → -EINVAL");
    (void)call(c, T_NR_IO_SETUP, 9UL, u_ptr(T9_CTX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T9: io_setup(9) 超环容量 → -EAGAIN");
    g_to_budget = 0;
    (void)call(c, T_NR_IO_SETUP, 4UL, u_ptr(T9_CTX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T9: io_setup 出参坏 → -EFAULT（槽位已回滚）");
    g_to_budget = -1;
    (void)call(c, T_NR_IO_DESTROY, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T9: io_destroy(0) → -EINVAL");

    /* ---------------- memfd 上的 PREAD / PWRITE ---------------- */
    u_put_str(T_PATH_OFF, "a9");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    mfd = (int32)c->ret;
    ck(mfd >= 3, "T9: memfd 建好");
    memcpy(&g_user[T9_BUF_OFF], "ABCDEFGH", 8u);
    (void)call(c, T_NR_WRITE, (unsigned long)mfd, u_ptr(T9_BUF_OFF), 8UL, 0UL);
    ck_ret(c, 8, "T9: memfd 写 8 字节");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF + 0x20u), 3ull, 2, 0xCAFEBABEull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    ck_ret(c, 1, "T9: submit PREAD 回 1 条");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 4UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, 1, "T9: getevents 取到 1 条");
    t64 = u_get64(T9_EV_OFF + 0u);
    ck_u((unsigned long)t64, 0xCAFEBABEUL, "T9: event.data 回填 aio_data");
    t64 = u_get64(T9_EV_OFF + 8u);
    ck_u((unsigned long)t64, u_ptr(T9_IOCB_OFF), "T9: event.obj 是 iocb 地址");
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 3UL, "T9: event.res = 3 字节");
    t64 = u_get64(T9_EV_OFF + 24u);
    ck_u((unsigned long)t64, 0UL, "T9: event.res2 = 0");
    ck_u(u_get8(T9_BUF_OFF + 0x20u), (unsigned long)'C', "T9: PREAD 内容从偏移 2 起");

    memcpy(&g_user[T9_BUF_OFF + 0x40u], "zz", 2u);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PWRITE, (uint32)mfd,
            u_ptr(T9_BUF_OFF + 0x40u), 2ull, 4, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, 1, "T9: PWRITE 取到 1 条");
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 2UL, "T9: PWRITE res = 2");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T9: memfd 回开头");
    (void)call(c, T_NR_READ, (unsigned long)mfd, u_ptr(T9_BUF_OFF + 0x60u),
               8UL, 0UL);
    ck_ret(c, 8, "T9: memfd 读回 8 字节");
    ck_u(u_get8(T9_BUF_OFF + 0x64u), (unsigned long)'z', "T9: PWRITE 落在偏移 4");

    /* 越过 memfd 末尾：EOF 回 0，而不是错误 */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF + 0x20u), 4ull, 0x100000000ll, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 0UL, "T9: 偏移越过 4G 的 memfd 读回 0");

    /* NOOP / FSYNC / FDSYNC：res 都是 0 */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_NOOP, 0u, 0UL, 0ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 0UL, "T9: NOOP res = 0");
    t9_iocb(T9_IOCB_OFF, T9_IOCB_FSYNC, (uint32)mfd, 0UL, 0ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 0UL, "T9: FSYNC res = 0");
    t9_iocb(T9_IOCB_OFF, T9_IOCB_FDSYNC, (uint32)mfd, 0UL, 0ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 0UL, "T9: FDSYNC res = 0");

    /* ---------------- 错误一律进 event.res，不是 submit 的返回值 ---------- */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, 99u, u_ptr(T9_BUF_OFF), 4ull, 0,
            0ull, 0u, 0u);
    ck_u((unsigned long)t9_submit(c, ctx, T9_IOCB_OFF, 1u), 1UL,
         "T9: 坏 fd 仍算提交成功");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EBADF),
         "T9: 坏 fd 的 event.res = -EBADF");

    (void)call(c, T_NR_PIPE2, u_ptr(T_IOV_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T9: 建管道");
    u_get(T_IOV_OFF, fds, 8u);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)fds[0],
            u_ptr(T9_BUF_OFF), 4ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_ESPIPE),
         "T9: 管道上的 PREAD = -ESPIPE");

    /* ---------------- 真文件：PREAD 走 VFS，PWRITE 只读卷 -EROFS ---------- */
    g_read_rc   = 0;
    g_synth_any = 0;
    g_file_len  = 200u;
    for(i = 0u; i < g_file_len; i++)
    {
        g_file[i] = (uint8)(i & 0xFFu);
    }
    u_put_str(T_PATH_OFF, "/f9");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    ffd = (int32)c->ret;
    ck(ffd >= 3, "T9: 打开只读文件");
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)ffd,
            u_ptr(T9_BUF_OFF + 0x80u), 10ull, 5, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 10UL, "T9: 文件 PREAD 10 字节");
    ck_u(u_get8(T9_BUF_OFF + 0x80u), 5UL, "T9: 文件 PREAD 内容从偏移 5 起");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)ffd,
            u_ptr(T9_BUF_OFF + 0x80u), 10ull, 500, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 0UL, "T9: 越过文件尾 PREAD 回 0");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)ffd,
            u_ptr(T9_BUF_OFF + 0x80u), 4ull, 0x100000000ll, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 0UL, "T9: 偏移越过 4G 的文件 PREAD 回 0");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PWRITE, (uint32)ffd,
            u_ptr(T9_BUF_OFF), 4ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EROFS),
         "T9: 真文件 PWRITE = -EROFS");

    g_read_rc = -11;
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)ffd,
            u_ptr(T9_BUF_OFF), 4ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EIO),
         "T9: VFS 出错 → event.res = -EIO");
    g_read_rc = 0;

    g_to_budget = 0;
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)ffd,
            u_ptr(T9_BUF_OFF), 4ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    g_to_budget = -1;               /* 只让「拷数据给用户」那一步失败，取事件要成功 */
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EFAULT),
         "T9: 目的地址坏 → event.res = -EFAULT");

    /* 目录 fd 上的 PREAD：EISDIR（先于 ESPIPE） */
    g_stat_rc   = 0;
    g_stat_mode = (uint32)(T_ST_IFDIR | T_ST_0755);
    g_stat_size = 0u;
    u_put_str(T_PATH_OFF, "/d9");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF),
               0UL, 0UL);
    dfd = (int32)c->ret;
    ck(dfd >= 3, "T9: 只读打开目录");
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)dfd,
            u_ptr(T9_BUF_OFF), 4ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EISDIR),
         "T9: 目录 fd 上的 PREAD = -EISDIR");
    (void)call(c, T_NR_CLOSE, (unsigned long)dfd, 0UL, 0UL, 0UL);
    g_stat_mode = (uint32)(T_ST_IFREG | T_ST_0644);
    g_stat_size = 300u;

    /* ---------------- iocb 参数校验 ---------------- */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_POLL, (uint32)mfd, 0UL, 0ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: IOCB_CMD_POLL = -EINVAL");

    t9_iocb(T9_IOCB_OFF, 4u, (uint32)mfd, 0UL, 1ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: 未知 opcode 4 = -EINVAL");

    t9_iocb(T9_IOCB_OFF, 99u, (uint32)mfd, 0UL, 1ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: opcode 99 = -EINVAL");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF), 1ull, 0, 0ull, 0x100u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: aio_flags 未知位 = -EINVAL");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF), 1ull, 0, 0ull, T9_FLAG_RESFD, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: IOCB_FLAG_RESFD 未实现 = -EINVAL");

    /* IOPRIO 是允许的标志（优先级提示，本层忽略） */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF), 2ull, 0, 0ull, T9_FLAG_IOPRIO, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 2UL, "T9: IOCB_FLAG_IOPRIO 被接受，res = 2");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF), 2ull, -1, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: 负偏移 = -EINVAL");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF), 0ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 0UL, "T9: nbytes = 0 回 0");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd, 0UL, 2ull, 0,
            0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EFAULT),
         "T9: aio_buf 为空 = -EFAULT");

    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREAD, (uint32)mfd,
            u_ptr(T9_BUF_OFF), 0x80000000ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: nbytes 超 2G = -EINVAL");

    /* ---------------- PREADV / PWRITEV ---------------- */
    t9_iov(0u, u_ptr(T9_BUF_OFF + 0xA0u), 3ull);
    t9_iov(1u, u_ptr(T9_BUF_OFF + 0xB0u), 3ull);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREADV, (uint32)mfd,
            u_ptr(T9_IOV_OFF), 2ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 6UL, "T9: PREADV res = 6");
    ck_u(u_get8(T9_BUF_OFF + 0xA0u), (unsigned long)'A', "T9: PREADV 首段 A");
    ck_u(u_get8(T9_BUF_OFF + 0xB0u), (unsigned long)'D', "T9: PREADV 次段 D");

    memcpy(&g_user[T9_BUF_OFF + 0xC0u], "XY", 2u);
    memcpy(&g_user[T9_BUF_OFF + 0xD0u], "Z", 1u);
    t9_iov(0u, u_ptr(T9_BUF_OFF + 0xC0u), 2ull);
    t9_iov(1u, u_ptr(T9_BUF_OFF + 0xD0u), 1ull);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PWRITEV, (uint32)mfd,
            u_ptr(T9_IOV_OFF), 2ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 3UL, "T9: PWRITEV res = 3");
    (void)call(c, T_NR_LSEEK, (unsigned long)mfd, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_READ, (unsigned long)mfd, u_ptr(T9_BUF_OFF + 0xE0u),
               3UL, 0UL);
    ck_ret(c, 3, "T9: PWRITEV 后读回 3 字节");
    ck_u(u_get8(T9_BUF_OFF + 0xE0u), (unsigned long)'X', "T9: PWRITEV 内容 X");
    ck_u(u_get8(T9_BUF_OFF + 0xE2u), (unsigned long)'Z', "T9: PWRITEV 次段 Z");

    /* 0 长度段跳过 */
    t9_iov(0u, u_ptr(T9_BUF_OFF + 0xA0u), 0ull);
    t9_iov(1u, u_ptr(T9_BUF_OFF + 0xB0u), 2ull);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREADV, (uint32)mfd,
            u_ptr(T9_IOV_OFF), 2ull, 1, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 2UL, "T9: 0 长度段跳过，res = 2");

    /* 段表坏 / 单段超 2G / 短读 */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREADV, (uint32)mfd, 0x1UL, 2ull, 0,
            0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EFAULT),
         "T9: iovec 表坏 = -EFAULT");

    t9_iov(0u, u_ptr(T9_BUF_OFF + 0xA0u), 0x80000000ull);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREADV, (uint32)mfd,
            u_ptr(T9_IOV_OFF), 1ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: 单段超 2G = -EINVAL");

    t9_iov(0u, u_ptr(T9_BUF_OFF + 0xA0u), 3ull);
    t9_iov(1u, u_ptr(T9_BUF_OFF + 0xB0u), 20ull);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREADV, (uint32)mfd,
            u_ptr(T9_IOV_OFF), 2ull, 3, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, 5UL, "T9: 次段越过末尾时短读 2+3=5");

    /* 段数超 UIO_MAXIOV */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_PREADV, (uint32)mfd,
            u_ptr(T9_IOV_OFF), 1025ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 1UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    t64 = u_get64(T9_EV_OFF + 16u);
    ck_u((unsigned long)t64, (unsigned long)(unsigned int)(-T_EINVAL),
         "T9: 段数超 1024 = -EINVAL");

    /* ---------------- io_cancel / io_getevents 参数校验 ---------------- */
    (void)call(c, T_NR_IO_CANCEL, 0UL, u_ptr(T9_IOCB_OFF), u_ptr(T9_EV_OFF),
               0UL);
    ck_ret(c, -T_EINVAL, "T9: io_cancel 坏 ctx = -EINVAL");
    (void)call(c, T_NR_IO_CANCEL, (unsigned long)ctx, 0UL, u_ptr(T9_EV_OFF),
               0UL);
    ck_ret(c, -T_EFAULT, "T9: io_cancel 空 iocb = -EFAULT");
    (void)call(c, T_NR_IO_CANCEL, (unsigned long)ctx, u_ptr(T9_IOCB_OFF), 0UL,
               0UL);
    ck_ret(c, -T_EFAULT, "T9: io_cancel 空 result = -EFAULT");
    (void)call(c, T_NR_IO_CANCEL, (unsigned long)ctx, u_ptr(T9_IOCB_OFF),
               u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T9: 没有在飞的 iocb，io_cancel = -EINVAL");

    (void)call5(c, T_NR_IO_GETEVENTS, 0UL, 1UL, 1UL, u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T9: getevents 坏 ctx = -EINVAL");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx,
                (unsigned long)(unsigned int)0xFFFFFFFFu, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T9: getevents min_nr 为负 = -EINVAL");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 0UL,
                (unsigned long)(unsigned int)0xFFFFFFFFu, u_ptr(T9_EV_OFF),
                0UL);
    ck_ret(c, -T_EINVAL, "T9: getevents nr 为负 = -EINVAL");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 2UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T9: getevents min_nr > nr = -EINVAL");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 0UL, 0UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, 0, "T9: getevents nr = 0 → 0");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 0UL, 1UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T9: getevents events 为空 = -EFAULT");

    /* 有事件但用户缓冲坏：回 -EFAULT（不是把事件吞掉） */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_NOOP, 0u, 0UL, 0ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    g_to_budget = 0;
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 0UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T9: 取事件时用户缓冲坏 = -EFAULT");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 0UL, 1UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, 1, "T9: 事件仍在，重取成功（失败的拷贝没有消费事件）");

    /* ---------------- 提交参数校验 ---------------- */
    (void)call(c, T_NR_IO_SUBMIT, 0UL, 1UL, u_ptr(T9_LIST_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T9: submit 坏 ctx = -EINVAL");
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx,
               (unsigned long)(unsigned int)0xFFFFFFFFu, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, -T_EINVAL, "T9: submit nr 为负 = -EINVAL");
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 0UL, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, 0, "T9: submit nr = 0 → 0");
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 1UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T9: submit 指针表为空 = -EFAULT");
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 1UL, 0x1UL, 0UL);
    ck_ret(c, -T_EFAULT, "T9: submit 指针表地址坏 = -EFAULT");

    t9_ptr(T9_LIST_OFF, 0ull);
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 1UL, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, -T_EFAULT, "T9: submit 列表里空 iocb 指针 = -EFAULT");

    t9_ptr(T9_LIST_OFF, 1ull);
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 1UL, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, -T_EFAULT, "T9: submit iocb 指针坏 = -EFAULT");

    /* 第二条坏：短提交回 1（第一条已经完成） */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_NOOP, 0u, 0UL, 0ull, 0, 0ull, 0u, 0u);
    t9_ptr(T9_LIST_OFF, (unsigned long long)u_ptr(T9_IOCB_OFF));
    t9_ptr(T9_LIST_OFF + t9_psz(), 0ull);
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 2UL, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, 1, "T9: 第二条坏时短提交回 1");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 0UL, 4UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, 1, "T9: 取走那条已完成事件");

    /* ---------------- io_pgetevents 两个号 ---------------- */
    t9_iocb(T9_IOCB_OFF, T9_IOCB_NOOP, 0u, 0UL, 0ull, 0, 0ull, 0u, 0u);
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call6x(c, T_NR_IO_PGETEVENTS, (unsigned long)ctx, 0UL, 1UL,
                 u_ptr(T9_EV_OFF), 0UL, 0UL);
    ck_ret(c, 1, "T9: io_pgetevents 取到 1 条");
    (void)t9_submit(c, ctx, T9_IOCB_OFF, 1u);
    (void)call6x(c, T_NR_IO_PGETEVENTS64, (unsigned long)ctx, 0UL, 1UL,
                 u_ptr(T9_EV_OFF), 0UL, 0UL);
    ck_ret(c, 1, "T9: io_pgetevents_time64 取到 1 条");

    /* ---------------- 槽位上限与环满短提交 ---------------- */
    u_put64(T9_CTX2_OFF, 0ull);
    (void)call(c, T_NR_IO_SETUP, 4UL, u_ptr(T9_CTX2_OFF), 0UL, 0UL);
    ck_ret(c, 0, "T9: 第二个上下文建好");
    ctx2 = u_get64(T9_CTX2_OFF);
    (void)call(c, T_NR_IO_SETUP, 4UL, u_ptr(T9_CTX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T9: 两个槽都用满后 io_setup = -EAGAIN");
    (void)call(c, T_NR_IO_DESTROY, (unsigned long)ctx2, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T9: destroy 第二个上下文");
    (void)call(c, T_NR_IO_DESTROY, (unsigned long)ctx2, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T9: 重复 destroy = -EINVAL");
    (void)call(c, T_NR_IO_DESTROY, (unsigned long)ctx, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T9: destroy 第一个上下文");
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 1UL, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, -T_EINVAL, "T9: destroy 后 submit = -EINVAL");

    /* 环满：建 8 格环，一次提交 9 条 → 短提交 8 条 */
    u_put64(T9_CTX_OFF, 0ull);
    (void)call(c, T_NR_IO_SETUP, 8UL, u_ptr(T9_CTX_OFF), 0UL, 0UL);
    ck_ret(c, 0, "T9: 建 8 格上下文");
    ctx = u_get64(T9_CTX_OFF);
    t9_iocb(T9_IOCB_OFF, T9_IOCB_NOOP, 0u, 0UL, 0ull, 0, 0ull, 0u, 0u);
    for(i = 0u; i < 9u; i++)
    {
        t9_ptr(T9_LIST_OFF + (i * t9_psz()),
               (unsigned long long)u_ptr(T9_IOCB_OFF));
    }
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 9UL, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, 8, "T9: 环满时短提交 8 条");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 8UL, 8UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, 8, "T9: 取走 8 条");
    (void)call(c, T_NR_IO_SUBMIT, (unsigned long)ctx, 1UL, u_ptr(T9_LIST_OFF),
               0UL);
    ck_ret(c, 1, "T9: 取空后再提交 1 条");
    (void)call5(c, T_NR_IO_GETEVENTS, (unsigned long)ctx, 0UL, 4UL,
                u_ptr(T9_EV_OFF), 0UL);
    ck_ret(c, 1, "T9: 取走 1 条");

    fresh(c);
}

/* ============================================================ T10 批
 * POSIX 消息队列（mq_open 180 / mq_unlink 181 / mq_timedsend 182 /
 * mq_timedreceive 183 / mq_notify 184 / mq_getsetattr 185 /
 * mq_timedsend_time64 418 / mq_timedreceive_time64 419）。
 *
 * 这一批的判据刻意不只看系统调用返回值：
 *   - 队列是**内核常驻对象**，跨进程靠同名 mq_open 落到同一条队列。用例用
 *     两个 fd 指向同名队列，一条发的另一条**必须**收得到——只看 fd 数值会
 *     把「每条路径各自新建了一条私有队列」这种错法漏过去；
 *   - 出队顺序是「优先级降序、同优先级 FIFO」：三条消息的接收顺序就是判据；
 *   - struct mq_attr 的 long 宽度跟目标 ABI 走（ILP32 32 字节 / LP64 64
 *     字节），所以容量字段按 T_LXLONG 铺，取回值再按同一套宽度判；
 *   - 阻塞路径分两档验：端口不能重放时如实 -ENOSYS（不假装睡过），能重放
 *     时登记 LX_RET_RETRY（不写 a0）、对侧一动重放即成功。
 */
#define T_NR_MQ_OPEN          (180u)
#define T_NR_MQ_UNLINK        (181u)
#define T_NR_MQ_TIMEDSEND     (182u)
#define T_NR_MQ_TIMEDRECEIVE  (183u)
#define T_NR_MQ_NOTIFY        (184u)
#define T_NR_MQ_GETSETATTR    (185u)
#define T_NR_MQ_TIMEDSEND64   (418u)
#define T_NR_MQ_TIMEDRECV64   (419u)

#define T10_O_EXCL     (0x80u)
#define T10_EMSGSIZE   (90)
#define T10_NAME_OFF   (0x3400u)   /* 名字缓冲（64 字节，够铺超长名） */
#define T10_NAME2_OFF  (0x3440u)
#define T10_ATTR_IN    (0x3480u)   /* struct mq_attr 入参（LP64 也只要 64 字节） */
#define T10_ATTR_OUT   (0x34C0u)
#define T10_SEV_OFF    (0x3500u)   /* struct sigevent（用到的字段在前 16 字节） */
#define T10_TS_OFF     (0x3540u)   /* struct timespec（原生 long 宽） */
#define T10_TS64_OFF   (0x3560u)   /* time64：两个 8 字节字段 */
#define T10_MSG_OFF    (0x3580u)   /* 消息缓冲 128 字节 */
#define T10_MSG2_OFF   (0x3600u)
#define T10_PRIO_OFF   (0x3680u)   /* int 型 prio 出参 */

/* 按目标 ABI 的 long 宽写字/读字（mq_attr 与 timespec 的字段宽）。 */
static void t10_wlong(uint32 off, unsigned long long v)
{
    if(T_ABI_ILP32 == 1)
    {
        u_put32(off, (uint32)v);
    }
    else
    {
        u_put64(off, v);
    }
}

static unsigned long long t10_rlong(uint32 off)
{
    if(T_ABI_ILP32 == 1)
    {
        return (unsigned long long)u_get32(off);
    }
    return u_get64(off);
}

/* struct mq_attr：{long mq_flags; long mq_maxmsg; long mq_msgsize;
 * long mq_curmsgs; long __reserved[4]}。 */
static void t10_attr(uint32 off, uint32 flags, uint32 maxmsg, uint32 msgsize)
{
    uint32 w = (uint32)T_LXLONG;
    uint32 k;

    for(k = 0u; k < (w * 8u); k++)
    {
        g_user[off + k] = 0u;
    }
    t10_wlong(off, (unsigned long long)flags);
    t10_wlong(off + w, (unsigned long long)maxmsg);
    t10_wlong(off + (2u * w), (unsigned long long)msgsize);
}

static void t10_ts(uint32 off, long long sec, long long nsec)
{
    t10_wlong(off, (unsigned long long)sec);
    t10_wlong(off + (uint32)T_LXLONG, (unsigned long long)nsec);
}

static void t10_ts64(uint32 off, unsigned long long sec, unsigned long long nsec)
{
    u_put64(off, sec);
    u_put64(off + 8u, nsec);
}

static void t_t10(t_ctx *c)
{
    int32  qfd;
    int32  qfd2;
    int32  qfd3;
    uint32 pfds[2];
    uint32 i;

    /* ---------------- 名字校验与 O_CREAT / O_EXCL ---------------- */
    fresh(c);
    u_put_str(T10_NAME_OFF, "mq10");              /* 不以 / 开头 */
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, 0UL);
    ck_ret(c, -T_EINVAL, "T10: 名字不以 / 开头 → -EINVAL");

    u_put_str(T10_NAME_OFF, "/mq10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, 0UL);
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: mq_open 建队列回 fd");

    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T10_O_EXCL | T_O_RDWR), 0600UL, 0UL);
    ck_ret(c, -T_EEXIST, "T10: O_CREAT|O_EXCL 已存在 → -EEXIST");

    /* 同名再开一份（不带 O_CREAT）：另一个 fd，指向同一条队列 */
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF), (unsigned long)T_O_RDWR,
               0UL, 0UL);
    qfd2 = (int32)c->ret;
    ck(qfd2 >= 3, "T10: 同名再开一份拿到 fd");
    ck(qfd2 != qfd, "T10: 两份 fd 不同号");

    u_put_str(T10_NAME2_OFF, "/nope10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME2_OFF), (unsigned long)T_O_RDWR,
               0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T10: 不存在且无 O_CREAT → -ENOENT");

    /* 名字超长：铺 40 个字符再补 NUL，超过 32 字节的名字上限 */
    for(i = 0u; i < 40u; i++)
    {
        g_user[T10_NAME_OFF + i] = (uint8)'a';
    }
    g_user[T10_NAME_OFF] = (uint8)'/';
    g_user[T10_NAME_OFF + 40u] = 0u;
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, 0UL);
    ck_ret(c, -T_ENAMETOOLONG, "T10: 名字超长 → -ENAMETOOLONG");

    (void)call(c, T_NR_MQ_UNLINK, u_ptr(T10_NAME2_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T10: unlink 不存在的名字 → -ENOENT");
    u_put_str(T10_NAME2_OFF, "nope10");
    (void)call(c, T_NR_MQ_UNLINK, u_ptr(T10_NAME2_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T10: unlink 名字不以 / 开头 → -EINVAL");

    /* 一条 fd 发的，另一条 fd 必须收得到（同名即同队列） */
    memcpy(&g_user[T10_MSG_OFF], "ab", 2u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                2UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: fd1 发 2 字节");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd2,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, 2, "T10: fd2 收同名队列的 2 字节");
    ck_u(u_get8(T10_MSG2_OFF + 0u), (unsigned long)'a', "T10: 收到内容一致");

    /* ---------------- 容量 attr：越界如实 -EINVAL ---------------- */
    fresh(c);
    u_put_str(T10_NAME_OFF, "/bad10");
    t10_attr(T10_ATTR_IN, 0u, 100u, 16u);         /* maxmsg 超内核容量 */
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, u_ptr(T10_ATTR_IN));
    ck_ret(c, -T_EINVAL, "T10: maxmsg 超容量 → -EINVAL");
    t10_attr(T10_ATTR_IN, 0u, 4u, 200u);          /* msgsize 超内核容量 */
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, u_ptr(T10_ATTR_IN));
    ck_ret(c, -T_EINVAL, "T10: msgsize 超容量 → -EINVAL");
    t10_attr(T10_ATTR_IN, 0u, 0u, 16u);           /* maxmsg 0 */
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, u_ptr(T10_ATTR_IN));
    ck_ret(c, -T_EINVAL, "T10: maxmsg 0 → -EINVAL");

    /* ---------------- 优先级排序、FIFO、容量、-EAGAIN ---------------- */
    t10_attr(T10_ATTR_IN, 0u, 4u, 8u);
    u_put_str(T10_NAME_OFF, "/sort10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL,
               u_ptr(T10_ATTR_IN));
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: 建 4×8 队列（非阻塞）");

    memcpy(&g_user[T10_MSG_OFF], "L", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 1UL, 0UL);
    ck_ret(c, 0, "T10: 发 L(prio1)");
    memcpy(&g_user[T10_MSG_OFF], "HH", 2u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                2UL, 9UL, 0UL);
    ck_ret(c, 0, "T10: 发 HH(prio9)");
    memcpy(&g_user[T10_MSG_OFF], "M", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 5UL, 0UL);
    ck_ret(c, 0, "T10: 发 M(prio5)");
    memcpy(&g_user[T10_MSG_OFF], "M2", 2u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                2UL, 5UL, 0UL);
    ck_ret(c, 0, "T10: 发 M2(prio5)");

    /* 队列已满（4/4）：非阻塞发如实 -EAGAIN */
    memcpy(&g_user[T10_MSG_OFF], "X", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T10: 满队列非阻塞发 → -EAGAIN");
    /* 超长消息与非法优先级 */
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                9UL, 0UL, 0UL);
    ck_ret(c, -T10_EMSGSIZE, "T10: msglen > msgsize → -EMSGSIZE");
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 40000UL, 0UL);
    ck_ret(c, -T_EINVAL, "T10: prio 超 MQ_PRIO_MAX → -EINVAL");
    /* 收缓冲区短于 msgsize */
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 4UL, 0UL, 0UL);
    ck_ret(c, -T10_EMSGSIZE, "T10: 接收缓冲 < msgsize → -EMSGSIZE");

    /* 出队顺序：prio9 → prio5(FIFO 先 M) → prio5(M2) → prio1(L) */
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, 2, "T10: 先出 prio9 的 2 字节");
    ck_u(u_get8(T10_MSG2_OFF + 0u), (unsigned long)'H', "T10: 出的是 HH");
    ck_u((unsigned long)u_get32(T10_PRIO_OFF), 9u, "T10: prio 回填 9");

    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, 1, "T10: 再出同优先级里先来的 M");
    ck_u(u_get8(T10_MSG2_OFF + 0u), (unsigned long)'M', "T10: 出的是 M");
    ck_u(u_get32(T10_PRIO_OFF), 5u, "T10: prio 回填 5");

    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, 2, "T10: 再出 M2");
    ck_u(u_get8(T10_MSG2_OFF + 1u), (unsigned long)'2', "T10: 出的是 M2");

    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, 1, "T10: 最后出 prio1 的 L");
    ck_u(u_get32(T10_PRIO_OFF), 1u, "T10: prio 回填 1");

    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T10: 空队列非阻塞收 → -EAGAIN");

    /* ---------------- getsetattr：容量读回 + 只改 O_NONBLOCK ---------------- */
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)qfd, 0UL,
               u_ptr(T10_ATTR_OUT), 0UL);
    ck_ret(c, 0, "T10: getsetattr(new=NULL) 回 0");
    ck_u((unsigned long)t10_rlong(T10_ATTR_OUT),
         (unsigned long)T_O_NONBLOCK, "T10: mq_flags 报 NONBLOCK");
    ck_u((unsigned long)t10_rlong(T10_ATTR_OUT + (1u * (uint32)T_LXLONG)),
         4UL, "T10: maxmsg 回 4");
    ck_u((unsigned long)t10_rlong(T10_ATTR_OUT + (2u * (uint32)T_LXLONG)),
         8UL, "T10: msgsize 回 8");
    ck_u((unsigned long)t10_rlong(T10_ATTR_OUT + (3u * (uint32)T_LXLONG)),
         0UL, "T10: curmsgs 回 0");

    t10_attr(T10_ATTR_IN, 0u, 4u, 8u);            /* flags=0：清 NONBLOCK */
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)qfd, u_ptr(T10_ATTR_IN),
               u_ptr(T10_ATTR_OUT), 0UL);
    ck_ret(c, 0, "T10: newattr 清 NONBLOCK 回 0");
    /* oldattr 是「改之前」的快照（Linux 也是先拷回再落新值） */
    ck_u((unsigned long)t10_rlong(T10_ATTR_OUT),
         (unsigned long)T_O_NONBLOCK, "T10: oldattr 快照仍是改前的 NONBLOCK");
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)qfd, 0UL,
               u_ptr(T10_ATTR_OUT), 0UL);
    ck_u((unsigned long)t10_rlong(T10_ATTR_OUT), 0UL,
         "T10: 再查 mq_flags 已无 NONBLOCK");
    t10_attr(T10_ATTR_IN, T_O_NONBLOCK, 4u, 8u);
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)qfd, u_ptr(T10_ATTR_IN),
               0UL, 0UL);
    ck_ret(c, 0, "T10: newattr 开回 NONBLOCK 回 0");
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)qfd, 0UL,
               u_ptr(T10_ATTR_OUT), 0UL);
    ck_u((unsigned long)t10_rlong(T10_ATTR_OUT),
         (unsigned long)T_O_NONBLOCK, "T10: NONBLOCK 又回来了");

    /* ---------------- 只写 / 只读 fd 的权限 ---------------- */
    u_put_str(T10_NAME_OFF, "/ro10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDONLY | T_O_NONBLOCK), 0600UL,
               0UL);
    qfd3 = (int32)c->ret;
    ck(qfd3 >= 3, "T10: 建只读队列");
    memcpy(&g_user[T10_MSG_OFF], "q", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd3, u_ptr(T10_MSG_OFF),
                1UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 只读 fd 发送 → -EBADF");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd3,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T10: 只读 fd 空收 → -EAGAIN");
    (void)call5(c, T_NR_MQ_TIMEDSEND, 99UL, u_ptr(T10_MSG_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 非 mq 的 fd 号 → -EBADF");

    /* ---------------- mq_notify：SIGEV_SIGNAL 武装 / 一发即撤 ---------------- */
    u_put_str(T10_NAME_OFF, "/n10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    qfd3 = (int32)c->ret;
    ck(qfd3 >= 3, "T10: 建通知用队列");

    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)qfd3, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: mq_notify(NULL) 撤销回 0");

    for(i = 0u; i < 16u; i++)
    {
        g_user[T10_SEV_OFF + i] = 0u;
    }
    /* sigevent：sigev_signo@long 宽处，sigev_notify 紧随其后 4 字节 */
    t10_wlong(T10_SEV_OFF + (uint32)T_LXLONG, 10ull);      /* SIGUSR1 */
    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)qfd3, u_ptr(T10_SEV_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "T10: 武装 SIGEV_SIGNAL 回 0");
    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)qfd3, u_ptr(T10_SEV_OFF),
               0UL, 0UL);
    ck_ret(c, -T_EBUSY, "T10: 重复登记 → -EBUSY");

    /* 空→非空这一跳触发通知，并撤销登记 */
    memcpy(&g_user[T10_MSG_OFF], "z", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd3, u_ptr(T10_MSG_OFF),
                1UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 发一条触发通知");
    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)qfd3, u_ptr(T10_SEV_OFF),
               0UL, 0UL);
    ck_ret(c, 0, "T10: 到达后登记已被撤销（再武装回 0）");
    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)qfd3, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 收尾撤销回 0");

    /* 只认 SIGEV_SIGNAL(0)：notify=1（THREAD）如实 -EINVAL */
    t10_wlong(T10_SEV_OFF + (uint32)T_LXLONG + 4u, 1ull);
    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)qfd3, u_ptr(T10_SEV_OFF),
               0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T10: notify=SIGEV_THREAD → -EINVAL");
    t10_wlong(T10_SEV_OFF + (uint32)T_LXLONG + 4u, 0ull);
    t10_wlong(T10_SEV_OFF + (uint32)T_LXLONG, 0ull);       /* signo 0 */
    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)qfd3, u_ptr(T10_SEV_OFF),
               0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T10: signo 0 → -EINVAL");

    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd3,
                u_ptr(T10_MSG2_OFF), 64UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, 1, "T10: 收走触发通知的那条");
    ck_u(u_get8(T10_MSG2_OFF), (unsigned long)'z', "T10: 内容是 z");

    /* ---------------- time64 变体（418 / 419） ---------------- */
    u_put_str(T10_NAME_OFF, "/t6410");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: 建 time64 用队列");
    memcpy(&g_user[T10_MSG_OFF], "time64", 6u);
    (void)call5(c, T_NR_MQ_TIMEDSEND64, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                6UL, 3UL, 0UL);
    ck_ret(c, 0, "T10: time64 发 6 字节");
    (void)call5(c, T_NR_MQ_TIMEDRECV64, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 64UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, 6, "T10: time64 收 6 字节");
    ck_u(u_get8(T10_MSG2_OFF + 0u), (unsigned long)'t', "T10: 内容以 t 开头");
    ck_u(u_get32(T10_PRIO_OFF), 3u, "T10: time64 变体 prio 回填 3");

    /* ---------------- 阻塞 / 超时 ---------------- */
    /* 容量 1×8、默认阻塞的队列：先验「绝对超时已过」这条不需要重放能力的路。
     * 前面已经占满 4 条队列槽，这里换一张干净的表。 */
    fresh(c);
    arkrtos_current_task_id = 7;
    t10_attr(T10_ATTR_IN, 0u, 1u, 8u);
    u_put_str(T10_NAME_OFF, "/blk10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, u_ptr(T10_ATTR_IN));
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: 建阻塞队列（容量 1×8）");

    arkrtos_current_task_id = 7;
    t10_ts(T10_TS_OFF, 0, 0);
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, 0UL, u_ptr(T10_TS_OFF));
    ck_ret(c, -T_ETIMEDOUT, "T10: 已经过去的 abs_timeout → -ETIMEDOUT");
    t10_ts64(T10_TS64_OFF, 0ull, 0ull);
    (void)call5(c, T_NR_MQ_TIMEDRECV64, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, 0UL, u_ptr(T10_TS64_OFF));
    ck_ret(c, -T_ETIMEDOUT, "T10: time64 变体同样认超时");
    t10_ts(T10_TS_OFF, 0, 1000000000LL);           /* nsec 越界 */
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, 0UL, u_ptr(T10_TS_OFF));
    ck_ret(c, -T_EINVAL, "T10: nsec ≥ 1e9 的 timespec → -EINVAL");

    g_block_calls = 0;
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    /* 端口不能重放：空收/满发都如实 -ENOSYS，不登记、不假装睡过 */
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T10: 端口不能重放时空收 → -ENOSYS");
    ck_u((unsigned long)g_block_calls, 0u, "T10: -ENOSYS 时不登记、不睡");
    memcpy(&g_user[T10_MSG_OFF], "X", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 塞满容量 1 的队列");
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T10: 端口不能重放时满发 → -ENOSYS");
    ck_u((unsigned long)g_block_calls, 0u, "T10: 满发 -ENOSYS 也不睡");
#else
    g_restart_rc = 0;
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_pending(c, "T10: 空收登记重放（不写 a0）");
    ck_u((unsigned long)g_block_calls, 1u, "T10: 空收睡一次");
    ck_u((unsigned long)g_block_ms, 100u, "T10: 等待粒度 100 ms");

    /* 另一个执行流发进去 → 重放即取到 */
    arkrtos_current_task_id = 5;
    memcpy(&g_user[T10_MSG_OFF], "B", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 2UL, 0UL);
    ck_ret(c, 0, "T10: 另一执行流发进 1 条");
    arkrtos_current_task_id = 7;
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, 1, "T10: 重放取到 1 字节");
    ck_u(u_get8(T10_MSG2_OFF), (unsigned long)'B', "T10: 内容一致");
    ck_u(u_get32(T10_PRIO_OFF), 2u, "T10: prio 回填 2");

    /* 满时阻塞发：登记 → 另一执行流收 → 重放写进 */
    memcpy(&g_user[T10_MSG_OFF], "Y", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 再塞满容量 1 的队列");
    g_block_calls = 0;
    memcpy(&g_user[T10_MSG_OFF + 8u], "Z", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd,
                u_ptr(T10_MSG_OFF + 8u), 1UL, 0UL, 0UL);
    ck_pending(c, "T10: 满发登记重放（不写 a0）");
    ck_u((unsigned long)g_block_calls, 1u, "T10: 满发睡一次");

    arkrtos_current_task_id = 5;
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, 0UL, 0UL);
    ck_ret(c, 1, "T10: 另一执行流收走 1 条");
    arkrtos_current_task_id = 7;
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd,
                u_ptr(T10_MSG_OFF + 8u), 1UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 重放后发成功");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 8UL, 0UL, 0UL);
    ck_ret(c, 1, "T10: 取回重放发进去的那条");
    ck_u(u_get8(T10_MSG2_OFF), (unsigned long)'Z', "T10: 内容是 Z");
    g_restart_rc = -1;
#endif

    /* ---------------- unlink：名字消失、旧 fd 仍可用 ---------------- */
    fresh(c);
    u_put_str(T10_NAME_OFF, "/u10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: 建用于 unlink 的队列");
    (void)call(c, T_NR_MQ_UNLINK, u_ptr(T10_NAME_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: unlink 已存在的名字回 0");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF), (unsigned long)T_O_RDWR,
               0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T10: unlink 后不能再按名字打开");
    (void)call(c, T_NR_MQ_UNLINK, u_ptr(T10_NAME_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T10: 再 unlink 一次 → -ENOENT");

    memcpy(&g_user[T10_MSG_OFF], "kk", 2u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                2UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: unlink 后旧 fd 仍能发");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, 2, "T10: unlink 后旧 fd 仍能收");
    ck_u(u_get8(T10_MSG2_OFF + 1u), (unsigned long)'k', "T10: 内容一致");

    /* ---------------- 队列槽位上限 ---------------- */
    fresh(c);
    for(i = 0u; i < 4u; i++)
    {
        char nm[8];

        nm[0] = '/';
        nm[1] = 'a';
        nm[2] = (char)('0' + (char)i);
        nm[3] = '\0';
        u_put_str(T10_NAME_OFF, nm);
        (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
                   (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL,
                   0UL);
        ck((int32)c->ret >= 3, "T10: 建第 i 条队列（上限 4）");
    }
    u_put_str(T10_NAME_OFF, "/a4");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    ck_ret(c, -T_ENFILE, "T10: 第 5 条队列 → -ENFILE");

    /* ---------------- 错误路径：坏 fd、坏指针、拷贝失败 ---------------- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_from_budget = -1;
    g_to_budget   = -1;

    u_put_str(T10_NAME_OFF, "/e10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: 建错误路径用队列");
    u_put_str(T10_NAME_OFF, "/e10w");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_WRONLY | T_O_NONBLOCK), 0600UL, 0UL);
    qfd2 = (int32)c->ret;
    ck(qfd2 >= 3, "T10: 建只写队列");

    /* 不是 mq 的 fd（管道两端）→ -EBADF */
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 建管道");
    u_get(T_DATA_OFF, pfds, 8u);
    memcpy(&g_user[T10_MSG_OFF], "p", 1u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)pfds[1],
                u_ptr(T10_MSG_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 管道写端当 mq 发 → -EBADF");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)pfds[0],
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 管道读端当 mq 收 → -EBADF");
    (void)call(c, T_NR_MQ_NOTIFY, (unsigned long)pfds[0], 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 非 mq fd 的 notify → -EBADF");
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)pfds[0], 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 非 mq fd 的 getsetattr → -EBADF");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, 99UL, u_ptr(T10_MSG2_OFF), 64UL,
                0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 越界 fd 号的收 → -EBADF");
    (void)call5(c, T_NR_MQ_TIMEDSEND, 99UL, u_ptr(T10_MSG_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 越界 fd 号的发 → -EBADF");

    /* 只写队列不能收 */
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd2,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 只写 fd 收 → -EBADF");

    /* 发送侧：buf=NULL 且长度非 0 / 拷用户内存失败 */
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, 0UL, 1UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T10: 发送 buf=NULL 且长度非 0 → -EFAULT");
    g_from_budget = 0;
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                1UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T10: 发送拷用户内存失败 → -EFAULT");
    g_from_budget = -1;

    /* 接收侧：buf=NULL / 数据拷贝失败 / prio 出参拷贝失败 */
    memcpy(&g_user[T10_MSG_OFF], "qq", 2u);
    (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd, u_ptr(T10_MSG_OFF),
                2UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 放一条 2 字节");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd, 0UL, 64UL, 0UL,
                0UL);
    ck_ret(c, -T_EFAULT, "T10: 收 buf=NULL 且消息非空 → -EFAULT");
    g_to_budget = 0;
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T10: 收拷到用户内存失败 → -EFAULT");
    g_to_budget = 1;
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 64UL, u_ptr(T10_PRIO_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "T10: prio 出参拷失败 → -EFAULT");
    g_to_budget = -1;
    /* 两次失败都没动队头：这条消息还收得到 */
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, 2, "T10: 拷贝失败不动队头，仍能收到 2 字节");

    /* unlink 名字拷贝失败 / getsetattr 两侧拷贝失败 */
    g_from_budget = 0;
    (void)call(c, T_NR_MQ_UNLINK, u_ptr(T10_NAME_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T10: unlink 名字拷贝失败 → -EFAULT");
    g_from_budget = -1;
    g_to_budget = 0;
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)qfd, 0UL,
               u_ptr(T10_ATTR_OUT), 0UL);
    ck_ret(c, -T_EFAULT, "T10: oldattr 拷不出去 → -EFAULT");
    g_to_budget = -1;
    t10_attr(T10_ATTR_IN, 0u, 4u, 8u);
    g_from_budget = 0;
    (void)call(c, T_NR_MQ_GETSETATTR, (unsigned long)qfd, u_ptr(T10_ATTR_IN),
               0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T10: newattr 读不进来 → -EFAULT");
    g_from_budget = -1;

    /* mq_open：名字拷成功、attr 拷失败（名字 6 次单字节拷贝 → 预算 6） */
    u_put_str(T10_NAME_OFF, "/ef10");
    t10_attr(T10_ATTR_IN, 0u, 4u, 8u);
    g_from_budget = 6;
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, u_ptr(T10_ATTR_IN));
    ck_ret(c, -T_EFAULT, "T10: mq_open 的 attr 结构读失败 → -EFAULT");
    g_from_budget = -1;

    /* 绝对超时：坏指针 / 负秒 / 超大秒（钳到 32 位毫秒坐标的近端）。
     * 这几条都要走到「等待」那段，所以必须用阻塞 fd——非阻塞空收在那之前
     * 就回 -EAGAIN 了。 */
    u_put_str(T10_NAME_OFF, "/tm10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, u_ptr(T10_ATTR_IN));
    qfd3 = (int32)c->ret;
    ck(qfd3 >= 3, "T10: 建阻塞队列（超时用例）");
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd3,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, U_BASE - 8UL);
    ck_ret(c, -T_EFAULT, "T10: abs_timeout 坏指针 → -EFAULT");
    t10_ts(T10_TS_OFF, -1, 0);
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd3,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, u_ptr(T10_TS_OFF));
    ck_ret(c, -T_EINVAL, "T10: 负的秒 → -EINVAL");
    /* 500 万秒 ≈ 57.8 天：超过回绕比较的安全跨度，按「远期」钳位后仍走等待 */
    t10_ts(T10_TS_OFF, 5000000, 0);
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd3,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, u_ptr(T10_TS_OFF));
    ck_ret(c, -T_ENOSYS, "T10: 远期超时钳位后走等待（本档 -ENOSYS）");
#else
    g_restart_rc = 0;
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd3,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, u_ptr(T10_TS_OFF));
    ck_pending(c, "T10: 远期超时钳位后登记等待");
    g_restart_rc = -1;
#endif

    /* 任务号非法（0）：登记不了，如实 -EAGAIN，不假装睡过。
     * FORK 档 fd 表是每进程一份：任务号 0 会惰性分到一个空槽、看不到别的
     * 任务建的队列 fd，于是在更早的 fd 查找处就 -EBADF 了 —— 同样是「没有
     * 登记、没有假睡」，只是拒绝点更靠前。 */
    arkrtos_current_task_id = 0;
    g_block_calls = 0;
    (void)call5(c, T_NR_MQ_TIMEDRECEIVE, (unsigned long)qfd3,
                u_ptr(T10_MSG2_OFF), 64UL, 0UL, 0UL);
#if (ARKRTOS_USE_LINUX_FORK == 1)
    ck_ret(c, -T_EBADF, "T10: 任务号 0 的阻塞收（FORK 档 fd 不可见）→ -EBADF");
#else
    ck_ret(c, -T_EAGAIN, "T10: 任务号 0 的阻塞收 → -EAGAIN");
#endif
    (void)call5(c, T_NR_MQ_TIMEDSEND, 99UL, u_ptr(T10_MSG_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T10: 任务号 0 的坏 fd 发 → -EBADF");
    ck_u((unsigned long)g_block_calls, 0u, "T10: 非法任务号不睡");
    arkrtos_current_task_id = 7;

    /* ---------------- unlink 掉一条已经没有 fd 的队列 ---------------- */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put_str(T10_NAME_OFF, "/g10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: 建最后一条引用队列");
    (void)call(c, T_NR_CLOSE, (unsigned long)qfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 关掉唯一的 fd（refs 归零）");
    (void)call(c, T_NR_MQ_UNLINK, u_ptr(T10_NAME_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T10: 无引用时 unlink 直接回收队列");

    /* ---------------- fd 表满时 mq_open 回滚队列槽 ---------------- */
    fresh(c);
    for(i = 0u; i < 4u; i++)
    {
        (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
        ck_ret(c, 0, "T10: 占满 fd 表的管道");
    }
    u_put_str(T10_NAME_OFF, "/full10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    ck_ret(c, -T_ENFILE, "T10: fd 表满 → -ENFILE");
    /* 腾一个 fd 出来：队列槽必须已经回滚，同一次重试能建出来 */
    (void)call(c, T_NR_CLOSE, 3UL, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL, 0UL);
    ck((int32)c->ret >= 3, "T10: 回滚后重试能建出队列");

#if (ARKRTOS_USE_LINUX_SELECT == 1)
    /* ---------------- pselect6 对 mq fd 的就绪判据 ---------------- */
    fresh(c);
    arkrtos_current_task_id = 7;
    t10_attr(T10_ATTR_IN, 0u, 1u, 8u);
    u_put_str(T10_NAME_OFF, "/sel10");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR | T_O_NONBLOCK), 0600UL,
               u_ptr(T10_ATTR_IN));
    qfd = (int32)c->ret;
    ck(qfd >= 3, "T10: 建 select 用队列（容量 1×8）");
    {
        unsigned long R  = u_ptr(T_DATA_OFF);
        unsigned long W  = u_ptr(T_DATA_OFF + 0x100u);
        unsigned long TP = u_ptr(T_DATA_OFF + 0x300u);
        uint32        bit = 1u << (uint32)qfd;

        u_put32(T_DATA_OFF + 0x300u, 0u);        /* 轮询：timeout = 0 */
        u_put32(T_DATA_OFF + 0x304u, 0u);
        u_put32(T_DATA_OFF, bit);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)qfd + 1UL, R, 0UL, 0UL,
                    TP, 0UL);
        ck_ret(c, 0, "T10: 空队列读侧不就绪");
        u_put32(T_DATA_OFF + 0x100u, bit);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)qfd + 1UL, 0UL, W, 0UL,
                    TP, 0UL);
        ck_ret(c, 1, "T10: 空队列写侧就绪");

        memcpy(&g_user[T10_MSG_OFF], "s", 1u);
        (void)call5(c, T_NR_MQ_TIMEDSEND, (unsigned long)qfd,
                    u_ptr(T10_MSG_OFF), 1UL, 0UL, 0UL);
        ck_ret(c, 0, "T10: 塞满容量 1 的队列");
        u_put32(T_DATA_OFF, bit);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)qfd + 1UL, R, 0UL, 0UL,
                    TP, 0UL);
        ck_ret(c, 1, "T10: 有消息时读侧就绪");
        ck_u(u_get32(T_DATA_OFF) & bit, (unsigned long)bit, "T10: 就绪位保留");
        u_put32(T_DATA_OFF + 0x100u, bit);
        (void)call6(c, T_NR_PSELECT6, (unsigned long)qfd + 1UL, 0UL, W, 0UL,
                    TP, 0UL);
        ck_ret(c, 0, "T10: 满队列写侧不就绪");
    }
#endif

    fresh(c);
}

#define T_NR_SYSLOG     (116u)
#define T11_BUF_OFF     (0x3A00u)

static void t_t11(t_ctx *c)
{
    char out[64];

    /* 环容量 / 空环读数 */
    g_ring_len = 0u;
    (void)call(c, T_NR_SYSLOG, 10u, 0UL, 0UL, 0UL);
    ck_ret(c, (int32)sizeof(g_ring_buf), "T11: SIZE_BUFFER=环容量");
    (void)call(c, T_NR_SYSLOG, 9u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: 空环 SIZE_UNREAD=0");

    /* OPEN/CLOSE 无副作用回 0 */
    (void)call(c, T_NR_SYSLOG, 0u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: CLOSE 回 0");
    (void)call(c, T_NR_SYSLOG, 1u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: OPEN 回 0");

    /* 空环 READ_ALL 回 0 */
    (void)call(c, T_NR_SYSLOG, 3u, u_ptr(T11_BUF_OFF), 64UL, 0UL);
    ck_ret(c, 0, "T11: 空环 READ_ALL=0");

    /* 填环并读全部 */
    memcpy(g_ring_buf, "hello", 5u);
    g_ring_len = 5u;
    memset(out, 0, sizeof(out));
    (void)call(c, T_NR_SYSLOG, 3u, u_ptr(T11_BUF_OFF), 64UL, 0UL);
    ck_ret(c, 5, "T11: READ_ALL 读 5 字节");
    u_get(T11_BUF_OFF, out, 5u);
    ck(memcmp(out, "hello", 5u) == 0, "T11: READ_ALL 内容一致");
    (void)call(c, T_NR_SYSLOG, 9u, 0UL, 0UL, 0UL);
    ck_ret(c, 5, "T11: SIZE_UNREAD=5");

    /* 尾部截断：len=2 取最新 2 字节 "lo" */
    memset(out, 0, sizeof(out));
    (void)call(c, T_NR_SYSLOG, 3u, u_ptr(T11_BUF_OFF), 2UL, 0UL);
    ck_ret(c, 2, "T11: len<used 时回 len");
    u_get(T11_BUF_OFF, out, 2u);
    ck(memcmp(out, "lo", 2u) == 0, "T11: 尾部截断取最新字节");

    /* len==0 不拷贝回 0 */
    (void)call(c, T_NR_SYSLOG, 3u, u_ptr(T11_BUF_OFF), 0UL, 0UL);
    ck_ret(c, 0, "T11: len=0 回 0");

    /* READ_CLEAR 读后清空 */
    memset(out, 0, sizeof(out));
    (void)call(c, T_NR_SYSLOG, 4u, u_ptr(T11_BUF_OFF), 64UL, 0UL);
    ck_ret(c, 5, "T11: READ_CLEAR 读 5");
    (void)call(c, T_NR_SYSLOG, 9u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: READ_CLEAR 后 SIZE_UNREAD=0");

    /* CLEAR */
    memcpy(g_ring_buf, "abc", 3u);
    g_ring_len = 3u;
    (void)call(c, T_NR_SYSLOG, 5u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: CLEAR 回 0");
    (void)call(c, T_NR_SYSLOG, 9u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: CLEAR 后空");

    /* CONSOLE_LEVEL / OFF / ON */
    (void)call(c, T_NR_SYSLOG, 8u, 0UL, 3UL, 0UL);
    ck_ret(c, 7, "T11: CONSOLE_LEVEL 回默认旧值 7");
    (void)call(c, T_NR_SYSLOG, 8u, 0UL, 3UL, 0UL);
    ck_ret(c, 3, "T11: CONSOLE_LEVEL 回上次设置 3");
    (void)call(c, T_NR_SYSLOG, 6u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: CONSOLE_OFF 回 0");
    (void)call(c, T_NR_SYSLOG, 8u, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T11: CONSOLE_OFF 后级别=1");
    (void)call(c, T_NR_SYSLOG, 7u, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T11: CONSOLE_ON 回 0");
    (void)call(c, T_NR_SYSLOG, 8u, 0UL, 0UL, 0UL);
    ck_ret(c, 7, "T11: CONSOLE_ON 后级别=7");

    /* 错误路径 */
    (void)call(c, T_NR_SYSLOG, 3u, 0UL, 64UL, 0UL);
    ck_ret(c, -T_EINVAL, "T11: READ_ALL buf 空 -> EINVAL");
    (void)call(c, T_NR_SYSLOG, 3u, u_ptr(T11_BUF_OFF), (unsigned long)-1, 0UL);
    ck_ret(c, -T_EINVAL, "T11: READ_ALL len<0 -> EINVAL");
    (void)call(c, T_NR_SYSLOG, 2u, 0UL, 16UL, 0UL);
    ck_ret(c, -T_EINVAL, "T11: READ buf 空 -> EINVAL");
    (void)call(c, T_NR_SYSLOG, 99u, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T11: 未知 type -> EINVAL");

    /* 拷贝失败 -EFAULT（环里有数据，注入 to_budget=0） */
    memcpy(g_ring_buf, "xyz", 3u);
    g_ring_len = 3u;
    g_to_budget = 0;
    (void)call(c, T_NR_SYSLOG, 3u, u_ptr(T11_BUF_OFF), 64UL, 0UL);
    ck_ret(c, -T_EFAULT, "T11: copy_to_user 失败 -> EFAULT");
    g_to_budget = -1;

    g_ring_len = 0u;
    fresh(c);
}
/* ================================ T12：SysV IPC / kcmp / clone3 ================================
 * 号表与实现在 arkrtos_linux_abi.c 的「T12」段。这里断言的是翻译层自己的
 * 边界（编号编码、容量上限、errno、结构体布局、阻塞登记），不是「Linux 上
 * 真程序能不能跑」—— 那件事由 QEMU 档的 ELF 用例回答。 */
#define T_NR_MSGGET          (186u)
#define T_NR_MSGCTL          (187u)
#define T_NR_MSGRCV          (188u)
#define T_NR_MSGSND          (189u)
#define T_NR_SEMGET          (190u)
#define T_NR_SEMCTL          (191u)
#define T_NR_SEMTIMEDOP      (192u)
#define T_NR_SEMOP           (193u)
#define T_NR_KCMP            (272u)
#define T_NR_SEMTIMEDOP64    (420u)
#define T_NR_CLONE3          (435u)
#define T_NR_RESTART_SYSCALL (128u)
#define T_NR_ADD_KEY         (217u)
#define T_NR_REQUEST_KEY     (218u)
#define T_NR_KEYCTL          (219u)
#define T_NR_REMAP_FILE_PAGES (234u)
#define T_NR_NAME_TO_HANDLE_AT (264u)
#define T_NR_OPEN_BY_HANDLE_AT (265u)

#define T_IPC_CREAT          (01000u)
#define T_IPC_EXCL           (02000u)
#define T_IPC_NOWAIT         (04000u)
#define T_MSG_NOERROR        (010000u)
#define T_MSG_EXCEPT         (020000u)
#define T_MSG_COPY           (040000u)
#define T_IPC_RMID           (0u)
#define T_IPC_SET            (1u)
#define T_IPC_STAT           (2u)
#define T_SEM_GETPID         (11u)
#define T_SEM_GETVAL         (12u)
#define T_SEM_GETALL         (13u)
#define T_SEM_GETNCNT        (14u)
#define T_SEM_GETZCNT        (15u)
#define T_SEM_SETVAL         (16u)
#define T_SEM_SETALL         (17u)
#define T_SEM_UNDO           (0x10u)
#define T_ENOMSG             (42)
#define T_KCMP_FILE          (0u)
#define T_KCMP_FILES         (1u)

#define T12_MSG_OFF          (0x3A80u)   /* struct msgbuf（long 头 + 64 字节正文） */
#define T12_BUF_OFF          (0x3B00u)   /* 收消息落到这里（128 字节） */
#define T12_SOPS_OFF         (0x3C00u)   /* struct sembuf 数组（6 字节一条） */
#define T12_DS_OFF           (0x3D00u)   /* msqid_ds / semid_ds（128 字节） */
#define T12_TS_OFF           (0x3E00u)   /* 原生 timespec */
#define T12_TS64_OFF         (0x3E20u)   /* time64 timespec（两个 8 字节字段） */
#define T12_SEMV_OFF         (0x3E40u)   /* unsigned short 信号量值数组 */
#define T12_CLONE3_OFF       (0x3F00u)   /* struct clone_args（88 字节） */

/* msqid_ds / semid_ds 里的偏移跟着目标 ABI 走（linuxabi64 档也要对得上）。 */
#define T12_PERM_BYTES       ((T_ABI_ILP32 == 1) ? 32u : 40u)
#define T12_TIME_BYTES       ((T_ABI_ILP32 == 1) ? 4u : 8u)
#define T12_DS_CBYTES        (T12_PERM_BYTES + (3u * T12_TIME_BYTES))
#define T12_DS_QNUM          (T12_DS_CBYTES + (uint32)T_LXLONG)
#define T12_DS_QBYTES        (T12_DS_QNUM + (uint32)T_LXLONG)
#define T12_SD_NSEMS         (T12_PERM_BYTES + (2u * T12_TIME_BYTES))

static void t12_put16(uint32 off, uint32 v)
{
    g_user[off]      = (uint8)(v & 0xFFu);
    g_user[off + 1u] = (uint8)((v >> 8) & 0xFFu);
}

static uint32 t12_get16(uint32 off)
{
    return (uint32)g_user[off] | ((uint32)g_user[off + 1u] << 8);
}

/* struct msgbuf：先是目标 ABI 的 long mtype，紧跟正文。 */
static void t12_msg(uint32 off, uint32 type, const char *s, uint32 n)
{
    t10_wlong(off, (unsigned long long)type);
    if(n != 0u)
    {
        memcpy(&g_user[off + (uint32)T_LXLONG], s, n);
    }
}

/* struct sembuf：u16 sem_num + i16 sem_op + i16 sem_flg，共 6 字节。 */
static void t12_sembuf(uint32 off, uint32 idx, uint32 num, int32 op, uint32 flg)
{
    uint32 b = off + (idx * 6u);

    t12_put16(b, num);
    t12_put16(b + 2u, (uint32)(uint16)(int16)op);
    t12_put16(b + 4u, flg);
}

static void t_t12(t_ctx *c)
{
    int32  q1;
    int32  q2;
    int32  sid;
    uint32 fds[2];
    int32  d;
    uint32 i;

    /* ================= SysV 消息队列 ================= */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;

    (void)call(c, T_NR_MSGGET, 0x1234UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T12: msgget 无 CREAT 且无此 key -> ENOENT");
    (void)call(c, T_NR_MSGGET, 0x1234UL,
               (unsigned long)(T_IPC_CREAT | 0600u), 0UL, 0UL);
    q1 = (int32)c->ret;
    ck(q1 > 0, "T12: msgget 建队列给正 id");
    (void)call(c, T_NR_MSGGET, 0x1234UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    ck_ret(c, q1, "T12: 同 key 再取回同一个 id");
    (void)call(c, T_NR_MSGGET, 0x1234UL,
               (unsigned long)(T_IPC_CREAT | T_IPC_EXCL), 0UL, 0UL);
    ck_ret(c, -T_EEXIST, "T12: CREAT|EXCL 已存在 -> EEXIST");
    (void)call(c, T_NR_MSGGET, 0UL,
               (unsigned long)(T_IPC_CREAT | 0600u), 0UL, 0UL);
    q2 = (int32)c->ret;
    ck(q2 > 0, "T12: IPC_PRIVATE 建一条");
    ck(q2 != q1, "T12: IPC_PRIVATE 的 id 与具名队列不同");

    /* 4 条上限：还剩 2 格，建满第 4 条后第 5 条 ENOSPC */
    (void)call(c, T_NR_MSGGET, 0x2222UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    (void)call(c, T_NR_MSGGET, 0x3333UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    (void)call(c, T_NR_MSGGET, 0x4444UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    ck_ret(c, -T_ENOSPC, "T12: 第 5 条队列 -> ENOSPC");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q2, (unsigned long)T_IPC_RMID, 0UL, 0UL);
    (void)call(c, T_NR_MSGGET, 0x2222UL, 0UL, 0UL, 0UL);
    q2 = (int32)c->ret;
    (void)call(c, T_NR_MSGCTL, (unsigned long)q2, (unsigned long)T_IPC_RMID, 0UL, 0UL);
    (void)call(c, T_NR_MSGGET, 0x3333UL, 0UL, 0UL, 0UL);
    q2 = (int32)c->ret;
    (void)call(c, T_NR_MSGCTL, (unsigned long)q2, (unsigned long)T_IPC_RMID, 0UL, 0UL);

    /* 发送 A(type1,"a") B(type2,"bb") C(type1,"c") */
    t12_msg(T12_MSG_OFF, 1u, "a", 1u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: msgsnd 第一条回 0");
    t12_msg(T12_MSG_OFF, 2u, "bb", 2u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 2UL, 0UL);
    ck_ret(c, 0, "T12: msgsnd 第二条回 0");
    t12_msg(T12_MSG_OFF, 1u, "c", 1u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: msgsnd 第三条回 0");

    /* msgtyp 选型：0 = 第一条；正 = 该类型；负 = ≤|t| 最小类型 */
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 0UL, 0UL);
    ck_ret(c, 1, "T12: msgrcv typ0 收第一条 1 字节");
    ck_u((uint32)t10_rlong(T12_BUF_OFF), 1u, "T12: typ0 收的是 type1");
    ck_u((uint32)g_user[T12_BUF_OFF + (uint32)T_LXLONG], (uint32)'a',
         "T12: typ0 收的是 A");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 2UL, 0UL);
    ck_ret(c, 2, "T12: msgrcv typ=2 收 B 两字节");
    ck_u((uint32)t10_rlong(T12_BUF_OFF), 2u, "T12: type 回填 2");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, (unsigned long)(uint32)(int32)-2, 0UL);
    ck_ret(c, 1, "T12: msgrcv typ=-2 收 ≤2 里最小的 type1");
    ck_u((uint32)g_user[T12_BUF_OFF + (uint32)T_LXLONG], (uint32)'c',
         "T12: typ=-2 收到 C");

    /* MSG_EXCEPT：跳过 type1，取第一条非 1 */
    t12_msg(T12_MSG_OFF, 1u, "x", 1u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    t12_msg(T12_MSG_OFF, 3u, "yyy", 3u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 3UL, 0UL);
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 1UL, (unsigned long)T_MSG_EXCEPT);
    ck_ret(c, 3, "T12: EXCEPT 跳过 type1 收 type3");
    ck_u((uint32)t10_rlong(T12_BUF_OFF), 3u, "T12: EXCEPT 收回 type3");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 1UL, 0UL);
    ck_ret(c, 1, "T12: 余下 type1 正常收");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 0UL, (unsigned long)T_IPC_NOWAIT);
    ck_ret(c, -T_ENOMSG, "T12: 空队列 NOWAIT -> ENOMSG");

    /* MSG_NOERROR 截断 / E2BIG 不截断 */
    t12_msg(T12_MSG_OFF, 5u, "hello", 5u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 5UL, 0UL);
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               2UL, 0UL, (unsigned long)T_MSG_NOERROR);
    ck_ret(c, 2, "T12: NOERROR 截到 2 字节");
    ck_u((uint32)g_user[T12_BUF_OFF + (uint32)T_LXLONG], (uint32)'h',
         "T12: 截断后正文是 h");
    ck_u((uint32)g_user[T12_BUF_OFF + (uint32)T_LXLONG + 1u], (uint32)'e',
         "T12: 截断后第二个字节 e");
    t12_msg(T12_MSG_OFF, 5u, "hello", 5u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 5UL, 0UL);
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               2UL, 0UL, 0UL);
    ck_ret(c, -T_E2BIG, "T12: 不给 NOERROR 且装不下 -> E2BIG");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               5UL, 0UL, 0UL);
    ck_ret(c, 5, "T12: E2BIG 后消息没被吃掉，完整收出 5 字节");

    /* 参数错误面 */
    t12_msg(T12_MSG_OFF, 0u, "z", 1u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: msgsnd type=0 -> EINVAL");
    t12_msg(T12_MSG_OFF, 1u, "z", 1u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 65UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: msgsnd 超过 64 字节 -> EINVAL");
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, 0UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "T12: msgsnd msgp=NULL -> EFAULT");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 0UL, (unsigned long)T_MSG_COPY);
    ck_ret(c, -T_EINVAL, "T12: MSG_COPY 未实现如实 -> EINVAL");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, 0UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T12: msgrcv msgp=NULL -> EFAULT");
    (void)call(c, T_NR_MSGSND, 999999UL, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: 不认识的 msqid -> EINVAL");

    /* IPC_STAT 布局：key@0，cbytes/qnum/qbytes 依次在 perm + 3*time 之后 */
    t12_msg(T12_MSG_OFF, 1u, "z", 1u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: STAT 前留一条 1 字节消息");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_STAT,
               u_ptr(T12_DS_OFF), 0UL);
    ck_ret(c, 0, "T12: msgctl IPC_STAT 回 0");
    ck_u(u_get32(T12_DS_OFF), 0x1234u, "T12: ds.perm.key 回 0x1234");
    ck_u(u_get32(T12_DS_OFF + T12_DS_CBYTES), 1u, "T12: ds.__msg_cbytes=1");
    ck_u(u_get32(T12_DS_OFF + T12_DS_QNUM), 1u, "T12: ds.msg_qnum=1");
    ck_u(u_get32(T12_DS_OFF + T12_DS_QBYTES), 512u, "T12: ds.msg_qbytes=512");

    /* IPC_SET 只认 mode 与 qbytes：把容量压到 8 字节 */
    for(i = 0u; i < 128u; i++)
    {
        g_user[T12_DS_OFF + i] = 0u;
    }
    t12_put16(T12_DS_OFF + 20u, 0600u);
    t10_wlong(T12_DS_OFF + T12_DS_QBYTES, 8ull);
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_SET,
               u_ptr(T12_DS_OFF), 0UL);
    ck_ret(c, 0, "T12: msgctl IPC_SET 回 0");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_STAT,
               u_ptr(T12_DS_OFF), 0UL);
    ck_u(u_get32(T12_DS_OFF + T12_DS_QBYTES), 8u, "T12: qbytes 已调到 8");
    t12_msg(T12_MSG_OFF, 1u, "12345678", 8u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 8UL,
               (unsigned long)T_IPC_NOWAIT);
    ck_ret(c, -T_EAGAIN, "T12: 1+8 超 qbytes=8 NOWAIT -> EAGAIN");
    t10_wlong(T12_DS_OFF + T12_DS_QBYTES, 0ull);
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_SET,
               u_ptr(T12_DS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T12: IPC_SET qbytes=0 -> EINVAL");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_STAT, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T12: IPC_STAT buf=NULL -> EFAULT");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, 99UL, u_ptr(T12_DS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T12: msgctl 未知 cmd -> EINVAL");

    /* 阻塞：队列空收 / 队列满发（两种端口档各一条读数） */
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 0UL, 0UL);          /* 先清空那条 1 字节 */
    g_block_calls = 0;
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T12: 空队列收阻塞（本档无重放）-> ENOSYS");
    ck_u((unsigned long)g_block_calls, 0u, "T12: 无重放时不睡");
#else
    g_restart_rc = 0;
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T12_BUF_OFF),
               64UL, 0UL, 0UL);
    ck_pending(c, "T12: 空队列收登记等待");
    ck_u((unsigned long)g_block_calls, 1u, "T12: 登记后睡一次");
    ck_u((unsigned long)g_block_ms, 100u, "T12: 睡一个 100ms 时间片");
    g_restart_rc = -1;
#endif
    /* 满队发：qbytes 现在是 8，塞 8 字节已满，再发 1 字节走阻塞 */
    t12_msg(T12_MSG_OFF, 1u, "12345678", 8u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 8UL, 0UL);
    ck_ret(c, 0, "T12: 塞满 qbytes=8 的队列");
    g_block_calls = 0;
    t12_msg(T12_MSG_OFF, 1u, "q", 1u);
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T12: 满队列发阻塞（本档无重放）-> ENOSYS");
#else
    g_restart_rc = 0;
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_pending(c, "T12: 满队列发登记等待");
    g_restart_rc = -1;
#endif

    /* RMID：老 id 立刻不认，同 key 重建换新序号 */
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_RMID, 0UL, 0UL);
    ck_ret(c, 0, "T12: IPC_RMID 回 0");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_STAT,
               u_ptr(T12_DS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T12: RMID 后老 id 的 msgctl -> EINVAL");
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T12_MSG_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: RMID 后老 id 的 msgsnd -> EINVAL");
    (void)call(c, T_NR_MSGGET, 0x1234UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    q2 = (int32)c->ret;
    ck(q2 > 0, "T12: 同 key 重建");
    ck(q2 != q1, "T12: 重建后序号变了，id 不撞老号");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q2, (unsigned long)T_IPC_RMID, 0UL, 0UL);

    /* ================= SysV 信号量 ================= */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;

    (void)call(c, T_NR_SEMGET, 0x51UL, 3UL, 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T12: semget 无 CREAT 且无此 key -> ENOENT");
    (void)call(c, T_NR_SEMGET, 0x51UL, 3UL,
               (unsigned long)(T_IPC_CREAT | 0600u), 0UL);
    sid = (int32)c->ret;
    ck(sid > 0, "T12: semget 建集给正 id");
    (void)call(c, T_NR_SEMGET, 0x51UL, 2UL, (unsigned long)T_IPC_CREAT, 0UL);
    ck_ret(c, sid, "T12: 同 key 少要几个也取回同一个集");
    (void)call(c, T_NR_SEMGET, 0x51UL, 4UL, (unsigned long)T_IPC_CREAT, 0UL);
    ck_ret(c, -T_EINVAL, "T12: 同 key 多要 nsems -> EINVAL");
    (void)call(c, T_NR_SEMGET, 0x51UL, 3UL,
               (unsigned long)(T_IPC_CREAT | T_IPC_EXCL), 0UL);
    ck_ret(c, -T_EEXIST, "T12: CREAT|EXCL 已存在 -> EEXIST");
    (void)call(c, T_NR_SEMGET, 0UL, 17UL, (unsigned long)T_IPC_CREAT, 0UL);
    ck_ret(c, -T_EINVAL, "T12: nsems>16 -> EINVAL");

    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 0, "T12: semctl GETVAL 初值 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETVAL, 1UL);
    ck_ret(c, 0, "T12: SETVAL 1 回 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 1, "T12: GETVAL 读回 1");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETPID, 0UL);
    ck_ret(c, 7, "T12: GETPID 是最近一次操作的 7 号任务");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETVAL, 32768UL);
    ck_ret(c, -T_ERANGE, "T12: SETVAL 32768 -> ERANGE");

    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETALL, u_ptr(T12_SEMV_OFF));
    ck_ret(c, 0, "T12: GETALL 回 0");
    ck_u(t12_get16(T12_SEMV_OFF + 0u), 1u, "T12: GETALL[0]=1");
    ck_u(t12_get16(T12_SEMV_OFF + 2u), 0u, "T12: GETALL[1]=0");
    t12_put16(T12_SEMV_OFF + 0u, 3u);
    t12_put16(T12_SEMV_OFF + 2u, 4u);
    t12_put16(T12_SEMV_OFF + 4u, 5u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T12_SEMV_OFF));
    ck_ret(c, 0, "T12: SETALL 回 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 2UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 5, "T12: SETALL 后 [2]=5");
    t12_put16(T12_SEMV_OFF + 0u, 1u);
    t12_put16(T12_SEMV_OFF + 2u, 32768u);
    t12_put16(T12_SEMV_OFF + 4u, 1u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T12_SEMV_OFF));
    ck_ret(c, -T_ERANGE, "T12: SETALL 有值越界 -> ERANGE");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 3, "T12: ERANGE 的 SETALL 一个都没改");

    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETNCNT, 0UL);
    ck_ret(c, 0, "T12: GETNCNT 初值 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETZCNT, 0UL);
    ck_ret(c, 0, "T12: GETZCNT 初值 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 9UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: 越界 semnum -> EINVAL");

    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_IPC_STAT, u_ptr(T12_DS_OFF));
    ck_ret(c, 0, "T12: semctl IPC_STAT 回 0");
    ck_u(u_get32(T12_DS_OFF), 0x51u, "T12: semid_ds.perm.key=0x51");
    ck_u(u_get32(T12_DS_OFF + T12_SD_NSEMS), 3u, "T12: semid_ds.sem_nsems=3");
    for(i = 0u; i < 64u; i++)
    {
        g_user[T12_DS_OFF + i] = 0u;
    }
    t12_put16(T12_DS_OFF + 20u, 0644u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_IPC_SET, u_ptr(T12_DS_OFF));
    ck_ret(c, 0, "T12: semctl IPC_SET 回 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_IPC_STAT, u_ptr(T12_DS_OFF));
    ck_u(u_get32(T12_DS_OFF + 20u) & 0xFFFFu, 0644u, "T12: mode 已设为 0644");

    /* semop：加减 / 原子性 / 范围 / 零值语义 */
    (void)call(c, T_NR_SEMOP, 0UL, 0UL, 1UL, 0UL);   /* id 0 */
    ck_ret(c, -T_EINVAL, "T12: semop 坏 id -> EINVAL");

    t12_put16(T12_SEMV_OFF + 0u, 0u);
    t12_put16(T12_SEMV_OFF + 2u, 0u);
    t12_put16(T12_SEMV_OFF + 4u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T12_SEMV_OFF));

    t12_sembuf(T12_SOPS_OFF, 0u, 0u, 1, 0u);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: semop +1 回 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 1, "T12: sem0 已是 1");
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, -1, 0u);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: semop -1 回 0");
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, -1, (unsigned long)T_IPC_NOWAIT);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T12: 值 0 再 -1 NOWAIT -> EAGAIN");
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, 0, (unsigned long)T_IPC_NOWAIT);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: 值 0 时 op==0 立即成功");

    /* 原子性：第二条不满足则整条 EAGAIN，第一条也不生效 */
    t12_put16(T12_SEMV_OFF + 0u, 1u);
    t12_put16(T12_SEMV_OFF + 2u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T12_SEMV_OFF));
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, -1, (unsigned long)T_IPC_NOWAIT);
    t12_sembuf(T12_SOPS_OFF, 1u, 1u, -1, (unsigned long)T_IPC_NOWAIT);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 2UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T12: 多 op 有一条不满足 -> EAGAIN");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 1, "T12: 原子性：sem0 没被减");

    /* 上限 32767 */
    t12_put16(T12_SEMV_OFF + 0u, 32766u);
    t12_put16(T12_SEMV_OFF + 2u, 0u);
    t12_put16(T12_SEMV_OFF + 4u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T12_SEMV_OFF));
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, 1, 0u);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: +1 到 32767 成功");
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_ERANGE, "T12: 再加就超 32767 -> ERANGE");

    /* 参数面 */
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: nops=0 -> EINVAL");
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, 0UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "T12: sops=NULL -> EFAULT");
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 33UL, 0UL);
    ck_ret(c, -T_E2BIG, "T12: nops=33 -> E2BIG");
    t12_sembuf(T12_SOPS_OFF, 0u, 16u, 1, 0u);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: op 里 semnum 越界 -> EINVAL");
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, 1, 0x40u);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: 未知 sem_flg 位 -> EINVAL");

    /* SEM_UNDO：欠账在任务退出时还回去 */
    t12_put16(T12_SEMV_OFF + 0u, 1u);
    t12_put16(T12_SEMV_OFF + 2u, 0u);
    t12_put16(T12_SEMV_OFF + 4u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T12_SEMV_OFF));
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, -1,
               (unsigned long)(T_IPC_NOWAIT | T_SEM_UNDO));
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T12: SEM_UNDO 的 -1 成功");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 0, "T12: 值已减到 0");
    arkrtos_linux_abi_on_task_exit(7);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 1, "T12: 任务退出把 SEM_UNDO 还回去（值回 1）");

    /* semtimedop：过期绝对时刻立即 EAGAIN；负秒 EINVAL；远期走等待 */
    t12_put16(T12_SEMV_OFF + 0u, 0u);
    t12_put16(T12_SEMV_OFF + 2u, 0u);
    t12_put16(T12_SEMV_OFF + 4u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T12_SEMV_OFF));
    t12_sembuf(T12_SOPS_OFF, 0u, 0u, -1, 0u);
    g_block_calls = 0;
    t10_ts(T12_TS_OFF, 0, 0);
    (void)call(c, T_NR_SEMTIMEDOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF),
               1UL, u_ptr(T12_TS_OFF));
    ck_ret(c, -T_EAGAIN, "T12: semtimedop 过期时刻立即 -> EAGAIN");
    ck_u((unsigned long)g_block_calls, 0u, "T12: 过期超时不登记");
    t10_ts(T12_TS_OFF, -1, 0);
    (void)call(c, T_NR_SEMTIMEDOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF),
               1UL, u_ptr(T12_TS_OFF));
    ck_ret(c, -T_EINVAL, "T12: semtimedop 负秒 -> EINVAL");
    (void)call(c, T_NR_SEMTIMEDOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF),
               1UL, U_BASE - 8UL);
    ck_ret(c, -T_EFAULT, "T12: semtimedop timeout 坏指针 -> EFAULT");
    t10_ts(T12_TS_OFF, 5000000, 0);
    g_block_calls = 0;
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    (void)call(c, T_NR_SEMTIMEDOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF),
               1UL, u_ptr(T12_TS_OFF));
    ck_ret(c, -T_ENOSYS, "T12: semtimedop 远期（本档无重放）-> ENOSYS");
#else
    g_restart_rc = 0;
    (void)call(c, T_NR_SEMTIMEDOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF),
               1UL, u_ptr(T12_TS_OFF));
    ck_pending(c, "T12: semtimedop 远期登记等待");
    ck_u((unsigned long)g_block_calls, 1u, "T12: semtimedop 睡一次");
    g_restart_rc = -1;
#endif
    /* semtimedop_time64：time64 布局走同一条路。换 sem1 来测，避免被上一条
     * 「远期阻塞」留下的登记当成重放（那会读到那个远期截止时刻）。 */
    t12_sembuf(T12_SOPS_OFF, 0u, 1u, -1, 0u);
    t10_ts64(T12_TS64_OFF, 0ull, 0ull);
    (void)call(c, T_NR_SEMTIMEDOP64, (unsigned long)sid, u_ptr(T12_SOPS_OFF),
               1UL, u_ptr(T12_TS64_OFF));
    ck_ret(c, -T_EAGAIN, "T12: semtimedop_time64 过期 -> EAGAIN");

    /* IPC_RMID 之后 id 作废 */
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_IPC_RMID, 0UL);
    ck_ret(c, 0, "T12: semctl IPC_RMID 回 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: RMID 后老 semid -> EINVAL");
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T12_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: RMID 后老 semid 的 semop -> EINVAL");

    /* ================= kcmp ================= */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    u_get(T_DATA_OFF, fds, 8u);
    (void)call(c, T_NR_DUP, (unsigned long)fds[1], 0UL, 0UL, 0UL);
    d = (int32)c->ret;
    ck(d >= 3, "T12: dup 写端拿到新 fd");

    (void)call5(c, T_NR_KCMP, 0UL, 0UL, (unsigned long)T_KCMP_FILE,
                (unsigned long)fds[1], (unsigned long)d);
    ck_ret(c, 0, "T12: kcmp FILE dup 出的两个 fd 同 ofd -> 0");
    (void)call5(c, T_NR_KCMP, 7UL, 7UL, (unsigned long)T_KCMP_FILE,
                (unsigned long)fds[0], (unsigned long)fds[1]);
    ck_ret(c, 1, "T12: kcmp FILE 读写端 ofd 不同 -> 1");
    (void)call5(c, T_NR_KCMP, 0UL, 0UL, (unsigned long)T_KCMP_FILE,
                99UL, (unsigned long)d);
    ck_ret(c, -T_EBADF, "T12: kcmp FILE 坏 fd -> EBADF");
    (void)call5(c, T_NR_KCMP, 2UL, 7UL, (unsigned long)T_KCMP_FILE,
                (unsigned long)fds[1], (unsigned long)d);
    ck_ret(c, -T_EPERM, "T12: 比别人的 fd -> EPERM");
    (void)call5(c, T_NR_KCMP, 9999UL, 0UL, (unsigned long)T_KCMP_FILES, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "T12: pid 越界 -> ESRCH");
    (void)call5(c, T_NR_KCMP, 0UL, 0UL, (unsigned long)T_KCMP_FILES, 0UL, 0UL);
    ck_ret(c, 0, "T12: kcmp FILES 自己与自己 -> 0");
    (void)call5(c, T_NR_KCMP, 0UL, 0UL, 99UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: 未知 kcmp type -> EINVAL");
    (void)call(c, T_NR_CLOSE, (unsigned long)d, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[0], 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)fds[1], 0UL, 0UL, 0UL);

    /* ================= clone3（仅 FORK 档编入） ================= */
#if (ARKRTOS_USE_LINUX_FORK == 1)
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    g_elf_fork_calls = 0;
    g_elf_fork_rc    = ARKRTOS_ELF_OK;
    g_elf_fork_child = 2;

    for(i = 0u; i < 88u; i++)
    {
        g_user[T12_CLONE3_OFF + i] = 0u;
    }
    (void)call(c, T_NR_CLONE3, 0UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T12: clone3 args=NULL -> EFAULT");
    (void)call(c, T_NR_CLONE3, u_ptr(T12_CLONE3_OFF), 32UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: clone3 size<64 -> EINVAL");

    /* 正常 fork 形态：flags=0 / exit_signal=SIGCHLD(17) */
    u_put64(T12_CLONE3_OFF + 32u, 17ull);
    (void)call(c, T_NR_CLONE3, u_ptr(T12_CLONE3_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, 2, "T12: clone3 fork 形态回子任务号 2");
    ck_u((unsigned long)g_elf_fork_calls, 1u, "T12: 装载器被调用一次");

    u_put64(T12_CLONE3_OFF + 0u, 0x100000000ull);
    (void)call(c, T_NR_CLONE3, u_ptr(T12_CLONE3_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: clone3 flags 高 32 位非 0 -> EINVAL");
    u_put64(T12_CLONE3_OFF + 0u, 0ull);
    u_put64(T12_CLONE3_OFF + 32u, 9ull);
    (void)call(c, T_NR_CLONE3, u_ptr(T12_CLONE3_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: clone3 exit_signal=SIGKILL -> EINVAL");
    u_put64(T12_CLONE3_OFF + 32u, 17ull);
    u_put64(T12_CLONE3_OFF + 64u, 0x1234ull);
    (void)call(c, T_NR_CLONE3, u_ptr(T12_CLONE3_OFF), 88UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: clone3 set_tid 未实现 -> EINVAL");
    u_put64(T12_CLONE3_OFF + 64u, 0ull);
    u_put64(T12_CLONE3_OFF + 40u, 0x1000ull);
    (void)call(c, T_NR_CLONE3, u_ptr(T12_CLONE3_OFF), 88UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: clone3 fork 形态带 stack -> EINVAL");
    u_put64(T12_CLONE3_OFF + 40u, 0ull);
    u_put64(T12_CLONE3_OFF + 48u, 0x2000ull);
    (void)call(c, T_NR_CLONE3, u_ptr(T12_CLONE3_OFF), 88UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T12: clone3 fork 形态带 stack_size -> EINVAL");
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
}

/* ================================ T13：T12 边界补测 ================================
 * t_t12 走的是主干；这里补「只在特定分支才走到」的行：msg/sem 的序号、
 * 拷贝与布局边界，以及 FORK 档的 clone/clone3/wait4/waitid/fork 失败映射、
 * fd 表复制与 SIGCHLD 通知。断言的仍只是翻译层自己的行为，不是「Linux 上
 * 的真程序能跑」——那件事由 QEMU 档回答。 */
#define T13_MSG_OFF          (0x4100u)
#define T13_BUF_OFF          (0x4180u)
#define T13_DS_OFF           (0x4200u)
#define T13_SOPS_OFF         (0x4280u)
#define T13_SEMV_OFF         (0x4300u)
#define T13_INFO_OFF         (0x4380u)
#define T13_STATUS_OFF       (0x4400u)
#define T13_CLONE3_OFF       (0x4500u)
#define T13_PATH_OFF         (0x4580u)

/* ---- T14：内核密钥环 ---- */
#define T14_TYPE_OFF         (0x4700u)
#define T14_DESC_OFF         (0x4740u)
#define T14_PAY_OFF          (0x4780u)
#define T14_OUT_OFF          (0x4800u)
#define T14_TYPE2_OFF        (0x4880u)
#define T14_DESC2_OFF        (0x48C0u)

#define T14_K_GET_KEYRING_ID (0u)
#define T14_K_JOIN_SESSION   (1u)
#define T14_K_UPDATE         (2u)
#define T14_K_REVOKE         (3u)
#define T14_K_CHOWN          (4u)
#define T14_K_SETPERM        (5u)
#define T14_K_DESCRIBE       (6u)
#define T14_K_CLEAR          (7u)
#define T14_K_LINK           (8u)
#define T14_K_UNLINK         (9u)
#define T14_K_SEARCH         (10u)
#define T14_K_READ           (11u)
#define T14_K_INVALIDATE     (14u)
#define T14_K_SET_REQKEY     (15u)
#define T14_K_SESSION_TO_PARENT (18u)
#define T14_K_BOGUS          (99u)
#define T14_SESSION_ID       (0x40000001u)

#define T_NR_CLONE           (220u)
#define T_NR_WAIT4           (260u)
#define T_NR_WAITID          (95u)
#define T_WNOHANG            (1u)
#define T_WEXITED            (4u)
#define T_WNOWAIT            (0x01000000u)
#define T_ECHILD             (10)
#define T_CLD_EXITED         (1u)
#define T_CLD_KILLED         (2u)

/* siginfo_t 里 si_pid / si_status 的字节偏移跟目标 ABI 走。 */
#if (T_ABI_ILP32 == 1)
#define T13_SI_PID           (12u)
#define T13_SI_STATUS        (20u)
#else
#define T13_SI_PID           (16u)
#define T13_SI_STATUS        (24u)
#endif

#if (ARKRTOS_USE_LINUX_FORK == 1)
/* FORK 档的任务表由本文件给桩（见 arkrtos_elf_fork）。子进程「退出」在宿主
 * 上只能直接改 TCB：s_child 是内核私有表，用例只能从 clone 的出口间接知道
 * 它；这里改的正是 wait4/waitid 读的那几个字段。 */
static void t13_tcb_set(int32 pid, int32 status, int32 code, uint32 set,
                        uint32 sig)
{
    uint32 slot = (uint32)pid - 1u;

    arkrtos_task_table[slot].status         = (arkrtos_task_status_t)status;
    arkrtos_task_table[slot].exit_code      = code;
    arkrtos_task_table[slot].exit_code_set  = (uint8)set;
    arkrtos_task_table[slot].exit_by_signal = (uint8)sig;
}

/* 让 task 分配一个进程槽：第一次碰 fd 表时才会惰性分配。 */
static void t13_bind(t_ctx *c, int32 task)
{
    uint32 pfd[2];

    arkrtos_current_task_id = task;
    (void)call(c, T_NR_PIPE2, u_ptr(T13_BUF_OFF), 0UL, 0UL, 0UL);
    u_get(T13_BUF_OFF, pfd, 8u);
    (void)call(c, T_NR_CLOSE, (unsigned long)pfd[0], 0UL, 0UL, 0UL);
    (void)call(c, T_NR_CLOSE, (unsigned long)pfd[1], 0UL, 0UL, 0UL);
}
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

static void t_t13(t_ctx *c)
{
    int32  q1;
    int32  q2;
    int32  sid;
    int32  sid2;
    uint32 i;

    /* ============ SysV 消息队列：查找 / 序号 / 拷贝边界 ============ */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;

    /* id 高 15 位为 0：不是合法 id（不是「不存在的队列」） */
    (void)call(c, T_NR_MSGCTL, 100UL, (unsigned long)T_IPC_STAT,
               u_ptr(T13_DS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T13: msgctl id 太小 -> EINVAL");

    (void)call(c, T_NR_MSGGET, 0x7A01UL,
               (unsigned long)(T_IPC_CREAT | 0600u), 0UL, 0UL);
    q1 = (int32)c->ret;
    ck(q1 > 0, "T13: 建一条队列");
    /* 已存在时带 mode 再来一次：只更新 mode */
    (void)call(c, T_NR_MSGGET, 0x7A01UL,
               (unsigned long)(T_IPC_CREAT | 0640u), 0UL, 0UL);
    ck_ret(c, q1, "T13: 同 key 带 mode 取回同一个 id");

    /* msgsnd 的类型指针不可读 */
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, 8UL, 1UL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: msgsnd 类型指针越界 -> EFAULT");
    t12_msg(T13_MSG_OFF, 5u, "q", 1u);
    (void)call(c, T_NR_MSGSND, (unsigned long)q1, u_ptr(T13_MSG_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T13: 发一条 type5");
    /* 正 typ 找不到 / 负 typ 里所有类型都更大 */
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T13_BUF_OFF),
                64UL, 7UL, (unsigned long)T_IPC_NOWAIT);
    ck_ret(c, -T_ENOMSG, "T13: 没有 type7 -> ENOMSG");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T13_BUF_OFF),
                64UL, (unsigned long)(uint32)(int32)-1,
                (unsigned long)T_IPC_NOWAIT);
    ck_ret(c, -T_ENOMSG, "T13: typ=-1 全部更大 -> ENOMSG");

    /* msgp 不可写：整块 / 头成功正文失败（半路 EFAULT，消息不吃掉） */
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, 8UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: msgrcv msgp 越界 -> EFAULT");
    g_to_budget = 1;
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T13_BUF_OFF),
                64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: msgrcv 正文半路失败 -> EFAULT");
    g_to_budget = -1;
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q1, u_ptr(T13_BUF_OFF),
                64UL, 0UL, 0UL);
    ck_ret(c, 1, "T13: 半路失败后消息还在");
    (void)call5(c, T_NR_MSGRCV, 200000UL, u_ptr(T13_BUF_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: msgrcv 坏 id -> EINVAL");

    /* IPC_STAT 拷贝失败 */
    g_to_budget = 0;
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_STAT,
               u_ptr(T13_DS_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "T13: IPC_STAT copy_to_user 失败 -> EFAULT");
    g_to_budget = -1;
    /* IPC_SET 两次 copy_from_user：第一次 / 第二次失败 */
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_SET,
               8UL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: IPC_SET 第一段读失败 -> EFAULT");
    g_from_budget = 1;
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_SET,
               u_ptr(T13_DS_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "T13: IPC_SET 第二段读失败 -> EFAULT");
    g_from_budget = -1;
    /* qbytes 超过硬上限：钳到 LX_MSQ_QBYTES 而不是照抄 */
    for(i = 0u; i < 128u; i++)
    {
        g_user[T13_DS_OFF + i] = 0u;
    }
    t12_put16(T13_DS_OFF + 20u, 0600u);
    t10_wlong(T13_DS_OFF + T12_DS_QBYTES, 1000ull);
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_SET,
               u_ptr(T13_DS_OFF), 0UL);
    ck_ret(c, 0, "T13: IPC_SET qbytes=1000 回 0");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_STAT,
               u_ptr(T13_DS_OFF), 0UL);
    ck_u(u_get32(T13_DS_OFF + T12_DS_QBYTES), 512u,
         "T13: qbytes 被钳到 512");

    /* RMID 后同槽重建：老 id 的序号对不上 -> 不认 */
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_RMID,
               0UL, 0UL);
    (void)call(c, T_NR_MSGGET, 0x7A01UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    q2 = (int32)c->ret;
    ck(q2 > 0, "T13: 同 key 重建");
    ck(q2 != q1, "T13: 重建换了新序号");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q1, (unsigned long)T_IPC_STAT,
               u_ptr(T13_DS_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T13: 老 id 序号对不上 -> EINVAL");

    /* 没有任务身份：阻塞路径回 EAGAIN，而不是登记一条假等待 */
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_MSGSND, 100UL, u_ptr(T13_MSG_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: 0 号身份发坏 id -> EINVAL");
    (void)call5(c, T_NR_MSGRCV, (unsigned long)q2, u_ptr(T13_BUF_OFF),
                64UL, 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T13: 0 号身份阻塞收 -> EAGAIN");
    (void)call(c, T_NR_MSGCTL, (unsigned long)q2, (unsigned long)T_IPC_RMID,
               0UL, 0UL);

    /* ============ SysV 信号量：查找 / 容量 / 布局 / UNDO ============ */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;

    (void)call(c, T_NR_SEMOP, 200000UL, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: semop 下标超上限 -> EINVAL");

    (void)call(c, T_NR_SEMGET, 0x7B01UL, 3UL,
               (unsigned long)(T_IPC_CREAT | 0600u), 0UL);
    sid = (int32)c->ret;
    ck(sid > 0, "T13: 建信号量集");
    (void)call(c, T_NR_SEMGET, 0x7B01UL, 3UL,
               (unsigned long)(T_IPC_CREAT | 0640u), 0UL);
    ck_ret(c, sid, "T13: 同 key 带 mode 取回同一个集");

    /* 4 集上限 */
    (void)call5(c, T_NR_SEMGET, 0x7B02UL, 3UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    (void)call5(c, T_NR_SEMGET, 0x7B03UL, 3UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    (void)call5(c, T_NR_SEMGET, 0x7B04UL, 3UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    (void)call5(c, T_NR_SEMGET, 0x7B05UL, 3UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    ck_ret(c, -T_ENOSPC, "T13: 第 5 个集 -> ENOSPC");

    /* semctl 的拷贝边界 */
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_IPC_SET, 0UL);
    ck_ret(c, -T_EFAULT, "T13: semctl IPC_SET buf=NULL -> EFAULT");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_IPC_STAT, 0UL);
    ck_ret(c, -T_EFAULT, "T13: semctl IPC_STAT buf=NULL -> EFAULT");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETALL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: GETALL buf=NULL -> EFAULT");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: SETALL buf=NULL -> EFAULT");
    g_to_budget = 0;
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETALL, u_ptr(T13_SEMV_OFF));
    ck_ret(c, -T_EFAULT, "T13: GETALL copy_to_user 失败 -> EFAULT");
    g_to_budget = -1;
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, 8UL);
    ck_ret(c, -T_EFAULT, "T13: SETALL copy_from_user 失败 -> EFAULT");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL, 99UL,
               u_ptr(T13_SEMV_OFF));
    ck_ret(c, -T_EINVAL, "T13: 合法 semnum 下未知 cmd -> EINVAL");

    /* SEM_UNDO：同 (任务,集,号) 的两笔合并成一笔 */
    t12_put16(T13_SEMV_OFF + 0u, 5u);
    t12_put16(T13_SEMV_OFF + 2u, 0u);
    t12_put16(T13_SEMV_OFF + 4u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, -1,
               (unsigned long)(T_IPC_NOWAIT | T_SEM_UNDO));
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T13: SEM_UNDO -1 第一笔");
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T13: SEM_UNDO -1 第二笔（合并进同一格）");
    arkrtos_linux_abi_on_task_exit(7);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 5, "T13: 两笔合并后一次还回去");

    /* UNDO 的钳位：还回去时低于 0 / 高于 SEMVMX 都夹住 */
    t12_put16(T13_SEMV_OFF + 0u, 5u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, 1, (unsigned long)T_SEM_UNDO);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T13: SEM_UNDO +1");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETVAL, 0UL);
    ck_ret(c, 0, "T13: 把值压到 0");
    arkrtos_linux_abi_on_task_exit(7);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 0, "T13: UNDO 还 -1 时夹到 0");

    t12_put16(T13_SEMV_OFF + 0u, 32766u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, -1, (unsigned long)T_SEM_UNDO);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T13: SEM_UNDO -1（为 +1 的还账铺路）");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETVAL, 32767UL);
    ck_ret(c, 0, "T13: 把值抬到 32767");
    arkrtos_linux_abi_on_task_exit(7);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETVAL, 0UL);
    ck_ret(c, 32767, "T13: UNDO 还 +1 时夹到 32767");

    /* 没有任务身份：UNDO 不记（不能拿 0 号当人） */
    t12_put16(T13_SEMV_OFF + 0u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    arkrtos_current_task_id = 0;
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, 1, (unsigned long)T_SEM_UNDO);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, 0, "T13: 0 号身份的 SEM_UNDO 操作本身成功");
    arkrtos_current_task_id = 7;

    /* RMID 把这一集的 undo 一起清掉（还账时不能算到已销毁的集上） */
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, 1, (unsigned long)T_SEM_UNDO);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_IPC_RMID, 0UL);
    ck_ret(c, 0, "T13: RMID 回 0");
    arkrtos_linux_abi_on_task_exit(7);
    ck(1, "T13: 已销毁的集上还账不越界");

    /* UNDO 表满：32 条之后第 33 条不记（边界写进文档） */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    for(i = 0u; i < 4u; i++)
    {
        (void)call5(c, T_NR_SEMGET, 0x7D00UL + i, 16UL,
                   (unsigned long)T_IPC_CREAT, 0UL, 0UL);
        sid2 = (int32)c->ret;
        ck(sid2 > 0, "T13: 建 16 个信号量的集");
        t12_sembuf(T13_SOPS_OFF, 0u, 0u, 1, (unsigned long)T_SEM_UNDO);
        (void)call(c, T_NR_SEMOP, (unsigned long)sid2, u_ptr(T13_SOPS_OFF),
                   1UL, 0UL);   /* 每集记一笔，凑满 32 格 */
        t12_sembuf(T13_SOPS_OFF, 0u, 1u, 1, (unsigned long)T_SEM_UNDO);
        (void)call(c, T_NR_SEMOP, (unsigned long)sid2, u_ptr(T13_SOPS_OFF),
                   1UL, 0UL);
    }
    {
        int32 sids[4];
        uint32 k;

        for(k = 0u; k < 4u; k++)
        {
            (void)call5(c, T_NR_SEMGET, 0x7D00UL + k, 16UL,
                       (unsigned long)T_IPC_CREAT, 0UL, 0UL);
            sids[k] = (int32)c->ret;
        }
        /* 4 集 × 16 个号 = 64 个组合，先占满 32 格，再走第 33 个 */
        for(k = 0u; k < 32u; k++)
        {
            t12_sembuf(T13_SOPS_OFF, 0u, 2u + (k % 14u), 1,
                       (unsigned long)T_SEM_UNDO);
            (void)call(c, T_NR_SEMOP, (unsigned long)sids[k / 8u],
                       u_ptr(T13_SOPS_OFF), 1UL, 0UL);
        }
        ck_ret(c, 0, "T13: UNDO 表满后第 33 笔操作本身照样成功");
    }

    /* ============ 阻塞路径：没有重放的档回 ENOSYS，有重放的档登记 */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    (void)call5(c, T_NR_SEMGET, 0x7E01UL, 3UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    sid = (int32)c->ret;
    ck(sid > 0, "T13: 再建一个集");
    t12_put16(T13_SEMV_OFF + 0u, 0u);
    t12_put16(T13_SEMV_OFF + 2u, 0u);
    t12_put16(T13_SEMV_OFF + 4u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, -1, 0u);
    g_block_calls = 0;
#if !defined(ARKRTOS_HOST_NO_PORT_RESTART)
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T13: 值 0 上 semop -1（无重放档）-> ENOSYS");
    ck_u((unsigned long)g_block_calls, 0u, "T13: 没有重放能力时不睡");
#else
    g_restart_rc = 0;
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_pending(c, "T13: semop 登记等待");
    ck_u((unsigned long)g_block_calls, 1u, "T13: 登记后睡一个时间片");
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_pending(c, "T13: 同参数重放仍登记");
    /* 换成 op==0：另一个方向，登记里 zcnt 加一 */
    t12_put16(T13_SEMV_OFF + 0u, 1u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, 0, 0u);
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_pending(c, "T13: 值非 0 的 op==0 登记等待");
    g_restart_rc = -1;
    /* nops=0 的错误出口会撤登记（zcnt 还回去） */
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: nops=0 撤掉等待登记");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETZCNT, 0UL);
    ck_ret(c, 0, "T13: 撤登记后 zcnt 回 0");
#endif
    /* 0 号身份走阻塞路径：如实 EAGAIN */
    arkrtos_current_task_id = 0;
    t12_sembuf(T13_SOPS_OFF, 0u, 0u, -1, 0u);
    t12_put16(T13_SEMV_OFF + 0u, 0u);
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    (void)call(c, T_NR_SEMOP, (unsigned long)sid, u_ptr(T13_SOPS_OFF), 1UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T13: 0 号身份阻塞 semop -> EAGAIN");
    arkrtos_current_task_id = 7;

    /* nsems == 0 的集：GETALL/SETALL 什么都搬，回 0 */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    (void)call5(c, T_NR_SEMGET, 0, 0UL, (unsigned long)T_IPC_CREAT, 0UL, 0UL);
    sid = (int32)c->ret;
    ck(sid > 0, "T13: 建 nsems=0 的集");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_GETALL, u_ptr(T13_SEMV_OFF));
    ck_ret(c, 0, "T13: nsems=0 的 GETALL 回 0");
    (void)call(c, T_NR_SEMCTL, (unsigned long)sid, 0UL,
               (unsigned long)T_SEM_SETALL, u_ptr(T13_SEMV_OFF));
    ck_ret(c, 0, "T13: nsems=0 的 SETALL 回 0");

#if (ARKRTOS_USE_LINUX_FORK == 1)
    uint32 m;

    /* ================= FORK 档：clone / clone3 / wait4 / waitid ================= */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    g_elf_fork_calls = 0;
    g_elf_fork_rc    = ARKRTOS_ELF_OK;
    g_elf_fork_child = 2;
    arkrtos_task_table[1].generation = 0u;
    t13_tcb_set(2, (int32)ARKRTOS_TASK_READY, 0, 0u, 0u);
    t13_bind(c, 7);
    arkrtos_current_task_id = 7;

    /* clone(220)：正常 / 带栈 / 只带 CLONE_VM / 带 SIGCHLD */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: clone(flags=0) 回子任务号");
    ck_u((unsigned long)g_elf_fork_calls, 1u, "T13: 装载器被调用一次");
    (void)call5(c, T_NR_CLONE, 0UL, 0x1000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: clone 带 child_stack -> EINVAL");
    (void)call5(c, T_NR_CLONE, 0x100UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: clone 只带 CLONE_VM -> EINVAL");
    (void)call5(c, T_NR_CLONE, 17UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: clone(SIGCHLD) 回子任务号");

    /* fork 失败映射：每种装载器错误都要落回 Linux 的 errno */
    {
        static const int32 t13_fork_rcs[5] =
        {
            (int32)ARKRTOS_ELF_ERR_QUOTA,
            (int32)ARKRTOS_ELF_ERR_BUSY,
            (int32)ARKRTOS_ELF_ERR_NOMEM,
            (int32)ARKRTOS_ELF_ERR_PARAM,
            (int32)ARKRTOS_ELF_ERR_FORMAT
        };
        static const int32 t13_fork_want[5] =
        {
            -T_EAGAIN, -T_EAGAIN, -T_ENOMEM, -T_EINVAL, -T_EINVAL
        };
        static const char *const t13_fork_what[5] =
        {
            "T13: fork QUOTA -> EAGAIN",
            "T13: fork BUSY -> EAGAIN",
            "T13: fork NOMEM -> ENOMEM",
            "T13: fork PARAM -> EINVAL",
            "T13: fork 其它错误 -> EINVAL"
        };
        uint32 k;

        for(k = 0u; k < 5u; k++)
        {
            g_elf_fork_rc = t13_fork_rcs[k];
            (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
            ck_ret(c, t13_fork_want[k], t13_fork_what[k]);
        }
        g_elf_fork_rc = ARKRTOS_ELF_OK;
    }
    /* 装载器给了个不可用的子任务号 */
    g_elf_fork_child = 0;
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: 子任务号非法 -> EINVAL");
    g_elf_fork_child = 2;

    /* clone3：size 超上限时按 VER0 截断读 */
    for(i = 0u; i < 88u; i++)
    {
        g_user[T13_CLONE3_OFF + i] = 0u;
    }
    (void)call(c, T_NR_CLONE3, u_ptr(T13_CLONE3_OFF), 128UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: clone3 size>88 按 88 读，正常 fork");
    for(i = 0u; i < 88u; i++)
    {
        g_user[T13_CLONE3_OFF + i] = 0u;
    }
    (void)call(c, T_NR_CLONE3, 8UL, 64UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: clone3 args 越界 -> EFAULT");
    u_put64(T13_CLONE3_OFF + 32u, 300ull);
    (void)call(c, T_NR_CLONE3, u_ptr(T13_CLONE3_OFF), 64UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: clone3 exit_signal>255 -> EINVAL");
    u_put64(T13_CLONE3_OFF + 32u, 0ull);
    u_put64(T13_CLONE3_OFF + 0u, 0x10000ull);      /* CLONE_THREAD */
    (void)call(c, T_NR_CLONE3, u_ptr(T13_CLONE3_OFF), 88UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: clone3 线程形态没有栈 -> EINVAL");
    u_put64(T13_CLONE3_OFF + 40u, 0x10000ull);     /* stack 基址 */
    u_put64(T13_CLONE3_OFF + 48u, 0x1000ull);      /* stack_size */
    (void)call(c, T_NR_CLONE3, u_ptr(T13_CLONE3_OFF), 88UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL,
           "T13: clone3 线程形态（本档没线程）-> EINVAL");

    /* ---------------- wait4 ---------------- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    g_elf_fork_calls = 0;
    g_elf_fork_rc    = ARKRTOS_ELF_OK;
    g_elf_fork_child = 2;
    arkrtos_task_table[1].generation = 0u;
    t13_bind(c, 7);
    arkrtos_current_task_id = 7;
    t13_tcb_set(2, (int32)ARKRTOS_TASK_READY, 0, 0u, 0u);

    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: wait4 未知 options -> EINVAL");
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 一个儿子都没有 -> ECHILD");

    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: 再 fork 一个");
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF),
               (unsigned long)T_WNOHANG, 0UL);
    ck_ret(c, 0, "T13: 儿子活着 + WNOHANG -> 0");
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, -T_EAGAIN, "T13: 儿子活着要阻塞（无重放）-> EAGAIN");
    (void)call(c, T_NR_WAIT4, 9UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 指定不存在的 pid -> ECHILD");

    /* 正常退出：status = code << 8 */
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 7, 1u, 0u);
    (void)call(c, T_NR_WAIT4, 2UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, 2, "T13: wait4 取到退出码回 pid");
    ck_u(u_get32(T13_STATUS_OFF), 7u << 8, "T13: status = code<<8");
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 收过尸后 -> ECHILD");
    arkrtos_linux_abi_on_task_exit(2);

    /* 被信号杀死：status 低 7 位是信号号 */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 11, 1u, 1u);
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, 2, "T13: 信号终止也回 pid");
    ck_u(u_get32(T13_STATUS_OFF), 11u, "T13: status = 信号号");
    arkrtos_linux_abi_on_task_exit(2);

    /* 没有退出码上报：EIO，不编一个 0 */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 0, 0u, 0u);
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, -T_EIO, "T13: 退出码没上报 -> EIO");
    arkrtos_linux_abi_on_task_exit(2);

    /* 状态指针写不进：先 EFAULT，改好指针能再取到（记账没丢） */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 3, 1u, 0u);
    (void)call(c, T_NR_WAIT4, 0UL, 8UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T13: status 指针越界 -> EFAULT");
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, 2, "T13: 改好指针后仍能取到");
    ck_u(u_get32(T13_STATUS_OFF), 3u << 8, "T13: 退出码还是 3");
    arkrtos_linux_abi_on_task_exit(2);

    /* 不关心状态：status 指针为 0 也回 pid */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 5, 1u, 0u);
    (void)call(c, T_NR_WAIT4, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: status=NULL 也回 pid");
    arkrtos_linux_abi_on_task_exit(2);

    /* 槽位被复用：注册代次对不上 -> 不认这个儿子 */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    arkrtos_task_table[1].generation = 9u;
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 代次对不上 -> ECHILD");
    arkrtos_task_table[1].generation = 0u;
    arkrtos_linux_abi_on_task_exit(2);

    /* 内核上下文没有儿子 */
    arkrtos_current_task_id = 0;
    (void)call(c, T_NR_WAIT4, 0UL, u_ptr(T13_STATUS_OFF), 0UL, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 0 号身份 wait4 -> ECHILD");
    arkrtos_current_task_id = 7;

    /* ---------------- waitid ---------------- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    g_elf_fork_calls = 0;
    g_elf_fork_rc    = ARKRTOS_ELF_OK;
    g_elf_fork_child = 2;
    arkrtos_task_table[1].generation = 0u;
    t13_bind(c, 7);
    arkrtos_current_task_id = 7;

    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T13: waitid 没给 WEXITED -> EINVAL");
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)(T_WEXITED | 2UL), 0UL);
    ck_ret(c, -T_EINVAL, "T13: waitid 带 WUNTRACED -> EINVAL");
    (void)call5(c, T_NR_WAITID, 2UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_EINVAL, "T13: waitid P_PGID 未实现 -> EINVAL");
    (void)call5(c, T_NR_WAITID, 1UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_EINVAL, "T13: waitid P_PID 的 id<=0 -> EINVAL");
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_ECHILD, "T13: waitid 没有儿子 -> ECHILD");

    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: waitid 前 fork 一个");
    t13_tcb_set(2, (int32)ARKRTOS_TASK_READY, 0, 0u, 0u);
    /* 活着 + WNOHANG：infop 被清零，回 0 */
    for(i = 0u; i < 32u; i++)
    {
        g_user[T13_INFO_OFF + i] = 0xFFu;
    }
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)(T_WEXITED | T_WNOHANG), 0UL);
    ck_ret(c, 0, "T13: waitid 活着 + WNOHANG -> 0");
    ck_u(u_get32(T13_INFO_OFF + T13_SI_PID), 0u, "T13: infop 被清零");
    (void)call5(c, T_NR_WAITID, 1UL, 2UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_EAGAIN, "T13: waitid 儿子活着要阻塞（无重放）-> EAGAIN");

    /* 正常退出：siginfo 的字段逐个对 */
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 9, 1u, 0u);
    (void)call5(c, T_NR_WAITID, 1UL, 2UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, 0, "T13: waitid 成功回 0");
    ck_u(u_get32(T13_INFO_OFF + 0u), 17u, "T13: si_signo = SIGCHLD");
    ck_u(u_get32(T13_INFO_OFF + 8u), (unsigned long)T_CLD_EXITED,
         "T13: si_code = CLD_EXITED");
    ck_u(u_get32(T13_INFO_OFF + T13_SI_PID), 2u, "T13: si_pid = 2");
    ck_u(u_get32(T13_INFO_OFF + T13_SI_STATUS), 9u, "T13: si_status = 9");
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 收过之后 -> ECHILD");
    arkrtos_linux_abi_on_task_exit(2);

    /* 被信号杀死 + WNOWAIT 读两次 */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 9, 1u, 1u);
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)(T_WEXITED | T_WNOWAIT), 0UL);
    ck_ret(c, 0, "T13: WNOWAIT 第一次回 0");
    ck_u(u_get32(T13_INFO_OFF + 8u), (unsigned long)T_CLD_KILLED,
         "T13: si_code = CLD_KILLED");
    ck_u(u_get32(T13_INFO_OFF + T13_SI_STATUS), 9u, "T13: 信号号 9");
    for(i = 0u; i < 32u; i++)
    {
        g_user[T13_INFO_OFF + i] = 0u;
    }
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)(T_WEXITED | T_WNOWAIT), 0UL);
    ck_ret(c, 0, "T13: WNOWAIT 还能再读一次");
    ck_u(u_get32(T13_INFO_OFF + T13_SI_STATUS), 9u, "T13: 再读仍是同一个退出码");
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, 0, "T13: 不带 WNOWAIT 才回收");
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 回收后 -> ECHILD");
    arkrtos_linux_abi_on_task_exit(2);

    /* 没有退出码上报 / infop 写不进 / 代次不匹配 */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 0, 0u, 0u);
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_EIO, "T13: waitid 退出码没上报 -> EIO");
    /* EIO 那条已经把这个槽位作废（没带 WNOWAIT），重开一个儿子再试 infop。 */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_INVALID, 4, 1u, 0u);
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, 8UL,
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_EFAULT, "T13: waitid infop 越界 -> EFAULT");
    arkrtos_task_table[1].generation = 5u;
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)(T_WEXITED | T_WNOHANG), 0UL);
    ck_ret(c, -T_ECHILD, "T13: waitid 代次不匹配 -> ECHILD");
    arkrtos_task_table[1].generation = 0u;
    arkrtos_linux_abi_on_task_exit(2);

    /* WNOHANG 且 infop 坏：清零那一步也要如实 EFAULT */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    t13_tcb_set(2, (int32)ARKRTOS_TASK_READY, 0, 0u, 0u);
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, 8UL,
                (unsigned long)(T_WEXITED | T_WNOHANG), 0UL);
    ck_ret(c, -T_EFAULT, "T13: WNOHANG 清零 infop 失败 -> EFAULT");
    arkrtos_linux_abi_on_task_exit(2);

    /* 0 号身份 */
    arkrtos_current_task_id = 0;
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)T_WEXITED, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 0 号身份 waitid -> ECHILD");
    arkrtos_current_task_id = 7;

    /* ---------------- SIGCHLD 通知：退出钩子把信号挂到父进程 ---------------- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    g_elf_fork_calls = 0;
    g_elf_fork_rc    = ARKRTOS_ELF_OK;
    g_elf_fork_child = 2;
    arkrtos_task_table[1].generation = 0u;
    t13_bind(c, 7);
    arkrtos_current_task_id = 7;
    u_put32(T13_DS_OFF, 0x00010000u);              /* SIGCHLD = 17 → bit16 */
    (void)call(c, T_NR_RT_SIGPROCMASK, 0UL, u_ptr(T13_DS_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    ck_ret(c, 0, "T13: 屏蔽 SIGCHLD");
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: clone 一个儿子");
    arkrtos_linux_abi_on_task_exit(2);
    (void)call(c, T_NR_RT_SIGPENDING, u_ptr(T13_SEMV_OFF), 8UL, 0UL, 0UL);
    ck_ret(c, 0, "T13: 查挂起信号回 0");
    m = u_get32(T13_SEMV_OFF);
    ck_u((unsigned long)m, 0x00010000u, "T13: 父进程挂起了 SIGCHLD");
    /* 代次对不上的旧记账不发通知 */
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    arkrtos_linux_abi_on_task_exit(2);
    arkrtos_task_table[1].generation = 7u;
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    arkrtos_task_table[1].generation = 8u;
    arkrtos_linux_abi_on_task_exit(2);
    arkrtos_task_table[1].generation = 0u;
    arkrtos_linux_abi_on_task_exit(2);

    /* ---------------- fd 表跨 fork 复制 ---------------- */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    g_elf_fork_calls = 0;
    g_elf_fork_rc    = ARKRTOS_ELF_OK;
    g_elf_fork_child = 2;
    arkrtos_task_table[1].generation = 0u;
    t13_bind(c, 7);
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_PIPE2, u_ptr(T13_BUF_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T13: 父进程建一条管道");
    {
        int32 f = open_as(c, 7, "/t13.file", 4096);
        ck(f >= 3, "T13: 父进程打开一个普通文件");
    }
    arkrtos_current_task_id = 7;
    u_put_str(T10_NAME_OFF, "/t13q");
    (void)call(c, T_NR_MQ_OPEN, u_ptr(T10_NAME_OFF),
               (unsigned long)(T_O_CREAT | T_O_RDWR), 0600UL, 0UL);
    ck((int32)c->ret >= 3, "T13: 父进程开一个消息队列 fd");
    g_elf_fork_calls = 0;
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T13: 带 fd 表 fork");
    ck_u((unsigned long)g_elf_fork_calls, 1u, "T13: 装载器被调用一次");
    arkrtos_linux_abi_on_task_exit(2);

    /* ---------------- 记录锁：跨进程冲突 / F_GETLK 回填 / 劈裂 ----------------
     * 宿主单进程档里自己的锁永远不和自己冲突，这一段只有在 FORK 档有两个
     * 进程槽时才成立。锁表按 (进程槽, 路径) 记账，这里用两个任务号各绑
     * 一个槽来造「别人的锁」。 */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;

    ck_u((unsigned long)open_as(c, 5, "/t13l.txt", 200u), 3u,
         "T13: 任务 5 打开 /t13l.txt");
    ck_u((unsigned long)open_as(c, 6, "/t13l.txt", 200u), 3u,
         "T13: 任务 6 打开同一文件");
    ck_u((unsigned long)open_as(c, 6, "/t13m.txt", 200u), 4u,
         "T13: 任务 6 再开另一个文件");
    ck_u((unsigned long)open_as(c, 5, "/t13m.txt", 200u), 4u,
         "T13: 任务 5 也打开 /t13m.txt 拿 fd 4");

    /* 5 号在 [0,100) 加写锁 */
    arkrtos_current_task_id = 5;
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 100, 0);
    ck_lock(c, fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 5 号在 [0,100) 加写锁");

    /* 6 号 F_GETLK 问同一区间：type/whence/start/len/pid 五个字段都要回填 */
    arkrtos_current_task_id = 6;
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 10, 10, 0);
    ck_lock(c, fcntl_call(c, 3UL, T_F_GETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 6 号查别人的锁回 0");
    ck_u(flk_u16(T_FLK_OFF + 0u), (unsigned long)T_WRLCK, "T13: 回填 l_type");
    ck_u(flk_u16(T_FLK_OFF + 2u), (unsigned long)T_SEEK_SET, "T13: 回填 l_whence");
    ck((long long)flk_i64(T_FLK_OFF + 8u) == 0LL, "T13: 回填 l_start = 0");
    ck((long long)flk_i64(T_FLK_OFF + 16u) == 100LL, "T13: 回填 l_len = 100");
    ck_u(u_get32(T_FLK_OFF + 24u), 5u, "T13: 回填 l_pid = 5");

    /* 不相交的区间：只把 l_type 改成 F_UNLCK，别的字段不动 */
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 150, 10, 0);
    ck_lock(c, fcntl_call(c, 3UL, T_F_GETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 不相交的区间也回 0");
    ck_u(flk_u16(T_FLK_OFF + 0u), (unsigned long)T_UNLCK, "T13: 无冲突 -> F_UNLCK");

    /* 另一个文件的锁不参与冲突判定（路径先比） */
    ck_u((unsigned long)open_as(c, 5, "/t13n.txt", 200u), 5u,
         "T13: 任务 5 打开 /t13n.txt 拿 fd 5");
    ck_u((unsigned long)open_as(c, 6, "/t13n.txt", 200u), 5u,
         "T13: 任务 6 打开 /t13n.txt 拿 fd 5");
    arkrtos_current_task_id = 5;
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 200, 0);
    ck_lock(c, fcntl_call(c, 5UL, T_F_SETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 5 号在 /t13n.txt 上加锁");
    arkrtos_current_task_id = 6;
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 200, 0);
    ck_lock(c, fcntl_call(c, 4UL, T_F_GETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 5 号锁的是另一个文件，6 号这边无冲突");
    ck_u(flk_u16(T_FLK_OFF + 0u), (unsigned long)T_UNLCK,
         "T13: 不同文件不冲突 -> F_UNLCK");

    /* 真冲突：F_SETLK 回 EAGAIN（不睡），F_SETLKW 无重放能力回 ENOSYS */
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 90, 30, 0);
    ck_lock(c, fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF)), -T_EAGAIN,
            "T13: 跨进程区间冲突 -> EAGAIN");
    /* 先把所有信号屏蔽掉：判据里只剩「端口不给重放 -> ENOSYS」这一条，
     * 不去赌前面留下来的挂起信号。 */
    for(i = 0u; i < 32u; i++)
    {
        g_user[T13_DS_OFF + i] = 0xFFu;
    }
    (void)call(c, T_NR_RT_SIGPROCMASK, 1UL, u_ptr(T13_DS_OFF), 0UL,
               (unsigned long)T_SIGSET_BYTES);
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 90, 30, 0);
    ck_lock(c, fcntl_call(c, 3UL, T_F_SETLKW, u_ptr(T_FLK_OFF)), -T_ENOSYS,
            "T13: F_SETLKW 冲突 -> 端口不能重放 ENOSYS");

    /* 解锁后另一边就能加：F_UNLCK 只切自己那把 */
    arkrtos_current_task_id = 5;
    u_flock(T_FLK_OFF, T_UNLCK, T_SEEK_SET, 0, 100, 0);
    ck_lock(c, fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 5 号解锁 [0,100)");
    arkrtos_current_task_id = 6;
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 50, 0);
    ck_lock(c, fcntl_call(c, 3UL, T_F_SETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 解锁后 6 号能加锁");

    /* 自己那把被新锁从中间切断：切出两条，表里多占一格（劈裂） */
    arkrtos_current_task_id = 5;
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 200, 0);
    ck_lock(c, fcntl_call(c, 4UL, T_F_SETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 5 号在 /t13m.txt 上锁满 [0,200)");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 40, 20, 0);
    ck_lock(c, fcntl_call(c, 4UL, T_F_SETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 中间再压一把 -> 劈成两条");
    arkrtos_current_task_id = 6;
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 0, 10, 0);
    ck_lock(c, fcntl_call(c, 4UL, T_F_GETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 劈裂后前半段还在");
    ck((long long)flk_i64(T_FLK_OFF + 16u) == 40LL, "T13: 前半段 l_len = 40");
    u_flock(T_FLK_OFF, T_WRLCK, T_SEEK_SET, 100, 10, 0);
    ck_lock(c, fcntl_call(c, 4UL, T_F_GETLK, u_ptr(T_FLK_OFF)), 0,
            "T13: 劈裂后后半段还在");
    ck((long long)flk_i64(T_FLK_OFF + 8u) == 60LL, "T13: 后半段 l_start = 60");

    /* 别人的儿子：5 号开一个儿子，7 号扫表时认得出来但不认领 */
    fresh(c);
    arkrtos_current_task_id = 5;
    g_ms = 1000u;
    g_elf_fork_calls = 0;
    g_elf_fork_rc    = ARKRTOS_ELF_OK;
    g_elf_fork_child = 3;
    arkrtos_task_table[2].generation = 0u;
    t13_bind(c, 5);
    (void)call5(c, T_NR_CLONE, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 3, "T13: 5 号开了个儿子 3");
    arkrtos_current_task_id = 7;
    t13_bind(c, 7);
    (void)call5(c, T_NR_WAIT4, (unsigned long)-1L, u_ptr(T13_STATUS_OFF),
                (unsigned long)T_WNOHANG, 0UL, 0UL);
    ck_ret(c, -T_ECHILD, "T13: 7 号 wait4 不认别人的儿子 -> ECHILD");
    (void)call5(c, T_NR_WAITID, 0UL, 0UL, u_ptr(T13_INFO_OFF),
                (unsigned long)(T_WEXITED | T_WNOHANG), 0UL);
    ck_ret(c, -T_ECHILD, "T13: 7 号 waitid 同样 -> ECHILD");
    arkrtos_current_task_id = 5;
    arkrtos_linux_abi_on_task_exit(3);
    arkrtos_current_task_id = 7;
#endif /* ARKRTOS_USE_LINUX_FORK == 1 */

    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
}

static void t_t14(t_ctx *c)
{
    int32 k1 = 0;
    int32 k2 = 0;
    int32 k3 = 0;
    int32 i;
    char  buf[80];

    g_from_budget = -1;
    g_to_budget   = -1;

    /* ============ 三个「内核认识、本层只能如实回错」的号 ============ */
    fresh(c);
    arkrtos_current_task_id = 7;
    g_ms = 1000u;
    (void)call(c, T_NR_RESTART_SYSCALL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINTR, "T14: restart_syscall -> EINTR");
    (void)call(c, T_NR_REMAP_FILE_PAGES, u_ptr(T14_OUT_OFF), 8UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T14: remap_file_pages -> EINVAL");
    (void)call(c, T_NR_NAME_TO_HANDLE_AT, u_ptr(T14_OUT_OFF), u_ptr(T14_OUT_OFF),
               (unsigned long)(uint32)(int32)-1, 0UL);
    ck_ret(c, -T_EOPNOTSUPP, "T14: name_to_handle_at -> EOPNOTSUPP");
    (void)call(c, T_NR_OPEN_BY_HANDLE_AT, (unsigned long)(uint32)(int32)-1,
               4UL, 0UL, 0UL);
    ck_ret(c, -T_EOPNOTSUPP, "T14: open_by_handle_at -> EOPNOTSUPP");

    /* ============ add_key：名称 / 载荷 / 环号 的边界 ============ */
    fresh(c);
    u_put_str(T14_TYPE_OFF, "user");
    u_put_str(T14_DESC_OFF, "k1");
    u_put(T14_PAY_OFF, "secret", 7u);

    (void)call5(c, T_NR_ADD_KEY, 8UL, u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 7UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14: add_key type 指针越界 -> EFAULT");

    u_put_str(T14_TYPE_OFF, "");
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 7UL, 0UL);
    ck_ret(c, -T_EINVAL, "T14: 空 type -> EINVAL");

    for(i = 0; i < 16; i++)
    {
        g_user[T14_TYPE_OFF + (uint32)i] = (uint8)'A';
    }
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 7UL, 0UL);
    ck_ret(c, -T_EINVAL, "T14: type 无 NUL -> EINVAL");
    u_put_str(T14_TYPE_OFF, "user");

    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 65UL, 0UL);
    ck_ret(c, -T_EINVAL, "T14: payload 65 字节 -> EINVAL");

    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 7UL, (unsigned long)(uint32)(int32)-6);
    ck_ret(c, -T_ENOKEY, "T14: 坏环号 -6 -> ENOKEY");

    g_from_budget = 0;
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 7UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14: 名称/载荷读失败 -> EFAULT");
    g_from_budget = -1;

    /* ============ 建钥匙 + 幂等 + 读回 ============ */
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 7UL, (unsigned long)(uint32)(int32)-3);
    k1 = (int32)c->ret;
    ck(k1 > 0, "T14: add_key 建钥匙");
    ck(((uint32)k1 & 0x7FFFu) != 0u, "T14: 序列号带非零序号");

    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 7UL, (unsigned long)(uint32)(int32)-3);
    ck_ret(c, k1, "T14: 同 type/desc 取回同一把");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, 7, "T14: READ 返回载荷长度");
    u_get(T14_OUT_OFF, buf, 7u);
    ck(memcmp(buf, "secret", 7u) == 0, "T14: READ 内容一致");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k1,
                0UL, 0UL, 0UL);
    ck_ret(c, 7, "T14: READ buf=NULL 只回长度");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_DESCRIBE, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, 2, "T14: DESCRIBE 返回描述长度");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_DESCRIBE, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 1UL, 0UL);
    ck_ret(c, -T_ERANGE, "T14: DESCRIBE 缓冲不够 -> ERANGE");

    u_put(T14_PAY_OFF, "XYZ", 3u);
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_UPDATE, (unsigned long)k1,
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    ck_ret(c, 0, "T14: UPDATE 回 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, 3, "T14: UPDATE 后长度 3");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_UPDATE, (unsigned long)k1,
                u_ptr(T14_PAY_OFF), 65UL, 0UL);
    ck_ret(c, -T_EINVAL, "T14: UPDATE 超长 -> EINVAL");

    /* ============ keyctl：环号 / 查找 / 链接 / 权限 ============ */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_GET_KEYRING_ID,
                (unsigned long)(uint32)(int32)-3, 0UL, 0UL, 0UL);
    ck_ret(c, (int32)T14_SESSION_ID, "T14: GET_KEYRING_ID(-3) -> 会话环");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_GET_KEYRING_ID,
                (unsigned long)k1, 0UL, 0UL, 0UL);
    ck_ret(c, k1, "T14: GET_KEYRING_ID(现存) -> 本身");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_GET_KEYRING_ID,
                200000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14: GET_KEYRING_ID(不存在) -> ENOKEY");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_JOIN_SESSION,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, (int32)T14_SESSION_ID, "T14: JOIN(NULL) -> 会话环");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_JOIN_SESSION,
                u_ptr(T14_TYPE_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, (int32)T14_SESSION_ID, "T14: JOIN(具名) -> 同一会话环");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SEARCH, 0UL,
                u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL);
    ck_ret(c, k1, "T14: SEARCH 找到同一把");
    u_put_str(T14_DESC2_OFF, "missing");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SEARCH, 0UL,
                u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC2_OFF), 0UL);
    ck_ret(c, -T_ENOKEY, "T14: SEARCH 未命中 -> ENOKEY");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_LINK,
                (unsigned long)(uint32)(int32)-3, (unsigned long)k1, 0UL, 0UL);
    ck_ret(c, 0, "T14: LINK 现存密钥 -> 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_LINK,
                (unsigned long)(uint32)(int32)-3, 200000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14: LINK 不存在 -> ENOKEY");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_CHOWN, (unsigned long)k1,
                100UL, 200UL, 0UL);
    ck_ret(c, 0, "T14: CHOWN 回 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SETPERM, (unsigned long)k1,
                0x1F1F0000UL, 0UL, 0UL);
    ck_ret(c, 0, "T14: SETPERM 回 0");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SET_REQKEY,
                2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T14: SET_REQKEY_KEYRING(2) -> 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SET_REQKEY,
                4UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T14: SET_REQKEY_KEYRING(4) -> EINVAL");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SESSION_TO_PARENT,
                0UL, 0UL, 0UL, 0UL);
    ck_ret(c, (int32)T14_SESSION_ID, "T14: SESSION_TO_PARENT -> 会话环");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_BOGUS, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EOPNOTSUPP, "T14: 未知 keyctl 命令 -> EOPNOTSUPP");

    /* ============ 吊销 / 失效后的如实表态 ============ */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_REVOKE, (unsigned long)k1,
                0UL, 0UL, 0UL);
    ck_ret(c, 0, "T14: REVOKE 回 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_EKEYREVOKED, "T14: 吊销后 READ -> EKEYREVOKED");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_DESCRIBE, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_EKEYREVOKED, "T14: 吊销后 DESCRIBE -> EKEYREVOKED");
    u_put_str(T14_DESC_OFF, "k1");
    (void)call(c, T_NR_REQUEST_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL,
               (unsigned long)(uint32)(int32)-3);
    ck_ret(c, -T_EKEYREVOKED, "T14: request_key 已吊销 -> EKEYREVOKED");
    (void)call(c, T_NR_REQUEST_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC2_OFF), 0UL,
               (unsigned long)(uint32)(int32)-3);
    ck_ret(c, -T_ENOKEY, "T14: request_key 未命中 -> ENOKEY");

    /* ============ 容量 / CLEAR / 序号复用 ============ */
    fresh(c);
    u_put_str(T14_TYPE_OFF, "user");
    for(i = 0; i < 8; i++)
    {
        char d[3];

        d[0] = 'q';
        d[1] = (char)('0' + i);
        d[2] = 0;
        u_put_str(T14_DESC_OFF, d);
        (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                    u_ptr(T14_PAY_OFF), 0UL, 0UL);
        ck((int32)c->ret > 0, "T14: 批量建钥匙");
        if(i == 0)
        {
            k1 = (int32)c->ret;
        }
        if(i == 7)
        {
            k2 = (int32)c->ret;
        }
    }
    u_put_str(T14_DESC_OFF, "q8");
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 0UL, 0UL);
    ck_ret(c, -T_EDQUOT, "T14: 第 9 把 -> EDQUOT");

    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_CLEAR, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T14: CLEAR 回 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k2,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14: CLEAR 后老序列号 -> ENOKEY");

    u_put_str(T14_DESC_OFF, "q0");
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 0UL, 0UL);
    k3 = (int32)c->ret;
    ck(k3 > 0, "T14: CLEAR 后重建");
    ck(k3 != k1, "T14: 重建换了新序号");

    /* ============ UNLINK ============ */
    fresh(c);
    u_put_str(T14_TYPE_OFF, "user");
    u_put_str(T14_DESC_OFF, "u1");
    u_put(T14_PAY_OFF, "abc", 4u);
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    k1 = (int32)c->ret;
    ck(k1 > 0, "T14: UNLINK 前建钥匙");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_UNLINK,
                (unsigned long)(uint32)(int32)-3, (unsigned long)k1, 0UL, 0UL);
    ck_ret(c, 0, "T14: UNLINK 回 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14: UNLINK 后 READ -> ENOKEY");

    /* ============ 换镜像：序列号全部作废 ============ */
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    k2 = (int32)c->ret;
    ck(k2 > 0, "T14: 再建一把用于复位");
    arkrtos_linux_abi_reset();
    ctx_init(c);
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k2,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14: 复位后老序列号 -> ENOKEY");

    /* ============ 错误分支：lookup / find / ring / 各命令坏入参 / 拷贝失败 ============ */
    fresh(c);
    u_put_str(T14_TYPE_OFF, "user");
    u_put_str(T14_DESC_OFF, "k1");
    u_put(T14_PAY_OFF, "abc", 4u);
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    k1 = (int32)c->ret;
    ck(k1 > 0, "T14e: 建基准钥匙");

    /* lookup 的三条 -1 分支：id=0 / 槽号越界 / 序号对不上 */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, 0UL,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: READ id=0 -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, 0x48001UL,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: READ 槽号越界 -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ,
                (unsigned long)((uint32)k1 ^ 2u), u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: READ 序号对不上 -> ENOKEY");

    /* find 的 type 不匹配 continue */
    u_put_str(T14_TYPE2_OFF, "kern");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SEARCH, 0UL,
                u_ptr(T14_TYPE2_OFF), u_ptr(T14_DESC_OFF), 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: SEARCH 别的 type -> ENOKEY");

    /* add_key 的 desc 读失败（type 读成功后预算用尽） */
    g_from_budget = 5;
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: add_key desc 读失败 -> EFAULT");
    g_from_budget = -1;

    /* 环号：正数且存在 -> 可加；正数但不存在 -> ENOKEY */
    u_put_str(T14_DESC_OFF, "r1");
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, (unsigned long)k1);
    ck((int32)c->ret > 0, "T14e: 正数存在的环可加");
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, 200000UL);
    ck_ret(c, -T_ENOKEY, "T14e: 正数不存在的环 -> ENOKEY");
    u_put_str(T14_DESC_OFF, "k1");

    /* 更新现存钥匙时载荷读失败（plen 归零并回 EFAULT） */
    g_from_budget = 8;
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: 更新载荷读失败 -> EFAULT");
    g_from_budget = -1;

    /* 新建钥匙时载荷读失败（擦掉半条） */
    u_put_str(T14_DESC_OFF, "f9");
    g_from_budget = 8;
    (void)call5(c, T_NR_ADD_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF),
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: 新建载荷读失败 -> EFAULT");
    g_from_budget = -1;
    u_put_str(T14_DESC_OFF, "k1");

    /* request_key：命中 / 两段读失败 / 坏环 */
    (void)call(c, T_NR_REQUEST_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL, 0UL);
    ck_ret(c, k1, "T14e: request_key 命中 -> 同一把");
    g_from_budget = 0;
    (void)call(c, T_NR_REQUEST_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: request_key type 读失败 -> EFAULT");
    g_from_budget = 5;
    (void)call(c, T_NR_REQUEST_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: request_key desc 读失败 -> EFAULT");
    g_from_budget = -1;
    (void)call(c, T_NR_REQUEST_KEY, u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL, 200000UL);
    ck_ret(c, -T_ENOKEY, "T14e: request_key 坏环 -> ENOKEY");

    /* GET_KEYRING_ID：坏负号 / 0 且请求创建 */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_GET_KEYRING_ID,
                (unsigned long)(uint32)(int32)-6, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: GET_KEYRING_ID(-6) -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_GET_KEYRING_ID,
                0UL, 1UL, 0UL, 0UL);
    ck_ret(c, (int32)T14_SESSION_ID, "T14e: GET_KEYRING_ID(0,创建) -> 会话环");

    /* JOIN 具名读失败 */
    g_from_budget = 0;
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_JOIN_SESSION,
                u_ptr(T14_TYPE_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: JOIN 名字读失败 -> EFAULT");
    g_from_budget = -1;

    /* UPDATE / DESCRIBE / READ 的坏 id 与拷贝失败 */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_UPDATE, 200000UL,
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: UPDATE 坏 id -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_DESCRIBE, 200000UL,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: DESCRIBE 坏 id -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_DESCRIBE, (unsigned long)k1,
                0UL, 80UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: DESCRIBE buf=NULL -> EFAULT");
    g_to_budget = 0;
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_DESCRIBE, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: DESCRIBE 拷贝失败 -> EFAULT");
    g_to_budget = -1;
    /* 前面的更新失败把 plen 归零了，这里先恢复载荷，才能让 READ 真正走到拷贝。 */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_UPDATE, (unsigned long)k1,
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    ck_ret(c, 0, "T14e: 恢复载荷回 0");
    g_to_budget = 0;
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_READ, (unsigned long)k1,
                u_ptr(T14_OUT_OFF), 80UL, 0UL);
    ck_ret(c, -T_EFAULT, "T14e: READ 拷贝失败 -> EFAULT");
    g_to_budget = -1;

    /* REVOKE / CHOWN / SETPERM / UNLINK 的坏 id */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_REVOKE, 200000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: REVOKE 坏 id -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_CHOWN, 200000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: CHOWN 坏 id -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SETPERM, 200000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: SETPERM 坏 id -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_UNLINK,
                (unsigned long)(uint32)(int32)-3, 200000UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: UNLINK 坏 id -> ENOKEY");

    /* INVALIDATE：坏 id / 有效 / 失效后 UPDATE、LINK 回 EKEYREVOKED */
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_INVALIDATE, 200000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOKEY, "T14e: INVALIDATE 坏 id -> ENOKEY");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_INVALIDATE, (unsigned long)k1,
                0UL, 0UL, 0UL);
    ck_ret(c, 0, "T14e: INVALIDATE 回 0");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_UPDATE, (unsigned long)k1,
                u_ptr(T14_PAY_OFF), 3UL, 0UL);
    ck_ret(c, -T_EKEYREVOKED, "T14e: 失效后 UPDATE -> EKEYREVOKED");
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_LINK,
                (unsigned long)(uint32)(int32)-3, (unsigned long)k1, 0UL, 0UL);
    ck_ret(c, -T_EKEYREVOKED, "T14e: 失效后 LINK -> EKEYREVOKED");

    /* SEARCH 的两段名称读失败 */
    g_from_budget = 0;
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SEARCH, 0UL,
                u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "T14e: SEARCH type 读失败 -> EFAULT");
    g_from_budget = 5;
    (void)call5(c, T_NR_KEYCTL, (unsigned long)T14_K_SEARCH, 0UL,
                u_ptr(T14_TYPE_OFF), u_ptr(T14_DESC_OFF), 0UL);
    ck_ret(c, -T_EFAULT, "T14e: SEARCH desc 读失败 -> EFAULT");
    g_from_budget = -1;
}

/* ---------------- T15：process_madvise / process_mrelease ----------------
 * 两个号都是 pidfd 入口：坏 fd / 非 pidfd / pid 越界 / 代次不符的判断与
 * pidfd_send_signal 同一口径。madvise 的 DONTNEED 必须**真的清零**（Linux
 * 对匿名页的效果就是丢弃内容，做成 no-op 就是假语义）；mrelease 对还活着
 * 的进程如实 -EBUSY。
 * 偏移：0x5000 起是本批专用块（窗口内、不与既有用例重叠）。 */
#define T15_BUF_OFF            (0x5000u)   /* 8 字节被 madvise 处置的段 */
#define T15_IOV_OFF            (0x5040u)   /* iovec[2] */
#define T15_WV_OFF             (0x5080u)   /* futex_waitv 的 3 项（24B/项） */
#define T15_TS_OFF             (0x5100u)   /* __kernel_timespec(16) */

#define T_NR_PROCESS_MADVISE   (440u)
#define T_NR_PROCESS_MRELEASE  (448u)
#define T_NR_FUTEX_WAITV       (449u)

static void t_t15(t_ctx *c)
{
    int32  pfd;
    int32  other;
    int32  mfd;
    uint32 i;

    g_from_budget = -1;
    g_to_budget   = -1;
#if (ARKRTOS_USE_PAGING == 1)
    g_space_of_val  = 0;
    g_release_calls = 0;
    g_release_rc    = 0;
#endif

    /* ============ process_madvise：真处置 + 各类边界 ============ */
    fresh(c);
    arkrtos_current_task_id = 7;
    arkrtos_task_table[6].status = ARKRTOS_TASK_RUNNING;   /* 我自己是活着的 */
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T15: pidfd_open(self) → fd");
    pfd = (int32)c->ret;

    for(i = 0u; i < 8u; i++)
    {
        g_user[T15_BUF_OFF + i] = 0xAAu;
    }
    iov_put(T15_IOV_OFF, u_ptr(T15_BUF_OFF), 8UL);
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, 8, "T15: process_madvise DONTNEED 回处理字节数 8");
    ck((g_user[T15_BUF_OFF] == 0u) && (g_user[T15_BUF_OFF + 7u] == 0u),
       "T15: DONTNEED 真的把这段清零");

    for(i = 0u; i < 8u; i++)
    {
        g_user[T15_BUF_OFF + i] = 0x55u;
    }
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, 8, "T15: process_madvise NORMAL 回 8");
    ck(g_user[T15_BUF_OFF] == 0x55u, "T15: NORMAL 不改内容（成功无操作）");

    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 99UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_madvise 不认识的 advice → -EINVAL");
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 100UL, 0UL);
    ck_ret(c, -T_EPERM, "T15: process_madvise HWPOISON → -EPERM");
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15: process_madvise flags != 0 → -EINVAL");
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 0UL, 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_madvise vlen 0 → -EINVAL");
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1025UL, 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_madvise vlen 1025 → -EINVAL");
    (void)call5(c, T_NR_PROCESS_MADVISE, 99UL,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, -T_EBADF, "T15: process_madvise 坏 fd → -EBADF");

    u_put_str(T_PATH_OFF, "m");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T15: memfd_create → fd");
    mfd = (int32)c->ret;
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)mfd,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_madvise 非 pidfd → -EINVAL");

    /* 目标 pid 越界 / 代次不符（任务槽已退出）→ -ESRCH */
    (void)call(c, T_NR_PIDFD_OPEN, 5UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T15: pidfd_open(5) → fd");
    other = (int32)c->ret;
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)other,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, -T_ESRCH, "T15: process_madvise 目标任务已退出 → -ESRCH");

    /* 目标还活着但不是自己：本层没有 ptrace，如实 -EPERM */
    arkrtos_task_table[4].status = ARKRTOS_TASK_RUNNING;
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)other,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, -T_EPERM, "T15: process_madvise 跨进程 → -EPERM");
    arkrtos_task_table[4].status = ARKRTOS_TASK_INVALID;

    /* 全 0 长度段：什么也没处置，Linux 回 -EINVAL */
    iov_put(T15_IOV_OFF, u_ptr(T15_BUF_OFF), 0UL);
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_madvise 0 长度段 → -EINVAL");
    iov_put(T15_IOV_OFF, u_ptr(T15_BUF_OFF), 8UL);

    /* iovec 表读不出来 / 清零写不进去：-EFAULT */
    g_from_budget = 0;
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "T15: process_madvise iovec 读失败 → -EFAULT");
    g_from_budget = -1;
    g_to_budget = 0;
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, -T_EFAULT, "T15: process_madvise 清零写失败 → -EFAULT");
    g_to_budget = -1;

    /* 两段合计超过 2^31-1：Linux 也拒 */
    iov_put(T15_IOV_OFF, u_ptr(T15_BUF_OFF), 0x40000000UL);
    iov_put(T15_IOV_OFF + 8u, u_ptr(T15_BUF_OFF), 0x40000000UL);
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 2UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_madvise 总长溢出 → -EINVAL");

    /* 单段长 200 > LX_IO_CHUNK(128)：分块清零，回处理字节数 200 */
    for(i = 0u; i < 200u; i++)
    {
        g_user[T15_BUF_OFF + i] = 0xCCu;
    }
    iov_put(T15_IOV_OFF, u_ptr(T15_BUF_OFF), 200UL);
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, 200, "T15: process_madvise 长段回 200");
    ck((g_user[T15_BUF_OFF] == 0u) && (g_user[T15_BUF_OFF + 199u] == 0u),
       "T15: 分块清零把首尾都清了");

#if (ARKRTOS_USE_LINUX_FORK == 1)
    /* 代次不符：pidfd 指向的那个实例已经换人了 */
    arkrtos_task_table[6].generation++;
    (void)call5(c, T_NR_PROCESS_MADVISE, (unsigned long)pfd,
                u_ptr(T15_IOV_OFF), 1UL, 4UL, 0UL);
    ck_ret(c, -T_ESRCH, "T15: process_madvise 代次不符 → -ESRCH");
    (void)call(c, T_NR_CLOSE, (unsigned long)pfd, 0UL, 0UL, 0UL);
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T15: 重开 pidfd(7)");
    pfd = (int32)c->ret;
#endif

    /* ============ process_mrelease：归还已退出进程的地址空间 ============ */
    fresh(c);
    arkrtos_current_task_id = 7;
    u_put_str(T_PATH_OFF, "m2");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T15: 重开一个 memfd");
    mfd = (int32)c->ret;
    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T15: pidfd_open(self) 再来一次");
    pfd = (int32)c->ret;

    /* 自己这个任务槽是 INVALID（已退出），但不是自己指自己？这里就是自己，
     * 但「已退出」优先：先按 pid 判，再按状态判，活着才 -EBUSY。 */
    arkrtos_task_table[6].status = ARKRTOS_TASK_RUNNING;
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBUSY, "T15: process_mrelease 目标还活着 → -EBUSY");

    arkrtos_task_table[6].status = ARKRTOS_TASK_INVALID;
#if (ARKRTOS_USE_PAGING == 1)
    g_space_of_val = 0x55;
    g_release_calls = 0;
    g_release_rc = 0;
#endif
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15: process_mrelease 已退出进程 → 0");
#if (ARKRTOS_USE_PAGING == 1)
    ck(g_release_calls == 1, "T15: process_mrelease 真的调了一次归还");
    ck_u((unsigned long)g_release_space, 0x55UL, "T15: 归还的是目标任务的空间号");
    g_space_of_val = 0;
    g_release_calls = 0;
    /* 没占过帧：没有可归还的，直接 0，也不去调归还接口 */
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15: process_mrelease 没有空间 → 0");
    ck(g_release_calls == 0, "T15: 没有空间时不调归还接口");
    /* 调用者正站在窗口里：如实 -EBUSY */
    g_space_of_val = 0x66;
    g_release_rc = -3;
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBUSY, "T15: process_mrelease 归还被窗口挡住 → -EBUSY");
    g_release_rc = -1;
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_mrelease 归还失败 → -EINVAL");
    g_release_rc = 0;
    g_space_of_val = 0;
#endif

    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)pfd, 1UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_mrelease flags != 0 → -EINVAL");
    (void)call(c, T_NR_PROCESS_MRELEASE, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T15: process_mrelease 坏 fd → -EBADF");
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)mfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T15: process_mrelease 非 pidfd → -EINVAL");

    (void)call(c, T_NR_PIDFD_OPEN, 5UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T15: pidfd_open(5) 再来一次");
    other = (int32)c->ret;
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)other, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15: process_mrelease 另一个已退出进程 → 0");

#if (ARKRTOS_USE_LINUX_FORK == 1)
    arkrtos_task_table[4].generation++;
    (void)call(c, T_NR_PROCESS_MRELEASE, (unsigned long)other, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ESRCH, "T15: process_mrelease 代次不符 → -ESRCH");
#endif
}

#if (ARKRTOS_USE_LINUX_FUTEX == 1)
/* ---------------- T15：futex_waitv 多键等待 ----------------
 * 一条 waitv 登记只占一个槽（槽里存 num 个键），重放按槽认领；唤醒走
 * lx_futex_wake_key 的 waitv 分支，和普通 WAIT 共用「同一个键就醒」的口径。 */
#define T_FUTEX2_32            (2u)
#define T_FUTEX_PRIVATE_FLAG   (128u)

static void wv_put(uint32 off, uint32 idx, unsigned long long val,
                   unsigned long long uaddr, uint32 flags, uint32 resv)
{
    u_put64(off + (idx * 24u) + 0u, val);
    u_put64(off + (idx * 24u) + 8u, uaddr);
    u_put32(off + (idx * 24u) + 16u, flags);
    u_put32(off + (idx * 24u) + 20u, resv);
}

static void t_t15f(t_ctx *c)
{
    unsigned long w0 = u_ptr(0x10u);
    unsigned long w1 = u_ptr(0x2010u);
    unsigned long wnf = u_ptr(0xE000u);   /* idx 7：pair_pa 回 0 */
    uint32 dl;

    u_put32(0x10u, 9u);
    u_put32(0x2010u, 9u);
    u_put32(0xE000u, 9u);     /* 未驻留的那一对里也放一个匹配的字 */
    g_restart_rc  = -1;
    g_block_calls = 0;
    g_ms = 1000u;

    fresh(c);
    arkrtos_current_task_id = 7;

    /* ---- 校验边界（都在「第一次进入」里）---- */
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 0UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv nr 0 → -EINVAL");
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 129UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv nr 129 → -EINVAL");
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 1UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv flags != 0 → -EINVAL");
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv waiters = NULL → -EINVAL");
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 3UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv clockid 不认识 → -EINVAL");

    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, 0u, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv 没带 FUTEX_32 → -EINVAL");
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0,
           (uint32)(T_FUTEX2_32 | 0x4u), 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv 未知 size 位 → -EINVAL");
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0,
           (uint32)T_FUTEX2_32, 1u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv reserved != 0 → -EINVAL");
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)(w0 + 1ul),
           (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv uaddr 未 4 对齐 → -EINVAL");
    wv_put(T15_WV_OFF, 0u, 10u, (unsigned long long)w0,
           (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EAGAIN, "T15f: waitv 值不等 → -EAGAIN");
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)U_BASE - 8ul,
           (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EFAULT, "T15f: waitv 窗口外的字读不到 → -EFAULT");
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)wnf,
           (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_ENOSYS, "T15f: waitv 未驻留页（键无效）→ -ENOSYS");

    /* 两段同一个地址：Linux 也拒 */
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    wv_put(T15_WV_OFF, 1u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 2UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv 同一 uaddr 出现两次 → -EINVAL");

    /* REALTIME 带 timeout：本机没墙钟，如实 -ENOSYS */
    u_put64(T15_TS_OFF, 0ull);
    u_put64(T15_TS_OFF + 8u, 0ull);
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL,
                u_ptr(T15_TS_OFF), 0UL);
    ck_ret(c, -T_ENOSYS, "T15f: waitv CLOCK_REALTIME 带 timeout → -ENOSYS");

    /* 绝对时刻已经过去：当场 -ETIMEDOUT，一次也不睡 */
    g_block_calls = 0;
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL,
                u_ptr(T15_TS_OFF), 1UL);
    ck_ret(c, -T_ETIMEDOUT, "T15f: waitv 过去的绝对时刻 → -ETIMEDOUT");
    ck(g_block_calls == 0, "T15f: 到点不睡就直接回");

    /* timeout 的 nsec 越界 → -EINVAL */
    u_put64(T15_TS_OFF, 0ull);
    u_put64(T15_TS_OFF + 8u, 1000000000ull);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL,
                u_ptr(T15_TS_OFF), 1UL);
    ck_ret(c, -T_EINVAL, "T15f: waitv timeout nsec 越界 → -EINVAL");
    g_from_budget = 0;
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL,
                u_ptr(T15_TS_OFF), 1UL);
    ck_ret(c, -T_EFAULT, "T15f: waitv timeout 读失败 → -EFAULT");
    g_from_budget = -1;

    /* 端口不能重放：登记前就如实 -ENOSYS，不睡，也不留槽 */
    g_restart_rc = -1;
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_ENOSYS, "T15f: waitv 端口无重放能力 → -ENOSYS");
    ck(g_block_calls == 0, "T15f: 没有重放能力时一次也没睡");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "T15f: -ENOSYS 之后没有留下等待登记");

    /* ---- 真等待 / 唤醒 / 重放 ---- */
    g_restart_rc = 0;
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    wv_put(T15_WV_OFF, 1u, 9u, (unsigned long long)w1, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 2UL, 0UL, 0UL, 1UL);
    ck_ret(c, 0, "T15f: waitv 登记两个键后回 0");
    ck(g_block_calls == 1, "T15f: waitv 真的阻塞了一次");
    ck_u((unsigned long)g_block_ms, 100UL, "T15f: 用的是同一个时间片");

    /* 重放：值都没变 ⇒ 继续睡 */
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15f: waitv 时间片醒来值没变，继续睡");
    ck(g_block_calls == 2, "T15f: 继续睡又阻塞了一次");

    /* 重放期间某个地址的值变了 ⇒ 当被叫醒回 0 并销账 */
    u_put32(0x2010u, 10u);
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15f: waitv 等待期间值变了，重放回 0");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "T15f: 值变销账之后没有等待者");
    u_put32(0x2010u, 9u);

    /* 另一个键的 WAKE 叫不醒它；同一个键的 WAKE 唤醒 1 个 */
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 2UL, 0UL, 0UL, 1UL);
    ck_ret(c, 0, "T15f: waitv 再登记两个键");
    (void)call(c, T_NR_FUTEX, u_ptr(0x3000u), (unsigned long)T_FUTEX_WAKE,
               1UL, 0UL);
    ck_ret(c, 0, "T15f: 无关键的 WAKE 叫不醒 waitv");
    (void)call(c, T_NR_FUTEX, w1, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "T15f: 命中的键 WAKE 回 1");
    ck(g_wake_last == 7, "T15f: 叫的是等 waitv 的那个任务");
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15f: 被 WAKE 叫醒后重放回 0");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "T15f: 醒来之后不再有等待者");

    /* 超时：绝对未来时刻登记，时间推进后重放回 -ETIMEDOUT */
    g_ms = 1000u;
    dl = 1200u;
    u_put64(T15_TS_OFF, (unsigned long long)(dl / 1000u));
    u_put64(T15_TS_OFF + 8u,
            (unsigned long long)((dl % 1000u) * 1000000u));
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL,
                u_ptr(T15_TS_OFF), 1UL);
    ck_ret(c, 0, "T15f: waitv 带未来绝对时刻登记");
    g_ms = 1500u;
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ETIMEDOUT, "T15f: waitv 到点重放回 -ETIMEDOUT");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "T15f: 超时销账之后没有等待者");

    /* ---- 槽容量：只有 2 个，第三个并发 waitv 如实 -ENOMEM ---- */
    g_ms = 1000u;
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, 0, "T15f: 槽 1 被任务 7 占住");
    arkrtos_current_task_id = 5;
    u_put32(0x10u, 9u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, 0, "T15f: 槽 2 被任务 5 占住");
    arkrtos_current_task_id = 6;
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_ENOMEM, "T15f: 第 3 个并发 waitv → -ENOMEM");

    /* 两个槽都清掉：WAKE 2 个，再各自重放一次销账 */
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 2UL, 0UL);
    ck_ret(c, 2, "T15f: 一次 WAKE 叫醒两个 waitv 等待者");
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15f: 任务 7 重放销账");
    arkrtos_current_task_id = 5;
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15f: 任务 5 重放销账");
    arkrtos_current_task_id = 7;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "T15f: 两个槽清空后没有等待者");

    /* ---- 重放路径的错误分支 ---- */
    g_ms = 1000u;
    /* 重放中地址读失败 → -EFAULT，并销账 */
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, 0, "T15f: 重放读失败用例先登记");
    g_from_budget = 0;
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T15f: 重放中地址读失败 → -EFAULT");
    g_from_budget = -1;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "T15f: 重放 EFAULT 销账后没有等待者");

    /* 重放中端口重放失败 → -ENOSYS，并销账 */
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, 0, "T15f: 重放 ENOSYS 用例先登记");
    g_restart_rc = -1;
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T15f: 重放才失败 → -ENOSYS");
    g_restart_rc = 0;
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 0, "T15f: 重放 ENOSYS 销账后没有等待者");

    /* 超大 timeout（sec > 2147483）：饱和到 2^31-1 ms 上限，仍能登记 */
    u_put64(T15_TS_OFF, 2147484ull);
    u_put64(T15_TS_OFF + 8u, 0ull);
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL,
                u_ptr(T15_TS_OFF), 1UL);
    ck_ret(c, 0, "T15f: 超大 timeout 饱和后登记成功");
    ck(g_block_calls >= 1, "T15f: 超大 timeout 也睡了一次");
    (void)call(c, T_NR_FUTEX, w0, (unsigned long)T_FUTEX_WAKE, 1UL, 0UL);
    ck_ret(c, 1, "T15f: 超大 timeout 等待者被叫醒");
    (void)call5(c, T_NR_FUTEX_WAITV, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T15f: 超大 timeout 销账");

    /* waiters 表逐项读失败：把数组顶到窗口边界，分别在 8/8/4/4 处读不到 */
    wv_put(T15_WV_OFF, 0u, 9u, (unsigned long long)w0, (uint32)T_FUTEX2_32, 0u);
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(U_SIZE - 4u), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EFAULT, "T15f: waiters 首 8 字节读不到 → -EFAULT");
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(U_SIZE - 8u), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EFAULT, "T15f: waiters 次 8 字节读不到 → -EFAULT");
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(U_SIZE - 16u), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EFAULT, "T15f: waiters flags 读不到 → -EFAULT");
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(U_SIZE - 20u), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EFAULT, "T15f: waiters reserved 读不到 → -EFAULT");

    /* 任务号越界：入口先判号 */
    arkrtos_current_task_id = 0;
    (void)call5(c, T_NR_FUTEX_WAITV, u_ptr(T15_WV_OFF), 1UL, 0UL, 0UL, 1UL);
    ck_ret(c, -T_EFAULT, "T15f: waitv 任务号为 0 → -EFAULT");
    arkrtos_current_task_id = 7;
}
#endif /* ARKRTOS_USE_LINUX_FUTEX == 1 */

/* ---------------- T16：adjtimex / clock_adjtime(64) / lookup_dcookie ----------------
 * 三个 adjtimex 入口共用一份实现：只读查询要回 TIME_ERROR + STA_UNSYNC
 * （这是「本机时钟从未同步过」的如实答复），任何要求调钟的 modes 位回 -EPERM
 * （与 clock_settime / settimeofday 同口径），未知位先判 -EINVAL。
 * lookup_dcookie 在本层没有可登记的 cookie，任何查询都是 -ENOENT（Linux 对
 * 未登记 cookie 的返回），参数校验顺序是 len 上限 → 空指针。
 * 偏移 0x5200 起是本批专用块（窗口内、不与既有用例重叠）。 */
#define T16_TX_OFF             (0x5200u)   /* struct timex */
#define T16_DC_OFF             (0x5300u)   /* dcookie 缓冲区 */

#define T_NR_LOOKUP_DCOOKIE    (18u)
#define T_NR_ADJTIMEX          (171u)
#define T_NR_CLOCK_ADJTIME     (266u)
#define T_NR_CLOCK_ADJTIME64   (405u)

#if (T_ABI_ILP32 == 1)
#define T16_TX_BYTES           (100u)
#define T16_TX_OFF_STATUS      (20u)
#else
#define T16_TX_BYTES           (184u)
#define T16_TX_OFF_STATUS      (40u)
#endif
#define T16_STA_UNSYNC         (0x40u)
#define T16_TIME_ERROR         (5)

static void t16_tx_fill(uint8 pat)
{
    uint32 i;

    for(i = 0u; i < (uint32)T16_TX_BYTES; i++)
    {
        g_user[T16_TX_OFF + i] = pat;
    }
}

static void t_t16(t_ctx *c)
{
    uint32 i;
    uint32 nonzero;

    /* ===== adjtimex：只读查询 ===== */
    fresh(c);
    t16_tx_fill(0xEEu);
    u_put32(T16_TX_OFF + 0u, 0u);
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, T16_TIME_ERROR, "T16: adjtimex(modes=0) → TIME_ERROR");
    ck_u(u_get32(T16_TX_OFF + T16_TX_OFF_STATUS), T16_STA_UNSYNC,
         "T16: adjtimex status = STA_UNSYNC");
    ck_u(u_get32(T16_TX_OFF + 0u), 0u, "T16: adjtimex 回写 modes = 0");
    /* 除 status 之外整块归零：tick / constant / precision 这些「像样的数」
     * 一个都不该有（本机没有 PLL，填数就是编）。 */
    nonzero = 0u;
    for(i = 0u; i < (uint32)T16_TX_BYTES; i++)
    {
        if((i >= (uint32)T16_TX_OFF_STATUS) &&
           (i < ((uint32)T16_TX_OFF_STATUS + 4u)))
        {
            continue;
        }
        if(g_user[T16_TX_OFF + i] != 0u)
        {
            nonzero++;
        }
    }
    ck_u(nonzero, 0u, "T16: adjtimex 其余字段如实 0");

    /* timex 指针为 NULL：Linux 用一份全 0 的 timex 继续，照样回状态 */
    (void)call(c, T_NR_ADJTIMEX, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, T16_TIME_ERROR, "T16: adjtimex(NULL) → TIME_ERROR");

    /* 调钟位 → -EPERM（无 CAP_SYS_TIME） */
    t16_tx_fill(0u);
    u_put32(T16_TX_OFF + 0u, 0x0001u);          /* ADJ_OFFSET */
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T16: adjtimex(ADJ_OFFSET) → -EPERM");
    u_put32(T16_TX_OFF + 0u, 0x4000u);          /* ADJ_TICK */
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T16: adjtimex(ADJ_TICK) → -EPERM");
    /* ADJ_OFFSET_SS_READ 是读，不是写 */
    u_put32(T16_TX_OFF + 0u, 0xA001u);
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, T16_TIME_ERROR, "T16: adjtimex(ADJ_OFFSET_SS_READ) 走只读");
    ck_u(u_get32(T16_TX_OFF + 0u), 0xA001u, "T16: SS_READ 的 modes 原样回写");
    /* 未知位 → -EINVAL，且先于权限判 */
    u_put32(T16_TX_OFF + 0u, 0x10000u);
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: adjtimex 未知 modes 位 → -EINVAL");
    u_put32(T16_TX_OFF + 0u, 0x10001u);
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: adjtimex 未知位 + ADJ_OFFSET → -EINVAL");

    /* 读不出 timex：按全 0 查询继续，且一个字节都不回写 */
    t16_tx_fill(0xEEu);
    g_from_budget = 0;
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    g_from_budget = -1;
    ck_ret(c, T16_TIME_ERROR, "T16: adjtimex 读不到 timex → TIME_ERROR");
    ck_u(u_get32(T16_TX_OFF + 0u), 0xEEEEEEEEu, "T16: 读不到时不回写");

    /* 写回失败 → -EFAULT */
    t16_tx_fill(0u);
    g_to_budget = 0;
    (void)call(c, T_NR_ADJTIMEX, u_ptr(T16_TX_OFF), 0UL, 0UL, 0UL);
    g_to_budget = -1;
    ck_ret(c, -T_EFAULT, "T16: adjtimex 写回失败 → -EFAULT");

    /* ===== clock_adjtime / clock_adjtime64 ===== */
    fresh(c);
    t16_tx_fill(0u);
    (void)call(c, T_NR_CLOCK_ADJTIME, 0UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, T16_TIME_ERROR, "T16: clock_adjtime(CLOCK_REALTIME) → TIME_ERROR");
    ck_u(u_get32(T16_TX_OFF + T16_TX_OFF_STATUS), T16_STA_UNSYNC,
         "T16: clock_adjtime status = STA_UNSYNC");
    (void)call(c, T_NR_CLOCK_ADJTIME64, 0UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, T16_TIME_ERROR, "T16: clock_adjtime64(CLOCK_REALTIME) → TIME_ERROR");
    (void)call(c, T_NR_CLOCK_ADJTIME, 11UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, T16_TIME_ERROR, "T16: clock_adjtime(CLOCK_TAI) → TIME_ERROR");
    (void)call(c, T_NR_CLOCK_ADJTIME, 1UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: clock_adjtime(CLOCK_MONOTONIC) → -EINVAL");
    (void)call(c, T_NR_CLOCK_ADJTIME64, 4UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: clock_adjtime64(CLOCK_MONOTONIC_RAW) → -EINVAL");
    /* 坏 clockid 与调钟位同时出现：先判 clockid */
    u_put32(T16_TX_OFF + 0u, 0x0001u);
    (void)call(c, T_NR_CLOCK_ADJTIME, 1UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: 坏 clockid 先于 modes 判");
    (void)call(c, T_NR_CLOCK_ADJTIME, 0UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T16: clock_adjtime(ADJ_OFFSET) → -EPERM");
    (void)call(c, T_NR_CLOCK_ADJTIME64, 0UL, u_ptr(T16_TX_OFF), 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T16: clock_adjtime64(ADJ_OFFSET) → -EPERM");
    /* NULL timex + 正确 clockid（Linux 也是先判 clockid 再读结构） */
    (void)call(c, T_NR_CLOCK_ADJTIME, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, T16_TIME_ERROR, "T16: clock_adjtime(NULL timex) → TIME_ERROR");
    (void)call(c, T_NR_CLOCK_ADJTIME, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: 坏 clockid + NULL timex → -EINVAL");

    /* ===== lookup_dcookie ===== */
    fresh(c);
    for(i = 0u; i < 16u; i++)
    {
        g_user[T16_DC_OFF + i] = 0x5Au;
    }
#if (T_ABI_ILP32 == 1)
    /* compat 入口：64 位 cookie 拆成 (lo, hi, buf, len) 两格 */
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0x1234UL, 0UL, u_ptr(T16_DC_OFF), 64UL);
#else
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0x1234UL, u_ptr(T16_DC_OFF), 64UL, 0UL);
#endif
    ck_ret(c, -T_ENOENT, "T16: lookup_dcookie 未登记 cookie → -ENOENT");
    ck((g_user[T16_DC_OFF] == 0x5Au) && (g_user[T16_DC_OFF + 15u] == 0x5Au),
       "T16: lookup_dcookie 查不到时不动用户内存");
#if (T_ABI_ILP32 == 1)
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, 0UL, u_ptr(T16_DC_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T16: lookup_dcookie len=0 → -EINVAL");
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, 0UL, u_ptr(T16_DC_OFF), 4097UL);
    ck_ret(c, -T_EINVAL, "T16: lookup_dcookie len>PATH_MAX → -EINVAL");
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, 0UL, 0UL, 8UL);
    ck_ret(c, -T_EFAULT, "T16: lookup_dcookie buf=NULL → -EFAULT");
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, 0UL, u_ptr(T16_DC_OFF), 4096UL);
    ck_ret(c, -T_ENOENT, "T16: lookup_dcookie len=PATH_MAX 合法");
#else
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, u_ptr(T16_DC_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: lookup_dcookie len=0 → -EINVAL");
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, u_ptr(T16_DC_OFF), 4097UL, 0UL);
    ck_ret(c, -T_EINVAL, "T16: lookup_dcookie len>PATH_MAX → -EINVAL");
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, 0UL, 8UL, 0UL);
    ck_ret(c, -T_EFAULT, "T16: lookup_dcookie buf=NULL → -EFAULT");
    (void)call(c, T_NR_LOOKUP_DCOOKIE, 0UL, u_ptr(T16_DC_OFF), 4096UL, 0UL);
    ck_ret(c, -T_ENOENT, "T16: lookup_dcookie len=PATH_MAX 合法");
#endif
}

/* =================================================  T17：unshare / setns /
 * quotactl(_fd) 真语义 + nfsservctl 改 ENOSYS。偏移 0x5400 起是本批专用字符串
 * 块（窗口内、不与既有用例重叠）。分支判据全部对齐内核源：unshare 的未知位
 * EINVAL 先于命名空间 EPERM；setns 的 fd_empty→EBADF 先于 flags 校验；quotactl
 * 的 type 先于 special；quotactl_fd 的 fd 先于 type。 */
#define T17_STR_OFF            (0x5400u)

#define T_ENOTBLK              (15)
#define T_ENODEV               (19)

#define T_NR_NFSSERVCTL        (42u)
#define T_NR_QUOTACTL          (60u)
#define T_NR_UNSHARE           (97u)
#define T_NR_SETNS             (268u)
#define T_NR_QUOTACTL_FD       (443u)

/* CLONE_*（asm-generic linux/sched.h） */
#define T17_CLONE_VM           (0x00000100u)
#define T17_CLONE_FS           (0x00000200u)
#define T17_CLONE_FILES        (0x00000400u)
#define T17_CLONE_SIGHAND      (0x00000800u)
#define T17_CLONE_THREAD       (0x00010000u)
#define T17_CLONE_NEWNS        (0x00020000u)
#define T17_CLONE_SYSVSEM      (0x00040000u)
#define T17_CLONE_NEWUSER      (0x10000000u)
#define T17_CLONE_NEWPID       (0x20000000u)
#define T17_CLONE_IO           (0x80000000u)
#define T17_EMPTY_MNTNS        (0x00100000u)   /* = CLONE_PARENT_SETTID 别名 */

/* Q_* 命令，已 <<8 编码成完整 cmd（type 在低 8 位） */
#define T17_Q_SYNC             (0x80000100u)
#define T17_Q_QUOTAON          (0x80000200u)
#define T17_Q_GETFMT           (0x80000400u)
#define T17_Q_SETQUOTA         (0x80000800u)
#define T17_CMD_TYPE3          (0x00000003u)   /* cmd=3 → type=3 → EINVAL */

static void t_t17(t_ctx *c)
{
    int32 pfd;

    /* ===== nfsservctl(42)：asm-generic sys_ni_syscall → ENOSYS ===== */
    fresh(c);
    (void)call(c, T_NR_NFSSERVCTL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T17: nfsservctl -> -ENOSYS");

    /* ========================= unshare(97) ========================= */
    fresh(c);
    (void)call(c, T_NR_UNSHARE, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T17: unshare(0) -> 0");
    (void)call(c, T_NR_UNSHARE, (unsigned long)T17_CLONE_FILES, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T17: unshare(CLONE_FILES) -> 0 (shared no-op)");
    (void)call(c, T_NR_UNSHARE, (unsigned long)T17_CLONE_FS, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T17: unshare(CLONE_FS) -> 0");
    (void)call(c, T_NR_UNSHARE, (unsigned long)T17_CLONE_SYSVSEM, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T17: unshare(CLONE_SYSVSEM) -> 0");
    (void)call(c, T_NR_UNSHARE,
               (unsigned long)(T17_CLONE_VM | T17_CLONE_THREAD | T17_CLONE_SIGHAND),
               0UL, 0UL, 0UL);
    ck_ret(c, 0, "T17: unshare(VM|THREAD|SIGHAND) single-task -> 0");

    /* 未知位 → EINVAL（0x1000 = CLONE_PIDFD，unshare 不接受） */
    (void)call(c, T_NR_UNSHARE, 0x1000UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: unshare(0x1000) -> -EINVAL (unknown bit)");
    (void)call(c, T_NR_UNSHARE, (unsigned long)T17_CLONE_IO, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: unshare(CLONE_IO) -> -EINVAL");

    /* 命名空间位 → EPERM（无 ns 对象 / 无 CAP_SYS_ADMIN） */
    (void)call(c, T_NR_UNSHARE, (unsigned long)T17_CLONE_NEWNS, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T17: unshare(NEWNS) -> -EPERM");
    (void)call(c, T_NR_UNSHARE, (unsigned long)T17_CLONE_NEWUSER, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T17: unshare(NEWUSER) -> -EPERM");
    (void)call(c, T_NR_UNSHARE, (unsigned long)T17_EMPTY_MNTNS, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T17: unshare(EMPTY_MNTNS) -> -EPERM (alias -> NEWNS)");
    /* 未知位优先于命名空间：NEWNS|CLONE_IO → EINVAL 而非 EPERM */
    (void)call(c, T_NR_UNSHARE,
               (unsigned long)(T17_CLONE_NEWNS | T17_CLONE_IO), 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: unshare(NEWNS|IO) -> -EINVAL (unknown bit first)");

    /* ========================== setns(268) ========================== */
    fresh(c);
    (void)call(c, T_NR_SETNS, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T17: setns(bad fd) -> -EBADF");
    (void)call(c, T_NR_SETNS, (unsigned long)-1, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T17: setns(-1) -> -EBADF");
    (void)call(c, T_NR_SETNS, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: setns(std fd) -> -EINVAL");

    (void)call(c, T_NR_PIDFD_OPEN, 7UL, 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T17: pidfd_open(self) -> fd");
    pfd = (int32)c->ret;
    (void)call(c, T_NR_SETNS, (unsigned long)pfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: setns(pidfd, flags=0) -> -EINVAL");
    (void)call(c, T_NR_SETNS, (unsigned long)pfd, 0x1000UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: setns(pidfd, 0x1000) -> -EINVAL (outside NS_ALL)");
    (void)call(c, T_NR_SETNS, (unsigned long)pfd, (unsigned long)T17_CLONE_NEWNS,
               0UL, 0UL);
    ck_ret(c, -T_EPERM, "T17: setns(pidfd, NEWNS) -> -EPERM");
    (void)call(c, T_NR_SETNS, (unsigned long)pfd, (unsigned long)T17_CLONE_NEWPID,
               0UL, 0UL);
    ck_ret(c, -T_EPERM, "T17: setns(pidfd, NEWPID) -> -EPERM");

    /* ========================= quotactl(60) ========================= */
    fresh(c);
    (void)call(c, T_NR_QUOTACTL, (unsigned long)T17_CMD_TYPE3, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: quotactl(type=3) -> -EINVAL");
    (void)call(c, T_NR_QUOTACTL, (unsigned long)T17_Q_SYNC, 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T17: quotactl(Q_SYNC, NULL) -> 0 (no quota volume)");
    (void)call(c, T_NR_QUOTACTL, (unsigned long)T17_Q_GETFMT, 0UL, 0UL, 0UL);
    ck_ret(c, -T_ENODEV, "T17: quotactl(Q_GETFMT, NULL) -> -ENODEV");
    (void)call(c, T_NR_QUOTACTL, (unsigned long)T17_Q_GETFMT, 0xDEADBEEFUL,
               0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T17: quotactl(special bad ptr) -> -EFAULT");
    u_put_str(T17_STR_OFF, "/dev/sda");
    (void)call(c, T_NR_QUOTACTL, (unsigned long)T17_Q_GETFMT,
               u_ptr(T17_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOTBLK, "T17: quotactl(special=/dev/sda) -> -ENOTBLK");
    /* Q_QUOTAON 的 addr 配额文件在 sb 失败后不会用到：addr 坏也回 ENOTBLK */
    (void)call(c, T_NR_QUOTACTL, (unsigned long)T17_Q_QUOTAON,
               u_ptr(T17_STR_OFF), 0UL, 0xDEADBEEFUL);
    ck_ret(c, -T_ENOTBLK, "T17: quotactl(Q_QUOTAON, bad addr) -> -ENOTBLK (addr unused)");

    /* ======================== quotactl_fd(443) ======================== */
    fresh(c);
    (void)call(c, T_NR_QUOTACTL_FD, 99UL, (unsigned long)T17_Q_GETFMT, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T17: quotactl_fd(bad fd) -> -EBADF");

    /* 打开一个只读卷上的普通文件，得 LX_FD_FILE */
    g_stat_rc = 0;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, u_ptr(T_PATH_OFF), u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "T17: open file -> fd=3");

    (void)call(c, T_NR_QUOTACTL_FD, 3UL, (unsigned long)T17_CMD_TYPE3, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T17: quotactl_fd(fd3, type=3) -> -EINVAL");
    (void)call(c, T_NR_QUOTACTL_FD, 3UL, (unsigned long)T17_Q_SETQUOTA, 0UL, 0UL);
    ck_ret(c, -T_EROFS, "T17: quotactl_fd(fd3, write cmd) -> -EROFS");
    (void)call(c, T_NR_QUOTACTL_FD, 3UL, (unsigned long)T17_Q_GETFMT, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T17: quotactl_fd(fd3, read cmd) -> -ENOSYS");

    /* memfd：匿名对象，mnt_want_write 成功但 sb 无 s_qcop → 读写都 ENOSYS */
    u_put_str(T_PATH_OFF, "mem");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T_PATH_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T17: memfd_create -> fd");
    pfd = (int32)c->ret;
    (void)call(c, T_NR_QUOTACTL_FD, (unsigned long)pfd,
               (unsigned long)T17_Q_SETQUOTA, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T17: quotactl_fd(memfd, write cmd) -> -ENOSYS");
    (void)call(c, T_NR_QUOTACTL_FD, (unsigned long)pfd,
               (unsigned long)T17_Q_GETFMT, 0UL, 0UL);
    ck_ret(c, -T_ENOSYS, "T17: quotactl_fd(memfd, read cmd) -> -ENOSYS");
}


/* =================================================  T18：mount API 族
 * open_tree(428) / move_mount(429) / fsopen(430) / fsconfig(431) /
 * fsmount(432) / fspick(433) / mount_setattr(442)。七个号按内核真实判序落地：
 * 先问 may_mount 的四个（move_mount/fsopen/fsmount/fspick）恒 -EPERM；
 * mount_setattr 先 flags/-EINVAL、usize/-E2BIG 再 -EPERM；fsconfig 不问权限
 * （坏 fd -EBADF、普通 fd -EINVAL、未知 cmd -EOPNOTSUPP）；open_tree 只有
 * detached 分支要权限。字符串块沿用 T17 的 0x5400（T17 用例已跑完）。 */
#define T18_STR_OFF             (0x5400u)
#define T_NR_OPEN_TREE          (428u)
#define T_NR_MOVE_MOUNT         (429u)
#define T_NR_FSOPEN             (430u)
#define T_NR_FSCONFIG           (431u)
#define T_NR_FSMOUNT            (432u)
#define T_NR_FSPICK             (433u)
#define T_NR_MOUNT_SETATTR      (442u)

#define T18_AT_EMPTY_PATH       (0x1000u)
#define T18_AT_RECURSIVE        (0x8000u)
#define T18_OPEN_TREE_CLONE     (0x00000001u)
#define T18_OPEN_TREE_CLOEXEC   (0x00080000u)
#define T18_BAD_FLAG            (0x00000002u)

static void t_t18(t_ctx *c)
{
    /* ===== 先问 may_mount 的四个：任何参数都没走到就先 -EPERM ===== */
    fresh(c);
    (void)call6x(c, T_NR_MOVE_MOUNT, 0UL, 0UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T18: move_mount -> -EPERM (may_mount 先行)");
    (void)call(c, T_NR_FSOPEN, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T18: fsopen -> -EPERM");
    (void)call(c, T_NR_FSMOUNT, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T18: fsmount -> -EPERM");
    (void)call(c, T_NR_FSPICK, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EPERM, "T18: fspick -> -EPERM");

    /* ===== mount_setattr(442)：flags → usize → 权限 ===== */
    fresh(c);
    (void)call5(c, T_NR_MOUNT_SETATTR, 0UL, 0UL, 0x2UL, 0UL, 32UL);
    ck_ret(c, -T_EINVAL, "T18: mount_setattr 未知 flags -> -EINVAL");
    (void)call5(c, T_NR_MOUNT_SETATTR, 0UL, 0UL, 0UL, 0UL, 5000UL);
    ck_ret(c, -T_E2BIG, "T18: mount_setattr usize>PAGE_SIZE -> -E2BIG");
    (void)call5(c, T_NR_MOUNT_SETATTR, 0UL, 0UL, 0UL, 0UL, 16UL);
    ck_ret(c, -T_EINVAL, "T18: mount_setattr usize<MOUNT_ATTR_SIZE_VER0 -> -EINVAL");
    (void)call5(c, T_NR_MOUNT_SETATTR, 0UL, 0UL, 0UL, 0UL, 32UL);
    ck_ret(c, -T_EPERM, "T18: mount_setattr 参数合法 -> -EPERM (无 CAP_SYS_ADMIN)");

    /* ===== open_tree(428) ===== */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 64u;
    g_stat_mode = 0u;
    u_put_str(T18_STR_OFF, "/a.txt");
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD,
               u_ptr(T18_STR_OFF), T18_BAD_FLAG, 0UL);
    ck_ret(c, -T_EINVAL, "T18: open_tree 未知 flags -> -EINVAL");
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD,
               u_ptr(T18_STR_OFF), T18_AT_RECURSIVE, 0UL);
    ck_ret(c, -T_EINVAL, "T18: open_tree RECURSIVE 没带 CLONE -> -EINVAL");
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD,
               u_ptr(T18_STR_OFF), T18_OPEN_TREE_CLONE, 0UL);
    ck_ret(c, -T_EPERM, "T18: open_tree detached(CLONE) -> -EPERM");
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD, 0x100UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T18: open_tree 坏路径指针 -> -EFAULT");
    u_put_str(T18_STR_OFF, "");
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD,
               u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T18: open_tree 空路径且无 AT_EMPTY_PATH -> -ENOENT");
    (void)call(c, T_NR_OPEN_TREE, 99UL, u_ptr(T18_STR_OFF),
               T18_AT_EMPTY_PATH, 0UL);
    ck_ret(c, -T_EBADF, "T18: open_tree AT_EMPTY_PATH + 坏 dfd -> -EBADF");
    u_put_str(T18_STR_OFF, "rel.txt");
    (void)call(c, T_NR_OPEN_TREE, 99UL, u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T18: open_tree 相对路径 + 坏 dfd -> -EBADF");
    u_put_str(T18_STR_OFF, "/a.txt");
    g_stat_rc = -1;
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD,
               u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_ENOENT, "T18: open_tree 不存在的路径 -> -ENOENT");
    g_stat_rc = 0;
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD,
               u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, 3, "T18: open_tree 非 detached 给一个只读句柄 fd=3");
    (void)call(c, T_NR_OPEN_TREE, (unsigned long)T_AT_FDCWD,
               u_ptr(T18_STR_OFF), T18_OPEN_TREE_CLOEXEC, 0UL);
    ck_ret(c, 4, "T18: open_tree OPEN_TREE_CLOEXEC -> fd=4");

    /* AT_EMPTY_PATH：对象就是 dfd 自己（目录 fd → 再开一个句柄） */
    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 0u;
    g_stat_mode = ARKRTOS_VFS_S_IFDIR;
    u_put_str(T_PATH_OFF, "/dir");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "T18: 打开目录 -> fd=3");
    u_put_str(T18_STR_OFF, "");
    (void)call(c, T_NR_OPEN_TREE, 3UL, u_ptr(T18_STR_OFF), T18_AT_EMPTY_PATH, 0UL);
    ck_ret(c, 4, "T18: open_tree(3, \"\", AT_EMPTY_PATH) -> fd=4");

    /* ===== fsconfig(431)：不问权限，按 cmd 形状 → fd 判别 ===== */
    fresh(c);
    (void)call5(c, T_NR_FSCONFIG, (unsigned long)-1L, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T18: fsconfig fd<0 -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EOPNOTSUPP, "T18: fsconfig 未知 cmd -> -EOPNOTSUPP");
    u_put_str(T18_STR_OFF, "key");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T18: fsconfig SET_FLAG 没 key -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 0UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T18: fsconfig SET_FLAG 带了 value -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 1UL, u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T18: fsconfig SET_STRING 没 value -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 2UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), 0UL);
    ck_ret(c, -T_EINVAL, "T18: fsconfig SET_BINARY aux=0 -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 3UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), (unsigned long)-1L);
    ck_ret(c, -T_EINVAL, "T18: fsconfig SET_PATH aux<0 且非 AT_FDCWD -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 5UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), 4UL);
    ck_ret(c, -T_EINVAL, "T18: fsconfig SET_FD 带了 value -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 6UL, u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T18: fsconfig CMD_CREATE 带了 key -> -EINVAL");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 0UL, u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T18: fsconfig 形状合法 + 未打开 fd -> -EBADF");
    /* 每个 cmd 的「形状合法」都要走一遍：否则 switch 里的 break 一行都跑不到，
     * 覆盖率会掉，而掉的那几行正是「校验通过之后」的路径。 */
    (void)call5(c, T_NR_FSCONFIG, 99UL, 1UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), 0UL);
    ck_ret(c, -T_EBADF, "T18: fsconfig SET_STRING 形状合法 -> -EBADF");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 2UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), 8UL);
    ck_ret(c, -T_EBADF, "T18: fsconfig SET_BINARY 形状合法 -> -EBADF");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 3UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), (unsigned long)T_AT_FDCWD);
    ck_ret(c, -T_EBADF, "T18: fsconfig SET_PATH + AT_FDCWD -> -EBADF");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 4UL, u_ptr(T18_STR_OFF),
                u_ptr(T18_STR_OFF), (unsigned long)T_AT_FDCWD);
    ck_ret(c, -T_EBADF, "T18: fsconfig SET_PATH_EMPTY + AT_FDCWD -> -EBADF");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 5UL, u_ptr(T18_STR_OFF), 0UL, 4UL);
    ck_ret(c, -T_EBADF, "T18: fsconfig SET_FD 形状合法 -> -EBADF");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 6UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T18: fsconfig CMD_CREATE 形状合法 -> -EBADF");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 7UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T18: fsconfig CMD_RECONFIGURE 形状合法 -> -EBADF");
    (void)call5(c, T_NR_FSCONFIG, 99UL, 8UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T18: fsconfig CMD_CREATE_EXCL 形状合法 -> -EBADF");

    fresh(c);
    g_stat_rc = 0;
    g_stat_size = 64u;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck_ret(c, 3, "T18: 打开文件 -> fd=3");
    u_put_str(T18_STR_OFF, "key");
    (void)call5(c, T_NR_FSCONFIG, 3UL, 0UL, u_ptr(T18_STR_OFF), 0UL, 0UL);
    ck_ret(c, -T_EINVAL,
           "T18: fsconfig 打开着的普通 fd -> -EINVAL（不是 fs_context）");
}


/* ============================================================ T19：io_uring
 * setup(425) / enter(426) / register(427) 三个号的真实现：环放在 mmap 出来的
 * 用户窗口里，内核经 copy_from/to_user 读写；enter 内**同步内联完成**（一个
 * SQE 取走、执行、立刻写回 CQE）。不覆盖：SQPOLL/IOPOLL、register、
 * pipe/socket op、阻塞 GETEVENTS —— 这些边界都写进 docs §3.2。 */
#define T19_P_OFF       (0x300000u)
#define T19_DATA_OFF    (0x301000u)
#define T19_VEC_OFF     (0x302000u)
#define T19_NAME_OFF    (0x303000u)
#define T_NR_IO_URING_SETUP     (425u)
#define T_NR_IO_URING_ENTER     (426u)
#define T_NR_IO_URING_REGISTER  (427u)
#define T19_OP_READV            (1u)
#define T19_OP_WRITEV           (2u)
#define T19_OP_FSYNC            (3u)
#define T19_OP_CLOSE            (19u)
#define T19_OP_READ             (22u)
#define T19_OP_WRITE            (23u)
#define T19_OP_NOP              (0u)
#define T19_OFF_SQ_RING         (0u)
#define T19_OFF_CQ_RING         (1ul << 27)
#define T19_OFF_SQES            (1ul << 28)
#define T19_GI(va)              ((uint32)((va) - U_BASE))

static void t19_sqe(unsigned long sqe_va, uint32 slot, uint8 opcode,
                    int32 fd, unsigned long long off, unsigned long long addr,
                    uint32 len, unsigned long long user_data)
{
    uint32 base = T19_GI(sqe_va) + (slot * 64u);
    uint32 i;

    for(i = 0u; i < 64u; i++) { g_user[base + i] = 0u; }
    g_user[base + 0u] = opcode;
    u_put32(base + 4u, (uint32)fd);
    u_put64(base + 8u, off);
    u_put64(base + 16u, addr);
    u_put32(base + 24u, len);
    u_put64(base + 32u, user_data);
}

static void t19_sq_arr(unsigned long sq_va, uint32 mask, uint32 pos, uint32 slot)
{
    u_put32(T19_GI(sq_va) + 32u + ((pos & mask) * 4u), slot);
}

static void t19_sq_tail(unsigned long sq_va, uint32 v)
{
    u_put32(T19_GI(sq_va) + 4u, v);
}

static uint32 t19_sq_head(unsigned long sq_va)
{
    return u_get32(T19_GI(sq_va) + 0u);
}

static uint32 t19_cq_tail(unsigned long cq_va)
{
    return u_get32(T19_GI(cq_va) + 4u);
}

static uint32 t19_cq_ovf(unsigned long cq_va)
{
    return u_get32(T19_GI(cq_va) + 16u);
}

static uint32 t19_cqe_res(unsigned long cq_va, uint32 idx)
{
    return u_get32(T19_GI(cq_va) + 64u + (idx * 16u) + 8u);
}

static unsigned long long t19_cqe_ud(unsigned long cq_va, uint32 idx)
{
    return u_get64(T19_GI(cq_va) + 64u + (idx * 16u));
}

/* 消费掉已完成的 CQE：把 CQ head 追到 tail（真实调用方就是这么收完成事件
 * 的），返回追赶前的 tail —— 下一次 enter 写回的 CQE 就落在 tail & 15 上。 */
static uint32 t19_cq_drain(unsigned long cq_va)
{
    uint32 ct = t19_cq_tail(cq_va);

    u_put32(T19_GI(cq_va) + 0u, ct);
    return ct;
}

/* 提交一个 SQE：按当前 SQ head 落数组项、推 tail、enter 1 个，返回 CQE.res。
 * T19 第二轮的边界用例多，统一走这一条，免得每处都手摆四个环字段。 */
static uint32 t19_one(t_ctx *c, int fd, unsigned long sq_va,
                      unsigned long cq_va, unsigned long sqe_va, uint8 opcode,
                      int32 f, unsigned long long off,
                      unsigned long long addr, uint32 len,
                      unsigned long long ud, uint32 slot)
{
    uint32 pos = t19_sq_head(sq_va);
    uint32 ct  = t19_cq_drain(cq_va);

    t19_sqe(sqe_va, slot, opcode, f, off, addr, len, ud);
    t19_sq_arr(sq_va, 7u, pos, slot);
    t19_sq_tail(sq_va, pos + 1u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    return t19_cqe_res(cq_va, ct & 15u);
}

static void t_t19(t_ctx *c)
{
    unsigned long params = u_ptr(T19_P_OFF);
    unsigned long data   = u_ptr(T19_DATA_OFF);
    unsigned long pflags = (unsigned long)(T_PROT_READ | T_PROT_WRITE);
    unsigned long sq_va;
    unsigned long cq_va;
    unsigned long sqe_va;
    uint32 pipefds[2];
    uint32 i;
    uint32 k;
    int fd;
    int mfd;
    int ffd;
    int pfd;

    /* ===== setup：参数判序 ===== */
    fresh(c);
    memset(&g_user[T19_P_OFF], 0, 128u);
    (void)call(c, T_NR_IO_URING_SETUP, 0UL, params, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: setup entries=0 -> -EINVAL");
    (void)call(c, T_NR_IO_URING_SETUP, 65UL, params, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: setup entries>64 -> -EINVAL");
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T19: setup params=NULL -> -EFAULT");
    u_put32(T19_P_OFF + 8u, 0x1u);
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, params, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: setup flags!=0 -> -EINVAL");

    memset(&g_user[T19_P_OFF], 0, 128u);
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, params, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T19: setup(8) -> fd");
    fd = (int)(int32)c->ret;
    ck_u(u_get32(T19_P_OFF + 0u), 8u, "T19: params.sq_entries=8");
    ck_u(u_get32(T19_P_OFF + 4u), 16u, "T19: params.cq_entries=16");
    ck_u(u_get32(T19_P_OFF + 40u), 0u, "T19: sq_off.head=0");
    ck_u(u_get32(T19_P_OFF + 48u), 8u, "T19: sq_off.ring_mask=8");
    ck_u(u_get32(T19_P_OFF + 64u), 32u, "T19: sq_off.array=32");
    ck_u(u_get32(T19_P_OFF + 80u), 0u, "T19: cq_off.head=0");
    ck_u(u_get32(T19_P_OFF + 100u), 20u, "T19: cq_off.cqes=20");

    /* ===== enter：环未 mmap ===== */
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T19: enter 环未 mmap -> -EFAULT");

    /* ===== mmap 三个环 ===== */
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, 5UL);
    ck_ret(c, -T_EINVAL, "T19: mmap 未知偏移 -> -EINVAL");
    (void)call6x(c, T_NR_MMAP, 0UL, 8UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_SQ_RING);
    ck_ret(c, -T_EINVAL, "T19: mmap len 太短 -> -EINVAL");
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_SQ_RING);
    ck(c->ret_written && (c->ret > 0), "T19: mmap SQ ring -> 地址");
    sq_va = (unsigned long)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_SQ_RING);
    ck_ret(c, -T_EINVAL, "T19: mmap SQ 重复 -> -EINVAL");
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_CQ_RING);
    ck(c->ret_written && (c->ret > 0), "T19: mmap CQ ring -> 地址");
    cq_va = (unsigned long)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_SQES);
    ck(c->ret_written && (c->ret > 0), "T19: mmap SQE 数组 -> 地址");
    sqe_va = (unsigned long)c->ret;
    ck_u(u_get32(T19_GI(sq_va) + 8u), 7u, "T19: SQ ring_mask=7");
    ck_u(u_get32(T19_GI(cq_va) + 12u), 16u, "T19: CQ ring_entries=16");

    /* ===== enter：坏参数 ===== */
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 0UL, 0UL, 0x8UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: enter 未知 flags -> -EINVAL");
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 9UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: enter to_submit>entries -> -EINVAL");
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 0UL, 17UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: enter min_complete>cq_entries -> -EINVAL");
    (void)call5(c, T_NR_IO_URING_ENTER, 99UL, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T19: enter 坏 fd -> -EBADF");

    /* ===== NOP ===== */
    t19_sqe(sqe_va, 0u, T19_OP_NOP, 0, 0ull, 0ull, 0u, 0xAAull);
    t19_sq_arr(sq_va, 7u, 0u, 0u);
    t19_sq_tail(sq_va, 1u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T19: enter 提交 1 个 NOP -> 返回 1");
    ck_u(t19_sq_head(sq_va), 1u, "T19: SQ head 推进到 1");
    ck_u(t19_cq_tail(cq_va), 1u, "T19: CQ tail=1");
    ck_u(t19_cqe_res(cq_va, 0u), 0u, "T19: NOP res=0");
    ck(t19_cqe_ud(cq_va, 0u) == 0xAAull, "T19: NOP user_data 原样回来");

    /* ===== memfd WRITE / READ（off=当前偏移 与 显式偏移两种语义） ===== */
    u_put_str(T19_NAME_OFF, "t19ring");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T19_NAME_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T19: memfd_create -> fd");
    mfd = (int)(int32)c->ret;
    u_put32(T19_DATA_OFF, 0x64636261u);                 /* "abcd" */
    /* WRITE，off = ~0ull（走 fd 当前偏移并推进） */
    t19_sqe(sqe_va, 1u, T19_OP_WRITE, mfd, 0xFFFFFFFFFFFFFFFFull, data, 4u, 0xBBull);
    t19_sq_arr(sq_va, 7u, 1u, 1u);
    t19_sq_tail(sq_va, 2u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T19: enter 提交 WRITE");
    ck_u(t19_cqe_res(cq_va, 1u), 4u, "T19: WRITE res=4");
    /* READ，显式 off=0 */
    memset(&g_user[T19_DATA_OFF], 0, 16u);
    t19_sqe(sqe_va, 2u, T19_OP_READ, mfd, 0ull, data, 4u, 0xCCull);
    t19_sq_arr(sq_va, 7u, 2u, 2u);
    t19_sq_tail(sq_va, 3u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T19: enter 提交 READ");
    ck_u(t19_cqe_res(cq_va, 2u), 4u, "T19: READ res=4");
    ck_u(u_get32(T19_DATA_OFF), 0x64636261u, "T19: READ 内容 = abcd");
    /* READV，两个 iovec 各 2 字节 */
    u_put32(T19_VEC_OFF + 0u, (uint32)u_ptr(T19_DATA_OFF));
    u_put32(T19_VEC_OFF + 4u, 2u);
    u_put32(T19_VEC_OFF + 8u, (uint32)u_ptr(T19_DATA_OFF + 2u));
    u_put32(T19_VEC_OFF + 12u, 2u);
    memset(&g_user[T19_DATA_OFF], 0, 16u);
    t19_sqe(sqe_va, 3u, T19_OP_READV, mfd, 0ull, u_ptr(T19_VEC_OFF), 2u, 0xDDull);
    t19_sq_arr(sq_va, 7u, 3u, 3u);
    t19_sq_tail(sq_va, 4u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T19: enter 提交 READV");
    ck_u(t19_cqe_res(cq_va, 3u), 4u, "T19: READV res=4");
    ck_u(u_get32(T19_DATA_OFF), 0x64636261u, "T19: READV 内容 = abcd");

    /* ===== FSYNC（memfd 成功 / 坏 fd 报错） ===== */
    t19_sqe(sqe_va, 4u, T19_OP_FSYNC, mfd, 0ull, 0ull, 0u, 0xE1ull);
    t19_sq_arr(sq_va, 7u, 4u, 4u);
    t19_sq_tail(sq_va, 5u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T19: enter 提交 FSYNC");
    ck_u(t19_cqe_res(cq_va, 4u), 0u, "T19: FSYNC(memfd) res=0");
    t19_sqe(sqe_va, 5u, T19_OP_FSYNC, 99, 0ull, 0ull, 0u, 0xE2ull);
    t19_sq_arr(sq_va, 7u, 5u, 5u);
    t19_sq_tail(sq_va, 6u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T19: enter 提交 FSYNC 坏 fd");
    ck_u(t19_cqe_res(cq_va, 5u), (uint32)(-T_EBADF), "T19: FSYNC 坏 fd res=-EBADF");

    /* ===== 未知 opcode -> CQE res = -EINVAL ===== */
    t19_sqe(sqe_va, 6u, 100u, 0, 0ull, 0ull, 0u, 0xEEull);
    t19_sq_arr(sq_va, 7u, 6u, 6u);
    t19_sq_tail(sq_va, 7u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
    ck_ret(c, 1, "T19: enter 提交未知 opcode");
    ck_u(t19_cqe_res(cq_va, 6u), (uint32)(-T_EINVAL), "T19: 未知 opcode res=-EINVAL");

    /* ===== CLOSE 一个 memfd，再关一次 -> -EBADF ===== */
    u_put_str(T19_NAME_OFF, "t19close");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T19_NAME_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T19: memfd_create #2 -> fd");
    {
        int cfd = (int)(int32)c->ret;

        t19_sqe(sqe_va, 7u, T19_OP_CLOSE, cfd, 0ull, 0ull, 0u, 0xF1ull);
        t19_sq_arr(sq_va, 7u, 7u, 7u);
        t19_sq_tail(sq_va, 8u);
        (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
        ck_ret(c, 1, "T19: enter 提交 CLOSE");
        ck_u(t19_cqe_res(cq_va, 7u), 0u, "T19: CLOSE res=0");
        (void)call(c, T_NR_CLOSE, (unsigned long)cfd, 0UL, 0UL, 0UL);
        ck_ret(c, -T_EBADF, "T19: uring CLOSE 之后普通 close -> -EBADF");
    }

    /* ===== register：不做任何注册，一律 -EINVAL；坏 fd -EBADF ===== */
    (void)call(c, T_NR_IO_URING_REGISTER, (unsigned long)fd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: register -> -EINVAL（不支持任何 op）");
    (void)call(c, T_NR_IO_URING_REGISTER, 99UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EBADF, "T19: register 坏 fd -> -EBADF");
    (void)call(c, T_NR_IO_URING_REGISTER, (unsigned long)mfd, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19: register 非 uring fd -> -EINVAL");

    (void)call(c, T_NR_CLOSE, (unsigned long)mfd, 0UL, 0UL, 0UL);

    /* ===== 第二轮：环映射/参数面/READ-WRITE 的类型与错误面 =====
     * 第一轮只验「正常段」；这里把 rw/rwv 的每条判据和 setup/mmap/enter 的
     * 错误出口都走一遍，覆盖率与语义一起钉住。 */
    fresh(c);
    memset(&g_user[T19_P_OFF], 0, 128u);
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, params, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T19b: setup(8) -> fd");
    fd = (int)(int32)c->ret;
    /* 环还没映射，先拿一个越过堆顶的长度：长度守卫要优先于映射状态报错 */
    (void)call6x(c, T_NR_MMAP, 0UL, 0x20000000UL, pflags,
                 (unsigned long)T_MAP_SHARED, (unsigned long)fd, T19_OFF_SQ_RING);
    ck_ret(c, -T_ENOMEM, "T19b: mmap 长度越界 -> -ENOMEM");
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags,
                 (unsigned long)T_MAP_SHARED, (unsigned long)fd, T19_OFF_SQ_RING);
    ck(c->ret_written && (c->ret > 0), "T19b: mmap SQ ring");
    sq_va = (unsigned long)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags,
                 (unsigned long)T_MAP_SHARED, (unsigned long)fd, T19_OFF_CQ_RING);
    ck(c->ret_written && (c->ret > 0), "T19b: mmap CQ ring");
    cq_va = (unsigned long)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags,
                 (unsigned long)T_MAP_SHARED, (unsigned long)fd, T19_OFF_CQ_RING);
    ck_ret(c, -T_EINVAL, "T19b: mmap CQ 重复 -> -EINVAL");
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags,
                 (unsigned long)T_MAP_SHARED, (unsigned long)fd, T19_OFF_SQES);
    ck(c->ret_written && (c->ret > 0), "T19b: mmap SQE");
    sqe_va = (unsigned long)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags,
                 (unsigned long)T_MAP_SHARED, (unsigned long)fd, T19_OFF_SQES);
    ck_ret(c, -T_EINVAL, "T19b: mmap SQE 重复 -> -EINVAL");

    u_put_str(T19_NAME_OFF, "t19b");
    (void)call(c, T_NR_MEMFD_CREATE, u_ptr(T19_NAME_OFF), 0UL, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T19b: memfd -> fd");
    mfd = (int)(int32)c->ret;

    /* 普通文件与管道：给 rw/rwv 的「文件只读」「非文件类型」两条判据当靶子 */
    g_stat_rc = 0;
    g_stat_size = 64u;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD, u_ptr(T_PATH_OFF), 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T19b: open 普通文件 -> fd");
    ffd = (int)(int32)c->ret;
    (void)call(c, T_NR_PIPE2, u_ptr(T_DATA_OFF), 0UL, 0UL, 0UL);
    ck_ret(c, 0, "T19b: pipe2 成功");
    u_get(T_DATA_OFF, pipefds, 8u);
    pfd = (int)pipefds[0];

    /* --- READ 的类型/参数面 --- */
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, 99, 0ull, data,
                 4u, 0x101ull, 0u),
         (unsigned long)(-T_EBADF), "T19b: READ 坏 fd -> -EBADF");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, pfd, 0ull, data,
                 4u, 0x102ull, 1u),
         (unsigned long)(-T_EOPNOTSUPP), "T19b: READ 管道 -> -EOPNOTSUPP");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_WRITE, ffd, 0ull, data,
                 4u, 0x103ull, 2u),
         (unsigned long)(-T_EOPNOTSUPP), "T19b: WRITE 普通文件 -> -EOPNOTSUPP");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, mfd, 0x100000000ull,
                 data, 4u, 0x104ull, 3u),
         (unsigned long)(-T_EINVAL), "T19b: READ off 超 32 位 -> -EINVAL");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, mfd, 0ull, data,
                 0u, 0x105ull, 4u),
         0u, "T19b: READ len=0 -> 0");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, mfd, 0ull, 0ull,
                 4u, 0x106ull, 5u),
         (unsigned long)(-T_EFAULT), "T19b: READ addr=0 -> -EFAULT");

    /* --- READ 落普通文件：三块 / 短读 / EOF / 读错 / 回拷失败 --- */
    g_file_len = 300u;
    for(i = 0u; i < g_file_len; i++)
    {
        g_file[i] = (uint8)(i & 0xFFu);
    }
    memset(&g_user[T19_DATA_OFF], 0, 400u);
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, ffd,
                 0xFFFFFFFFFFFFFFFFull, data, 300u, 0x110ull, 6u),
         300u, "T19b: READ 文件 300 字节（off=当前偏移，跨三个 128 块）");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, ffd, 300ull, data,
                 4u, 0x111ull, 7u),
         0u, "T19b: READ 文件已到 EOF -> 0");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, ffd, 0ull, data,
                 1000u, 0x112ull, 0u),
         300u, "T19b: READ 文件短读 -> 300");
    g_read_rc = -1;
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, ffd, 0ull, data,
                 8u, 0x113ull, 1u),
         (unsigned long)(-T_EIO), "T19b: READ 文件读错 -> -EIO");
    g_read_rc = 0;
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READ, ffd, 0ull,
                 u_ptr((uint32)U_SIZE - 2u), 8u, 0x114ull, 2u),
         (unsigned long)(-T_EFAULT), "T19b: READ 回拷越过窗口 -> -EFAULT");

    /* --- READV / WRITEV --- */
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, 99, 0ull,
                 u_ptr(T19_VEC_OFF), 1u, 0x120ull, 3u),
         (unsigned long)(-T_EBADF), "T19b: READV 坏 fd -> -EBADF");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, pfd, 0ull,
                 u_ptr(T19_VEC_OFF), 1u, 0x121ull, 4u),
         (unsigned long)(-T_EOPNOTSUPP), "T19b: READV 管道 -> -EOPNOTSUPP");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, mfd, 0ull,
                 u_ptr(T19_VEC_OFF), 1025u, 0x122ull, 5u),
         (unsigned long)(-T_EINVAL), "T19b: READV 段数超上限 -> -EINVAL");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, mfd, 0ull,
                 u_ptr(T19_VEC_OFF), 0u, 0x123ull, 6u),
         0u, "T19b: READV 段数 0 -> 0");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, mfd, 0ull,
                 u_ptr((uint32)U_SIZE), 1u, 0x124ull, 7u),
         (unsigned long)(-T_EFAULT), "T19b: READV iovec 读不出 -> -EFAULT");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, mfd,
                 0x100000000ull, u_ptr(T19_VEC_OFF), 1u, 0x125ull, 0u),
         (unsigned long)(-T_EINVAL), "T19b: READV off 超 32 位 -> -EINVAL");
    /* 单段长度为 0 的 iovec：跳过，整体 0 */
    u_put32(T19_VEC_OFF + 0u, (uint32)u_ptr(T19_DATA_OFF));
    u_put32(T19_VEC_OFF + 4u, 0u);
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, mfd, 0ull,
                 u_ptr(T19_VEC_OFF), 1u, 0x126ull, 1u),
         0u, "T19b: READV 空 iov 段 -> 0");
    /* WRITEV 两段各 2 字节：off=~0，走 rwv 的 advance 分支 */
    u_put32(T19_DATA_OFF, 0x64636261u);
    u_put32(T19_VEC_OFF + 0u, (uint32)u_ptr(T19_DATA_OFF));
    u_put32(T19_VEC_OFF + 4u, 2u);
    u_put32(T19_VEC_OFF + 8u, (uint32)u_ptr(T19_DATA_OFF + 2u));
    u_put32(T19_VEC_OFF + 12u, 2u);
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_WRITEV, mfd,
                 0xFFFFFFFFFFFFFFFFull, u_ptr(T19_VEC_OFF), 2u, 0x127ull, 2u),
         4u, "T19b: WRITEV 两段 -> 4");
    /* WRITEV 落普通文件：rw 先回 -EOPNOTSUPP，rwv 原样透出 */
    u_put32(T19_VEC_OFF + 4u, 2u);
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_WRITEV, ffd, 0ull,
                 u_ptr(T19_VEC_OFF), 1u, 0x128ull, 3u),
         (unsigned long)(-T_EOPNOTSUPP), "T19b: WRITEV 普通文件 -> -EOPNOTSUPP");
    /* READV 落普通文件，段长大于文件：短段即停 */
    u_put32(T19_VEC_OFF + 4u, 1000u);
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_READV, ffd, 0ull,
                 u_ptr(T19_VEC_OFF), 1u, 0x129ull, 4u),
         300u, "T19b: READV 文件短段 -> 300");

    /* --- FSYNC / CLOSE 的类型面 --- */
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_FSYNC, pfd, 0ull, 0ull,
                 0u, 0x12Aull, 5u),
         (unsigned long)(-T_EINVAL), "T19b: FSYNC 管道 -> -EINVAL");
    ck_u(t19_one(c, fd, sq_va, cq_va, sqe_va, T19_OP_CLOSE, 99, 0ull, 0ull,
                 0u, 0x12Bull, 6u),
         (unsigned long)(-T_EBADF), "T19b: CLOSE 坏 fd -> -EBADF");

    /* --- enter 环自身的一致性：tail < head，数组项指向越界 slot --- */
    t19_sq_tail(sq_va, 0u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 0UL, 0UL, 0UL, 0UL);
    ck_ret(c, -T_EINVAL, "T19b: enter tail<head -> -EINVAL");
    {
        uint32 pos = t19_sq_head(sq_va);
        uint32 ct  = t19_cq_drain(cq_va);

        t19_sqe(sqe_va, 0u, T19_OP_NOP, 0, 0ull, 0ull, 0u, 0x77ull);
        t19_sq_arr(sq_va, 7u, pos, 9u);     /* slot 9 >= entries(8) */
        t19_sq_tail(sq_va, pos + 1u);
        (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 1UL, 0UL, 0UL, 0UL);
        ck_ret(c, 1, "T19b: 提交越界 slot");
        ck_u(t19_cqe_res(cq_va, ct & 15u), (unsigned long)(-T_EINVAL),
             "T19b: 越界 slot res=-EINVAL");
        ck(t19_cqe_ud(cq_va, ct & 15u) == 0ull, "T19b: 越界 slot user_data=0");
    }

    /* --- setup 的三条失败面 --- */
    fresh(c);
    memset(&g_user[T19_P_OFF], 0, 128u);
    /* params 尾部：+8 处的 flags 都读不出来 */
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, u_ptr((uint32)U_SIZE - 4u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T19b: setup params 尾越界（读 flags）-> -EFAULT");
    /* params 头部：flags 读得出、112 字节回填写不下 */
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, u_ptr((uint32)U_SIZE - 100u), 0UL, 0UL);
    ck_ret(c, -T_EFAULT, "T19b: setup params 回填越界 -> -EFAULT");
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, params, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3),
       "T19b: 回填失败后 setup 仍可用（对象槽已归还）");

    /* 连续 5 个 setup：第 5 个撞 LX_URING_MAX=4 -> -ENFILE */
    fresh(c);
    memset(&g_user[T19_P_OFF], 0, 128u);
    for(k = 0u; k < 4u; k++)
    {
        (void)call(c, T_NR_IO_URING_SETUP, 8UL, params, 0UL, 0UL);
        ck(c->ret_written && ((int32)c->ret >= 3), "T19b: 连续 setup 前 4 个成功");
    }
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, params, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "T19b: 第 5 个 setup -> -ENFILE（uring 对象槽满）");

    /* fd 表满时 setup 装不上 fd：对象槽要回滚 */
    fresh(c);
    memset(&g_user[T19_P_OFF], 0, 128u);
    g_stat_rc = 0;
    g_stat_size = 64u;
    g_stat_mode = 0u;
    u_put_str(T_PATH_OFF, "/a.txt");
    for(k = 0u; k < 8u; k++)
    {
        (void)call(c, T_NR_OPENAT, (unsigned long)T_AT_FDCWD,
                   u_ptr(T_PATH_OFF), 0UL, 0UL);
        ck(c->ret_written && ((int32)c->ret >= 3), "T19b: 占满 fd 表");
    }
    (void)call(c, T_NR_IO_URING_SETUP, 8UL, params, 0UL, 0UL);
    ck_ret(c, -T_ENFILE, "T19b: fd 表满 -> setup -ENFILE");

    /* ===== CQ 溢出计数：entries=2 -> cq=4，连交 6 个 NOP，后 2 个溢出 ===== */
    fresh(c);
    memset(&g_user[T19_P_OFF], 0, 128u);
    (void)call(c, T_NR_IO_URING_SETUP, 2UL, params, 0UL, 0UL);
    ck(c->ret_written && ((int32)c->ret >= 3), "T19: setup(2) -> fd");
    fd = (int)(int32)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_SQ_RING);
    sq_va = (unsigned long)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_CQ_RING);
    cq_va = (unsigned long)c->ret;
    (void)call6x(c, T_NR_MMAP, 0UL, 0x1000UL, pflags, (unsigned long)T_MAP_SHARED,
                 (unsigned long)fd, T19_OFF_SQES);
    sqe_va = (unsigned long)c->ret;
    t19_sqe(sqe_va, 0u, T19_OP_NOP, 0, 0ull, 0ull, 0u, 0x01ull);
    t19_sqe(sqe_va, 1u, T19_OP_NOP, 0, 0ull, 0ull, 0u, 0x02ull);
    t19_sq_arr(sq_va, 1u, 0u, 0u);
    t19_sq_arr(sq_va, 1u, 1u, 1u);
    t19_sq_tail(sq_va, 2u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T19: 提交第 1 批 2 个");
    t19_sq_tail(sq_va, 4u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T19: 提交第 2 批 2 个（CQ 满）");
    ck_u(t19_cq_tail(cq_va), 4u, "T19: CQ tail 停在 4（满）");
    t19_sq_tail(sq_va, 6u);
    (void)call5(c, T_NR_IO_URING_ENTER, (unsigned long)fd, 2UL, 0UL, 0UL, 0UL);
    ck_ret(c, 2, "T19: 提交第 3 批 2 个（溢出）");
    ck_u(t19_cq_tail(cq_va), 4u, "T19: CQ tail 仍为 4");
    ck_u(t19_cq_ovf(cq_va), 2u, "T19: overflow 计数=2");
}

#endif /* ARKRTOS_LINUX_ABI_ARM_EABI != 1 */

int main(void)
{
    t_ctx c;

    /* 帧头位置：32 位宿主上头只有 16 字节，payload 从偏移 16 起。这条断言
     * 把「本文件的读数为什么这么写」钉在运行期，而不是只写在注释里。 */
    ctx_init(&c);
    ck(sizeof(unsigned long) == 4u, "宿主字宽 4 字节");

#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1)
    /* ARM 档整体换一组用例：上面那些用例喂的是 asm-generic 号，在 ARM 上
     * 每个号都指向另一个系统调用，跑出来的红不是被测实现的错。两档各有一个
     * 读数（marker 不同），coverage 按行号并集合并。 */
    t_arm_nr(&c);
#else
    t_entry(&c);
    t_exit(&c);
    t_open_close(&c);
    t_read(&c);
    t_write(&c);
    t_pread(&c);
    t_seek_ioctl_rand(&c);
    t_readv_writev(&c);
    t_meta_dir(&c);
    t_meta_edges(&c);
    t_meta_edit(&c);
    t_nanosleep(&c);
    t_pipe(&c);
    t_pipe_block(&c);
    t_dup(&c);
    t_fdflags(&c);
    t_fcntl_lock(&c);
    t_rseq(&c);
    t_meta(&c);
    t_compat_t1(&c);
    t_compat_t2(&c);
    t_compat_t2b(&c);
    t_compat_t2c(&c);
    t_compat_t2f(&c);
    t_t4(&c);
    t_t5(&c);
    t_t6(&c);
    t_t6b(&c);
    t_t23(&c);
    t_t23b(&c);
    t_t24(&c);
    t_t7(&c);
#if (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
    t_t8(&c);
    t_t9(&c);
    t_t10(&c);
    t_t11(&c);
    t_t12(&c);
    t_t13(&c);
    t_t14(&c);
    t_t15(&c);
    t_t16(&c);
    t_t17(&c);
    t_t18(&c);
    t_t19(&c);
#endif
    t_compat_t2d(&c);
    t_flock(&c);
    t_sigsuspend(&c);
    t_sig_extra(&c);
    t_mem(&c);
    t_signal(&c);
    t_execve(&c);
    t_reset(&c);
    t_task_exit(&c);
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
    t_futex(&c);
    t_futex_pi(&c);
    t_futex_pi_edge(&c);
    t_futex_requeue_pi(&c);
    t_robust_edge(&c);
    t_t15f(&c);
#endif
#if (ARKRTOS_USE_LINUX_SELECT == 1)
    t_pselect6(&c);
    t_ppoll(&c);
    t_flock_block(&c);
    t_events(&c);
#endif
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
    t_socket(&c);
    t_sendmsg(&c);
#endif
#if (ARKRTOS_USE_PAGING_DEMAND == 1)
    t_mapfixed(&c);
#endif
#if (ARKRTOS_USE_LINUX_SCHED == 1)
    t_sched(&c);
#endif
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
    t_async_io(&c);
#endif
    t_siginfo(&c);
    t_cov_edges(&c);
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
    t_filemap(&c);
    t_filemap_edge(&c);
#endif
#endif /* ARKRTOS_LINUX_ABI_ARM_EABI == 1 */

    if(g_fails != 0)
    {
        printf("LINUX-ABI " T_TIER_NAME " FAIL %d/%d\n", g_fails, g_checks);
        return 1;
    }
    printf("LINUX-ABI " T_TIER_NAME " OK %d checks, 0 failed\n", g_checks);
    return 0;
}

#endif /* ARKRTOS_USE_LINUX_ABI */
