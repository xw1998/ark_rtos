/**
* @file linux/clk.h
* @brief Linux 驱动 shim：时钟（自研）
* @details i.MX6UL 的 GPIO 时钟由 CCM 控制，QEMU 的 `mcimx6ul-evk` 没有 CCM
*          模型（CCM 寄存器读回 0，写不生效），时钟在复位后即为开。所以这里：
*            - `clk_get()` / `devm_clk_get()` 返回一个非 NULL 的哑句柄
*              （Linux 驱动普遍写 `IS_ERR(clk)` 判断，返回 NULL 会被判成错误）；
*            - `clk_prepare_enable()` / `clk_disable_unprepare()` 返回 0；
*            - `clk_get_rate()` 返回 0，**不是**编一个数：0 明确表示"这一档
*              不知道速率"，驱动不得用它做分频计算（gpio-mxc 不用）。
*          真机上要接 CCM 时，把这三个函数换成对 CCM 寄存器的读写即可，驱动不动。
*/
#ifndef _LINUX_CLK_H
#define _LINUX_CLK_H

#include <linux/types.h>
#include <linux/device.h>

struct clk {
    u32 dummy;
};

struct clk *clk_get(struct device *dev, const char *id);
struct clk *devm_clk_get(struct device *dev, const char *id);
int  clk_prepare_enable(struct clk *clk);
void clk_disable_unprepare(struct clk *clk);
u32  clk_get_rate(struct clk *clk);

#endif /* _LINUX_CLK_H */
