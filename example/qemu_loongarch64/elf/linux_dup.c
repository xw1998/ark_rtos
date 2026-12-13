/**
* @file linux_dup.c
* @brief dup / dup3 夹具（QEMU LoongArch64，Linux ABI）
* @details 和 linux_pipe.c 一样，这个文件没有一行 Ark SDK 调用：全部走
*          `syscall 0` + `$a7` 的 LoongArch Linux 约定。它要证的是 dup(23) 与
*          dup3(24) 这一档的行为，每一条都是可证伪的读数：
*
*            1) dup 成功，回一个**新的** fd 号（>=3 且不等于源号）；
*            2) 写进副本的字节能从原读端读到（管道对象是同一个）；
*            3) 原写端关掉之后副本仍然可写（引用是按 fd 记的，不是按名字）；
*            4) 所有写端都关掉之后读端读到 EOF；
*            5) dup3(pw, 1, 0) 把 stdout 指到管道，write(1, ...) 真的落进去；
*            6) close(1) 把重定向撤掉（之后 fd 1 回到控制台）；
*            7) dup3 覆盖一个已经在用的 fd（Linux 语义：先关掉再指过去），
*               被覆盖的写端不再能写；
*            8) dup(0) 造出一个控制台引用：读它回 EOF；
*            9) 失败面：dup(不存在的号) / dup3(old==new) /
*               dup3(不存在的号, 1) 各回什么；dup3(..., O_CLOEXEC)
*               现在被接受，并且记下的 FD_CLOEXEC 能被 F_GETFD 读回；
*           10) fcntl(25)：F_GETFD/F_SETFD 往返、管道两端与控制台的
*               F_GETFL 读数、F_SETFL 对管道清 O_NONBLOCK 回 -EINVAL、
*               F_DUPFD / F_DUPFD_CLOEXEC 的取号规则、未知 cmd 与坏 fd。
*
* @note 本夹具的输出走 **fd 2**：第 5 组用例会把 fd 1 重定向到管道，用 fd 1
*       打印的话读数会跑进那条管道里，被自己吃掉。fd 2 这一档与 fd 1 走同一
*       条控制台路径，读数照样落在串口上。
* @note 不链 libc、不链启动代码，入口仍是 Linux 的 [argc][argv..][NULL]。
* @author xw
*/

#define LX_DUP              23
#define LX_DUP3             24
#define LX_FCNTL            25
#define LX_CLOSE            57
#define LX_PIPE2            59
#define LX_READ             63
#define LX_WRITE            64
#define LX_EXIT             93

#define LX_EBADF            9
#define LX_EAGAIN           11
#define LX_EINVAL           22

#define LX_O_RDONLY         0x0
#define LX_O_WRONLY         0x1
#define LX_O_RDWR           0x2
#define LX_O_NONBLOCK       0x800
#define LX_O_CLOEXEC        0x80000

#define LX_F_DUPFD          0
#define LX_F_GETFD          1
#define LX_F_SETFD          2
#define LX_F_GETFL          3
#define LX_F_SETFL          4
#define LX_F_DUPFD_CLOEXEC  1030
#define LX_FD_CLOEXEC       1

/* T23：socketpair 端点语义用到的号与常量 */
#define LX_SOCKETPAIR       199
#define LX_GETSOCKNAME      204
#define LX_GETPEERNAME      205
#define LX_SENDTO           206
#define LX_RECVFROM         207
#define LX_SETSOCKOPT       208
#define LX_GETSOCKOPT       209
#define LX_SHUTDOWN         210

#define LX_AF_UNIX          1
#define LX_SOCK_STREAM      1
#define LX_SOCK_DGRAM       2
#define LX_SOCK_SEQPACKET   5
#define LX_SOCK_NONBLOCK    0x800

#define LX_SOL_SOCKET       1
#define LX_SO_TYPE          3
#define LX_SO_DOMAIN        39
#define LX_MSG_PEEK         0x2
#define LX_MSG_TRUNC        0x20
#define LX_MSG_DONTWAIT     0x40
#define LX_MSG_NOSIGNAL     0x4000
#define LX_SHUT_RD          0
#define LX_SHUT_WR          1
#define LX_SHUT_RDWR        2

/* T24：seccomp(277) 过滤器用到的号与常量 */
#define LX_SECCOMP          277
#define LX_GETPID           172
#define LX_GETPPID          173
#define LX_GETUID           174

#define LX_SEC_STRICT       0
#define LX_SEC_FILTER       1
#define LX_SEC_ACTION_AVAIL 2
#define LX_SEC_NOTIF_SIZES  3

#define LX_SEC_ERRNO        0x00050000
#define LX_SEC_ALLOW        0x7fff0000

#define LX_BPF_LD           0x00
#define LX_BPF_LDX          0x01
#define LX_BPF_ST           0x02
#define LX_BPF_ALU          0x04
#define LX_BPF_JMP          0x05
#define LX_BPF_RET          0x06
#define LX_BPF_MISC         0x07
#define LX_BPF_W            0x00
#define LX_BPF_ABS          0x20
#define LX_BPF_JEQ          0x10
#define LX_BPF_K            0x00

#define LX_EFAULT           14
#define LX_EOPNOTSUPP       95

/* T25：bpf(280) 用到的号与常量（syscall cmd / map 类型 / prog 类型） */
#define LX_BPF              280
#define LX_BPF_MAP_CREATE      0
#define LX_BPF_MAP_LOOKUP      1
#define LX_BPF_MAP_UPDATE      2
#define LX_BPF_MAP_NEXT_KEY    4
#define LX_BPF_PROG_LOAD       5
#define LX_BPF_OBJ_PIN         6
#define LX_BPF_PROG_TEST_RUN   10
#define LX_BPF_OBJ_INFO        15
#define LX_BPF_MAP_TYPE_HASH   1
#define LX_BPF_MAP_TYPE_ARRAY  2
#define LX_BPF_PROG_TYPE_SOCKFLT 1

/* T26：memfd_secret(447) 夹具用到的号与常量 */
#define LX_FTRUNCATE        46
#define LX_MMAP             222
#define LX_LSEEK            62
#define LX_MEMFD_SECRET     447
#define LX_MAP_SHARED       0x1
#define LX_MAP_PRIVATE      0x2
#define LX_PROT_READ        0x1
#define LX_PROT_WRITE       0x2
#define LX_ENOMEM           12
#define LX_ENFILE           23
#define LX_ESPIPE           29

#define LX_ENOENT           2
#define LX_E2BIG            7

#define LX_EPIPE            32
#define LX_ECONNREFUSED     111
#define LX_ENOTSOCK         88
#define LX_ENOPROTOOPT      92

typedef long lx_long;

/* ------------------------------------------------------------------
 * Linux 系统调用（LoongArch ABI：syscall 0 + $a7）
 * ------------------------------------------------------------------ */
static lx_long lx1(lx_long n, lx_long a0v)
{
    register lx_long r_a0 __asm__("a0") = a0v;
    register lx_long r_a7 __asm__("a7") = n;

    __asm__ volatile("syscall 0" : "+r"(r_a0) : "r"(r_a7) : "memory");
    return r_a0;
}

static lx_long lx2(lx_long n, lx_long a0v, lx_long a1v)
{
    register lx_long r_a0 __asm__("a0") = a0v;
    register lx_long r_a1 __asm__("a1") = a1v;
    register lx_long r_a7 __asm__("a7") = n;

    __asm__ volatile("syscall 0"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a7)
                     : "memory");
    return r_a0;
}

static lx_long lx3(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v)
{
    register lx_long r_a0 __asm__("a0") = a0v;
    register lx_long r_a1 __asm__("a1") = a1v;
    register lx_long r_a2 __asm__("a2") = a2v;
    register lx_long r_a7 __asm__("a7") = n;

    __asm__ volatile("syscall 0"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a2), "r"(r_a7)
                     : "memory");
    return r_a0;
}

static lx_long lx4(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v, lx_long a3v)
{
    register lx_long r_a0 __asm__("a0") = a0v;
    register lx_long r_a1 __asm__("a1") = a1v;
    register lx_long r_a2 __asm__("a2") = a2v;
    register lx_long r_a3 __asm__("a3") = a3v;
    register lx_long r_a7 __asm__("a7") = n;

    __asm__ volatile("syscall 0"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a2), "r"(r_a3), "r"(r_a7)
                     : "memory");
    return r_a0;
}

static lx_long lx5(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v, lx_long a3v,
                   lx_long a4v)
{
    register lx_long r_a0 __asm__("a0") = a0v;
    register lx_long r_a1 __asm__("a1") = a1v;
    register lx_long r_a2 __asm__("a2") = a2v;
    register lx_long r_a3 __asm__("a3") = a3v;
    register lx_long r_a4 __asm__("a4") = a4v;
    register lx_long r_a7 __asm__("a7") = n;

    __asm__ volatile("syscall 0"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a2), "r"(r_a3), "r"(r_a4), "r"(r_a7)
                     : "memory");
    return r_a0;
}

static lx_long lx6(lx_long n, lx_long a0v, lx_long a1v, lx_long a2v, lx_long a3v,
                   lx_long a4v, lx_long a5v)
{
    register lx_long r_a0 __asm__("a0") = a0v;
    register lx_long r_a1 __asm__("a1") = a1v;
    register lx_long r_a2 __asm__("a2") = a2v;
    register lx_long r_a3 __asm__("a3") = a3v;
    register lx_long r_a4 __asm__("a4") = a4v;
    register lx_long r_a5 __asm__("a5") = a5v;
    register lx_long r_a7 __asm__("a7") = n;

    __asm__ volatile("syscall 0"
                     : "+r"(r_a0)
                     : "r"(r_a1), "r"(r_a2), "r"(r_a3), "r"(r_a4), "r"(r_a5), "r"(r_a7)
                     : "memory");
    return r_a0;
}

/* ------------------------------------------------------------------
 * 极小运行时（没有 libc）；输出走 fd 2，理由见文件头
 * ------------------------------------------------------------------ */
static int s_fail;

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
        (void)lx3(LX_WRITE, 2, (lx_long)(unsigned long)s, (lx_long)n);
    }
}

static void out_num(lx_long v)
{
    char buf[24];
    int  i = 0;
    unsigned long u;

    if (v < 0)
    {
        out("-");
        u = (unsigned long)(-v);
    }
    else
    {
        u = (unsigned long)v;
    }
    if (u == 0ul)
    {
        out("0");
        return;
    }
    while ((u != 0ul) && (i < (int)sizeof(buf)))
    {
        buf[i] = (char)('0' + (int)(u % 10ul));
        u /= 10ul;
        i++;
    }
    while (i > 0)
    {
        char c[2];

        i--;
        c[0] = buf[i];
        c[1] = '\0';
        out(c);
    }
}

static void check(const char *name, lx_long got, lx_long want)
{
    out("[dup] ");
    out(name);
    out(" = ");
    out_num(got);
    if (got != want)
    {
        out(" FAIL (want ");
        out_num(want);
        out(")\n");
        s_fail++;
    }
    else
    {
        out(" ok\n");
    }
}

static void spair_check(const char *name, lx_long got, lx_long want)
{
    out("[spair] ");
    out(name);
    out(" = ");
    out_num(got);
    if (got != want)
    {
        out(" FAIL (want ");
        out_num(want);
        out(")\n");
        s_fail++;
    }
    else
    {
        out(" ok\n");
    }
}

static void sec_check(const char *name, lx_long got, lx_long want)
{
    out("[sec] ");
    out(name);
    out(" = ");
    out_num(got);
    if (got != want)
    {
        out(" FAIL (want ");
        out_num(want);
        out(")\n");
        s_fail++;
    }
    else
    {
        out(" ok\n");
    }
}

static void bpf_check(const char *name, lx_long got, lx_long want)
{
    out("[bpf] ");
    out(name);
    out(" = ");
    out_num(got);
    if (got != want)
    {
        out(" FAIL (want ");
        out_num(want);
        out(")\n");
        s_fail++;
    }
    else
    {
        out(" ok\n");
    }
}

static void sm_check(const char *name, lx_long got, lx_long want)
{
    out("[secmem] ");
    out(name);
    out(" = ");
    out_num(got);
    if (got != want)
    {
        out(" FAIL (want ");
        out_num(want);
        out(")\n");
        s_fail++;
    }
    else
    {
        out(" ok\n");
    }
}

static void bpf_z(char *p, int n)
{
    int i;

    for (i = 0; i < n; i++)
    {
        p[i] = 0;
    }
}

static void bpf_w32(char *p, int off, unsigned int v)
{
    p[off + 0] = (char)(v & 0xFFu);
    p[off + 1] = (char)((v >> 8) & 0xFFu);
    p[off + 2] = (char)((v >> 16) & 0xFFu);
    p[off + 3] = (char)((v >> 24) & 0xFFu);
}

static unsigned int bpf_r32(const char *p, int off)
{
    return (unsigned int)(unsigned char)p[off + 0] |
           ((unsigned int)(unsigned char)p[off + 1] << 8) |
           ((unsigned int)(unsigned char)p[off + 2] << 16) |
           ((unsigned int)(unsigned char)p[off + 3] << 24);
}

static void bpf_w64(char *p, int off, unsigned long v)
{
    int i;

    for (i = 0; i < 8; i++)
    {
        p[off + i] = (char)((v >> (8 * i)) & 0xFFul);
    }
}

/* struct sock_filter 是 8 字节：code(u16) / jt(u8) / jf(u8) / k(u32)，小端。 */
static void sec_insn(char *p, int idx, unsigned int code, unsigned char jt,
                     unsigned char jf, unsigned int k)
{
    char *q = p + (idx * 8);

    q[0] = (char)(code & 0xFFu);
    q[1] = (char)((code >> 8) & 0xFFu);
    q[2] = (char)jt;
    q[3] = (char)jf;
    q[4] = (char)(k & 0xFFu);
    q[5] = (char)((k >> 8) & 0xFFu);
    q[6] = (char)((k >> 16) & 0xFFu);
    q[7] = (char)((k >> 24) & 0xFFu);
}

/* struct sock_fprog（LP64）：len(u16) 在偏移 0，指针在偏移 8（中间是 padding）。 */
static void sec_fprog(char *f, unsigned int len, char *prog)
{
    unsigned long pv = (unsigned long)prog;
    int i;

    for (i = 0; i < 16; i++)
    {
        f[i] = 0;
    }
    f[0] = (char)(len & 0xFFu);
    f[1] = (char)((len >> 8) & 0xFFu);
    f[8] = (char)(pv & 0xFFu);
    f[9] = (char)((pv >> 8) & 0xFFu);
    f[10] = (char)((pv >> 16) & 0xFFu);
    f[11] = (char)((pv >> 24) & 0xFFu);
    f[12] = (char)((pv >> 32) & 0xFFu);
    f[13] = (char)((pv >> 40) & 0xFFu);
    f[14] = (char)((pv >> 48) & 0xFFu);
    f[15] = (char)((pv >> 56) & 0xFFu);
}

static lx_long match(const char *a, const char *b, lx_long n)
{
    lx_long i;

    for (i = 0; i < n; i++)
    {
        if (a[i] != b[i])
        {
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------
 * 静态数据
 * ------------------------------------------------------------------ */
static char s_buf[64];
static char s_ss[80];
static long s_sv[4];
static char s_sec_prog[4 * 8];
static char s_sec_prog2[4 * 8];
static char s_sec_fprog[16];
/* T25：bpf 夹具的缓冲（LP64：attr 里指针字段都是 8 字节） */
static char s_bpf_attr[160];
static char s_bpf_key[32];
static char s_bpf_val[64];
static char s_bpf_prog[16 * 8];
static char s_bpf_pkt[16];
static char s_bpf_lic[16];
static char s_bpf_info[96];

/* ------------------------------------------------------------------
 * 入口
 * ------------------------------------------------------------------ */
void linux_main(unsigned long sp);

__asm__(
    ".section .text._start,\"ax\"\n"
    ".globl _start\n"
    ".type  _start, @function\n"
    "_start:\n"
    "  move $a0, $sp\n"
    "  bl   linux_main\n"
    "1:\n"
    "  b    1b\n"
    ".size  _start, .-_start\n"
    ".previous\n"
);

void linux_main(unsigned long sp)
{
    int     fds[2];
    lx_long d;
    lx_long rc;
    lx_long i;

    (void)sp;

    /* ---------------- 第 1 组：dup 复制一个管道写端 ---------------- */
    rc = lx2(LX_PIPE2, (lx_long)(unsigned long)fds, 0);
    check("pipe2 rc", rc, 0);

    d = lx1(LX_DUP, fds[1]);
    check("dup(writer) is a new fd", ((d >= 3) && (d != (lx_long)fds[1])) ? 1 : 0, 1);

    rc = lx3(LX_WRITE, d, (lx_long)(unsigned long)"abcde", 5);
    check("write through the copy", rc, 5);
    rc = lx3(LX_READ, fds[0], (lx_long)(unsigned long)s_buf, 5);
    check("read from the original reader", rc, 5);
    check("content matches", match(s_buf, "abcde", 5), 1);

    /* 原写端关掉：副本是独立的 fd，管子里的计数只减一份 */
    rc = lx1(LX_CLOSE, fds[1]);
    check("close the original writer", rc, 0);
    rc = lx3(LX_WRITE, d, (lx_long)(unsigned long)"xyz", 3);
    check("copy still writable after close", rc, 3);
    rc = lx3(LX_READ, fds[0], (lx_long)(unsigned long)s_buf, 8);
    check("read the second write", rc, 3);
    check("second content matches", match(s_buf, "xyz", 3), 1);

    /* 最后一个写端关掉 -> 读回 EOF */
    rc = lx1(LX_CLOSE, d);
    check("close the copy", rc, 0);
    rc = lx3(LX_READ, fds[0], (lx_long)(unsigned long)s_buf, 8);
    check("read after all writers closed -> EOF", rc, 0);
    rc = lx1(LX_CLOSE, fds[0]);
    check("close the reader", rc, 0);

    /* ---------------- 第 2 组：失败面 ---------------- */
    rc = lx1(LX_DUP, 999);
    check("dup(999) -> -EBADF", rc, -LX_EBADF);
    rc = lx3(LX_DUP3, 1, 1, 0);
    check("dup3(1, 1, 0) -> -EINVAL", rc, -LX_EINVAL);
    /* O_CLOEXEC 现在是真语义：dup3 接受它，并且记下的位能被 F_GETFD 读回 */
    rc = lx3(LX_DUP3, 1, 6, LX_O_CLOEXEC);
    check("dup3(1, 6, O_CLOEXEC) returns 6", rc, 6);
    rc = lx3(LX_FCNTL, 6, LX_F_GETFD, 0);
    check("F_GETFD(6) sees FD_CLOEXEC", rc, LX_FD_CLOEXEC);
    rc = lx1(LX_CLOSE, 6);
    check("close the cloexec copy", rc, 0);
    rc = lx3(LX_DUP3, 999, 1, 0);
    check("dup3(999, 1, 0) -> -EBADF", rc, -LX_EBADF);

    /* ---------------- 第 3 组：dup3(pw, 1) 重定向 stdout ------------- */
    rc = lx2(LX_PIPE2, (lx_long)(unsigned long)fds, 0);
    check("second pipe2 rc", rc, 0);
    rc = lx3(LX_DUP3, fds[1], 1, 0);
    check("dup3(writer, 1) returns 1", rc, 1);
    rc = lx3(LX_WRITE, 1, (lx_long)(unsigned long)"ZZZ", 3);
    check("write(1) lands in the pipe", rc, 3);
    rc = lx3(LX_READ, fds[0], (lx_long)(unsigned long)s_buf, 8);
    check("read the redirected write", rc, 3);
    check("redirected content matches", match(s_buf, "ZZZ", 3), 1);

    /* 撤掉重定向：fd 1 回到控制台，写端计数只剩原来那一个 */
    rc = lx1(LX_CLOSE, 1);
    check("close(1) drops the alias", rc, 0);
    rc = lx1(LX_CLOSE, fds[1]);
    check("close the original writer too", rc, 0);
    rc = lx3(LX_READ, fds[0], (lx_long)(unsigned long)s_buf, 8);
    check("read after both writers gone -> EOF", rc, 0);
    rc = lx1(LX_CLOSE, fds[0]);
    check("close the reader", rc, 0);

    /* ---------------- 第 4 组：dup3 覆盖一个在用的 fd ---------------- */
    rc = lx2(LX_PIPE2, (lx_long)(unsigned long)fds, 0);
    check("third pipe2 rc", rc, 0);
    rc = lx3(LX_DUP3, fds[0], fds[1], 0);
    check("dup3(reader, writer) overwrites", rc, (lx_long)fds[1]);
    rc = lx3(LX_WRITE, fds[1], (lx_long)(unsigned long)"q", 1);
    check("overwritten fd is no longer a writer", rc, -LX_EBADF);
    rc = lx3(LX_READ, fds[0], (lx_long)(unsigned long)s_buf, 8);
    check("overwrite dropped the only writer -> EOF", rc, 0);
    rc = lx1(LX_CLOSE, fds[1]);
    check("close the overwritten fd", rc, 0);
    rc = lx1(LX_CLOSE, fds[0]);
    check("close the reader", rc, 0);

    /* ---------------- 第 5 组：dup(0) 造一个控制台引用 ---------------- */
    d = lx1(LX_DUP, 0);
    check("dup(0) is a console reference", (d >= 3) ? 1 : 0, 1);
    for (i = 0; i < (lx_long)sizeof(s_buf); i++)
    {
        s_buf[i] = 0;
    }
    rc = lx3(LX_READ, d, (lx_long)(unsigned long)s_buf, 4);
    check("read the console reference -> EOF", rc, 0);
    rc = lx1(LX_CLOSE, d);
    check("close the console reference", rc, 0);

    /* ---------------- 第 6 组：fcntl(25) ----------------
     * 这一组的管道要显式 O_NONBLOCK：U-26 之后 flags=0 是**阻塞**管道
     * （Linux 默认），F_GETFL 读回来自然不会带 O_NONBLOCK。这里测的是
     * 「标志位被如实记账」，所以先把非阻塞位打开。 */
    rc = lx2(LX_PIPE2, (lx_long)(unsigned long)fds, LX_O_NONBLOCK);
    check("fcntl: pipe2 rc", rc, 0);
    rc = lx3(LX_FCNTL, fds[1], LX_F_GETFD, 0);
    check("F_GETFD on a fresh fd -> 0", rc, 0);
    rc = lx3(LX_FCNTL, fds[1], LX_F_SETFD, LX_FD_CLOEXEC);
    check("F_SETFD(FD_CLOEXEC) -> 0", rc, 0);
    rc = lx3(LX_FCNTL, fds[1], LX_F_GETFD, 0);
    check("F_GETFD reads FD_CLOEXEC back", rc, LX_FD_CLOEXEC);
    rc = lx3(LX_FCNTL, fds[0], LX_F_GETFL, 0);
    check("F_GETFL(reader) = O_RDONLY|O_NONBLOCK", rc,
          (LX_O_RDONLY | LX_O_NONBLOCK));
    rc = lx3(LX_FCNTL, fds[1], LX_F_GETFL, 0);
    check("F_GETFL(writer) = O_WRONLY|O_NONBLOCK", rc,
          (LX_O_WRONLY | LX_O_NONBLOCK));
    /* U-26：管道的 O_NONBLOCK 可以被清（Linux 认这两位，其余位静默忽略）。
     * 清完必须真的不再是非阻塞：只看返回 0 的话，「回了 0 但没改」也能过。 */
    rc = lx3(LX_FCNTL, fds[0], LX_F_SETFL, LX_O_RDONLY);
    check("F_SETFL clearing O_NONBLOCK on a pipe -> 0", rc, 0);
    rc = lx3(LX_FCNTL, fds[0], LX_F_GETFL, 0);
    check("F_GETFL after clearing shows O_RDONLY", rc, LX_O_RDONLY);
    rc = lx3(LX_FCNTL, fds[0], LX_F_SETFL, LX_O_NONBLOCK);
    check("F_SETFL setting O_NONBLOCK back -> 0", rc, 0);
    rc = lx3(LX_FCNTL, fds[0], LX_F_GETFL, 0);
    check("F_GETFL after setting shows O_NONBLOCK again", rc,
          (LX_O_RDONLY | LX_O_NONBLOCK));
    rc = lx3(LX_FCNTL, 2, LX_F_GETFL, 0);
    check("F_GETFL(console) = O_RDWR|O_NONBLOCK", rc, (LX_O_RDWR | LX_O_NONBLOCK));
    d = lx3(LX_FCNTL, fds[0], LX_F_DUPFD, 0);
    check("F_DUPFD(0) allocates a new fd",
          ((d >= 3) && (d != (lx_long)fds[0])) ? 1 : 0, 1);
    rc = lx3(LX_FCNTL, fds[0], LX_F_DUPFD_CLOEXEC, 9);
    check("F_DUPFD_CLOEXEC(9) -> 9", rc, 9);
    rc = lx3(LX_FCNTL, 9, LX_F_GETFD, 0);
    check("the F_DUPFD_CLOEXEC copy carries FD_CLOEXEC", rc, LX_FD_CLOEXEC);
    rc = lx3(LX_FCNTL, fds[1], 99, 0);
    check("unknown cmd 99 -> -EINVAL", rc, -LX_EINVAL);
    rc = lx3(LX_FCNTL, 999, LX_F_GETFD, 0);
    check("F_GETFD on a bad fd -> -EBADF", rc, -LX_EBADF);
    rc = lx1(LX_CLOSE, 9);
    check("close the cloexec dupfd", rc, 0);
    rc = lx1(LX_CLOSE, d);
    check("close the plain dupfd", rc, 0);
    rc = lx1(LX_CLOSE, fds[1]);
    check("close the writer", rc, 0);
    rc = lx1(LX_CLOSE, fds[0]);
    check("close the reader", rc, 0);

    /* ------------------ 第 7 组：socketpair 端点语义（T23） ------------------ */
    {
        int sp[2];

        /* SEQPACKET：两条报文不粘连，整条边界保留 */
        rc = lx4(LX_SOCKETPAIR, LX_AF_UNIX, LX_SOCK_SEQPACKET | LX_SOCK_NONBLOCK, 0,
                 (lx_long)(unsigned long)sp);
        spair_check("socketpair(SEQPACKET) rc", rc, 0);
        s_ss[0] = 'A'; s_ss[1] = 'B'; s_ss[2] = 'C'; s_ss[3] = 'D';
        rc = lx3(LX_WRITE, sp[0], (lx_long)(unsigned long)s_ss, 4);
        spair_check("seqpkt write msg1 4", rc, 4);
        s_ss[0] = 'E'; s_ss[1] = 'F';
        rc = lx3(LX_WRITE, sp[0], (lx_long)(unsigned long)s_ss, 2);
        spair_check("seqpkt write msg2 2", rc, 2);
        rc = lx3(LX_READ, sp[1], (lx_long)(unsigned long)s_ss, 8);
        spair_check("seqpkt read msg1 4", rc, 4);
        spair_check("seqpkt msg1 byte0 A", (s_ss[0] == 'A') ? 1 : 0, 1);
        rc = lx3(LX_READ, sp[1], (lx_long)(unsigned long)s_ss, 8);
        spair_check("seqpkt read msg2 2", rc, 2);
        spair_check("seqpkt msg2 byte0 E", (s_ss[0] == 'E') ? 1 : 0, 1);
        rc = lx3(LX_READ, sp[1], (lx_long)(unsigned long)s_ss, 8);
        spair_check("seqpkt empty read -EAGAIN", rc, -LX_EAGAIN);
        (void)lx1(LX_CLOSE, sp[0]);
        (void)lx1(LX_CLOSE, sp[1]);

        /* DGRAM：截断回 want、MSG_TRUNC 回整条、MSG_PEEK 不消费 */
        rc = lx4(LX_SOCKETPAIR, LX_AF_UNIX, LX_SOCK_DGRAM | LX_SOCK_NONBLOCK, 0,
                 (lx_long)(unsigned long)sp);
        spair_check("socketpair(DGRAM) rc", rc, 0);
        for (i = 0; i < 10; i++) { s_ss[i] = (char)i; }
        rc = lx3(LX_WRITE, sp[0], (lx_long)(unsigned long)s_ss, 10);
        spair_check("dgram write 10", rc, 10);
        rc = lx3(LX_READ, sp[1], (lx_long)(unsigned long)s_ss, 4);
        spair_check("dgram read want4 -> 4", rc, 4);
        rc = lx3(LX_READ, sp[1], (lx_long)(unsigned long)s_ss, 4);
        spair_check("dgram truncated msg gone -EAGAIN", rc, -LX_EAGAIN);
        rc = lx3(LX_WRITE, sp[0], (lx_long)(unsigned long)s_ss, 10);
        spair_check("dgram re-write 10", rc, 10);
        rc = lx6(LX_RECVFROM, sp[1], (lx_long)(unsigned long)s_ss, 4, LX_MSG_TRUNC, 0, 0);
        spair_check("recvfrom MSG_TRUNC -> 10", rc, 10);
        rc = lx3(LX_WRITE, sp[0], (lx_long)(unsigned long)s_ss, 10);
        spair_check("dgram write for peek 10", rc, 10);
        rc = lx6(LX_RECVFROM, sp[1], (lx_long)(unsigned long)s_ss, 16, LX_MSG_PEEK, 0, 0);
        spair_check("recvfrom MSG_PEEK -> 10", rc, 10);
        rc = lx6(LX_RECVFROM, sp[1], (lx_long)(unsigned long)s_ss, 16, 0, 0, 0);
        spair_check("recvfrom after peek -> 10", rc, 10);
        rc = lx6(LX_RECVFROM, sp[1], (lx_long)(unsigned long)s_ss, 16, 0, 0, 0);
        spair_check("recvfrom drained -EAGAIN", rc, -LX_EAGAIN);
        (void)lx1(LX_CLOSE, sp[0]);
        (void)lx1(LX_CLOSE, sp[1]);

        /* STREAM：地址 / sendto / recvfrom / shutdown */
        rc = lx4(LX_SOCKETPAIR, LX_AF_UNIX, LX_SOCK_STREAM, 0,
                 (lx_long)(unsigned long)sp);
        spair_check("socketpair(STREAM) rc", rc, 0);
        s_sv[0] = 0;
        rc = lx3(LX_GETSOCKNAME, sp[0], (lx_long)(unsigned long)s_ss,
                 (lx_long)(unsigned long)&s_sv[0]);
        spair_check("getsockname rc", rc, 0);
        spair_check("getsockname sa_family AF_UNIX", (lx_long)((unsigned char)s_ss[0]), 1);
        spair_check("getsockname addrlen 2", s_sv[0], 2);
        rc = lx3(LX_GETPEERNAME, sp[0], (lx_long)(unsigned long)s_ss,
                 (lx_long)(unsigned long)&s_sv[0]);
        spair_check("getpeername rc", rc, 0);
        s_ss[0] = 'a'; s_ss[1] = 'b'; s_ss[2] = 'c';
        rc = lx6(LX_SENDTO, sp[0], (lx_long)(unsigned long)s_ss, 3, 0, 0, 0);
        spair_check("sendto 3", rc, 3);
        rc = lx6(LX_RECVFROM, sp[1], (lx_long)(unsigned long)s_ss, 16, 0, 0, 0);
        spair_check("recvfrom 3", rc, 3);
        rc = lx6(LX_RECVFROM, sp[1], (lx_long)(unsigned long)s_ss, 16, LX_MSG_DONTWAIT, 0, 0);
        spair_check("empty recvfrom MSG_DONTWAIT -EAGAIN", rc, -LX_EAGAIN);
        rc = lx2(LX_SHUTDOWN, sp[0], LX_SHUT_WR);
        spair_check("shutdown A SHUT_WR rc", rc, 0);
        rc = lx3(LX_READ, sp[1], (lx_long)(unsigned long)s_ss, 8);
        spair_check("SHUT_WR peer read EOF 0", rc, 0);
        rc = lx6(LX_SENDTO, sp[0], (lx_long)(unsigned long)s_ss, 3, LX_MSG_NOSIGNAL, 0, 0);
        spair_check("SHUT_WR sendto(MSG_NOSIGNAL) -EPIPE", rc, -LX_EPIPE);
        rc = lx2(LX_SHUTDOWN, sp[0], 3);
        spair_check("shutdown how=3 -EINVAL", rc, -LX_EINVAL);
        (void)lx1(LX_CLOSE, sp[0]);
        (void)lx1(LX_CLOSE, sp[1]);

        /* getsockopt / setsockopt */
        rc = lx4(LX_SOCKETPAIR, LX_AF_UNIX, LX_SOCK_STREAM, 0,
                 (lx_long)(unsigned long)sp);
        spair_check("socketpair(STREAM) rc(opt)", rc, 0);
        s_sv[0] = 0; s_sv[1] = 0;
        rc = lx5(LX_GETSOCKOPT, sp[0], LX_SOL_SOCKET, LX_SO_TYPE,
                 (lx_long)(unsigned long)&s_sv[0], (lx_long)(unsigned long)&s_sv[1]);
        spair_check("getsockopt SO_TYPE rc", rc, 0);
        spair_check("SO_TYPE STREAM=1", s_sv[0], 1);
        spair_check("SO_TYPE out len=4", s_sv[1], 4);
        rc = lx5(LX_GETSOCKOPT, sp[0], LX_SOL_SOCKET, 99,
                 (lx_long)(unsigned long)&s_sv[0], 0);
        spair_check("getsockopt unknown -ENOPROTOOPT", rc, -LX_ENOPROTOOPT);
        rc = lx5(LX_SETSOCKOPT, sp[0], LX_SOL_SOCKET, LX_SO_TYPE,
                 (lx_long)(unsigned long)&s_sv[0], 0);
        spair_check("setsockopt -ENOPROTOOPT", rc, -LX_ENOPROTOOPT);
        (void)lx1(LX_CLOSE, sp[0]);
        (void)lx1(LX_CLOSE, sp[1]);

        /* 非 socketpair fd：管道上 getsockname 回 -ENOTSOCK */
        rc = lx2(LX_PIPE2, (lx_long)(unsigned long)sp, 0);
        spair_check("pipe2 for ENOTSOCK rc", rc, 0);
        rc = lx3(LX_GETSOCKNAME, sp[0], (lx_long)(unsigned long)s_ss,
                 (lx_long)(unsigned long)&s_sv[0]);
        spair_check("getsockname pipe -ENOTSOCK", rc, -LX_ENOTSOCK);
        (void)lx1(LX_CLOSE, sp[0]);
        (void)lx1(LX_CLOSE, sp[1]);
    }

    /* ------------------- 第 8 组：seccomp(277) 过滤器（T24） -------------------
     * 装一只「getpid → errno 123」的 BPF 滤镜，用**真 syscall** 验证：
     *   1) GET_ACTION_AVAIL / GET_NOTIF_SIZES 两个查询面；
     *   2) 滤镜真的改了 getpid 的返回值，别的号（getuid）不受影响；
     *   3) 叠第二只滤镜（getppid → errno 124）后，先装的那只仍然生效；
     *   4) 失败面：len=0 / fprog=NULL / STRICT 带 flags / 未知 op。
     * 边界：本层只拦 Linux ABI 入口，Ark 号不经过这里、不叫沙箱（docs §3.2）。 */
    {
        unsigned int avail;
        unsigned short sz[3];

        avail = LX_SEC_ERRNO;
        rc = lx4(LX_SECCOMP, LX_SEC_ACTION_AVAIL, 0,
                 (lx_long)(unsigned long)&avail, 0);
        sec_check("GET_ACTION_AVAIL(ERRNO)", rc, 0);
        avail = 0x00070000u;
        rc = lx4(LX_SECCOMP, LX_SEC_ACTION_AVAIL, 0,
                 (lx_long)(unsigned long)&avail, 0);
        sec_check("GET_ACTION_AVAIL(unknown) -EOPNOTSUPP", rc, -LX_EOPNOTSUPP);

        sz[0] = 0; sz[1] = 0; sz[2] = 0;
        rc = lx4(LX_SECCOMP, LX_SEC_NOTIF_SIZES, 0,
                 (lx_long)(unsigned long)sz, 0);
        sec_check("GET_NOTIF_SIZES rc", rc, 0);
        sec_check("notif size 80", (lx_long)sz[0], 80);
        sec_check("resp size 24", (lx_long)sz[1], 24);
        sec_check("data size 64", (lx_long)sz[2], 64);

        /* 滤镜 1：A = syscall nr；nr == getpid → errno 123，否则放行 */
        sec_insn(s_sec_prog, 0, LX_BPF_LD | LX_BPF_W | LX_BPF_ABS, 0, 0, 0);
        sec_insn(s_sec_prog, 1, LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_K, 0, 1,
                 LX_GETPID);
        sec_insn(s_sec_prog, 2, LX_BPF_RET | LX_BPF_K, 0, 0, LX_SEC_ERRNO | 123u);
        sec_insn(s_sec_prog, 3, LX_BPF_RET | LX_BPF_K, 0, 0, LX_SEC_ALLOW);
        sec_fprog(s_sec_fprog, 4, s_sec_prog);
        rc = lx4(LX_SECCOMP, LX_SEC_FILTER, 0,
                 (lx_long)(unsigned long)s_sec_fprog, 0);
        sec_check("FILTER(getpid->errno123) rc", rc, 0);
        rc = lx1(LX_GETPID, 0);
        sec_check("getpid filtered -> -123", rc, -123);
        rc = lx1(LX_GETUID, 0);
        sec_check("getuid passes -> 0", rc, 0);

        /* 滤镜 2：getppid → errno 124；先装的那只仍然生效 */
        sec_insn(s_sec_prog2, 0, LX_BPF_LD | LX_BPF_W | LX_BPF_ABS, 0, 0, 0);
        sec_insn(s_sec_prog2, 1, LX_BPF_JMP | LX_BPF_JEQ | LX_BPF_K, 0, 1,
                 LX_GETPPID);
        sec_insn(s_sec_prog2, 2, LX_BPF_RET | LX_BPF_K, 0, 0, LX_SEC_ERRNO | 124u);
        sec_insn(s_sec_prog2, 3, LX_BPF_RET | LX_BPF_K, 0, 0, LX_SEC_ALLOW);
        sec_fprog(s_sec_fprog, 4, s_sec_prog2);
        rc = lx4(LX_SECCOMP, LX_SEC_FILTER, 0,
                 (lx_long)(unsigned long)s_sec_fprog, 0);
        sec_check("FILTER(getppid->errno124) rc", rc, 0);
        rc = lx1(LX_GETPPID, 0);
        sec_check("getppid filtered -> -124", rc, -124);
        rc = lx1(LX_GETPID, 0);
        sec_check("getpid still -123 after 2nd filter", rc, -123);

        /* 失败面 */
        sec_fprog(s_sec_fprog, 0, s_sec_prog);
        rc = lx4(LX_SECCOMP, LX_SEC_FILTER, 0,
                 (lx_long)(unsigned long)s_sec_fprog, 0);
        sec_check("FILTER len=0 -EINVAL", rc, -LX_EINVAL);
        rc = lx4(LX_SECCOMP, LX_SEC_FILTER, 0, 0, 0);
        sec_check("FILTER fprog=NULL -EFAULT", rc, -LX_EFAULT);
        rc = lx4(LX_SECCOMP, LX_SEC_STRICT, 1, 0, 0);
        sec_check("STRICT with flags -EINVAL", rc, -LX_EINVAL);
        rc = lx4(LX_SECCOMP, 9, 0, 0, 0);
        sec_check("unknown op -EINVAL", rc, -LX_EINVAL);
    }


    /* ------------------- 第 9 组：bpf(280)（T25） -------------------
     * 真数据通路：map 里写进去的值从 map 里读回来；装载一只 cBPF
     * socket-filter 程序后用 BPF_PROG_TEST_RUN 真把它跑在报文上，返回值
     * 随报文变化（不是常量）。
     * 边界：OBJ_PIN / PROG_ATTACH 这类要 bpffs / 挂点的 cmd 如实
     * -EOPNOTSUPP —— 本层没有 bpffs、没有 socket 挂点，不返回「成功但
     * 程序从没被任何事件执行过」的假读数（docs §3.2）。 */
    {
        lx_long mfd;
        lx_long pfd;
        lx_long rc;

        /* ARRAY：key 4B / val 8B / 4 项 */
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, LX_BPF_MAP_TYPE_ARRAY);
        bpf_w32(s_bpf_attr, 4, 4);
        bpf_w32(s_bpf_attr, 8, 8);
        bpf_w32(s_bpf_attr, 12, 4);
        s_bpf_attr[28] = 'a';
        rc = lx3(LX_BPF, LX_BPF_MAP_CREATE,
                 (lx_long)(unsigned long)s_bpf_attr, 48);
        bpf_check("MAP_CREATE(ARRAY) rc>=0", (rc >= 0) ? 1 : 0, 1);
        mfd = rc;

        /* 没写过的下标：ARRAY 里每个下标都存在，读回全 0 */
        bpf_w32(s_bpf_key, 0, 2);
        bpf_z(s_bpf_val, 8);
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, (unsigned int)mfd);
        bpf_w64(s_bpf_attr, 8, (unsigned long)s_bpf_key);
        bpf_w64(s_bpf_attr, 16, (unsigned long)s_bpf_val);
        rc = lx3(LX_BPF, LX_BPF_MAP_LOOKUP,
                 (lx_long)(unsigned long)s_bpf_attr, 24);
        bpf_check("MAP_LOOKUP(未写下标) rc", rc, 0);
        bpf_check("未写下标读回 0", (lx_long)bpf_r32(s_bpf_val, 0), 0);

        /* 写键 1 = 0x12345678，再读回来 */
        bpf_w32(s_bpf_key, 0, 1);
        bpf_z(s_bpf_val, 8);
        bpf_w32(s_bpf_val, 0, 0x12345678u);
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, (unsigned int)mfd);
        bpf_w64(s_bpf_attr, 8, (unsigned long)s_bpf_key);
        bpf_w64(s_bpf_attr, 16, (unsigned long)s_bpf_val);
        rc = lx3(LX_BPF, LX_BPF_MAP_UPDATE,
                 (lx_long)(unsigned long)s_bpf_attr, 32);
        bpf_check("MAP_UPDATE(键 1) rc", rc, 0);
        bpf_z(s_bpf_val, 8);
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, (unsigned int)mfd);
        bpf_w64(s_bpf_attr, 8, (unsigned long)s_bpf_key);
        bpf_w64(s_bpf_attr, 16, (unsigned long)s_bpf_val);
        rc = lx3(LX_BPF, LX_BPF_MAP_LOOKUP,
                 (lx_long)(unsigned long)s_bpf_attr, 24);
        bpf_check("MAP_LOOKUP(键 1) rc", rc, 0);
        bpf_check("读回值 0x12345678",
                  (lx_long)bpf_r32(s_bpf_val, 0), 0x12345678);

        /* 越界下标：内核口径是 ENOENT */
        bpf_w32(s_bpf_key, 0, 9);
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, (unsigned int)mfd);
        bpf_w64(s_bpf_attr, 8, (unsigned long)s_bpf_key);
        bpf_w64(s_bpf_attr, 16, (unsigned long)s_bpf_val);
        rc = lx3(LX_BPF, LX_BPF_MAP_LOOKUP,
                 (lx_long)(unsigned long)s_bpf_attr, 24);
        bpf_check("越界 LOOKUP -ENOENT", rc, -LX_ENOENT);

        /* 装载 A = 报文首 4 字节（大端）；RET A */
        bpf_z(s_bpf_prog, 16 * 8);
        sec_insn(s_bpf_prog, 0, LX_BPF_LD | LX_BPF_W | LX_BPF_ABS, 0, 0, 0);
        sec_insn(s_bpf_prog, 1, LX_BPF_RET | (0x10 /* A */), 0, 0, 0);
        bpf_z(s_bpf_lic, 16);
        s_bpf_lic[0] = 'G';
        s_bpf_lic[1] = 'P';
        s_bpf_lic[2] = 'L';
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, LX_BPF_PROG_TYPE_SOCKFLT);
        bpf_w32(s_bpf_attr, 4, 2);
        bpf_w64(s_bpf_attr, 8, (unsigned long)s_bpf_prog);
        bpf_w64(s_bpf_attr, 16, (unsigned long)s_bpf_lic);
        s_bpf_attr[48] = 'p';
        rc = lx3(LX_BPF, LX_BPF_PROG_LOAD,
                 (lx_long)(unsigned long)s_bpf_attr, 72);
        bpf_check("PROG_LOAD rc>=0", (rc >= 0) ? 1 : 0, 1);
        pfd = rc;

        /* 报文 00 00 01 02 → 大端 0x102；返回值必须等于它 */
        bpf_z(s_bpf_pkt, 16);
        s_bpf_pkt[2] = 1;
        s_bpf_pkt[3] = 2;
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, (unsigned int)pfd);
        bpf_w32(s_bpf_attr, 8, 4);
        bpf_w64(s_bpf_attr, 16, (unsigned long)s_bpf_pkt);
        bpf_w32(s_bpf_attr, 32, 1);
        rc = lx3(LX_BPF, LX_BPF_PROG_TEST_RUN,
                 (lx_long)(unsigned long)s_bpf_attr, 68);
        bpf_check("TEST_RUN rc", rc, 0);
        bpf_check("TEST_RUN retval 0x102",
                  (lx_long)bpf_r32(s_bpf_attr, 4), 0x102);
        bpf_check("TEST_RUN data_size_in 回填 4",
                  (lx_long)bpf_r32(s_bpf_attr, 8), 4);

        /* 短包（2 字节）越界取 4 字节 → 内核口径给 0（程序据此丢弃） */
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, (unsigned int)pfd);
        bpf_w32(s_bpf_attr, 8, 2);
        bpf_w64(s_bpf_attr, 16, (unsigned long)s_bpf_pkt);
        bpf_w32(s_bpf_attr, 32, 1);
        rc = lx3(LX_BPF, LX_BPF_PROG_TEST_RUN,
                 (lx_long)(unsigned long)s_bpf_attr, 68);
        bpf_check("短包 TEST_RUN rc", rc, 0);
        bpf_check("短包越界取数给 0",
                  (lx_long)bpf_r32(s_bpf_attr, 4), 0);

        /* OBJ_GET_INFO_BY_FD：map 的 type / key_size 如实回填 */
        bpf_z(s_bpf_info, 96);
        bpf_z(s_bpf_attr, 160);
        bpf_w32(s_bpf_attr, 0, (unsigned int)mfd);
        bpf_w32(s_bpf_attr, 4, 80);
        bpf_w64(s_bpf_attr, 8, (unsigned long)s_bpf_info);
        rc = lx3(LX_BPF, LX_BPF_OBJ_INFO,
                 (lx_long)(unsigned long)s_bpf_attr, 16);
        bpf_check("OBJ_INFO rc", rc, 0);
        bpf_check("info.type = ARRAY",
                  (lx_long)bpf_r32(s_bpf_info, 0), LX_BPF_MAP_TYPE_ARRAY);
        bpf_check("info.key_size = 4",
                  (lx_long)bpf_r32(s_bpf_info, 8), 4);

        /* 没有 bpffs：OBJ_PIN 如实 -EOPNOTSUPP */
        bpf_z(s_bpf_attr, 160);
        rc = lx3(LX_BPF, LX_BPF_OBJ_PIN,
                 (lx_long)(unsigned long)s_bpf_attr, 16);
        bpf_check("OBJ_PIN -EOPNOTSUPP", rc, -LX_EOPNOTSUPP);

        /* 未知 cmd：-EINVAL */
        rc = lx3(LX_BPF, 99, (lx_long)(unsigned long)s_bpf_attr, 16);
        bpf_check("未知 cmd -EINVAL", rc, -LX_EINVAL);

        /* attr 尾巴（第 129 字节）非 0：-E2BIG */
        bpf_z(s_bpf_attr, 160);
        s_bpf_attr[128] = 1;
        rc = lx3(LX_BPF, LX_BPF_MAP_NEXT_KEY,
                 (lx_long)(unsigned long)s_bpf_attr, 129);
        bpf_check("attr 尾巴非 0 -E2BIG", rc, -LX_E2BIG);

        /* map fd 不是字节流：read 回 -EINVAL */
        rc = lx3(LX_READ, mfd, (lx_long)(unsigned long)s_bpf_val, 4);
        bpf_check("read(map fd) -EINVAL", rc, -LX_EINVAL);
    }

    /* ------------- 第 10 组：memfd_secret(447) T26 ------------- */
    {
        lx_long      sfd;
        lx_long      sdup;
        unsigned long saddr;

        /* flags 白名单只有 O_CLOEXEC / O_RDWR，O_CREAT(0x40) 之类给 -EINVAL */
        rc = lx1(LX_MEMFD_SECRET, 0x40);
        sm_check("bad flags -EINVAL", rc, -LX_EINVAL);

        sfd = lx1(LX_MEMFD_SECRET, LX_O_CLOEXEC);
        sm_check("create rc>=0", (sfd >= 0) ? 1 : 0, 1);

        /* 内核 secretmem fops 没有 read/write，也不支持 llseek */
        rc = lx3(LX_READ, sfd, (lx_long)(unsigned long)s_buf, 4);
        sm_check("read -EINVAL", rc, -LX_EINVAL);
        rc = lx3(LX_WRITE, sfd, (lx_long)(unsigned long)"abcd", 4);
        sm_check("write -EINVAL", rc, -LX_EINVAL);
        rc = lx3(LX_LSEEK, sfd, 0, 0);
        sm_check("lseek -ESPIPE", rc, -LX_ESPIPE);

        /* 只接 MAP_SHARED；未 ftruncate 的对象长度为 0，映射必 -EINVAL */
        rc = lx6(LX_MMAP, 0, 4096, LX_PROT_READ | LX_PROT_WRITE,
                 LX_MAP_PRIVATE, sfd, 0);
        sm_check("MAP_PRIVATE -EINVAL", rc, -LX_EINVAL);
        rc = lx6(LX_MMAP, 0, 4096, LX_PROT_READ | LX_PROT_WRITE,
                 LX_MAP_SHARED, sfd, 0);
        sm_check("未 ftruncate 映射 -EINVAL", rc, -LX_EINVAL);

        rc = lx2(LX_FTRUNCATE, sfd, 4096);
        sm_check("ftruncate 4096 = 0", rc, 0);
        rc = lx2(LX_FTRUNCATE, sfd, 8192);
        sm_check("ftruncate 8192 -EINVAL", rc, -LX_EINVAL);

        rc = lx6(LX_MMAP, 0, 4096, LX_PROT_READ | LX_PROT_WRITE,
                 LX_MAP_SHARED, sfd, 0);
        sm_check("MAP_SHARED rc>=0", (rc >= 0) ? 1 : 0, 1);
        saddr = (unsigned long)rc;
        sm_check("首字节零", (lx_long)(unsigned char)*(volatile char *)saddr, 0);

        *(volatile char *)saddr = (char)0x5A;
        sm_check("写后读回 0x5A", (lx_long)(unsigned char)*(volatile char *)saddr, 0x5A);

        /* 长度不是 4 KB 整数倍：内核按页对齐硬判则回 -EINVAL */
        rc = lx6(LX_MMAP, 0, 2048, LX_PROT_READ, LX_MAP_SHARED, sfd, 0);
        sm_check("未对齐长度 -EINVAL", rc, -LX_EINVAL);

        /* 一对象一映射，二次映射如实 -ENOMEM（长度要页对齐，否则先撞 -EINVAL） */
        rc = lx6(LX_MMAP, 0, 4096, LX_PROT_READ, LX_MAP_SHARED, sfd, 0);
        sm_check("二次映射 -ENOMEM", rc, -LX_ENOMEM);

        /* 已映射时缩短允许，[new, old) 必须清零 */
        rc = lx2(LX_FTRUNCATE, sfd, 2048);
        sm_check("已映射缩短 = 0", rc, 0);
        sm_check("头部保留 0x5A", (lx_long)(unsigned char)*(volatile char *)saddr, 0x5A);
        sm_check("尾部清零", (lx_long)(unsigned char)*(volatile char *)(saddr + 2048ul), 0);

        /* 已映射再加长：不能悄悄扩大既有映射 */
        rc = lx2(LX_FTRUNCATE, sfd, 4096);
        sm_check("已映射加长 -EINVAL", rc, -LX_EINVAL);

        /* dup 出来的副本持有同一对象，原 fd 关掉后仍可用 */
        sdup = lx1(LX_DUP, sfd);
        rc = lx1(LX_CLOSE, sfd);
        sm_check("dup 跨 close 存活", ((sdup >= 0) && (rc == 0) &&
                 (lx2(LX_FTRUNCATE, sdup, 1024) == 0)) ? 1 : 0, 1);
        (void)lx1(LX_CLOSE, sdup);
    }

    if (s_fail == 0)
    {
        out("[dup] PASS: dup new fd, data through the copy, alias survives close, "
            "dup3 redirects stdout, dup3 overwrites, console reference, "
            "O_CLOEXEC accepted with FD_CLOEXEC readback, fcntl FD/flags/dupfd, "
            "EBADF/EINVAL on the failure surfaces\n");
        (void)lx1(LX_EXIT, 58);
    }
    else
    {
        out("[dup] FAIL: ");
        out_num((lx_long)s_fail);
        out(" checks failed\n");
        (void)lx1(LX_EXIT, 1);
    }
    for (;;)
    {
    }
}
