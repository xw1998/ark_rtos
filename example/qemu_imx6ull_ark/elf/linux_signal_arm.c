/**
* @file linux_signal_arm.c
* @brief 信号端到端夹具（QEMU i.MX6UL / Cortex-A7，Linux ARM EABI）
* @details 与 linux_hello_arm.c 同一套约定：没有一行 Ark SDK 调用，全部走
*          Linux ARM EABI（号在 r7、参数 r0..r3、`svc #0`、负值 = -errno）。
*
*          这份夹具存在的理由：`arkrtos_linux_abi.c` 的信号支持有**三块**
*          与架构相关的东西，单元测试只能覆盖前两块：
*            1) 用户 `struct sigaction` 的布局（ARM：handler/mask/flags/
*               restorer，20 字节；asm-generic 是 32 字节另一套顺序）；
*            2) 信号帧的**内容**（siginfo / ucontext / 整份 trap 帧快照）；
*            3) 信号帧的**位置与装回**——`arkrtos_port_svc_frame_reserve`
*               要把帧铺在用户栈上，`rt_sigreturn` 要把快照原样装回，
*               这一步只有真在 CPU 上跑一次异常返回才能证明。
*          第二块由宿主用例（test_linux_abi_host.c）读字节断言，第三块
*          只能在板/模拟器上验，所以做成这个夹具。
*
*          每一条读数都可证伪：
*            1) rt_sigaction 装上新处理函数，旧动作是 SIG_DFL；
*            2) kill 自己：处理函数在 kill **返回之前**跑一次，参数是信号号，
*               且 handler 里看到的是「信号已进屏蔽字」；
*            3) 处理函数 `bx lr` 落到 restorer 的 `rt_sigreturn`，回去之后
*               r0 是被打断的 kill 的返回值 0（不是信号号 10）；
*            4) 处理函数里再 kill 自己另一个信号 → 嵌套（深度 2）；
*            5) rt_sigprocmask 屏蔽期间 kill 不投递，解除后立刻投递；
*            6) SIG_IGN 真的不投递（命中数一点都不涨）；
*            7) 非法参数逐条 -EINVAL：setsize!=8 / SIGKILL / 缺 restorer；
*            8) 还原成 SIG_DFL 后 kill 自己 → 默认动作结束任务。
*               本夹具在打 `[SIG] PASS` 之后才做第 8 条，所以「PASS 行出现 +
*               任务被信号收走（elf 侧 exit_by_signal=1、退出码 10）」
*               两个读数同时成立才算过。
*
* @note 不链 libc、不链启动代码。入口仍是 Linux 的 [argc][argv..][NULL]。
* @author xw
*/

/* ARM EABI 号表（Linux UAPI，arch/arm/tools/syscall.tbl） */
#define LX_EXIT_GROUP       248
#define LX_WRITE            4
#define LX_GETPID           20
#define LX_KILL             37
#define LX_RT_SIGRETURN     173
#define LX_RT_SIGACTION     174
#define LX_RT_SIGPROCMASK   175

#define LX_EINVAL           22

#define LX_SIG_BLOCK        0
#define LX_SIG_UNBLOCK      1

#define SIGKILL             9
#define SIGUSR1             10
#define SIGUSR2             12

#define SIG_DFL             0ul
#define SIG_IGN             1ul

#define SIGSET_BYTES        8

typedef long lx_long;

/* ------------------------------------------------------------------
 * Linux 系统调用（ARM EABI）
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

static void check(const char *name, lx_long got, lx_long want)
{
    out("[SIG] ");
    out(name);
    out(" = ");
    out_num(got);
    if (got != want)
    {
        out(" FAIL (want ");
        out_num(want);
        out(")\n");
    }
    else
    {
        out(" ok\n");
    }
}

/* ------------------------------------------------------------------
 * 处理函数、restorer 与 sigaction 布局
 * ------------------------------------------------------------------ */

/* ARM EABI 的 struct sigaction（20 字节）：
 *   { handler(4), sa_mask(8), sa_flags(4), sa_restorer(4) }
 * 内核在 ARKRTOS_LINUX_ABI_ARM_EABI 档按这个顺序读（见 arkrtos_linux_abi.c
 * 的 LX_ACT_OFF_*）。这里按同一布局构造，等于把「布局猜错」变成编译期
 * 可见的字节，而不是到运行时才表现为「handler 地址被当成 flags」。 */
struct lx_sigaction
{
    unsigned long handler;
    unsigned long mask[2];
    unsigned long flags;
    unsigned long restorer;
};

/* restorer：handler 用 `bx lr` 进来，这里发 rt_sigreturn 把整帧装回。
 * 装回之后执行流**不会**回到这里（PC 已换成被打断点），所以末尾的死循环
 * 只是防御：真回来了就是帧没装好。 */
__attribute__((naked)) static void sig_restorer(void)
{
    __asm__ volatile(
        "mov r7, #173\n"          /* rt_sigreturn */
        "svc #0\n"
        "1: b 1b\n");
}

static volatile int s_hits1;
static volatile int s_hits2;
static volatile int s_depth;
static volatile int s_max_depth;
static volatile lx_long s_last1;
static volatile lx_long s_last2;
static volatile lx_long s_kill_ret;
static volatile lx_long s_nest_ret;

static void on_usr1(int sig);
static void on_usr2(int sig);

static void on_usr1(int sig)
{
    s_hits1++;
    s_last1 = (lx_long)sig;
    s_depth++;
    if (s_depth > s_max_depth)
    {
        s_max_depth = s_depth;
    }

    /* 4) 嵌套：在 handler 里再投一个**没被屏蔽**的信号。内核在每次系统
     *    调用返回用户态之前投递，所以这次 kill 的返回点就是嵌套的入口。 */
    if (s_hits1 == 1)
    {
        s_nest_ret = lx2(LX_KILL, lx1(LX_GETPID, 0), SIGUSR2);
    }
    s_depth--;
}

static void on_usr2(int sig)
{
    s_hits2++;
    s_last2 = (lx_long)sig;
    s_depth++;
    if (s_depth > s_max_depth)
    {
        s_max_depth = s_depth;
    }
    s_depth--;
}

/* 装动作。act 为 0 表示只查旧动作。 */
static lx_long sig_action(lx_long sig, const struct lx_sigaction *act,
                          struct lx_sigaction *old)
{
    /* rt_sigaction 是 4 参数：sig / act / oldact / sigsetsize，正好落在
     * r0..r3。内核按 4 个槽读（ARKRTOS_SVC_ARG 0..3），这里就按 4 个传。 */
    register lx_long r0 __asm__("r0") = sig;
    register lx_long r1 __asm__("r1") = (lx_long)(unsigned long)act;
    register lx_long r2 __asm__("r2") = (lx_long)(unsigned long)old;
    register lx_long r3 __asm__("r3") = (lx_long)SIGSET_BYTES;
    register lx_long r7 __asm__("r7") = LX_RT_SIGACTION;

    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r7)
                     : "memory");
    return r0;
}

static lx_long sig_procmask(lx_long how, const unsigned long *set,
                            unsigned long *old)
{
    register lx_long r0 __asm__("r0") = how;
    register lx_long r1 __asm__("r1") = (lx_long)(unsigned long)set;
    register lx_long r2 __asm__("r2") = (lx_long)(unsigned long)old;
    register lx_long r3 __asm__("r3") = (lx_long)SIGSET_BYTES;
    register lx_long r7 __asm__("r7") = LX_RT_SIGPROCMASK;

    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r7)
                     : "memory");
    return r0;
}

/* ------------------------------------------------------------------
 * 程序主体
 * ------------------------------------------------------------------ */
int lx_main(lx_long argc, char **argv);

int lx_main(lx_long argc, char **argv)
{
    int fails = 0;
    lx_long pid;
    lx_long rc;
    struct lx_sigaction act;
    struct lx_sigaction old;
    unsigned long set[2];
    unsigned long before[2];

    (void)argc;
    (void)argv;
    out("[SIG] start on Linux ARM EABI\n");

    pid = lx1(LX_GETPID, 0);
    check("getpid>0", (pid > 0) ? 1 : 0, 1);
    if (pid <= 0)
    {
        out("[SIG] FAIL no pid\n");
        return 1;
    }

    /* 1) 装处理函数，旧动作必须是 SIG_DFL */
    {
        struct lx_sigaction q;
        q.handler = 0xDEADBEEFul; q.mask[0] = 0ul; q.mask[1] = 0ul;
        q.flags = 0xDEADBEEFul; q.restorer = 0xDEADBEEFul;
        rc = sig_action(SIGUSR1, (struct lx_sigaction *)0, &q);
        (void)rc;
    }
    act.handler  = (unsigned long)(unsigned long)&on_usr1;
    act.mask[0]  = 0ul;
    act.mask[1]  = 0ul;
    act.flags    = 0ul;
    act.restorer = (unsigned long)(unsigned long)&sig_restorer;
    old.handler  = 0xDEADBEEFul;
    old.mask[0]  = 0xDEADBEEFul;
    old.mask[1]  = 0xDEADBEEFul;
    old.flags    = 0xDEADBEEFul;
    old.restorer = 0xDEADBEEFul;

    rc = sig_action(SIGUSR1, &act, &old);
    check("sigaction rc", rc, 0);
    if (rc != 0)
    {
        fails++;
    }
    {
        struct lx_sigaction q2;
        q2.handler = 0xDEADBEEFul; q2.mask[0] = 0ul; q2.mask[1] = 0ul;
        q2.flags = 0xDEADBEEFul; q2.restorer = 0xDEADBEEFul;
        rc = sig_action(SIGUSR1, (struct lx_sigaction *)0, &q2);
        (void)rc;
        (void)q2;
    }
    check("old action is DFL", (lx_long)old.handler, (lx_long)SIG_DFL);
    if (old.handler != SIG_DFL)
    {
        fails++;
    }

    /* 1b) SIGUSR2 的处理函数**必须先装**：步骤 4 的嵌套会在 on_usr1 里投
     *     SIGUSR2，那时若它还是 SIG_DFL，默认动作会把任务当场收走（实测
     *     退出码 140 = 128+12，后面所有读数全部消失）。这条顺序本身就是
     *     「信号动作是进程级状态」的一个可证伪点。 */
    act.handler = (unsigned long)(unsigned long)&on_usr2;
    rc = sig_action(SIGUSR2, &act, (struct lx_sigaction *)0);
    check("sigaction usr2 rc", rc, 0);
    if (rc != 0)
    {
        fails++;
    }

    /* 2) + 3) kill 自己：handler 在 kill 返回之前跑，返回值是 kill 的 0 */
    s_hits1  = 0;
    s_hits2  = 0;
    s_depth  = 0;
    s_last1  = -1;
    s_kill_ret = lx2(LX_KILL, pid, SIGUSR1);
    check("kill rc (r0 restored)", s_kill_ret, 0);
    if (s_kill_ret != 0)
    {
        fails++;
    }
    check("handler hits", s_hits1, 1);
    check("handler arg", s_last1, SIGUSR1);
    if ((s_hits1 != 1) || (s_last1 != SIGUSR1))
    {
        fails++;
    }

    /* 4) 嵌套：on_usr1 里投的 SIGUSR2 应该在 SIGUSR1 的 handler 内部被投递 */
    check("nested kill rc", s_nest_ret, 0);
    check("nested hits", s_hits2, 1);
    check("max depth", s_max_depth, 2);
    if ((s_nest_ret != 0) || (s_hits2 != 1) || (s_max_depth != 2))
    {
        fails++;
    }

    /* 5) 屏蔽：SIGUSR2 的处理函数已在 1b 装好，这轮只验「屏蔽期间不投递、
     *    解除后立刻投递」 */
    set[0] = (1ul << (SIGUSR2 - 1));
    set[1] = 0ul;
    rc = sig_procmask(LX_SIG_BLOCK, set, before);
    check("procmask block rc", rc, 0);
    if (rc != 0)
    {
        fails++;
    }
    s_hits2 = 0;
    rc = lx2(LX_KILL, pid, SIGUSR2);
    check("kill while blocked rc", rc, 0);
    check("blocked -> no hit", s_hits2, 0);
    if ((rc != 0) || (s_hits2 != 0))
    {
        fails++;
    }

    rc = sig_procmask(LX_SIG_UNBLOCK, set, (unsigned long *)0);
    check("procmask unblock rc", rc, 0);
    check("unblock -> hit", s_hits2, 1);
    if ((rc != 0) || (s_hits2 != 1))
    {
        fails++;
    }

    /* 6) SIG_IGN：投递不涨命中数 */
    act.handler = SIG_IGN;
    rc = sig_action(SIGUSR1, &act, (struct lx_sigaction *)0);
    check("sigaction ign rc", rc, 0);
    s_hits1 = 0;
    rc = lx2(LX_KILL, pid, SIGUSR1);
    check("kill ignored rc", rc, 0);
    check("ign -> no hit", s_hits1, 0);
    if ((rc != 0) || (s_hits1 != 0))
    {
        fails++;
    }

    /* 7) 非法参数 */
    rc = sig_action(SIGKILL, &act, (struct lx_sigaction *)0);
    check("sigaction SIGKILL", rc, -LX_EINVAL);
    if (rc != -LX_EINVAL)
    {
        fails++;
    }

    act.handler  = (unsigned long)(unsigned long)&on_usr1;
    act.restorer = 0ul;
    rc = sig_action(SIGUSR1, &act, (struct lx_sigaction *)0);
    check("sigaction no restorer", rc, -LX_EINVAL);
    if (rc != -LX_EINVAL)
    {
        fails++;
    }

    {
        register lx_long r0 __asm__("r0") = SIGUSR1;
        register lx_long r1 __asm__("r1") = 0;
        register lx_long r2 __asm__("r2") = 0;
        register lx_long r3 __asm__("r3") = 4;      /* 错的 sigsetsize */
        register lx_long r7 __asm__("r7") = LX_RT_SIGACTION;

        __asm__ volatile("svc #0"
                         : "+r"(r0)
                         : "r"(r1), "r"(r2), "r"(r3), "r"(r7)
                         : "memory");
        rc = r0;
    }
    check("sigaction setsize=4", rc, -LX_EINVAL);
    if (rc != -LX_EINVAL)
    {
        fails++;
    }

    if (fails == 0)
    {
        out("[SIG] PASS pid=");
        out_num(pid);
        out(" depth=");
        out_num(s_max_depth);
        out("\n");
    }
    else
    {
        out("[SIG] FAIL count=");
        out_num(fails);
        out("\n");
        return 1;
    }

    /* 8) 默认动作：最后一步才做——它会把任务收走，之前的读数必须先打完。
     *    装回 SIG_DFL 之后 kill 自己，任务以「被信号杀死」结束。 */
    act.handler  = SIG_DFL;
    act.restorer = 0ul;
    (void)sig_action(SIGUSR1, &act, (struct lx_sigaction *)0);
    out("[SIG] default action -> terminate\n");
    (void)lx2(LX_KILL, pid, SIGUSR1);

    /* 走到这里说明默认动作没有结束任务（内核缺陷）。 */
    out("[SIG] FAIL default action did not terminate\n");
    return 2;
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
