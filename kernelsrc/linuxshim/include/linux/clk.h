/**
* @file linux/clk.h
* @brief Linux 驱动 shim：时钟（自研）
* @details 时钟是驱动"能不能动"的前提，但**速率从哪来**强依赖 SoC（CCM / CRG /
*          时钟树拓扑各不相同）。所以这一层分成两半：
*            - 内核侧只管**句柄生命周期与引用计数**：`clk_get()` 按 (dev, id)
*              合并成同一个句柄、引用计数 +1，`clk_put()` 归零才回收；
*              `clk_prepare()`/`clk_enable()` 各记一层深度，`clk_is_enabled()`
*              读 enable 深度，`clk_unprepare()`/`clk_disable()` 在不平衡时
*              只记账（`unbalanced`）不改状态 —— Linux 的这两个函数是 void，
*              没有回错通道，这正是它们最容易掩盖驱动 bug 的地方，这里把
*              次数暴露成读数；
*            - **速率与门控交板级 ops**（`arkrtos_ldrv_clk_ops`，见
*              `arkrtos_ldrv.h`）。没装 ops 时 `clk_get_rate()` 回 0（= 这一档
*              不知道速率，驱动不得拿它做分频计算）、`clk_set_rate()` 回
*              `-ENOTSUP`、`clk_round_rate()` 回负值 —— 都是响亮的"不知道"，
*              不编一个数，也不假装改成功。
*
*          为什么保留 Linux 的写法而不是换一套更"诚实"的签名：驱动是现成的
*          Linux 源码，`IS_ERR(clk)` / `clk_prepare_enable(clk)` / `clk_get_rate()`
*          这些调用形状一动不动才是移植的意义。唯一有意偏差是
*          `clk_round_rate()` 用 `int32` 返回、负值即 errno（Linux 是 unsigned
*          long 里塞负值），调用方按 `IS_ERR_VALUE()` 判。
*
*          句柄池是链接期定长（4 个），满了 `clk_get()` 回 `-ENOMEM`；同名的
*          第二个 `clk_get()` 复用同一个句柄、只涨引用计数。
*/
#ifndef _LINUX_CLK_H
#define _LINUX_CLK_H

#include <linux/types.h>
#include <linux/device.h>

struct clk;          /* 不透明：驱动只持指针，内部结构属本层实现 */

struct clk *clk_get(struct device *dev, const char *id);
struct clk *devm_clk_get(struct device *dev, const char *id);
/* 可选时钟：设备树里没写这个时钟名时 Linux 回 NULL（不是错误）。这里同义：
 * 板级 ops 不认这个 id 时回 NULL；其余失败照旧回 ERR_PTR。 */
struct clk *devm_clk_get_optional(struct device *dev, const char *id);
void clk_put(struct clk *clk);

int  clk_prepare(struct clk *clk);
void clk_unprepare(struct clk *clk);
int  clk_enable(struct clk *clk);
void clk_disable(struct clk *clk);
int  clk_prepare_enable(struct clk *clk);
void clk_disable_unprepare(struct clk *clk);
int  clk_is_enabled(struct clk *clk);

u32  clk_get_rate(struct clk *clk);
int  clk_set_rate(struct clk *clk, u32 hz);
int32 clk_round_rate(struct clk *clk, u32 hz);   /* 负值 = -errno */
const char *clk_get_name(const struct clk *clk);

#endif /* _LINUX_CLK_H */
