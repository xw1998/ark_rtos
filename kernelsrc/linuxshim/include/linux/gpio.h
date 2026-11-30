/**
* @file linux/gpio.h
* @brief Linux 驱动 shim：GPIO 消费者 API（自研）
* @details 编号即"chip base + offset"（与 Linux 非描述符接口相同）。请求/释放
*          记账、方向与电平都落到 chip 的回调上；编号非法、未申请就设方向、
*          chip 没有对应回调，全部返回负 errno，**不静默**。
*
*          本头只放编号 API；描述符接口见 `<linux/gpio/consumer.h>`（`gpiod_*`、
*          `gpiod_get_array()`、`gpiod_set_debounce()`），两者共用同一份 chip
*          表与 request 记账。`gpio-hog` 由 `gpiochip_add_data()` 在登记时按
*          控制器节点属性自动申请（见 consumer.h 的说明），驱动不必调用任何
*          编号 API。`gpio_to_irq` 在 QEMU 的 i.MX GPIO 上返回 -ENOSYS（模型
*          不实现中断）。
*/
#ifndef _LINUX_GPIO_H
#define _LINUX_GPIO_H

#include <linux/types.h>
#include <linux/errno.h>

#define GPIOF_DIR_OUT   (0u << 0)
#define GPIOF_DIR_IN    (1u << 0)
#define GPIOF_INIT_LOW  (0u << 1)
#define GPIOF_INIT_HIGH (1u << 1)

int  gpio_request(unsigned gpio, const char *label);
void gpio_free(unsigned gpio);
int  gpio_direction_input(unsigned gpio);
int  gpio_direction_output(unsigned gpio, int value);
int  gpio_get_value(unsigned gpio);
int  gpio_get_direction(unsigned gpio);
void gpio_set_value(unsigned gpio, int value);
int  gpio_get_value_cansleep(unsigned gpio);
void gpio_set_value_cansleep(unsigned gpio, int value);
int  gpio_to_irq(unsigned gpio);
int  gpio_is_valid(int gpio);
int  gpio_export(unsigned gpio, bool direction_may_change);

#endif /* _LINUX_GPIO_H */
