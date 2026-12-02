/**
* @file linux/cpumask.h
* @brief Linux 驱动 shim：CPU 掩码（单核语义，够 `irq_set_affinity*` 用）
* @details 驱动源码里最常见的一句是
*
*              irq_set_affinity_hint(irq, cpumask_of(cpu));
*
*          本内核是**单核**，这句话的真实含义只有一种：掩码里有没有 CPU0。
*          所以这层给的不是「一个调度策略入口」，而是**一个诚实的单核答案**：
*          带 CPU0 的掩码接受，不带 CPU0 的掩码明确拒绝（`-EINVAL`），
*          `NULL` 是 Linux 的「清除提示」语义。
*
*          **不做什么**：没有 CPU 热插拔、没有 `cpumask_var_t` 的分配与
*          `cpumask_free`（本层不支持超过一个字的掩码，见下）、没有
*          `for_each_cpu` 宏族里那些需要 `nr_cpu_ids` 参与迭代的特化写法。
*          写驱动时若用到 `for_each_cpu(cpu, mask)`，请展开成
*          `for (cpu = 0; cpu < num_possible_cpus(); cpu++) if (cpumask_test_cpu(cpu, mask))`，
*          因为本头不提供该宏（提供了也只会跑一遍 CPU0，掩盖真实意图）。
*
*          **为什么掩码只有一个字**：`ARKRTOS_CPU_NUM` 上限是 8（见
*          `arkrtos_features.h`），8 位落在一个 32 位字里；真出现第 33 个核时
*          编译期就会因为 `1UL << cpu` 的位移越界被 `-Werror` 拦住（而不是
*          静默算错）。
*
*          开关：与 `linux/irq.h` 一起只在 `ARKRTOS_USE_LINUX_DRV` 时编入。
*/
#ifndef _LINUX_CPUMASK_H
#define _LINUX_CPUMASK_H

#include <linux/types.h>

/* 单字 CPU 掩码。位 n 置位 = CPU n 在掩码里。 */
struct cpumask {
    unsigned long bits[1];
};

/* 本内核的 CPU 数量（编译期常量）。`nr_cpu_ids`/`num_online_cpus()` 是 Linux
 * 里会被驱动读的两个名字：单核档下它们都等于实际核数，不写死成 1 —— 写死
 * 会在 SMP 骨架真正上线后变成一句谎话。 */
#ifndef ARK_LDRV_CPU_NUM
#define ARK_LDRV_CPU_NUM    1u
#endif

static inline unsigned int num_possible_cpus(void)
{
    return (unsigned int)ARK_LDRV_CPU_NUM;
}

/* 本层没有热插拔：可能的核就是在线（SMP 骨架里未上线的核由内核自己 WFI，
 * 与「驱动能不能把线指给它」无关）。 */
static inline unsigned int num_online_cpus(void)
{
    return num_possible_cpus();
}

static inline int cpu_online(unsigned int cpu)
{
    return (cpu < num_possible_cpus()) ? 1 : 0;
}

static inline void cpumask_clear(struct cpumask *dstp)
{
    dstp->bits[0] = 0ul;
}

static inline void cpumask_set_cpu(unsigned int cpu, struct cpumask *dstp)
{
    if (cpu < (unsigned int)(8u * sizeof(unsigned long))) {
        dstp->bits[0] |= (1ul << cpu);
    }
}

static inline void cpumask_clear_cpu(unsigned int cpu, struct cpumask *dstp)
{
    if (cpu < (unsigned int)(8u * sizeof(unsigned long))) {
        dstp->bits[0] &= ~(1ul << cpu);
    }
}

static inline int cpumask_test_cpu(unsigned int cpu, const struct cpumask *srcp)
{
    if (cpu >= (unsigned int)(8u * sizeof(unsigned long))) {
        return 0;
    }
    return ((srcp->bits[0] >> cpu) & 1ul) ? 1 : 0;
}

static inline int cpumask_empty(const struct cpumask *srcp)
{
    return (srcp->bits[0] == 0ul) ? 1 : 0;
}

static inline unsigned int cpumask_weight(const struct cpumask *srcp)
{
    unsigned long v = srcp->bits[0];
    unsigned int n = 0u;

    while (v != 0ul) {
        n += (unsigned int)(v & 1ul);
        v >>= 1;
    }
    return n;
}

/* `cpumask_of(cpu)`：Linux 里返回一个指向静态常量的指针。这里用复合字面量
 * （C99），生命周期是**当前块**——只传进 `irq_set_affinity*` 这类立即消费的
 * 接口没问题；不要把它存起来跨函数用。 */
#define cpumask_of(cpu) \
    (&((struct cpumask){ { (1ul << ((unsigned int)(cpu))) } }))

#endif /* _LINUX_CPUMASK_H */
