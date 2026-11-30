/**
* @file linux/printk.h
* @brief Linux 驱动 shim：打印（自研）
* @details 驱动里最常见的 `dev_info(&pdev->dev, "...")` / `pr_err(...)` 落到
*          `arkrtos_ldrv_printf()`：一个只支持 %s %d %u %x %lx %c %% 的极简
*          格式化器（目标上不带 libc），输出走 `arkrtos_ldrv_console_write()`
*          钩子（板级/示例注册），没有钩子时静默 —— 驱动不能因为没控制台就
*          崩，也不能偷偷借 stdio。
*/
#ifndef _LINUX_PRINTK_H
#define _LINUX_PRINTK_H

#include <linux/types.h>

#define KERN_EMERG   "<0>"
#define KERN_ALERT   "<1>"
#define KERN_CRIT    "<2>"
#define KERN_ERR     "<3>"
#define KERN_WARNING "<4>"
#define KERN_NOTICE  "<5>"
#define KERN_INFO    "<6>"
#define KERN_DEBUG   "<7>"

/* 由 arkrtos_ldrv.c 提供：返回写出的字节数（不计 '\0'）。
 * 两条入口共用同一个格式化器：`dev_printf` 先打 `name: ` 前缀（Linux 的
 * dev_* 就是这样带设备名的）。行尾恰好一个换行：fmt 自带 '\n' 时不再补。 */
int arkrtos_ldrv_printf(const char *fmt, ...);
int arkrtos_ldrv_dev_printf(const char *name, const char *fmt, ...);

#define printk(...)         arkrtos_ldrv_printf(__VA_ARGS__)
#define pr_emerg(fmt, ...)  arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)
#define pr_alert(fmt, ...)  arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)
#define pr_crit(fmt, ...)   arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)
#define pr_err(fmt, ...)    arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)
#define pr_warn(fmt, ...)   arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)
#define pr_notice(fmt, ...) arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)
#define pr_info(fmt, ...)   arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)
#define pr_debug(fmt, ...)  arkrtos_ldrv_printf(fmt, ##__VA_ARGS__)

/* 设备级：Linux 的 `dev_err(&pdev->dev, ...)` 形态。dev_name() 来自
 * linux/device.h（驱动都经 platform_device.h 间接包含）。 */
#define dev_emerg(dev, fmt, ...)  arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)
#define dev_alert(dev, fmt, ...)  arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)
#define dev_crit(dev, fmt, ...)   arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)
#define dev_err(dev, fmt, ...)    arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)
#define dev_warn(dev, fmt, ...)   arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)
#define dev_notice(dev, fmt, ...) arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)
#define dev_info(dev, fmt, ...)   arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)
#define dev_dbg(dev, fmt, ...)    arkrtos_ldrv_dev_printf(dev_name(dev), fmt, ##__VA_ARGS__)

#endif /* _LINUX_PRINTK_H */
