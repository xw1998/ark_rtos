/**
* @file linux/gpio/driver.h
* @brief Linux 驱动 shim：GPIO 控制器注册（自研）
* @details `gpio_chip` 的字段与回调命名跟 Linux 一致，控制器驱动照 Linux 写。
*          Ark 侧只有一张 8 槽的 chip 表，`base` 由驱动指定（-1 表示由总线
*          顺序分配），编号 = base + offset，上限 256 个 GPIO。
*
*          必须实现的回调：`direction_input` / `direction_output` / `get` / `set`；
*          `request` / `free` 可选（缺省即直接放行）。`get_direction` 可选。
*          `to_irq` 缺省返回 -ENOSYS。
*
*          **中断（`gpiochip_irqchip_add`）**：控制器的子线映射成内核 virq 的
*          方式与 Linux 一致 —— 建一个线性 `irq_domain`，`hwirq` = 线偏移，
*          `virq` 从内核账本的动态区切一块。`gpiochip_irqchip_add()` 之后
*          `to_irq`（或 `gpiochip_to_irq`）就能查到 virq；父线的级联用
*          `gpiochip_set_chained_irqchip()`。
*          没调 `gpiochip_irqchip_add()` 的控制器保持「没有中断」：
*          `gpio_to_irq()` 回 -ENOSYS，不猜编号。
*/
#ifndef _LINUX_GPIO_DRIVER_H
#define _LINUX_GPIO_DRIVER_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>

struct gpio_chip {
    const char *label;
    struct device *parent;
    int base;
    int ngpio;
    void *data;                 /* gpiochip_add_data() 的第二参数，见 gpiochip_get_data */
    int (*request)(struct gpio_chip *chip, unsigned offset);
    void (*free)(struct gpio_chip *chip, unsigned offset);
    int (*get_direction)(struct gpio_chip *chip, unsigned offset);
    int (*direction_input)(struct gpio_chip *chip, unsigned offset);
    int (*direction_output)(struct gpio_chip *chip, unsigned offset, int value);
    int (*get)(struct gpio_chip *chip, unsigned offset);
    void (*set)(struct gpio_chip *chip, unsigned offset, int value);
    int (*to_irq)(struct gpio_chip *chip, unsigned offset);
    struct irq_domain *irqdomain;  /* gpiochip_irqchip_add() 建的域；没有 = 没中断 */
    unsigned int irq_base;         /* 本控制器第一条 virq（诊断用） */
};

int  gpiochip_add_data(struct gpio_chip *chip, void *data);
void gpiochip_remove(struct gpio_chip *chip);
int  gpiochip_get_base(const struct gpio_chip *chip);

/* 与 Linux 同名的驱动数据访问口：探测时 `gpiochip_add_data(&chip, port)` 存，
 * 回调/处理器里 `gpiochip_get_data(chip)` 取。 */
void *gpiochip_get_data(struct gpio_chip *chip);

/**
* @brief 把一个 gpio_chip 的子线接到中断子系统的线性域上
* @param irqchip      每条子线的控制器回调（mask/unmask/ack/set_type）
* @param first_irq    Linux 的历史参数；本层 virq 由域分配，传 0
* @param handler      事件流处理器（电平型用 handle_level_irq）
* @param default_type 初始触发类型（IRQ_TYPE_NONE = 让驱动/DT 后面再设）
* @return 0 成功；-EINVAL 参数非法；-EBUSY 已加过；-ENOMEM 域/virq 空间不足
* @details 失败时把已建的一半（域、映射、desc）整条回卷：留半个中断域的
*          控制器，`gpio_to_irq()` 会返回一些能查到的 virq，而它们永远不触发。
*/
int gpiochip_irqchip_add(struct gpio_chip *chip, struct irq_chip *irqchip,
                         unsigned int first_irq, irq_flow_handler_t handler,
                         unsigned int default_type);

/**
* @brief 把父中断线挂上级联处理器（子控制器的事件由它在父线处理里分发）
* @param irqchip        子控制器的 irq_chip（Linux 同签名，本层只用它做记录）
* @param parent_irq     父线 virq（GIC 上 GPIO 的合并中断）
* @param parent_handler 形如 `void (*)(struct irq_desc *)`
* @return 0 成功；负 = 内核账本拒绝
*/
int gpiochip_set_chained_irqchip(struct gpio_chip *chip,
                                 struct irq_chip *irqchip,
                                 unsigned int parent_irq,
                                 irq_flow_handler_t parent_handler);

/** @brief 反向操作：拆掉域与级联（设备卸载时调） */
void gpiochip_irqchip_remove(struct gpio_chip *chip);

#endif /* _LINUX_GPIO_DRIVER_H */
