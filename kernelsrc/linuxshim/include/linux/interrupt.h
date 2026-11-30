/**
* @file linux/interrupt.h
* @brief Linux 驱动 shim：中断申请（request_irq 一族）
* @details 这一层不是"接口摆设"：`request_irq` 直接把 Linux 驱动的处理器挂到
*          **内核中断账本**（`arkrtos_irq.c`，由 ARKRTOS_USE_IRQ 打开）上，
*          线号、使能/屏蔽、应答全部走那条真链路。所以：
*
*          - 命中/未命中是有语义的：处理器返回 `IRQ_NONE` 表示"不是我"，内核
*            记 unclaimed（与 Linux 的 spurious 记法同口径）；返回 `IRQ_HANDLED`
*            交给驱动；**没有 IRQ_WAKE_THREAD**，threaded IRQ 一律 -ENOSYS。
*          - `IRQF_SHARED` **不支持**：内核账本一条线一个处理器。传了它返回
*            -EINVAL 而不是"编过但只调第一个"。共享要自己在一层里聚合。
*          - `flags` 里的触发类型（IRQF_TRIGGER_*）只做**记录**与一致性检查：
*            真正的触发类型由板级/控制器在登记线号时定，驱动改不了；这里若
*            发现驱动声明与已生效配置矛盾，返回 -EINVAL（Linux 上有同样语义的
*            "irq 已被占用"冲突检测）。
*          - `devm_request_irq()` 走 devres：设备 unbind 时自动 free_irq，
*            不需要驱动在 remove 里逐条拆（拆漏在 MCU 上表现为"重启后中断
*            再也不来"，因为线号还挂着一个已经失效的处理器）。
*
*          线号口径与 `platform_get_irq()` 一致：**全局扁平编号**，板级静态表里
*          `IORESOURCE_IRQ` 的值就是账本下标，不做 phandle 翻译。
*/
#ifndef _LINUX_INTERRUPT_H
#define _LINUX_INTERRUPT_H

#include <linux/types.h>
#include <linux/errno.h>

struct device;

typedef enum {
    IRQ_NONE = 0,          /* 不是我（不是我的设备/不是我的线） */
    IRQ_HANDLED = 1,       /* 我处理了 */
    IRQ_WAKE_THREAD = 2    /* 唤醒线程化下半部 —— 本 shim 不支持 */
} irqreturn_t;

typedef irqreturn_t (*irq_handler_t)(int irq, void *dev_id);

/* 触发类型（只做记录与冲突检查，不写硬件） */
#define IRQF_TRIGGER_NONE      0x00000000u
#define IRQF_TRIGGER_RISING    0x00000001u
#define IRQF_TRIGGER_FALLING   0x00000002u
#define IRQF_TRIGGER_HIGH      0x00000004u
#define IRQF_TRIGGER_LOW       0x00000008u
#define IRQF_TRIGGER_MASK      (IRQF_TRIGGER_HIGH | IRQF_TRIGGER_LOW | \
                                IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING)
/* 行为位 */
#define IRQF_SHARED            0x00000080u  /* 不支持（见文件头） */
#define IRQF_PROBE_SHARED      0x00000100u
#define IRQF_ONESHOT           0x00002000u  /* 只对 threaded IRQ 有意义 */
#define IRQF_NO_SUSPEND        0x00004000u
#define IRQF_NO_THREAD         0x00010000u

/**
* @brief 申请一条中断线并挂上处理器
* @param irq     线号（与 platform_get_irq() 同一口径）
* @param handler 处理器；返回 IRQ_HANDLED 表示认领
* @param flags   IRQF_* 位（触发类型、SHARED 等）
* @param name    名字（静态字符串，账本只存指针）
* @param dev_id  传给处理器的参数，也是 free_irq 的配对凭据
* @return 0 成功；-EINVAL 参数非法/共享线/触发类型冲突；-EBUSY 已有人占；
*         -ENODEV 该线没有控制器；-ERANGE 线号越界；-ENOSYS 内核中断核心未开
*/
int request_irq(unsigned int irq, irq_handler_t handler, unsigned long flags,
                const char *name, void *dev_id);

/**
* @brief 释放中断线
* @param dev_id 与 request_irq 相同的凭据（Linux 语义：不匹配不释放）
* @note 这条线不归你（dev_id 不匹配）时静默返回 —— 与 Linux 行为一致：
*       free_irq 没有返回值，语义靠 dev_id 配对保证。
*/
void free_irq(unsigned int irq, void *dev_id);

/** @brief 允许该线中断（嵌套计数减一，减到 0 才真正开） */
void enable_irq(unsigned int irq);

/** @brief 屏蔽该线中断（嵌套计数加一）；不等待正在执行的处理器 */
void disable_irq_nosync(unsigned int irq);

/** @brief 屏蔽该线中断（本 shim 上等价于 nosync：不阻塞调度） */
void disable_irq(unsigned int irq);

/** @brief 该线当前是否挂着本 shim 的处理器（1 = 是） */
int irq_is_requested(unsigned int irq);

/** @brief devres 版本：设备 unbind 时自动 free_irq */
int devm_request_irq(struct device *dev, unsigned int irq, irq_handler_t handler,
                     unsigned long flags, const char *name, void *dev_id);

#endif /* _LINUX_INTERRUPT_H */
