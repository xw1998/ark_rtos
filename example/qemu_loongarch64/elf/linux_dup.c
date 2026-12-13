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

    if (s_fail == 0)
    {
        out("[dup] PASS: dup new fd, data through the copy, alias survives close, "
            "dup3 redirects stdout, dup3 overwrites, console reference, "
            "O_CLOEXEC accepted with FD_CLOEXEC readback, fcntl FD/flags/dupfd, "
            "EBADF/EINVAL on the failure surfaces\n");
        (void)lx1(LX_EXIT, 56);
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
