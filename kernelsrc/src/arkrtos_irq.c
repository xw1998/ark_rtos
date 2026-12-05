/**
* @file arkrtos_irq.c
* @brief 内核中断核心的实现：控制器表 + 线号账本 + 分发
* @details 设计口径见 `arkrtos_irq.h` 文件头。这里只补充三件**实现层面**的
*          约定，都是踩过（或明确想过）才写下来的：
*
*          1) **临界区一律用 `ARKRTOS_ENTER_CRITICAL()`**。attach/detach 在任务
*             上下文里跑，dispatch 在关中断上下文里跑，两者会同时碰同一张表。
*             手写 CSR/PRIMASK 临界区在本仓库已出过一次事故（LA64 的 `-O2`
*             把掩码常量优化成别的位，见 docs/欠账盘点.md 的「教训 ⑧」），
*             所以这里只用平台无关的那一对宏。
*
*          2) **处理器与应答的顺序是硬的**：先调处理器，再调 ack。电平型中断
*             若先 EOI 再处理，异常还没出就可能重新挂起；而 GIC 的 ack 就是
*             EOIR 写，写在处理器之前会让这条线在处理器执行期间再次投递给
*             自己（同优先级下 GIC 会重入）。顺序写在这里，别在 port 里改。
*
*          3) **没人认领的线也要应答**。这是「不吞中断」的全部内容：一条
*             忘了 attach 的线，如果 port 在异常出口不 EOI，电平型中断会在
*             出口立刻重新挂起 —— 表现为「整机卡死在同一个中断里」，而在
*             统计里只看到 spurious 一直涨。所以这三段（找控制器、
*             调处理器、应答）在 dispatch 里是一条直线，早退都走同一个出口。
*
*          关档（ARKRTOS_USE_IRQ=0）时整个文件编成空 TU。
* @author xw
*/
#include "arkrtos_irq.h"

#if (ARKRTOS_USE_IRQ == 1)

#include "arkrtos_hal.h"

/* ============================================================
 * 一、账本
 * ============================================================ */

typedef struct {
    arkrtos_irq_fn fn;          /* 0 = 空闲 */
    void          *arg;
    const char    *name;        /* 静态字符串，只存指针 */
    uint8          masked;      /* 屏蔽嵌套深度（disable 加一，enable 减一） */
} arkrtos_irq_slot_t;

static arkrtos_irq_slot_t          s_slots[ARKRTOS_IRQ_MAX];
static const arkrtos_irq_chip_t   *s_chips[ARKRTOS_IRQ_CHIP_MAX];
static arkrtos_irq_stats_t         s_stats;

/* 名字为空时统一用这个串：账本里不分配内存，也不把 NULL 往上交。 */
static const char s_no_name[] = "?";

static const arkrtos_irq_chip_t *find_chip(uint32 irq)
{
    uint32 i;

    for(i = 0u; i < ARKRTOS_IRQ_CHIP_MAX; i++)
    {
        const arkrtos_irq_chip_t *p = s_chips[i];

        if(p == 0)
        {
            continue;
        }
        if((irq >= p->base) && (irq < (p->base + p->lines)))
        {
            return p;
        }
    }
    return 0;
}

static uint32 slot_used(void)
{
    uint32 i;
    uint32 n = 0u;

    for(i = 0u; i < ARKRTOS_IRQ_MAX; i++)
    {
        if(s_slots[i].fn != 0)
        {
            n++;
        }
    }
    return n;
}

/* ============================================================
 * 二、控制器登记
 * ============================================================ */

int32 arkrtos_irq_chip_register(const arkrtos_irq_chip_t *chip)
{
    uint32 state;
    uint32 i;
    uint32 free_idx = ARKRTOS_IRQ_CHIP_MAX;

    if((chip == 0) || (chip->set_enabled == 0) || (chip->lines == 0u))
    {
        return ARKRTOS_IRQ_ERR_PARAM;
    }
    /* 线号账本是定长数组，控制器区间越出账本就没有地方记它的线 ——
     * 让它挂上去，之后每条 dispatch 都会在线号检查那里被拒，看起来像
     * "驱动没生效"。在登记这一步就拒掉。 */
    if((chip->base >= ARKRTOS_IRQ_MAX) ||
       (chip->lines > (ARKRTOS_IRQ_MAX - chip->base)))
    {
        return ARKRTOS_IRQ_ERR_RANGE;
    }

    state = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < ARKRTOS_IRQ_CHIP_MAX; i++)
    {
        const arkrtos_irq_chip_t *p = s_chips[i];

        if(p == 0)
        {
            if(free_idx == ARKRTOS_IRQ_CHIP_MAX)
            {
                free_idx = i;
            }
            continue;
        }
        if(p == chip)
        {
            ARKRTOS_EXIT_CRITICAL(state);
            return ARKRTOS_IRQ_ERR_EXIST;
        }
        if((chip->base < (p->base + p->lines)) && (p->base < (chip->base + chip->lines)))
        {
            ARKRTOS_EXIT_CRITICAL(state);
            return ARKRTOS_IRQ_ERR_EXIST;
        }
    }
    if(free_idx == ARKRTOS_IRQ_CHIP_MAX)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_NOSLOT;
    }

    s_chips[free_idx] = chip;
    s_stats.chips++;
    s_stats.lines += chip->lines;
    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

int32 arkrtos_irq_chip_unregister(const arkrtos_irq_chip_t *chip)
{
    uint32 state;
    uint32 i;

    if(chip == 0)
    {
        return ARKRTOS_IRQ_ERR_PARAM;
    }

    state = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < ARKRTOS_IRQ_CHIP_MAX; i++)
    {
        if(s_chips[i] == chip)
        {
            break;
        }
    }
    if(i == ARKRTOS_IRQ_CHIP_MAX)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_STATE;
    }

    /* 还有线挂着就拒：留着指向已消失控制器的账，下一次 dispatch 会回
     * -3，而驱动以为自己的处理器还在。 */
    {
        uint32 k;

        for(k = 0u; k < ARKRTOS_IRQ_MAX; k++)
        {
            if((s_slots[k].fn != 0) && (k >= chip->base) &&
               (k < (chip->base + chip->lines)))
            {
                ARKRTOS_EXIT_CRITICAL(state);
                return ARKRTOS_IRQ_ERR_STATE;
            }
        }
    }

    s_chips[i] = 0;
    s_stats.chips--;
    s_stats.lines -= chip->lines;
    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

/* ============================================================
 * 三、线号账本
 * ============================================================ */

int32 arkrtos_irq_attach(uint32 irq, arkrtos_irq_fn fn, void *arg, const char *name)
{
    const arkrtos_irq_chip_t *chip;
    uint32 state;
    int32 rc;

    if(fn == 0)
    {
        return ARKRTOS_IRQ_ERR_PARAM;
    }
    if(irq >= ARKRTOS_IRQ_MAX)
    {
        return ARKRTOS_IRQ_ERR_RANGE;
    }

    state = ARKRTOS_ENTER_CRITICAL();
    chip = find_chip(irq);
    if(chip == 0)
    {
        /* 没有控制器就挂不上：这条线永远不会被投递，挂上去只会得到
         * "注册成功、处理器从不执行"的假绿。 */
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_NOCHIP;
    }
    if(s_slots[irq].fn != 0)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_EXIST;
    }

    s_slots[irq].fn = fn;
    s_slots[irq].arg = arg;
    s_slots[irq].name = (name != 0) ? name : s_no_name;
    s_slots[irq].masked = 0u;
    s_stats.attached++;

    /* 挂上即上使能（Linux request_irq → irq_startup 同口径）。放在临界区里：
     * 若控制器使能后立刻有中断进来，此时账本已经写好。 */
    rc = chip->set_enabled(irq, 1);
    if(rc < 0)
    {
        /* 控制器拒绝使能：把账本回卷，别留下"挂着但没开"的线。 */
        s_slots[irq].fn = 0;
        s_slots[irq].arg = 0;
        s_slots[irq].name = 0;
        s_slots[irq].masked = 0u;
        s_stats.attached--;
        s_stats.enable_fail++;
        ARKRTOS_EXIT_CRITICAL(state);
        return rc;
    }

    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

int32 arkrtos_irq_detach(uint32 irq)
{
    const arkrtos_irq_chip_t *chip;
    uint32 state;

    if(irq >= ARKRTOS_IRQ_MAX)
    {
        return ARKRTOS_IRQ_ERR_RANGE;
    }

    state = ARKRTOS_ENTER_CRITICAL();
    if(s_slots[irq].fn == 0)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_STATE;
    }

    /* 先关线：detach 之后这条线在硬件上也必须是关的，否则下一次投递会
     * 走进"没有处理器"的分支，只剩 spurious 计数能看出来。 */
    chip = find_chip(irq);
    if(chip != 0)
    {
        if(chip->set_enabled(irq, 0) < 0)
        {
            s_stats.enable_fail++;
        }
    }

    s_slots[irq].fn = 0;
    s_slots[irq].arg = 0;
    s_slots[irq].name = 0;
    s_slots[irq].masked = 0u;
    s_stats.attached--;
    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

int32 arkrtos_irq_disable(uint32 irq)
{
    const arkrtos_irq_chip_t *chip;
    uint32 state;

    if(irq >= ARKRTOS_IRQ_MAX)
    {
        return ARKRTOS_IRQ_ERR_RANGE;
    }

    state = ARKRTOS_ENTER_CRITICAL();
    if(s_slots[irq].fn == 0)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_STATE;
    }
    if(s_slots[irq].masked == 0xFFu)
    {
        /* 255 层屏蔽基本只能是调用方写错了；不静默回绕。 */
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_STATE;
    }

    s_slots[irq].masked++;
    if(s_slots[irq].masked == 1u)
    {
        chip = find_chip(irq);
        if((chip != 0) && (chip->set_enabled(irq, 0) < 0))
        {
            s_stats.enable_fail++;
        }
    }
    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

int32 arkrtos_irq_enable(uint32 irq)
{
    const arkrtos_irq_chip_t *chip;
    uint32 state;

    if(irq >= ARKRTOS_IRQ_MAX)
    {
        return ARKRTOS_IRQ_ERR_RANGE;
    }

    state = ARKRTOS_ENTER_CRITICAL();
    if(s_slots[irq].fn == 0)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_STATE;
    }
    if(s_slots[irq].masked == 0u)
    {
        /* enable 多于 disable：调用方记账错了。返回错误而不是加一，
         * 否则"忘了 disable"永远看不出来。 */
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_STATE;
    }

    s_slots[irq].masked--;
    if(s_slots[irq].masked == 0u)
    {
        chip = find_chip(irq);
        if((chip != 0) && (chip->set_enabled(irq, 1) < 0))
        {
            s_stats.enable_fail++;
        }
    }
    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

uint32 arkrtos_irq_attached(uint32 irq)
{
    uint32 state;
    uint32 r;

    if(irq >= ARKRTOS_IRQ_MAX)
    {
        return 0u;
    }
    state = ARKRTOS_ENTER_CRITICAL();
    r = (s_slots[irq].fn != 0) ? 1u : 0u;
    ARKRTOS_EXIT_CRITICAL(state);
    return r;
}

uint32 arkrtos_irq_is_masked(uint32 irq)
{
    uint32 state;
    uint32 r;

    if(irq >= ARKRTOS_IRQ_MAX)
    {
        return 0u;
    }
    state = ARKRTOS_ENTER_CRITICAL();
    r = (s_slots[irq].masked != 0u) ? 1u : 0u;
    ARKRTOS_EXIT_CRITICAL(state);
    return r;
}

const char *arkrtos_irq_name(uint32 irq)
{
    if(irq >= ARKRTOS_IRQ_MAX)
    {
        return 0;
    }
    return s_slots[irq].name;
}

/* ============================================================
 * 四、分发
 * ============================================================ */

int32 arkrtos_irq_dispatch(uint32 irq)
{
    const arkrtos_irq_chip_t *chip;
    arkrtos_irq_fn fn;
    void *arg;
    int32 rc;

    if(irq >= ARKRTOS_IRQ_MAX)
    {
        s_stats.bad_call++;
        return ARKRTOS_IRQ_ERR_RANGE;
    }

    /* 取账本时关中断：dispatch 自己就在关中断上下文里，但宿主用例与
     * 门禁会从任务上下文直接调它，两者要看到同一份快照。 */
    {
        uint32 state = ARKRTOS_ENTER_CRITICAL();

        chip = find_chip(irq);
        if(chip == 0)
        {
            s_stats.bad_call++;
            ARKRTOS_EXIT_CRITICAL(state);
            return ARKRTOS_IRQ_ERR_NOCHIP;
        }
        fn = s_slots[irq].fn;
        arg = s_slots[irq].arg;
        s_stats.dispatches++;
        ARKRTOS_EXIT_CRITICAL(state);
    }

    rc = ARKRTOS_IRQ_UNHANDLED;
    if(fn == 0)
    {
        /* 没人管：计数，但不早退 —— 下面还要应答。 */
        s_stats.unclaimed++;
    }
    else
    {
        /* 处理器**在开中断下**跑？不。dispatch 的调用点（port 异常入口）
         * 本来就处于关中断态，本函数不改这一状态：处理器里不得阻塞、
         * 不得睡眠，见头文件。 */
        int32 h = fn(irq, arg);

        if(h == 0)
        {
            s_stats.handled++;
            rc = ARKRTOS_IRQ_HANDLED;
        }
        else if(h < 0)
        {
            /* 处理器自己报错：既算"没认领"，也把错误码往上抛，别吞掉。 */
            s_stats.unclaimed++;
            rc = ARKRTOS_IRQ_ERR_PARAM;
        }
        else
        {
            s_stats.unclaimed++;
        }
    }

    /* 应答一律执行（无论认领与否）。顺序：处理器之后、返回之前。 */
    if(chip->ack != 0)
    {
        if(chip->ack(irq) < 0)
        {
            s_stats.enable_fail++;
        }
    }
    return rc;
}

/* ============================================================
 * 五、账本与复位
 * ============================================================ */

int32 arkrtos_irq_stats(arkrtos_irq_stats_t *out)
{
    uint32 state;

    if(out == 0)
    {
        return ARKRTOS_IRQ_ERR_PARAM;
    }
    state = ARKRTOS_ENTER_CRITICAL();
    *out = s_stats;
    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

uint32 arkrtos_irq_max(void)
{
    return (uint32)ARKRTOS_IRQ_MAX;
}

int32 arkrtos_irq_reset(void)
{
    uint32 state;
    uint32 i;

    state = ARKRTOS_ENTER_CRITICAL();
    if((s_stats.chips != 0u) || (slot_used() != 0u))
    {
        /* 带守卫：清空一半会让后面的用例看到上一个用例的残账。 */
        ARKRTOS_EXIT_CRITICAL(state);
        return ARKRTOS_IRQ_ERR_STATE;
    }
    for(i = 0u; i < ARKRTOS_IRQ_MAX; i++)
    {
        s_slots[i].fn = 0;
        s_slots[i].arg = 0;
        s_slots[i].name = 0;
        s_slots[i].masked = 0u;
    }
    for(i = 0u; i < ARKRTOS_IRQ_CHIP_MAX; i++)
    {
        s_chips[i] = 0;
    }
    s_stats.chips = 0u;
    s_stats.lines = 0u;
    s_stats.attached = 0u;
    s_stats.dispatches = 0u;
    s_stats.handled = 0u;
    s_stats.unclaimed = 0u;
    s_stats.bad_call = 0u;
    s_stats.enable_fail = 0u;
    ARKRTOS_EXIT_CRITICAL(state);
    return ARKRTOS_IRQ_OK;
}

/* ============================================================
 * 二、App 注册中断（SVC 0x24，ARKRTOS_USE_APP_IRQ）
 *
 * ISR 只置位 + post，绝不调用 App 处理器；一条内核服务任务被唤醒后，
 * 用 SEC-G08 的 upcall 通道在 App 的 PLV3 上下文里执行处理器。设计口径见
 * arkrtos_irq.h 的「App 注册中断」段与 docs/同步原语与令牌守恒.md §5.11。
 * ============================================================ */
#if (ARKRTOS_USE_APP_IRQ == 1)

#if defined(ARKRTOS_APP_IRQ_HOST_TEST)
/* 宿主用例在 PC 上验账本状态机：paging 与 SEC-G08 upcall 两条依赖由用例
 * 提供桩，这里只给原型，不拉进它们的实现。 */
uint32 arkrtos_paging_space_current(void);
int32  arkrtos_ushell_upcall_ready(uint32 space);
int32  arkrtos_ushell_upcall_call_raw(uint32 space, uint32 owner_task,
                                      int (*func)(int, void *arg),
                                      uint32 a0, uint32 a1, int32 *p_rc);
/* 与 arkrtos_ushell_upcall.h 一致的返回码（用例要按值断言）。 */
#define ARKRTOS_USHELL_UP_OK          (0)
#define ARKRTOS_USHELL_UP_ERR_BUSY    (-3)
#else
#include "arkrtos_ushell_upcall.h"
#include "arkrtos_mpu.h"
#endif
#include "arkrtos_sync.h"
#include "arkrtos_cfg.h"
#include "arkrtos_task.h"
#include "arkrtos_kernel_check.h"

/* 当前地址空间。宿主用例用桩给出（默认 7），真实构建读页表子系统。 */
static uint32 app_irq_cur_space(void)
{
#if (ARKRTOS_USE_PAGING == 1) || defined(ARKRTOS_APP_IRQ_HOST_TEST)
    return arkrtos_paging_space_current();
#else
    return 0u;
#endif
}

typedef struct {
    uint8   used;          /* 槽在用 */
    uint32  irq;           /* 线号 */
    uint32  space;         /* 注册者的地址空间 */
    uint32  owner_task;    /* 注册者的任务号（upcall 继承配额身份用） */
    int   (*handler)(int, void *);   /* App 侧处理器（PLV3 执行） */
    void   *arg;           /* 传给处理器的参数（App 窗口内 VA） */
    volatile uint32 pending;         /* ISR 置位，pump 清除 */
} app_irq_slot_t;

static app_irq_slot_t          s_app[ARKRTOS_APP_IRQ_MAX];
static arkrtos_app_irq_stats_t s_app_stats;
static int32                   s_app_sem = -1;
static uint32                  s_app_task_up = 0u;
static uint32                  s_app_stack[ARKRTOS_APP_IRQ_TASK_STACK_WORDS];

static app_irq_slot_t *app_slot_by_irq(uint32 irq)
{
    uint32 i;

    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        if((s_app[i].used != 0u) && (s_app[i].irq == irq))
        {
            return &s_app[i];
        }
    }
    return 0;
}

/* ISR：只置位 + post。arg = slot 索引 + 1（0 保留为“空”）。返回 0 = 认领。
 *
 * 合并语义就在这里：pending 已经是 1 说明上一次的投递还没被服务任务取走
 * （或正撞在 upcall busy 上），这一次不再 post，只计 coalesced —— 一条
 * 高频线不会在信号量里堆出一长串 wake，服务任务每次醒来只投递一次。 */
static int32 app_irq_isr(uint32 irq, void *arg)
{
    uint32 idx = (uint32)(unsigned long)arg;
    app_irq_slot_t *p;

    if((idx == 0u) || (idx > (uint32)ARKRTOS_APP_IRQ_MAX))
    {
        return 1;   /* 不是我们的（不该发生）：让 dispatch 记 unclaimed */
    }
    p = &s_app[idx - 1u];
    if((p->used == 0u) || (p->irq != irq))
    {
        return 1;
    }
    if(p->pending == 0u)
    {
        p->pending = 1u;
        s_app_stats.posts++;
        if(s_app_sem >= 0)
        {
            (void)arkrtos_sem_post_from_isr(s_app_sem);
        }
    }
    else
    {
        s_app_stats.coalesced++;
    }
    return 0;
}

/* 服务任务：等信号（或 IDLE_MS 到点防丢），把 pending 全部投递出去；撞上
 * upcall busy 的槽留到下一轮，隔 RETRY_MS 再试。 */
static void app_irq_service_task(void)
{
    for(;;)
    {
        (void)arkrtos_sem_wait_internal(s_app_sem, (int32)ARKRTOS_APP_IRQ_IDLE_MS);
        while(arkrtos_app_irq_pump() != 0u)
        {
            (void)arkrtos_sem_wait_internal(s_app_sem,
                                            (int32)ARKRTOS_APP_IRQ_RETRY_MS);
        }
    }
}

int32 arkrtos_app_irq_start(void)
{
    uint32 crit;
    int32  sem;
    int32  id;

    if(s_app_task_up != 0u)
    {
        return ARKRTOS_APP_IRQ_OK;
    }
    sem = arkrtos_sem_create_internal("app_irq", 0);
    if(sem < 0)
    {
        return ARKRTOS_APP_IRQ_ERR_PARAM;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    if(s_app_task_up != 0u)   /* 同一拍里另一个核已经建好：丢掉自己这份 */
    {
        ARKRTOS_EXIT_CRITICAL(crit);
        (void)arkrtos_sem_delete_internal(sem);
        return ARKRTOS_APP_IRQ_OK;
    }
    s_app_sem = sem;
    id = arkrtos_task_register(app_irq_service_task, s_app_stack,
                               (uint32)sizeof(s_app_stack),
                               (uint8)ARKRTOS_APP_IRQ_TASK_PRIORITY, 0u);
    if(id <= 0)
    {
        s_app_sem = -1;
        ARKRTOS_EXIT_CRITICAL(crit);
        (void)arkrtos_sem_delete_internal(sem);
        return ARKRTOS_APP_IRQ_ERR_PARAM;
    }
    s_app_task_up = 1u;
    ARKRTOS_EXIT_CRITICAL(crit);
    return ARKRTOS_APP_IRQ_OK;
}

int32 arkrtos_app_irq_register_internal(uint32 irq, int (*handler)(int, void *arg),
                                        void *arg, uint32 plv)
{
    app_irq_slot_t *p;
    uint32 i;
    uint32 free_idx = (uint32)ARKRTOS_APP_IRQ_MAX;
    uint32 space;
    uint32 crit;
    int32  rc;

    if(handler == 0)
    {
        return ARKRTOS_APP_IRQ_ERR_PARAM;
    }
    /* PLV3 是硬证据：内核任务 / 驱动不该走这条 ABI（它们直接 attach）。 */
    if(plv != 3u)
    {
        return ARKRTOS_APP_IRQ_ERR_PERM;
    }
    if(irq >= arkrtos_irq_max())
    {
        return ARKRTOS_APP_IRQ_ERR_RANGE;
    }
    space = app_irq_cur_space();
    if(arkrtos_ushell_upcall_ready(space) != 1)
    {
        return ARKRTOS_APP_IRQ_ERR_NOAREA;
    }
    /* 处理器必须落在调用者自己的代码窗口内：否则等于让内核在 PLV3 里跳到
     * 任意地址（内核 Flash / 别的 App 的槽位）。 */
    if(arkrtos_kernel_user_code_own_ok((const void *)handler) == 0u)
    {
        return ARKRTOS_APP_IRQ_ERR_PERM;
    }
    if(arkrtos_app_irq_start() != ARKRTOS_APP_IRQ_OK)
    {
        return ARKRTOS_APP_IRQ_ERR_PARAM;
    }

    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        if(s_app[i].used == 0u)
        {
            if(free_idx == (uint32)ARKRTOS_APP_IRQ_MAX)
            {
                free_idx = i;
            }
        }
        else if(s_app[i].irq == irq)
        {
            ARKRTOS_EXIT_CRITICAL(crit);
            return ARKRTOS_APP_IRQ_ERR_BUSY;
        }
        else
        {
            /* 别的线，继续 */
        }
    }
    if(free_idx == (uint32)ARKRTOS_APP_IRQ_MAX)
    {
        ARKRTOS_EXIT_CRITICAL(crit);
        return ARKRTOS_APP_IRQ_ERR_NOSLOT;
    }
    p = &s_app[free_idx];
    p->used       = 1u;
    p->irq        = irq;
    p->space      = space;
    p->owner_task = (uint32)arkrtos_current_task_id;
    p->handler    = handler;
    p->arg        = arg;
    p->pending    = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);

    rc = arkrtos_irq_attach(irq, app_irq_isr,
                            (void *)(unsigned long)(free_idx + 1u), "app");
    if(rc != ARKRTOS_IRQ_OK)
    {
        crit = ARKRTOS_ENTER_CRITICAL();
        p->used = 0u;
        ARKRTOS_EXIT_CRITICAL(crit);
        return (rc == ARKRTOS_IRQ_ERR_EXIST) ? ARKRTOS_APP_IRQ_ERR_BUSY
                                             : ARKRTOS_APP_IRQ_ERR_RANGE;
    }

    crit = ARKRTOS_ENTER_CRITICAL();
    s_app_stats.slots++;
    s_app_stats.registered++;
    ARKRTOS_EXIT_CRITICAL(crit);
    return ARKRTOS_APP_IRQ_OK;
}

int32 arkrtos_app_irq_unregister(uint32 irq)
{
    app_irq_slot_t *p;
    uint32 space;
    uint32 crit;

    space = app_irq_cur_space();
    crit = ARKRTOS_ENTER_CRITICAL();
    p = app_slot_by_irq(irq);
    if(p == 0)
    {
        ARKRTOS_EXIT_CRITICAL(crit);
        return ARKRTOS_APP_IRQ_ERR_RANGE;
    }
    if(p->space != space)
    {
        ARKRTOS_EXIT_CRITICAL(crit);
        return ARKRTOS_APP_IRQ_ERR_PERM;
    }
    p->used = 0u;
    p->pending = 0u;
    s_app_stats.slots--;
    ARKRTOS_EXIT_CRITICAL(crit);

    (void)arkrtos_irq_detach(irq);
    return ARKRTOS_APP_IRQ_OK;
}

uint32 arkrtos_app_irq_owner(uint32 irq)
{
    uint32 crit;
    uint32 r;
    app_irq_slot_t *p;

    crit = ARKRTOS_ENTER_CRITICAL();
    p = app_slot_by_irq(irq);
    r = (p != 0) ? p->space : 0xFFFFFFFFu;
    ARKRTOS_EXIT_CRITICAL(crit);
    return r;
}

int32 arkrtos_app_irq_stats_get(arkrtos_app_irq_stats_t *out)
{
    uint32 crit;

    if(out == 0)
    {
        return ARKRTOS_APP_IRQ_ERR_PARAM;
    }
    crit = ARKRTOS_ENTER_CRITICAL();
    *out = s_app_stats;
    ARKRTOS_EXIT_CRITICAL(crit);
    return ARKRTOS_APP_IRQ_OK;
}

void arkrtos_app_irq_release_space(uint32 space)
{
    uint32 i;

    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        uint32 irq = 0u;
        uint32 hit = 0u;
        uint32 crit = ARKRTOS_ENTER_CRITICAL();

        if((s_app[i].used != 0u) && (s_app[i].space == space))
        {
            irq = s_app[i].irq;
            s_app[i].used = 0u;
            s_app[i].pending = 0u;
            s_app_stats.slots--;
            hit = 1u;
        }
        ARKRTOS_EXIT_CRITICAL(crit);
        if(hit != 0u)
        {
            (void)arkrtos_irq_detach(irq);
        }
    }
}

uint32 arkrtos_app_irq_pump(void)
{
    uint32 i;
    uint32 retry = 0u;

    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        app_irq_slot_t job;
        uint32 crit;
        int32  rc;
        int32  hret = 0;
        int32  delivered = 0;
        int32  coalesced = 0;
        int32  errored = 0;

        crit = ARKRTOS_ENTER_CRITICAL();
        if((s_app[i].used == 0u) || (s_app[i].pending == 0u))
        {
            ARKRTOS_EXIT_CRITICAL(crit);
            continue;
        }
        job = s_app[i];
        s_app[i].pending = 0u;
        ARKRTOS_EXIT_CRITICAL(crit);

        /* 在 App 的 PLV3 上下文里跑处理器：a0 = 线号，a1 = 设备参数。 */
        rc = arkrtos_ushell_upcall_call_raw(job.space, job.owner_task,
                                            job.handler,
                                            (uint32)job.irq,
                                            (uint32)(unsigned long)job.arg,
                                            &hret);
        if(rc == ARKRTOS_USHELL_UP_OK)
        {
            delivered = 1;
        }
        else if(rc == ARKRTOS_USHELL_UP_ERR_BUSY)
        {
            /* 同一空间已有 upcall 在跑：把 pending 置回，下一轮再来（这期间
             * 再来中断只会让 ISR 记一次 coalesce，不会丢）。 */
            crit = ARKRTOS_ENTER_CRITICAL();
            if(s_app[i].used != 0u)
            {
                s_app[i].pending = 1u;
            }
            coalesced = 1;
            ARKRTOS_EXIT_CRITICAL(crit);
            retry = 1u;
        }
        else
        {
            errored = 1;
        }

        crit = ARKRTOS_ENTER_CRITICAL();
        s_app_stats.delivered += (uint32)delivered;
        s_app_stats.coalesced += (uint32)coalesced;
        s_app_stats.errors    += (uint32)errored;
        ARKRTOS_EXIT_CRITICAL(crit);
    }
    return retry;
}

int32 arkrtos_app_irq_reset(void)
{
    uint32 i;
    uint32 crit;

    crit = ARKRTOS_ENTER_CRITICAL();
    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        if(s_app[i].used != 0u)
        {
            ARKRTOS_EXIT_CRITICAL(crit);
            return ARKRTOS_IRQ_ERR_STATE;
        }
    }
    for(i = 0u; i < (uint32)ARKRTOS_APP_IRQ_MAX; i++)
    {
        s_app[i].pending = 0u;
    }
    s_app_stats.slots      = 0u;
    s_app_stats.registered = 0u;
    s_app_stats.posts      = 0u;
    s_app_stats.delivered  = 0u;
    s_app_stats.coalesced  = 0u;
    s_app_stats.errors     = 0u;
    ARKRTOS_EXIT_CRITICAL(crit);
    return ARKRTOS_IRQ_OK;
}

#endif /* ARKRTOS_USE_APP_IRQ */

#else /* ARKRTOS_USE_IRQ == 0 */

/* 关档：空 TU。头文件里的类型仍然可用（驱动可以声明函数指针），但没有任何
 * 符号被定义 —— nm 查不到，镜像逐字节不变。 */
typedef int arkrtos_irq_off_guard_t;

#endif /* ARKRTOS_USE_IRQ */
