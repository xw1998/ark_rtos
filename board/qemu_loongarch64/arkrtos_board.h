/**
* @file arkrtos_board.h
* @brief QEMU `virt`（LoongArch64）板级接口
* @details 只暴露控制台输出与板级初始化。真实芯片的板级头会声明 LED、
*          Flash、看门狗等驱动；QEMU 上这些都不存在，所以这里只有 ns16550a。
* @author xw
*/

#ifndef __ARKRTOS_BOARD_H__
#define __ARKRTOS_BOARD_H__

#include "arkrtos_types.h"
#include "arkrtos_hal.h"   /* 控制台/复位契约：内核与板级共用的唯一真源 */
#include "arkrtos_features.h"

/**
* @brief 把 ns16550a 注册成设备框架里的 ttyS0（`SHELL_DEV_NAME`）
* @details Shell 不直接用板级打印函数，它按**设备**打开控制台，所以板级必须
*          先把这个名字注册进去（见 board/qemu_loongarch64/drvuart.c）。
* @return 0 成功；负值失败（同名 / 表满 / 描述符缺项）
*/
int32 arkrtos_board_uart_dev_register(void);

#if (ARKRTOS_USE_FDT == 1)
/**
* @brief 编进镜像的标准设备树 blob（.dtb）与它的字节数
* @details MMU 档不 link MCU 那张 const C 平表：镜像里放的是一块标准
*          .dtb（tools/dts/dtc_lite.py --format dtb），由启动代码交给
*          arkrtos_fdt_init() 解析。返回的指针指向只读数据，生命周期与
*          镜像相同。
*/
const void *arkrtos_board_dtb(uint32 *size);
#endif

#if (ARKRTOS_USE_FDT_OVERLAY == 1)
/**
* @brief 编进镜像的 overlay demo fragment（一块普通 .dtb）
* @details 只给 `fdt overlay` 命令用：合并进当前树之后，shell 会把结果装
*          成新的树；这块 fragment 本身不参与启动。返回只读数据，生命
*          周期与镜像相同。
*/
const void *arkrtos_board_fdt_overlay_demo(uint32 *size);
#endif

#endif /* __ARKRTOS_BOARD_H__ */
