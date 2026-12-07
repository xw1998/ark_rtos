/**
* @file arkrtos_smp_symmetric.c
* @brief 全局内核锁（BKL）实现：所有核的内核入口共用一把跨核自旋锁
* @details 只有开关打开时才有代码。关档下本文件是空翻译单元。
*
*          锁字用的是 arkrtos_spin.h 里的同一套 CAS 语义（owner + nest），
*          与 AMP 档的每核队列锁是同一把原语，不引入第二套内存序约定。
*          区别只有一个：这里的自旋要记读数（轮询次数 / 抢占次数），否则
*          "两核真的撞上了"这件事在串口上看不出来，只能靠推理。
*
* @author xw
*/

#include "arkrtos_smp_symmetric.h"
#include "arkrtos_hal.h"

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)

#include "arkrtos_spin.h"
#include "arkrtos_cfg.h"
#include "arkrtos_task.h"

static ARKRTOS_SPINLOCK_DEFINE(s_bkl);

static volatile uint32 s_enter_first;    /* 最外层获取次数 */
static volatile uint32 s_enter_nested;   /* 重入获取次数 */
static volatile uint32 s_spin_rounds;    /* 自旋轮询总数 */
static volatile uint32 s_spin_max;       /* 单次自旋最大轮询数 */
static volatile uint32 s_contended;      /* 进来时已被占的次数 */
static volatile uint32 s_max_depth;      /* 观察到的最大嵌套深度 */

uint32 arkrtos_smp_bkl_enter(void)
{
    uint32 spinner = 0u;
    uint32 depth;

    if(arkrtos_spin_trylock(&s_bkl) == 0)
    {
        s_contended++;

        do
        {
            /* test-and-test-and-set：先看锁字再试 CAS，减少互斥访问压力 */
            while(s_bkl.lock != 0u)
            {
                arkrtos_port_spin_hint();
                spinner++;
            }
        } while(arkrtos_spin_trylock(&s_bkl) == 0);

        s_spin_rounds += spinner;
        if(spinner > s_spin_max)
        {
            s_spin_max = spinner;
        }
    }

    depth = s_bkl.nest;

    if(depth == 1u)
    {
        s_enter_first++;
    }
    else
    {
        s_enter_nested++;
    }

    if(depth > s_max_depth)
    {
        s_max_depth = depth;
    }

    return depth;
}

void arkrtos_smp_bkl_leave(void)
{
    arkrtos_spin_unlock(&s_bkl);
}

uint32 arkrtos_smp_bkl_depth(void)
{
    if((s_bkl.nest != 0u) && (s_bkl.owner == arkrtos_port_cpu_id()))
    {
        return s_bkl.nest;
    }

    return 0u;
}

uint32 arkrtos_smp_bkl_held(void)
{
    return (arkrtos_smp_bkl_depth() != 0u) ? 1u : 0u;
}

uint32 arkrtos_smp_bkl_release_all(void)
{
    uint32 depth = arkrtos_smp_bkl_depth();

    while(arkrtos_smp_bkl_depth() != 0u)
    {
        arkrtos_spin_unlock(&s_bkl);
    }

    return depth;
}

void arkrtos_smp_bkl_restore(uint32 depth)
{
    while(arkrtos_smp_bkl_depth() < depth)
    {
        (void)arkrtos_smp_bkl_enter();
    }
}

/* ------------------------------------------------------------
 * 每核"正在跑谁"
 * ------------------------------------------------------------ */

/* 编码是"任务号 + 1"，0 表示"这个核还没跑任何东西"。这样复位后的全零
 * 初值天然就是"没跑"，不需要任何人先初始化；而任务号 0（CPU0 的空闲
 * 任务）登记进去是 1，不会和"没跑"混起来。 */
static volatile uint32 s_run_task[ARKRTOS_CPU_NUM];

static volatile uint32 s_depth_task[ARKRTOS_TASK_MAX_NUM + 1u];

static volatile uint32 s_busy_seen;
static volatile uint32 s_depth_saved;
static volatile uint32 s_depth_restored;

void arkrtos_smp_sym_set_running(uint32 cpu, int32 task_id)
{
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return;
    }

    s_run_task[cpu] = (task_id < 0) ? 0u : (uint32)(task_id + 1);
}

int32 arkrtos_smp_sym_running(uint32 cpu)
{
    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return -1;
    }

    return (s_run_task[cpu] == 0u) ? -2 : ((int32)s_run_task[cpu] - 1);
}

int32 arkrtos_smp_sym_busy_elsewhere(int32 task_idx)
{
    uint32 cpu;
    uint32 me;

    if((task_idx < 0) || (task_idx >= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0;
    }

    me = arkrtos_port_cpu_id();

    for(cpu = 0u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        if(cpu == me)
        {
            continue;
        }
        /* 口径必须对齐：s_run_task[] 存的是「任务号 + 1」（见 set_running），
         * 而这里的入参是 0 起算的**任务下标**；任务号 = 下标 + 1，所以期望
         * 值是 下标 + 2。写成 +1 会让「别的核正在跑 idx」永远比不中，本核
         * 就会把另一核正在跑的任务再选一遍，两核同一份栈（2026-12-07 QEMU
         * `-smp 2` 实测：次核切进任务 A 的帧 era 读到 "[A] " 文本，随即
         * KERNEL refill）。空闲任务（号 0）永远不会出现在就绪桶里。 */
        if(s_run_task[cpu] == ((uint32)task_idx + 2u))
        {
            s_busy_seen++;
            return 1;
        }
    }

    return 0;
}

void arkrtos_smp_sym_depth_store(int32 task_id, uint32 depth)
{
    if((task_id < 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }

    s_depth_task[task_id] = depth;
    s_depth_saved++;
}

/* 把「任务自己的内核嵌套深度」拿回到 target。返回时本核的锁深度 >= target。
 * 记法是「目标深度」而不是「还要加几层」，这样调用方不必知道自己此刻
 * 已经拿了几层。 */
static void sms_depth_restore_to(int32 task_id, uint32 target)
{
    if((task_id < 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }

    if(arkrtos_smp_bkl_depth() < target)
    {
        arkrtos_smp_bkl_restore(target);
        s_depth_restored++;
    }

    /* 一次性消费：恢复之后归零。任务再次被切下时会重新存一遍，
     * 这也让「没换人却调了恢复」这类路径天然是空操作。 */
    s_depth_task[task_id] = 0u;
}

void arkrtos_smp_sym_depth_restore(int32 task_id)
{
    sms_depth_restore_to(task_id, s_depth_task[task_id]);
}

void arkrtos_smp_sym_switch_out(int32 old_id)
{
    uint32 depth = arkrtos_smp_bkl_release_all();

    /* 减一是**入口自己那一层**：trap 路径在入口 bkl_enter() 拿了一层、
     * 就地切换路径临时拿了一层，两者都是「为了进内核/做决定」而不是任务
     * 自己欠的嵌套。存下来的必须是任务自己的深度，恢复时各路径再把入口
     * 那一层加回去（trap 加、就地切换不加），否则出口的 bkl_leave() 会
     * 撞上一层不属于它的计数。 */
    arkrtos_smp_sym_depth_store(old_id, (depth > 0u) ? (depth - 1u) : 0u);
}

void arkrtos_smp_sym_switch_in(int32 task_id)
{
    /* 仅供异常路径：调用者此刻持有入口那一层（depth >= 1），出口还会
     * bkl_leave() 一次，所以要把入口层一起恢复到位。 */
    arkrtos_smp_sym_set_running(arkrtos_port_cpu_id(), task_id);
    sms_depth_restore_to(task_id, s_depth_task[task_id] + 1u);
}

void arkrtos_smp_sym_switch_in_task(int32 task_id)
{
    /* 仅供就地切换路径：调用者此刻不持锁（入口那一层已被 switch_out 放掉，
     * 而 ertn 之后本函数的 C 栈就没了，没有人会再调 bkl_leave()）。 */
    arkrtos_smp_sym_set_running(arkrtos_port_cpu_id(), task_id);
    sms_depth_restore_to(task_id, s_depth_task[task_id]);
}

/* 调度启动门闩：0 = 次核还不许参与调度。理由是引导核第一次激活任务之前，
 * s_run_task[] 全为零，"没有任何核在跑任务"与"任务 0（空闲）在各核跑"
 * 无法区分，次核会把引导核正要上 CPU 的任务再选一遍。详见头文件。 */
static volatile uint32 s_sym_go;

void arkrtos_smp_sym_go(void)
{
    s_sym_go = 1u;
}

int32 arkrtos_smp_sym_is_go(void)
{
    return (s_sym_go != 0u) ? 1 : 0;
}

int32 arkrtos_smp_sym_stat(uint32 *out)
{
    uint32 cpu;
    uint32 n = 0u;

    if(out == 0)
    {
        return -1;
    }

    for(cpu = 0u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        if(s_run_task[cpu] != 0u)
        {
            n++;
        }
    }

    out[0] = n;
    out[1] = s_busy_seen;
    out[2] = s_depth_saved;
    out[3] = s_depth_restored;

    return 0;
}

int32 arkrtos_smp_bkl_stat(uint32 *out)
{
    if(out == 0)
    {
        return -1;
    }

    out[0] = s_enter_first;
    out[1] = s_enter_nested;
    out[2] = s_spin_rounds;
    out[3] = s_spin_max;
    out[4] = s_contended;
    out[5] = s_max_depth;
    out[6] = s_bkl.lock != 0u ? s_bkl.owner : 0xFFFFFFFFu;
    out[7] = s_bkl.lock != 0u ? s_bkl.nest : 0u;

    return 0;
}


/* ------------------------------------------------------------
 * CPU 亲和性
 * ------------------------------------------------------------ */

/* 允许的核掩码：0 表示"还没设置过"——按"全部核允许"解释。这样 .bss
 * 全零初值天然就是正确的默认值，不需要任何人先初始化。 */
static volatile uint32 s_affinity[ARKRTOS_TASK_MAX_NUM];

/* 每核的"亲和性自迁移"标记：置 1 表示本核当前任务已经不允许留在本核，
 * 下一次节拍必须让它回到全局就绪集。 */
static volatile uint32 s_migrate[ARKRTOS_CPU_NUM];

/* 全部核允许的掩码（CPU_NUM >= 1 由 config 的 #error 保证） */
static uint32 sms_all_cpus(void)
{
    return ((uint32)1u << (uint32)ARKRTOS_CPU_NUM) - 1u;
}

int32 arkrtos_smp_sym_set_affinity(int32 task_idx, uint32 mask)
{
    uint32 cpu;

    if((task_idx < 0) || (task_idx >= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }
    /* 空掩码或含越界位一律拒绝：与 Linux 的 EINVAL 同义。 */
    if((mask == 0u) || ((mask & ~sms_all_cpus()) != 0u))
    {
        return -1;
    }
    /* 特权任务钉在 CPU0：掩码里带上任何一个次核位都拒绝（-EINVAL 语义）。
     * 放行 {0} 与放行「只含 0 号位」的掩码，行为与默认档一致。 */
    if((arkrtos_smp_sym_priv_pinned(task_idx) != 0) && ((mask & ~1u) != 0u))
    {
        return -1;
    }

    s_affinity[task_idx] = mask;

    /* 它此刻跑在哪个核上、那个核还允不允许它留？不允许就打自迁移标记。
     * 只置标记、不跨核换帧：真正的换帧只能发生在目标核自己的异常里。 */
    for(cpu = 0u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
    {
        /* 同上：s_run_task[] 存的是任务号 + 1，入参是下标 ⇒ 期望 下标 + 2。 */
        if((s_run_task[cpu] == ((uint32)task_idx + 2u)) &&
           ((mask & ((uint32)1u << cpu)) == 0u))
        {
            s_migrate[cpu] = 1u;
        }
    }

    return 0;
}

void arkrtos_smp_sym_affinity_reset(int32 task_idx)
{
    if((task_idx < 0) || (task_idx >= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }

    s_affinity[task_idx] = 0u;            /* 0 = 全部核（见 get_affinity 的口径） */
}

int32 arkrtos_smp_sym_affinity_inherit(int32 child_idx, int32 parent_idx)
{
    if((child_idx < 0) || (child_idx >= (int32)ARKRTOS_TASK_MAX_NUM) ||
       (parent_idx < 0) || (parent_idx >= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return -1;
    }

    /* 父的 0 也照抄：0 的语义就是「全部核」，与子任务刚被复位成的值一致；
     * 显式写一遍的好处是这两条路径在读数上可分（谁都没写 vs 写了 0）。 */
    s_affinity[child_idx] = s_affinity[parent_idx];

    /* 孩子出生时可能已经被另一颗核取走（注册即入就绪集）。若父的掩码
     * 不允许它待在那颗核上，把同样的自迁移标记打上，由那颗核自己的
     * 下一拍把它送回全局就绪集 —— 与 sched_setaffinity 走同一条路。 */
    if(s_affinity[child_idx] != 0u)
    {
        uint32 cpu;

        for(cpu = 0u; cpu < (uint32)ARKRTOS_CPU_NUM; cpu++)
        {
            /* s_run_task[] 存的是任务号 + 1 ⇒ 期望 下标 + 2。 */
            if((s_run_task[cpu] == ((uint32)child_idx + 2u)) &&
               ((s_affinity[child_idx] & ((uint32)1u << cpu)) == 0u))
            {
                s_migrate[cpu] = 1u;
            }
        }
    }

    return 0;
}

uint32 arkrtos_smp_sym_get_affinity(int32 task_idx)
{
    uint32 mask;

    if((task_idx < 0) || (task_idx >= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0u;
    }

    mask = s_affinity[task_idx];

    return (mask == 0u) ? sms_all_cpus() : mask;
}

/* ---- 特权（内核态）任务只能跑 CPU0 ----------------------------------
 * BKL 只能在**内核入口**（异常）上拿到。非特权任务（PLV3 线程 / App）
 * 想进内核只能发 SVC，于是必然经过入口、必然持锁；而特权任务（本内核里
 * 的 FS/shell/ELF/测试任务，`is_priv == 1`）是直接调用内核 API 的，那道
 * 锁它根本不经过。把这种任务放到次核上，就是让两核同时在内核里裸奔。
 *
 * 所以对称档的适用面是明确的：**只有非特权任务可以上多核**。这不是对
 * 能力的裁剪，而是 AMP 档早就写死的同一条边界（`arkrtos_smp_sched_task_to`
 * 拒迁特权任务），只是那时靠调用方自觉，这里由调度器自己拦。
 *
 * 2026-12-07 QEMU 实测（未加本拦截前）：次核把 CPU0 正在跑的内核任务、
 * 以及尚未初始化完的 FS 任务一并抢走，`[FS]` 整段消失、`[ELF] write`
 * 报 `VFS never came up`。加拦截后内核任务全部留在 CPU0，读数回到与原
 * 单核/AMP 档一致的形状。 */
int32 arkrtos_smp_sym_priv_pinned(int32 task_idx)
{
    if((task_idx < 0) || (task_idx >= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 1;
    }

    return (arkrtos_task_table[task_idx].is_priv != 0u) ? 1 : 0;
}

int32 arkrtos_smp_sym_cpu_allowed(int32 task_idx, uint32 cpu)
{
    uint32 mask;

    if((task_idx < 0) || (task_idx >= (int32)ARKRTOS_TASK_MAX_NUM) ||
       (cpu >= (uint32)ARKRTOS_CPU_NUM))
    {
        return 0;
    }

    /* 特权任务只在 CPU0：与 affinity 无关，硬边界。 */
    if((cpu != 0u) && (arkrtos_smp_sym_priv_pinned(task_idx) != 0))
    {
        return 0;
    }

    mask = s_affinity[task_idx];
    if(mask == 0u)
    {
        mask = sms_all_cpus();
    }

    return ((mask & ((uint32)1u << cpu)) != 0u) ? 1 : 0;
}

int32 arkrtos_smp_sym_take_migrate(uint32 cpu)
{
    int32 need;

    if(cpu >= (uint32)ARKRTOS_CPU_NUM)
    {
        return 0;
    }

    need = (s_migrate[cpu] != 0u) ? 1 : 0;
    s_migrate[cpu] = 0u;

    return need;
}

#endif /* ARKRTOS_USE_SMP_SYMMETRIC == 1 */
