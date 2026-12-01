/**
* @file drvgpio_stm32.h
* @brief STM32F427 GPIO + EXTI 驱动的板级接口
* @details 驱动本身是 Linux 写法（`platform_driver` + `gpio_chip` + `irq_chip`），
*          这三条是**板级**才需要知道的：登记设备、把一个 bank 的引脚接到
*          EXTI 线、以及查询控制器的探测读数。内核核心与 shim 一行都不认这些。
*
*          开关：`ARKRTOS_USE_LINUX_DRV`（默认 0）。关档时实现文件编成空 TU，
*          这些符号一个都不存在 —— 所以板级调用点必须自己包在同一个开关里。
*
* @author xw
* @date 2026.12.01
*/
#ifndef __DRVGPIO_STM32_H__
#define __DRVGPIO_STM32_H__

#include "arkrtos_def.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 与 shim 的开关一致：关档时连声明都不留，免得"声明在、符号不在"的链接坑
 * 被推迟到链接期才炸。 */
#if (ARKRTOS_USE_LINUX_DRV == 1)

/**
* @brief 板级登记：把一个 GPIO 控制器（11 个 bank）+ EXTI 挂上 platform 总线
* @return 0 成功；负 = 总线拒绝（设备/驱动账本满等）
* @note 登记只入表；真正的 probe 由 `arkrtos_ldrv_init()` 统一做。
*/
int  stm32_gpio_board_register(void);

/** @brief 反向：注销平台设备（还没 probe 的队列项才会被摘掉） */
void stm32_gpio_board_unregister(void);

/**
* @brief 把某个 bank 的第 pin 号引脚接到 EXTI 第 pin 号线
* @param bank 0 = GPIOA .. 10 = GPIOK
* @param pin  0..15
* @return 0 成功；-ENODEV 控制器还没 probe；-EINVAL 越界；
*         -EBUSY 这条线已经被另一个 bank 占了（EXTI 线是片内独占资源）
* @details 这是 Linux 里 pinctrl 的活。做成显式调用而不是让 `gpio_to_irq()`
*          顺手改寄存器：查询口不该有配置副作用。
*/
int  stm32_gpio_route_exti(unsigned int bank, unsigned int pin);

/**
* @brief 读一路 bank 的方向/电平/中断使能（演示与门禁对账用）
* @return 0 成功；-ENODEV 控制器还没 probe
*/
int  stm32_gpio_stat(unsigned int bank, uint32 *moder, uint32 *idr, uint32 *odr,
                     uint32 *exti_imr, int32 *virq_base);

#endif /* ARKRTOS_USE_LINUX_DRV */

#ifdef __cplusplus
}
#endif

#endif /* __DRVGPIO_STM32_H__ */
