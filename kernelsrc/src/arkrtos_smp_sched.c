/**
* @file arkrtos_smp_sched.c
* @brief 调度分核（AMP）实现：每核运行队列 + 显式迁移 + 次核切换
* @details 五件事，按调用者分：
*            - CPU0 任务侧：arkrtos_smp_sched_task_to / _task_back（迁移）；
*            - CPU0 节拍侧：arkrtos_smp_sched_poll（收回归还的任务）；
*            - 次核启动侧：arkrtos_smp_sched_enter（起本核节拍，等第一拍）；
*            - 次核异常侧：arkrtos_smp_sched_switch（保存帧、选下一个、返回帧）；
*            - CPU0 一致性侧：arkrtos_smp_sched_owned_by_other（自检跳过）。
*
*          **全局调度器一行不改**：本文件只碰两样共享东西——任务表里的
*          stack_ptr（迁出去的任务归次核独占，CPU0 不碰）与任务归属。
*          任务从次核回到 CPU0 走的是 arkrtos_ready_add()，与普通唤醒同一条路。
*
*          **锁**：每核一把自旋锁（arkrtos_spinlock_t），保护该核的运行队列
*          与两头登记（s_handoff / s_back）。次核在异常里持锁时 CPU0 若正好
*          在 poll，会自旋等一会儿——临界区只有几条数组操作，不关中断、
*          不调用任何可能阻塞的东西。
*
*          **为什么迁移只接受 READY**：RUNNING 任务要把帧让出来才能搬走，
*          这需要在源核的切换点插入逻辑，语义与验证量都远超一次交付；
*          WAIT/DELAY 任务的等待语义挂在全局结构上，搬走就是错的。宁可
*          明确返回 -3，也不做"搬过去看起来能跑"。
*
* @note 开关默认 0：关档下本文件是一个空翻译单元，不产生任何符号与代码。
*/

#include "arkrtos_smp_sched.h"

#if (ARKRTOS_USE_SMP_SCHED == 1)

#include "arkrtos_cfg.h"
#include "arkrtos_task.h"
#include "arkrtos_hal.h"
#include "arkrtos_spin.h"

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/* 对称档：次核不再维护自己的小队列，而是和 CPU0 共用全局就绪集；本模块
 * 里与"每核队列"有关的四段在对称档换成"交给全局调度器"的实现。 */
#include "arkrtos_smp_symmetric.h"
#endif

#if (ARKRTOS_USE_LINUX_ABI == 1)
/* 次核节拍抢占的 rseq 中止点要问「被打断的是不是用户态」，用的是端口 HAL
 * （arkrtos_port_svc_caller_plv，声明在 ushell upcall 契约里）与 ABI 侧的
 * rseq 修正入口。关档时两处调用点整段不编。 */
#include "arkrtos_ushell_upcall.h"
#include "arkrtos_linux_abi.h"
#endif

/* R3：次核切到用户任务时，「窗口」与「特权级」两件事都要在**次核自己**
 * 上落地。只有分页与特权级同时开着的镜像才有这条路；其余组合下这一段
 * 整段不编（默认档一个符号都不多）。 */
#if ((ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_PRIV == 1))
#define ARK_SMP_WIN     1
#include "arkrtos_mpu.h"
#else
#define ARK_SMP_WIN     0
#endif

/* 次核「恢复现场前」的临时内核栈。C 侧 prepare 要用栈，而此刻 sp 还指向
 * 被打断任务的栈（可能就在旧窗口里），不能就地用。每核一块，两核同时
 * 进 prepare 也不会互相踩。 */
#ifndef ARKRTOS_SMP_TRAP_STACK_SIZE
#define ARKRTOS_SMP_TRAP_STACK_SIZE   4096
#endif

/* ============================================================
 * 每核状态
 * ============================================================ */

/* 本核当前运行的任务下标，NIL = 空闲 */
static int32  s_cur[ARKRTOS_CPU_NUM];

/* 本核空闲帧（第一次节拍把空闲上下文的帧存在这里，切回 idle 时用它） */
static uint32 s_idle_sp[ARKRTOS_CPU_NUM];

/* 本核时间片计数：>0 时同一任务可以继续跑 */
static uint32 s_slice[ARKRTOS_CPU_NUM];

/* 本核节拍计数（与全局 arkrtos_kernel_tick 是两回事） */
static uint32 s_tick[ARKRTOS_CPU_NUM];

/* 本核读数：切换次数 / 迁入 / 迁出 */
static uint32 s_switch_cnt[ARKRTOS_CPU_NUM];

/* 因「帧在 trap 栈上（嵌套异常）」而跳过换人的次数。正常应恒为 0；
 * 非零说明有异常路径在异常内部要求换人，值得查（见 sms_sym_switch 的防御）。 */
static uint32 s_nested_skips[ARKRTOS_CPU_NUM];
static uint32 s_mig_in[ARKRTOS_CPU_NUM];
static uint32 s_mig_out[ARKRTOS_CPU_NUM];

/* 每核 prepare 用的临时内核栈（见文件头上面的说明）。放 .bss，不占镜像。 */
/* 16 字节对齐：psABI 要求调用 C 之前 sp 16 字节对齐（FPU/LSX 的存取
 * 会对齐检查），数组默认只保证 8 字节。 */
unsigned long arkrtos_smp_trap_stacks[ARKRTOS_CPU_NUM]
                                     [ARKRTOS_SMP_TRAP_STACK_SIZE / sizeof(unsigned long)]
                                     __attribute__((aligned(16)));

/**
* @brief 本核静态 trap 栈的地址区间（含头不含尾）
* @details 次核异常入口与调度器用它回答一个问题：**这个帧指针是不是落在
*          trap 栈上**。落在上面只有一个解释——这次异常打断的是上一次异常的
*          处理程序（嵌套异常），此时帧不能当成任务上下文保存/恢复，栈也要
*          接着被打断的那一段往下用（见 arkrtos_context.S 次核入口）。
*/
uint32 arkrtos_smp_trap_stack_base(void)
{
    return (uint32)(unsigned long)arkrtos_smp_trap_stacks;
}

uint32 arkrtos_smp_trap_stack_end(void)
{
    return (uint32)(unsigned long)arkrtos_smp_trap_stacks +
           (uint32)((uint32)ARKRTOS_CPU_NUM * (uint32)ARKRTOS_SMP_TRAP_STACK_SIZE);
}

#if (ARK_SMP_WIN == 1)
/* 次核当前装着哪个空间的窗口（0xFFFFFFFF = 还没装过 / 装失败过）。
 * 与引导核的 s_pg_app_space 是两回事：那是引导核的视图，这个是次核的。 */
static uint32 s_win_space[ARKRTOS_CPU_NUM];

/* 读数：装成功的次数 / 最近一次的返回码 */
static uint32 s_win_installs[ARKRTOS_CPU_NUM];
static int32  s_win_rc[ARKRTOS_CPU_NUM];

/* 本次切换留给恢复路径的两件事（0xFFFFFFFF / 0xFF = 没有）。
 * 之所以不就地做：此刻 sp 还在被打断任务的栈上，而这两件事都要求
 * **新窗口已经装上**之后才作用于新帧。 */
static uint32 s_pend_space[ARKRTOS_CPU_NUM];
static uint8  s_pend_priv[ARKRTOS_CPU_NUM];
#endif

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/* 对称档读数：次核**真的**把某个非特权（PLV3）任务切上来过几次。
 * 只数「换帧成功且目标是用户任务」的那一次，不数尝试：这是 QEMU 夹具
 * 判断"用户任务确实在次核上跑起来了"的唯一硬证据（`[sym]` 行）。
 * 计数放 .bss，关档不编译。 */
static uint32 s_user_in[ARKRTOS_CPU_NUM];
#endif

/* 本核运行队列（数组当 FIFO，长度上限就是任务表大小） */
static uint8  s_q[ARKRTOS_CPU_NUM][ARKRTOS_TASK_MAX_NUM];
static uint8  s_qn[ARKRTOS_CPU_NUM];

/* 任务归属：0 = CPU0（默认），x = 归次核 x。
 * 不用 TCB 里的字段：TCB 是布局敏感结构，加一个字段会让默认关档的
 * 结构尺寸也变，与"关档逐位不变"的承诺冲突。 */
static uint8  s_owner[ARKRTOS_TASK_MAX_NUM];

/* 交接登记：CPU0 → 次核（要归还的任务下标），与 次核 → CPU0（已归还） */
static int32  s_handoff[ARKRTOS_CPU_NUM];
static int32  s_back[ARKRTOS_CPU_NUM];

/* 每核一把锁：保护本核队列与两头的登记 */
static arkrtos_spinlock_t s_lock[ARKRTOS_CPU_NUM];

static uint8 s_inited = 0u;
#if (ARKRTOS_USE_SMP_BALANCE == 1)
/* 候选表：任务下标（0 起）的定长数组，-1 = 空槽。 */
static int32  s_auto[ARKRTOS_SMP_BALANCE_MAX];
static uint32 s_auto_n = 0u;

/* 策略读数：自动迁出 / 自动要回 / 次核空闲但无可迁候选 / 本策略节拍数 */
static uint32 s_bal_out  = 0u;
static uint32 s_bal_back = 0u;
static uint32 s_bal_idle = 0u;
static uint32 s_bal_tick = 0u;
#endif


/* ============================================================
 * 内部工具（调用方必须已持本核锁）
 * ============================================================ */

static void sms_lazy_init(void)
{
    uint32 i;

    if(s_inited != 0u)
    {
        return;
    }

    for(i = 0u; i < (uint32)ARKRTOS_CPU_NUM; i++)
    {
        s_cur[i]        = ARKRTOS_SMP_SCHED_NIL;
        s_idle_sp[i]    = 0u;
        s_slice[i]      = (uint32)ARKRTOS_TIME_SLICE_TICKS;
        s_tick[i]         = 0u;
        s_switch_cnt[i]   = 0u;
        s_nested_skips[i] = 0u;
        s_mig_in[i]     = 0u;
        s_mig_out[i]    = 0u;
#if (ARK_SMP_WIN == 1)
        s_win_space[i]    = 0xFFFFFFFFu;
        s_win_installs[i] = 0u;
        s_win_rc[i]       = 0;
        s_pend_space[i]   = 0xFFFFFFFFu;
        s_pend_priv[i]    = 0xFFu;
#endif
        s_qn[i]         = 0u;
        s_handoff[i]    = ARKRTOS_SMP_SCHED_NIL;
        s_back[i]       = ARKRTOS_SMP_SCHED_NIL;
        arkrtos_spin_init(&s_lock[i]);
    }
    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        s_owner[i] = 0u;
    }
#if (ARKRTOS_USE_SMP_BALANCE == 1)
    for(i = 0u; i < (uint32)ARKRTOS_SMP_BALANCE_MAX; i++)
    {
        s_auto[i] = -1;
    }
    s_auto_n   = 0u;
    s_bal_out  = 0u;
    s_bal_back = 0u;
    s_bal_idle = 0u;
    s_bal_tick = 0u;
#endif
    s_inited = 1u;
}

#if (ARKRTOS_USE_SMP_SYMMETRIC == 0)
static int32 sms_q_find(uint32 cpu, int32 task_idx)
{
    uint8 i;

    for(i = 0u; i < s_qn[cpu]; i++)
    {
        if((int32)s_q[cpu][i] == task_idx)
        {
            return (int32)i;
        }
    }
    return -1;
}

static void sms_q_remove_at(uint32 cpu, uint32 pos)
{
    uint32 i;

    for(i = pos; (i + 1u) < (uint32)s_qn[cpu]; i++)
    {
        s_q[cpu][i] = s_q[cpu][i + 1u];
    }
    if(s_qn[cpu] > 0u)
    {
        s_qn[cpu]--;
    }
}
#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 0 */

static int32 sms_q_push(uint32 cpu, int32 task_idx)
{
    if((uint32)s_qn[cpu] >= (uint32)ARKRTOS_TASK_MAX_NUM)
    {
        return -1;
    }
    s_q[cpu][s_qn[cpu]] = (uint8)task_idx;
    s_qn[cpu]++;
    return 0;
}

#if (ARKRTOS_USE_SMP_SYMMETRIC == 0)
/* 取本核队列里优先级最高的任务（数值最小者；同优先级取队首 = FIFO 轮转） */
static int32 sms_pick(uint32 cpu)
{
    uint8 i;
    uint8 best_prio = 255u;
    int32 best      = ARKRTOS_SMP_SCHED_NIL;

    for(i = 0u; i < s_qn[cpu]; i++)
    {
        int32 idx = (int32)s_q[cpu][i];

        if((idx < 0) || (idx >= arkrtos_task_count))
        {
            continue;                     /* 防御：坏下标不许进调度决策 */
        }
        if(arkrtos_task_table[idx].priority < best_prio)
        {
            best_prio = arkrtos_task_table[idx].priority;
            best      = idx;
        }
    }
    return best;
}

/* 把任务从本核队列摘掉（若在），并置回 CPU0 归属、登记归还 */
static void sms_release_locked(uint32 cpu, int32 idx)
{
    int32 pos = sms_q_find(cpu, idx);

    if(pos >= 0)
    {
        sms_q_remove_at(cpu, (uint32)pos);
    }
    s_owner[idx] = 0u;
    s_back[cpu]  = idx;                   /* 每核同时只登记一个归还者 */
    s_mig_out[cpu]++;
}
#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 0 */

/* ============================================================
 * 次核启动
 * ============================================================ */

void arkrtos_smp_sched_enter(uint32 cpu)
{
    sms_lazy_init();

    if((cpu == 0u) || (cpu >= (uint32)ARKRTOS_CPU_NUM))
    {
        /* 核号非法：什么都不调度，空转。与 arkrtos_smp_secondary_main 的
         * 越界处理同一取向——宁可停在那里，也不要替别人跑任务。 */
        for(;;)
        {
            arkrtos_port_wfi();
        }
    }

    s_cur[cpu]   = ARKRTOS_SMP_SCHED_NIL;
    s_slice[cpu] = (uint32)ARKRTOS_TIME_SLICE_TICKS;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：本核此刻还没跑任何任务（编码 0 = 没跑，见 set_running 的
     * 约定）。等到第一拍选到任务，sched_activate 会把本核运行登记写成它。 */
    arkrtos_smp_sym_set_running(cpu, -1);
#endif

    /* 本核节拍：TCFG/TVAL 与 ECFG.LIE[11] 都是每核的，互不影响。
     * 全局 arkrtos_kernel_tick 只由 CPU0 推进，这里起的是"次核自己的表"。 */
    arkrtos_port_start_timer((uint32)ARKRTOS_TICK_PERIOD_US);
    arkrtos_port_enable_irq();

    for(;;)
    {
        arkrtos_port_wfi();
    }
}

/* ============================================================
 * CPU0 侧：迁移与回收
 * ============================================================ */

int32 arkrtos_smp_sched_task_to(int32 task_id, uint32 cpu)
{
    int32 idx;
    int32 rc;

    sms_lazy_init();

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：没有"每核小队列"这回事，显式迁移改写成亲和性设定——把任务
     * 钉在目标核上，由目标核自己的下一次调度决策接手。返回码与 AMP 档保持
     * 同一套含义（-1 参数非法 / -2 目标核是 0），调用方无需分支。 */
    if(cpu == 0u)
    {
        return -2;
    }
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return -1;
    }
    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    if((task_id - 1) >= arkrtos_task_count)
    {
        return -1;
    }
    return (arkrtos_smp_sym_set_affinity(task_id - 1, (uint32)1u << cpu) == 0) ? 0 : -1;
#endif

    if(cpu == 0u)
    {
        return -2;                        /* 回 CPU0 走 _task_back */
    }
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return -1;
    }
    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }

    idx = task_id - 1;
    if(idx >= arkrtos_task_count)
    {
        return -1;
    }
    if(arkrtos_task_table[idx].status != ARKRTOS_TASK_READY)
    {
        return -3;
    }
    if(s_owner[idx] != 0u)
    {
        return -4;
    }
    if(idx == (arkrtos_current_task_id - 1))
    {
        /* 正在 CPU0 上跑的任务不能迁：本内核的约定是"运行中的任务仍挂在
         * 就绪链上"（阻塞类接口都是先 ready_del 自己），所以它同时满足
         * READY + 在就绪链 + 未迁出。真迁过去就是两核共用一份栈，必然
         * 毁栈。让调用方等它阻塞或让出后再来。 */
        return -6;
    }

    arkrtos_ready_del(idx);               /* 先摘 CPU0 就绪链，再交出归属 */
    arkrtos_delay_disarm(idx);            /* 幂等；READY 任务本来就不在延时链上 */

    arkrtos_spin_lock(&s_lock[cpu]);
    rc = sms_q_push(cpu, idx);
    if(rc == 0)
    {
        s_owner[idx] = (uint8)cpu;
        s_mig_in[cpu]++;
    }
    arkrtos_spin_unlock(&s_lock[cpu]);

    if(rc != 0)
    {
        /* 队列满：把任务挂回 CPU0 就绪链，不能让它凭空消失。 */
        arkrtos_ready_add(idx);
        return -5;
    }

    return 0;
}

int32 arkrtos_smp_sched_task_back(int32 task_id)
{
    int32 idx;
    uint32 cpu;

    sms_lazy_init();

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：把亲和性收回 CPU0。幂等——同一个任务重复要回没有副作用。 */
    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    if((task_id - 1) >= arkrtos_task_count)
    {
        return -1;
    }
    return (arkrtos_smp_sym_set_affinity(task_id - 1, 1u) == 0) ? 0 : -1;
#endif

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    idx = task_id - 1;
    if(idx >= arkrtos_task_count)
    {
        return -1;
    }

    cpu = (uint32)s_owner[idx];
    if(cpu == 0u)
    {
        return -4;
    }

    arkrtos_spin_lock(&s_lock[cpu]);
    s_handoff[cpu] = idx;                 /* 幂等：重复登记同一个任务没有副作用 */
    arkrtos_spin_unlock(&s_lock[cpu]);

    return 0;
}

#if (ARKRTOS_USE_SMP_BALANCE == 1)
/* ============================================================
 * 自动负载均衡（AMP 策略层）
 * @details 两条规则，都只在 CPU0 的节拍里做判断，都不改全局调度器：
 *          1) 某个次核空闲（队列空、且没在跑任务），而 CPU0 手上还有
 *             两个以上就绪任务时，把候选表里第一个 READY 候选迁过去。
 *             "两个以上"是有意的：迁完 CPU0 至少还留一个，不出现
 *             为了填次核把 CPU0 自己饿成 idle。
 *          2) CPU0 一件就绪任务都没有、而某个次核排了两个以上任务时，
 *             要回一个（迁回由 CPU0 每拍 poll 收走，语义与显式迁移
 *             完全相同）。
 *          两条都要求候选表登记：没登记的任务一概不动。
 *
 *          **这不是对称调度**：次核仍然不许发 SVC、不许调内核 API。
 *          自动迁移一个会发 SVC 的任务会让它当场致命停机，所以候选
 *          只能由调用方显式登记，本模块不猜。
 * ============================================================ */

static int32 sms_auto_find(int32 task_idx)
{
    uint32 i;

    for(i = 0u; i < (uint32)ARKRTOS_SMP_BALANCE_MAX; i++)
    {
        if(s_auto[i] == task_idx)
        {
            return (int32)i;
        }
    }
    return -1;
}

int32 arkrtos_smp_sched_auto_add(int32 task_id)
{
    uint32 i;
    int32  idx;

    sms_lazy_init();

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    idx = task_id - 1;
    if(idx >= arkrtos_task_count)
    {
        return -1;
    }
    if(sms_auto_find(idx) >= 0)
    {
        return -3;
    }

    for(i = 0u; i < (uint32)ARKRTOS_SMP_BALANCE_MAX; i++)
    {
        if(s_auto[i] < 0)
        {
            s_auto[i] = idx;
            s_auto_n++;
            return 0;
        }
    }
    return -2;
}

int32 arkrtos_smp_sched_auto_del(int32 task_id)
{
    uint32 i;
    int32  idx;

    sms_lazy_init();

    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    idx = task_id - 1;
    for(i = 0u; i < (uint32)ARKRTOS_SMP_BALANCE_MAX; i++)
    {
        if(s_auto[i] == idx)
        {
            s_auto[i] = -1;
            s_auto_n--;
            return 0;
        }
    }
    return -4;
}

uint32 arkrtos_smp_sched_auto_count(void)
{
    return s_auto_n;
}

/**
* @brief 策略主体：在 CPU0 的节拍里跑一次
* @return 本次自动迁出的任务数
* @note 只在 CPU0 调用；它读 CPU0 的就绪集、改次核队列，两者都已有锁。
*/
static int32 sms_balance_step(void)
{
    uint32 cpu;
    int32  moved = 0;
    uint32 ready;

    s_bal_tick++;

    ready = arkrtos_sched_ready_count();

    for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        uint32 i;
        int32  target = -1;

        /* 规则 1：次核空闲 + CPU0 有两个以上就绪任务 => 迁一个过去 */
        if((s_qn[cpu] == 0u) && (s_cur[cpu] == ARKRTOS_SMP_SCHED_NIL) &&
           (ready >= 2u))
        {
            for(i = 0u; i < (uint32)ARKRTOS_SMP_BALANCE_MAX; i++)
            {
                int32 idx = s_auto[i];

                if(idx < 0)
                {
                    continue;
                }
                if((s_owner[idx] != 0u) ||
                   (idx == (arkrtos_current_task_id - 1)) ||
                   (arkrtos_task_table[idx].status != ARKRTOS_TASK_READY) ||
                   (arkrtos_ready_contains(idx) == 0u))
                {
                    continue;
                }
                target = idx;
                break;
            }

            if(target >= 0)
            {
                if(arkrtos_smp_sched_task_to(target + 1, cpu) == 0)
                {
                    s_bal_out++;
                    moved++;
                    ready--;
                }
            }
            else
            {
                s_bal_idle++;
            }
            continue;
        }

        /* 规则 2：CPU0 没有就绪任务、次核排了两个以上 => 要回一个 */
        if((ready == 0u) && (s_qn[cpu] >= 2u))
        {
            int32 pending = -1;

            for(i = (uint32)s_qn[cpu]; i > 0u; i--)
            {
                int32 idx = (int32)s_q[cpu][i - 1u];

                if((idx >= 0) && (sms_auto_find(idx) >= 0))
                {
                    pending = idx;
                    break;
                }
            }

            if((pending >= 0) &&
               (arkrtos_smp_sched_task_back(pending + 1) == 0))
            {
                s_bal_back++;
                ready++;
            }
        }
    }

    return moved;
}

int32 arkrtos_smp_sched_balance_stat(uint32 *out)
{
    if(out == 0)
    {
        return -1;
    }
    out[0] = s_bal_out;
    out[1] = s_bal_back;
    out[2] = s_bal_idle;
    out[3] = s_bal_tick;
    return 0;
}
#endif /* ARKRTOS_USE_SMP_BALANCE == 1 */

void arkrtos_smp_sched_poll(void)
{
    uint32 cpu;

    if(s_inited == 0u)
    {
        return;
    }

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档没有"交还请求"这回事：任务本来就在全局就绪集里，迁移靠亲和性
     * 掩码表达，由各核自己的调度决策直接生效。这里没有任何东西要回收。 */
    return;
#endif

    for(cpu = 1u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        int32 idx;

        if(s_back[cpu] == ARKRTOS_SMP_SCHED_NIL)
        {
            continue;
        }

        arkrtos_spin_lock(&s_lock[cpu]);
        idx = s_back[cpu];
        s_back[cpu] = ARKRTOS_SMP_SCHED_NIL;
        if((idx >= 0) && (idx < (int32)ARKRTOS_TASK_MAX_NUM))
        {
            s_owner[idx] = 0u;
        }
        arkrtos_spin_unlock(&s_lock[cpu]);

        if((idx >= 0) && (idx < arkrtos_task_count) &&
           (arkrtos_task_table[idx].status == ARKRTOS_TASK_READY))
        {
            arkrtos_ready_add(idx);
        }
    }
#if (ARKRTOS_USE_SMP_BALANCE == 1)
    (void)sms_balance_step();
#endif
}

/* ============================================================
 * 次核侧：节拍与切换
 * ============================================================ */

void arkrtos_smp_sched_tick(uint32 cpu)
{
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return;
    }

    s_tick[cpu]++;

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：时间片轮转也要在本核做。全局节拍只由 CPU0 推进，CPU0 的
     * tick 只轮转 CPU0 的当前任务；本核跑着的那一个若不在本核轮转，同
     * 优先级的两个任务在次核上就会永远一方饿死。这里只碰"本核当前任务"
     * 这一条链，与 CPU0 对 CPU0 自己做的完全同形。 */
    #if (ARKRTOS_TIME_SLICE_TICKS > 0)
    {
        int32 cur = arkrtos_current_task_id_cpu[cpu];

        if(cur > 0)
        {
            arkrtos_task_t *p_cur = &arkrtos_task_table[cur - 1];

            p_cur->slice_tick--;
            if(p_cur->slice_tick <= 0)
            {
                p_cur->slice_tick = (int32)ARKRTOS_TIME_SLICE_TICKS;
                arkrtos_ready_rotate(cur - 1);
            }
        }
    }
    #endif
#endif
}

#if (ARK_SMP_WIN == 1)
/* ---- 第 4 段的前置：记下「恢复现场前要做的两件事」 ----------------
 * 只写本核字段（本核自己的切换路径在跑），不需要跨核锁。
 *  - 目标是用户任务：窗口按它绑定的空间装；PPLV=3；
 *  - 目标是内核任务或 idle：不动窗口（内核任务跑在恒等映射上，窗口里
 *    是什么由上一次用户任务决定）——但 PPLV 必须写回 0，否则一个刚从
 *    用户任务切下来的核会把内核任务以 PLV3 恢复，第一次碰内核数据就 trap。
 *  - 例外（R3）：**栈落在 App 窗口 VA 里的特权任务**要按它绑定的空间装窗口。
 *    它的每一次压栈都要经窗口翻译，不装就是拿别人的物理页当栈（实测：
 *    恢复出来的 ERA/PRMD 是池里的零）。判决用地址不用特权级。
 *
 * **为什么用户任务每次都要重装窗口，不按「上次装的是同一个空间」跳过**：
 * 窗口是本核 TLB 里的一组条目，不是「装过就一直有效」的状态。跨核
 * TLB shootdown 会按地址范围清掉本核的条目（`arkrtos_smp_shootdown`），
 * 页表项的撤除/重装也会让条目过期；而 `s_win_space[cpu]` 只是一句
 * 「我上次要的是哪个空间」，二者之间没有代际号能比对。跳过安装就等于
 * 承认「记得就一定还在」——2026-12-07 实测的形态是：命中那条捷径的那
 * 一次里，目标 App 的帧 VA（0x023fbdf0，落在窗口里）被按恒等映射读出来
 * 是零，恢复出的 ERA/SP/PRMD 全是 0，ertn 跳到 0 触发 INE 并让该核停机；
 * 同一镜像其余几次都正常，属于典型的「只在捷径命中时错」的间歇故障。
 * 代价是一次空间切换要重写几对条目并自证，只在页级窗口档、且只在
 * 「本来就要换人」的节拍上发生，与一次用户态任务切换相比可以忽略。
 *
 * @return 1 = 这个目标现在可以切；0 = 目标是「半配置」的，**这一拍拒绝
 *         换人**（调用方必须原样返回当前帧）。半配置的定义见下面的判据。 */
static int32 sms_plan_prepare(uint32 cpu, int32 next)
{
    s_pend_space[cpu] = 0xFFFFFFFFu;

    if(next < 0)
    {
        s_pend_priv[cpu] = 1u;
        return 1;
    }

    /* ---- 消费侧的「半配置任务拒绝切」防御 -------------------------
     * 装载一个 ELF 任务是「注册（注册内部立刻把它挂进全局就绪集）→ 降权 →
     * 写窗口 → 绑空间」四步。注册之后、绑空间之前，这个任务对**每一颗核**
     * 都是可见可选的；而 `arkrtos_task_register()` 里的临界区只关本核中断，
     * 挡不住另一颗核的 tick。
     *
     * 那几微秒里它的栈已经落在 App 窗口 VA 上、`paging_bound` 还是 0，于是
     * 「按它绑定的空间装窗口」会装成 space 0（恒等映射），从帧里读出的
     * ERA/SP/PRMD 全是从零页取出来的零 —— ertn 跳 0，INE 停机。实测约 1/4
     * 命中，且只在对称档（另一颗核会自己进内核选任务）出现。
     *
     * 判据用**地址**而不是特权级：栈落在 App 窗口 VA 里、却还没绑定，就
     * 说明它属于某个空间而我们不知道是哪个，任何一侧的安装都是猜。这一拍
     * 不切，下一拍它要么已绑好，要么压根不该跑。与此同时把 `s_pend_priv`
     * 置成 0xFF（无请求），确保这一次不做任何帧改写。
     *
     * 这条防御不掩盖根因：真正的修法是让装载流程对其它核也是原子的一段
     * （`elf_start_task()` 里的跨核内核锁，见 ARKRTOS_SMP_KERNEL_LOCK）。
     * 两条一起在，才是「锁住正常路径 + 消费侧守门」的完整做法：锁还没拿到
     * 之前的历史窗口、以及将来别的注册路径漏了锁，都由这里兜住。 */
    /* 判据两半，任一半成立就拒绝：
     *  - 非特权任务：对称档一定是分页档，用户任务没有「不绑空间」的合法形态；
     *  - 栈落在 App 窗口 VA 里：特权任务也可能被绑到某个空间（R3 那个形态）。
     * 第二半不能只靠自己：**线程**的 TCB 把 stack_bottom/stack_size 记为 0
     * （"边界未知"，见 arkrtos_elf.c 的 clone 路径），只看地址会漏掉
     * 「用户线程已进就绪集、还没绑空间」这条 —— 而它恰恰是最常见的那条。 */
    if((arkrtos_task_table[next].paging_bound == 0u) &&
       ((arkrtos_task_table[next].is_priv == 0u) ||
        (arkrtos_port_paging_va_in_window(
             (unsigned long)arkrtos_task_table[next].stack_bottom,
             arkrtos_task_table[next].stack_size) != 0)))
    {
        s_pend_space[cpu] = 0xFFFFFFFFu;
        s_pend_priv[cpu]  = 0xFFu;
        return 0;
    }

    if(arkrtos_task_table[next].is_priv != 0u)
    {
        s_pend_priv[cpu] = 1u;

        if(arkrtos_port_paging_va_in_window(
               (unsigned long)arkrtos_task_table[next].stack_bottom,
               arkrtos_task_table[next].stack_size) == 0)
        {
            return 1;           /* 栈在恒等映射里：照旧不动窗口 */
        }

        /* 栈在窗口里的特权任务：同样每次重装，理由见上面那段。 */
        s_pend_space[cpu] = arkrtos_paging_space_of(&arkrtos_task_table[next]);
        return 1;
    }

    s_pend_priv[cpu] = 0u;
    s_pend_space[cpu] = arkrtos_paging_space_of(&arkrtos_task_table[next]);
    return 1;
}
#endif /* ARK_SMP_WIN */

#if (ARKRTOS_USE_SMP_SYMMETRIC == 0)
/* ---- 第 1 段：处理交还请求 --------------------------------------
 * s_handoff 是 CPU0 登记的"把这个任务还我"。任务可能正在跑（cur），
 * 也可能只是躺在队列里（还没轮到）。两种都要处理，但处理完不立刻
 * 决定谁上——统一走后面的选择逻辑。
 * *p_cur / *p_handed 反映这一步之后的状态。 */
static void sms_take_handoff(uint32 cpu, uint32 frame, int32 *p_cur, uint8 *p_handed)
{
    int32 cur = *p_cur;

    if(s_handoff[cpu] != ARKRTOS_SMP_SCHED_NIL)
    {
        int32 h = s_handoff[cpu];

        if((h >= 0) && (h < (int32)ARKRTOS_TASK_MAX_NUM))
        {
            if(h == cur)
            {
                /* 正在跑：先存帧，再交给 CPU0，本核回到空闲 */
                arkrtos_task_table[h].stack_ptr = frame;
                #if (ARKRTOS_USE_STACK_USAGE == 1)
                if(frame < arkrtos_task_table[h].stack_peak_low)
                {
                    arkrtos_task_table[h].stack_peak_low = frame;
                }
                #endif
                s_cur[cpu]     = ARKRTOS_SMP_SCHED_NIL;
                s_handoff[cpu] = ARKRTOS_SMP_SCHED_NIL;
                sms_release_locked(cpu, h);
                cur       = ARKRTOS_SMP_SCHED_NIL;
                *p_handed = 1u;
            }
            else if(sms_q_find(cpu, h) >= 0)
            {
                /* 还在队列里等：直接摘出来还给 CPU0 */
                s_handoff[cpu] = ARKRTOS_SMP_SCHED_NIL;
                sms_release_locked(cpu, h);
            }
            else
            {
                /* 既不在跑也不在本核队列：登记留着，下一拍再看（不吞请求） */
            }
        }
        else
        {
            s_handoff[cpu] = ARKRTOS_SMP_SCHED_NIL;   /* 坏下标：清掉 */
        }
    }

    *p_cur = cur;
}

/* ---- 第 2 段：保存当前上下文 ------------------------------------ */
static void sms_save_cur(uint32 cpu, int32 cur, uint32 frame, uint8 handed)
{
    if(handed != 0u)
    {
        return;      /* 交还那一路已经存过帧，这里不能再存 */
    }

    if(cur >= 0)
    {
        arkrtos_task_table[cur].stack_ptr = frame;
        #if (ARKRTOS_USE_STACK_USAGE == 1)
        if(frame < arkrtos_task_table[cur].stack_peak_low)
        {
            arkrtos_task_table[cur].stack_peak_low = frame;
        }
        #endif
        /* 被切下但仍可运行：放回队尾，保证同优先级轮转 */
        if(sms_q_find(cpu, cur) < 0)
        {
            (void)sms_q_push(cpu, cur);
        }
    }
    else
    {
        s_idle_sp[cpu] = frame;
    }
}

/* ---- 第 3 段：选择下一个 ----------------------------------------
 * *p_stay = 1 表示"本拍原地返回"（本函数已解锁，调用方不要再解锁）。
 * 三条短路都在这里返回 next 本身不动状态。 */
static int32 sms_pick_next(uint32 cpu, int32 cur, uint8 handed, uint8 *p_stay)
{
    int32 next = sms_pick(cpu);

    *p_stay = 0u;

    /* 空闲 -> 空闲：本核没有可跑的东西，帧已在第 2 步存进 s_idle_sp，
     * 直接原地返回。这一条不只是省一次切换：不返回的话会计一次假切换，
     * 让 s_switch_cnt 在纯空闲时每拍自增（读数看着像在疯狂切换）。
     * 只对 handed == 0 成立：交还那一路 cur 刚被置成 NIL，但 frame 属于
     * 被交还的任务，必须走后面的 else 分支取 s_idle_sp 回来。 */
    if((handed == 0u) && (next == ARKRTOS_SMP_SCHED_NIL) &&
       (cur == ARKRTOS_SMP_SCHED_NIL))
    {
        s_slice[cpu] = (uint32)ARKRTOS_TIME_SLICE_TICKS;
        arkrtos_spin_unlock(&s_lock[cpu]);
        *p_stay = 1u;
        return next;
    }

    if((next >= 0) && (next == cur))
    {
        /* 当前任务仍是最优：时间片未尽就不切；尽了就挪到队尾再选一次 */
        if(s_slice[cpu] > 0u)
        {
            s_slice[cpu]--;
            arkrtos_spin_unlock(&s_lock[cpu]);
            *p_stay = 1u;
            return next;
        }

        s_slice[cpu] = (uint32)ARKRTOS_TIME_SLICE_TICKS;
        {
            int32 pos = sms_q_find(cpu, cur);

            if(pos >= 0)
            {
                sms_q_remove_at(cpu, (uint32)pos);
                (void)sms_q_push(cpu, cur);
            }
        }
        next = sms_pick(cpu);
        if(next == cur)
        {
            arkrtos_spin_unlock(&s_lock[cpu]);
            *p_stay = 1u;
            return next;
        }
    }

    return next;
}


/* ---- 第 4 段：落地切换（含解锁） -------------------------------- */
static uint32 sms_apply_next(uint32 cpu, int32 next)
{
    uint32 ret;

#if (ARK_SMP_WIN == 1)
    if(sms_plan_prepare(cpu, next) == 0)
    {
        /* 目标处在「已进全局就绪集、还没绑地址空间」的半配置窗口里：本拍
         * 不换人。摘队、s_cur、时间片一律不动，返回 0 —— 调用方已有
         * 「ret == 0 就原样返回当前帧」的防御，与「栈指针为 0」共用一条出口。
         * 理由与判据见 sms_plan_prepare 的注释。 */
        arkrtos_spin_unlock(&s_lock[cpu]);
        return 0u;
    }
#endif

    if(next >= 0)
    {
        int32 pos = sms_q_find(cpu, next);

        if(pos >= 0)
        {
            sms_q_remove_at(cpu, (uint32)pos);   /* 上 CPU 的从队列里摘掉 */
        }
        s_slice[cpu] = (uint32)ARKRTOS_TIME_SLICE_TICKS;
        s_switch_cnt[cpu]++;
        s_cur[cpu] = next;
        ret = arkrtos_task_table[next].stack_ptr;
    }
    else
    {
        s_switch_cnt[cpu]++;
        s_cur[cpu] = ARKRTOS_SMP_SCHED_NIL;
        ret = s_idle_sp[cpu];
    }

    arkrtos_spin_unlock(&s_lock[cpu]);

    return ret;
}
#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 0 */

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/**
* @brief 对称档的次核切换：完全复用全局调度器，只补两件本核的事
* @details 与 AMP 档的差别只有"选谁"：AMP 从本核小队列里选，对称档从全局
*          就绪集里选（`arkrtos_sched_is_switching()` 内部走 `arkrtos_sym_pick`，
*          会自动跳过"正在别的核上跑"的任务）。保存帧、改状态、换窗口、写
*          PRMD 全部由 `arkrtos_sched_activate()` 那条既有路径完成——次核
*          与 CPU0 走同一份实现，这是"对称"二字的实际含义。
*
*          两件本核独有的收尾：
*          1) 装窗口的计划要在换帧**之前**算好（`sms_plan_prepare`），
*             因为真正的安装发生在 `arkrtos_smp_sched_prepare` 里，那时
*             sp 已经切到本核静态栈；
*          2) 换完之后要把内核锁拿回到目标任务被换下时的深度，并登记
*             "本核在跑它"（`arkrtos_smp_sym_switch_in`）。
*/
static uint32 sms_sym_switch(uint32 cpu, uint32 frame)
{
    int32 cur;
    int32 next;
    uint32 ret;

    cur = arkrtos_current_task_id_cpu[cpu];

    /* 防御（2026-12-07 实测根因的守门人）：帧落在本核 trap 栈上 ⇒ 这次异常
     * 打断的是上一次异常的处理程序（嵌套异常，典型来源是 SVC 的 copy_to_user
     * 写 COW 页触发的 PME）。这种帧**绝不能**当成任何任务的上下文保存下来：
     * 那块内存在下一次进异常时会被复用，任务被恢复时执行的是垃圾（实测
     * ertn 跳到 1 / 0xfffffffc）。
     *
     * 嵌套路径本来就走不到这里（tick 不会嵌套——异常内 IE 恒为 0；syscall
     * 只从用户态发起），这里放一条硬判据是为了「本条不变量被将来的改动
     * 打破时，宁可这一拍不换人，也不要把 trap 栈上的帧记成任务栈」。 */
    if((uint32)(unsigned long)frame >= arkrtos_smp_trap_stack_base() &&
       (uint32)(unsigned long)frame <  arkrtos_smp_trap_stack_end())
    {
        s_nested_skips[cpu]++;
        s_cur[cpu] = (cur > 0) ? (cur - 1) : ARKRTOS_SMP_SCHED_NIL;
        return frame;
    }

    /* 启动门闩：引导核第一次激活任务之前，本核只能原地不切。
     * 理由见 arkrtos_smp_symmetric.h——那一刻登记表全为零，本核会把引导核
     * 正要上 CPU 的任务再选一遍，两核拿到同一份栈。 */
    if(arkrtos_smp_sym_is_go() == 0)
    {
        s_cur[cpu] = (cur > 0) ? (cur - 1) : ARKRTOS_SMP_SCHED_NIL;
        return frame;
    }

    if(arkrtos_smp_sym_take_migrate(cpu) != 0)
    {
        /* 亲和性已经不允许本核当前任务留在这里：无条件让它回全局就绪集，
         * 本核回到空闲。这里不判断调度器锁——亲和性是一次显式请求，与
         * "别抢占我"是两件事；但调度器锁期间换人会破坏调用方假设，所以
         * 仍然尊重它。 */
        #if (ARKRTOS_USE_SCHED_LOCK == 1)
        if(arkrtos_sched_lock_nest == 0u)
        #endif
        {
            next = 0;
            goto sym_activate;
        }
    }

    next = arkrtos_sched_is_switching();

    if(next < 0)
    {
        s_cur[cpu] = (cur > 0) ? (cur - 1) : ARKRTOS_SMP_SCHED_NIL;
        return frame;                     /* 不需要换人 */
    }

sym_activate:
#if (ARK_SMP_WIN == 1)
    /* 注意量纲：本函数的 next 是**任务号**（1 起，0 = idle），来自
     * arkrtos_sched_is_switching() / arkrtos_sched_activate()；而
     * sms_plan_prepare() 收的是**下标**（0 起，-1 = idle）—— 它与 AMP 档
     * 共用，AMP 的 sms_pick/sms_apply_next 全程用下标。这里必须显式换算，
     * 否则计划按"下一个号"的任务算窗口与特权级（2026-12-07 实测：拿
     * 错位的任务查到未绑定的空间 0，把 App 窗口换成别的物理页，紧接着
     * 恢复出来的 ERA/SP/PRMD 全是零，ertn 跳到 0 触发 INE）。 */
    if(sms_plan_prepare(cpu, (next > 0) ? (next - 1) : -1) == 0)
    {
        /* 目标还是「半配置」状态（已进就绪集、还没绑空间）：这一拍不换人。
         * 具体判据与理由见 sms_plan_prepare 里的注释。把本核当前任务登记
         * 照旧写回，返回原帧 —— 与我们「宁可留在原地，也不跑飞」的取向一致。 */
        s_cur[cpu] = (cur > 0) ? (cur - 1) : ARKRTOS_SMP_SCHED_NIL;
        return frame;
    }
#endif

#if (ARKRTOS_USE_LINUX_ABI == 1)
    /* rseq_cs 的中止点之三：次核真的要在这一拍把 CPU 交给别人了，而被打断
     * 的是用户态（PPLV == 3），就看一眼用户 PC 是否落在可重启序列的临界区
     * 里——与主核 la_trap_c 出口那一处完全同形，判据也共用同一个 HAL
     * （arkrtos_port_svc_caller_plv，不在这里碰任何架构位）。
     *
     * 为什么必须在 arkrtos_sched_activate() **之前**：那一步会换地址空间
     * 窗口，换完之后再按用户 PC 读写用户内存就是往别人的地址空间里写。
     *
     * 为什么次核原来没有这一条：AMP 档下次核不许发 SVC，也不会被用户线程
     * 选中，节拍抢占只发生在内核任务之间；对称档把用户线程放到次核之后，
     * 「临界区被 tick 打断」这件事在次核上真的会发生，不记这一笔就是告诉
     * 用户「没被打断」——那是查不出根因的一类错。 */
    if(arkrtos_port_svc_caller_plv((void *)(unsigned long)frame) == 3u)
    {
        (void)arkrtos_linux_abi_rseq_preempt((void *)(unsigned long)frame);

        /* 抢占式信号投递（与主核 la_trap_c 出口那一处同形）：次核上被打断的
         * 也是用户态时，在这个即将交出去的 trap 帧上铺信号帧。 */
        (void)arkrtos_linux_abi_sig_preempt((void *)(unsigned long)frame);
    }
#endif

    ret = (uint32)arkrtos_sched_activate(next, (unsigned long)frame);

    /* 防御：栈指针为 0 时 ertn 会跳到 0。宁可留在原地（同一帧）也不要
     * 让核跑飞——与 AMP 档同一条取向。 */
    if(ret == 0u)
    {
        return frame;
    }

    s_switch_cnt[cpu]++;
    {
        int32 now = arkrtos_current_task_id_cpu[cpu];

        s_cur[cpu] = (now > 0) ? (now - 1) : ARKRTOS_SMP_SCHED_NIL;

        /* 「这一次换上来的是用户任务」的硬账：非特权任务在次核上跑，正
         * 是这个档存在的全部意义；夹具拿它当证据，不拿"看起来在跑"。 */
        if((now > 0) && (arkrtos_task_table[now - 1].is_priv == 0u))
        {
            s_user_in[cpu]++;
        }

        arkrtos_smp_sym_switch_in(now);
    }

    return ret;
}

/**
* @brief 故障摘任务后、次核现场「续上」新任务
* @param cpu   本核号（必须是次核）
* @param frame 已由 arkrtos_cpu_fault_kill() 换成的新任务帧
* @return 要 ertn 恢复的帧（当前原样返回）
* @details 与 sms_sym_switch 的区别只有「换人」这一步：故障路径里
*          arkrtos_sched_activate() 已经把 current 换成别人了，这里只补
*          两件本核的事：
*          1) 算好装窗口/补 PRMD 的计划（s_pend_space / s_pend_priv）——
*             真正的安装在次核汇编出口的 arkrtos_smp_sched_prepare() 里，
*             那时 sp 已切到本核静态栈；
*          2) 登记「本核在跑它」并把内核锁拿回到目标任务被换下时的深度。
*
*          为什么不直接调 arkrtos_smp_sched_switch：它开口就问
*          arkrtos_sched_is_switching()，而故障路径已经换完人，答案必然是
*          「不用换」，于是本核的 s_cur / user_in / 窗口计划全部停在旧任务上。
*
* @note 「半配置任务」在这里不做拒绝：sms_plan_prepare 的载荷检查只在
*       装载窗口里可能出现，而装载全程持内核锁，本核此刻正处在这条故障
*       路径上，天然不可能与它重叠。即便真碰上，也只会退化成「这一拍不装
*       窗口」，绝不比停在旧任务上更糟。
*/
uint32 arkrtos_smp_sched_resume(uint32 cpu, uint32 frame)
{
    int32 now;

    if((cpu == 0u) || (cpu >= (uint32)ARKRTOS_CPU_NUM))
    {
        return frame;
    }

    sms_lazy_init();

    now = arkrtos_current_task_id_cpu[cpu];

#if (ARK_SMP_WIN == 1)
    (void)sms_plan_prepare(cpu, (now > 0) ? (now - 1) : -1);
#endif

    s_cur[cpu] = (now > 0) ? (now - 1) : ARKRTOS_SMP_SCHED_NIL;

    if((now > 0) && (arkrtos_task_table[now - 1].is_priv == 0u))
    {
        s_user_in[cpu]++;
    }

    arkrtos_smp_sym_switch_in(now);

    return frame;
}
#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 1 */

uint32 arkrtos_smp_sched_switch(uint32 cpu, uint32 frame)
{
#if (ARKRTOS_USE_SMP_SYMMETRIC == 0)
    int32 cur;
    int32 next;
    uint32 ret;
    uint8 handed = 0u;
    uint8 stay = 0u;
#endif

    if(cpu == 0u || cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return frame;                     /* 核号非法：原样返回，不碰状态 */
    }

    sms_lazy_init();

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档：本核小队列不参与决策，交给全局调度器（见 sms_sym_switch）。 */
    return sms_sym_switch(cpu, frame);
#else
    s_tick[cpu]++;

    arkrtos_spin_lock(&s_lock[cpu]);

    cur = s_cur[cpu];

    sms_take_handoff(cpu, frame, &cur, &handed);
    sms_save_cur(cpu, cur, frame, handed);

    next = sms_pick_next(cpu, cur, handed, &stay);
    if(stay != 0u)
    {
        return frame;                     /* 第 3 段已解锁并决定原地不动 */
    }

    ret = sms_apply_next(cpu, next);

    /* 防御：栈指针为 0 时 ertn 会跳到 0。宁可留在原地（同一帧）也不要
     * 让核跑飞——这是"宁可停住，也不给看似权威的错答案"的同一条原则。 */
    if(ret == 0u)
    {
        return frame;
    }
    return ret;
#endif /* ARKRTOS_USE_SMP_SYMMETRIC */
}

/**
* @brief 次核恢复现场前的最后一步：装窗口 + 补帧特权级（R3）
* @param frame 即将被 ertn 恢复的帧（可能就是另一个任务的帧）
* @details 由 arkrtos_context.S 的次核异常入口在**切到本核静态栈之后**调用，
*          与引导核的 la_switch_prepare 同形。三件事的顺序不能换：
*          1) 先装窗口（帧本身可能就在新空间的页里，不先装就对不上）；
*          2) 再按请求补 PRMD.PPLV；
*          3) 清请求（一次性消费，绝不残留给下一次恢复）。
*          装失败时把 s_win_space 复位成「没装过」并把返回码记下来 ——
*          下一个用户任务在次核上必然取指失败，读数会如实报 FAIL，
*          这里不假装成功。
*/
void arkrtos_smp_sched_prepare(void *frame)
{
#if (ARK_SMP_WIN == 1)
    uint32 cpu = arkrtos_port_cpu_id();
    uint32 sp;

    if((cpu >= (uint32)ARKRTOS_CPU_NUM) || (s_inited == 0u))
    {
        return;
    }

    sp = s_pend_space[cpu];
    s_pend_space[cpu] = 0xFFFFFFFFu;

    if(sp != 0xFFFFFFFFu)
    {
        int32 rc = arkrtos_port_paging_install_space_window(sp);
        s_win_rc[cpu] = rc;
        if(rc == 0)
        {
            s_win_space[cpu] = sp;
            s_win_installs[cpu]++;
        }
        else
        {
            s_win_space[cpu] = 0xFFFFFFFFu;
        }
    }


    if(s_pend_priv[cpu] != 0xFFu)
    {
        /* 只把「该不该是用户态」这个意图交下去；真正的判据在 port 层：
         * 还要看帧里 ERA 是不是落在 App 窗口 VA 里（用户任务卡在系统调用
         * 里被换下时，帧是从内核态存的，硬写 PLV3 会 PPI 死循环，见
         * arkrtos_port_frame_apply_priv_auto 的注释）。 */
        /* s_pend_priv 记的是 is_priv（1 = 内核任务/idle），port 层要的是
         * want_user（1 = 用户任务）—— 语义相反，这里必须显式翻一次。 */
        arkrtos_port_frame_apply_priv_auto(
            frame, (s_pend_priv[cpu] == 0u) ? 1u : 0u);
        s_pend_priv[cpu] = 0xFFu;
    }

#if (ARKRTOS_USE_LINUX_ABI == 1) && (ARKRTOS_USE_SMP_SYMMETRIC == 1) && \
    (ARKRTOS_CPU_NUM > 1)
    /* 次核这边：窗口已装好（或本来就是这个任务的），把本核核号写回它的
     * rseq.cpu_id。与主核 la_rseq_cpu_fixup 同一条理由；内核任务不写。
     *
     * 门控必须带 SMP_SYMMETRIC：`arkrtos_current_task_id_cpu` 这个每核数组
     * 只在对称档存在（非对称 AMP 档次核不跑用户任务，也没有每核 current）。
     * 只写 LINUX_ABI + CPU_NUM > 1 会在「AMP 分核 + Linux ABI」这种组合下
     * 编出 `undeclared identifier`（2026-12-07 ci_gate 的 smp 项抓到）。 */
    {
        int32 cur = arkrtos_current_task_id_cpu[cpu];

        if((cur > 0) && (cur <= arkrtos_task_count) &&
           (arkrtos_task_table[cur - 1].is_priv == 0u))
        {
            arkrtos_linux_abi_rseq_cpu_update(cur);
        }
    }
#endif
#else
    (void)frame;
#endif
}

/* ============================================================
 * 查询
 * ============================================================ */

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/**
* @brief 对称档读数：次核上"用户任务真的跑起来"的证据
* @param cpu 核号（必须是次核；0 号核走引导核自己的统计）
* @param out 至少 4 个字的数组，依次写：
*            [0] 切入非特权（PLV3）任务的次数（只数成功换帧的那一次）
*            [1] 本核换帧次数
*            [2] 本核当前任务下标（0xFFFFFFFF = 空闲）
*            [3] 本核节拍计数
* @return 0=成功；-1=out 为空 / 核号非法 / 该核没有对称调度
* @note 给 QEMU 夹具用。`out[0] >= 1` 是"用户任务在次核上跑过"的硬证据，
*       不需要靠串口时序或日志先后去猜。
*/
int32 arkrtos_smp_sched_sym_stat(uint32 cpu, uint32 *out)
{
    if((out == 0) || (cpu == 0u) || (cpu >= (uint32)ARKRTOS_CPU_NUM))
    {
        return -1;
    }

    out[0] = s_user_in[cpu];
    out[1] = s_switch_cnt[cpu];
    out[2] = (s_cur[cpu] < 0) ? 0xFFFFFFFFu : (uint32)s_cur[cpu];
    out[3] = s_tick[cpu];
    return 0;
}
#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 1 */

int32 arkrtos_smp_sched_cur(uint32 cpu)
{
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return ARKRTOS_SMP_SCHED_NIL;
    }
    return s_cur[cpu];
}

uint8 arkrtos_smp_sched_owned_by_other(int32 task_idx)
{
    if((task_idx < 0) || (task_idx >= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 对称档没有"归属某个核"这回事：**所有**任务都在全局就绪集里，某个
     * 任务此刻正跑在别的核上并不会让位图少一位（位图是"可运行集合"，
     * 不是"CPU0 队列"）。排除它发生在选择那一刻（arkrtos_sym_pick 里
     * 逐桶跳过），而不是在索引构建时。在这里返回 1 会让就绪集重建/自检
     * 把别的核上正在跑的任务从桶里摘掉，而换下时没人再挂回去——那正是
     * "READY 任务永远排在门外"的那类静默脱钩。 */
    (void)task_idx;
    return 0u;
#else
    return (s_owner[task_idx] != 0u) ? 1u : 0u;
#endif
}

uint32 arkrtos_smp_sched_win_space(uint32 cpu)
{
#if (ARK_SMP_WIN == 1)
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return 0xFFFFFFFFu;
    }
    /* 与 win_stat 同一条理由：首读可能早于第一次节拍，不先建状态就会把
     * .bss 的 0 读成「装着空间 0」—— 那是空间号 0 本身，不是「不知道」。 */
    sms_lazy_init();
    return s_win_space[cpu];
#else
    (void)cpu;
    return 0xFFFFFFFFu;
#endif
}

int32 arkrtos_smp_sched_win_stat(uint32 *out)
{
#if (ARK_SMP_WIN == 1)
    if((out == 0) || ((uint32)ARKRTOS_CPU_NUM < 2u))
    {
        return -1;
    }
    /* 第一次读数可能早于第一次节拍：不先建状态，s_win_space 还是 .bss 的 0，
     * 会被读成「窗口里装着空间 0」——一个看起来权威的错答案。 */
    sms_lazy_init();
    out[0] = s_win_installs[1];
    out[1] = (uint32)s_win_rc[1];
    out[2] = s_win_space[1];
    return 0;
#else
    (void)out;
    return -1;
#endif
}

int32 arkrtos_smp_sched_selftest(uint32 *out)
{
    uint32 i;
    uint32 owned = 0u;
    int32  cur;

    if((out == 0) || ((uint32)ARKRTOS_CPU_NUM < 2u))
    {
        return -1;
    }

    for(i = 0u; i < (uint32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        if(s_owner[i] != 0u)
        {
            owned++;
        }
    }

    cur = s_cur[1];
    out[0] = (cur < 0) ? 0xFFFFFFFFu : (uint32)cur;
    out[1] = (uint32)s_qn[1];
    out[2] = s_switch_cnt[1];
    out[3] = s_mig_in[1];
    out[4] = s_mig_out[1];
    out[5] = s_tick[1];
    out[6] = (s_back[1] != ARKRTOS_SMP_SCHED_NIL) ? 1u : 0u;
    out[7] = owned;
    return 0;
}

#endif /* ARKRTOS_USE_SMP_SCHED == 1 */
