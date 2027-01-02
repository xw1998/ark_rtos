/**
* @file linux_compat_arm.c
* @brief A7（Cortex-A7 / i.MX6ULL QEMU）Linux ARM EABI 兼容面夹具
* @details 与 linux_hello_arm.c / linux_signal_arm.c 同一套约定：没有一行
*          Ark SDK 调用，全部走 Linux ARM EABI（号在 r7、参数 r0..r5、
*          `svc #0`、负值 = -errno）。前两份夹具只验了「能装、能 syscall、
*          信号能收」；这一份把 A7 档**真正开放的基础 ABI 面**逐块铺开，
*          证明 A7 上的 Linux 程序兼容性不是只够跑一个 hello：
*
*            1) 身份 / 系统信息：getpid/getppid/gettid/getuid/geteuid/getgid/
*               getegid、set_tid_address、uname（sysname + machine=armv7l）、
*               sysinfo（32 位 64 字节布局）、getcwd / chdir、membarrier QUERY；
*            2) 时钟与睡眠：clock_gettime（MONOTONIC + REALTIME，32 位
*               timespec）、clock_getres（1 ms）、gettimeofday、nanosleep
*               （30 ms 真睡，单调钟量墙钟 >= 20 ms）；
*            3) 内存：brk 增长 + 写读、mmap2（六参、offset 以页为单位）匿名
*               私有映射写读、mmap2 旗标非法回 -ENOSYS、mprotect 对齐/合法
*               两种回答、madvise、munmap；
*            4) 文件：openat(O_CREAT|O_RDWR|O_TRUNC) + write + lseek +
*               read + pwrite64/pread64 + ftruncate + statx（size/mode）、
*               dup / dup3 / fcntl（GETFD/SETFD/GETFL/F_DUPFD）、truncate、
*               access、rename（ARM 2 参数版）、unlink、mkdir / rmdir；
*            5) 目录：getdents64 逐条解析 linux_dirent64，能看见刚建的两个
*               名字（ca / cb）；
*            6) 管道：pipe2 写读 + 内容 + 关写端后读端 EOF；
*            7) 随机：getrandom 16 字节 + 非法 flags 回 -EINVAL；
*            8) 错误面与档位边界：ENOENT / EBADF、永不存在的号 9999 回
*               -ENOSYS；clone / futex / pselect6 在 A7 LX 档（FORK / FUTEX /
*               SELECT 开关未开）必须如实回 -ENOSYS —— 这一组钉住的是
*               「档位边界」：A7 现在跑的是静态 ELF + 基础 ABI，没有进程
*               派生、没有 futex、没有 select，不是假装有。
*
*          每一条 check() 输出一行 `[CMP] <name> = <got> ok`（或 FAIL），
*          门禁按条数 + 必现锚点 + 坏样本自检三重对账。
*
* @note 不链 libc、不链启动代码、不链 libgcc（链接行没有 -lgcc：本文件
*       不出现非常量除法 / 64 位除模，全部用移位、比较与常量乘）。
* @author xw
*/

/* ARM EABI 号表（Linux UAPI，arch/arm/tools/syscall.tbl） */
#define LX_EXIT_GROUP       248
#define LX_WRITE            4
#define LX_READ             3
#define LX_CLOSE            6
#define LX_OPENAT           322
#define LX_LSEEK            19
#define LX_PREAD64          180
#define LX_PWRITE64         181
#define LX_FTRUNCATE        93
#define LX_TRUNCATE         92
#define LX_UNLINK           10
#define LX_MKDIR            39
#define LX_RMDIR            40
#define LX_RENAME           38
#define LX_ACCESS           33
#define LX_GETDENTS64       217
#define LX_DUP              41
#define LX_DUP3             358
#define LX_FCNTL            55
#define LX_PIPE2            359
#define LX_BRK              45
#define LX_MMAP2            192
#define LX_MUNMAP           91
#define LX_MPROTECT         125
#define LX_MADVISE          220
#define LX_GETPID           20
#define LX_GETPPID          64
#define LX_GETTID           224
#define LX_GETUID           24
#define LX_GETEUID          49
#define LX_GETGID           47
#define LX_GETEGID          50
#define LX_UNAME            122
#define LX_SYSINFO          116
#define LX_CLOCK_GETTIME    263
#define LX_CLOCK_GETRES     264
#define LX_GETTIMEOFDAY     78
#define LX_NANOSLEEP        162
#define LX_GETRANDOM        384
#define LX_GETCWD           183
#define LX_CHDIR            12
#define LX_STATX            397
#define LX_SET_TID_ADDRESS  256
#define LX_MEMBARRIER       389
#define LX_FUTEX            240
#define LX_CLONE            120
#define LX_PSELECT6         335
#define LX_UNKNOWN_NR       9999

#define LX_AT_FDCWD         (-100)
#define LX_O_RDONLY         0
#define LX_O_RDWR           2
#define LX_O_CREAT          0x40
#define LX_O_TRUNC          0x200
#define LX_O_DIRECTORY      0x10000
#define LX_F_GETFD          1
#define LX_F_SETFD          2
#define LX_F_GETFL          3
#define LX_F_DUPFD          0
#define LX_FD_CLOEXEC       1
#define LX_SEEK_SET         0
#define LX_SEEK_END         2
#define LX_PROT_READ        1
#define LX_PROT_WRITE       2
#define LX_MAP_PRIVATE      2
#define LX_MAP_ANONYMOUS    0x20
#define LX_CLOCK_REALTIME   0
#define LX_CLOCK_MONOTONIC  1

#define LX_ENOENT           2
#define LX_EBADF            9
#define LX_EEXIST           17
#define LX_EINVAL           22
#define LX_ENOSYS           38

typedef long lx_long;

/* ------------------------------------------------------------------
 * Linux 系统调用（ARM EABI：号在 r7，svc #0）
 * ------------------------------------------------------------------ */
static lx_long lx1(lx_long n, lx_long a0v)
{
    register lx_long r0 __asm__("r0") = a0v;
    register lx_long r7 __asm__("r7") = n;

    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r7) : "memory");
    return r0;
}

static lx_long lx2(lx_long n, lx_long a0v, lx_long a1v)
{
    register lx_long r0 __asm__("r0") = a0v;
    register lx_long r1 __asm__("r1") = a1v;
    register lx_long r7 __asm__("r7") = n;

    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r7) : "memory");
    return r0;
}

static lx_long lx3(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v)
{
    register lx_long r0 __asm__("r0") = a0v;
    register lx_long r1 __asm__("r1") = a1v;
    register lx_long r2 __asm__("r2") = a2v;
    register lx_long r7 __asm__("r7") = n;

    __asm__ volatile("svc #0"
                     : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static lx_long lx4(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v, lx_long a3v)
{
    register lx_long r0 __asm__("r0") = a0v;
    register lx_long r1 __asm__("r1") = a1v;
    register lx_long r2 __asm__("r2") = a2v;
    register lx_long r3 __asm__("r3") = a3v;
    register lx_long r7 __asm__("r7") = n;

    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r7)
                     : "memory");
    return r0;
}

static lx_long lx5(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v,
                   lx_long a3v, lx_long a4v)
{
    register lx_long r0 __asm__("r0") = a0v;
    register lx_long r1 __asm__("r1") = a1v;
    register lx_long r2 __asm__("r2") = a2v;
    register lx_long r3 __asm__("r3") = a3v;
    register lx_long r4 __asm__("r4") = a4v;
    register lx_long r7 __asm__("r7") = n;

    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7)
                     : "memory");
    return r0;
}

static lx_long lx6(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v,
                   lx_long a3v, lx_long a4v, lx_long a5v)
{
    register lx_long r0 __asm__("r0") = a0v;
    register lx_long r1 __asm__("r1") = a1v;
    register lx_long r2 __asm__("r2") = a2v;
    register lx_long r3 __asm__("r3") = a3v;
    register lx_long r4 __asm__("r4") = a4v;
    register lx_long r5 __asm__("r5") = a5v;
    register lx_long r7 __asm__("r7") = n;

    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

/* ------------------------------------------------------------------
 * 极小的运行时（没有 libc / 没有 libgcc）
 * ------------------------------------------------------------------ */
static unsigned long s_len(const char *s)
{
    unsigned long n = 0ul;

    while (s[n] != '\0')
    {
        n++;
    }
    return n;
}

static void out(const char *s)
{
    unsigned long n = s_len(s);

    if (n != 0ul)
    {
        (void)lx3(LX_WRITE, 1, (lx_long)(unsigned long)s, (lx_long)n);
    }
}

static void out_num(lx_long v)
{
    char buf[16];
    unsigned long u;
    int i = 15;

    buf[i] = '\0';
    u = (v < 0) ? (unsigned long)(-v) : (unsigned long)v;
    do
    {
        buf[--i] = (char)('0' + (u % 10ul));
        u /= 10ul;
    } while (u != 0ul);
    if (v < 0)
    {
        buf[--i] = '-';
    }
    out(&buf[i]);
}

/* -O2 对结构体拷贝 / 循环清零会发 memcpy/memset；没有 libc，自己给。 */
void *memcpy(void *dst, const void *src, unsigned long n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    unsigned long i;

    for (i = 0ul; i < n; i++)
    {
        d[i] = s[i];
    }
    return dst;
}

void *memset(void *dst, int c, unsigned long n)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned long i;

    for (i = 0ul; i < n; i++)
    {
        d[i] = (unsigned char)c;
    }
    return dst;
}

int memcmp(const void *a, const void *b, unsigned long n)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    unsigned long i;

    for (i = 0ul; i < n; i++)
    {
        if (x[i] != y[i])
        {
            return (int)x[i] - (int)y[i];
        }
    }
    return 0;
}

static int str_eq(const char *a, const char *b)
{
    unsigned long i = 0ul;

    while ((a[i] != '\0') && (a[i] == b[i]))
    {
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

static unsigned int rd16(const unsigned char *b, unsigned long off)
{
    return (unsigned int)b[off] | ((unsigned int)b[off + 1ul] << 8);
}

static unsigned int rd32(const unsigned char *b, unsigned long off)
{
    return (unsigned int)b[off] |
           ((unsigned int)b[off + 1ul] << 8) |
           ((unsigned int)b[off + 2ul] << 16) |
           ((unsigned int)b[off + 3ul] << 24);
}

static int g_fail;

static void check(const char *name, lx_long got, lx_long want)
{
    out("[CMP] ");
    out(name);
    out(" = ");
    out_num(got);
    if (got != want)
    {
        out(" FAIL (want ");
        out_num(want);
        out(")\n");
        g_fail++;
    }
    else
    {
        out(" ok\n");
    }
}

/* getdents64 的 linux_dirent64：d_ino@0(u64) d_off@8(u64) d_reclen@16(u16)
 * d_type@18(u8) d_name@19。按 d_reclen 步进，在 n 字节里找名字。 */
static int dir_has(const unsigned char *buf, lx_long n, const char *name)
{
    lx_long off = 0;

    while ((off + 19) <= n)
    {
        unsigned int reclen = rd16(buf, (unsigned long)off + 16ul);

        if ((reclen < 19u) || ((off + (lx_long)reclen) > n))
        {
            break;
        }
        if (str_eq((const char *)(buf + off + 19), name) == 1)
        {
            return 1;
        }
        off += (lx_long)reclen;
    }
    return 0;
}

struct lx_utsname
{
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

struct lx_timespec
{
    lx_long tv_sec;
    lx_long tv_nsec;
};

struct lx_timeval
{
    lx_long tv_sec;
    lx_long tv_usec;
};

static struct lx_utsname s_uts;
static unsigned char s_sysinfo[64];
static unsigned char s_statx[256];
static unsigned char s_dirbuf[512];
static char s_buf[64];
static char s_cwd[64];
static int s_tid_word;
static int s_pipe[2];

/* ------------------------------------------------------------------
 * 程序主体
 * ------------------------------------------------------------------ */
int lx_main(lx_long argc, char **argv);

int lx_main(lx_long argc, char **argv)
{
    lx_long rc;
    lx_long pid;
    lx_long fd;
    lx_long d1;
    lx_long d2;
    lx_long d3;
    lx_long fa;
    lx_long fb;
    lx_long dfd;
    lx_long heap0;
    lx_long heap1;
    lx_long mp;
    lx_long mono_sec;
    lx_long elapsed_ns;
    struct lx_timespec ts;
    struct lx_timespec res;
    struct lx_timespec t0;
    struct lx_timespec t1;
    struct lx_timespec req;
    struct lx_timeval tv;
    unsigned long i;

    (void)argc;
    (void)argv;

    out("[CMP] start on Linux ARM EABI\n");

    /* ---------------- 1) 身份 / 系统信息 ---------------- */
    pid = lx1(LX_GETPID, 0);
    check("getpid > 0", (pid > 0) ? 1 : 0, 1);
    check("gettid == getpid", (lx1(LX_GETTID, 0) == pid) ? 1 : 0, 1);
    check("getppid == 0 (no fork tier)", lx1(LX_GETPPID, 0), 0);
    check("getuid == 0", lx1(LX_GETUID, 0), 0);
    check("geteuid == 0", lx1(LX_GETEUID, 0), 0);
    check("getgid == 0", lx1(LX_GETGID, 0), 0);
    check("getegid == 0", lx1(LX_GETEGID, 0), 0);
    check("set_tid_address == getpid",
          (lx1(LX_SET_TID_ADDRESS, (lx_long)(unsigned long)&s_tid_word) == pid) ? 1 : 0, 1);

    memset(&s_uts, 0, sizeof(s_uts));
    rc = lx1(LX_UNAME, (lx_long)(unsigned long)&s_uts);
    check("uname rc == 0", rc, 0);
    check("uname sysname is ArkRTOS", str_eq(s_uts.sysname, "ArkRTOS"), 1);
    check("uname machine is armv7l", str_eq(s_uts.machine, "armv7l"), 1);

    memset(s_sysinfo, 0, sizeof(s_sysinfo));
    rc = lx1(LX_SYSINFO, (lx_long)(unsigned long)s_sysinfo);
    check("sysinfo rc == 0", rc, 0);
    check("sysinfo totalram > 0", (rd32(s_sysinfo, 16ul) > 0u) ? 1 : 0, 1);
    check("sysinfo mem_unit == 1", (lx_long)rd32(s_sysinfo, 52ul), 1);
    check("sysinfo procs >= 1", (rd16(s_sysinfo, 40ul) >= 1u) ? 1 : 0, 1);

    memset(s_cwd, 0, sizeof(s_cwd));
    rc = lx2(LX_GETCWD, (lx_long)(unsigned long)s_cwd, (lx_long)sizeof(s_cwd));
    check("getcwd rc == 2", rc, 2);
    check("getcwd is /", str_eq(s_cwd, "/"), 1);
    check("chdir / rc == 0", lx1(LX_CHDIR, (lx_long)(unsigned long)"/"), 0);

    check("membarrier QUERY == 0", lx3(LX_MEMBARRIER, 0, 0, 0), 0);

    /* ---------------- 2) 时钟与睡眠 ---------------- */
    ts.tv_sec = -1;
    ts.tv_nsec = -1;
    rc = lx2(LX_CLOCK_GETTIME, LX_CLOCK_MONOTONIC, (lx_long)(unsigned long)&ts);
    check("clock_gettime MONOTONIC rc == 0", rc, 0);
    check("monotonic nsec in range",
          ((ts.tv_nsec >= 0) && (ts.tv_nsec < 1000000000L)) ? 1 : 0, 1);
    mono_sec = ts.tv_sec;

    ts.tv_sec = -1;
    ts.tv_nsec = -1;
    rc = lx2(LX_CLOCK_GETTIME, LX_CLOCK_REALTIME, (lx_long)(unsigned long)&ts);
    check("clock_gettime REALTIME rc == 0", rc, 0);
    check("realtime nsec in range",
          ((ts.tv_nsec >= 0) && (ts.tv_nsec < 1000000000L)) ? 1 : 0, 1);
    check("realtime sec >= monotonic sec", (ts.tv_sec >= mono_sec) ? 1 : 0, 1);

    res.tv_sec = -1;
    res.tv_nsec = -1;
    rc = lx2(LX_CLOCK_GETRES, LX_CLOCK_MONOTONIC, (lx_long)(unsigned long)&res);
    check("clock_getres rc == 0", rc, 0);
    check("clock_getres nsec == 1000000", res.tv_nsec, 1000000);

    tv.tv_sec = -1;
    tv.tv_usec = -1;
    rc = lx2(LX_GETTIMEOFDAY, (lx_long)(unsigned long)&tv, 0);
    check("gettimeofday rc == 0", rc, 0);
    check("gettimeofday usec in range",
          ((tv.tv_usec >= 0) && (tv.tv_usec < 1000000L)) ? 1 : 0, 1);

    t0.tv_sec = 0;
    t0.tv_nsec = 0;
    (void)lx2(LX_CLOCK_GETTIME, LX_CLOCK_MONOTONIC, (lx_long)(unsigned long)&t0);
    req.tv_sec = 0;
    req.tv_nsec = 30000000L;
    rc = lx2(LX_NANOSLEEP, (lx_long)(unsigned long)&req, 0);
    check("nanosleep 30ms rc == 0", rc, 0);
    t1.tv_sec = 0;
    t1.tv_nsec = 0;
    (void)lx2(LX_CLOCK_GETTIME, LX_CLOCK_MONOTONIC, (lx_long)(unsigned long)&t1);
    elapsed_ns = ((t1.tv_sec - t0.tv_sec) * 1000000000L) +
                 (t1.tv_nsec - t0.tv_nsec);
    check("nanosleep elapsed >= 20 ms", (elapsed_ns >= 20000000L) ? 1 : 0, 1);

    /* ---------------- 3) 内存 ---------------- */
    heap0 = lx1(LX_BRK, 0);
    check("brk(0) > 0", (heap0 > 0) ? 1 : 0, 1);
    heap1 = lx1(LX_BRK, heap0 + 8192);
    check("brk(+8192)", heap1, heap0 + 8192);
    if (heap1 == (heap0 + 8192))
    {
        volatile unsigned char *hp = (volatile unsigned char *)(unsigned long)heap0;

        hp[0] = 0x5Au;
        hp[8191] = 0xA5u;
        check("brk memory write/read",
              ((hp[0] == 0x5Au) && (hp[8191] == 0xA5u)) ? 1 : 0, 1);
    }
    else
    {
        check("brk memory write/read", 0, 1);
    }

    mp = lx6(LX_MMAP2, 0, 8192, LX_PROT_READ | LX_PROT_WRITE,
             LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    check("mmap2 anon > 0", (mp > 0) ? 1 : 0, 1);
    if (mp > 0)
    {
        volatile unsigned char *q = (volatile unsigned char *)(unsigned long)mp;

        q[0] = 0xA5u;
        q[4095] = 0x5Au;
        q[8191] = 0x3Cu;
        check("mmap2 write/read",
              ((q[0] == 0xA5u) && (q[4095] == 0x5Au) && (q[8191] == 0x3Cu)) ? 1 : 0, 1);
    }
    else
    {
        check("mmap2 write/read", 0, 1);
    }
    check("mmap2 flags=0 == -ENOSYS",
          lx6(LX_MMAP2, 0, 4096, LX_PROT_READ | LX_PROT_WRITE, 0, -1, 0),
          -LX_ENOSYS);
    check("mprotect unaligned == -EINVAL",
          lx3(LX_MPROTECT, (mp > 0) ? (mp + 1) : 1, 4096, LX_PROT_READ),
          -LX_EINVAL);
    check("mprotect aligned == 0",
          (mp > 0) ? lx3(LX_MPROTECT, mp, 4096, LX_PROT_READ) : -999, 0);
    check("madvise aligned == 0",
          (mp > 0) ? lx3(LX_MADVISE, mp, 4096, 0) : -999, 0);
    check("munmap == 0", (mp > 0) ? lx2(LX_MUNMAP, mp, 8192) : -999, 0);

    /* ---------------- 4) 文件 ---------------- */
    fd = lx4(LX_OPENAT, LX_AT_FDCWD, (lx_long)(unsigned long)"/cmp.dat",
             LX_O_CREAT | LX_O_RDWR | LX_O_TRUNC, 0644);
    check("openat create >= 3", (fd >= 3) ? 1 : 0, 1);
    if (fd >= 3)
    {
        rc = lx3(LX_WRITE, fd, (lx_long)(unsigned long)"hello-cmp", 9);
        check("write 9 == 9", rc, 9);
        check("lseek SET 0 == 0", lx3(LX_LSEEK, fd, 0, LX_SEEK_SET), 0);
        memset(s_buf, 0, sizeof(s_buf));
        rc = lx3(LX_READ, fd, (lx_long)(unsigned long)s_buf, 16);
        check("read 9 == 9", rc, 9);
        check("read content matches", str_eq(s_buf, "hello-cmp"), 1);
        check("lseek END == 9", lx3(LX_LSEEK, fd, 0, LX_SEEK_END), 9);

        rc = lx4(LX_PWRITE64, fd, (lx_long)(unsigned long)"XY", 2, 1);
        check("pwrite64 2 == 2", rc, 2);
        s_buf[0] = 0;
        s_buf[1] = 0;
        rc = lx4(LX_PREAD64, fd, (lx_long)(unsigned long)s_buf, 2, 1);
        check("pread64 2 == 2", rc, 2);
        check("pread content XY",
              ((s_buf[0] == 'X') && (s_buf[1] == 'Y')) ? 1 : 0, 1);

        check("ftruncate 4 == 0", lx2(LX_FTRUNCATE, fd, 4), 0);
        check("lseek END after ftruncate == 4",
              lx3(LX_LSEEK, fd, 0, LX_SEEK_END), 4);

        memset(s_statx, 0, sizeof(s_statx));
        rc = lx5(LX_STATX, LX_AT_FDCWD, (lx_long)(unsigned long)"/cmp.dat",
                 0, 0, (lx_long)(unsigned long)s_statx);
        check("statx rc == 0", rc, 0);
        check("statx size == 4", (lx_long)rd32(s_statx, 40ul), 4);
        check("statx mode is regular",
              ((rd16(s_statx, 28ul) & 0xF000u) == 0x8000u) ? 1 : 0, 1);

        d1 = lx1(LX_DUP, fd);
        check("dup >= 3 and new", ((d1 >= 3) && (d1 != fd)) ? 1 : 0, 1);
        d2 = lx3(LX_DUP3, fd, 20, 0);
        check("dup3 to 20 == 20", d2, 20);
        check("fcntl GETFD == 0", lx3(LX_FCNTL, fd, LX_F_GETFD, 0), 0);
        check("fcntl SETFD == 0",
              lx3(LX_FCNTL, fd, LX_F_SETFD, LX_FD_CLOEXEC), 0);
        check("fcntl GETFD after SETFD == 1",
              lx3(LX_FCNTL, fd, LX_F_GETFD, 0), 1);
        rc = lx3(LX_FCNTL, fd, LX_F_GETFL, 0);
        check("fcntl GETFL is O_RDWR", ((rc & 3) == LX_O_RDWR) ? 1 : 0, 1);
        d3 = lx3(LX_FCNTL, fd, LX_F_DUPFD, 30);
        check("fcntl F_DUPFD >= 30", (d3 >= 30) ? 1 : 0, 1);

        check("close fd == 0", lx1(LX_CLOSE, fd), 0);
        check("close dup fd == 0", (d1 >= 3) ? lx1(LX_CLOSE, d1) : -999, 0);
        check("close dup3 fd == 0", (d2 == 20) ? lx1(LX_CLOSE, d2) : -999, 0);
        check("close dupfd == 0", (d3 >= 30) ? lx1(LX_CLOSE, d3) : -999, 0);
    }

    check("truncate to 2 == 0",
          lx2(LX_TRUNCATE, (lx_long)(unsigned long)"/cmp.dat", 2), 0);
    check("access existing == 0",
          lx2(LX_ACCESS, (lx_long)(unsigned long)"/cmp.dat", 0), 0);
    check("access missing == -ENOENT",
          lx2(LX_ACCESS, (lx_long)(unsigned long)"/cmp.nope", 0), -LX_ENOENT);
    check("rename == 0",
          lx2(LX_RENAME, (lx_long)(unsigned long)"/cmp.dat",
              (lx_long)(unsigned long)"/cmp2.dat"), 0);
    check("access old name after rename == -ENOENT",
          lx2(LX_ACCESS, (lx_long)(unsigned long)"/cmp.dat", 0), -LX_ENOENT);
    check("access new name exists == 0",
          lx2(LX_ACCESS, (lx_long)(unsigned long)"/cmp2.dat", 0), 0);
    check("unlink == 0", lx1(LX_UNLINK, (lx_long)(unsigned long)"/cmp2.dat"), 0);
    check("access after unlink == -ENOENT",
          lx2(LX_ACCESS, (lx_long)(unsigned long)"/cmp2.dat", 0), -LX_ENOENT);
    check("mkdir == 0", lx2(LX_MKDIR, (lx_long)(unsigned long)"/cmpdir", 0755), 0);
    check("mkdir again == -EEXIST",
          lx2(LX_MKDIR, (lx_long)(unsigned long)"/cmpdir", 0755), -LX_EEXIST);
    check("rmdir == 0", lx1(LX_RMDIR, (lx_long)(unsigned long)"/cmpdir"), 0);

    /* ---------------- 5) 目录枚举 ---------------- */
    check("mkdir cmpd == 0",
          lx2(LX_MKDIR, (lx_long)(unsigned long)"/cmpd", 0755), 0);
    fa = lx4(LX_OPENAT, LX_AT_FDCWD, (lx_long)(unsigned long)"/cmpd/ca",
             LX_O_CREAT | LX_O_RDWR | LX_O_TRUNC, 0644);
    check("create cmpd/ca", (fa >= 3) ? 1 : 0, 1);
    if (fa >= 3)
    {
        (void)lx1(LX_CLOSE, fa);
    }
    fb = lx4(LX_OPENAT, LX_AT_FDCWD, (lx_long)(unsigned long)"/cmpd/cb",
             LX_O_CREAT | LX_O_RDWR | LX_O_TRUNC, 0644);
    check("create cmpd/cb", (fb >= 3) ? 1 : 0, 1);
    if (fb >= 3)
    {
        (void)lx1(LX_CLOSE, fb);
    }
    dfd = lx4(LX_OPENAT, LX_AT_FDCWD, (lx_long)(unsigned long)"/cmpd",
              LX_O_RDONLY | LX_O_DIRECTORY, 0);
    check("openat dir O_DIRECTORY >= 3", (dfd >= 3) ? 1 : 0, 1);
    if (dfd >= 3)
    {
        memset(s_dirbuf, 0, sizeof(s_dirbuf));
        rc = lx3(LX_GETDENTS64, dfd, (lx_long)(unsigned long)s_dirbuf,
                 (lx_long)sizeof(s_dirbuf));
        check("getdents64 > 0", (rc > 0) ? 1 : 0, 1);
        check("getdents sees ca and cb",
              ((rc > 0) && (dir_has(s_dirbuf, rc, "ca") == 1) &&
               (dir_has(s_dirbuf, rc, "cb") == 1)) ? 1 : 0, 1);
        check("close dir == 0", lx1(LX_CLOSE, dfd), 0);
    }
    check("unlink cmpd/ca == 0",
          lx1(LX_UNLINK, (lx_long)(unsigned long)"/cmpd/ca"), 0);
    check("unlink cmpd/cb == 0",
          lx1(LX_UNLINK, (lx_long)(unsigned long)"/cmpd/cb"), 0);
    check("rmdir cmpd == 0",
          lx1(LX_RMDIR, (lx_long)(unsigned long)"/cmpd"), 0);

    /* ---------------- 6) 管道 ---------------- */
    s_pipe[0] = -1;
    s_pipe[1] = -1;
    rc = lx2(LX_PIPE2, (lx_long)(unsigned long)s_pipe, 0);
    check("pipe2 == 0", rc, 0);
    if (rc == 0)
    {
        check("pipe write 5 == 5",
              lx3(LX_WRITE, s_pipe[1], (lx_long)(unsigned long)"pipe!", 5), 5);
        memset(s_buf, 0, 8);
        check("pipe read 5 == 5",
              lx3(LX_READ, s_pipe[0], (lx_long)(unsigned long)s_buf, 5), 5);
        check("pipe content matches", str_eq(s_buf, "pipe!"), 1);
        check("close pipe write == 0", lx1(LX_CLOSE, s_pipe[1]), 0);
        check("pipe read EOF == 0",
              lx3(LX_READ, s_pipe[0], (lx_long)(unsigned long)s_buf, 4), 0);
        check("close pipe read == 0", lx1(LX_CLOSE, s_pipe[0]), 0);
    }

    /* ---------------- 7) 随机 ---------------- */
    memset(s_buf, 0, 16);
    rc = lx3(LX_GETRANDOM, (lx_long)(unsigned long)s_buf, 16, 0);
    check("getrandom 16 == 16", rc, 16);
    check("getrandom bad flags == -EINVAL",
          lx3(LX_GETRANDOM, (lx_long)(unsigned long)s_buf, 16, 0x40), -LX_EINVAL);

    /* ---------------- 8) 错误面与档位边界 ---------------- */
    check("openat missing == -ENOENT",
          lx4(LX_OPENAT, LX_AT_FDCWD, (lx_long)(unsigned long)"/cmp-nope",
              LX_O_RDONLY, 0), -LX_ENOENT);
    check("read(-1) == -EBADF",
          lx3(LX_READ, -1, (lx_long)(unsigned long)s_buf, 4), -LX_EBADF);
    check("close(999) == -EBADF", lx1(LX_CLOSE, 999), -LX_EBADF);
    check("unknown nr 9999 == -ENOSYS", lx1(LX_UNKNOWN_NR, 0), -LX_ENOSYS);
    check("clone (fork tier off) == -ENOSYS",
          lx5(LX_CLONE, 17, 0, 0, 0, 0), -LX_ENOSYS);
    check("futex (futex tier off) == -ENOSYS",
          lx4(LX_FUTEX, (lx_long)(unsigned long)&s_tid_word, 0, 0, 0),
          -LX_ENOSYS);
    check("pselect6 (select tier off) == -ENOSYS",
          lx4(LX_PSELECT6, 0, 0, 0, 0), -LX_ENOSYS);

    if (g_fail == 0)
    {
        out("[CMP] PASS compat checks all ok\n");
    }
    else
    {
        out("[CMP] FAIL count=");
        out_num(g_fail);
        out("\n");
    }
    return (g_fail == 0) ? 0 : 1;
}

/* Linux 入口：sp -> [argc][argv..][NULL][envp..][NULL] */
__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile(
        "ldr r0, [sp]\n"          /* argc              */
        "add r1, sp, #4\n"        /* argv              */
        "bl  lx_main\n"
        "mov r7, #248\n"          /* exit_group        */
        "svc #0\n"
        "1: b 1b\n");
}
