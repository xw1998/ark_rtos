/**
* @file linux/irqdomain.h
* @brief Linux 驱动 shim：线性中断域（hwirq ↔ virq 的翻译表）
* @details 为什么需要它：一个 GPIO 控制器有 32 条子线，每条线在控制器内部
*          叫 0..31（hwirq），但内核账本里每条线要一个**全局唯一**编号（virq）。
*          5 路 GPIO 的 hwirq 都是 0..31，直接拿 hwirq 当 virq 会互相覆盖 ——
*          上一版驱动就是这么错的（`to_irq = 合并中断号 + 偏移`，bank0 的
*          66..97 与 bank1 的 67..98 重叠，非零号上两个 bank 抢同一个数）。
*
*          Linux 的解法是 irq_domain：控制器注册一个域，域负责
*          `hwirq → virq`。本层只实现**线性域**一种（`irq_domain_add_linear`）：
*          域覆盖一段连续的 hwirq，virq = base + hwirq，不做树、不做 phandle
*          翻译。树形域存在的理由是「稀疏编号 + 多级总线」；片上 GPIO 没有
*          这两种情况，实现它只会得到一套没人验证的分支。
*
*          **virq 从哪来**：内核账本的本体（GIC）占 0..N-1，域从
*          `ARKRTOS_IRQ_DOMAIN_BASE`（默认 160）往上**顺序切块**，每建一个域
*          切走 `size` 条。切块的账是单调的（只增不减），注销的域不会把编号
*          还给别人 —— 复用一个已注销域的 virq，会让「上一个驱动忘了 free_irq」
*          这种错误变成「新驱动的处理器被旧中断调用」。
*
*          **为什么在 add 时就把线**全部**建出来**（Linux 是懒创建）：本层没有
*          「virq → desc」的懒分配路径，而 gpiochip 的某条线在用之前必须已经
*          能被 `gpio_to_irq()` 查到。32 条 × 5 路 = 160 条静态账，代价比一条
*          运行期失败路径便宜。
*
*          边界：`xlate` 不做 DT 解析的通用实现（没有 phandle）；`size` 上限
*          64（位图一个字宽，见 irq.c 的实现注释）；`revmap` 只有一个方向。
*/
#ifndef _LINUX_IRQDOMAIN_H
#define _LINUX_IRQDOMAIN_H

#include <linux/types.h>
#include <linux/errno.h>
#include <linux/irq.h>
#include <linux/of.h>

struct irq_domain;

/**
* @brief 域回调（都可空）
* @details `xlate` 留给将来接 DT；本层不调用它（没有 phandle 就没有翻译输入）。
*          `map` 在创建映射时调用一次：驱动可以在这里校验 hwirq 范围、给
*          irq_data 填 chip。`unmap` 在注销域时对每条已建映射调用一次。
*/
struct irq_domain_ops {
    int  (*xlate)(struct irq_domain *d, struct device_node *node,
                  const u32 *intspec, unsigned int intsize,
                  unsigned long *out_hwirq, unsigned int *out_type);
    int  (*map)(struct irq_domain *d, unsigned int virq, irq_hw_number_t hwirq);
    void (*unmap)(struct irq_domain *d, unsigned int virq);
};

struct irq_domain {
    const char                *name;       /* 静态字符串（诊断用） */
    const struct irq_domain_ops *ops;
    void                      *host_data;  /* 域所属控制器（gpio 传 gpio_chip） */
    struct device_node        *of_node;
    unsigned int               size;       /* hwirq 个数（= 切走的 virq 条数） */
    unsigned int               virq_base;  /* 本域第一条 virq */
    u32                        mapped[2];  /* 已建映射位图（size ≤ 64） */
};

/**
* @brief 建一个线性域并切走 virq 区间
* @return 域指针；失败返回 NULL（参数非法 / 域表满 / virq 空间不足 / size > 64）
* @details 成功后立刻在内核账本里登记一个覆盖 `[virq_base, virq_base+size)`
*          的控制器：**域的使能/应答就是这条线 irq_chip 的 unmask/mask/ack**。
*          登记失败会把切走的编号退回去并返回 NULL —— 不留「半个域」。
*/
struct irq_domain *irq_domain_add_linear(struct device_node *of_node,
                                         unsigned int size,
                                         const struct irq_domain_ops *ops,
                                         void *host_data);

/**
* @brief 注销域（取消内核账本里的控制器，清掉本域各线的 desc）
* @return 0 成功；-EBUSY 还有线挂着处理器（先 free_irq）；-EINVAL 不是本层建的域
* @note Linux 是 `void`；这里返回 int，因为「注销失败」必须能被看见：静默失败
*       会让新域复用旧 virq 时撞上旧 desc。
*/
int irq_domain_remove(struct irq_domain *domain);

/**
* @brief 取 hwirq 对应的 virq，没有就建一个
* @return virq（> 0）；失败返回 0（Linux 同口径：0 不是合法 virq）
*/
unsigned int irq_create_mapping(struct irq_domain *domain,
                                irq_hw_number_t hwirq);

/** @brief 只查不建：已建返回 virq，未建返回 0 */
unsigned int irq_find_mapping(struct irq_domain *domain,
                              irq_hw_number_t hwirq);

/** @brief 域的驱动数据（gpio 层取 gpio_chip 用） */
static inline void *irq_domain_get_of_node(struct irq_domain *d)
{
    return d->of_node;
}

#endif /* _LINUX_IRQDOMAIN_H */
