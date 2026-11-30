/**
* @file linux/pinctrl/consumer.h
* @brief Linux 驱动 shim：pinctrl 消费者接口（自研，只做「状态」不碰复用寄存器）
* @details Linux 里驱动拿到 `pinctrl` 句柄后，按名字 `"default"` / `"sleep"`
*          选一个状态（`pinctrl_select_state()`），由 SoC 的 pinctrl 驱动去写
*          IOMUX 寄存器。Ark 这一层**只管前半段**：
*
*            - 状态名来自静态 `device_node` 的 `pinctrl-names` 属性
*              （NUL 分隔的字符串序列，与 Linux DT 同形）；
*            - `pinctrl_select_state()` 把**状态名**交给板级注册的 apply 回调；
*            - 回调由板级代码提供（`arkrtos_ldrv_pinctrl_set_apply()`），它才
*              知道本 SoC 的 IOMUX 寄存器在哪、某个状态该写什么。
*
*          于是内核核心**不认识任何芯片**：换 SoC 只换板级 apply 回调；没有
*          注册回调的板子 `pinctrl_select_state()` 返回 `-ENOTSUP`，绝不假装
*          成功（假装成功会让驱动以为引脚已复用，实际还是复位默认功能）。
*
*          边界：没有设备树 phandle、没有 `pinctrl-0/1` 引用链、没有
*          `pinctrl_map` / `pinctrl_register()`（那是 pinctrl 驱动侧的事，属于
*          板级）；没有 `pinctrl_gpio_direction_*`；`pinctrl-names` 最多 4 项
*          （超出 `-E2BIG`），名字总长受属性表长度限制（静态 C 表，板级分配）。
*/
#ifndef _LINUX_PINCTRL_CONSUMER_H
#define _LINUX_PINCTRL_CONSUMER_H

#include <linux/types.h>

struct device;
struct pinctrl;
struct pinctrl_state;

/* 与 Linux 同名同义：没有 of_node / 没有 `pinctrl-names` → `-ENOENT`；
 * 属性形状不对（空名字、末尾缺 NUL）→ `-EINVAL`；状态超过 4 项 → `-E2BIG`；
 * 堆耗尽 → `-ENOMEM`。 */
struct pinctrl *pinctrl_get(struct device *dev);
struct pinctrl *devm_pinctrl_get(struct device *dev);
void pinctrl_put(struct pinctrl *p);
void devm_pinctrl_put(struct pinctrl *p);

/* 找不到状态名 → `-ENODEV`（Linux 同）。 */
struct pinctrl_state *pinctrl_lookup_state(struct pinctrl *p, const char *name);

/* 成功 = 板级回调返回 0；没有板级回调 → `-ENOTSUP`；`state` 不属于 `p` →
 * `-EINVAL`（防止拿 A 设备的状态去配 B 设备的引脚）。 */
int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *state);

#endif /* _LINUX_PINCTRL_CONSUMER_H */
