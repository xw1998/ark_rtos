/**
* @file arkrtos_board.h
* @brief QEMU `mps2-an386`（Cortex-M4）板级接口
* @details 只暴露控制台输出与板级初始化。真实芯片的板级头会声明 LED、
*          Flash、看门狗等驱动；这一档只有一颗 CMSDK APB UART0。
* @author xw
*/

#ifndef __ARKRTOS_BOARD_H__
#define __ARKRTOS_BOARD_H__

#include "arkrtos_types.h"
#include "arkrtos_hal.h"   /* 控制台/复位契约：内核与板级共用的唯一真源 */

/**
* @brief 异常现场输出（覆盖 port 层弱钩子，可选）
* @details 本档没有故障恢复链路，四个 fault body 打印完现场就停机。
*/
void arkrtos_board_fault_report(const char *name, uint32 cfsr, uint32 hfsr,
                                uint32 mmfar, uint32 bfar);

/**
* @brief 把 CMSDK APB UART0 注册成设备框架里的 ttyS0（SHELL_DEV_NAME）
* @details Shell 不直接用板级打印函数，它按设备打开控制台，所以板级必须先把
*          名字注册进去。SHELL_ENABLE == 0 时本函数是「不占用名字」的空实现
*          （返回 0，但没有任何设备被挂上）。
* @return 0 成功；负值失败（同名 / 表满 / 描述符缺项）
*/
int32 arkrtos_board_uart_dev_register(void);

#endif /* __ARKRTOS_BOARD_H__ */
