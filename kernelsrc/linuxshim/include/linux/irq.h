/**
* @file linux/irq.h
* @brief Linux 驱动 shim：generic irq 骨架（`irq_chip` + `irq_data` + 流处理器）
* @details 这一层补的是「一条线由谁使能/应答、事件按什么次序走」这半边 ——
*          `linux/interrupt.h` 回答的是「谁想要这条线」，本头回答的是
*          「控制器怎么被编程」。形状照 Linux 的 generic irq 层：
*
*            - `struct irq_chip`：控制器视角的回调（mask/unmask/ack/set_type）。
*              **没有**硬编码任何芯片：谁实现谁负责。
*            - `struct irq_data`：一条线的控制器侧视图（线号 + 硬件号 + 所属域
*              + chip_data）。hwirq 与 virq 分离，是 gpio 这类「一个控制器 32
*              条子线、各自一条 virq」能被表达的前提。
*            - `irq_flow_handler_t`：事件流语义。`handle_level_irq` 先屏蔽再应答
*              再跑处理器最后放开（电平型：不先屏蔽，处理器还没跑完线就再次
*              断言 = 活锁）；`handle_edge_irq` 先应答再跑（边沿型：应答晚于
*              处理会丢掉新到的边沿）；`handle_simple_irq` 只跑不分发次序假设
*              （给那些自己保证不重入的控制器）。
*            - `generic_handle_irq()`：级联控制器在**父线处理器里**用它把子线
*              的事件送进内核中断核心（GIC 上的 GPIO 就是这条链）。
*
*          **边界（写在前面）**：
*            - 没有 `irq_desc` 树（desc 是平表，见实现处的 `ARK_LDRV_IRQ_DESC_MAX`）；
*              没有 threaded IRQ 的调度（线程化在 `linux/interrupt.h` 那一层，
*              是 action 级的）；
*            - `irq_data.chip_data` 由驱动自己管，本层不分配、不释放；
*            - 流处理器在**关中断上下文**里跑，处理器里不得阻塞。
*
*          **亲和性与唤醒（2026-12-02 补）**：两者都只做「单核上说得通」的
*          那一半，且都是 fail-closed：
*            - `irq_set_affinity_hint()` / `irq_set_affinity()`：掩码里带 CPU0
*              就接受（本内核只有一个核，带 CPU0 即「这条线跑得动」），不带
*              CPU0 的掩码回 `-EINVAL` —— 不是「悄悄改成 CPU0」，那会让驱动
*              以为自己把一个必须在别的核上处理的线配好了；`NULL` 是 Linux
*              的「清除提示」语义，只有 `_hint` 接受。
*            - `enable_irq_wake()` / `disable_irq_wake()`：按 Linux 语义**引用
*              计数**，只在 0→1 与 1→0 时调 `irq_chip.irq_set_wake()`。控制器
*              没实现该回调时回 `-EOPNOTSUPP` 且**不记账**（wake_depth 保持 0）
*              —— 本内核没有电源管理子系统，一条线的唤醒能力只能由控制器
*              自己回答；本层绝不替它答应。`irq_set_wake()` 是不计数的那一档
*              （Linux 同名语义）：直接问控制器。
*            - 唤醒的**硬件**动作（GPC / pinmux / EXTI 唤醒位）属于板级与
*              具体芯片，本层只提供回调与账本；没有回调 = 如实报不支持。
*
*          **共享线与这里的关系**：Linux 的 action chain（一条线挂多个处理器）
*          在 `linux/interrupt.h` 那一层做；本层一条 virq 只有一个「事件流」，
*          事件流里再扇出 action。两层职责不重叠。
*
*          开关：与 `linux/interrupt.h` 一起只在 `ARKRTOS_USE_LINUX_DRV`
*          （且必然 `ARKRTOS_USE_IRQ`）时编入。
*/
#ifndef _LINUX_IRQ_H
#define _LINUX_IRQ_H

#include <linux/types.h>
#include <linux/errno.h>
#include <linux/cpumask.h>

/* 硬件中断号：控制器内部的编号（gpio 的线偏移、GIC 的 INTID）。
 * virq（`irq` 参数）是内核账本里的编号，两者可以不同 —— 见 irqdomain.h。 */
typedef unsigned int irq_hw_number_t;

/* 触发类型。值刻意与 Linux 的 IRQ_TYPE_* 相同：驱动源码里的字面量不用改，
 * 也便于把 DT 里解析出来的 type 直接透传。 */
enum {
    IRQ_TYPE_NONE         = 0x00000000,
    IRQ_TYPE_EDGE_RISING  = 0x00000001,
    IRQ_TYPE_EDGE_FALLING = 0x00000002,
    IRQ_TYPE_EDGE_BOTH    = (IRQ_TYPE_EDGE_FALLING | IRQ_TYPE_EDGE_RISING),
    IRQ_TYPE_LEVEL_HIGH   = 0x00000004,
    IRQ_TYPE_LEVEL_LOW    = 0x00000008,
    IRQ_TYPE_SENSE_MASK   = 0x0000000f,
};

struct irq_domain;
struct irq_desc;

/**
* @brief 一条中断线的控制器侧视图
* @details `hwirq` 是控制器内部编号（gpio 线偏移），`irq` 是内核账本编号。
*          `chip_data` 是驱动私有数据（gpio-mxc 存的是 `struct gpio_chip *`）。
*/
struct irq_data {
    unsigned int     irq;
    irq_hw_number_t  hwirq;
    struct irq_chip *chip;
    struct irq_domain *domain;
    void            *chip_data;
};

/**
* @brief 中断控制器回调
* @details 四个回调都可空：空的语义是「这个控制器没有这一步」，不是「用默认
*          实现」。应答为空 = 写使能位即清挂起（很多 MCU 的 GPIO 就是这样）；
*          屏蔽为空 = 控制器没有 per-line 屏蔽（GICv2 的 SPI 就是这样，它靠
*          优先级/目标核而不是逐线 mask）。
*          **不要**为了填满结构体写空函数：那会让「忘记应答」看起来像
*          「应答过了」。
*/
struct irq_chip {
    const char *name;

    /* 屏蔽这条线（不再接受事件）。 */
    void (*irq_mask)(struct irq_data *data);
    /* 放开这条线（可以重新接受事件）。 */
    void (*irq_unmask)(struct irq_data *data);
    /* 应答（清挂起 / EOI）。 */
    void (*irq_ack)(struct irq_data *data);
    /* 编程触发类型（电平/边沿、极性）。返回 0 = 成功，负 = 不支持该类型。 */
    int  (*irq_set_type)(struct irq_data *data, unsigned int type);

    /* 把这条线设为/取消为唤醒源。返回 0 = 已编程；-EOPNOTSUPP = 这个控制器
     * 没有唤醒通路（例如 i.MX6UL 的 GPIO：唤醒由 GPC 管，不在 GPIO 里）。
     * 为空 = 本层直接回 -EOPNOTSUPP，不记账 —— 见文件头的 fail-closed 说明。 */
    int  (*irq_set_wake)(struct irq_data *data, unsigned int on);
};

/* 事件流处理器：在关中断上下文里跑，desc 里有 irq_data 与 handler_data。 */
typedef void (*irq_flow_handler_t)(struct irq_desc *desc);

/**
* @brief 一条 virq 的事件流描述
* @details 本层只维护「控制器 + 流处理器 + 级联数据」三样；action chain 在
*          `linux/interrupt.h` 那一层，通过内核中断账本间接挂上来。
*/
struct irq_desc {
    struct irq_data     irq_data;
    irq_flow_handler_t  handle_irq;
    void               *handler_data;
    /* enable_irq_wake() 的引用计数：只在 0→1 时调 chip，1→0 时撤销。
     * 控制器不支持时它永远是 0（本层不记账）。 */
    unsigned int        wake_depth;
};

/* ------------------------------------------------------------------
 * 线 → 控制器 的绑定
 * ------------------------------------------------------------------ */

/**
* @brief 给一条 virq 绑定控制器与事件流处理器
* @return 0 成功；-ENOMEM desc 表满；-EINVAL 参数非法
* @details 必须在 `request_irq()` 之前调用：`request_irq` 上使能时走的是这里
*          绑定的 `irq_chip`。
*/
int irq_set_chip_and_handler(unsigned int irq, struct irq_chip *chip,
                             irq_flow_handler_t handle);

/** @brief 绑定的驱动私有数据；查询一条没绑定过的线返回 -EINVAL */
void irq_set_chip_data(unsigned int irq, void *data);

/** @brief 取一条线的 irq_data；没绑定过返回 NULL */
struct irq_data *irq_get_irq_data(unsigned int irq);

/**
* @brief 编程触发类型（电平/边沿/极性）
* @return 0 成功；-ENXIO 该线没有控制器或控制器不实现 set_type；负 = 控制器拒绝
* @note -ENXIO 是「这一档问不出来」，调用方应当据此决定是放弃还是只记录；
*       不要把它当成「设置成功」。
*/
int irq_set_irq_type(unsigned int irq, unsigned int type);

/* ------------------------------------------------------------------
 * 亲和性（单核语义）与唤醒源（引用计数 + 控制器回调）
 * ------------------------------------------------------------------ */

/**
* @brief 给一条线提一个「跑在哪些核上」的提示（Linux 同名，提示不是命令）
* @param m CPU 掩码；NULL = 清除提示（Linux 语义）
* @return 0 接受；-EINVAL 空掩码或不含 CPU0；-ENXIO 该线没有 desc
* @details 本内核单核：带 CPU0 的掩码接受，不带 CPU0 的**拒绝**而不是改写。
*          接受与否都不影响事件流 —— 提示不改变任何硬件状态。
*/
int irq_set_affinity_hint(unsigned int irq, const struct cpumask *m);

/**
* @brief 真正设置一条线的目标核（Linux 同名，这里是单核版）
* @param m CPU 掩码；NULL 是非法（与 Linux 一致：真设置没有「清除」）
* @return 0 接受；-EINVAL 空掩码/不含 CPU0/NULL；-ENXIO 该线没有 desc
*/
int irq_set_affinity(unsigned int irq, const struct cpumask *m);

/**
* @brief 直接问控制器：把这条线设为（on=1）/取消（on=0）唤醒源。不计数
* @return 0 已编程；-EOPNOTSUPP 控制器没有唤醒通路；-ENXIO 该线没有 desc
* @note 要用引用计数请走 `enable_irq_wake()` / `disable_irq_wake()`。
*/
int irq_set_wake(unsigned int irq, unsigned int on);

/**
* @brief 打开一条线的唤醒源（引用计数，Linux 同名）
* @return 0 成功；-EOPNOTSUPP 控制器不支持且**未记账**；负 = 控制器拒绝
*/
int enable_irq_wake(unsigned int irq);

/**
* @brief 关掉一条线的唤醒源（引用计数，Linux 同名）
* @return 0 成功；-EINVAL 本来就没开；负 = 控制器拒绝（计数回滚）
*/
int disable_irq_wake(unsigned int irq);

/** @brief 当前引用计数；没有这条线返回 -ENXIO */
int irq_get_wake_depth(unsigned int irq);

/* ------------------------------------------------------------------
 * 事件流
 * ------------------------------------------------------------------ */

/** @brief 把一条 virq 的事件送进内核中断核心（级联控制器在父线处理器里调）。
 *  没有绑定流处理器时退化为「直接分发」，不会静默丢弃。 */
void generic_handle_irq(unsigned int irq);

void handle_level_irq(struct irq_desc *desc);
void handle_edge_irq(struct irq_desc *desc);
void handle_simple_irq(struct irq_desc *desc);

/* ------------------------------------------------------------------
 * 级联（父线 → 子控制器）
 * ------------------------------------------------------------------ */

/**
* @brief 把一条父线挂上「级联处理器」
* @param handler 形如 `void (*)(struct irq_desc *)`：在里面读子控制器的挂起位，
*                对每一位调 `generic_handle_irq(irq_find_mapping(...))`
* @param data    处理器数据（gpiochip_set_chained_irqchip 传的是 gpio_chip）
* @return 0 成功；负 = 内核账本拒绝（没有控制器覆盖这条线等）
* @details 挂上即上使能（父线的使能就是「子控制器能被听见」）。
*/
int irq_set_chained_handler_and_data(unsigned int irq,
                                     irq_flow_handler_t handler, void *data);

/* 父控制器若有 per-line 屏蔽，级联处理器进入/退出时用它把父线关住/放开；
 * 没有（GICv2）就什么都不做 —— 电平型父线由子控制器的应答撤掉断言。 */
void chained_irq_enter(struct irq_chip *chip, struct irq_desc *desc);
void chained_irq_exit(struct irq_chip *chip, struct irq_desc *desc);

/* 读描述字段（与 Linux 同名，便于驱动源码原样搬） */
static inline unsigned int irq_desc_get_irq(struct irq_desc *desc)
{
    return desc->irq_data.irq;
}

static inline struct irq_chip *irq_desc_get_chip(struct irq_desc *desc)
{
    return desc->irq_data.chip;
}

static inline void *irq_desc_get_handler_data(struct irq_desc *desc)
{
    return desc->handler_data;
}

/* 与 Linux 同名：控制器回调里最常用的两个访问口。 */
static inline irq_hw_number_t irqd_to_hwirq(struct irq_data *data)
{
    return data->hwirq;
}

static inline void *irq_data_get_irq_chip_data(struct irq_data *data)
{
    return data->chip_data;
}

#endif /* _LINUX_IRQ_H */
