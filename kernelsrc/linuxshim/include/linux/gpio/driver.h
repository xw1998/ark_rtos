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
*/
#ifndef _LINUX_GPIO_DRIVER_H
#define _LINUX_GPIO_DRIVER_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/errno.h>

struct gpio_chip {
    const char *label;
    struct device *parent;
    int base;
    int ngpio;
    int (*request)(struct gpio_chip *chip, unsigned offset);
    void (*free)(struct gpio_chip *chip, unsigned offset);
    int (*get_direction)(struct gpio_chip *chip, unsigned offset);
    int (*direction_input)(struct gpio_chip *chip, unsigned offset);
    int (*direction_output)(struct gpio_chip *chip, unsigned offset, int value);
    int (*get)(struct gpio_chip *chip, unsigned offset);
    void (*set)(struct gpio_chip *chip, unsigned offset, int value);
    int (*to_irq)(struct gpio_chip *chip, unsigned offset);
};

int  gpiochip_add_data(struct gpio_chip *chip, void *data);
void gpiochip_remove(struct gpio_chip *chip);
int  gpiochip_get_base(const struct gpio_chip *chip);

#endif /* _LINUX_GPIO_DRIVER_H */
