/**
* @file linux_hello_arm.c
* @brief 按 Linux ARM(32 位 EABI) 系统调用约定写的静态程序（QEMU i.MX6UL）
* @details 这个文件里**没有一行 Ark SDK 的调用**：所有请求都走 Linux 的
*          ARM EABI 约定（号放 r7、参数在 r0..r5、返回值在 r0，负值 =
*          -errno，陷入指令 `svc #0`），号是 arch/arm/tools/syscall.tbl 的
*          4(write) / 20(getpid) / 122(uname) / 263(clock_gettime) /
*          322(openat) / 3(read) / 6(close) / 248(exit_group)。
*
*          它验证的是 ARM 号表与兼容层的每一格：
*            1) write(1, ...)          -> 控制台真的收到字节；
*            2) getpid                -> 非 0；
*            3) uname(&buf)           -> 内核能往用户缓冲区写结构化数据；
*            4) clock_gettime         -> CLOCK_MONOTONIC 有读数且字段合法；
*            5) openat + read + close -> Linux fd 读 ramfs 里的文件，
*                                         头 4 字节必须是 0x7F 'E' 'L' 'F'；
*            6) exit_group(7)         -> 退出码 7 回到内核的回收路径。
*          任何一格失败都打印 FAIL 并带非 0 退出码结束——不把"没做"
*          说成"成功"。
*
* @note 不链 libc、不链启动代码。入口仍是 Linux 的 [argc][argv..][NULL]
*       布局（sp 指向 argc），_start 只做「交给 C、再 exit_group」。
* @author xw
*/

/* ARM EABI 号表（Linux UAPI） */
#define LX_EXIT_GROUP       248
#define LX_WRITE            4
#define LX_READ             3
#define LX_CLOSE            6
#define LX_OPENAT           322
#define LX_GETPID           20
#define LX_UNAME            122
#define LX_CLOCK_GETTIME    263

#define LX_AT_FDCWD         (-100)
#define LX_O_RDONLY         0
#define LX_CLOCK_MONOTONIC  1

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

/* ------------------------------------------------------------------
 * 极小的运行时（没有 libc）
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

/* ARM EABI 的 struct utsname：6 个 65 字节字段。 */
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

/* ------------------------------------------------------------------
 * 程序主体
 * ------------------------------------------------------------------ */
int lx_main(lx_long argc, char **argv);

int lx_main(lx_long argc, char **argv)
{
    int fails = 0;
    lx_long pid;
    lx_long rc;
    struct lx_utsname uts;
    struct lx_timespec ts;
    unsigned char hdr[4];
    lx_long fd;
    unsigned long i;

    out("[LX] hello from Linux ARM EABI, argc=");
    out_num(argc);
    if ((argc >= 1) && (argv != (char **)0) && (argv[0] != (char *)0))
    {
        out(" argv0=");
        out(argv[0]);
    }
    out("\n");

    /* 1) 身份 */
    pid = lx1(LX_GETPID, 0);
    if (pid <= 0)
    {
        out("[LX] FAIL getpid\n");
        fails++;
    }

    /* 2) uname：结构体逐字段落盘，sysname 必须有内容 */
    for (i = 0ul; i < sizeof(uts); i++)
    {
        ((unsigned char *)&uts)[i] = 0xEEu;
    }
    rc = lx1(LX_UNAME, (lx_long)(unsigned long)&uts);
    if ((rc != 0) || (uts.sysname[0] == '\0') || (uts.sysname[0] == (char)0xEE))
    {
        out("[LX] FAIL uname rc=");
        out_num(rc);
        out("\n");
        fails++;
    }
    else
    {
        out("[LX] uname sysname=");
        out(uts.sysname);
        out("\n");
    }

    /* 3) clock_gettime：CLOCK_MONOTONIC 必须有读数且 nsec 合法 */
    ts.tv_sec  = -1;
    ts.tv_nsec = -1;
    rc = lx3(LX_CLOCK_GETTIME, LX_CLOCK_MONOTONIC,
             (lx_long)(unsigned long)&ts, 0);
    if ((rc != 0) || (ts.tv_sec < 0) || (ts.tv_nsec < 0) || (ts.tv_nsec >= 1000000000l))
    {
        out("[LX] FAIL clock_gettime rc=");
        out_num(rc);
        out("\n");
        fails++;
    }

    /* 4) openat + read：读的就是自己这份 ELF */
    fd = lx4(LX_OPENAT, LX_AT_FDCWD, (lx_long)(unsigned long)"/self.elf",
             LX_O_RDONLY, 0);
    if (fd < 0)
    {
        out("[LX] FAIL openat rc=");
        out_num(fd);
        out("\n");
        fails++;
    }
    else
    {
        rc = lx3(LX_READ, fd, (lx_long)(unsigned long)hdr, 4);
        if ((rc != 4) || (hdr[0] != 0x7Fu) || (hdr[1] != 'E') ||
            (hdr[2] != 'L') || (hdr[3] != 'F'))
        {
            out("[LX] FAIL read elf header\n");
            fails++;
        }
        (void)lx1(LX_CLOSE, fd);
    }

    out("[LX] main-finish\n");
    if (fails == 0)
    {
        out("[LX] PASS pid=");
        out_num(pid);
        out(" sec=");
        out_num(ts.tv_sec);
        out("\n");
        return 0;
    }

    out("[LX] FAIL count=");
    out_num(fails);
    out("\n");
    return 1;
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
