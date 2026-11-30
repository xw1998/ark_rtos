/**
* @file arkrtos_a7_platform_cfg.h
* @brief Cortex-A7 平台层的 SoC 事实：i.MX6UL（QEMU `mcimx6ul-evk` / 百问网 100ask 同款芯片）
* @details 这个头是「A7 平台层认识哪颗芯片」的唯一出口。`kernelsrc/port/arm/
*          cortex-a7/` 下的代码只用 `A7_*` 名字，一个地址都不写死；换一颗
*          A7 SoC（Zynq-7000、BCM2837…）时只替换本文件里的值与芯片名，
*          port 目录的 `.c` 一行都不改，也不用在同一份代码里做 `#ifdef`。
*
*          为什么要单独一份而不是直接写进 `arkrtos_board_config.h`：
*          `arkrtos_a7_platform.c` 会被 `example/qemu_imx6ull/`（平台层自检
*          镜像，没有内核）与 `tools/qemu_a7_boot_gate.py`（单独编这个 TU）
*          使用，那两处**不**包含 `arkrtos_board_config.h`（拉了整本内核配置
*          就把「平台层能否独立成立」这件事测没了）。所以 SoC 事实单独成头，
*          只依赖自己，谁也不连累。
*
*          值都来自 i.MX6UL 参考手册第 2 章内存映射，与 QEMU `fsl-imx6ul.c`
*          一致；改之前先确认载体（QEMU 模型 / 真板）真的按这个地址译码。
* @author xw
* @date 2026.11.30
*/

#ifndef __ARKRTOS_A7_PLATFORM_CFG_H__
#define __ARKRTOS_A7_PLATFORM_CFG_H__

/* ============================================================
 * 一、DDR 窗口（MMU 段属性与分页帧池上界都按它算）
 * ============================================================ */
/* i.MX6UL 的 DDR 从 0x80000000 起；QEMU `mcimx6ul-evk` 用 `-m 512M` 铺到
 * 0xA0000000 为止，再往上是 A7 私有区（GIC 等），不许当 RAM 用。
 *
 * 平台层按「落在窗口内 = 普通内存（WB-WA、可执行），窗口外 = 设备内存（XN、
 * 不缓存）」给一级表逐段写属性，所以这两个数是**属性判据**，不是随便填的
 * 容量：写错一个 = 某段 DDR 被当设备内存跑（关 cache、不可取指），表现是
 * 「能打印、一取指就异常」。 */
#ifndef A7_RAM_BASE
#define A7_RAM_BASE         0x80000000u
#endif
#ifndef A7_RAM_END
#define A7_RAM_END          0xA0000000u
#endif

/* ============================================================
 * 二、控制台：i.MX6UL UART1（ttymxc0）
 * ============================================================ */
/* 寄存器偏移（UTXD@0x40 / UCR1@0x80 …）是 UART IP 自己的事，留在
 * `arkrtos_a7_platform.c`；这里只给这颗芯片把 UART1 译到哪。 */
#ifndef A7_UART1_BASE
#define A7_UART1_BASE       0x02020000u
#endif

/* ============================================================
 * 三、GIC-400（A7 MPCore 内部）
 * ============================================================ */
/* GIC 本身是 ARM IP，但它在**这颗 SoC 的内存映射**里落在哪是芯片事实：
 * i.MX6UL 的 GIC 在 0x00A01000/0x00A02000，换个 SoC 就是别的地址。 */
#ifndef A7_GIC_DIST_BASE
#define A7_GIC_DIST_BASE    0x00A01000u
#endif
#ifndef A7_GIC_CPU_BASE
#define A7_GIC_CPU_BASE     0x00A02000u
#endif

/* GIC-400 在 i.MX6UL 上管理的线号条数（Distributor 的 ITLinesNumber）。
 * 160 = SPI 0..127 + PPI 16..31 + SGI 0..15，见 i.MX6UL 参考手册第 3 章
 * 与 QEMU fsl-imx6ul 的实测值。内核中断核心（ARKRTOS_USE_IRQ）按这个数给
 * GIC 登记线号区间：改大只多占静态 RAM，改小会让高段线号以 -3（没有控制器）
 * 失败。 */
#ifndef A7_GIC_IRQ_LINES
#define A7_GIC_IRQ_LINES    160u
#endif


/* ============================================================
 * 四、i.MX GPT（周期定时器，本档只作 free-run 计数器读数）
 * ============================================================ */
/* GPT1 基址与它挂在 GIC 上的中断号。注意：**节拍源不用它**，用的是 ARMv7
 * 架构定时器 CP15 CNTP（PPI 号是架构常量，留在 port 里）。GPT 只作
 * 「SoC 定时器也真的在走」的旁证，见 docs/QEMU模拟器移植与验证.md §15。 */
#ifndef A7_GPT1_BASE
#define A7_GPT1_BASE        0x02098000u
#endif
#ifndef A7_GPT1_IRQ
#define A7_GPT1_IRQ         55u
#endif

/* ============================================================
 * 五、故障标记
 * ============================================================ */
/* 平台层停机前打在串口上的芯片标记。它必须写芯片名：读数里出现哪一行，
 * 就说明是哪颗芯片的平台层倒了，而不是「某个 RTOS 挂了」。 */
#ifndef A7_FAULT_TAG
#define A7_FAULT_TAG        "\n[imx6ull] FAULT tag="
#endif

#endif /* __ARKRTOS_A7_PLATFORM_CFG_H__ */
