/**
* @file linux/gpio/consumer.h
* @brief Linux 驱动 shim：GPIO 描述符（descriptor）消费者 API（自研）
* @details 这是驱动**应该**用的那一套（Linux 4.5+ 起 `gpiod_*` 取代 `gpio_*`）：
*          驱动不关心全局编号，只拿一个 `struct gpio_desc *`，方向、电平、
*          active-low 全部由描述符携带。Ark 上它与编号 API 共用同一张 chip 表
*          和同一份 request 记账，两条路可以混用，但同一个 GPIO 不能同时被
*          两边各申请一次（第二次 `-EBUSY`）。
*
*          **描述符从哪来**：Ark 的 MCU 档没有 FDT，设备树是静态 C 表
*          （见 `<linux/of.h>`），也没有 phandle。因此 `gpios` 属性按**两格一个
*          描述符**的约定写死：`<全局编号, 标志>`，标志 0 = active high、
*          1 = active low（与 Linux `GPIO_ACTIVE_LOW` 同值）。这与 Linux 的
*          `<&controller offset flags>` 形状一致，只是用全局编号代替了 phandle
*          ——没有 phandle 解引用，就没有"驱动拿到错节点"的可能。
*          `con_id` 为 "reset" 时属性名是 `reset-gpios`，为 NULL 时是 `gpios`。
*
*          **一组描述符**：`gpiod_get_array()` 把 `gpios` 属性里的全部描述符
*          一次取回（`struct gpio_descs` 的 `ndescs` + 柔性数组），任一个失败
*          就整组回卷，不留"半个数组"；`devm_` 版本挂第五张 devres 表，卸载时
*          整组退回。
*
*          **硬件消抖**：`gpiod_set_debounce(desc, usec)` 只做检查与派发，
*          真正写寄存器的是板级钩子（`arkrtos_ldrv_gpio_debounce_set_apply()`，
*          见 `<arkrtos_ldrv.h>`）。没有钩子返回 `-ENOTSUP`，**不**用软件延时
*          假装消抖。`usec == 0` 表示关闭。
*
*          **gpio-hog**：Linux 用控制器节点的 `gpio-hog` 子节点表达；静态设
*          备树没有子节点遍历（见 `<linux/of.h>`），所以改在控制器节点上用属性
*          表达：`gpio-hog`（布尔，存在即启用）+ `gpios`（N 组
*          `<控制器内偏移, 标志>`，标志 bit0 = ACTIVE_LOW）+ `input` /
*          `output-low` / `output-high` 恰有其一。`gpiochip_add_data()` 登记
*          成功后自动申请并锁方向/电平；hog 失败整个 chip 注册回卷。
*
*          **其它边界**：没有 open-drain 的硬件语义（`GPIOD_OUT_LOW_OPEN_DRAIN`
*          与 `GPIOD_OUT_LOW` 等价，**不假装**支持开漏）；不睡眠也不真睡眠
*          （`cansleep` 版本直接转发，返回 0）。`gpiod_to_irq()` 依赖 chip 的
*          `to_irq` 回调，没有就返回 `-ENOSYS` ——不猜编号。
*/
#ifndef _LINUX_GPIO_CONSUMER_H
#define _LINUX_GPIO_CONSUMER_H

#include <linux/types.h>
#include <linux/errno.h>

struct device;
struct device_node;

/* 与 Linux 的 include/linux/gpio/consumer.h 同值。 */
#define GPIO_ACTIVE_HIGH 0
#define GPIO_ACTIVE_LOW  1

enum gpiod_flags {
    GPIOD_ASIS = 0,                       /* 不碰方向 */
    GPIOD_IN = 1,                         /* 申请后设输入 */
    GPIOD_OUT_LOW = 2,                    /* 设输出并驱动 0 */
    GPIOD_OUT_HIGH = 3,                   /* 设输出并驱动 1 */
    GPIOD_OUT_LOW_OPEN_DRAIN = 4,         /* 与 OUT_LOW 等价（无开漏硬件语义） */
    GPIOD_OUT_HIGH_OPEN_DRAIN = 5         /* 与 OUT_HIGH 等价 */
};

struct gpio_desc;

struct gpio_desc *gpiod_get(struct device *dev, const char *con_id,
                            enum gpiod_flags flags);
struct gpio_desc *gpiod_get_index(struct device *dev, const char *con_id,
                                  unsigned int idx, enum gpiod_flags flags);
/* optional：属性不存在返回 NULL（不是错误），其余错误照常返回。 */
struct gpio_desc *gpiod_get_optional(struct device *dev, const char *con_id,
                                     enum gpiod_flags flags);
struct gpio_desc *gpiod_get_index_optional(struct device *dev, const char *con_id,
                                           unsigned int idx, enum gpiod_flags flags);

void gpiod_put(struct gpio_desc *desc);

struct gpio_desc *devm_gpiod_get(struct device *dev, const char *con_id,
                                 enum gpiod_flags flags);
struct gpio_desc *devm_gpiod_get_index(struct device *dev, const char *con_id,
                                       unsigned int idx, enum gpiod_flags flags);
struct gpio_desc *devm_gpiod_get_optional(struct device *dev, const char *con_id,
                                          enum gpiod_flags flags);
struct gpio_desc *devm_gpiod_get_index_optional(struct device *dev,
                                                const char *con_id,
                                                unsigned int idx,
                                                enum gpiod_flags flags);
void devm_gpiod_put(struct device *dev, struct gpio_desc *desc);

int  gpiod_direction_input(struct gpio_desc *desc);
int  gpiod_direction_output(struct gpio_desc *desc, int value);
int  gpiod_get_value(const struct gpio_desc *desc);
int  gpiod_get_value_cansleep(const struct gpio_desc *desc);
int  gpiod_get_raw_value(const struct gpio_desc *desc);
int  gpiod_get_raw_value_cansleep(const struct gpio_desc *desc);
void gpiod_set_value(struct gpio_desc *desc, int value);
void gpiod_set_value_cansleep(struct gpio_desc *desc, int value);
void gpiod_set_raw_value(struct gpio_desc *desc, int value);
void gpiod_set_raw_value_cansleep(struct gpio_desc *desc, int value);

int  gpiod_to_irq(const struct gpio_desc *desc);
int  gpiod_is_active_low(const struct gpio_desc *desc);
int  gpiod_cansleep(const struct gpio_desc *desc);
/* 该 dev 上 con_id 属性里有多少个描述符（单元格数 / 2）。 */
int  gpiod_count(struct device *dev, const char *con_id);

/* 一组描述符。`desc[]` 是柔性数组：`ndescs` 个指针紧跟在结构体后面，
 * 一次 kmalloc 分配（与 Linux 的 for_each_gpio_desc 用法一致）。 */
struct gpio_descs {
    unsigned int       ndescs;
    struct gpio_desc  *desc[];
};

/* 取 `con_id` 属性里的全部描述符。属性不存在返回 -ENOENT；任一个取不到时
 * 已取到的全部退回再返回该错误 —— 不许把"半个数组"交给驱动。 */
struct gpio_descs *gpiod_get_array(struct device *dev, const char *con_id,
                                   enum gpiod_flags flags);
void gpiod_put_array(struct gpio_descs *descs);

struct gpio_descs *devm_gpiod_get_array(struct device *dev, const char *con_id,
                                        enum gpiod_flags flags);
void devm_gpiod_put_array(struct device *dev, struct gpio_descs *descs);

/* 硬件消抖：`debounce` 单位微秒，0 = 关闭。没有板级钩子 -> -ENOTSUP。 */
int gpiod_set_debounce(struct gpio_desc *desc, unsigned int debounce);

#endif /* _LINUX_GPIO_CONSUMER_H */
