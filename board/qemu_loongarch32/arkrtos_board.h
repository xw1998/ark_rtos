/**
* @file arkrtos_board.h
* @brief 通用 LoongArch32 板级接口（参考目标，未在硬件上运行）
* @details 只暴露控制台输出与板级初始化。这份板级是从 la64 的 QEMU virt 版
*          照搬的**参考目标**：地址映射沿用 LoongArch virt 的约定
*          （ns16550a @0x1FE001E0、TCFG 定时器），但**没有任何 LA32 机器
*          真的跑过它**（QEMU 9.2.3 无 loongarch32 系统模拟器）。换真实芯片时
*          改 `ARKRTOS_QEMU_UART_BASE` 与几何配置即可。
* @author xw
*/

#ifndef __ARKRTOS_BOARD_H__
#define __ARKRTOS_BOARD_H__

#include "arkrtos_types.h"
#include "arkrtos_hal.h"   /* 控制台/复位契约：内核与板级共用的唯一真源 */

/**
* @brief 把 ns16550a 注册成设备框架里的 ttyS0（`SHELL_DEV_NAME`）
* @details Shell 不直接用板级打印函数，它按**设备**打开控制台，所以板级必须
*          先把这个名字注册进去（见 board/qemu_loongarch32/drvuart.c）。
* @return 0 成功；负值失败（同名 / 表满 / 描述符缺项）
*/
int32 arkrtos_board_uart_dev_register(void);

#endif /* __ARKRTOS_BOARD_H__ */
