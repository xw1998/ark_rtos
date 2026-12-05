/**
* @file test_app_irq_host.c
* @brief App 注册中断（SVC 0x24，ARKRTOS_USE_APP_IRQ）的宿主用例
* @details 这一档的真链路（GIC 投递 → 内核服务任务 → SEC-G08 upcall 在 App 的
*          PLV3 上下文里跑处理器）要真板 / QEMU 才能验；但**账本状态机**——
*          谁能注册、注册后 ISR 只置位不调处理器、pump 投递一次、撞 busy 时
*          合并、进程退出摘线——全部可以在 PC 上用桩验死。这里就用桩把每一条
*          规则钉住；真实投递链路要真实 GIC + App 镜像，属 QEMU / 真板验证项。
*
*          桩：paging 恒给空间 7；upcall_ready 恒 1；call_raw 记录调用并回一个
*          可编程返回码；sem / task_register / code_own 各自记账。真实现只有
*          arkrtos_irq.c 本身（-DARKRTOS_APP_IRQ_HOST_TEST 让它在没有页表硬件
*          的 PC 上也能编出来）。
* @author xw
*/
#include <stdio.h>
#include <string.h>

#include "arkrtos_irq.h"

/* ------------------------------------------------------------------
 * 平台 / 依赖桩
 * ------------------------------------------------------------------ */
uint32 arkrtos_port_enter_critical(void);
void   arkrtos_port_exit_critical(uint32 state);
uint32 arkrtos_paging_space_current(void);
int32  arkrtos_ushell_upcall_ready(uint32 space);
int32  arkrtos_ushell_upcall_call_raw(uint32 space, uint32 owner_task,
                                      int (*func)(int, void *arg),
                                      uint32 a0, uint32 a1, int32 *p_rc);
int32  arkrtos_sem_create_internal(const char *name, int32 init_count);
int32  arkrtos_sem_wait_internal(int32 handle, int32 timeout_ms);
int32  arkrtos_sem_post_internal(int32 handle);
int32  arkrtos_sem_post_from_isr(int32 handle);
int32  arkrtos_sem_delete_internal(int32 handle);
int32  arkrtos_task_register(void (*entry)(void), uint32 *stack_bottom,
                             uint32 stack_size, uint8 priority, uint32 period_ms);
uint8  arkrtos_kernel_user_code_own_ok(const void *p);
extern int32 arkrtos_current_task_id;

uint32 arkrtos_port_enter_critical(void) { return 0u; }
void   arkrtos_port_exit_critical(uint32 state) { (void)state; }

static uint32 g_space = 7u;
static int32  g_ready = 1;
static int32  g_code_ok = 1;
static int32  g_call_rc = 0;      /* call_raw 的返回码 */
static int32  g_call_ret = 0;     /* 写回 p_rc 的“处理器返回值” */
static uint32 g_call_n;
static uint32 g_call_a0;
static uint32 g_sem_posts;
static uint32 g_task_regs;

uint32 arkrtos_paging_space_current(void) { return g_space; }
int32  arkrtos_ushell_upcall_ready(uint32 space) { (void)space; return g_ready; }
int32  arkrtos_ushell_upcall_call_raw(uint32 space, uint32 owner_task,
                                      int (*func)(int, void *arg),
                                      uint32 a0, uint32 a1, int32 *p_rc)
{
    (void)space; (void)owner_task; (void)func; (void)a1;
    g_call_n++;
    g_call_a0 = a0;
    if(p_rc != 0){ *p_rc = g_call_ret; }
    return g_call_rc;
}
/* sem_create 的返回值可编程；g_sem_reenter=1 时在桩里再调一次 start()，
 * 用来造「另一个核同一拍也建好了」的双建竞态。 */
static int32 g_sem_next = 1;
static int32 g_sem_reenter;
static int32 g_reenter_start_rc = -999;

int32 arkrtos_sem_create_internal(const char *name, int32 init_count)
{
    (void)name; (void)init_count;
    if(g_sem_reenter != 0)
    {
        g_sem_reenter = 0;
        g_reenter_start_rc = arkrtos_app_irq_start();
    }
    return g_sem_next;
}
int32 arkrtos_sem_wait_internal(int32 handle, int32 timeout_ms)
{ (void)handle; (void)timeout_ms; return 0; }
int32 arkrtos_sem_post_internal(int32 handle) { (void)handle; return 0; }
int32 arkrtos_sem_post_from_isr(int32 handle) { (void)handle; g_sem_posts++; return 0; }
int32 arkrtos_sem_delete_internal(int32 handle) { (void)handle; return 0; }
static int32 g_task_next = 1;

int32 arkrtos_task_register(void (*entry)(void), uint32 *stack_bottom,
                            uint32 stack_size, uint8 priority, uint32 period_ms)
{ (void)entry; (void)stack_bottom; (void)stack_size; (void)priority;
  (void)period_ms; g_task_regs++; return g_task_next; }
uint8 arkrtos_kernel_user_code_own_ok(const void *p) { (void)p; return (uint8)g_code_ok; }

int32 arkrtos_current_task_id = 1;

/* ------------------------------------------------------------------
 * 断言
 * ------------------------------------------------------------------ */
static int g_fail;
static int g_checks;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if(!(cond)) { g_fail++;                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); }         \
    } while(0)

#define CHECK_EQ(actual, want)                                               \
    do {                                                                     \
        long a_ = (long)(actual);                                            \
        long w_ = (long)(want);                                              \
        g_checks++;                                                          \
        if(a_ != w_) { g_fail++;                                             \
            printf("FAIL %s:%d: %s == %ld, want %ld\n",                      \
                   __FILE__, __LINE__, #actual, a_, w_); }                   \
    } while(0)

/* ------------------------------------------------------------------
 * 假控制器（App 中断必须挂在一条有控制器覆盖的线上）
 * ------------------------------------------------------------------ */
static int g_enable_last = -1;

static int32 fake_set_enabled(uint32 irq, int32 on)
{ (void)irq; g_enable_last = (int)on; return 0; }
static int32 fake_ack(uint32 irq) { (void)irq; return 0; }

static const arkrtos_irq_chip_t s_chip = {
    "fake", 0u, 32u, fake_set_enabled, fake_ack
};

static void reset_all(void)
{
    arkrtos_irq_reset();
    arkrtos_app_irq_reset();
    arkrtos_irq_chip_register(&s_chip);
    g_ready = 1; g_code_ok = 1; g_call_rc = 0; g_call_ret = 0;
}

/* 00：服务任务的建立路径——建信号量失败、建任务失败、双建竞态。
 *
 * 这三条只能在「还没建起来」时走：start() 一旦成功，s_app_task_up 就置 1，
 * 后面所有调用都在函数开头返回。所以本用例必须排在**任何注册之前**。
 * 它们钉住的是「失败要回滚、竞态要丢掉自己那份」，不是成功率本身。 */
static void t00_start_gates(void)
{
    /* 建信号量失败：不建任务、不置 up */
    g_sem_next = -1;
    CHECK_EQ(arkrtos_app_irq_start(), ARKRTOS_APP_IRQ_ERR_PARAM);
    CHECK_EQ(g_task_regs, 0u);

    /* 建信号量成功但任务表满：把 sem 退掉、up 保持 0 */
    g_sem_next = 1;
    g_task_next = 0;
    CHECK_EQ(arkrtos_app_irq_start(), ARKRTOS_APP_IRQ_ERR_PARAM);
    g_task_next = 1;

    /* 双建竞态：sem_create 桩里再调一次 start()，内层建成功并置 up；
     * 外层醒来看见 up 已置，必须丢掉了自己那份 sem 并回 OK（不是 ERR）。 */
    g_sem_reenter = 1;
    CHECK_EQ(arkrtos_app_irq_start(), ARKRTOS_APP_IRQ_OK);
    CHECK_EQ(g_reenter_start_rc, ARKRTOS_APP_IRQ_OK);
    CHECK_EQ(g_sem_reenter, 0);

    /* 已建好后重复调用是幂等的（不新建设备） */
    {
        uint32 regs = g_task_regs;
        CHECK_EQ(arkrtos_app_irq_start(), ARKRTOS_APP_IRQ_OK);
        CHECK_EQ(g_task_regs, regs);
    }
}

/* 01：注册的前置条件 */
static void t01_register_guards(void)
{
    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(10u, (int (*)(int, void *))1,
                                               0, 3u),
             ARKRTOS_APP_IRQ_OK);
    CHECK_EQ(arkrtos_app_irq_owner(10u), 7u);
    CHECK_EQ(arkrtos_app_irq_unregister(10u), ARKRTOS_APP_IRQ_OK);

    CHECK_EQ(arkrtos_app_irq_register_internal(10u, 0, 0, 3u),
             ARKRTOS_APP_IRQ_ERR_PARAM);
    CHECK_EQ(arkrtos_app_irq_register_internal(10u, (int (*)(int, void *))1,
                                               0, 0u),
             ARKRTOS_APP_IRQ_ERR_PERM);
    CHECK_EQ(arkrtos_app_irq_register_internal((uint32)ARKRTOS_IRQ_MAX,
                                               (int (*)(int, void *))1, 0, 3u),
             ARKRTOS_APP_IRQ_ERR_RANGE);

    g_ready = 0;
    CHECK_EQ(arkrtos_app_irq_register_internal(10u, (int (*)(int, void *))1,
                                               0, 3u),
             ARKRTOS_APP_IRQ_ERR_NOAREA);
    g_ready = 1;

    g_code_ok = 0;
    CHECK_EQ(arkrtos_app_irq_register_internal(10u, (int (*)(int, void *))1,
                                               0, 3u),
             ARKRTOS_APP_IRQ_ERR_PERM);
    g_code_ok = 1;
}

/* 02：重复注册被拒；不同空间不能摘别人的线 */
static void t02_busy_and_owner(void)
{
    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(11u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    CHECK_EQ(arkrtos_app_irq_register_internal(11u, (int (*)(int, void *))2,
                                               0, 3u), ARKRTOS_APP_IRQ_ERR_BUSY);
    g_space = 8u;
    CHECK_EQ(arkrtos_app_irq_unregister(11u), ARKRTOS_APP_IRQ_ERR_PERM);
    g_space = 7u;
    CHECK_EQ(arkrtos_app_irq_unregister(11u), ARKRTOS_APP_IRQ_OK);
}

/* 03：ISR 只置位 + post，绝不调用 App 处理器 */
static void t03_isr_defers(void)
{
    arkrtos_app_irq_stats_t st;

    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(12u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    g_sem_posts = 0; g_call_n = 0;
    CHECK_EQ(arkrtos_irq_dispatch(12u), ARKRTOS_IRQ_HANDLED);
    CHECK_EQ(g_call_n, 0u);          /* 中断里没有跑处理器 */
    CHECK_EQ(g_sem_posts, 1u);       /* 只 post 了一次 */
    CHECK_EQ(arkrtos_app_irq_stats_get(&st), 0);
    CHECK_EQ(st.posts, 1u);
    CHECK_EQ(st.delivered, 0u);
    CHECK_EQ(arkrtos_app_irq_unregister(12u), ARKRTOS_APP_IRQ_OK);
}

/* 04：pump 投递一次并清 pending；再 dispatch 才有第二次 */
static void t04_pump_delivers(void)
{
    arkrtos_app_irq_stats_t st;

    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(13u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    g_sem_posts = 0;
    (void)arkrtos_irq_dispatch(13u);
    g_call_n = 0; g_call_a0 = 0u; g_call_rc = 0;
    CHECK_EQ(arkrtos_app_irq_pump(), 0u);
    CHECK_EQ(g_call_n, 1u);
    CHECK_EQ(g_call_a0, 13u);        /* a0 = 线号 */
    CHECK_EQ(arkrtos_app_irq_pump(), 0u);   /* 没有 pending 了，不再投递 */
    CHECK_EQ(g_call_n, 1u);
    CHECK_EQ(arkrtos_app_irq_stats_get(&st), 0);
    CHECK_EQ(st.delivered, 1u);
    CHECK_EQ(arkrtos_app_irq_unregister(13u), ARKRTOS_APP_IRQ_OK);
}

/* 05：upcall busy 时 pending 保留 + 计 coalesced，下一轮再投 */
static void t05_busy_coalesce(void)
{
    arkrtos_app_irq_stats_t st;

    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(14u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    (void)arkrtos_irq_dispatch(14u);
    g_call_rc = -3;                  /* ARKRTOS_USHELL_UP_ERR_BUSY */
    CHECK_EQ(arkrtos_app_irq_pump(), 1u);
    CHECK_EQ(arkrtos_app_irq_stats_get(&st), 0);
    CHECK_EQ(st.coalesced, 1u);
    CHECK_EQ(st.delivered, 0u);

    g_call_rc = 0;
    CHECK_EQ(arkrtos_app_irq_pump(), 0u);   /* pending 保住了，这次投出去 */
    CHECK_EQ(arkrtos_app_irq_stats_get(&st), 0);
    CHECK_EQ(st.delivered, 1u);
    CHECK_EQ(arkrtos_app_irq_unregister(14u), ARKRTOS_APP_IRQ_OK);
}

/* 06：pending 已在置位时，再来中断只合并、不重复 post */
static void t06_isr_coalesces(void)
{
    arkrtos_app_irq_stats_t st;

    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(15u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    g_sem_posts = 0;
    (void)arkrtos_irq_dispatch(15u);
    (void)arkrtos_irq_dispatch(15u);
    CHECK_EQ(g_sem_posts, 1u);
    CHECK_EQ(arkrtos_app_irq_stats_get(&st), 0);
    CHECK_EQ(st.posts, 1u);
    CHECK_EQ(st.coalesced, 1u);
    (void)arkrtos_app_irq_pump();
    CHECK_EQ(arkrtos_app_irq_unregister(15u), ARKRTOS_APP_IRQ_OK);
}

/* 07：进程退出摘线（release_space），别的空间的线不动 */
static void t07_release_space(void)
{
    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(16u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    g_space = 8u;
    CHECK_EQ(arkrtos_app_irq_register_internal(17u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    g_space = 7u;

    arkrtos_app_irq_release_space(7u);
    CHECK_EQ(arkrtos_irq_attached(16u), 0u);
    CHECK_EQ(arkrtos_irq_attached(17u), 1u);
    CHECK_EQ(arkrtos_app_irq_owner(16u), 0xFFFFFFFFu);

    arkrtos_app_irq_release_space(8u);
    CHECK_EQ(arkrtos_irq_attached(17u), 0u);
}

/* 08：注册表满 */
static void t08_noslot(void)
{
    uint32 i;

    reset_all();
    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        CHECK_EQ(arkrtos_app_irq_register_internal(18u + i,
                    (int (*)(int, void *))1, 0, 3u), ARKRTOS_APP_IRQ_OK);
    }
    CHECK_EQ(arkrtos_app_irq_register_internal(30u, (int (*)(int, void *))1,
                                               0, 3u),
             ARKRTOS_APP_IRQ_ERR_NOSLOT);
    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        CHECK_EQ(arkrtos_app_irq_unregister(18u + i), ARKRTOS_APP_IRQ_OK);
    }
}

/* 09：账本与 reset 守卫 */
static void t09_stats_and_reset(void)
{
    arkrtos_app_irq_stats_t st;

    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(20u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    CHECK_EQ(arkrtos_app_irq_reset(), ARKRTOS_IRQ_ERR_STATE);   /* 还有在册项 */
    CHECK_EQ(arkrtos_app_irq_unregister(20u), ARKRTOS_APP_IRQ_OK);
    CHECK_EQ(arkrtos_app_irq_reset(), 0);
    CHECK_EQ(arkrtos_app_irq_stats_get(&st), 0);
    CHECK_EQ(st.slots, 0u);
    CHECK_EQ(st.delivered, 0u);
    CHECK_EQ(arkrtos_app_irq_stats_get(0), ARKRTOS_APP_IRQ_ERR_PARAM);
    CHECK_EQ(arkrtos_app_irq_owner(20u), 0xFFFFFFFFu);
}

/* 10：控制器侧 attach 失败（线已被别人占）⇒ 槽位回滚、报 BUSY。
 * 这一条钉住「注册表与控制器不许各说各话」：槽位先写、attach 后失败时，
 * 若不回滚，App 会看到一个 owner 存在但中断永远不投递的幽灵槽。 */
static int32 fake_line_isr(uint32 irq, void *arg)
{ (void)irq; (void)arg; return 0; }

static void t10_attach_rollback(void)
{
    reset_all();
    CHECK_EQ(arkrtos_irq_attach(19u, fake_line_isr, 0, "raw"), ARKRTOS_IRQ_OK);
    CHECK_EQ(arkrtos_app_irq_register_internal(19u, (int (*)(int, void *))1,
                                               0, 3u),
             ARKRTOS_APP_IRQ_ERR_BUSY);
    CHECK_EQ(arkrtos_app_irq_owner(19u), 0xFFFFFFFFu);   /* 槽位已回滚 */
    CHECK_EQ(arkrtos_irq_detach(19u), ARKRTOS_IRQ_OK);
}

/* 11：摘一条没注册的线 ⇒ RANGE；摘别人的线在 t02 已钉。 */
static void t11_unregister_unknown(void)
{
    reset_all();
    CHECK_EQ(arkrtos_app_irq_unregister(31u), ARKRTOS_APP_IRQ_ERR_RANGE);
}

/* 12：upcall 报的错既不是 OK 也不是 BUSY（例如参数/执行失败）⇒ 记 error，
 * 不重试。这一条钉住「错误不许被当成忙碌无限重投」的死循环。 */
static void t12_pump_error(void)
{
    arkrtos_app_irq_stats_t st;

    reset_all();
    CHECK_EQ(arkrtos_app_irq_register_internal(21u, (int (*)(int, void *))1,
                                               0, 3u), ARKRTOS_APP_IRQ_OK);
    (void)arkrtos_irq_dispatch(21u);
    g_call_rc = -1;                  /* 非 OK、非 BUSY */
    CHECK_EQ(arkrtos_app_irq_pump(), 0u);
    CHECK_EQ(arkrtos_app_irq_stats_get(&st), 0);
    CHECK_EQ(st.errors, 1u);
    CHECK_EQ(st.delivered, 0u);
    CHECK_EQ(arkrtos_app_irq_unregister(21u), ARKRTOS_APP_IRQ_OK);
}

int main(void)
{
    t00_start_gates();
    t01_register_guards();
    t02_busy_and_owner();
    t03_isr_defers();
    t04_pump_delivers();
    t05_busy_coalesce();
    t06_isr_coalesces();
    t07_release_space();
    t08_noslot();
    t09_stats_and_reset();
    t10_attach_rollback();
    t11_unregister_unknown();
    t12_pump_error();

    if(g_fail != 0)
    {
        printf("APP-IRQ-HOST FAIL: %d of %d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("APP-IRQ-HOST OK: %d checks passed\n", g_checks);
    return 0;
}
