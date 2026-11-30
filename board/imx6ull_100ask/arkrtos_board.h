/**
* @file arkrtos_board.h
* @brief QEMU `mcimx6ul-evk` / 100ask i.MX6ULL（Cortex-A7）板级接口
* @details 只暴露控制台输出与板级初始化。真实芯片的板级头会声明 LED、
*          Flash、看门狗等驱动；这一档只有一颗 i.MX6UL UART1（ttymxc0）。
* @author xw
*/

#ifndef __ARKRTOS_BOARD_H__
#define __ARKRTOS_BOARD_H__

#include "arkrtos_types.h"
#include "arkrtos_hal.h"   /* 控制台/复位契约：内核与板级共用的唯一真源 */

#endif /* __ARKRTOS_BOARD_H__ */
