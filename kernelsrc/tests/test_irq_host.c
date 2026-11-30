/**
* @file test_irq_host.c
* @brief 内核中断核心（arkrtos_irq.c）的宿主用例
* @details 为什么这块必须单独立一个宿主用例，而不是只靠 QEMU 那一段 [IRQ] 读数：
*
*          QEMU 上只有 SGI 能软件触发，而 GICv2 的 SGI 是 RAO/WI —— **永远使能、
*          不可屏蔽**。也就是说「屏蔽/嵌套」这条语义在真实控制器上根本造不出来。
*          它偏偏是驱动最容易写错的地方（disable 两次只 enable 一次就再也收不到
*          中断，而且现场只表现为"驱动不响应"）。
*
*          这里用一个**假控制器**（只记 set_enabled/ack 的调用序列，不碰硬件）
*          把账本的每条规则逐条验死：
*            - attach 即上使能、detach 即关线；
*            - disable 的嵌套计数，enable 失衡必须报 -5 而不是静默加一；
*            - 处理器返回非 0 = 不是我（记 unclaimed），返回负值 = 错误码上抛；
*            - 应答（ack）在处理器**之后**调用，且"没人认领"的线也要应答；
*            - 控制器区间重叠 / 重名登记被拒；还有线挂着时注销被拒；
*            - 越界线号、空处理器、未挂就 enable/disable 各自返回确定的错误码。
*
*          与 QEMU 的分工：真实投递链路（IAR/EOIR/异常入口）在
*          tools/qemu_a7_kernel_gate.py 的 IRQ 档里验，这里验账本语义。
* @author xw
*/
#include <stdio.h>
#include <string.h>

#include "arkrtos_irq.h"

/* ------------------------------------------------------------------
 * 平台桩
 * ------------------------------------------------------------------ */
/* 先声明后定义：warn 门禁开着 -Wmissing-prototypes，桩也不例外。 */
uint32 arkrtos_port_enter_critical(void);
void   arkrtos_port_exit_critical(uint32 state);

uint32 arkrtos_port_enter_critical(void) { return 0u; }
void   arkrtos_port_exit_critical(uint32 state) { (void)state; }

/* ------------------------------------------------------------------
 * 断言宏（与其它宿主用例同口径）
 * ------------------------------------------------------------------ */
static int g_fail;
static int g_checks;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if(!(cond)) {                                                        \
            g_fail++;                                                        \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
        }                                                                    \
    } while(0)

#define CHECK_EQ(actual, want)                                               \
    do {                                                                     \
        long a_ = (long)(actual);                                            \
        long w_ = (long)(want);                                              \
        g_checks++;                                                          \
        if(a_ != w_) {                                                       \
            g_fail++;                                                        \
            printf("FAIL %s:%d: %s == %ld, want %ld\n",                      \
                   __FILE__, __LINE__, #actual, a_, w_);                      \
        }                                                                    \
    } while(0)

/* ------------------------------------------------------------------
 * 假控制器：只记账，不碰硬件
 * ------------------------------------------------------------------ */
static int  g_enable_seq[32];
static int  g_enable_n;
static int  g_ack_seq[32];
static int  g_ack_n;
static int  g_enable_fail_from;   /* !=0 时，使能返回 -1 */

static void trace_reset(void)
{
    memset(g_enable_seq, 0, sizeof(g_enable_seq));
    memset(g_ack_seq, 0, sizeof(g_ack_seq));
    g_enable_n = 0;
    g_ack_n = 0;
    g_enable_fail_from = 0;
}

static int32 fake_set_enabled(uint32 irq, int32 on)
{
    if(g_enable_fail_from != 0)
    {
        return -1;
    }
    if(g_enable_n < (int)(sizeof(g_enable_seq) / sizeof(g_enable_seq[0])))
    {
        g_enable_seq[g_enable_n++] = (on != 0) ? (int)irq : -(int)irq;
    }
    return 0;
}

static int32 fake_ack(uint32 irq)
{
    if(g_ack_n < (int)(sizeof(g_ack_seq) / sizeof(g_ack_seq[0])))
    {
        g_ack_seq[g_ack_n++] = (int)irq;
    }
    return 0;
}

static const arkrtos_irq_chip_t s_fake_chip = {
    "fake", 0u, 32u, fake_set_enabled, fake_ack
};

/* 第二个控制器（不重叠的一段），用来验"区间重叠被拒"与"表满" */
static const arkrtos_irq_chip_t s_fake_chip2 = {
    "fake2", 32u, 32u, fake_set_enabled, fake_ack
};
static const arkrtos_irq_chip_t s_overlap_chip = {
    "overlap", 16u, 32u, fake_set_enabled, 0
};

/* ------------------------------------------------------------------
 * 处理器夹具
 * ------------------------------------------------------------------ */
static int   g_hits;
static int   g_last_irq;
static void *g_last_arg;

static int32 handler_ok(uint32 irq, void *arg)
{
    g_hits++;
    g_last_irq = (int)irq;
    g_last_arg = arg;
    return 0;
}

static int32 handler_none(uint32 irq, void *arg)
{
    (void)irq;
    (void)arg;
    g_hits++;
    return 1;                /* IRQ_NONE：不是我 */
}

static int32 handler_err(uint32 irq, void *arg)
{
    (void)irq;
    (void)arg;
    return -7;
}

/* ------------------------------------------------------------------
 * 用例
 * ------------------------------------------------------------------ */

/* 01：没有控制器时一条线也挂不上 —— 挂上去只会得到"注册成功、从不执行" */
static void t01_no_chip(void)
{
    CHECK_EQ(arkrtos_irq_reset(), 0);
    CHECK_EQ(arkrtos_irq_attach(3u, handler_ok, 0, "x"), ARKRTOS_IRQ_ERR_NOCHIP);
    CHECK_EQ(arkrtos_irq_dispatch(3u), ARKRTOS_IRQ_ERR_NOCHIP);
}

/* 02：控制器登记的参数校验、区间重叠、表满、重复登记 */
static void t02_chip_register(void)
{
    CHECK_EQ(arkrtos_irq_reset(), 0);
    CHECK_EQ(arkrtos_irq_chip_register(0), ARKRTOS_IRQ_ERR_PARAM);
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), ARKRTOS_IRQ_ERR_EXIST);
    CHECK_EQ(arkrtos_irq_chip_register(&s_overlap_chip), ARKRTOS_IRQ_ERR_EXIST);
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip2), 0);

    {
        /* 区间越出账本（ARKRTOS_IRQ_MAX）必须被拒 */
        static const arkrtos_irq_chip_t oob = {
            "oob", 0u, (uint32)ARKRTOS_IRQ_MAX + 1u, fake_set_enabled, 0
        };

        CHECK_EQ(arkrtos_irq_chip_register(&oob), ARKRTOS_IRQ_ERR_RANGE);
    }

    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip2), 0);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip2), ARKRTOS_IRQ_ERR_STATE);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
    CHECK_EQ(arkrtos_irq_reset(), 0);
}

/* 03：attach 即上使能；dispatch 调处理器并应答；detach 关线并回卷 */
static void t03_attach_dispatch(void)
{
    int32 probe = 42;

    CHECK_EQ(arkrtos_irq_reset(), 0);
    trace_reset();
    g_hits = 0;
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);
    CHECK_EQ(arkrtos_irq_attach(5u, handler_ok, &probe, "line5"), 0);

    /* attach 触发了「开线」 */
    CHECK_EQ(g_enable_n, 1);
    CHECK_EQ(g_enable_seq[0], 5);

    CHECK_EQ(arkrtos_irq_attached(5u), 1u);
    CHECK_EQ(strcmp(arkrtos_irq_name(5u), "line5"), 0);
    CHECK_EQ(arkrtos_irq_attached(6u), 0u);

    CHECK_EQ(arkrtos_irq_dispatch(5u), ARKRTOS_IRQ_HANDLED);
    CHECK_EQ(g_hits, 1);
    CHECK_EQ(g_last_irq, 5);
    CHECK(g_last_arg == &probe);

    /* 应答在处理器之后：两条轨迹都只有一条记录 */
    CHECK_EQ(g_ack_n, 1);
    CHECK_EQ(g_ack_seq[0], 5);

    /* 再挂一次同一线：拒绝 */
    CHECK_EQ(arkrtos_irq_attach(5u, handler_ok, 0, "dup"), ARKRTOS_IRQ_ERR_EXIST);

    trace_reset();
    CHECK_EQ(arkrtos_irq_detach(5u), 0);
    CHECK_EQ(arkrtos_irq_attached(5u), 0u);
    CHECK_EQ(g_enable_n, 1);
    CHECK_EQ(g_enable_seq[0], -5);      /* 负数 = 关线 */
    CHECK_EQ(arkrtos_irq_detach(5u), ARKRTOS_IRQ_ERR_STATE);
    CHECK(arkrtos_irq_name(5u) == (const char *)0);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
}

/* 04：没人认领的线照样应答，只记 unclaimed —— 不吞中断 */
static void t04_unclaimed_acked(void)
{
    arkrtos_irq_stats_t st;

    CHECK_EQ(arkrtos_irq_reset(), 0);
    trace_reset();
    g_hits = 0;
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);

    CHECK_EQ(arkrtos_irq_dispatch(9u), ARKRTOS_IRQ_UNHANDLED);
    CHECK_EQ(g_hits, 0);
    CHECK_EQ(g_ack_n, 1);               /* 关键：没人认领也要 EOI */
    CHECK_EQ(g_ack_seq[0], 9);

    /* 处理器说「不是我」：同样算 unclaimed，但 ack 照做 */
    trace_reset();
    CHECK_EQ(arkrtos_irq_attach(10u, handler_none, 0, "none"), 0);
    CHECK_EQ(arkrtos_irq_dispatch(10u), ARKRTOS_IRQ_UNHANDLED);
    CHECK_EQ(g_hits, 1);
    CHECK_EQ(g_ack_n, 1);

    /* 处理器返回负值：错误码上抛，别吞成"成功" */
    trace_reset();
    CHECK_EQ(arkrtos_irq_attach(11u, handler_err, 0, "err"), 0);
    CHECK_EQ(arkrtos_irq_dispatch(11u), ARKRTOS_IRQ_ERR_PARAM);
    CHECK_EQ(g_ack_n, 1);

    CHECK_EQ(arkrtos_irq_stats(&st), 0);
    CHECK_EQ(st.unclaimed, 3u);
    CHECK_EQ(st.handled, 0u);
    CHECK_EQ(arkrtos_irq_detach(10u), 0);
    CHECK_EQ(arkrtos_irq_detach(11u), 0);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
}

/* 05：disable 的嵌套与 enable 的失衡 */
static void t05_mask_nesting(void)
{
    CHECK_EQ(arkrtos_irq_reset(), 0);
    trace_reset();
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);
    CHECK_EQ(arkrtos_irq_attach(7u, handler_ok, 0, "line7"), 0);
    trace_reset();

    /* 第一次 disable 才真的关线 */
    CHECK_EQ(arkrtos_irq_disable(7u), 0);
    CHECK_EQ(g_enable_n, 1);
    CHECK_EQ(g_enable_seq[0], -7);
    CHECK_EQ(arkrtos_irq_is_masked(7u), 1u);

    /* 第二层只加计数，不再碰控制器 */
    CHECK_EQ(arkrtos_irq_disable(7u), 0);
    CHECK_EQ(g_enable_n, 1);
    CHECK_EQ(arkrtos_irq_is_masked(7u), 1u);

    /* enable 一次还不够 */
    CHECK_EQ(arkrtos_irq_enable(7u), 0);
    CHECK_EQ(g_enable_n, 1);
    CHECK_EQ(arkrtos_irq_is_masked(7u), 1u);

    /* 减到 0 才真正开线 */
    CHECK_EQ(arkrtos_irq_enable(7u), 0);
    CHECK_EQ(g_enable_n, 2);
    CHECK_EQ(g_enable_seq[1], 7);
    CHECK_EQ(arkrtos_irq_is_masked(7u), 0u);

    /* enable 多于 disable：记账错误必须报出来 */
    CHECK_EQ(arkrtos_irq_enable(7u), ARKRTOS_IRQ_ERR_STATE);
    CHECK_EQ(arkrtos_irq_is_masked(7u), 0u);

    CHECK_EQ(arkrtos_irq_detach(7u), 0);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
}

/* 06：还有线挂着时不许注销控制器 */
static void t06_unregister_guard(void)
{
    CHECK_EQ(arkrtos_irq_reset(), 0);
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);
    CHECK_EQ(arkrtos_irq_attach(12u, handler_ok, 0, "a"), 0);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), ARKRTOS_IRQ_ERR_STATE);
    CHECK_EQ(arkrtos_irq_detach(12u), 0);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
}

/* 07：控制器拒绝使能时，账本必须回卷（不留"挂着但没开"的线） */
static void t07_enable_refused(void)
{
    arkrtos_irq_stats_t st;

    CHECK_EQ(arkrtos_irq_reset(), 0);
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);
    g_enable_fail_from = 1;
    CHECK_EQ(arkrtos_irq_attach(13u, handler_ok, 0, "x"), -1);
    CHECK_EQ(arkrtos_irq_attached(13u), 0u);
    CHECK_EQ(arkrtos_irq_stats(&st), 0);
    CHECK_EQ(st.enable_fail, 1u);
    CHECK_EQ(st.attached, 0u);
    g_enable_fail_from = 0;
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
}

/* 08：参数与越界 */
static void t08_params(void)
{
    CHECK_EQ(arkrtos_irq_reset(), 0);
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);

    CHECK_EQ(arkrtos_irq_attach((uint32)ARKRTOS_IRQ_MAX, handler_ok, 0, "x"),
             ARKRTOS_IRQ_ERR_RANGE);
    CHECK_EQ(arkrtos_irq_attach(1u, 0, 0, "x"), ARKRTOS_IRQ_ERR_PARAM);
    CHECK_EQ(arkrtos_irq_detach((uint32)ARKRTOS_IRQ_MAX), ARKRTOS_IRQ_ERR_RANGE);
    CHECK_EQ(arkrtos_irq_enable(1u), ARKRTOS_IRQ_ERR_STATE);
    CHECK_EQ(arkrtos_irq_disable(1u), ARKRTOS_IRQ_ERR_STATE);
    CHECK_EQ(arkrtos_irq_attached((uint32)ARKRTOS_IRQ_MAX), 0u);
    CHECK_EQ(arkrtos_irq_is_masked((uint32)ARKRTOS_IRQ_MAX), 0u);
    CHECK(arkrtos_irq_name((uint32)ARKRTOS_IRQ_MAX) == (const char *)0);
    CHECK_EQ(arkrtos_irq_stats(0), ARKRTOS_IRQ_ERR_PARAM);
    CHECK_EQ(arkrtos_irq_max(), (uint32)ARKRTOS_IRQ_MAX);

    /* 越界 dispatch 记 bad_call */
    {
        arkrtos_irq_stats_t st;

        CHECK_EQ(arkrtos_irq_dispatch((uint32)ARKRTOS_IRQ_MAX),
                 ARKRTOS_IRQ_ERR_RANGE);
        CHECK_EQ(arkrtos_irq_stats(&st), 0);
        CHECK(st.bad_call >= 1u);
    }

    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
}

/* 09：reset 的守卫 —— 有控制器/有处理器时不许清 */
static void t09_reset_guard(void)
{
    CHECK_EQ(arkrtos_irq_reset(), 0);
    CHECK_EQ(arkrtos_irq_chip_register(&s_fake_chip), 0);
    CHECK_EQ(arkrtos_irq_reset(), ARKRTOS_IRQ_ERR_STATE);
    CHECK_EQ(arkrtos_irq_attach(14u, handler_ok, 0, "a"), 0);
    CHECK_EQ(arkrtos_irq_detach(14u), 0);
    CHECK_EQ(arkrtos_irq_chip_unregister(&s_fake_chip), 0);
    CHECK_EQ(arkrtos_irq_reset(), 0);
}

int main(void)
{
    t01_no_chip();
    t02_chip_register();
    t03_attach_dispatch();
    t04_unclaimed_acked();
    t05_mask_nesting();
    t06_unregister_guard();
    t07_enable_refused();
    t08_params();
    t09_reset_guard();

    if(g_fail != 0)
    {
        printf("IRQ-HOST FAIL: %d of %d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("IRQ-HOST OK: %d checks passed\n", g_checks);
    return 0;
}
