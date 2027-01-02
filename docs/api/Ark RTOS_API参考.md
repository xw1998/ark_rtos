# Ark RTOS API 参考

> 由 `tools/gen_api_doc.py` 自动生成，请勿手工修改。
> 安装 [Doxygen](https://www.doxygen.nl/) 后重新运行脚本，可得到带交叉引用与调用关系的 HTML 版本。

## 目录

- [board/imx6ull_100ask/drvgpio_mxc.c](#boardimx6ull_100askdrvgpio_mxcc)（2 项）
- [board/imx6ull_100ask/drvgpiokey.c](#boardimx6ull_100askdrvgpiokeyc)（2 项）
- [board/qemu_loongarch32/arkrtos_board.h](#boardqemu_loongarch32arkrtos_boardh)（1 项）
- [board/qemu_loongarch32/drvblk.h](#boardqemu_loongarch32drvblkh)（7 项）
- [board/qemu_loongarch64/arkrtos_board.c](#boardqemu_loongarch64arkrtos_boardc)（1 项）
- [board/qemu_loongarch64/arkrtos_board.h](#boardqemu_loongarch64arkrtos_boardh)（3 项）
- [board/qemu_loongarch64/drvblk.h](#boardqemu_loongarch64drvblkh)（8 项）
- [board/qemu_mps2_an386/arkrtos_board.c](#boardqemu_mps2_an386arkrtos_boardc)（1 项）
- [board/qemu_mps2_an386/arkrtos_board.h](#boardqemu_mps2_an386arkrtos_boardh)（2 项）
- [board/qemu_riscv32/arkrtos_board.c](#boardqemu_riscv32arkrtos_boardc)（7 项）
- [board/qemu_riscv32/arkrtos_board.h](#boardqemu_riscv32arkrtos_boardh)（7 项）
- [board/qemu_riscv32/drvblk.h](#boardqemu_riscv32drvblkh)（7 项）
- [board/stm32f401/arkrtos_board.c](#boardstm32f401arkrtos_boardc)（1 项）
- [board/stm32f401/drvflash.c](#boardstm32f401drvflashc)（1 项）
- [board/stm32f401/drvflash.h](#boardstm32f401drvflashh)（3 项）
- [board/stm32f427/arkrtos_board.c](#boardstm32f427arkrtos_boardc)（1 项）
- [board/stm32f427/drvblk.h](#boardstm32f427drvblkh)（1 项）
- [board/stm32f427/drvflash.c](#boardstm32f427drvflashc)（1 项）
- [board/stm32f427/drvflash.h](#boardstm32f427drvflashh)（3 项）
- [board/stm32f427/drvgpio_stm32.c](#boardstm32f427drvgpio_stm32c)（3 项）
- [board/stm32f427/drvgpio_stm32.h](#boardstm32f427drvgpio_stm32h)（4 项）
- [board/stm32f427/drvnor.c](#boardstm32f427drvnorc)（3 项）
- [board/stm32f427/drvnor.h](#boardstm32f427drvnorh)（12 项）
- [board/stm32h743/arkrtos_board.c](#boardstm32h743arkrtos_boardc)（1 项）
- [board/stm32h743/drvblk.h](#boardstm32h743drvblkh)（1 项）
- [board/stm32h743/drvflash.c](#boardstm32h743drvflashc)（1 项）
- [board/stm32h743/drvflash.h](#boardstm32h743drvflashh)（3 项）
- [board/stm32h743/drvfmc.h](#boardstm32h743drvfmch)（9 项）
- [board/stm32h743/drvqspi.c](#boardstm32h743drvqspic)（52 项）
- [board/stm32h743/drvqspi.h](#boardstm32h743drvqspih)（19 项）
- [board/stm32h743/drvwdg.c](#boardstm32h743drvwdgc)（1 项）
- [kernelsrc/include/arkrtos.h](#kernelsrcincludearkrtosh)（112 项）
- [kernelsrc/include/arkrtos_app_image.h](#kernelsrcincludearkrtos_app_imageh)（39 项）
- [kernelsrc/include/arkrtos_apppack.h](#kernelsrcincludearkrtos_apppackh)（9 项）
- [kernelsrc/include/arkrtos_apprun.h](#kernelsrcincludearkrtos_apprunh)（6 项）
- [kernelsrc/include/arkrtos_audit.h](#kernelsrcincludearkrtos_audith)（7 项）
- [kernelsrc/include/arkrtos_audit_log.h](#kernelsrcincludearkrtos_audit_logh)（8 项）
- [kernelsrc/include/arkrtos_blk.h](#kernelsrcincludearkrtos_blkh)（13 项）
- [kernelsrc/include/arkrtos_cfg.h](#kernelsrcincludearkrtos_cfgh)（1 项）
- [kernelsrc/include/arkrtos_cpp.h](#kernelsrcincludearkrtos_cpph)（7 项）
- [kernelsrc/include/arkrtos_crash.h](#kernelsrcincludearkrtos_crashh)（22 项）
- [kernelsrc/include/arkrtos_crypto.h](#kernelsrcincludearkrtos_cryptoh)（31 项）
- [kernelsrc/include/arkrtos_devid.h](#kernelsrcincludearkrtos_devidh)（9 项）
- [kernelsrc/include/arkrtos_dt.h](#kernelsrcincludearkrtos_dth)（11 项）
- [kernelsrc/include/arkrtos_ed25519.h](#kernelsrcincludearkrtos_ed25519h)（1 项）
- [kernelsrc/include/arkrtos_elf.h](#kernelsrcincludearkrtos_elfh)（19 项）
- [kernelsrc/include/arkrtos_export.h](#kernelsrcincludearkrtos_exporth)（3 项）
- [kernelsrc/include/arkrtos_fdt.h](#kernelsrcincludearkrtos_fdth)（22 项）
- [kernelsrc/include/arkrtos_fdt_console.h](#kernelsrcincludearkrtos_fdt_consoleh)（4 项）
- [kernelsrc/include/arkrtos_fdt_overlay.h](#kernelsrcincludearkrtos_fdt_overlayh)（3 项）
- [kernelsrc/include/arkrtos_fdt_res.h](#kernelsrcincludearkrtos_fdt_resh)（4 项）
- [kernelsrc/include/arkrtos_fi.h](#kernelsrcincludearkrtos_fih)（17 项）
- [kernelsrc/include/arkrtos_flashapp.h](#kernelsrcincludearkrtos_flashapph)（7 项）
- [kernelsrc/include/arkrtos_fs.h](#kernelsrcincludearkrtos_fsh)（34 项）
- [kernelsrc/include/arkrtos_gdbstub.h](#kernelsrcincludearkrtos_gdbstubh)（15 项）
- [kernelsrc/include/arkrtos_guard.h](#kernelsrcincludearkrtos_guardh)（13 项）
- [kernelsrc/include/arkrtos_hal.h](#kernelsrcincludearkrtos_halh)（110 项）
- [kernelsrc/include/arkrtos_hwsafe.h](#kernelsrcincludearkrtos_hwsafeh)（4 项）
- [kernelsrc/include/arkrtos_init.h](#kernelsrcincludearkrtos_inith)（1 项）
- [kernelsrc/include/arkrtos_installer.h](#kernelsrcincludearkrtos_installerh)（3 项）
- [kernelsrc/include/arkrtos_irq.h](#kernelsrcincludearkrtos_irqh)（27 项）
- [kernelsrc/include/arkrtos_layout.h](#kernelsrcincludearkrtos_layouth)（12 项）
- [kernelsrc/include/arkrtos_layout_def.h](#kernelsrcincludearkrtos_layout_defh)（2 项）
- [kernelsrc/include/arkrtos_linux_abi.h](#kernelsrcincludearkrtos_linux_abih)（15 项）
- [kernelsrc/include/arkrtos_loader.h](#kernelsrcincludearkrtos_loaderh)（33 项）
- [kernelsrc/include/arkrtos_log.h](#kernelsrcincludearkrtos_logh)（19 项）
- [kernelsrc/include/arkrtos_mempool.h](#kernelsrcincludearkrtos_mempoolh)（13 项）
- [kernelsrc/include/arkrtos_mini.h](#kernelsrcincludearkrtos_minih)（20 项）
- [kernelsrc/include/arkrtos_modld.h](#kernelsrcincludearkrtos_modldh)（8 项）
- [kernelsrc/include/arkrtos_mpu.h](#kernelsrcincludearkrtos_mpuh)（24 项）
- [kernelsrc/include/arkrtos_net.h](#kernelsrcincludearkrtos_neth)（14 项）
- [kernelsrc/include/arkrtos_net_dev.h](#kernelsrcincludearkrtos_net_devh)（7 项）
- [kernelsrc/include/arkrtos_ptable.h](#kernelsrcincludearkrtos_ptableh)（23 项）
- [kernelsrc/include/arkrtos_rollback.h](#kernelsrcincludearkrtos_rollbackh)（6 项）
- [kernelsrc/include/arkrtos_rt.h](#kernelsrcincludearkrtos_rth)（14 项）
- [kernelsrc/include/arkrtos_sec.h](#kernelsrcincludearkrtos_sech)（8 项）
- [kernelsrc/include/arkrtos_selftest.h](#kernelsrcincludearkrtos_selftesth)（9 项）
- [kernelsrc/include/arkrtos_sha256.h](#kernelsrcincludearkrtos_sha256h)（3 项）
- [kernelsrc/include/arkrtos_share.h](#kernelsrcincludearkrtos_shareh)（7 项）
- [kernelsrc/include/arkrtos_shell.h](#kernelsrcincludearkrtos_shellh)（9 项）
- [kernelsrc/include/arkrtos_shell_auth.h](#kernelsrcincludearkrtos_shell_authh)（5 项）
- [kernelsrc/include/arkrtos_sign.h](#kernelsrcincludearkrtos_signh)（11 项）
- [kernelsrc/include/arkrtos_smp.h](#kernelsrcincludearkrtos_smph)（12 项）
- [kernelsrc/include/arkrtos_smp_sched.h](#kernelsrcincludearkrtos_smp_schedh)（21 项）
- [kernelsrc/include/arkrtos_smp_shootdown.h](#kernelsrcincludearkrtos_smp_shootdownh)（3 项）
- [kernelsrc/include/arkrtos_smp_symmetric.h](#kernelsrcincludearkrtos_smp_symmetrich)（25 项）
- [kernelsrc/include/arkrtos_softbus.h](#kernelsrcincludearkrtos_softbush)（8 项）
- [kernelsrc/include/arkrtos_softbus_line.h](#kernelsrcincludearkrtos_softbus_lineh)（10 项）
- [kernelsrc/include/arkrtos_spin.h](#kernelsrcincludearkrtos_spinh)（10 项）
- [kernelsrc/include/arkrtos_svc_abi.h](#kernelsrcincludearkrtos_svc_abih)（4 项）
- [kernelsrc/include/arkrtos_svc_call.h](#kernelsrcincludearkrtos_svc_callh)（20 项）
- [kernelsrc/include/arkrtos_swap_rollback.h](#kernelsrcincludearkrtos_swap_rollbackh)（8 项）
- [kernelsrc/include/arkrtos_task.h](#kernelsrcincludearkrtos_taskh)（15 项）
- [kernelsrc/include/arkrtos_tickless.h](#kernelsrcincludearkrtos_ticklessh)（6 项）
- [kernelsrc/include/arkrtos_trust.h](#kernelsrcincludearkrtos_trusth)（6 项）
- [kernelsrc/include/arkrtos_ulog.h](#kernelsrcincludearkrtos_ulogh)（5 项）
- [kernelsrc/include/arkrtos_ushell.h](#kernelsrcincludearkrtos_ushellh)（4 项）
- [kernelsrc/include/arkrtos_ushell_upcall.h](#kernelsrcincludearkrtos_ushell_upcallh)（5 项）
- [kernelsrc/include/arkrtos_utest.h](#kernelsrcincludearkrtos_utesth)（22 项）
- [kernelsrc/include/arkrtos_version.h](#kernelsrcincludearkrtos_versionh)（2 项）
- [kernelsrc/include/arkrtos_vfs.h](#kernelsrcincludearkrtos_vfsh)（66 项）
- [kernelsrc/port/arm/cortex-a7/arkrtos_a7_paging.c](#kernelsrcportarmcortex-a7arkrtos_a7_pagingc)（14 项）
- [kernelsrc/port/arm/cortex-a7/arkrtos_a7_platform.c](#kernelsrcportarmcortex-a7arkrtos_a7_platformc)（9 项）
- [kernelsrc/port/arm/cortex-a7/arkrtos_port.c](#kernelsrcportarmcortex-a7arkrtos_portc)（21 项）
- [kernelsrc/port/arm/cortex-m3/arkrtos_port.c](#kernelsrcportarmcortex-m3arkrtos_portc)（9 项）
- [kernelsrc/port/arm/cortex-m4/arkrtos_port.c](#kernelsrcportarmcortex-m4arkrtos_portc)（9 项）
- [kernelsrc/port/arm/cortex-m7/arkrtos_port.c](#kernelsrcportarmcortex-m7arkrtos_portc)（9 项）
- [kernelsrc/port/loongarch/la32/arkrtos_port.c](#kernelsrcportloongarchla32arkrtos_portc)（12 项）
- [kernelsrc/port/loongarch/la64/arkrtos_port.c](#kernelsrcportloongarchla64arkrtos_portc)（131 项）
- [kernelsrc/port/riscv/rv32imac/arkrtos_port.c](#kernelsrcportriscvrv32imacarkrtos_portc)（18 项）
- [kernelsrc/sdk/app_sdk/arkrtos_app_main.c](#kernelsrcsdkapp_sdkarkrtos_app_mainc)（1 项）
- [kernelsrc/sdk/app_sdk/arkrtos_stdio.c](#kernelsrcsdkapp_sdkarkrtos_stdioc)（4 项）
- [kernelsrc/sdk/app_sdk/tests/test_stdio_host.c](#kernelsrcsdkapp_sdkteststest_stdio_hostc)（2 项）
- [kernelsrc/sdk/driver_sdk/arkrtos_driver_sdk.h](#kernelsrcsdkdriver_sdkarkrtos_driver_sdkh)（1 项）
- [kernelsrc/sdk/mini_sdk/arkc/arkrtos.h](#kernelsrcsdkmini_sdkarkcarkrtosh)（1 项）
- [kernelsrc/sdk/mini_sdk/arkc/arkrtos_mini_rt_arkc.c](#kernelsrcsdkmini_sdkarkcarkrtos_mini_rt_arkcc)（4 项）
- [kernelsrc/sdk/mini_sdk/arkc/stdio.h](#kernelsrcsdkmini_sdkarkcstdioh)（3 项）
- [kernelsrc/sdk/mini_sdk/arkc/unistd.h](#kernelsrcsdkmini_sdkarkcunistdh)（2 项）
- [kernelsrc/sdk/mini_sdk/arkrtos_mini_main.c](#kernelsrcsdkmini_sdkarkrtos_mini_mainc)（2 项）
- [kernelsrc/sdk/posix/arkrtos_libc_glue.c](#kernelsrcsdkposixarkrtos_libc_gluec)（13 项）
- [kernelsrc/sdk/posix/arkrtos_posix.c](#kernelsrcsdkposixarkrtos_posixc)（1 项）
- [kernelsrc/sdk/posix/arkrtos_posix_types.h](#kernelsrcsdkposixarkrtos_posix_typesh)（1 项）
- [kernelsrc/sdk/posix/arpa/inet.h](#kernelsrcsdkposixarpaineth)（4 项）
- [kernelsrc/sdk/posix/dirent.h](#kernelsrcsdkposixdirenth)（2 项）
- [kernelsrc/sdk/posix/errno.h](#kernelsrcsdkposixerrnoh)（1 项）
- [kernelsrc/sdk/posix/pthread.h](#kernelsrcsdkposixpthreadh)（1 项）
- [kernelsrc/sdk/posix/semaphore.h](#kernelsrcsdkposixsemaphoreh)（1 项）
- [kernelsrc/sdk/posix/sys/stat.h](#kernelsrcsdkposixsysstath)（3 项）
- [kernelsrc/sdk/posix/unistd.h](#kernelsrcsdkposixunistdh)（13 项）
- [kernelsrc/src/arkrtos_apppack.c](#kernelsrcsrcarkrtos_apppackc)（1 项）
- [kernelsrc/src/arkrtos_cfg.c](#kernelsrcsrcarkrtos_cfgc)（1 项）
- [kernelsrc/src/arkrtos_cpp.c](#kernelsrcsrcarkrtos_cppc)（1 项）
- [kernelsrc/src/arkrtos_dev.c](#kernelsrcsrcarkrtos_devc)（1 项）
- [kernelsrc/src/arkrtos_elf.c](#kernelsrcsrcarkrtos_elfc)（26 项）
- [kernelsrc/src/arkrtos_eset.c](#kernelsrcsrcarkrtos_esetc)（1 项）
- [kernelsrc/src/arkrtos_exports.c](#kernelsrcsrcarkrtos_exportsc)（1 项）
- [kernelsrc/src/arkrtos_fs.c](#kernelsrcsrcarkrtos_fsc)（1 项）
- [kernelsrc/src/arkrtos_guard.c](#kernelsrcsrcarkrtos_guardc)（1 项）
- [kernelsrc/src/arkrtos_installer.c](#kernelsrcsrcarkrtos_installerc)（1 项）
- [kernelsrc/src/arkrtos_linux_abi.c](#kernelsrcsrcarkrtos_linux_abic)（14 项）
- [kernelsrc/src/arkrtos_loader.c](#kernelsrcsrcarkrtos_loaderc)（6 项）
- [kernelsrc/src/arkrtos_log.c](#kernelsrcsrcarkrtos_logc)（1 项）
- [kernelsrc/src/arkrtos_mempool.c](#kernelsrcsrcarkrtos_mempoolc)（1 项）
- [kernelsrc/src/arkrtos_mini.c](#kernelsrcsrcarkrtos_minic)（1 项）
- [kernelsrc/src/arkrtos_modld.c](#kernelsrcsrcarkrtos_modldc)（5 项）
- [kernelsrc/src/arkrtos_mpu.c](#kernelsrcsrcarkrtos_mpuc)（1 项）
- [kernelsrc/src/arkrtos_paging.c](#kernelsrcsrcarkrtos_pagingc)（28 项）
- [kernelsrc/src/arkrtos_smp.c](#kernelsrcsrcarkrtos_smpc)（1 项）
- [kernelsrc/src/arkrtos_smp_sched.c](#kernelsrcsrcarkrtos_smp_schedc)（6 项）
- [kernelsrc/src/arkrtos_task.c](#kernelsrcsrcarkrtos_taskc)（10 项）
- [kernelsrc/src/arkrtos_tickless.c](#kernelsrcsrcarkrtos_ticklessc)（1 项）
- [kernelsrc/src/arkrtos_vfs_lfs.c](#kernelsrcsrcarkrtos_vfs_lfsc)（3 项）

---

## board/imx6ull_100ask/drvgpio_mxc.c

**首个「Linux 驱动源码级移植」驱动：i.MX6UL GPIO 控制器（gpio-mxc）**
这份驱动**按 Linux 驱动的写法**写：`platform_driver` + `probe()` +
`gpio_chip` 回调 + `irq_chip` + `irq_domain` + `readl/writel` +
`devm_*` + `of_match_table`。它一行都不依赖 Lark 私有 API —— 只有

### `int mxc_gpio_irq_stat(unsigned int bank, uint32 *icr1, uint32 *icr2, u`

```c
int mxc_gpio_irq_stat(unsigned int bank, uint32 *icr1, uint32 *icr2, uint32 *imr, uint32 *isr, int32 *virq_base) {
```

**读一路控制器的中断寄存器与域编号（演示/门禁对账用）**
- `bank`：probe 顺序（0 = 第一路，即 GPIO1）
**返回**：0 成功；-ENODEV 该 bank 未探测成功；-EINVAL 出参为空

### `static int mxc_gpio_get(struct gpio_chip *chip, unsigned offset) {`

```c
static int mxc_gpio_get(struct gpio_chip *chip, unsigned offset) {
```

**读引脚电平**
**读 DR，不读 PSR**，这是一处有意的、写明的偏离：Linux 的
`drivers/gpio/gpio-mxc.c` 读 PSR，但 QEMU 的 imx.gpio 模型只在
外部驱动 pad 时更新 PSR，**不把内部输出回灌进 PSR**（实测：
GDIR=0x20/DR=0x20 之后 PSR 仍是 0）——照 Linux 读 PSR，输出电平
在仿真里永远读回 0，任何"输出后读回"的判据都只能是假绿或假红。
而按 RM 32.5.1，DR 的读是**方向相关**的：输出时读回写入值、输入
时读回 pad 状态（等于 PSR），所以读 DR 在硅片上与读 PSR 等价，
在 QEMU 上又能真的看到输出电平。代价写清楚：DR 看不到外部把线
拉反（那正是 PSR 比 DR 强的地方），本档不假装有那个能力。

## board/imx6ull_100ask/drvgpiokey.c

**GPIO 键客户端：把「引脚 → 中断 → 处理器」这条链真的接通**
这是 GPIO 中断链的**消费者**，与 Linux 里 `gpio-keys` 的写法同构：
probe 里 `gpio_request()` → `gpio_direction_input()` →
`gpio_to_irq()`（域分配的 virq，不是芯片的合并号）→

### `int imx_gpio_key_stat(u32 *count, int *irq, u32 *gpio, u32 *need_rearm`

```c
int imx_gpio_key_stat(u32 *count, int *irq, u32 *gpio, u32 *need_rearm) {
```

**读键的账（计数、virq、引脚、是否等武装）**
**返回**：0 成功；-ENODEV 还没探测；-EINVAL 出参为空

### `int imx_gpio_key_rearm(void) {`

```c
int imx_gpio_key_rearm(void) {
```

**重新武装一次（模拟 Linux gpio-keys 的"松开后重新使能"）**
三步，次序是硬的（理由见 drvgpio_mxc.c 的 set_irq_type）：
① 换成高电平：ICR 改成 01，旧挂起位被清掉且不会立刻重置；
② 换回低电平：ICR 改回 00，按当前 PSR=0（输入引脚常低）立刻置起
新挂起；
③ `enable_irq()`：解除账本屏蔽 → IMR 置位 → 线断言。
①② 之所以还要做，是因为重配触发方式本身必须被证明可用（门禁的
type_missing=0 就盯这一步）；只做③在电平型上也能重来，但那等于
跳过了"重新武装"的真实验径。
**返回**：0 成功；-ENODEV 还没探测

## board/qemu_loongarch32/arkrtos_board.h

**通用 LoongArch32 板级接口（MCU 级参考目标，已在模拟器上运行）**
只暴露控制台输出与板级初始化。地址映射沿用 LoongArch virt 的约定
（ns16550a @0x1FE001E0、TCFG 定时器），自建的
`qemu-system-loongarch32`（机器 `ls3a5k32`）串口同址，所以这套路径

### `int32 arkrtos_board_uart_dev_register(void);`

```c
int32 arkrtos_board_uart_dev_register(void);
```

**把 ns16550a 注册成设备框架里的 ttyS0（`SHELL_DEV_NAME`）**
Shell 不直接用板级打印函数，它按**设备**打开控制台，所以板级必须
先把这个名字注册进去（见 board/qemu_loongarch32/drvuart.c）。
**返回**：0 成功；负值失败（同名 / 表满 / 描述符缺项）

## board/qemu_loongarch32/drvblk.h

**LA32 参考目标板级块设备注册 - RAM 模拟的 NOR 语义设备**
与 board/qemu_loongarch64/drvblk.h 同构、逐条语义一致。这一块存储
只回答一个问题：**在没有 Flash 控制器的平台上，文件系统 / 挂载链路
上面的每一层能不能照常跑**。

### `#define ARKRTOS_LA32_BLK_NAME        "ram0"`

```c
#define ARKRTOS_LA32_BLK_NAME        "ram0"
```

注册名（文件系统卷挂在它上面）

### `#define ARKRTOS_LA32_BLK_SIZE        (512u * 1024u)`

```c
#define ARKRTOS_LA32_BLK_SIZE        (512u * 1024u)
```

容量

### `#define ARKRTOS_LA32_BLK_ERASE       (4096u)`

```c
#define ARKRTOS_LA32_BLK_ERASE       (4096u)
```

擦除单位（与 littlefs 的 block size 一致）

### `int32 arkrtos_board_blk_init(void);`

```c
int32 arkrtos_board_blk_init(void);
```

**注册 ram0 到块设备层。**
**返回**：0 成功；-1 注册失败（表满 / 名字非法 / 描述符缺项）

### `uint32 arkrtos_board_blk_bytes_written(void);`

```c
uint32 arkrtos_board_blk_bytes_written(void);
```

**已编程的字节数（写成功累计），用于证明"真的写进去了"**

### `uint32 arkrtos_board_blk_write_rejected(void);`

```c
uint32 arkrtos_board_blk_write_rejected(void);
```

**被拒绝的覆写次数（目标字节不是 0xFF），用于证明 NOR 语义在生效**

### `uint32 arkrtos_board_blk_erase_count(void);`

```c
uint32 arkrtos_board_blk_erase_count(void);
```

**擦除次数**

## board/qemu_loongarch64/arkrtos_board.c

### `#include "arkrtos_hal.h" #include "arkrtos_config.h" #include "arkrtos`

```c
#include "arkrtos_hal.h" #include "arkrtos_config.h" #include "arkrtos_board.h" #include "arkrtos_trace.h"     /* arkrtos_trace_init()：内核事件追踪 */ #if (ARKRTOS_USE_DEVICE_ID == 1) #include "arkrtos_devid.h"
```

**Ark RTOS 板级实现 - QEMU `virt` 机器（LoongArch64，单核）**
这一份板级只做三件事：
1) 把 ns16550a UART 配成 8N1 并给出轮询输出；
2) 覆盖 port 层的弱板级钩子（开机横幅、致命异常报告）；
3) 提供 Flash / 看门狗的空桩 —— 注意是「明确返回失败」的空桩，
不是假装成功的桩：QEMU 上没有片内 Flash，也没有 IWDG，
声称擦写成功会让上层以为它真写进去了。
唯一的例外是**镜像池那一段**：它用 RAM 模拟 Flash（擦除写
0xFF、编程按字节覆盖，见下面的 arkrtos_qemu_pool_*），因为
池内安装这条路要真跑才能验证；池以外（内核代码区、配置区）
仍然一律明确失败。
> 说明：异常入口（EENTRY）与 CRMD.IE 的配置留在 port 层的默认实现里：
它是 LoongArch 架构的固定动作，不是板级知识。
`@author xw`

## board/qemu_loongarch64/arkrtos_board.h

**QEMU `virt`（LoongArch64）板级接口**
只暴露控制台输出与板级初始化。真实芯片的板级头会声明 LED、
Flash、看门狗等驱动；QEMU 上这些都不存在，所以这里只有 ns16550a。
`@author xw`

### `int32 arkrtos_board_uart_dev_register(void);`

```c
int32 arkrtos_board_uart_dev_register(void);
```

**把 ns16550a 注册成设备框架里的 ttyS0（`SHELL_DEV_NAME`）**
Shell 不直接用板级打印函数，它按**设备**打开控制台，所以板级必须
先把这个名字注册进去（见 board/qemu_loongarch64/drvuart.c）。
**返回**：0 成功；负值失败（同名 / 表满 / 描述符缺项）

### `const void *arkrtos_board_dtb(uint32 *size);`

```c
const void *arkrtos_board_dtb(uint32 *size);
```

**编进镜像的标准设备树 blob（.dtb）与它的字节数**
MMU 档不 link MCU 那张 const C 平表：镜像里放的是一块标准
.dtb（tools/dts/dtc_lite.py --format dtb），由启动代码交给
arkrtos_fdt_init() 解析。返回的指针指向只读数据，生命周期与
镜像相同。

### `const void *arkrtos_board_fdt_overlay_demo(uint32 *size);`

```c
const void *arkrtos_board_fdt_overlay_demo(uint32 *size);
```

**编进镜像的 overlay demo fragment（一块普通 .dtb）**
只给 `fdt overlay` 命令用：合并进当前树之后，shell 会把结果装
成新的树；这块 fragment 本身不参与启动。返回只读数据，生命
周期与镜像相同。

## board/qemu_loongarch64/drvblk.h

**QEMU `virt`（LoongArch64）板级块设备注册 - RAM 模拟的 NOR 语义设备**
这一块存储只回答一个问题：**在没有 Flash 控制器的平台上，
文件系统 / 安装链路上面的每一层能不能照常跑**。
它不是「假装有 NOR」。三条与真实 NOR 相同的语义被严格实现：

### `#define ARKRTOS_QEMU_BLK_NAME        "ram0"`

```c
#define ARKRTOS_QEMU_BLK_NAME        "ram0"
```

注册名（文件系统卷挂在它上面）

### `#define ARKRTOS_QEMU_BLK_SIZE        (16u * 1024u * 1024u)`

```c
#define ARKRTOS_QEMU_BLK_SIZE        (16u * 1024u * 1024u)
```

容量
> 说明：最早取 4 MiB 是为了让一份真实静态 hello（623728 B）加一份
libc.so.6（1571208 B）装得下（旧卷 512 KiB 装不下）。T122 在
4 MiB 卷上按闭包拆 4 个 boot 才跑完 6 个发行版动态程序。
T123（按用户授权「扩卷到能同时放下 bash/tar/lua5.4/sqlite3」）
扩到 12 MiB：4 个 Debian loong64 动态程序 + 全部 DT_NEEDED 闭包
合计 9643312 B（签名副本 9643728 B），加上卷上约 0.25 MB 预置
文件与 littlefs 开销后留约 2 MB 余量，可在单次启动内同时放下。
配套把本板内核 RAM 从 8 MB 扩到 16 MB（config 的 CHIP_RAM_SIZE，
卷数组在 .bss 里，链接脚本末尾的 ASSERT 兜底）。
T134（用户指令「带 MMU 的平台资源和单片机不一样，可以放开使用」）
再扩到 16 MiB：7 个 boot 里最大的 Boot C（openssl/ssh/socat 三应用
+ 9 个非基线库 + 基线三库）合计 14 651 650 B，叠加预置文件与
littlefs 开销约 0.7 MB，12 MiB 卷装不下。配套把本板内核 RAM 从
20 MB 扩到 24 MB（config 的 CHIP_RAM_SIZE），port 补第四条 PS=22
恒等映射覆盖 24~28 MB；MCU / 非 MMU 板的默认资源不动。

### `#define ARKRTOS_QEMU_BLK_ERASE       (4096u)`

```c
#define ARKRTOS_QEMU_BLK_ERASE       (4096u)
```

擦除单位（与 littlefs 的 block size 一致）

### `#define ARKRTOS_QEMU_BLK_RAM1_NAME   "ram1" #define ARKRTOS_QEMU_BLK_R`

```c
#define ARKRTOS_QEMU_BLK_RAM1_NAME   "ram1" #define ARKRTOS_QEMU_BLK_RAM1_SIZE   (4u * 1024u * 1024u)
```

第二块盘 ram1：RAM 语义的字节可写块设备（FAT 卷），4 MiB。
与 ram0 的 NOR 语义不同，写允许覆盖任意字节；erase_unit=1（块层要求
擦除单位非 0 且为 2 的幂），erase 把区间填 0xFF。

### `int32 arkrtos_board_blk_init(void);`

```c
int32 arkrtos_board_blk_init(void);
```

**注册 ram0 到块设备层。**
**返回**：0 成功；-1 注册失败（表满 / 名字非法 / 描述符缺项）

### `uint32 arkrtos_board_blk_bytes_written(void);`

```c
uint32 arkrtos_board_blk_bytes_written(void);
```

**已编程的字节数（写成功累计），用于证明"真的写进去了"**

### `uint32 arkrtos_board_blk_write_rejected(void);`

```c
uint32 arkrtos_board_blk_write_rejected(void);
```

**被拒绝的覆写次数（目标字节不是 0xFF），用于证明 NOR 语义在生效**

### `uint32 arkrtos_board_blk_erase_count(void);`

```c
uint32 arkrtos_board_blk_erase_count(void);
```

**擦除次数**

## board/qemu_mps2_an386/arkrtos_board.c

### `#include "arkrtos_hal.h" #include "arkrtos_task.h"   /* arkrtos_kernel`

```c
#include "arkrtos_hal.h" #include "arkrtos_task.h"   /* arkrtos_kernel_tick_handler()：SysTick 的节拍体在 task 层 */ #include "arkrtos_config.h" #include "arkrtos_board.h" #include "mps2_an386.h"
```

**Ark RTOS 板级实现 - QEMU `mps2-an386`（Cortex-M4）**
这一份板级只做四件事：
1) 把 CMSDK APB UART0 配成 8N1 并给出轮询输出；
2) 提供 SystemCoreClock（Cortex-M4 移植层用它换算 SysTick 与 us 延时）；
3) 接线 Cortex-M 的核内异常：SysTick 交内核 tick、PendSV/SVC 由
port 层的汇编提供、四个 fault 打印现场后停机；
4) 满足 port 层要求的板级钩子（board_init / irq_init / set_idle_mpu）。
QEMU 上没有片子 Flash、没有看门狗、也没有第二块板子，本档的功能
开关在 arkrtos_board_config.h 里全部关掉，所以这里没有它们的桩。
> 说明：本档 ARKRTOS_USE_MPU = 0，arkrtos_port_set_idle_mpu() 是明确空桩，
不是「配了但没生效」。
`@author xw`

## board/qemu_mps2_an386/arkrtos_board.h

**QEMU `mps2-an386`（Cortex-M4）板级接口**
只暴露控制台输出与板级初始化。真实芯片的板级头会声明 LED、
Flash、看门狗等驱动；这一档只有一颗 CMSDK APB UART0。
`@author xw`

### `void arkrtos_board_fault_report(const char *name, uint32 cfsr, uint32 `

```c
void arkrtos_board_fault_report(const char *name, uint32 cfsr, uint32 hfsr, uint32 mmfar, uint32 bfar);
```

**异常现场输出（覆盖 port 层弱钩子，可选）**
本档没有故障恢复链路，四个 fault body 打印完现场就停机。

### `int32 arkrtos_board_uart_dev_register(void);`

```c
int32 arkrtos_board_uart_dev_register(void);
```

**把 CMSDK APB UART0 注册成设备框架里的 ttyS0（SHELL_DEV_NAME）**
Shell 不直接用板级打印函数，它按设备打开控制台，所以板级必须先把
名字注册进去。SHELL_ENABLE == 0 时本函数是「不占用名字」的空实现
（返回 0，但没有任何设备被挂上）。
**返回**：0 成功；负值失败（同名 / 表满 / 描述符缺项）

## board/qemu_riscv32/arkrtos_board.c

### `#include "arkrtos_hal.h" #include "arkrtos_config.h" #include "arkrtos`

```c
#include "arkrtos_hal.h" #include "arkrtos_config.h" #include "arkrtos_board.h" #include "arkrtos_task.h"   /* arkrtos_current_task_id（故障现场的任务号） */ #include "arkrtos_cfg.h"    /* arkrtos_task_table：判当前任务是不是 U 模式 */ #include "arkrtos_trace.h"  /* arkrtos_trace_init()：追踪随板起来 */
```

**Ark RTOS 板级实现 - QEMU `virt` 机器（RISC-V RV32，单 hart）**
这一份板级只做三件事：
1) 把 16550 UART 配成 8N1 并给出轮询输出；
2) 覆盖 port 层的弱板级钩子（开机横幅、致命异常报告）；
3) 提供 Flash / 看门狗的空桩 —— 注意是「明确返回失败」的空桩，
不是假装成功的桩：QEMU 上没有片内 Flash，也没有 IWDG，
声称擦写成功会让上层以为它真写进去了。
> 说明：中断入口（mtvec）与 mie/mstatus 的配置留在 port 层的默认实现里：
它是 RISC-V 特权架构的固定动作，不是板级知识。
`@author xw`

### `void arkrtos_board_uart_rx_hook(uint8 byte);`

```c
void arkrtos_board_uart_rx_hook(uint8 byte);
```

**每收到一个字节在中断里调一次（弱钩子，应用可覆盖）**
存在的意义是让"中断 -> 内核"这一段变成应用可见的事件：应用在
钩子里调 arkrtos_sem_post_from_isr()，就能拿到"在中断里唤醒任务"
的完整证据链（而不是靠轮询"看起来切过去了"）。
！！只能做中断安全的事：不能阻塞、不能长循环。

### `void arkrtos_board_uart_irq_init(void) {`

```c
void arkrtos_board_uart_irq_init(void) {
```

**中断接收：把 16550 的"接收数据可用"接到 PLIC，并打开该源**
三条一起才成立：
1) 16550 自己开 IER 的 RDA 位（否则它不会拉 INTx）；
2) PLIC 给 UART0 的 IRQ（virt 机器固定 = 10）一个非零优先级；
3) PLIC 的使能位与抢占阈值放行。
少了 2 或 3，串口会在 host 端收到字节时把数据静静丢掉 ——
表现为"能打不能收"，很容易误判成驱动写错。
发送仍然是轮询：QEMU 的 16550 发送永远就绪，用中断只会多一层
状态机而没有任何收益；真实板子上发送中断的意义是"别忙等"，
那是驱动层的取舍，与本移植要验证的"中断入口到得了内核"无关。

### `uint32 arkrtos_board_uart_rx_read(uint8 *buf, uint32 max) {`

```c
uint32 arkrtos_board_uart_rx_read(uint8 *buf, uint32 max) {
```

**从接收环形缓冲取数据（任务上下文）**
- `buf`：目标缓冲
- `max`：最多取多少字节
**返回**：实际取到的字节数（0 = 当前没有数据）

### `static void uart_isr(void) {`

```c
static void uart_isr(void) {
```

**16550 中断服务：把源摘干净再返回**
电平触发断不能"看一眼就走"——IIR 的 bit0 还在就说明没摘净，
PLIC 会立刻再投一次，表现为中断风暴把节拍饿死。所以这里是
"按 IIR 的类型把对应寄存器读到空"的循环。

### `void arkrtos_port_external_isr(uint32 irq) {`

```c
void arkrtos_port_external_isr(uint32 irq) {
```

**外部中断分发（覆盖 port 层弱实现）**
只认 UART0。其它中断号只计数不处理 —— 不假装处理，也不停机：
停机会把一个配错的 plic_enable() 变成整机死机。

### `static uint32 board_putc_can_lock(void) {`

```c
static uint32 board_putc_can_lock(void) {
```

**当前上下文能不能关中断（执行 csrr*）**
RV32 上 U 模式执行任何 CSR 指令都是 mcause=2（非法指令），
而 putc 的临界区用的正是 csrrc。U 模式任务打印时只能跳过它：
那条窗口本来就只是一次 store，U 模式拿不到"真正原子"的代价
是极端抢占下可能丢一个字，这与"打印直接把任务打死"不是一个量级。
判据取任务表的 is_priv —— 与 port 层决定 mstatus.MPP 用的是
同一个字段，不另立一套状态。trap 上下文里 MIE 已经是 0，
本来就不需要临界区，这里也一并跳过。
**返回**：1 = 可以进临界区；0 = 当前是 U 模式任务，必须跳过

## board/qemu_riscv32/arkrtos_board.h

**QEMU `virt`（RISC-V RV32）板级接口**
只暴露控制台输出与板级初始化。真实芯片的板级头会声明 LED、
Flash、看门狗等驱动；QEMU 上这些都不存在，所以这里只有 16550。
`@author xw`

### `void arkrtos_board_uart_irq_init(void);`

```c
void arkrtos_board_uart_irq_init(void);
```

**开启 16550 的中断接收（IER.RDA）+ 使能 PLIC 上的 UART0 源**
必须在 arkrtos_port_irq_init() 之后调：PLIC 只能在内核已能接
外部中断之后才启用源，否则第一个字节就可能把系统栽在中断入口里。

### `uint32 arkrtos_board_uart_rx_read(uint8 *buf, uint32 max);`

```c
uint32 arkrtos_board_uart_rx_read(uint8 *buf, uint32 max);
```

**从接收环形缓冲取数据（任务上下文）**

### `uint32 arkrtos_board_uart_isr_count(void);`

```c
uint32 arkrtos_board_uart_isr_count(void);
```

中断层读数：进过几次串口 ISR / 收过多少字节 / 满缓冲丢了多少

### `uint32 arkrtos_board_uart_unknown_irq(void);`

```c
uint32 arkrtos_board_uart_unknown_irq(void);
```

投到本板但不属于 UART0 的外部中断号个数（正常应为 0）

### `void arkrtos_board_uart_rx_hook(uint8 byte);`

```c
void arkrtos_board_uart_rx_hook(uint8 byte);
```

**每收到一个字节在 ISR 里调一次（弱钩子，应用覆盖）**
> 说明：只能做中断安全的事：不能阻塞、不能长循环。

### `void arkrtos_port_fault_detail(uint32 mcause, uint32 mtval, uint32 fro`

```c
void arkrtos_port_fault_detail(uint32 mcause, uint32 mtval, uint32 from_priv);
```

**PMP 违规现场（覆盖 port 层弱钩子；mcause / mtval / 来源特权）**
> 说明：只在 ARKRTOS_USE_PRIV == 1 且真的发生违规时被调用。

### `int32 arkrtos_board_uart_dev_register(void);`

```c
int32 arkrtos_board_uart_dev_register(void);
```

**把 16550 注册成设备框架里的 ttyS0（SHELL_DEV_NAME）**
Shell 不直接用板级打印函数，它按设备打开控制台，所以板级必须先把名字注册进去。
**返回**：0 成功；负值失败（同名 / 表满 / 描述符缺项）

## board/qemu_riscv32/drvblk.h

**QEMU `virt`（RISC-V RV32）板级块设备注册 - RAM 模拟的 NOR 语义设备**
这一块存储只回答一个问题：**在没有 Flash 控制器的平台上，
文件系统 / 安装链路上面的每一层能不能照常跑**。
它不是「假装有 NOR」。三条与真实 NOR 相同的语义被严格实现：

### `#define ARKRTOS_QEMU_BLK_NAME        "ram0"`

```c
#define ARKRTOS_QEMU_BLK_NAME        "ram0"
```

注册名（文件系统卷挂在它上面）

### `#define ARKRTOS_QEMU_BLK_SIZE        (512u * 1024u)`

```c
#define ARKRTOS_QEMU_BLK_SIZE        (512u * 1024u)
```

容量

### `#define ARKRTOS_QEMU_BLK_ERASE       (4096u)`

```c
#define ARKRTOS_QEMU_BLK_ERASE       (4096u)
```

擦除单位（与 littlefs 的 block size 一致）

### `int32 arkrtos_board_blk_init(void);`

```c
int32 arkrtos_board_blk_init(void);
```

**注册 ram0 到块设备层。**
**返回**：0 成功；-1 注册失败（表满 / 名字非法 / 描述符缺项）

### `uint32 arkrtos_board_blk_bytes_written(void);`

```c
uint32 arkrtos_board_blk_bytes_written(void);
```

**已编程的字节数（写成功累计），用于证明"真的写进去了"**

### `uint32 arkrtos_board_blk_write_rejected(void);`

```c
uint32 arkrtos_board_blk_write_rejected(void);
```

**被拒绝的覆写次数（目标字节不是 0xFF），用于证明 NOR 语义在生效**

### `uint32 arkrtos_board_blk_erase_count(void);`

```c
uint32 arkrtos_board_blk_erase_count(void);
```

**擦除次数**

## board/stm32f401/arkrtos_board.c

### `#include "stm32f4xx.h" #include "stm32f4xx_hal.h"   /* HAL_IncTick(): `

```c
#include "stm32f4xx.h" #include "stm32f4xx_hal.h"   /* HAL_IncTick(): 板级补 HAL 毫秒时基 */ #include "arkrtos_hal.h" #include "arkrtos_dev.h" #include "arkrtos_task.h" #include "arkrtos_config.h"
```

**Ark RTOS 板级移植层 - STM32F401**
实现 port 层要求板级提供的基础配置：
- FPU 使能（CPACR + FPCCR）
- NVIC 优先级分组与内核异常优先级
- 板载设备注册（ttyS0 = USART2 / led0 = PC13）
- CPU 异常向量与系统节拍入口
其余 CPU 相关实现全部在 port/arm/cortex-m4/，
board/ 只承担芯片相关的差异。
`@author xw`
`@date 2026.05.03`

## board/stm32f401/drvflash.c

**STM32F401 片内 Flash 擦写驱动实现（HAL 库）**
STM32F401（512KB）的扇区划分：
- 扇区 0~3 ：16KB
- 扇区 4   ：64KB

### `static uint32 arkrtos_flash_sector_index(uint32 addr) {`

```c
static uint32 arkrtos_flash_sector_index(uint32 addr) {
```

**计算地址所在的扇区号**
- `addr`：片内 Flash 地址
**返回**：扇区号（本芯片 0~7），地址非法返回 0xFFFFFFFF

## board/stm32f401/drvflash.h

**STM32F401 片内 Flash 擦写驱动（板级）**
为内核 Loader 提供 Flash 擦除/编程能力。接口契约定义在
kernelsrc/include/arkrtos_hal.h 中（arkrtos_port_flash_*），
本文件仅声明板级实现，供板级代码直接调用。

### `int32 arkrtos_port_flash_erase(uint32 addr, uint32 size);`

```c
int32 arkrtos_port_flash_erase(uint32 addr, uint32 size);
```

**擦除 Flash 区间（按扇区擦除，自动对齐到扇区边界）**
- `addr`：起始地址（必须位于片内 Flash）
- `size`：字节长度
**返回**：0=成功，-1=失败

### `int32 arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 `

```c
int32 arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 len);
```

**写入 Flash（按字节编程，写入前该区间必须已擦除）**
- `addr`：起始地址
- `data`：数据指针
- `len`：字节长度
**返回**：0=成功，-1=失败

### `uint32 arkrtos_port_flash_sector_size(uint32 addr);`

```c
uint32 arkrtos_port_flash_sector_size(uint32 addr);
```

**获取指定地址所在扇区的大小（字节）**
- `addr`：Flash 地址
**返回**：扇区大小；地址非法返回 0

## board/stm32f427/arkrtos_board.c

### `#include "stm32f4xx.h" #include "stm32f4xx_hal.h"   /* HAL_IncTick(): `

```c
#include "stm32f4xx.h" #include "stm32f4xx_hal.h"   /* HAL_IncTick(): 板级补 HAL 毫秒时基 */ #include "arkrtos_hal.h" #include "arkrtos_dev.h" #include "arkrtos_task.h" #include "arkrtos_config.h"
```

**Ark RTOS 板级移植层 - STM32F427**
实现 port 层要求板级提供的基础配置：
- FPU 使能（CPACR + FPCCR）
- NVIC 优先级分组与内核异常优先级
- 板载设备注册（ttyS0 / led0 / led1）
- CPU 异常向量与系统节拍入口
其余 CPU 相关实现全部在 port/arm/cortex-m4/，
board/ 只承担芯片相关的差异。
`@author xw`
`@date 2026.05.03`

## board/stm32f427/drvblk.h

**STM32F427 board level block device registration**
Registers the two non-volatile backends this board has:
int0 - the internal flash image pool region (see
config/arkrtos_partition.h). Memory mapped, erased in

### `int32 arkrtos_board_blk_init(void);`

```c
int32 arkrtos_board_blk_init(void);
```

**Register the board backends with the kernel block device registry**
**返回**：0 = both registered, -1 = at least one registration was refused
> 说明：Called once from arkrtos_dev_board_init(); no hardware is touched.

## board/stm32f427/drvflash.c

**STM32F427 片内 Flash 擦写驱动实现（HAL 库）**
支持 1MB / 2MB 两种扇区划分：
- 扇区 0~3  ：16KB
- 扇区 4    ：64KB

### `static uint32 arkrtos_flash_sector_index(uint32 addr) {`

```c
static uint32 arkrtos_flash_sector_index(uint32 addr) {
```

**计算地址所在的扇区号**
- `addr`：片内 Flash 地址
**返回**：扇区号（0~23），地址非法返回 0xFFFFFFFF

## board/stm32f427/drvflash.h

**STM32F427 片内 Flash 擦写驱动（板级）**
为内核 Loader 提供 Flash 擦除/编程能力。接口契约定义在
kernelsrc/include/arkrtos_hal.h 中（arkrtos_port_flash_*），
本文件仅声明板级实现，供板级代码直接调用。

### `int32 arkrtos_port_flash_erase(uint32 addr, uint32 size);`

```c
int32 arkrtos_port_flash_erase(uint32 addr, uint32 size);
```

**擦除 Flash 区间（按扇区擦除，自动对齐到扇区边界）**
- `addr`：起始地址（必须位于片内 Flash）
- `size`：字节长度
**返回**：0=成功，-1=失败

### `int32 arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 `

```c
int32 arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 len);
```

**写入 Flash（按字节编程，写入前该区间必须已擦除）**
- `addr`：起始地址
- `data`：数据指针
- `len`：字节长度
**返回**：0=成功，-1=失败

### `uint32 arkrtos_port_flash_sector_size(uint32 addr);`

```c
uint32 arkrtos_port_flash_sector_size(uint32 addr);
```

**获取指定地址所在扇区的大小（字节）**
- `addr`：Flash 地址
**返回**：扇区大小；地址非法返回 0

## board/stm32f427/drvgpio_stm32.c

**STM32F427 GPIO 控制器 + EXTI 中断线（Linux 驱动写法，走同一条 shim）**
这是**第二块板子上的第一份 Linux 写法驱动**，存在的理由只有一个：
证明「换平台只改板级」。i.MX6UL 的 gpio-mxc 证明了 shim 能跑通一种
控制器；如果只有它一份，任何"shim 其实按 i.MX 的形状写死了"的说法

### `int stm32_gpio_route_exti(unsigned int bank, unsigned int pin) {`

```c
int stm32_gpio_route_exti(unsigned int bank, unsigned int pin) {
```

**把某个 bank 的第 pin 号引脚接到 EXTI 第 pin 号线**
**返回**：0 成功；-ENODEV 控制器还没 probe；-EINVAL 越界；-EBUSY 已被别的 bank 占用

### `int stm32_gpio_stat(unsigned int bank, uint32 *moder, uint32 *idr, uin`

```c
int stm32_gpio_stat(unsigned int bank, uint32 *moder, uint32 *idr, uint32 *odr, uint32 *exti_imr, int32 *virq_base) {
```

**读一路 bank 的方向/电平/中断使能（演示与门禁对账用）**
**返回**：0 成功；-ENODEV 控制器还没 probe；-EINVAL 出参为空或 bank 越界

### `int stm32_gpio_board_register(void) {`

```c
int stm32_gpio_board_register(void) {
```

**板级：登记 STM32F4 GPIO/EXTI 的平台设备（失败 = 响亮返回）**
**返回**：0 成功；负 = 总线拒绝

## board/stm32f427/drvgpio_stm32.h

**STM32F427 GPIO + EXTI 驱动的板级接口**
驱动本身是 Linux 写法（`platform_driver` + `gpio_chip` + `irq_chip`），
这三条是**板级**才需要知道的：登记设备、把一个 bank 的引脚接到
EXTI 线、以及查询控制器的探测读数。内核核心与 shim 一行都不认这些。

### `int  stm32_gpio_board_register(void);`

```c
int  stm32_gpio_board_register(void);
```

**板级登记：把一个 GPIO 控制器（11 个 bank）+ EXTI 挂上 platform 总线**
**返回**：0 成功；负 = 总线拒绝（设备/驱动账本满等）
> 说明：登记只入表；真正的 probe 由 `arkrtos_ldrv_init()` 统一做。

### `void stm32_gpio_board_unregister(void);`

```c
void stm32_gpio_board_unregister(void);
```

**反向：注销平台设备（还没 probe 的队列项才会被摘掉）**

### `int  stm32_gpio_route_exti(unsigned int bank, unsigned int pin);`

```c
int  stm32_gpio_route_exti(unsigned int bank, unsigned int pin);
```

**把某个 bank 的第 pin 号引脚接到 EXTI 第 pin 号线**
- `bank`：0 = GPIOA .. 10 = GPIOK
- `pin`：0..15
**返回**：0 成功；-ENODEV 控制器还没 probe；-EINVAL 越界；
-EBUSY 这条线已经被另一个 bank 占了（EXTI 线是片内独占资源）
这是 Linux 里 pinctrl 的活。做成显式调用而不是让 `gpio_to_irq()`
顺手改寄存器：查询口不该有配置副作用。

### `int  stm32_gpio_stat(unsigned int bank, uint32 *moder, uint32 *idr, ui`

```c
int  stm32_gpio_stat(unsigned int bank, uint32 *moder, uint32 *idr, uint32 *odr, uint32 *exti_imr, int32 *virq_base);
```

**读一路 bank 的方向/电平/中断使能（演示与门禁对账用）**
**返回**：0 成功；-ENODEV 控制器还没 probe

## board/stm32f427/drvnor.c

**STM32F427 onboard SPI NOR flash (W25Q128, 16 MiB) - board level**
See drvnor.h for the schematic wiring. SPI2 + PE15 chip select.
Why this file initialises the SPI pins itself instead of relying on
the CubeMX generated HAL_SPI_MspInit(): board/ is a standalone layer

### `static int32 nor_tx(const uint8 *buf, uint32 len) {`

```c
static int32 nor_tx(const uint8 *buf, uint32 len) {
```

**Send len bytes with CS held low for the whole call**

### `static int32 nor_rx(uint8 *buf, uint32 len) {`

```c
static int32 nor_rx(uint8 *buf, uint32 len) {
```

**Receive len bytes (clocks out 0xFF) with CS held low for the whole call**

### `static void nor_cmd_addr(uint8 *hdr, uint8 cmd, uint32 addr) {`

```c
static void nor_cmd_addr(uint8 *hdr, uint8 cmd, uint32 addr) {
```

**Build the 4-byte "cmd + 24-bit address" header**

## board/stm32f427/drvnor.h

**STM32F427 onboard SPI NOR flash (W25Q128, 16 MiB) - board level**
Wiring taken from the board schematic
(example/stm32f427/开发板资料/原理图.pdf, U4 = W25Q128, SPI FLASH block):
U4 pin 1  CS        -> PE15   (plain GPIO, no external pull-up)

### `#define ARKRTOS_NOR_SECTOR_BYTES    (4096u)`

```c
#define ARKRTOS_NOR_SECTOR_BYTES    (4096u)
```

**Erase granularity of this part, in bytes (4 KiB sectors)**

### `#define ARKRTOS_NOR_JEDEC_W25Q128   (0xEF4018u)`

```c
#define ARKRTOS_NOR_JEDEC_W25Q128   (0xEF4018u)
```

**Winbond JEDEC id read back on a healthy W25Q128 (0xEF / 0x40 / 0x18)**

### `int32 arkrtos_nor_init(void);`

```c
int32 arkrtos_nor_init(void);
```

**Bring up SPI2 + CS GPIO and identify the chip**
**返回**：0 = chip answered with a recognized JEDEC id, -1 = no/bogus chip
> 说明：Safe to call more than once; the second call only re-reads the id.

### `uint8 arkrtos_nor_present(void);`

```c
uint8 arkrtos_nor_present(void);
```

**Was the chip identified successfully by arkrtos_nor_init()?**
**返回**：1 = present, 0 = not present (all other calls then fail fast)

### `uint32 arkrtos_nor_jedec_id(void);`

```c
uint32 arkrtos_nor_jedec_id(void);
```

**Last JEDEC id read (0 when absent)**

### `uint32 arkrtos_nor_capacity(void);`

```c
uint32 arkrtos_nor_capacity(void);
```

**Capacity in bytes derived from the JEDEC id (0 when absent)**

### `uint32 arkrtos_nor_sector_size(void);`

```c
uint32 arkrtos_nor_sector_size(void);
```

**Erase granularity in bytes (always 4096 for this part)**

### `int32 arkrtos_nor_read(uint32 addr, uint8 *buf, uint32 len);`

```c
int32 arkrtos_nor_read(uint32 addr, uint8 *buf, uint32 len);
```

**Read len bytes (no alignment requirement)**
**返回**：0 = success, -1 = not present / len == 0 / range out of device

### `int32 arkrtos_nor_write(uint32 addr, const uint8 *data, uint32 len);`

```c
int32 arkrtos_nor_write(uint32 addr, const uint8 *data, uint32 len);
```

**Write len bytes, splitting on 256-byte pages as needed**
The target range must already be erased: NOR programming can only
clear bits, so writing over a non-0xFF byte silently ANDs the data.
This is the caller's contract, same as any raw flash API.
**返回**：0 = success, -1 = failure (not present, out of range, timeout)

### `int32 arkrtos_nor_erase_sector(uint32 addr);`

```c
int32 arkrtos_nor_erase_sector(uint32 addr);
```

**Erase the 4 KiB sector containing addr. @return 0 = success**

### `int32 arkrtos_nor_erase(uint32 addr, uint32 size);`

```c
int32 arkrtos_nor_erase(uint32 addr, uint32 size);
```

**Erase every 4 KiB sector overlapping [addr, addr + size)**
**返回**：0 = success, -1 = failure

### `int32 arkrtos_nor_wait_ready(uint32 timeout_ms);`

```c
int32 arkrtos_nor_wait_ready(uint32 timeout_ms);
```

**Busy-wait until WIP clears. @return 0 = idle, -1 = timeout**

## board/stm32h743/arkrtos_board.c

### `#include "stm32h7xx.h" #include "stm32h7xx_hal.h"   /* HAL_IncTick(): `

```c
#include "stm32h7xx.h" #include "stm32h7xx_hal.h"   /* HAL_IncTick(): 板级补 HAL 毫秒时基 */ #include "arkrtos_hal.h" #include "arkrtos_dev.h" #include "arkrtos_task.h" #include "arkrtos_config.h"
```

**Ark RTOS 板级移植层 - STM32H743**
实现 port 层要求板级提供的基础配置：
- FPU 使能（CPACR + FPCCR）
- NVIC 优先级分组与内核异常优先级
- 板载设备注册（ttyS0 / led0）
- CPU 异常向量与系统节拍入口
其余 CPU 相关实现全部在 port/arm/cortex-m7/，
board/ 只承担芯片相关的差异。
本文件由 F427 版本派生，改动只有四处，逐条列出以便核对：
1. 头文件换成 stm32h7xx.h / stm32h7xx_hal.h；
2. 灯只剩一颗（PC13，低电平点亮），注册名仍是 "led0"；
3. 不再注册 led1/led2；
4. 块设备只有内部的 int0（QSPI NOR 见 drvqspi.c：默认关，只做取证）。
CPACR/FPCCR 的位、NVIC 优先级数值、SysTick 补 HAL 时基的算法
与 F427 完全一致：这些是 ARMv7-M 架构与内核节拍约定，
不是芯片差异，改了就是引入新的行为。
`@author xw`
`@date 2026.11.04`

## board/stm32h743/drvblk.h

**STM32H743 board level block device registration**
Registers the non-volatile backends this board has *today*:
int0 - the internal flash image pool region (see
config/stm32h743/arkrtos_partition.h). Memory mapped,

### `int32 arkrtos_board_blk_init(void);`

```c
int32 arkrtos_board_blk_init(void);
```

**Register the board backends with the kernel block device registry**
**返回**：0 = registered, -1 = registration was refused
> 说明：Called once from arkrtos_dev_board_init(); no hardware is touched.

## board/stm32h743/drvflash.c

**STM32H743 片内 Flash 擦写驱动实现（HAL 库）**
H743XI 是 2MB 双 bank 器件，每个 bank 8 个 128KB 扇区：
bank1  0x08000000 ~ 0x080FFFFF  sector 0~7
bank2  0x08100000 ~ 0x081FFFFF  sector 8~15（HAL 口径仍写 0~7 + BANK_2）

### `static uint32 arkrtos_flash_sector_index(uint32 addr) {`

```c
static uint32 arkrtos_flash_sector_index(uint32 addr) {
```

**计算地址所在的扇区号（0 ~ 15，跨 bank 连续编号）**
**返回**：扇区号；地址非法返回 0xFFFFFFFF

## board/stm32h743/drvflash.h

**STM32H743 片内 Flash 擦写驱动（板级）**
为内核 Loader 提供 Flash 擦除/编程能力。接口契约定义在
kernelsrc/include/arkrtos_hal.h 中（arkrtos_port_flash_*），
本文件仅声明板级实现，供板级代码直接调用。

### `int32 arkrtos_port_flash_erase(uint32 addr, uint32 size);`

```c
int32 arkrtos_port_flash_erase(uint32 addr, uint32 size);
```

**擦除 Flash 区间（按扇区擦除，自动对齐到扇区边界）**
- `addr`：起始地址（必须位于片内 Flash）
- `size`：字节长度
**返回**：0=成功，-1=失败

### `int32 arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 `

```c
int32 arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 len);
```

**写入 Flash（按 256 bit flash word 编程，写入前该区间必须已擦除）**
- `addr`：起始地址
- `data`：数据指针
- `len`：字节长度
**返回**：0=成功，-1=失败

### `uint32 arkrtos_port_flash_sector_size(uint32 addr);`

```c
uint32 arkrtos_port_flash_sector_size(uint32 addr);
```

**获取指定地址所在扇区的大小（字节）**
- `addr`：Flash 地址
**返回**：扇区大小；地址非法返回 0

## board/stm32h743/drvfmc.h

**STM32H743 board level external SDRAM (FMC SDRAM Bank1) bring-up**
The board carries a Winbond W9825G6KH-6: 32 MiB, 16-bit bus, four
banks, 13 row address bits (A0..A12) and 9 column address bits
(A0..A8), wired to FMC SDRAM Bank1 (SDNE0 / SDCKE0), therefore

### `int32 arkrtos_sdram_init(void);`

```c
int32 arkrtos_sdram_init(void);
```

**Bring the FMC SDRAM controller up and run the JEDEC init sequence**
**返回**：0 = ready, negative = the first step that failed
> 说明：Must run before anything touches the SDRAM region (the arkc arena and
the ramfs file buffers live there).  Called from
arkrtos_port_board_init(), which the kernel calls before any module
init.

### `int32 arkrtos_sdram_verify(void);`

```c
int32 arkrtos_sdram_verify(void);
```

**Prove the window: write one word at the far end and read it back**
**返回**：0 = verified, -1 = not configured, -2 = the window did not give the
word back
Separate from arkrtos_sdram_init() on purpose.  Init is called from
board init, before the fault handlers and the console exist, so it
may only do things that cannot fault; a bus error there leaves the
board silent with nothing on the UART to explain it.  Anything that
actually touches the window belongs here, where a failure is
reported (as PANIC BUS with the address) instead of swallowed.
If the memory path is wedged, this call does not return - the
fault handler runs.  That is the honest outcome, not a defect.

### `int32 arkrtos_sdram_ready(void);`

```c
int32 arkrtos_sdram_ready(void);
```

**1 = verified (data may be placed in the SDRAM), 0 = not verified**
> 说明：The distinction is what keeps "the registers look right" from being
reported as "the memory works": the arkc arena and the ramfs buffers
are only moved there when this says 1.

### `int32 arkrtos_sdram_configured(void);`

```c
int32 arkrtos_sdram_configured(void);
```

**1 = controller programmed (whether or not the window answers)**

### `int32 arkrtos_sdram_last_error(void);`

```c
int32 arkrtos_sdram_last_error(void);
```

**Step number at which the last init stopped (0 = succeeded)**
Board init runs before the console is up, so a failed bring-up
cannot report itself through a log line; this is what the shell
command and the boot path read instead.
-1 = this board declares no SDRAM, -2 = SDCLK out of range,
-3..-7 = the JEDEC step that never completed, -8 = the controller
did not report Normal mode.  A window that answers nothing is not
in here: bring-up never touches the window (see
arkrtos_sdram_verify).

### `typedef struct {`

```c
typedef struct {
```

**Geometry actually programmed, for logs and the shell command**

### `void arkrtos_sdram_geo(arkrtos_sdram_geo_t *out);`

```c
void arkrtos_sdram_geo(arkrtos_sdram_geo_t *out);
```

**Copy the programmed geometry out (zeros when not initialised)**

### `int32 arkrtos_sdram_selftest(uint32 *fail_addr, uint32 *expect, uint32`

```c
int32 arkrtos_sdram_selftest(uint32 *fail_addr, uint32 *expect, uint32 *got);
```

**Walk the whole chip: bus tests, address-uniqueness test, full sweep**
- `fail_addr`：first failing address (may be NULL)
- `expect`：value expected at that address (may be NULL)
- `got`：value read back (may be NULL)
**返回**：0 = pass, >0 = number of failures, negative = not initialised
Address uniqueness is the part that matters: a wrong row/column
geometry or a timing violation does not produce random garbage, it
produces aliasing (two addresses hitting the same cell).  A pattern
written at an address-derived value catches exactly that.

### `int arkrtos_sdram_shell_cmd(int argc, char *argv[]);`

```c
int arkrtos_sdram_shell_cmd(int argc, char *argv[]);
```

**Shell command "sdram": see arkrtos_sdram_shell_cmd() usage string**
**返回**：0 = ok, -1 = not configured / the request failed
> 说明：Declared here and registered by the board through the public
external-command table, so the kernel shell does not need to know
this board exists (at ARKRTOS_USE_SDRAM=0 the command table is
byte-for-byte what it was).

## board/stm32h743/drvqspi.c

**STM32H743 board level QSPI NOR (W25Q64) bring-up - see drvqspi.h**
只做"能不能读到这颗芯片"的取证：JEDEC ID、状态寄存器、间接读、
内存映射读、QUADSPI 寄存器。没有擦写，没有文件系统。
引脚（来自 dts/stm32h743.dts 的记录，不是从数据手册推的）：

### `static uint32 nor_ms_to_cyc(uint32 ms) {`

```c
static uint32 nor_ms_to_cyc(uint32 ms) {
```

**把一个毫秒超时换算成 DWT 周期数（本板 DWT 计的是 CPU 周期）**

### `static void nor_cyc_start(void) {`

```c
static void nor_cyc_start(void) {
```

**把 DWT 周期计数器打开并清零（只用于量"一次传输到底花了多久"）**

### `static uint32 nor_cyc_now(void) {`

```c
static uint32 nor_cyc_now(void) {
```

**读 DWT 周期计数（480 MHz 下 1 us = 480 个周期）**

### `static void nor_gpio_out_high(GPIO_TypeDef *port, uint32 pin) {`

```c
static void nor_gpio_out_high(GPIO_TypeDef *port, uint32 pin) {
```

**把一根引脚配成推挽输出并置高**
为什么需要它：W25Q64 是标准 SPI + 双/四线共引脚封装，引脚 3 在单线
模式下是 /WP、引脚 7 是 /HOLD。QUADSPI 在单线模式里不驱动 IO2/IO3，
但 pad 仍在 AF 输出状态——实测 /WP 被拉低，芯片于是"允许读、拒绝
写"：0x9F/0x03/0x05 全对，而 WREN 之后 WEL 永远读回 0，扇区擦除
一字不动。所以单线模式下必须把这两根钉成 GPIO 输出高电平。

### `static void nor_pins_init(void) {`

```c
static void nor_pins_init(void) {
```

**打开 QUADSPI 与 GPIOF/GPIOG 的时钟，配置 6 根引脚**
> 说明：复用号是芯片事实（PF6/7/10 = AF9、PF8/9 = AF10、PG6 = AF10，逐根见文件头
NOR_AF_* 的注释），不是可调参数；写错的表现
是"读到 0x000000 / 0xFFFFFF"，与"芯片没焊"极像，所以每一根都单独
写出来，不靠循环下标推断。

### `static void nor_set_af(uint32 af_pf, uint32 af_pg) {`

```c
static void nor_set_af(uint32 af_pf, uint32 af_pg) {
```

**把 6 根引脚整体切到指定的复用号（PF* 一个、PG6 一个）**
真实映射是 PF6/7/10=AF9、PF8/9=AF10、PG6=AF10，**两组不同号**，
所以这个"整组同号"的入口已经无法表达正确的组合——它只留作反证：
把整组打到 AF10 或 AF11，能复现"传输不完成"；把整组打到 AF9，
能复现"传输完成但零数据"。要让芯片真的应答，请走 nor_pins_init()。
这个入口只为取证存在，不许它参与正常启动路径。

### `static int32 nor_reg_init(void) {`

```c
static int32 nor_reg_init(void) {
```

**打开 QUADSPI 外设时钟、复位一次、写 CR/DCR，并把回读值核对一遍**
**返回**：0 = 寄存器与写入值一致；负值为 ARKRTOS_NOR_ERR_x

### `static void nor_bb_pin_cfg(GPIO_TypeDef *port, uint32 pin, uint32 is_o`

```c
static void nor_bb_pin_cfg(GPIO_TypeDef *port, uint32 pin, uint32 is_output) {
```

**把一根 QSPI 引脚配成普通 GPIO（1 = 输出，0 = 输入）**

### `static uint8 nor_bb_xfer(uint8 out) {`

```c
static uint8 nor_bb_xfer(uint8 out) {
```

**SPI mode 0 收发一个字节（MSB 先出，上升沿采样）**

### `static void nor_bb_enter(void) {`

```c
static void nor_bb_enter(void) {
```

**位敲模式进出：把 6 根引脚从 QUADSPI 手上接管/交还**

### `static void nor_bb_leave(void) {`

```c
static void nor_bb_leave(void) {
```

**把引脚交回 QUADSPI 并让它重新起作用**

### `static void nor_bb_cmd(uint8 cmd, uint8 *out, uint32 outlen) {`

```c
static void nor_bb_cmd(uint8 cmd, uint8 *out, uint32 outlen) {
```

**位敲发一条命令（可选读回 outlen 字节）**
它是整个驱动的"外部见证人"：位敲只依赖 GPIO，不依赖 QUADSPI 的
任何配置。外设说的话与它对不上时，以位敲为准。

### `static int32 nor_wait_idle(void) {`

```c
static int32 nor_wait_idle(void) {
```

**等 BUSY 落下（上一次传输结束）**

### `static void nor_clear_flags(void) {`

```c
static void nor_clear_flags(void) {
```

**清掉 QUADSPI 的四个标志位**
只清 TCF/TEF 是不够的：一次失败或超时之后，FIFO 里可能还留着没被
取走的字节（SR.FLEVEL>0），下一条读命令的第一个字节就会读到上一条
命令遗留的数据，末尾那一个字节则永远等不到——现象是"读全 0/读超时"，
看起来像芯片坏了。所以这里把 TOF/SMF 一起清掉，并让调用方先排空 FIFO。

### `static void nor_drain_fifo(void) {`

```c
static void nor_drain_fifo(void) {
```

**把 FIFO 里残留的字节读走（每次取 DR 都会让 FLEVEL 减一）**

### `static int32 nor_recover(void) {`

```c
static int32 nor_recover(void) {
```

**把外设退回"干净可发命令"的状态**
用在任何一次失败之后。做法是整块复位 QUADSPI（RCC 复位位）再按配置
重来：比逐位修补可靠，因为坏状态的具体形状不止一种（残留 FIFO、
ABORT 位没落、CCR 停在半截命令）。复位是幂等的，代价只有微秒级。

### `static int32 nor_fifo_get(uint8 *out) {`

```c
static int32 nor_fifo_get(uint8 *out) {
```

**从 FIFO 取一个字节**
> 说明：只在 FLEVEL>0 时读 DR：TC 已置但 FIFO 空，说明命令早结束了却少给了
数据（引脚/配置问题），这时读 DR 会拿到上一次的残留，属于"错答案"，
所以直接报错。

### `static int32 nor_indirect_read(uint8 instr, uint32 addr, uint32 has_ad`

```c
static int32 nor_indirect_read(uint8 instr, uint32 addr, uint32 has_addr, uint8 *buf, uint32 len) {
```

**发一条 1 线间接读命令并收 len 个字节**
- `instr`：指令字节（0x9F / 0x05 / 0x03 ...）
- `addr`：24 位地址（has_addr = 0 时不使用）
- `has_addr`：是否带地址段（JEDEC/状态寄存器命令不带）
> 说明：写入顺序与 HAL 一致：DLR -> AR -> CCR（写 CCR 触发传输）。

### `static int nor_dr_width(void) {`

```c
static int nor_dr_width(void) {
```

**同一笔 0x9F 用两种宽度取 DR：8 位逐字节 vs 32 位整字**
为什么需要它：外设确实在按 SCK 时钟跑（周期随分频线性变化），
但每个字节读出来都是 0x00。若 32 位整字能读到 0xEF4017，那问题
就在"FIFO 读取宽度"这一层，而不是引脚或波形；反之才能把"数据没
进来"钉在总线侧。

### `static int nor_write_path_probe(void) {`

```c
static int nor_write_path_probe(void) {
```

**用 QUADSPI 发一条 0x06（Write Enable），再用位敲读 SR1 看 WEL 位**
这是把"写路径"和"读路径"分开的关键实验：
- 0x06 没有数据阶段，只要 CS/CLK/DI 三根线真的到了器件，器件就会
置 WEL；位敲读回 SR1 时 WEL=1 就证明"外设确实在驱总线"。
- 若 WEL 一直是 0，那 QUADSPI 根本没有把命令送到器件上，问题在
引脚/外设侧，而不是"读回来的字节为什么是 0"。
位敲读 SR1 会临时接管引脚，所以函数末尾把 AF 与 QUADSPI 都还原。

### `static int nor_edge_probe(void) {`

```c
static int nor_edge_probe(void) {
```

**用 EXTI 的 pending 位当"硬件示波器"：传输期间 CLK/NCS/DI 到底有没有动**
前面所有引脚观察都有一个共同缺陷：CPU 在写 CCR 期间被总线挡住，
等它回头读 GPIO->IDR 时传输已经结束，于是永远看到 0 个边沿。EXTI 的
pending 位由硬件在边沿上置位，不需要 CPU 参与，传输结束后再读即可。
这就是"这条线到底通不通"的判定仪器：
CLK rising 有 pending ⇒ 外设真的在驱 SCK；
NCS falling 有 pending ⇒ 外设真的在拉片选。
两者都在、数据却还是 0，问题就只能落在数据输入这根线上。

### `static int nor_bus_probe(void) {`

```c
static int nor_bus_probe(void) {
```

**在一条长读命令期间用 GPIO->IDR 看总线：CLK 到底动没动、NCS 到底拉没拉**
为什么需要它：位敲（一样的三根线、一样的电平）能读到 0xEF4017，
QUADSPI 却只能收到 0x000000。这两种结果同时成立时，"引脚不对/芯片不应答"
已经被位敲排除了，剩下唯一没被观测的就是"外设到底有没有在驱这几根线"。
AF 模式下 GPIOx->IDR 仍然回报引脚真实电平（drvfmc.c 用同一个办法看
FMC 输出），所以这个探针不占引脚、不改配置，只是站在旁边看。
**返回**：0 = 探针跑完（读数含义在打印里，不在这里判）

### `static int32 nor_abort(void) {`

```c
static int32 nor_abort(void) {
```

**中止当前传输（内存映射模式必须先退出，否则下一次命令拿不到总线）**

### `static int32 nor_read_sr2(uint8 *sr2) {`

```c
static int32 nor_read_sr2(uint8 *sr2) {
```

**读状态寄存器 2（0x35）：bit1 = QE，只有它置位才允许发 0xEB**

### `static int32 nor_bitbang_read(uint32 addr, uint8 *buf, uint32 len) {`

```c
static int32 nor_bitbang_read(uint32 addr, uint8 *buf, uint32 len) {
```

**位敲读一笔：两条读通路里的"参照臂"，只在自证/回落/对照时用**

### `static int32 nor_mm_read_mode(uint32 addr, uint8 *buf, uint32 len, int`

```c
static int32 nor_mm_read_mode(uint32 addr, uint8 *buf, uint32 len, int32 mode) {
```

**内存映射读一笔：进 MM -> 逐字节拷 -> abort 退出**
- `mode`：1 = 0x03（指令/地址/数据各 1 线）；2 = 0xEB（地址与数据 4 线 + 6 空周期）
**返回**：0 = 拷贝完成且已退出 MM；负值 = 外设状态不对
> 说明：每次读都进出一次 MM。留在 MM 里能省掉几微秒的进门开销，但写/擦要抢
引脚，一旦忘了退出就是"写进不去、读全 0xFF"——为 256 字节的读去赌这
件事不值得：进出一次的代价是十几微秒，读一笔的收益是三个数量级。

### `static uint32 nor_mm_selftest(int32 mode) {`

```c
static uint32 nor_mm_selftest(int32 mode) {
```

**用「同一段地址、两条通路各读 32 字节」自证指定模式的内存映射读**
- `mode`：1 或 2，含义同 nor_mm_read_mode()
**返回**：1 = 通过（可以启用）；0 = 不通过（不得启用）
两条判据缺一不可：① MM 与位敲逐字节相同；② 内容本身不是一片同值。
候选窗口两处：卷首（0，littlefs 超级块/元数据所在地）与最后一个
4 KiB 扇区的首 32 字节（不在文件系统卷内）。两处都拿不到"非同值"
就判不通过——此时位敲是唯一有证据的通路，宁可慢。

### `static const char *nor_mm_mode_name(int32 mode) {`

```c
static const char *nor_mm_mode_name(int32 mode) {
```

**读通道的可读名字（只用于日志/命令回显）**

### `static void nor_select_read_channel(void) {`

```c
static void nor_select_read_channel(void) {
```

**启动时选定读通道：位敲 -> MM 1 线 ->（可选）MM 4 线，逐级自证**
每一级都要"上一级已通过"才试：4 线是 1 线之上的提速，1 线没立住
时试 4 线只会把两种故障混成一个现象。
从不写 SR2：为了跑快而改芯片的 QE/写保护配置，是拿"写不进去"换
"读得快"，这笔账在这个项目里不划算。

### `static int32 nor_indirect_write(uint8 instr, uint32 addr, uint32 has_a`

```c
static int32 nor_indirect_write(uint8 instr, uint32 addr, uint32 has_addr, const uint8 *buf, uint32 len) {
```

**一笔间接写：指令（+可选地址，1 线）+ 数据（1 线）**
- `instr`：指令字节（0x06 / 0x02 / 0x20 ...）
- `addr`：24 位地址；has_addr = 0 时不发地址段
- `has_addr`：是否带地址段
- `buf`：数据缓冲；len = 0 表示这笔命令没有数据段（如 WREN / SE）
- `len`：数据字节数（<= 256，页内）
**返回**：0 = 外设报告传输完成；负值 = 错
> 说明：为什么用 8 位写 DR：DCR.ABMODE/DMODE 都是 1 线，FIFO 按字节推进，
与读路径一一对应；用 32 位写会在 len 不是 4 的倍数时要额外处理尾字节。
观察到的事实：写 CCR 的 AHB 写会一直阻塞到这笔传输结束（与读路径
相同），所以发完 CCR 再逐字节写 DR 时，芯片侧已经在等数据了。

### `static int32 nor_read_sr1(uint8 *sr) {`

```c
static int32 nor_read_sr1(uint8 *sr) {
```

**读 SR1（0x05），顺带把 WIP/WEL 交给调用者判断**
**返回**：0 = 读到；负值 = 传输失败

### `static int32 nor_wait_ready(uint32 tmo_ms) {`

```c
static int32 nor_wait_ready(uint32 tmo_ms) {
```

**等芯片内部操作结束（SR1.WIP 清零）**
- `tmo_ms`：超时毫秒
**返回**：0 = 空闲；-1 = 超时或读状态失败
> 说明：为什么要等：擦除/编程在 CS 拉高之后仍继续，期间任何新命令都会被
芯片丢弃。不等就发下一条命令，读回的就是"上一次的内容"。

### `static int32 nor_write_enable(void) {`

```c
static int32 nor_write_enable(void) {
```

**发 WREN 并回读确认 WEL 真的置位**
**返回**：0 = WEL=1；负值 = 命令没到/被丢弃
> 说明：少了这一步，后面那次编程会一字不写却"返回成功"，读回还是 FF，
现象与"擦除没生效"完全一样，排查会绕很久。

### `static int32 nor_page_program(uint32 addr, const uint8 *data, uint32 l`

```c
static int32 nor_page_program(uint32 addr, const uint8 *data, uint32 len) {
```

**页编程：一次最多写一页（256B），调用者负责不跨页、且目标已擦**
**返回**：0 = 芯片报告完成；负值 = 失败

### `static int32 nor_sector_erase(uint32 addr) {`

```c
static int32 nor_sector_erase(uint32 addr) {
```

**扇区擦除（4 KiB）**
- `addr`：必须是 4 KiB 对齐的地址
**返回**：0 = 擦完；负值 = 参数/命令/超时失败

### `static void nor_bb_begin(void) {`

```c
static void nor_bb_begin(void) {
```

**接管引脚：关 QUADSPI、把 6 根脚变成 GPIO**

### `static void nor_bb_end(void) {`

```c
static void nor_bb_end(void) {
```

**交还引脚：恢复 AF 配置并整块复位 QUADSPI（清掉可能的残留状态）**

### `static void nor_bb_read_stream(uint32 addr, uint8 *buf, uint32 len) {`

```c
static void nor_bb_read_stream(uint32 addr, uint8 *buf, uint32 len) {
```

**位敲顺序读（0x03 + 24 位地址 + 数据），调用前必须已经 nor_bb_begin()**

### `static int32 nor_bb_read_sr1(uint8 *sr) {`

```c
static int32 nor_bb_read_sr1(uint8 *sr) {
```

**位敲读 SR1**

### `static int32 nor_bb_wait_ready(uint32 tmo_ms) {`

```c
static int32 nor_bb_wait_ready(uint32 tmo_ms) {
```

**位敲等 WIP 落（芯片内部操作结束）**

### `static int32 nor_bb_wren(void) {`

```c
static int32 nor_bb_wren(void) {
```

**位敲发 WREN 并回读确认 WEL**

### `static int32 nor_bb_page_program(uint32 addr, const uint8 *buf, uint32`

```c
static int32 nor_bb_page_program(uint32 addr, const uint8 *buf, uint32 len) {
```

**位敲页编程：写一页（<=256B），目标必须已擦**

### `static int32 nor_bb_erase_sector(uint32 addr) {`

```c
static int32 nor_bb_erase_sector(uint32 addr) {
```

**位敲扇区擦除（0x20，4 KiB）**

### `static uint32 nor_all_bytes(const uint8 *buf, uint32 len, uint8 value)`

```c
static uint32 nor_all_bytes(const uint8 *buf, uint32 len, uint8 value) {
```

**一块缓冲区里是否全是 value**

### `int32 arkrtos_board_nor_roundtrip(void) {`

```c
int32 arkrtos_board_nor_roundtrip(void) {
```

**用最后 4 KiB 扇区做一次"擦→写→读回→再擦"的往返自检**
**返回**：0 = 四步全过；负值 = 哪一步先失败
为什么必须做这一遍才敢注册块设备：JEDEC ID 只能证明"芯片在、
引脚通"，证明不了数据通路是双向的。写路径专用的三件事——WREN 的
WEL 置位、页编程完成、擦除后回读全 FF——每一条都可能单独失败，
而失败现场读起来都像"文件系统坏了"。这里把它们分开验。
为什么用最后那个扇区：文件系统卷只占 0..4 MiB，尾部扇区不归任何
人用；拿它当草稿不会碰到任何数据。**注意这条自检是破坏性的**：
它会擦掉 0x7FF000 起的 4 KiB，跑之前不能有东西住在那里。

### `static int nor_parse_hex(const char *s, uint32 *out) {`

```c
static int nor_parse_hex(const char *s, uint32 *out) {
```

**"0x1A2B" / "1A2B" 都按十六进制解析；成功返回 0**

### `static int nor_parse_dec(const char *s, uint32 *out) {`

```c
static int nor_parse_dec(const char *s, uint32 *out) {
```

**十进制解析（只用于长度，避免把 10 当成 0x10）**

### `static int nor_streq(const char *a, const char *b) {`

```c
static int nor_streq(const char *a, const char *b) {
```

**大小写不敏感的全串比较（不用 libc：这里只需要比较命令名）**

### `static int nor_parse_rd_args(int argc, char *argv[], const char *usage`

```c
static int nor_parse_rd_args(int argc, char *argv[], const char *usage, uint32 *addr, uint32 *len) {
```

**把 "read"/"mm" 共用的参数解析出来；失败时已经打印用法**

### `static uint32 nor_kbps10(uint32 bytes, uint32 cyc) {`

```c
static uint32 nor_kbps10(uint32 bytes, uint32 cyc) {
```

**0.1 KB/s 单位的吞吐 = 字节数 x 4687500 / CPU 周期（480 MHz 计数）**

### `static int nor_read_bench(uint32 kb) {`

```c
static int nor_read_bench(uint32 kb) {
```

**量两条读通道的吞吐，并把同一段数据逐字节对照**
- `kb`：每个通道读多少 KiB（1..64）
**返回**：0 = 量完（结论在打印里）
三个数一起看才有意义：位敲耗时、MM 耗时、memcmp 结果。判据：
① 两条通路内容相同，否则提速免谈（先把数据对上）；
② 位敲读数应落在历史量级（约 62 KB/s）——若它自己变了，说明量的
不是原来那条路（时钟被 "nor clk" 改过、引脚被别的驱动抢走），
这时两边的数都不能当"提速收益"；
③ MM 明显更快。三条都成立才叫"读通道换了"。

### `static void nor_dump_pins(void) {`

```c
static void nor_dump_pins(void) {
```

**打印 6 根 QSPI 引脚的复用与电平（只读寄存器，不会 fault）**

## board/stm32h743/drvqspi.h

**STM32H743 board level QSPI NOR (W25Q64) - 读 / 写 / 擦**
证据链的顺序（每一步都留了独立入口，别跳）：
1) 引脚复用：来自 ST 自家 CubeMX 器件库，PF6/7/10=AF9、PF8/9=AF10、
PG6=AF10。**同一端口上两个不同的复用号**是这个驱动第一版读全 0

### `#ifndef ARKRTOS_NOR_MM_QUAD #define ARKRTOS_NOR_MM_QUAD      (0u) #end`

```c
#ifndef ARKRTOS_NOR_MM_QUAD #define ARKRTOS_NOR_MM_QUAD      (0u) #endif
```

**读通道用不用 4 线（0xEB）：1 = SR2 的 QE 已置位时优先 4 线**
4 线带宽是 1 线的 4 倍，但它依赖芯片 SR2 的 QE 位（非易失，
W25Q64 出厂值不定）。本驱动**只读 QE、从不写 SR2**：为了跑快
去改芯片的写保护配置，等于拿"写不进去"换"读得快"。
默认 0：先用 1 线把"内存映射这条路本身"立住，4 线是它之上的
第二次提速，单独一个开关便于 A/B。

### `#define ARKRTOS_NOR_ERR_PARAM   (-1)`

```c
#define ARKRTOS_NOR_ERR_PARAM   (-1)
```

**参数非法（空指针 / 长度 0 / 越过 8 MB）**

### `#define ARKRTOS_NOR_ERR_HAL     (-2)`

```c
#define ARKRTOS_NOR_ERR_HAL     (-2)
```

**寄存器配置回读不一致，或命令超时（QUADSPI 没有在预期时间内回到非 BUSY）**

### `#define ARKRTOS_NOR_ERR_ID      (-3)`

```c
#define ARKRTOS_NOR_ERR_ID      (-3)
```

**读到的 JEDEC ID 不是 W25Q64（0xEF4017）：器件不在、或引脚对不上**

### `#define ARKRTOS_NOR_ERR_STATE   (-4)`

```c
#define ARKRTOS_NOR_ERR_STATE   (-4)
```

**还没成功 init 就想读**

### `#define ARKRTOS_NOR_JEDEC_W25Q64  (0x00EF4017u)`

```c
#define ARKRTOS_NOR_JEDEC_W25Q64  (0x00EF4017u)
```

**W25Q64 的 JEDEC ID（厂商 0xEF + 类型 0x40 + 容量 0x17 = 8 MiB）**

### `#define ARKRTOS_NOR_SIZE          (8u * 1024u * 1024u)`

```c
#define ARKRTOS_NOR_SIZE          (8u * 1024u * 1024u)
```

**W25Q64 容量（字节）**

### `int32 arkrtos_board_nor_init(void);`

```c
int32 arkrtos_board_nor_init(void);
```

**起来 QUADSPI 并读一次 JEDEC ID；已 init 过则直接返回上次结果**
**返回**：0 = 器件应答且 ID 正确；负值为 ARKRTOS_NOR_ERR_x
> 说明：这个函数会**打印**为什么失败（HAL 返回码、读到的 ID、CR/SR 的值），
因为"没起来"的所有原因在串口上必须能区分开。

### `int32 arkrtos_board_nor_id(uint32 *jedec);`

```c
int32 arkrtos_board_nor_id(uint32 *jedec);
```

**读 JEDEC ID（0x9F，1 线）**
- `jedec`：收 3 字节，按 (mfr<<16)|(type<<8)|cap 组装
**返回**：0 = 读到；负值为 ARKRTOS_NOR_ERR_x

### `int32 arkrtos_board_nor_status(uint8 *sr1);`

```c
int32 arkrtos_board_nor_status(uint8 *sr1);
```

**读状态寄存器 1（0x05）**

### `int32 arkrtos_board_nor_read(uint32 addr, uint8 *buf, uint32 len);`

```c
int32 arkrtos_board_nor_read(uint32 addr, uint8 *buf, uint32 len);
```

**间接读（0x03，1 线地址 1 线数据），不依赖内存映射窗口**
> 说明：bring-up 阶段先用最慢但最不挑配置的那条读命令：它的成败只说明
"引脚 + 片选 + 时钟通不通"，不掺 quad 模式/空周期配置的错误。

### `int32 arkrtos_board_nor_mm_read(uint32 addr, uint8 *buf, uint32 len);`

```c
int32 arkrtos_board_nor_mm_read(uint32 addr, uint8 *buf, uint32 len);
```

**内存映射读（进 MM 模式读一段再 abort），用于区分"芯片能应答"与**
"0x90000000 这个窗口能不能用"
> 说明：这是诊断入口：不管读通道当前选了哪条，它都能单独试一次内存映射。

### `int32 arkrtos_board_nor_read_mode(void);`

```c
int32 arkrtos_board_nor_read_mode(void);
```

**当前读通道：0 = 位敲，1 = 内存映射 1 线（0x03），2 = 内存映射 4 线（0xEB）**
> 说明：具体选到哪一档由启动时的自证结果决定（见 drvqspi.c 的
nor_select_read_channel）；运行中可以用 shell "nor mmode <0|1|2>" 改。

### `int32 arkrtos_board_nor_write(uint32 addr, const uint8 *buf, uint32 le`

```c
int32 arkrtos_board_nor_write(uint32 addr, const uint8 *buf, uint32 len);
```

**写（页编程 0x02）：自动按 256 字节页切分，调用者负责目标已擦**
**返回**：0 = 成功；负值为 ARKRTOS_NOR_ERR_x
> 说明：契约与 arkrtos_blk 一致：只能往已擦成 0xFF 的字节写 1→0，
不擦就写是调用者的 bug，本层不会假装成功（写后由调用者读回比对）。

### `int32 arkrtos_board_nor_erase(uint32 addr, uint32 len);`

```c
int32 arkrtos_board_nor_erase(uint32 addr, uint32 len);
```

**擦（扇区擦除 0x20，4 KiB）：addr 与 len 必须 4 KiB 对齐**

### `int32 arkrtos_board_nor_roundtrip(void);`

```c
int32 arkrtos_board_nor_roundtrip(void);
```

**写擦往返自检：用最后一个 4 KiB 扇区做擦→空→写→比对→再擦**
**返回**：0 = 四步全过
> 说明：**破坏性**：会擦掉 0x7FF000 起的 4 KiB。它不在文件系统卷（0..4 MiB）
之内，所以正常装配下不会碰到数据。

### `int32 arkrtos_board_nor_last_error(void);`

```c
int32 arkrtos_board_nor_last_error(void);
```

**上一次失败的码（0 = 无）；给 shell 与日志用**

### `uint32 arkrtos_board_nor_last_id(void);`

```c
uint32 arkrtos_board_nor_last_id(void);
```

**最近一次读到的 JEDEC ID（未读过为 0）**

### `int arkrtos_board_nor_shell_cmd(int argc, char *argv[]);`

```c
int arkrtos_board_nor_shell_cmd(int argc, char *argv[]);
```

**Shell 命令 "nor"**
nor [info | init | id | sr | sr2 | mmode [0|1|2] | speed [KiB] |
read <hexaddr> [len] | mm <hexaddr> [len] | regs | pins | abort |
verify | er <addr> | wr <addr> [len]]

## board/stm32h743/drvwdg.c

### `#include "stm32h7xx.h" #include "stm32h7xx_hal.h"   /* __HAL_DBGMCU_FR`

```c
#include "stm32h7xx.h" #include "stm32h7xx_hal.h"   /* __HAL_DBGMCU_FREEZE_IWDG1() */
```

**STM32H743 independent watchdog (IWDG1) - see arkrtos_hal.h for the contract**
Register access only; four registers, no HAL module beyond two
macros. The IWDG is clocked from the LSI, which this file turns on
itself, so nothing here depends on the PLL settings or on the
system clock being correct.
Board differences from the F427 port, and nothing else changed:
- the block moved: IWDG1 sits at 0x58004800 (D3/APB1) on H7,
not at the F4 address 0x40003000;
- RCC->CSR is used instead of a hard-coded F4 RCC address
(0x40023874), so the LSION/LSIRDY bits come from the CMSIS
header of the part actually built;
- the debug-freeze bit is H7-specific: DBGMCU->APB4FZ1
DBG_IWDG1, reached through __HAL_DBGMCU_FREEZE_IWDG1()
rather than a hand-written F4 bit position.
Two properties shape the code:
- the counter cannot be stopped once started (short of an option
byte change), so the decision to start it belongs to the caller
(ARKRTOS_WDG_ENABLE) and this file never starts it on its own;
- the LSI is only accurate to about +/- 50%, so the timeout is
nominal. The kernel guard treats it as "roughly this long", not
as a deadline it can reason about to the millisecond.
`@author xw`
`@date 2026.11.04`

## kernelsrc/include/arkrtos.h

**Ark RTOS 应用 API 头文件（用户态唯一需要包含的头文件）**
应用程序（用户态）包含本文件即可使用全部操作系统接口。
所有调用最终通过 SVC 指令陷入内核态执行，对用户透明，
用法与普通函数一致。

### `#ifndef ARKRTOS_SYNC_OK #define ARKRTOS_SYNC_OK             (0) #endif`

```c
#ifndef ARKRTOS_SYNC_OK #define ARKRTOS_SYNC_OK             (0) #endif #ifndef ARKRTOS_SYNC_ERR_PARAM #define ARKRTOS_SYNC_ERR_PARAM      (-1) #endif
```

与内核 arkrtos_def.h 保持同一组数值。内核头文件对应用不可见，
而这些数值是接口契约的一部分（调用方要据此判断“本次没拿到资源”），
所以在这里再给一份，避免文档里提到的名字在应用侧拿不到。
内核编译单元会同时包含两个头文件，#ifndef 保证不会重定义。

### `void   arkrtos_task_wait(uint32 ms);`

```c
void   arkrtos_task_wait(uint32 ms);
```

**当前任务睡眠指定毫秒（阻塞调度）**
- `ms`：睡眠时间，单位毫秒
> 说明：睡眠期间任务状态为等待，CPU 交给其他就绪任务。

### `void   arkrtos_task_wait_period(void);`

```c
void   arkrtos_task_wait_period(void);
```

**等待当前任务的周期结束（周期任务同步用）**
> 说明：任务须在配置表中设置了周期；未到期即阻塞，到期自动唤醒。

### `void   arkrtos_task_delay(uint32 us);`

```c
void   arkrtos_task_delay(uint32 us);
```

**微秒级忙等延时（不引起任务切换）**
- `us`：延时时间，单位微秒
> 说明：占用 CPU，只适合极短延时（如外设时序），长延时应使用 arkrtos_task_wait。

### `void   arkrtos_task_kill(void);`

```c
void   arkrtos_task_kill(void);
```

**终止当前任务**
> 说明：仅能终止自身；任务槽位转为 INVALID，可经 arkrtos_task_recover_req 恢复。

### `uint32 arkrtos_get_time_ms(void);`

```c
uint32 arkrtos_get_time_ms(void);
```

**获取系统运行时间**
**返回**：自内核启动以来的毫秒数

### `uint32 arkrtos_get_cpu_usage(void);`

```c
uint32 arkrtos_get_cpu_usage(void);
```

**获取 CPU 空闲率**
**返回**：空闲率（百分比 0~100）
> 说明：需开启 ARKRTOS_USE_CPU_LOAD 配置。

### `int32  arkrtos_event_create(const char *name);`

```c
int32  arkrtos_event_create(const char *name);
```

**创建命名事件**
- `name`：事件名（字符串）
**返回**：事件句柄，失败返回负值

### `int32  arkrtos_event_wait(int32 handle, int32 timeout);`

```c
int32  arkrtos_event_wait(int32 handle, int32 timeout);
```

**等待事件触发**
- `handle`：事件句柄
- `timeout`：超时时间（ms），0 表示不等待，负值表示永久等待

### `void   arkrtos_event_set(int32 handle);`

```c
void   arkrtos_event_set(int32 handle);
```

**触发事件，唤醒所有等待该事件的任务**
- `handle`：事件句柄

### `int32  arkrtos_eset_create(const char *name);`

```c
int32  arkrtos_eset_create(const char *name);
```

**创建命名事件集（32 位）**
- `name`：事件集名（字符串）
**返回**：事件集句柄，失败返回负值

### `int32  arkrtos_eset_wait(int32 handle, uint32 mask, uint32 opt, uint32`

```c
int32  arkrtos_eset_wait(int32 handle, uint32 mask, uint32 opt, uint32 *p_got, int32 timeout);
```

**等待事件集里的一组位**
- `handle`：事件集句柄
- `mask`：要等的位（非 0）
- `opt`：ARKRTOS_ESET_OPT_OR / _AND 二选一，可 | ARKRTOS_ESET_OPT_CLEAR
- `p_got`：成功时写入本次拿到的位（调用方缓冲）
- `timeout`：超时（ms）：0 = 只试一次，负值 = 永久等待
**返回**：0 = 拿到位（见 *p_got）；ARKRTOS_SYNC_ERR_TIMEOUT = 超时；
ARKRTOS_SYNC_ERR_DELETED = 等待期间对象被删除；负值 = 参数/句柄错误
> 说明：AND 命中时 *p_got 等于 mask；OR 命中时只含当时成立的那些位。
带 CLEAR 时，交给调用方的位同时从对象里清掉，且只交给一个等待者。

### `int32  arkrtos_eset_set(int32 handle, uint32 mask);`

```c
int32  arkrtos_eset_set(int32 handle, uint32 mask);
```

**置位（可累加）：flags |= mask**
- `handle`：事件集句柄
- `mask`：要置的位（非 0）
**返回**：0 成功，负值失败
> 说明：没有等待者时位留在对象里，下一次 wait 直接命中，不会丢事件。

### `int32  arkrtos_eset_set_from_isr(int32 handle, uint32 mask);`

```c
int32  arkrtos_eset_set_from_isr(int32 handle, uint32 mask);
```

**中断中置位（语义与 arkrtos_eset_set 相同）**
- `handle`：事件集句柄
- `mask`：要置的位（非 0）
**返回**：0 成功，负值失败

### `int32  arkrtos_eset_clear(int32 handle, uint32 mask);`

```c
int32  arkrtos_eset_clear(int32 handle, uint32 mask);
```

**清除若干位：flags &= ~mask**
- `handle`：事件集句柄
- `mask`：要清的位
**返回**：0 成功，负值失败

### `int32  arkrtos_eset_get(int32 handle, uint32 *p_flags);`

```c
int32  arkrtos_eset_get(int32 handle, uint32 *p_flags);
```

**查询当前置位情况**
- `handle`：事件集句柄
- `p_flags`：输出：当前 32 位掩码
**返回**：0 成功，负值失败

### `int32  arkrtos_eset_delete(int32 handle);`

```c
int32  arkrtos_eset_delete(int32 handle);
```

**删除事件集（等待者以 ARKRTOS_SYNC_ERR_DELETED 放走）**
- `handle`：事件集句柄
**返回**：0 成功，负值失败

### `int32  arkrtos_sem_create(const char *name, int32 init_count);`

```c
int32  arkrtos_sem_create(const char *name, int32 init_count);
```

**创建计数信号量**
- `name`：信号量名
- `init_count`：初始计数值
**返回**：信号量句柄，失败返回负值

### `int32  arkrtos_sem_wait(int32 handle, int32 timeout);`

```c
int32  arkrtos_sem_wait(int32 handle, int32 timeout);
```

**等待信号量（计数减一，计数为 0 时阻塞）**
- `handle`：信号量句柄
- `timeout`：超时时间（ms），0 表示不等待，负值表示永久等待
**返回**：0=成功；ARKRTOS_SYNC_ERR_TIMEOUT(-2)=等待超时（未获得资源）；其它负值=参数错误

### `int32  arkrtos_sem_post(int32 handle);`

```c
int32  arkrtos_sem_post(int32 handle);
```

**释放信号量（唤醒等待者或计数加一）**
- `handle`：信号量句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_sem_delete(int32 handle);`

```c
int32  arkrtos_sem_delete(int32 handle);
```

**删除信号量**
- `handle`：信号量句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_mutex_create(const char *name);`

```c
int32  arkrtos_mutex_create(const char *name);
```

**创建互斥锁（带优先级继承，防止优先级反转）**
- `name`：互斥锁名
**返回**：互斥锁句柄，失败返回负值

### `int32  arkrtos_mutex_create_recursive(const char *name);`

```c
int32  arkrtos_mutex_create_recursive(const char *name);
```

**创建递归互斥锁（同一任务可重复加锁，解锁需与加锁次数配平）**
- `name`：互斥锁名
**返回**：互斥锁句柄，失败返回负值
> 说明：普通 arkrtos_mutex_create 创建的锁仍不可递归，重复加锁返回 -1。

### `int32  arkrtos_wait_multi(const uint32 *handles, uint32 n, uint32 opt,`

```c
int32  arkrtos_wait_multi(const uint32 *handles, uint32 n, uint32 opt, int32 timeout_ms, uint32 *ready_mask);
```

**探测一组句柄里哪些已就绪（不消费令牌）**
- `handles`：句柄数组（信号量 / 互斥锁 / 消息队列 / 事件混用均可）
- `n`：句柄个数，1..ARKRTOS_WAITMULTI_MAX_OBJS
- `opt`：ARKRTOS_WM_OPT_ANY（任意一个就绪）或 ARKRTOS_WM_OPT_ALL
- `timeout_ms`：超时：0=只探一次；>0=最多等这么多毫秒；<0=一直等
- `ready_mask`：输出：bit i 对应 handles[i]，1=就绪（暂不满足时也可读）
**返回**：0=满足条件；-1=参数/句柄非法；-2=超时仍未满足
> 说明：非破坏性：就绪的对象不会被取走，调用方随后要用各自的 timeout=0
接口去取。带超时的等待是轮询实现，唤醒延迟上限是一个轮询周期；
32 位事件集需要每条目带掩码，本接口不支持。

### `int32  arkrtos_mutex_lock(int32 handle, int32 timeout);`

```c
int32  arkrtos_mutex_lock(int32 handle, int32 timeout);
```

**加锁**
- `handle`：互斥锁句柄
- `timeout`：超时时间（ms），0 表示不等待，负值表示永久等待
**返回**：0=成功；ARKRTOS_SYNC_ERR_TIMEOUT(-2)=等待超时（未获得资源）；其它负值=参数错误

### `int32  arkrtos_mutex_unlock(int32 handle);`

```c
int32  arkrtos_mutex_unlock(int32 handle);
```

**解锁（仅持有者可解锁）**
- `handle`：互斥锁句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_mutex_delete(int32 handle);`

```c
int32  arkrtos_mutex_delete(int32 handle);
```

**删除互斥锁**
- `handle`：互斥锁句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_cond_create(const char *name);`

```c
int32  arkrtos_cond_create(const char *name);
```

**创建条件变量**
- `name`：条件变量名（最长 7 个字符）
**返回**：条件变量句柄，失败返回负值

### `int32  arkrtos_cond_wait(int32 cond_handle, int32 mutex_handle, int32 `

```c
int32  arkrtos_cond_wait(int32 cond_handle, int32 mutex_handle, int32 timeout);
```

**等待条件（原子地释放互斥锁并挂起，醒来后重新持有互斥锁）**
- `cond_handle`：条件变量句柄
- `mutex_handle`：当前任务已持有的互斥锁句柄
- `timeout`：超时时间（ms），负值表示永久等待；0 不支持
（条件变量必须“释放互斥量后等待”，给 0 只会得到一个参数错误）
**返回**：0=被 signal/broadcast 唤醒；ARKRTOS_SYNC_ERR_TIMEOUT(-2)=超时；
ARKRTOS_SYNC_ERR_DELETED(-3)=等待期间对象被删除；其它负值=参数错误
> 说明：无论返回什么，返回时都已重新持有 mutex_handle（POSIX 契约）。
> 说明：调用前必须先持有 mutex_handle，否则返回参数错误；
释放锁与入等待队列在内核内部一次做完，不会丢失 signal。

### `int32  arkrtos_cond_signal(int32 handle);`

```c
int32  arkrtos_cond_signal(int32 handle);
```

**唤醒一个等待者（没有等待者时不算错误）**
- `handle`：条件变量句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_cond_broadcast(int32 handle);`

```c
int32  arkrtos_cond_broadcast(int32 handle);
```

**唤醒全部等待者**
- `handle`：条件变量句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_cond_delete(int32 handle);`

```c
int32  arkrtos_cond_delete(int32 handle);
```

**删除条件变量（唤醒全部等待者并告知对象已删除）**
- `handle`：条件变量句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_dev_open(const char *name, uint32 param);`

```c
int32  arkrtos_dev_open(const char *name, uint32 param);
```

**打开设备**
- `name`：设备名（内置驱动或独立驱动注册的名字）
- `param`：设备相关参数（由驱动解释，无参数填 0）
**返回**：设备句柄，失败返回负值

### `int32  arkrtos_dev_close(int32 handle);`

```c
int32  arkrtos_dev_close(int32 handle);
```

**关闭设备**
- `handle`：设备句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_dev_read(int32 handle, void *pdata, int32 len);`

```c
int32  arkrtos_dev_read(int32 handle, void *pdata, int32 len);
```

**从设备读取数据**
- `handle`：设备句柄
- `pdata`：接收缓冲区
- `len`：期望读取长度（字节）
**返回**：实际读取长度，负值表示错误

### `int32  arkrtos_dev_write(int32 handle, void *pdata, int32 len);`

```c
int32  arkrtos_dev_write(int32 handle, void *pdata, int32 len);
```

**向设备写入数据**
- `handle`：设备句柄
- `pdata`：发送缓冲区
- `len`：写入长度（字节）
**返回**：实际写入长度，负值表示错误

### `int32  arkrtos_dev_ctrl(int32 handle, uint32 code, uint32 value);`

```c
int32  arkrtos_dev_ctrl(int32 handle, uint32 code, uint32 value);
```

**设备控制命令**
- `handle`：设备句柄
- `code`：控制命令码（由驱动定义）
- `value`：命令参数
**返回**：0 或正值=成功，负值=失败

### `int32  arkrtos_dev_set_will(const char *dev_name, int32 cmd, int32 val`

```c
int32  arkrtos_dev_set_will(const char *dev_name, int32 cmd, int32 val);
```

**声明本任务对某设备的崩溃"遗言"（硬件安全态）**
- `dev_name`：设备名（本任务必须先 open 过它，否则内核拒绝）
- `cmd`：传给设备驱动的控制命令码
- `val`：命令参数
**返回**：0=成功；-1=本任务并未持有该设备；-2=参数非法
> 说明：本任务死亡（自退/被杀/故障恢复）时，由内核（不是本 App）对该设备执行
drv_ctrl(cmd,val)，防止 App 崩溃后电机/机床/机械臂等硬件失控。
需内核 ARKRTOS_HW_SAFE=1，否则返回 -1。

### `int32  arkrtos_mq_create(const char *name);`

```c
int32  arkrtos_mq_create(const char *name);
```

**创建消息队列**
- `name`：队列名
**返回**：消息队列句柄，失败返回负值
> 说明：队列深度与单条消息长度由 ARKRTOS_MQ_DEPTH / ARKRTOS_MQ_MSG_WORDS 配置。

### `int32  arkrtos_mq_send(int32 handle, void *buf, int32 len_words, int32`

```c
int32  arkrtos_mq_send(int32 handle, void *buf, int32 len_words, int32 timeout);
```

**发送消息（消息按字拷贝入队）**
- `handle`：消息队列句柄
- `buf`：消息缓冲区
- `len_words`：消息长度（以 32 位字为单位）
- `timeout`：队列满时的等待时间（ms），0 表示不等待，负值表示永久等待
**返回**：0=成功，负值=失败

### `int32  arkrtos_mq_recv(int32 handle, void *buf, int32 len_words, int32`

```c
int32  arkrtos_mq_recv(int32 handle, void *buf, int32 len_words, int32 timeout);
```

**接收消息（阻塞式）**
- `handle`：消息队列句柄
- `buf`：接收缓冲区
- `len_words`：缓冲区可容纳的字数
- `timeout`：超时时间（ms），0 表示不等待，负值表示永久等待
**返回**：实际收到的字数，负值=超时或错误

### `int32  arkrtos_mq_delete(int32 handle);`

```c
int32  arkrtos_mq_delete(int32 handle);
```

**删除消息队列**
- `handle`：消息队列句柄
**返回**：0=成功，负值=失败

### `#if (ARKRTOS_USE_SBUF == 1)`

```c
#if (ARKRTOS_USE_SBUF == 1)
```

### `int32  arkrtos_sbuf_create(const char *name);`

```c
int32  arkrtos_sbuf_create(const char *name);
```

**创建流缓冲**
- `name`：缓冲名（最长 7 字节）
**返回**：句柄，失败返回负值
> 说明：每个对象固定占用 ARKRTOS_SBUF_BUF_SIZE 字节静态缓冲，没有动态内存。
同一块缓冲既可以按字节流（arkrtos_sbuf_*）用，也可以按消息
（arkrtos_mbuf_*）用，但两者不要混用：消息靠长度头定界，
掺进裸字节流后长度头就错位了。

### `int32  arkrtos_sbuf_send(int32 handle, const void *buf, int32 len, int`

```c
int32  arkrtos_sbuf_send(int32 handle, const void *buf, int32 len, int32 timeout_ms);
```

**写入字节流**
- `handle`：流缓冲句柄
- `buf`：数据
- `len`：字节数（不得超过 ARKRTOS_SBUF_BUF_SIZE）
- `timeout_ms`：0=不等待，负值=永久等待
**返回**：实际写入的字节数（>0，可能小于 len）；负值为错误码
> 说明：与其他 RTOS 的流缓冲一致：空间不够时能写多少写多少，
返回实际量，调用方据此推进偏移后再写剩下的部分。

### `int32  arkrtos_sbuf_recv(int32 handle, void *buf, int32 len, int32 tim`

```c
int32  arkrtos_sbuf_recv(int32 handle, void *buf, int32 len, int32 timeout_ms);
```

**读取字节流**
**返回**：实际读出的字节数（>0）；负值为超时/参数错误

### `int32  arkrtos_sbuf_send_from_isr(int32 handle, const void *buf, int32`

```c
int32  arkrtos_sbuf_send_from_isr(int32 handle, const void *buf, int32 len);
```

**中断上下文写入（不阻塞：满了返回负值）**
**返回**：实际写入的字节数

### `int32  arkrtos_sbuf_used(int32 handle);`

```c
int32  arkrtos_sbuf_used(int32 handle);
```

**当前已存字节数，负值=句柄非法**

### `int32  arkrtos_sbuf_free(int32 handle);`

```c
int32  arkrtos_sbuf_free(int32 handle);
```

**当前剩余空间字节数，负值=句柄非法**

### `int32  arkrtos_sbuf_reset(int32 handle);`

```c
int32  arkrtos_sbuf_reset(int32 handle);
```

**清空缓冲（唤醒等待空间的写者）**

### `int32  arkrtos_sbuf_delete(int32 handle);`

```c
int32  arkrtos_sbuf_delete(int32 handle);
```

**删除缓冲（等待者收到"对象已删除"，不会睡到超时）**

### `int32  arkrtos_mbuf_send(int32 handle, const void *buf, int32 len, int`

```c
int32  arkrtos_mbuf_send(int32 handle, const void *buf, int32 len, int32 timeout_ms);
```

**发送一条带长度头的消息（整条原子）**
**返回**：0=整条写入；负值=超时/NOSPC(比整块缓冲还大)/参数错误

### `int32  arkrtos_mbuf_recv(int32 handle, void *buf, int32 len, int32 tim`

```c
int32  arkrtos_mbuf_recv(int32 handle, void *buf, int32 len, int32 timeout_ms);
```

**接收一条消息**
- `buf`：接收缓冲；比消息小时整条丢弃并返回 ARKRTOS_SBUF_ERR_TOO_SMALL
**返回**：消息长度（>0）；负值为错误码

### `int32  arkrtos_mbuf_send_from_isr(int32 handle, const void *buf, int32`

```c
int32  arkrtos_mbuf_send_from_isr(int32 handle, const void *buf, int32 len);
```

**中断上下文发送消息（整条写入，放不下返回负值）**

### `int32  arkrtos_mbuf_peek_len(int32 handle);`

```c
int32  arkrtos_mbuf_peek_len(int32 handle);
```

**下一条完整消息的长度；没有完整消息返回负值（可先问长度再准备缓冲）**

### `typedef struct {`

```c
typedef struct {
```

**池的只读快照**

### `int32  arkrtos_mpool_create(const char *name, void *pool, uint32 block`

```c
int32  arkrtos_mpool_create(const char *name, void *pool, uint32 block_size, uint32 block_count);
```

**在调用者提供的内存区上创建固定块池**
- `name`：池名（非空，长度 < ARKRTOS_MPOOL_NAME_MAX）
- `pool`：内存区首地址，必须整段落在本任务的可见 RAM 内
- `block_size`：每块字节数，必须 >= 指针宽度且按指针宽度对齐
- `block_count`：块数，必须 > 0
**返回**：>=0 句柄；负值=参数非法/名字重复/对象表已满/内存区不在可见 RAM
> 说明：池不加锁也不阻塞：分配与释放都在极短临界区内完成，可以被中断调用
的前提是同一池不在中断里与任务里同时释放同一个块（那本来就是错用）。
任务下线时，该任务创建的池会被内核自动回收（内存区归调用者，不会释放）。

### `void  *arkrtos_mpool_alloc(int32 handle);`

```c
void  *arkrtos_mpool_alloc(int32 handle);
```

**取一块（不阻塞）**
**返回**：块地址；0 表示当前没有空闲块或句柄非法

### `int32  arkrtos_mpool_free(int32 handle, void *p);`

```c
int32  arkrtos_mpool_free(int32 handle, void *p);
```

**归还一块**
**返回**：0=成功；负值=句柄非法或指针不属于本池（池状态保持不变）

### `int32  arkrtos_mpool_query(int32 handle, arkrtos_mpool_stat_t *out);`

```c
int32  arkrtos_mpool_query(int32 handle, arkrtos_mpool_stat_t *out);
```

**取池快照 @return 0=成功；负值=句柄非法或输出区不在可见 RAM**

### `int32  arkrtos_mpool_delete(int32 handle);`

```c
int32  arkrtos_mpool_delete(int32 handle);
```

**销毁池（只释放对象表项，调用者提供的内存区不受影响）**

### `int32  arkrtos_timer_create(const char *name);`

```c
int32  arkrtos_timer_create(const char *name);
```

**创建软定时器**
- `name`：定时器名
**返回**：定时器句柄，失败返回负值

### `int32  arkrtos_timer_start(int32 handle, uint32 period_ms, uint32 mode`

```c
int32  arkrtos_timer_start(int32 handle, uint32 period_ms, uint32 mode, void (*cb)(void *), void *arg);
```

**启动定时器**
- `handle`：定时器句柄
- `period_ms`：定时周期（ms）
- `mode`：0=单次触发，1=周期触发（ARKRTOS_TIMER_MODE_x）
- `cb`：到期回调函数
- `arg`：回调参数
**返回**：0=成功，负值=失败
> 说明：回调在专用定时器任务上下文中执行，不在中断内运行，
因此回调中可以安全调用其它系统调用。

### `int32  arkrtos_timer_stop(int32 handle);`

```c
int32  arkrtos_timer_stop(int32 handle);
```

**停止定时器**
- `handle`：定时器句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_timer_delete(int32 handle);`

```c
int32  arkrtos_timer_delete(int32 handle);
```

**删除定时器**
- `handle`：定时器句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_task_status_get(int32 task_id);`

```c
int32  arkrtos_task_status_get(int32 task_id);
```

**查询任务状态**
- `task_id`：任务号（从 1 开始）
**返回**：任务状态枚举值（arkrtos_task_status_t），-1 表示任务号非法

### `int32  arkrtos_task_recover_req(int32 task_id);`

```c
int32  arkrtos_task_recover_req(int32 task_id);
```

**请求恢复（重启）指定任务**
- `task_id`：任务号（从 1 开始）
**返回**：0=成功，-1=参数非法
> 说明：重建任务栈帧并重新调度，用于任务级故障恢复。

### `int32  arkrtos_fault_record_count(void);`

```c
int32  arkrtos_fault_record_count(void);
```

**获取故障记录条数**
**返回**：当前环形缓冲区中已记录的故障条数

### `int32  arkrtos_fault_record_read(int32 index, uint32 *out3);`

```c
int32  arkrtos_fault_record_read(int32 index, uint32 *out3);
```

**读取一条故障记录**
- `index`：记录序号（从 0 开始）
- `out3`：用户缓冲区（3 个字）：[0]=故障类型，[1]=任务号，[2]=发生时刻 tick
**返回**：0=成功，负值=失败

### `int32  arkrtos_sem_post_from_isr(int32 handle);`

```c
int32  arkrtos_sem_post_from_isr(int32 handle);
```

**中断中释放信号量（不阻塞、不引起切换）**
- `handle`：信号量句柄
**返回**：0=成功，负值=失败
> 说明：该接口直接在内核态执行，不经 SVC，只允许中断服务程序调用。

### `int32  arkrtos_event_set_from_isr(int32 handle);`

```c
int32  arkrtos_event_set_from_isr(int32 handle);
```

**中断中触发事件**
- `handle`：事件句柄
**返回**：0=成功，负值=失败

### `int32  arkrtos_mq_send_from_isr(int32 handle, void *buf, int32 len_wor`

```c
int32  arkrtos_mq_send_from_isr(int32 handle, void *buf, int32 len_words);
```

**中断中发送消息**
- `handle`：消息队列句柄
- `buf`：消息缓冲区
- `len_words`：消息长度（字）
**返回**：0=成功，负值=失败

### `int32  arkrtos_mq_recv_from_isr(int32 handle, void *buf, int32 len_wor`

```c
int32  arkrtos_mq_recv_from_isr(int32 handle, void *buf, int32 len_words);
```

**中断中直接从消息队列取一条消息**
- `handle`：消息队列句柄
- `buf`：接收缓冲区
- `len_words`：缓冲区容量（字）
**返回**：>0=实际取到的字数；负值=队列空/参数错（空队列不登记、不等待）
> 说明：与 send 版对称：唤醒的发送者只置 READY，切换交给下一次调度。
有了它，ISR 不必再「置标志 -> 唤醒线程 -> 线程 recv」多绕一跳。

### `int32  arkrtos_app_irq_register(uint32 irq, int (*handler)(int irq, vo`

```c
int32  arkrtos_app_irq_register(uint32 irq, int (*handler)(int irq, void *arg), void *arg);
```

**为当前 App 注册一条中断线**
- `irq`：线号（0 .. arkrtos_irq_max()-1）
- `handler`：App 侧处理器 `int (*)(int irq, void *arg)`，VA 必须落在调用者
自己的代码窗口内
- `arg`：传给处理器的参数（设备上下文 VA，落在 App 窗口内）
**返回**：ARKRTOS_APP_IRQ_OK 或负错误码（见上）
> 说明：只有 PLV3 调用者能注册。同一空间只有一条 upcall 在跑：处理器正在跑时
又来中断会被合并（只置 pending、计入 coalesced），不排队、不并发；处理器
不得依赖 TLS、不得长时间阻塞（占用的是 App 的 upcall 线程）。

### `int32  arkrtos_app_irq_unregister(uint32 irq);`

```c
int32  arkrtos_app_irq_unregister(uint32 irq);
```

**注销当前 App 注册的一条中断线**
- `irq`：线号
**返回**：ARKRTOS_APP_IRQ_OK 或负错误码
> 说明：只允许注册它的那个空间调用；进程退出时由内核自动摘线。

### `void   arkrtos_sched_lock(void);`

```c
void   arkrtos_sched_lock(void);
```

**进入临界区（禁止任务切换，不关闭中断）**
相当于 RT-Thread 的 rt_enter_critical，支持嵌套调用。
适用于保护较长的共享数据访问，开销小于关中断。
> 说明：临界区内禁止调用阻塞接口（如 wait/sem_wait），
否则阻塞请求会被忽略并记录一条 ARKRTOS_FAULT_SCHEDLOCK 故障记录。

### `void   arkrtos_sched_unlock(void);`

```c
void   arkrtos_sched_unlock(void);
```

**退出临界区**
> 说明：须与 arkrtos_sched_lock 成对调用；计数归零时恢复任务切换。

### `int32  arkrtos_sched_lock_count(void);`

```c
int32  arkrtos_sched_lock_count(void);
```

**查询调度器锁嵌套层数**
**返回**：当前嵌套层数（0 表示未处于临界区）

### `int32  arkrtos_task_stack_info(int32 task_id, uint32 *out3);`

```c
int32  arkrtos_task_stack_info(int32 task_id, uint32 *out3);
```

**查询任务栈使用峰值**
- `task_id`：任务号（从 1 开始）
- `out3`：用户缓冲区（3 个字）：
[0]=栈总字节数，[1]=峰值已用字节数，[2]=剩余字节数
**返回**：0=成功，-1=参数非法
采用两种手段并取较大值：栈填充图案扫描 + 上下文切换最低栈指针记录。
建议按峰值用量保留 30% 以上余量再减小任务栈配置。
> 说明：需开启 ARKRTOS_USE_STACK_USAGE 配置。

### `int32  arkrtos_app_load(int32 dev, uint32 image_len);`

```c
int32  arkrtos_app_load(int32 dev, uint32 image_len);
```

**从设备加载 App 镜像到空闲槽位**
- `dev`：已打开的设备句柄（数据从镜像头开始）
- `image_len`：期望镜像总长（含头），传 0 表示由镜像头决定
**返回**：成功返回槽位号(>=0)，失败返回负错误码（见 arkrtos_loader.h）
> 说明：镜像会先擦后写并做 CRC 回读校验。

### `int32  arkrtos_app_start(uint32 slot);`

```c
int32  arkrtos_app_start(uint32 slot);
```

**启动槽位中的 App**
- `slot`：槽位号
**返回**：成功返回任务号(>0)，失败返回负错误码

### `int32  arkrtos_app_stop(uint32 slot);`

```c
int32  arkrtos_app_stop(uint32 slot);
```

**停止槽位中的 App（镜像保留在 Flash）**
- `slot`：槽位号
**返回**：0=成功，负值为错误码

### `uint32 arkrtos_app_status(uint32 slot);`

```c
uint32 arkrtos_app_status(uint32 slot);
```

**查询槽位状态**
- `slot`：槽位号
**返回**：0=空（EMPTY）,1=已加载（LOADED）,2=运行中（RUNNING）；
槽位非法返回 0xffffffff

### `int32  arkrtos_driver_load(int32 dev, uint32 image_len);`

```c
int32  arkrtos_driver_load(int32 dev, uint32 image_len);
```

**从设备安装驱动镜像到驱动区**
- `dev`：已打开的设备句柄（数据从镜像头开始）
- `image_len`：期望镜像总长（含头），传 0 表示由镜像头决定
**返回**：成功返回驱动槽位号（>=0），负值为错误码（见 arkrtos_loader.h）
> 说明：镜像头的 type 必须为驱动（ARKRTOS_APP_TYPE_DRIVER）；
镜像头的 load_addr 必须等于某个驱动槽位基址，写入前只擦除该槽区间。

### `int32  arkrtos_thread_create(void (*entry)(void), void *stack, uint32 `

```c
int32  arkrtos_thread_create(void (*entry)(void), void *stack, uint32 stack_size, uint32 priority, uint32 period_ms);
```

**在当前 App/驱动的 RAM 里创建一个线程**
- `entry`：线程入口，必须位于调用者自己的固件窗口内
- `stack`：栈底地址，整段栈必须位于调用者自己的 RAM 窗口内
- `stack_size`：栈字节数（最小 128）
- `priority`：内核优先级（1~254，数值越小越高；255 是调度器哨兵，会被拒绝）
- `period_ms`：0 = 事件驱动（默认）；非 0 = 周期任务
**返回**：任务号（>0），失败返回负值
> 说明：内核只接受"调用者自己的"入口与栈：不能借别人的 RAM 建栈，
也不能把入口指到内核或别的 App 里去。

### `int32  arkrtos_thread_self(void);`

```c
int32  arkrtos_thread_self(void);
```

**取当前线程的内核任务号**
**返回**：任务号（>0）；在内核自带任务上返回 0

### `void   arkrtos_thread_exit(void);`

```c
void   arkrtos_thread_exit(void);
```

**结束当前线程，不再返回**

### `void   arkrtos_thread_exit_code(int32 code);`

```c
void   arkrtos_thread_exit_code(int32 code);
```

**带退出码结束当前线程（U-8），不再返回**
- `code`：退出码；shell 的 exec 会把它打出来（exit code N）
> 说明：只有走这条路径才有可读的退出码；arkrtos_thread_exit() 不写码，
接收方据此区分「结束了」与「以 0 结束」

### `int32  arkrtos_file_write(const char *path, const void *data, uint32 l`

```c
int32  arkrtos_file_write(const char *path, const void *data, uint32 len);
```

**Write a whole file (create or truncate).**
- `path`：absolute path inside the mounted volume, e.g. "/cfg/a.txt"
- `data`：bytes to write (may be NULL when len is 0)
- `len`：byte count, 0 creates an empty file
**返回**：0 on success, negative error code on failure

### `int32  arkrtos_file_read(const char *path, void *buf, uint32 max);`

```c
int32  arkrtos_file_read(const char *path, void *buf, uint32 max);
```

**Read a whole file into a buffer of the caller's own RAM.**
- `path`：absolute path inside the mounted volume
- `buf`：destination buffer
- `max`：capacity of that buffer in bytes
**返回**：bytes read (>= 0), or a negative error code

### `int32  arkrtos_file_remove(const char *path);`

```c
int32  arkrtos_file_remove(const char *path);
```

**Remove a file.**
**返回**：0 on success, negative error code on failure

### `int32  arkrtos_file_stat(const char *path, uint32 *size, uint32 *is_di`

```c
int32  arkrtos_file_stat(const char *path, uint32 *size, uint32 *is_dir);
```

**Size and type of one entry.**
- `path`：absolute path
- `size`：receives the size in bytes (may be NULL)
- `is_dir`：receives 1 for a directory, 0 for a file (may be NULL)
**返回**：0 on success, negative error code on failure

### `int32  arkrtos_heartbeat(uint32 period_ms);`

```c
int32  arkrtos_heartbeat(uint32 period_ms);
```

**Report in, and optionally declare how often this image will do so.**
- `period_ms`：0 = withdraw the contract; otherwise the longest gap the
image promises to keep, in milliseconds. Must be >= 100 ms: a shorter
promise cannot be checked by sampling, and the kernel refuses it
rather than watch the image against numbers it cannot verify.
**返回**：0 accepted, -1 refused (bad period, or no slot to attribute it to).
> 说明：The kernel checks the window only while this task is runnable; a task
blocked in a kernel wait is exempt. A periodic task that never calls
this is reported by `guard` as "no contract" - not as healthy.

### `int32  arkrtos_file_mount(void);`

```c
int32  arkrtos_file_mount(void);
```

**Mount the default volume (the same call as `fs mount`).**
**返回**：0 on success, negative error code on failure
> 说明：A mount does not survive a reset, so an App that needs the
volume asks for it instead of assuming it is still there.

### `int32  arkrtos_file_unmount(void);`

```c
int32  arkrtos_file_unmount(void);
```

**Release the mounted volume.**
**返回**：0 on success, negative error code on failure

### `int32  arkrtos_file_read_at(const char *path, void *buf, uint32 len, u`

```c
int32  arkrtos_file_read_at(const char *path, void *buf, uint32 len, uint32 off);
```

**Read len bytes starting at off, past EOF just stops short.**
- `path`：absolute path inside the mounted volume
- `buf`：destination buffer
- `len`：bytes wanted
- `off`：byte offset to start from
**返回**：bytes read (>= 0), or a negative error code
> 说明：Same units as arkrtos_file_read(): the count comes back in the
return value, so a short read is visible without an extra out
parameter an App could leave NULL.

### `int32  arkrtos_file_rename(const char *from, const char *to);`

```c
int32  arkrtos_file_rename(const char *from, const char *to);
```

**Rename or move one entry.**
**返回**：0 on success, negative error code on failure

### `int32  arkrtos_file_list_names(const char *dir, char *out, uint32 out_`

```c
int32  arkrtos_file_list_names(const char *dir, char *out, uint32 out_size, uint32 *count);
```

**List entry names of a directory into a caller buffer.**
- `dir`：absolute path, "/" for the volume root
- `out`：destination buffer
- `out_size`：capacity of that buffer in bytes
- `count`：receives how many names were stored (may be NULL)
**返回**：0 on success, negative error code on failure
> 说明：Names are stored back to back, each NUL terminated, and a
name that does not fit in full is left out rather than cut.
The App gets a flat list of names, no types and no sizes.

### `#define ARKRTOS_PATH_MAX          (64u)`

```c
#define ARKRTOS_PATH_MAX          (64u)
```

**Longest accepted namespace path, NUL included.**

### `int32  arkrtos_path_open(const char *path, uint32 flags);`

```c
int32  arkrtos_path_open(const char *path, uint32 flags);
```

**Open a file (or a directory) at an absolute namespace path.**
- `path`：absolute path, e.g. "/mnt/nor/a.txt" or "/dev/uart0"
- `flags`：ARKRTOS_PATH_O_* combination
**返回**：a handle (>= 0) on success, a negative error code on failure
> 说明：Directories open read only and take ARKRTOS_PATH_O_DIRECTORY; they are
there for arkrtos_path_readdir(). Writing a directory is refused
rather than quietly ignored. A path that is neither in / nor under a
mounted point fails - the namespace does not invent a volume.

### `int32  arkrtos_path_read(int32 handle, void *buf, uint32 len);`

```c
int32  arkrtos_path_read(int32 handle, void *buf, uint32 len);
```

**Read from the current offset.**
**返回**：bytes read (0 at end of file), or a negative error code

### `int32  arkrtos_path_write(int32 handle, const void *buf, uint32 len);`

```c
int32  arkrtos_path_write(int32 handle, const void *buf, uint32 len);
```

**Write at the current offset.**
**返回**：bytes written, or a negative error code
> 说明：The volume underneath allows one writer at a time; a second writer
gets -15 (busy) instead of a partial write.

### `int32  arkrtos_path_seek(int32 handle, int32 off, uint32 whence);`

```c
int32  arkrtos_path_seek(int32 handle, int32 off, uint32 whence);
```

**Move the read/write offset.**
- `whence`：ARKRTOS_PATH_SEEK_SET / _CUR / _END
**返回**：the new absolute offset (>= 0); a negative error code on failure,
in which case the offset is left where it was. Seeking past the end
of file is allowed (POSIX); whether anything can be written there is
up to the filesystem. The value is the offset the kernel tracks, so
it is the same on every volume - never read a file system's own
seek return value through this facade.

### `int32  arkrtos_path_readdir(int32 handle, char *name, uint32 name_size`

```c
int32  arkrtos_path_readdir(int32 handle, char *name, uint32 name_size, uint32 *mode, uint32 *size);
```

**Take the next entry of a directory opened with ARKRTOS_PATH_O_DIRECTORY.**
- `name`：buffer for one entry name (no path, one level only)
- `name_size`：capacity of that buffer, including the NUL
- `mode`：receives the file type bits (ARKRTOS_PATH_S_IF*), may be NULL
- `size`：receives the file size in bytes, may be NULL
**返回**：0 = got one; 1 = the directory is exhausted (NOT an error); negative
= a real error. A name that does not fit is reported as -13 rather
than handed back cut short.

### `int32  arkrtos_path_close(int32 handle);`

```c
int32  arkrtos_path_close(int32 handle);
```

**Return a handle to the kernel. Works for files and directories.**
**返回**：0 on success, a negative error code on failure

### `int32  arkrtos_path_stat(const char *path, uint32 *size, uint32 *mode)`

```c
int32  arkrtos_path_stat(const char *path, uint32 *size, uint32 *mode);
```

**Type and size of a path, without opening it.**
- `size`：receives the size in bytes (may be NULL)
- `mode`：receives the type bits (may be NULL)
**返回**：0 on success, a negative error code on failure

### `int32  arkrtos_path_unlink(const char *path);`

```c
int32  arkrtos_path_unlink(const char *path);
```

**Remove one file.**
**返回**：0 on success, a negative error code on failure
> 说明：Files only: this is not the way to remove a directory.

### `int32  arkrtos_path_mkdir(const char *path);`

```c
int32  arkrtos_path_mkdir(const char *path);
```

**Create a directory, one level deep; the parent must exist.**
**返回**：0 on success, a negative error code on failure

### `int32  arkrtos_path_rmdir(const char *path);`

```c
int32  arkrtos_path_rmdir(const char *path);
```

**Remove an empty directory. A file needs arkrtos_path_unlink, and**
a non-empty directory is refused, so nothing is lost silently.
**返回**：0 on success, a negative error code on failure

### `int32  arkrtos_path_rename(const char *old_path, const char *new_path)`

```c
int32  arkrtos_path_rename(const char *old_path, const char *new_path);
```

**Rename or move a path inside one mount.**
**返回**：0 on success, a negative error code on failure. A rename across
two mount points is refused (-12) rather than done as a copy.

### `int32  arkrtos_path_truncate(const char *path, uint32 size);`

```c
int32  arkrtos_path_truncate(const char *path, uint32 size);
```

**Set the length of a file by path (POSIX truncate).**
- `path`：absolute namespace path
- `size`：new length; shrinking drops the tail, growing fills with 0
**返回**：0 on success, a negative error code on failure
> 说明：A missing path is -1 (no such file): this call never creates one.
A directory is refused (-5). Nothing is left half done: the length
either changed or the call reported why.

### `int32  arkrtos_path_ftruncate(int32 handle, uint32 size);`

```c
int32  arkrtos_path_ftruncate(int32 handle, uint32 size);
```

**Set the length of an open file (POSIX ftruncate).**
- `handle`：a handle from arkrtos_path_open()
- `size`：new length
**返回**：0 on success, a negative error code on failure
> 说明：The offset is left where it was (POSIX); a position past the new end
is not an error, the next read just reports end of file.

## kernelsrc/include/arkrtos_app_image.h

**Ark RTOS App 镜像文件格式（打包工具与 Loader 共用）**
App 镜像 = 固定 256 字节头 + 代码/数据段原始内容（负载）+ 重定位表。
镜像由 App 工程编译产物转换而来（见 tools/pack_app.py），
Loader 按本结构解析、校验、重定位并写入镜像池。

### `#define ARKRTOS_APP_OFFSETOF(type, member) offsetof(type, member)`

```c
#define ARKRTOS_APP_OFFSETOF(type, member) offsetof(type, member)
```

**字段偏移的常量表达式**
下面几条偏移断言要出现在数组长度里，必须是编译期常量。armcc 5
（RVCT，Keil 的 AC5）没有 __builtin_offsetof —— 直接用它会让
example/stm32f427 与 stm32f401 两个 Keil 工程各报几百条错误
（实测 F427 352 条 / F401 320 条，全部指向这里）。ARMCC 的
offsetof() 是 ((size_t)&(((t *)0)->m)) 形式，在 AC5 上可用作
常量表达式；GCC / clang / loongarch64-gcc 也都支持。

### `#define ARKRTOS_APP_MAGIC           (0x53564341u)`

```c
#define ARKRTOS_APP_MAGIC           (0x53564341u)
```

**App 镜像头魔数 "SVCA"**

### `#define ARKRTOS_APP_HEADER_SIZE     (256u)`

```c
#define ARKRTOS_APP_HEADER_SIZE     (256u)
```

**App 镜像头固定长度（字节）**

### `#define ARKRTOS_APP_TYPE_APP        (1u) #define ARKRTOS_APP_TYPE_DRIV`

```c
#define ARKRTOS_APP_TYPE_APP        (1u) #define ARKRTOS_APP_TYPE_DRIVER     (2u)
```

**镜像类型**

### `#define ARKRTOS_APP_TYPE_MINIAPP    (3u)`

```c
#define ARKRTOS_APP_TYPE_MINIAPP    (3u)
```

**小程序（MiniApp）：文件系统里的可执行件，运行时才载入内存**
> 说明：与上两个类型的根本区别：
- **不进镜像池**。它存在文件系统里（普通文件，扩展名 .mini），
因此没有槽位记录、不参与安装/卸载/搬移/回收那一整套。
- **运行时整体载入 RAM 执行**（App 是代码留在 Flash 原地执行）。
退出即释放，再跑重新载入。这是拿 RAM 换「不用安装」。
- 容器格式与类型 1/2 完全一致（256B 头 + 重定位表 + 负载），
所以打包/校验/重定位代码完全复用；区别只在装载路径与运行位置。
池内安装器只接受 1/2，把 3 装进 Flash 池会被拒收。
详见 docs/小程序设计.md。

### `#define ARKRTOS_APP_TYPE_MASK(t)    (1u << (uint32)(t))`

```c
#define ARKRTOS_APP_TYPE_MASK(t)    (1u << (uint32)(t))
```

**类型位掩码：内核的头部校验函数按掩码判定「这个类型接受不接受」**
用具名掩码而不是在调用点写 `type == A || type == B`，是因为
校验函数被多条装载路径共用（安装 / 上电扫描 / 搬移 / 小程序），
每条路径接受的类型不同，而「能不能接受」必须只有一处判定。

### `#define ARKRTOS_APP_TYPE_MASK_POOL \ (ARKRTOS_APP_TYPE_MASK(ARKRTOS_AP`

```c
#define ARKRTOS_APP_TYPE_MASK_POOL \ (ARKRTOS_APP_TYPE_MASK(ARKRTOS_APP_TYPE_APP) | ARKRTOS_APP_TYPE_MASK(ARKRTOS_APP_TYPE_DRIVER))
```

**镜像池安装器接受的全部类型（小程序不在列：它属于文件系统）**

### `#define ARKRTOS_APP_TYPE_MASK_MINI  (ARKRTOS_APP_TYPE_MASK(ARKRTOS_APP`

```c
#define ARKRTOS_APP_TYPE_MASK_MINI  (ARKRTOS_APP_TYPE_MASK(ARKRTOS_APP_TYPE_MINIAPP))
```

**小程序装载路径接受的类型**

### `#define ARKRTOS_APP_FLAG_AUTOSTART  (1u << 0)   /* 开机扫描认定后被自动启动 */`

```c
#define ARKRTOS_APP_FLAG_AUTOSTART  (1u << 0)   /* 开机扫描认定后被自动启动 */
```

**镜像头 flags 位定义（见 arkrtos_app_header_t.flags）**
> 说明：该字段落在头部 offset 96（原 reserved 区首 4 字节）。旧镜像该位置
恒为 0，等价于「不设任何标志」，因此新增本字段不破坏旧镜像。

### `#define ARKRTOS_APP_FLAG_NONE       (0u)`

```c
#define ARKRTOS_APP_FLAG_NONE       (0u)
```

**未设置任何标志**

### `#define ARKRTOS_APP_STATE_VALID       (0u)      /* 已提交，可用（旧镜像恒为该值） */ `

```c
#define ARKRTOS_APP_STATE_VALID       (0u)      /* 已提交，可用（旧镜像恒为该值） */ #define ARKRTOS_APP_STATE_UNCOMMITTED (1u)      /* 未提交，上电必须丢弃 */
```

**镜像提交状态（arkrtos_app_header_t.state）**
搬移一个镜像时先在新落点写一份 UNCOMMITTED 副本，校验通过后
只把这一个字段改写为 VALID（单字编程，原子），最后才擦除旧副本。
上电扫描见到 UNCOMMITTED 一律丢弃；见到同 image_id 的两份 VALID
则保留地址较低的那份。两条规则合起来使断电恢复幂等且确定，
因此不需要额外的日志扇区。
注意：本字段只能表达「安装/搬移的提交点」。不能拿它表达「卸载」：
镜像一旦提交，state 已经是 0，而 Flash 编程只能把 1 清成 0，
写 UNCOMMITTED（=1）要求把 0 置 1，硬件会静默保持 0——卸载因此
变成空操作，镜像在下次上电又会被扫回来。卸载走的是清 type 字段
（见 ARKRTOS_APP_OFF_TYPE）。

### `#define ARKRTOS_APP_RELOC_KIND_MASK  (0x3u) #define ARKRTOS_APP_RELOC_`

```c
#define ARKRTOS_APP_RELOC_KIND_MASK  (0x3u) #define ARKRTOS_APP_RELOC_KIND_ROM   (0u) #define ARKRTOS_APP_RELOC_KIND_RAM   (1u)
```

**重定位表条目编码**
每项是一个 32 位字：低 2 位是类型，高位是「相对镜像起始」的偏移。
表项按偏移升序排列。
为什么需要两种类型：镜像里既有指向**自身代码/只读数据**的绝对地址，
也有指向**自己的 RAM 窗口**的绝对地址。前者随 Flash 落点平移，
后者随 RAM 块基址平移，两者增量不同，必须分开标记。
kind = 0（ROM）：装载时 word += (落点 + 负载偏移 - nominal_base)
kind = 1（RAM）：装载时 word += (RAM 块基址 - nominal_ram_base)
之所以 ROM 增量还要加上「负载偏移」：负载被链接在 nominal_base 上，
运行期却落在 落点+payload_offset——重定位表本身把负载往后推了
reloc_count*4 字节，这部分位移必须计入，否则代码里的自引用会整体
偏出一个表长。
两个基址都在镜像头里声明，因此单个镜像被整体搬移时只需要
对 ROM 类表项再叠加一个增量（新落点 - 旧落点），RAM 类不动。
> 说明：偏移低 2 位用来放类型，因此偏移必须按「半字」为单位存放：
表项 = (offset / 2) << 2 | kind。Thumb 的 32 位指令只保证
半字对齐，MOVW/MOVT 指令对完全可能落在 2 mod 4 的偏移上；
若按字节直接存放偏移，低 2 位会被类型覆盖，这类表项会静默
少 2 字节（内存里的表是对的，写进镜像再读出来才错）。

### `#define ARKRTOS_APP_RELOC_KIND_ROM_MOVW  (2u)`

```c
#define ARKRTOS_APP_RELOC_KIND_ROM_MOVW  (2u)
```

**MOVW/MOVT 立即数对里的 ROM 类地址（表项占 8 字节：两条指令）**

### `#define ARKRTOS_APP_RELOC_KIND_RAM_MOVW  (3u)`

```c
#define ARKRTOS_APP_RELOC_KIND_RAM_MOVW  (3u)
```

**MOVW/MOVT 立即数对里的 RAM 类地址（表项占 8 字节：两条指令）**

### `#define ARKRTOS_APP_RELOC_KIND_32    (0u)`

```c
#define ARKRTOS_APP_RELOC_KIND_32    (0u)
```

**重定位表编码版本：偏移按字节存放（已废弃，低 2 位会被类型截断）**

### `#define ARKRTOS_APP_RELOC_KIND_HALF  (1u)`

```c
#define ARKRTOS_APP_RELOC_KIND_HALF  (1u)
```

**重定位表编码版本：偏移按半字存放（当前版本）**

### `#define ARKRTOS_APP_RELOC_KIND_CUR   (ARKRTOS_APP_RELOC_KIND_HALF)`

```c
#define ARKRTOS_APP_RELOC_KIND_CUR   (ARKRTOS_APP_RELOC_KIND_HALF)
```

**内核唯一接受的表编码版本**

### `#define ARKRTOS_APP_RELOC_OFF_UNIT   (2u)`

```c
#define ARKRTOS_APP_RELOC_OFF_UNIT   (2u)
```

**表项里偏移的存放单位（字节）：2 = 按半字**

### `#define ARKRTOS_APP_RELOC_OFF(e) \ (((e) & ~ARKRTOS_APP_RELOC_KIND_MAS`

```c
#define ARKRTOS_APP_RELOC_OFF(e) \ (((e) & ~ARKRTOS_APP_RELOC_KIND_MASK) >> 1)
```

**从条目取出偏移（相对镜像起始，按半字存放，恒为偶数）**

### `#define ARKRTOS_APP_RELOC_ENTRY(off, kind) \ ((((uint32)(off) / ARKRTO`

```c
#define ARKRTOS_APP_RELOC_ENTRY(off, kind) \ ((((uint32)(off) / ARKRTOS_APP_RELOC_OFF_UNIT) << 2) | \ ((uint32)(kind) & ARKRTOS_APP_RELOC_KIND_MASK))
```

**由偏移与类型组装条目（与 ARKRTOS_APP_RELOC_OFF 互逆）**

### `#define ARKRTOS_APP_RELOC_KIND(e)    ((e) & ARKRTOS_APP_RELOC_KIND_MAS`

```c
#define ARKRTOS_APP_RELOC_KIND(e)    ((e) & ARKRTOS_APP_RELOC_KIND_MASK)
```

**从条目取出类型**

### `#define ARKRTOS_APP_RELOC_SIZE       (4u)`

```c
#define ARKRTOS_APP_RELOC_SIZE       (4u)
```

**一条重定位表目占用的字节数**

### `#define ARKRTOS_APP_RELOC_MOV_SIZE   (8u)`

```c
#define ARKRTOS_APP_RELOC_MOV_SIZE   (8u)
```

**MOVW/MOVT 表项覆盖的字节数（两条 4 字节指令）**

### `#define ARKRTOS_APP_RELOC_NONE       (0u)`

```c
#define ARKRTOS_APP_RELOC_NONE       (0u)
```

**重定位表无需 CRC 归零的字段，故整表参与校验；本宏仅为可读性**

### `#define ARKRTOS_APP_RELOC_MAX        (1024u)`

```c
#define ARKRTOS_APP_RELOC_MAX        (1024u)
```

**重定位表条目数上限（内核用于边界校验；表本身不驻留 RAM）**
> 说明：表项按「需要修补的字」计数，不是按镜像字节数。4 KB 表 = 1024 个
条目，对 1 MB 池里最大的镜像（768 KB 负载）也留出足够余量。

### `#define ARKRTOS_APP_RELOC_TABLE_MAX  (ARKRTOS_APP_RELOC_MAX * ARKRTOS_`

```c
#define ARKRTOS_APP_RELOC_TABLE_MAX  (ARKRTOS_APP_RELOC_MAX * ARKRTOS_APP_RELOC_SIZE)
```

**重定位表字节数上限（= 条目上限 x 每项字节数）**

### `#define ARKRTOS_APP_RELOC_OFFSET     (ARKRTOS_APP_HEADER_SIZE)`

```c
#define ARKRTOS_APP_RELOC_OFFSET     (ARKRTOS_APP_HEADER_SIZE)
```

**重定位表在镜像内的固定偏移（紧跟镜像头）**

### `#define ARKRTOS_APP_PAYLOAD_OFFSET(p_hdr) \ (ARKRTOS_APP_HEADER_SIZE +`

```c
#define ARKRTOS_APP_PAYLOAD_OFFSET(p_hdr) \ (ARKRTOS_APP_HEADER_SIZE + ((p_hdr)->reloc_count * ARKRTOS_APP_RELOC_SIZE))
```

**负载相对镜像起始的偏移（= 头 + 重定位表）**
- `p_hdr`：指向 arkrtos_app_header_t 的指针

### `#define ARKRTOS_APP_TOTAL_LEN(p_hdr) \ (ARKRTOS_APP_PAYLOAD_OFFSET(p_h`

```c
#define ARKRTOS_APP_TOTAL_LEN(p_hdr) \ (ARKRTOS_APP_PAYLOAD_OFFSET(p_hdr) + (p_hdr)->image_size)
```

**镜像总长度（头 + 重定位表 + 负载）**
- `p_hdr`：指向 arkrtos_app_header_t 的指针

### `typedef struct {`

```c
typedef struct {
```

**App 镜像头（固定 256 字节）**
> 说明：CRC 覆盖范围：本头结构体（crc32 与 state 两个字段按 0 参与计算）
+ 负载 + 重定位表。之所以把 state 排除在外，是因为它必须能在写入
之后被单独改写（提交动作），而 CRC 不能因此失效。
crc32 字段自身的偏移见 ARKRTOS_APP_OFF_CRC32，state 见 ARKRTOS_APP_OFF_STATE。

### `#define ARKRTOS_APP_OFF_CRC32       (28u)`

```c
#define ARKRTOS_APP_OFF_CRC32       (28u)
```

**crc32 字段在头内的偏移（Loader 计算 CRC 时要把它按 0 处理）**

### `#define ARKRTOS_APP_OFF_STATE       (100u)`

```c
#define ARKRTOS_APP_OFF_STATE       (100u)
```

**state 字段在头内的偏移（同上）**

### `#define ARKRTOS_APP_OFF_RUNTIME_RAM_BASE (252u)`

```c
#define ARKRTOS_APP_OFF_RUNTIME_RAM_BASE (252u)
```

**runtime_ram_base 字段在头内的偏移。它必须与 crc32 / state 一样按四个 0**
字节代入镜像 CRC：这个值不是「传输来的内容」，而是安装方在落盘前
才决定并写进去的本地信息（安装时分配到的 RAM 块基址）。若把它算进
校验，落盘形态与打包工具算的 want 就永远对不上，每一次安装都会
误报 transfer crc 不符。

### `#define ARKRTOS_APP_OFF_TYPE        (4u)`

```c
#define ARKRTOS_APP_OFF_TYPE        (4u)
```

**type 字段在头内的偏移。卸载把镜像作废时清这一个字：**
0 -> 0 之外没有任何位要动，是合法的 1 -> 0 编程；
而「类型不是已知镜像」会被 check_header 拒收、上电扫描丢弃。
magic 故意留着，好让回收沿用「本区间有带头内容」的判断。

### `#define ARKRTOS_APP_OFF_SIGN        (32u)`

```c
#define ARKRTOS_APP_OFF_SIGN        (32u)
```

**signature 字段在头内的偏移（64 字节，见 arkrtos_sign.h）**

### `typedef char arkrtos_app_header_size_check[ (sizeof(arkrtos_app_header`

```c
typedef char arkrtos_app_header_size_check[ (sizeof(arkrtos_app_header_t) == ARKRTOS_APP_HEADER_SIZE) ? 1 : -1];
```

**镜像头尺寸静态校验**
头结构与 ARKRTOS_APP_HEADER_SIZE 必须严格一致：打包工具与 Loader 分别按
“结构体布局”和“固定长度宏”解释镜像，一旦不一致就会静默错位。
此断言让不一致在编译期直接暴露。

### `typedef char arkrtos_app_off_crc32_check[ (ARKRTOS_APP_OFFSETOF(arkrto`

```c
typedef char arkrtos_app_off_crc32_check[ (ARKRTOS_APP_OFFSETOF(arkrtos_app_header_t, crc32) == ARKRTOS_APP_OFF_CRC32) ? 1 : -1];
```

**关键字段偏移静态校验**
Loader 计算 CRC 时按「偏移切片」而不是整体结构体来累加 CRC
（crc32 与 state 两个字段要按 0 参与），因此这些偏移一旦漂移
就会静默算出错误的校验值。这里逐个钉死。

### `typedef char arkrtos_app_off_sign_check[ (ARKRTOS_APP_OFFSETOF(arkrtos`

```c
typedef char arkrtos_app_off_sign_check[ (ARKRTOS_APP_OFFSETOF(arkrtos_app_header_t, signature) == ARKRTOS_APP_OFF_SIGN) ? 1 : -1];
```

**signature 字段的偏移断言（签名子系统按它取 64 字节）**

### `uint32 arkrtos_crc32(const void *data, uint32 len, uint32 crc);`

```c
uint32 arkrtos_crc32(const void *data, uint32 len, uint32 crc);
```

**计算 CRC32（与打包工具使用同一算法：IEEE 802.3 反射多项式）**
- `data`：数据指针
- `len`：数据长度（字节）
- `crc`：前一段的 CRC 值（首段传 0）
**返回**：累积的 CRC32 值

## kernelsrc/include/arkrtos_apppack.h

**把「同一份源码的四遍链接结果」打成 Ark RTOS 可重定位镜像（.svcm）**
本文件只有纯计算：输入是四份负载字节 + 窗口参数，输出是一份镜像。
不读文件、不调编译器、不碰全局状态——四遍链接由调用方（板上是
`cc --pack`，宿主上是测试程序）负责，因此这份算法可以在 PC 上

### `#define ARKRTOS_APPPACK_ERR_PARAM   (-30)`

```c
#define ARKRTOS_APPPACK_ERR_PARAM   (-30)
```

**打包失败：参数非法（空指针 / 窗口不是 2 的幂 / payload 长度不一致）**

### `#define ARKRTOS_APPPACK_ERR_DIFF    (-31)`

```c
#define ARKRTOS_APPPACK_ERR_DIFF    (-31)
```

**打包失败：某个位置无法用一个基址增量解释（不可重定位）**

### `#define ARKRTOS_APPPACK_ERR_VERIFY  (-32)`

```c
#define ARKRTOS_APPPACK_ERR_VERIFY  (-32)
```

**打包失败：把表应用回 A 之后与 D 不逐字节相同（表是错的）**

### `#define ARKRTOS_APPPACK_ERR_SIZE    (-33)`

```c
#define ARKRTOS_APPPACK_ERR_SIZE    (-33)
```

**打包失败：表项数超过 ARKRTOS_APP_RELOC_MAX，或输出缓冲装不下**

### `#define ARKRTOS_APPPACK_ERR_ENTRY   (-34)`

```c
#define ARKRTOS_APPPACK_ERR_ENTRY   (-34)
```

**打包失败：A 里没有可用的向量表（+4 不是本窗口内的地址）**

### `typedef struct {`

```c
typedef struct {
```

**打包窗口：镜像被链接到的标称基址与两个窗口长度**
两个 size 都必须是 2 的幂且 >= 8：落点由池的分配粒度决定，非 2 的幂
的窗口在运行期永远对不上，与其在板上 Camb 不如在这里拒绝。

### `typedef struct {`

```c
typedef struct {
```

**打包统计（只读输出，用于「表项数 × 4 对镜像大小的影响」这条账本）**
四类计数分开报：某一类恒为 0 就说明这一类的绝对地址在测试程序里
根本没出现，等于那一类没被验证——这是反假绿要看的读数。

### `int32 arkrtos_apppack_build(const uint8 *a, const uint8 *b, const uint`

```c
int32 arkrtos_apppack_build(const uint8 *a, const uint8 *b, const uint8 *c, const uint8 *d, uint32 len, uint32 delta, const arkrtos_apppack_win_t *win, uint32 type, uint32 version, uint8 *out, uint32 out_cap, uint32 *out_len, arkrtos_apppack_stats_t *stats);
```

**由四份链接结果打出最终镜像**
- `a`：标称基址那份负载（镜像的最后内容就是它）
- `b`：ROM 基址 +delta 那份负载
- `c`：RAM 基址 +delta 那份负载
- `d`：ROM 基址 +2*delta、RAM 基址 +delta 那份负载（验证用）
- `len`：四份负载共用的长度（必须相等且为 4 的倍数）
- `delta`：差分链接的基址增量（必须 >= rom_size 且 >= ram_size，见下）
- `win`：窗口参数；ram_base 会写进镜像头的 nominal_ram_base
- `type`：镜像类型（小程序走 ARKRTOS_APP_TYPE_MINIAPP）
- `version`：镜像版本号（写进头里，仅供上层记账）
- `out`：输出缓冲；布局 = 头(256) + 重定位表 + 负载
- `out_cap`：输出缓冲容量，不够时报 ARKRTOS_APPPACK_ERR_SIZE（不截断）
- `out_len`：收镜像总长度
- `stats`：可为 0；非 0 时收四类表项计数与入口偏移
**返回**：0=成功；负值为 ARKRTOS_APPPACK_ERR_x
> 说明：delta 要求 >= 两个窗口：delta 小于窗口时 B/C 的地址段会与 A 重叠，
「该位置的值恰好差 delta」就不再是「它是个绝对地址」的证据——重叠段里
一个普通常量也可能满足。这不是保守，是判据成立的前提。
> 说明：入口有两种合法形态，由负载自己的字节判定（不接受「调用方声明」，因为
`cc --pack` 的同一条路径既打应用镜像也打小程序）：
① 带向量表：+0 = 初始 SP（落在 RAM 窗口内）、+4 = 入口（Thumb 位为 1、
落在载荷内、且不落在表本身那 8 字节上）⇒ entry_offset 取 +4 的值；
② 平铺小程序：没有复位向量（栈由 mini run 给），+0 就是启动桩的第一条
指令 ⇒ 只有在 +0 认出 THUMB PUSH（0xB4xx/0xB5xx，SDK 实测 0xB5E0）
时才接受，entry_offset = 0。
两条都不成立报 ARKRTOS_APPPACK_ERR_ENTRY，不猜入口。
> 说明：本函数不校验 D 的来源：D 必须由同一个 delta 与同一份源码链接得到，
否则 verify 会失败并报 ARKRTOS_APPPACK_ERR_VERIFY（这已经足够，
不需要额外声明一个「你是不是真的这么链的」参数）。

### `const char *arkrtos_apppack_error_name(int32 code);`

```c
const char *arkrtos_apppack_error_name(int32 code);
```

**错误码的可读名（给 shell 用；未知码如实回 "unknown"，不猜）**

## kernelsrc/include/arkrtos_apprun.h

**板上直跑（app run）：把 arkc 在板上编出来的裸可执行文件直接跑起来**
与小程序（arkrtos_mini.h）的差别只有一句话：
- 小程序跑的是**镜像**：256 字节头 + 重定位表 + 负载，装载时按 delta 打补丁，
所以负载可以链接在 Flash 的标称地址上、落到池里任意一块。

### `int32 arkrtos_apprun_run(const char *path);`

```c
int32 arkrtos_apprun_run(const char *path);
```

**把文件系统里的一个裸可执行文件装进窗口并起任务**
- `path`：卷内绝对路径，如 "/tmp/a.bin"
**返回**：0=已启动；负值为 ARKRTOS_LOADER_ERR_x / ARKRTOS_MINI_ERR_FS /
ARKRTOS_APPRUN_ERR_x
顺序是「先占窗、再读文件、再起任务」：读文件之前窗口必须已经在手，
否则一次失败的装载会把别人正在跑的代码覆盖掉。

### `int32 arkrtos_apprun_run_ex(const char *path, uint32 *task_out);`

```c
int32 arkrtos_apprun_run_ex(const char *path, uint32 *task_out);
```

**同 arkrtos_apprun_run，但把本次起跑的任务号带回来**
- `task_out`：非空时写回任务号（>0）
> 说明：为什么需要它：app 的优先级高于 shell，arkrtos_apprun_run() 内部一
activate 就可能把 CPU 交给 app，而 app 可能在 shell 打印「已启动」
之前就自己退出了 —— 这时再用 arkrtos_apprun_task_id() 去读只能读到 0，
界面上就会出现「started (task 0)」这种自相矛盾的话。任务号必须在
activate 之前带出来。

### `int32 arkrtos_apprun_on_task_exit(uint32 task_id);`

```c
int32 arkrtos_apprun_on_task_exit(uint32 task_id);
```

**主任务退出时的回收钩子（由 arkrtos_task.c 的任务退出路径调用）**
**返回**：0=已回收或与本次直跑无关；负值=归还失败（记账出错，要能被看见）
> 说明：只认自己的主任务号：别的任务（内核任务、App、小程序）退出原样返回 0。

### `uint32 arkrtos_apprun_task_id(void);`

```c
uint32 arkrtos_apprun_task_id(void);
```

**当前在跑的任务号；0 = 没有**

### `int32 arkrtos_apprun_info(uint32 *p_entry, uint32 *p_code_base, uint32`

```c
int32 arkrtos_apprun_info(uint32 *p_entry, uint32 *p_code_base, uint32 *p_ram_base);
```

**起跑时用的入口地址与两个窗口（调试 / shell 展示）；0 = 没有在跑**

### `const char *arkrtos_apprun_error_name(int32 rc);`

```c
const char *arkrtos_apprun_error_name(int32 rc);
```

**错误码的可读名字（只覆盖本路径独有的三个，其余交给调用方）**

## kernelsrc/include/arkrtos_audit.h

**Kernel self-audit: does the shared state still say what it should?**
The kernel hands its partition table, its slot records and its task
table to code that was not written by the kernel (the loader, the
installer, the shell) and runs image code that shares the same

### `#define ARKRTOS_AUDIT_BIT_MAX     (ARKRTOS_AUDIT_SCHED)`

```c
#define ARKRTOS_AUDIT_BIT_MAX     (ARKRTOS_AUDIT_SCHED)
```

**Highest bit this module uses (kept explicit so the shell can loop)**

### `typedef struct {`

```c
typedef struct {
```

**Result of one audit pass**

### `#define ARKRTOS_AUDIT_INDEX_NONE  (0xFFFFFFFFu)`

```c
#define ARKRTOS_AUDIT_INDEX_NONE  (0xFFFFFFFFu)
```

**"no offender index applies"**

### `void arkrtos_audit_run(arkrtos_audit_result_t *p_out);`

```c
void arkrtos_audit_run(arkrtos_audit_result_t *p_out);
```

**Run one full audit pass and write the verdict to @p p_out.**
- `p_out`：Receives mask / index / checks. Must not be NULL.
> 说明：Read-only: the audit never modifies the structures it inspects, so it
is safe to call from the shell while the system keeps running.

### `uint32 arkrtos_audit_last_mask(void);`

```c
uint32 arkrtos_audit_last_mask(void);
```

**One pass kept from the last run, for callers that only want the mask.**
**返回**：The mask from the most recent arkrtos_audit_run()/arkrtos_audit_boot().

### `uint32 arkrtos_audit_boot(void);`

```c
uint32 arkrtos_audit_boot(void);
```

**Audit once at boot and record ARKRTOS_FAULT_AUDITFAIL when it fails.**
**返回**：The failing mask (0 = clean). A non-zero value means the boot-time
state already violated an invariant, before any image ran.

### `const char *arkrtos_audit_name(uint32 bit);`

```c
const char *arkrtos_audit_name(uint32 bit);
```

**Human-readable name of one audit bit.**
- `bit`：A single ARKRTOS_AUDIT_x bit.
**返回**：Static string, or NULL when @p bit is not a defined audit bit.

## kernelsrc/include/arkrtos_audit_log.h

**Persistent audit trail (SEC-G05): what happened, in order, on the volume**
The crash journal answers "how many times did this slot fault"; the
fault ring answers "what happened just before the reset" and is
cleared by design on every boot. Neither answers the question an

### `typedef struct {`

```c
typedef struct {
```

**What the trail knows about itself, for the console and the tests.**

### `int32 arkrtos_audit_log_init(void);`

```c
int32 arkrtos_audit_log_init(void);
```

**Open (or create) the trail on the mounted volume and recover its tail.**
Idempotent. Called on demand by every entry point, so a system whose
volume is mounted later than boot still gets a trail; it also means
the console can retry after `umount`/`mount` without a reboot.
On success one ARKRTOS_AUDIT_EV_LOG_OPEN record is appended with the
number of records recovered, so an empty trail and a trail that lost
its tail do not look the same from the console.
**返回**：ARKRTOS_AUDIT_LOG_OK, ERR_NOMOUNT when no volume is mounted, or
ERR_WRITE when the file exists but cannot be read/created.

### `int32 arkrtos_audit_log_record(uint32 kind, uint32 owner, uint32 code)`

```c
int32 arkrtos_audit_log_record(uint32 kind, uint32 owner, uint32 code);
```

**Append one record.**
- `kind`：ARKRTOS_AUDIT_EV_x; an unknown value is ERR_PARAM (the trail
does not accept "some other event" - it would be unreadable).
- `owner`：task / owner id, 0 for kernel or console.
- `code`：kind-specific number.
**返回**：ARKRTOS_AUDIT_LOG_OK, ERR_NOMOUNT, ERR_BUSY or ERR_WRITE. A failure
increments `dropped` (and `busy` for the busy case) so the console
reports the loss instead of showing a gap in `seq` without a reason.

### `int32 arkrtos_audit_log_read(uint32 index, arkrtos_audit_rec_t *p_out)`

```c
int32 arkrtos_audit_log_read(uint32 index, arkrtos_audit_rec_t *p_out);
```

**Read one record by age: 0 = oldest.**
**返回**：OK, ERR_EMPTY past the newest, ERR_CRC when the slot on disk fails its
own crc (the caller must not read `*p_out` as content then).

### `void arkrtos_audit_log_stats(arkrtos_audit_log_stats_t *p_out);`

```c
void arkrtos_audit_log_stats(arkrtos_audit_log_stats_t *p_out);
```

**Fill @p p_out with the current counters (no I/O beyond one open).**

### `uint32 arkrtos_audit_log_cap(void);`

```c
uint32 arkrtos_audit_log_cap(void);
```

**Configured ring depth, so a caller can size a dump before reading.**

### `const char *arkrtos_audit_log_path(void);`

```c
const char *arkrtos_audit_log_path(void);
```

**File the trail lives in (compile-time; never built from user input).**

### `const char *arkrtos_audit_kind_name(uint32 kind);`

```c
const char *arkrtos_audit_kind_name(uint32 kind);
```

**Stable name of a kind, or "unknown" for a value this build has no name for.**

## kernelsrc/include/arkrtos_blk.h

**Ark RTOS block device registry - one handle per non-volatile backend**
The image pool (and the filesystem on top of it) needs to talk to
"a chunk of non-volatile storage"without knowing whether that chunk
is the internal flash controller, an external SPI NOR, or something

### `#define ARKRTOS_BLK_NAME_MAX   (16u)`

```c
#define ARKRTOS_BLK_NAME_MAX   (16u)
```

Max bytes of a device name including the terminating zero

### `#define ARKRTOS_BLK_MAX_DEVS   (4u)`

```c
#define ARKRTOS_BLK_MAX_DEVS   (4u)
```

How many backends a build can carry. Raise here, not at the call sites.

### `typedef struct arkrtos_blk_dev {`

```c
typedef struct arkrtos_blk_dev {
```

**One storage backend.**
> 说明：Every function pointer except read/write/erase is optional. The
descriptor itself is expected to be static storage owned by the
backend, because the registry keeps a pointer, not a copy.

### `int32 arkrtos_blk_register(const arkrtos_blk_dev_t *dev);`

```c
int32 arkrtos_blk_register(const arkrtos_blk_dev_t *dev);
```

**Register a backend.**
**返回**：0 on success, -1 if the table is full, the name is empty/too long,
or the descriptor lacks read/write/erase.

### `uint32 arkrtos_blk_count(void);`

```c
uint32 arkrtos_blk_count(void);
```

**Number of registered backends (0 means the board registered none)**

### `const arkrtos_blk_dev_t *arkrtos_blk_at(uint32 idx);`

```c
const arkrtos_blk_dev_t *arkrtos_blk_at(uint32 idx);
```

**Backend by index in registration order, NULL when out of range**

### `const arkrtos_blk_dev_t *arkrtos_blk_find(const char *name);`

```c
const arkrtos_blk_dev_t *arkrtos_blk_find(const char *name);
```

**Backend by name, NULL when not found**

### `int32 arkrtos_blk_init(const arkrtos_blk_dev_t *dev);`

```c
int32 arkrtos_blk_init(const arkrtos_blk_dev_t *dev);
```

**Bring a backend up. Idempotent: the second call is free.**
**返回**：0 when the device is usable, -1 otherwise (stay unavailable).

### `uint8 arkrtos_blk_is_ready(const arkrtos_blk_dev_t *dev);`

```c
uint8 arkrtos_blk_is_ready(const arkrtos_blk_dev_t *dev);
```

**1 when arkrtos_blk_init() has already succeeded for this backend**

### `uint32 arkrtos_blk_size(const arkrtos_blk_dev_t *dev);`

```c
uint32 arkrtos_blk_size(const arkrtos_blk_dev_t *dev);
```

**Capacity in bytes; 0 when the device is not up or cannot answer**

### `int32 arkrtos_blk_read (const arkrtos_blk_dev_t *dev, uint32 off, uint`

```c
int32 arkrtos_blk_read (const arkrtos_blk_dev_t *dev, uint32 off, uint8 *buf, uint32 len);
```

**Read len bytes at offset off.**
> 说明：A range check runs first, so a bad command cannot touch hardware.

### `int32 arkrtos_blk_write(const arkrtos_blk_dev_t *dev, uint32 off, cons`

```c
int32 arkrtos_blk_write(const arkrtos_blk_dev_t *dev, uint32 off, const uint8 *buf, uint32 len);
```

**Write len bytes at offset off (target must already be erased)**

### `int32 arkrtos_blk_erase(const arkrtos_blk_dev_t *dev, uint32 off, uint`

```c
int32 arkrtos_blk_erase(const arkrtos_blk_dev_t *dev, uint32 off, uint32 len);
```

**Erase len bytes starting at off.**
> 说明：off and len must both be multiples of erase_unit. A non-aligned
request is rejected instead of being silently rounded, because
rounding up can wipe a neighbouring record the caller still needs.

## kernelsrc/include/arkrtos_cfg.h

**Ark RTOS 任务配置与任务表声明**
声明全局任务表、任务计数，以及任务配置加载与任务栈初始化接口。
arkrtos_cfg_load 在内核启动时加载任务配置，arkrtos_task_stack_init 初始化任务栈帧。

### `void arkrtos_task_stack_fill(uint32 *stack_bottom, uint32 stack_size);`

```c
void arkrtos_task_stack_fill(uint32 *stack_bottom, uint32 stack_size);
```

**用填充图案覆盖整段任务栈（栈底保护字除外）**
- `stack_bottom`：栈底地址
- `stack_size`：栈大小（字节）
> 说明：仅在任务创建/重建时调用，用于后续统计峰值栈用量。

## kernelsrc/include/arkrtos_cpp.h

**C++ 运行期支撑：让「用 C++ 写应用」在 -fno-exceptions -fno-rtti**
的前提下真的能跑起来。
「C++ 不能用」在很长一段时间里由两件互不相干的事组成，这里把边界
说清楚，免得下次又有人以为开了这个开关就什么都有了：

### `int32  arkrtos_cpp_atexit(void (*fn)(void *), void *arg);`

```c
int32  arkrtos_cpp_atexit(void (*fn)(void *), void *arg);
```

**登记一个退出时要跑的析构函数。**
- `fn`：函数指针（不得为空）
- `arg`：传给 fn 的参数（通常是对象地址）
**返回**：OK / ERR_PARAM / ERR_OFF / ERR_FULL
`__cxa_atexit` 走的就是这里。登记顺序即构造顺序，
arkrtos_cpp_run_atexit() 逆序执行（C++ 语义）。
> 说明：这个表不清空、不覆盖：满了就是 ERR_FULL，不会悄悄丢掉一条析构。

### `int32  arkrtos_cpp_run_atexit(void);`

```c
int32  arkrtos_cpp_run_atexit(void);
```

**逆序跑完所有已登记的析构（每次登记只跑一次）。幂等。**
**返回**：实际执行的条数（关档返回 ERR_OFF）
> 说明：目标机通常不退出，这是给「受控关机 / 换镜像前」留的入口；
析构函数里再登记新条目是允许的，会在同一轮里继续跑。

### `uint32 arkrtos_cpp_atexit_pending(void);`

```c
uint32 arkrtos_cpp_atexit_pending(void);
```

**还挂着的析构条数。**

### `void  *arkrtos_cpp_malloc(uint32 bytes);`

```c
void  *arkrtos_cpp_malloc(uint32 bytes);
```

**从 C++ 静态 arena 里分配一块。**
- `bytes`：字节数（0 视为 1，POSIX new 语义）
**返回**：8 字节对齐的指针；失败返回 0（**不**停机 —— 这是可判路径）
> 说明：与 operator new 的区别是失败行为：new 失败停机，这里返回 0。
两者的存储是同一块 arena，free 可以混用。

### `void   arkrtos_cpp_free(void *ptr);`

```c
void   arkrtos_cpp_free(void *ptr);
```

**归还 arkrtos_cpp_malloc / operator new 拿到的块。**
相邻空闲块在归还时就地合并；指针为空是合法的空操作。
传入不是本 arena 的指针是**未定义行为**，本模块不扫描指针范围
来「猜错」——那会把一个编程错误变成慢速的内存踩踏。

### `int32  arkrtos_cpp_heap_info(uint32 *total, uint32 *used, uint32 *max_`

```c
int32  arkrtos_cpp_heap_info(uint32 *total, uint32 *used, uint32 *max_free);
```

**堆读数（任一输出可为空）。**
- `total`：[out] arena 总字节
- `used`：[out] 已分配（含块头）字节
- `max_free`：[out] 当前最大空闲块（字节）——「最大的还能放多大」，
不是空闲总和
**返回**：OK / ERR_OFF（堆大小为 0）
> 说明：这是给诊断与自检用的读数，不是分配保证：读完之后别的任务仍可能
把它分配掉。

### `uint32 arkrtos_cpp_heap_used(void);`

```c
uint32 arkrtos_cpp_heap_used(void);
```

**已分配字节数（含块头）。关档或堆为 0 返回 0。**

## kernelsrc/include/arkrtos_crash.h

**Cross-reset crash journal: per-slot fault counts, disable state and**
the reason the kernel stopped trusting an image.
The restart policy has always had one hole. A fault is counted in
the partition table, which lives in shared RAM: shared RAM survives

### `#define ARKRTOS_CRASH_MAGIC       (0x5343524Au)`

```c
#define ARKRTOS_CRASH_MAGIC       (0x5343524Au)
```

**Journal magic "SCRJ" - an uninitialized RAM area holds garbage**

### `#define ARKRTOS_CRASH_VERSION     (2u)`

```c
#define ARKRTOS_CRASH_VERSION     (2u)
```

**Journal layout version. A build that changes the struct must bump**
this: an older journal is then rejected as "not evidence" instead of
being interpreted with the wrong field offsets.

### `typedef struct {`

```c
typedef struct {
```

**The journal itself, placed in the UNINIT region by the linker.**
> 说明：Size is checked at compile time against CRASH_LOG_SIZE; growing this
struct without growing the region is a build error, not a silent
overlap with the end of shared RAM.

### `void arkrtos_crash_init(void);`

```c
void arkrtos_crash_init(void);
```

**Validate the journal, or start a clean one.**
Called once per boot, after the partition table exists and before
any image is started. A journal that fails magic / version / checksum is
discarded rather than trusted: leftover RAM bytes and a half-written
record both look like data, and acting on either would disable an
image for something it never did.
> 说明：The slot arrays are ARKRTOS_SLOT_ARRAY_MAX long, so the journal can
never describe fewer slots than the partition table.

### `void arkrtos_crash_scan_apply(void);`

```c
void arkrtos_crash_scan_apply(void);
```

**Reconcile the journal with the slot table the pool scan just built.**
For a slot whose image still sits at the address the entry was
written for, the count is adopted. For anything else (free slot,
replaced image, moved image) the entry is dropped - a stale count
charged to a newcomer would disable an image for someone else's
fault. A slot whose adopted count already reached the limit is put
back into the disabled state the operator saw before the reset:
autostart cleared, slot state INVALID, and a line on the console.
> 说明：Must run after arkrtos_loader_scan(), before the autostart pass.

### `uint32 arkrtos_crash_fault(uint32 slot, uint32 reason);`

```c
uint32 arkrtos_crash_fault(uint32 slot, uint32 reason);
```

**Count one fault against a slot, and disable it when the limit is met.**
- `slot`：Slot record index.
- `reason`：ARKRTOS_CRASH_REASON_x to remember as this fault's reason.
**返回**：The new consecutive-fault count (0 when the slot cannot be
accounted for at all).
> 说明：The count is mirrored into the partition table so existing readers
(shell, host GUI) keep working; the journal is the copy that survives
a reset. A slot with no pool address has no identity to tag, and is
therefore counted in RAM only - the caller is told so by the return
value being the RAM count while the journal stays untouched.

### `uint32 arkrtos_crash_disabled(uint32 slot);`

```c
uint32 arkrtos_crash_disabled(uint32 slot);
```

**Is this slot disabled by the kernel?**
**返回**：ARKRTOS_CRASH_REASON_x (non-zero) when disabled, 0 when enabled.

### `uint32 arkrtos_crash_disabled_tick(uint32 slot);`

```c
uint32 arkrtos_crash_disabled_tick(uint32 slot);
```

**Kernel tick at which the slot was disabled (0 = before this boot).**

### `uint32 arkrtos_crash_count(uint32 slot);`

```c
uint32 arkrtos_crash_count(uint32 slot);
```

**Consecutive faults on record for this slot.**
> 说明：This is the copy that survives a reset; slot_crash_cnt in the
partition table is mirrored from it, so both answer the same
question rather than two slightly different ones.

### `uint32 arkrtos_crash_last_reason(uint32 slot);`

```c
uint32 arkrtos_crash_last_reason(uint32 slot);
```

**Reason of the slot's most recent fault (ARKRTOS_CRASH_REASON_x).**

### `void arkrtos_crash_forget(uint32 slot);`

```c
void arkrtos_crash_forget(uint32 slot);
```

**Forget one slot's crash history and clear its disabled state.**
Used by the two events that genuinely mean "start over": a fresh
install of the image, and an explicit human retry from the console.

### `uint32 arkrtos_crash_boots(void);`

```c
uint32 arkrtos_crash_boots(void);
```

**Boots recorded by the current journal (1 right after power-on).**

### `uint32 arkrtos_crash_seq(void);`

```c
uint32 arkrtos_crash_seq(void);
```

**Committed writes to the journal (evidence that it is being kept).**

### `const char *arkrtos_crash_reason_name(uint32 reason);`

```c
const char *arkrtos_crash_reason_name(uint32 reason);
```

**Human-readable name of a disable reason, or "none" for 0.**

### `uint32 arkrtos_crash_area_base(void);`

```c
uint32 arkrtos_crash_area_base(void);
```

**Address and size of the journal region, for the shell and the audit.**

### `uint32 arkrtos_crash_hash_path(const char *path);`

```c
uint32 arkrtos_crash_hash_path(const char *path);
```

**FNV-1a hash of an image path, the MiniApp identity. @return 0 only**
for a null/empty path (never a real path) so 0 can mean "free".

### `uint32 arkrtos_crash_mini_fault(uint32 hash, uint32 reason);`

```c
uint32 arkrtos_crash_mini_fault(uint32 hash, uint32 reason);
```

**Count one fault against a MiniApp path, disabling it at the limit.**
- `hash`：arkrtos_crash_hash_path() of the path.
- `reason`：ARKRTOS_CRASH_REASON_x to remember.
**返回**：The new consecutive-fault count, or 0 when it could not be recorded
at all (hash 0, or every journal entry already held by a disabled
MiniApp - the caller is told so instead of being given a made-up
count).
> 说明：Runs from exception context on the fault path: critical section only.

### `uint32 arkrtos_crash_mini_disabled(uint32 hash);`

```c
uint32 arkrtos_crash_mini_disabled(uint32 hash);
```

**ARKRTOS_CRASH_REASON_x when this path is disabled, 0 when it may run.**

### `uint32 arkrtos_crash_mini_count(uint32 hash);`

```c
uint32 arkrtos_crash_mini_count(uint32 hash);
```

**Consecutive faults on record for this path (0 when untracked).**

### `uint32 arkrtos_crash_mini_disabled_tick(uint32 hash);`

```c
uint32 arkrtos_crash_mini_disabled_tick(uint32 hash);
```

**Tick at which this path was disabled (0 = not disabled / before boot).**

### `uint32 arkrtos_crash_mini_at(uint32 idx, uint32 *hash, uint32 *cnt, ui`

```c
uint32 arkrtos_crash_mini_at(uint32 idx, uint32 *hash, uint32 *cnt, uint32 *last, uint32 *hold, uint32 *tick);
```

**Read one MiniApp journal entry by table index.**
The slot table can be listed because a slot has a number; a MiniApp
is identified by a path hash instead, so a listing has to walk the
table index by index. A free entry reads back as all zeroes so a
caller sees the same "nothing here" a slot listing sees for an
empty slot, rather than a path hash it then has to explain away.
- `idx`：0..ARKRTOS_CRASH_MINI_MAX-1.
- `hash`：receives the path hash (0 = free).
- `cnt`：receives the consecutive-fault count.
- `last`：receives the most recent fault reason (ARKRTOS_CRASH_REASON_x).
- `hold`：receives the disable reason (ARKRTOS_CRASH_REASON_x, 0 = enabled).
- `tick`：receives the tick it was disabled at (0 = not / before this boot).
**返回**：1 when the entry is in use, 0 when free or idx is out of range.
> 说明：Only the hash is kept, never the path: the journal must stay a fixed
size in UNINIT RAM, and a path is variable-length. A caller that wants
the path has to match the hash against a path it already knows.

### `void arkrtos_crash_mini_forget(uint32 hash);`

```c
void arkrtos_crash_mini_forget(uint32 hash);
```

**Forget this path's crash history and clear its disabled state.**

## kernelsrc/include/arkrtos_crypto.h

**程序的静态加密：文件系统里只存密文，运行时才在内存里解密**
保护的是**算法与业务逻辑资产**，不是「防住有物理接触的攻击者」。
威胁模型写在 docs/程序加密存储与内存解密.md：
- 防的是「把 flash / NOR / 镜像文件抠出来看」这一层；

### `#define ARKRTOS_CRYPTO_ENV_MAGIC        (0x584B5241u)`

```c
#define ARKRTOS_CRYPTO_ENV_MAGIC        (0x584B5241u)
```

**信封魔数 "ARKX"（小端读作 0x584B5241）**
> 说明：普通镜像以 "SVCA"（0x53564341）或 .arkvm 的容器头开头，两者不会撞；
魔数不匹配就按**明文**处理（除非 ARKRTOS_CRYPTO_REQUIRE_ENC=1）。

### `#define ARKRTOS_CRYPTO_ENV_VERSION      (1u)`

```c
#define ARKRTOS_CRYPTO_ENV_VERSION      (1u)
```

**信封格式版本**

### `#define ARKRTOS_CRYPTO_ENV_HDR_SIZE     (48u)`

```c
#define ARKRTOS_CRYPTO_ENV_HDR_SIZE     (48u)
```

**信封头长度（字节），密文紧跟其后**

### `#define ARKRTOS_CRYPTO_ENV_AAD_SIZE     (32u)`

```c
#define ARKRTOS_CRYPTO_ENV_AAD_SIZE     (32u)
```

**参与 MAC 的信封头前缀长度（tag 之前的全部字节）**

### `#define ARKRTOS_CRYPTO_TAG_SIZE         (16u)`

```c
#define ARKRTOS_CRYPTO_TAG_SIZE         (16u)
```

**tag 长度（HMAC-SHA256 截断到 128 位）**

### `#define ARKRTOS_CRYPTO_KEY_SIZE         (32u)`

```c
#define ARKRTOS_CRYPTO_KEY_SIZE         (32u)
```

**主密钥长度**

### `#define ARKRTOS_CRYPTO_NONCE_SIZE       (12u)`

```c
#define ARKRTOS_CRYPTO_NONCE_SIZE       (12u)
```

**nonce 长度（ChaCha20 的 96 位 nonce）**

### `#define ARKRTOS_CRYPTO_CIPHER_CHACHA20_HMAC (1u)`

```c
#define ARKRTOS_CRYPTO_CIPHER_CHACHA20_HMAC (1u)
```

**支持的 cipher id（信封头 offset 5）**

### `#define ARKRTOS_CRYPTO_ERR_FORMAT       (-1)`

```c
#define ARKRTOS_CRYPTO_ERR_FORMAT       (-1)
```

**信封头字段非法（版本/cipher/reserved/inner_len）**

### `#define ARKRTOS_CRYPTO_ERR_KEY          (-2)`

```c
#define ARKRTOS_CRYPTO_ERR_KEY          (-2)
```

**密钥槽没配置 / 全 0 / key_id 越界**

### `#define ARKRTOS_CRYPTO_ERR_TAG          (-3)`

```c
#define ARKRTOS_CRYPTO_ERR_TAG          (-3)
```

**tag 不匹配（篡改 / 用错密钥 / 文件被截断）**

### `#define ARKRTOS_CRYPTO_ERR_READ         (-4)`

```c
#define ARKRTOS_CRYPTO_ERR_READ         (-4)
```

**底层读失败（读取回调返回非 0 / 短读）**

### `#define ARKRTOS_CRYPTO_ERR_LENGTH       (-5)`

```c
#define ARKRTOS_CRYPTO_ERR_LENGTH       (-5)
```

**读的字节数超过 inner_len，或 inner_len 与实际读到的对不上**

### `#define ARKRTOS_CRYPTO_ERR_PLAIN        (-6)`

```c
#define ARKRTOS_CRYPTO_ERR_PLAIN        (-6)
```

**开了 ARKRTOS_CRYPTO_REQUIRE_ENC 却拿到明文镜像**

### `#define ARKRTOS_CRYPTO_ERR_PARAM        (-7)`

```c
#define ARKRTOS_CRYPTO_ERR_PARAM        (-7)
```

**参数非法**

### `#define ARKRTOS_CRYPTO_ERR_NOSPACE      (-8)`

```c
#define ARKRTOS_CRYPTO_ERR_NOSPACE      (-8)
```

**目标缓冲不够（seal 时 out_cap 不足）**

### `typedef int32 (*arkrtos_crypto_reader_t)(void *rd_ctx, const char *pat`

```c
typedef int32 (*arkrtos_crypto_reader_t)(void *rd_ctx, const char *path, uint8 *buf, uint32 len, uint32 off);
```

**读取回调：从 path 的 off 处读 len 字节到 buf**
与装载器现有读取函数的签名一致（mini 的 read_exact / VFS 的
read_at 都套一层即可）。返回 0 表示整段读到了；非 0 一律按读失败。
要求「短读即失败」：不能靠块的残留字节把镜像补全。

### `typedef struct {`

```c
typedef struct {
```

**一个信封的打开状态（调用者提供存储，故无 malloc／无隐藏静态）**
一个装载路径一个（MiniApp 一个、ark_vm 一个），装载本身是串行的。
结构体约 300 字节，静态定义在各自 .c 里。

### `void arkrtos_crypto_chacha20_xor(uint8 *buf, uint32 len, const uint8 k`

```c
void arkrtos_crypto_chacha20_xor(uint8 *buf, uint32 len, const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE], const uint8 nonce[ARKRTOS_CRYPTO_NONCE_SIZE], uint32 stream_off);
```

**ChaCha20 流加密／解密（对称，同一函数两个方向）**
- `buf`：原地加解密缓冲（可等于 in）
- `len`：字节数
- `key`：32 字节密钥
- `nonce`：12 字节 nonce
- `stream_off`：明文流里的起始字节偏移（counter = off/64，块内偏移 = off%64）
> 说明：可寻址是刻意保留的：装载器会「回退重读 8 字节」，没有可寻址的流就得
把整镜像留一份，MCU 上付不起。

### `void arkrtos_crypto_hmac_sha256(uint8 out[32], const uint8 key[ARKRTOS`

```c
void arkrtos_crypto_hmac_sha256(uint8 out[32], const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE], const uint8 *data, uint32 len);
```

**HMAC-SHA256：一次性（out 32 字节）**

### `int32 arkrtos_crypto_init(void);`

```c
int32 arkrtos_crypto_init(void);
```

**装上编译期默认密钥（ARKRTOS_CRYPTO_DEFAULT_KEY_HEX，槽 ARKRTOS_CRYPTO_DEFAULT_KEY_ID）**
幂等；没定义默认密钥时是空操作。全 0 密钥被拒绝（防止「忘了配」变成
「谁都解得开」）。由 arkrtos_crypto_open() 首次调用时自动执行一次。
**返回**：0 = 成功（或无需安装）；负数 = 默认密钥串非法

### `int32 arkrtos_crypto_key_set(uint8 id, const uint8 key[ARKRTOS_CRYPTO_`

```c
int32 arkrtos_crypto_key_set(uint8 id, const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE]);
```

**配置一个槽位（key 全 0 或 id 越界都拒绝）。返回 0 / 负数**

### `int32 arkrtos_crypto_key_del(uint8 id);`

```c
int32 arkrtos_crypto_key_del(uint8 id);
```

**删除一个槽位的密钥。返回 0（即使本来就没有）**

### `uint32 arkrtos_crypto_key_mask(void);`

```c
uint32 arkrtos_crypto_key_mask(void);
```

**已配置的槽位掩码（bit i = 槽 i 有密钥）。诊断／`crypto info` 用**

### `int32 arkrtos_crypto_key_from_hex(const char *hex, uint8 out[ARKRTOS_C`

```c
int32 arkrtos_crypto_key_from_hex(const char *hex, uint8 out[ARKRTOS_CRYPTO_KEY_SIZE]);
```

**64 个十六进制字符 -> 32 字节密钥。返回 0 / 负数**

### `int32 arkrtos_crypto_seal(const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE], ui`

```c
int32 arkrtos_crypto_seal(const uint8 key[ARKRTOS_CRYPTO_KEY_SIZE], uint8 key_id, const uint8 nonce[ARKRTOS_CRYPTO_NONCE_SIZE], const uint8 *plain, uint32 len, uint8 *out, uint32 out_cap, uint32 *out_len);
```

**加密封装（宿主工具、测试与板上自检用）**
- `key`：32 字节主密钥
- `key_id`：写进信封头的槽号（仅作标识，认证覆盖它）
- `nonce`：12 字节；同一密钥下**绝不能复用**（不同 nonce 由调用者保证）
- `plain`：内层镜像
- `len`：内层镜像长度
- `out`：输出缓冲
- `out_cap`：输出缓冲容量，至少 48 + len
- `out_len`：实际写入长度
**返回**：0 / 负数

### `int32 arkrtos_crypto_open(arkrtos_crypto_ctx_t *ctx, const char *path,`

```c
int32 arkrtos_crypto_open(arkrtos_crypto_ctx_t *ctx, const char *path, arkrtos_crypto_reader_t rd, void *rd_ctx, uint32 *p_inner_len, uint8 *p_enc);
```

**打开一个镜像文件：识别信封、选密钥、初始化 MAC**
- `ctx`：调用者提供的状态
- `path`：文件路径（传给读取回调）
- `rd`：读取回调
- `rd_ctx`：读取回调的上下文
- `p_inner_len`：出参：内层明文长度（明文时填 0）
- `p_enc`：出参：1 = 信封，0 = 明文
**返回**：0 / 负数（负数值见 ARKRTOS_CRYPTO_ERR_*）
> 说明：明文直通时本函数不去读整文件，后续 read 直接透传给回调。

### `int32 arkrtos_crypto_read(arkrtos_crypto_ctx_t *ctx, uint8 *buf, uint3`

```c
int32 arkrtos_crypto_read(arkrtos_crypto_ctx_t *ctx, uint8 *buf, uint32 len, uint32 off);
```

**读明文第 off..off+len 段（密文从 off+48 读，读进来后原地解密）**
允许重复／回退读：MAC 只累加 got 之后的新字节；解密按偏移可重复。
**返回**：0 / 负数

### `int32 arkrtos_crypto_verify(arkrtos_crypto_ctx_t *ctx);`

```c
int32 arkrtos_crypto_verify(arkrtos_crypto_ctx_t *ctx);
```

**校验 tag（必须在读完 inner_len 字节之后调用）**
**返回**：0 = 通过；ARKRTOS_CRYPTO_ERR_TAG = 失败；ERR_LENGTH = 没读全

### `void arkrtos_crypto_close(arkrtos_crypto_ctx_t *ctx);`

```c
void arkrtos_crypto_close(arkrtos_crypto_ctx_t *ctx);
```

**清掉上下文里的密钥材料（任何退出路径都要调）**

### `int32 arkrtos_crypto_shell_cmd(int argc, char *argv[]);`

```c
int32 arkrtos_crypto_shell_cmd(int argc, char *argv[]);
```

**`crypto` 命令（info / key add / key del / verify）**

## kernelsrc/include/arkrtos_devid.h

**Per-device identity and challenge-response proof (SEC-G13)**
Every other security item answers "is this thing right": the image
signature (SEC-G10) says who signed a firmware, the trust root
(SEC-G12) says whether the verification key is still the one that was

### `int32 arkrtos_devid_boot(void);`

```c
int32 arkrtos_devid_boot(void);
```

**Collect the chip ID and the per-device secret, derive the public ID.**
**返回**：ARKRTOS_DEVID_OK when the ID was derived (a secret is optional);
ARKRTOS_DEVID_ERR_RANGE when a board hook asked for more room than the
internal buffers have; ARKRTOS_DEVID_ERR_STATE when no chip ID was
available, so there is nothing to name.
Safe to call once per boot, before anything authenticates. Calling it
again repeats the collection; there is no latch, because reading a
chip ID twice is not an event.

### `uint32 arkrtos_devid_ready(void);`

```c
uint32 arkrtos_devid_ready(void);
```

**1 when arkrtos_devid_prove() can answer (a secret is in force).**

### `int32 arkrtos_devid_id(uint8 *p_out, uint32 cap, uint32 *p_len);`

```c
int32 arkrtos_devid_id(uint8 *p_out, uint32 cap, uint32 *p_len);
```

**Copy the public device ID out.**
- `p_out`：destination (at least id_len bytes)
- `cap`：capacity of p_out
- `p_len`：set to the number of bytes copied
**返回**：ARKRTOS_DEVID_OK, ERR_PARAM on null pointers, ERR_STATE before boot,
ERR_RANGE when cap is too small

### `int32 arkrtos_devid_prove(const uint8 *p_challenge, uint32 len, uint8 `

```c
int32 arkrtos_devid_prove(const uint8 *p_challenge, uint32 len, uint8 mac[ARKRTOS_DEVID_MAC_LEN]);
```

**Answer a challenge: HMAC-SHA256(secret, "ark-devid-proof-v1" || challenge).**
- `p_challenge`：caller-supplied bytes (1..ARKRTOS_DEVID_CHALLENGE_MAX)
- `len`：challenge length
- `mac`：32-byte output
**返回**：ARKRTOS_DEVID_OK; ERR_PARAM on a null/empty/oversized challenge;
ERR_NOKEY when no per-device secret is in force (fail closed)
> 说明：The answer is different for every challenge, so recording one exchange
does not let anyone answer the next one.

### `int32 arkrtos_devid_check(const uint8 *p_challenge, uint32 len, const `

```c
int32 arkrtos_devid_check(const uint8 *p_challenge, uint32 len, const uint8 mac[ARKRTOS_DEVID_MAC_LEN]);
```

**Recomputed locally and compare in constant time.**
**返回**：ARKRTOS_DEVID_OK when the MAC matches, ERR_MISMATCH when it does not,
plus the codes arkrtos_devid_prove() can return
This is the verifier half, used by self-test and by any local
loopback. The comparison never returns early on the first differing
byte: an early return leaks how much of a forged MAC was right.

### `int32 arkrtos_devid_status_get(arkrtos_devid_status_t *p_out);`

```c
int32 arkrtos_devid_status_get(arkrtos_devid_status_t *p_out);
```

**Copy the last boot's status out.**
- `p_out`：destination; zeroed first
**返回**：ARKRTOS_DEVID_OK, or ERR_PARAM on a null pointer

### `const char *arkrtos_devid_src_name(uint32 source);`

```c
const char *arkrtos_devid_src_name(uint32 source);
```

**Human-readable source name, for the sec report and the shell.**

### `int32 arkrtos_port_devid_uid(uint8 *p_out, uint32 cap, uint32 *p_len);`

```c
int32 arkrtos_port_devid_uid(uint8 *p_out, uint32 cap, uint32 *p_len);
```

**Read the chip's unique ID.**
- `p_out`：caller's buffer
- `cap`：capacity of p_out
- `p_len`：set to the number of bytes written (typically 12 for a 96-bit
UID; anything from 1 to 32 is accepted)
**返回**：0 when an ID was returned; anything else means "this part has none"
> 说明：An implementation must not synthesise an ID from a counter or from
uninitialised memory: a name that changes between boots is not an
identity, and one that every unit shares is not either.

### `int32 arkrtos_port_devid_secret(uint8 *p_out, uint32 cap);`

```c
int32 arkrtos_port_devid_secret(uint8 *p_out, uint32 cap);
```

**Read the per-device secret from non-volatile storage.**
- `p_out`：caller's buffer
- `cap`：capacity of p_out (16 to 64 bytes are accepted)
**返回**：the number of bytes written, or a negative value when this board has
no such slot
> 说明：Called once per boot. An implementation that reads OTP must not write
it, and must not return a value it derived from public data (a secret
everyone can compute is not a secret).

## kernelsrc/include/arkrtos_dt.h

**Ark RTOS device tree query API.**
The data behind this API is *generated* from dts/<board>.dts by
tools/dts/dtc_lite.py into board/<chip>/arkrtos_dt.c.  The header
below is hand written and stable; only the data file changes when

### `typedef struct {`

```c
typedef struct {
```

**One property of a node.  Only the field for its kind is valid.**

### `typedef struct {`

```c
typedef struct {
```

**One node of the compiled tree.**

### `uint32 arkrtos_dt_count(void);`

```c
uint32 arkrtos_dt_count(void);
```

**Number of nodes in the compiled tree (root excluded).**

### `const arkrtos_dt_node_t *arkrtos_dt_node(uint32 idx);`

```c
const arkrtos_dt_node_t *arkrtos_dt_node(uint32 idx);
```

**Node by index, or 0 when idx is out of range.**

### `const arkrtos_dt_node_t *arkrtos_dt_find(const char *compatible);`

```c
const arkrtos_dt_node_t *arkrtos_dt_find(const char *compatible);
```

**First enabled node whose first compatible string matches.**

### `const arkrtos_dt_node_t *arkrtos_dt_find_next(const char *compatible, `

```c
const arkrtos_dt_node_t *arkrtos_dt_find_next(const char *compatible, const arkrtos_dt_node_t *from);
```

**Iterate: pass the previous result (0 to start) to get the next.**

### `const char *arkrtos_dt_model(void);`

```c
const char *arkrtos_dt_model(void);
```

**The root `model` string, or the board name when the tree has none.**

### `const arkrtos_dt_prop_t *arkrtos_dt_prop(const arkrtos_dt_node_t *node`

```c
const arkrtos_dt_prop_t *arkrtos_dt_prop(const arkrtos_dt_node_t *node, const char *name);
```

**Property by name, or 0 when the node has no such property.**

### `int32 arkrtos_dt_prop_u32(const arkrtos_dt_node_t *node, const char *n`

```c
int32 arkrtos_dt_prop_u32(const arkrtos_dt_node_t *node, const char *name, uint32 idx, uint32 *out);
```

**Read the idx-th u32 of a U32 property.  Returns -1 on any mismatch.**

### `const char *arkrtos_dt_prop_str(const arkrtos_dt_node_t *node, const c`

```c
const char *arkrtos_dt_prop_str(const arkrtos_dt_node_t *node, const char *name);
```

**First string of a STR property, or 0.**

### `int arkrtos_dt_str_eq(const char *a, const char *b);`

```c
int arkrtos_dt_str_eq(const char *a, const char *b);
```

**NULL-safe string equality; 1 when equal and both non-NULL.**

## kernelsrc/include/arkrtos_ed25519.h

**Ed25519 signature verification (RFC 8032), verify-only.**
Optional: ARKRTOS_USE_ED25519.
The image signature used to be one symmetric HMAC key: a device
that can check an image can also *make* one, because it holds the

### `int32 arkrtos_ed25519_verify(const uint8 sig[ARKRTOS_ED25519_SIG_LEN],`

```c
int32 arkrtos_ed25519_verify(const uint8 sig[ARKRTOS_ED25519_SIG_LEN], const uint8 *msg, uint32 len, const uint8 pub[ARKRTOS_ED25519_PUB_LEN]);
```

**Verify an Ed25519 signature over a byte string.**
- `sig`：64-byte signature, R (32) followed by s (32)
- `msg`：signed bytes; may be NULL only when len is 0
- `len`：message length in bytes
- `pub`：32-byte public key, the RFC 8032 encoding
**返回**：0 when the signature is valid, -1 otherwise

## kernelsrc/include/arkrtos_elf.h

**从 VFS 里的 ELF64 可执行文件直接起一个隔离任务（M1：静态映射档）**
这一层回答的是「文件即程序」：给定一个路径，校验它是本架构的
ELF64、把 PT_LOAD 段读进 App 窗口、按 Linux 的约定铺好用户栈
（sp 指向 argc），再以降到非特权的任务把它跑起来。

### `typedef struct {`

```c
typedef struct {
```

**一次装载的可读结果（全部是实测值，不是推算值）**

### `int32 arkrtos_elf_exec(const char *path, int32 argc, char *argv[]);`

```c
int32 arkrtos_elf_exec(const char *path, int32 argc, char *argv[]);
```

**装载并起跑一个 ELF64 可执行文件**
- `path`：VFS 路径（如 "/bin/hello"）
- `argc`：参数个数（含 argv[0]）；0 表示自动补一个 argv[0] = path
- `argv`：参数数组；传 0 时按 argc=0 处理
**返回**：0 = 已起跑；负值 = ARKRTOS_ELF_ERR_*
> 说明：起跑后立刻返回（不等待程序退出）。要等退出由调用者自己按任务号看。

### `int32 arkrtos_elf_exec_space(const char *path, int32 argc, char *argv[`

```c
int32 arkrtos_elf_exec_space(const char *path, int32 argc, char *argv[], uint32 *p_space);
```

**装进指定地址空间之外，多给一个"落到哪个空间"的出口**
- `p_space`：可为 0；成功时写回空间号
**返回**：0 = 已起跑；ARKRTOS_ELF_ERR_BUSY = 所有空间都有活实例
> 说明：挑空间是装载器的决定，调用方只读结果。U-2（2026-11-17）起，
"同一时间只能跑一个程序"变成"每个地址空间一个"。

### `int32 arkrtos_elf_exec_space_env(const char *path, int32 argc, char *a`

```c
int32 arkrtos_elf_exec_space_env(const char *path, int32 argc, char *argv[], int32 envn, char *envp[], uint32 *p_space);
```

**同 arkrtos_elf_exec_space，另带环境变量（Linux execve 的 envp 那一份）**
- `path`：VFS 路径
- `argc`：参数个数（含 argv[0]）；0 表示自动补一个 argv[0] = path
- `argv`：参数数组
- `envn`：环境变量个数（0 = 没有；上限 16，单项 < 256 字节）
- `envp`："KEY=VALUE" 字符串数组；envn > 0 时不可为 0
- `p_space`：可为 0；成功时写回空间号
**返回**：0 = 已起跑；负值 = ARKRTOS_ELF_ERR_*（含参数不合法 ERR_PARAM）
> 说明：环境变量原样铺到新程序栈上（argc/argv/NULL/envp/NULL），
ld.so 与 libc 的 getenv 读的就是这一份；envn=0 与
arkrtos_elf_exec_space 逐字节相同（后者就是转调本函数）。

### `int32 arkrtos_elf_exec_replace(const char *path, int32 argc, char *arg`

```c
int32 arkrtos_elf_exec_replace(const char *path, int32 argc, char *argv[], int32 envn, char *envp[], arkrtos_elf_info_t *p_info, unsigned long *p_tp);
```

**把**当前任务自己**的镜像原地换掉（Linux execve 的内核落地）**
- `path`：VFS 路径（内核侧命名空间路径）
- `argc`：参数个数（含 argv[0]）；0 表示补成 path
- `argv`：已由调用方从**旧镜像**拷出的内核侧字符串数组
- `envn`：环境变量个数（0 = 没有环境变量；上限 ARKRTOS_ELF_MAX_ENVS）
- `envp`：内核侧环境变量字符串数组（与 argv 同一套拷贝要求）
- `p_info`：成功时填装载读数（task 字段是调用者的任务号）
- `p_tp`：成功时写回新镜像的 TLS 块地址（0 = 这份镜像没有预置 TLS）
**返回**：0 / 负错误码
语义与 Linux 的 execve 对齐到「同一个任务号继续跑新镜像」这一层：
- 不起新任务、不换任务号（前后 getpid 相同）；
- 旧镜像的段被新镜像覆盖，旧代码不再可达；
- fd 表**不清空**：execve 不是「起一条新命令」，文件描述符属于
任务而不是属于镜像；
- 入口 / 栈指针 / TLS 由调用方写回当前任务的 trap 帧（port 层）。
调用者必须**先把 argv 字符串拷进内核**：它们原本躺在旧镜像的
参数区，装载一开始那块内存就归新镜像了。
成功时不返回旧镜像（Linux 约定），失败返回负错误码、旧镜像继续跑。
fork / 地址空间复制**不在**这条接口里。

### `int32 arkrtos_elf_fork(void *p_svc_ctx, int32 *p_child_task, uint32 *p`

```c
int32 arkrtos_elf_fork(void *p_svc_ctx, int32 *p_child_task, uint32 *p_child_space);
```

**复制**当前任务**，返回子任务的 id 与它落到的空间（U-19）**
- `p_svc_ctx`：当前任务这次系统调用的 trap 帧（它同时是子空间里的同一 VA）
- `p_child_task`：可为 0；成功时写回子任务号
- `p_child_space`：可为 0；成功时写回子任务绑定的空间号
**返回**：ARKRTOS_ELF_OK / ARKRTOS_ELF_ERR_BUSY（没有空空间）/
ARKRTOS_ELF_ERR_NOMEM（帧池不够或任务表满）/ ARKRTOS_ELF_ERR_PARAM
子进程拿到父进程地址空间的**逐字副本**（8 KB 对级拷贝，父空间里
已经驻留的对才复制），子任务恢复的现场就是父这次系统调用的 trap
帧，只有 a0 被改成 0 —— 于是父返回子 pid、子返回 0。
不复制的东西（与 Linux 不同，文档写死）：fd 表、管道、信号表、
堆游标都是**内核全局单份**，子看到的是同一份，不是副本。
调用者必须是降权（is_priv == 0）用户任务；内核任务没有窗口。
> 说明：只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。

### `int32 arkrtos_elf_fork_stack(void *p_svc_ctx, unsigned long child_stac`

```c
int32 arkrtos_elf_fork_stack(void *p_svc_ctx, unsigned long child_stack, int32 *p_child_task, uint32 *p_child_space);
```

**复制当前任务并让子任务从指定用户栈起跑（T132：CLONE_VM|CLONE_VFORK）**
- `p_svc_ctx`：当前任务这次系统调用的 trap 帧（模板）
- `child_stack`：子任务用户栈顶（非 0、16 字节对齐）
- `p_child_task`：可为 0；成功时写回子任务号
- `p_child_space`：可为 0；成功时写回子任务绑定的空间号
**返回**：同 arkrtos_elf_fork；child_stack 为 0 或未对齐时 PARAM
走与 arkrtos_elf_fork 同一条「挑空间 / 复制 / 登记 / 台账」路径，
差别只在子初始帧：造在子空间里 child_stack - 帧长（SP = child_stack、
a0 = 0、其余寄存器继承父）。这是 fork 复制语义，不共享地址空间，
也不挂起父进程（边界见 T132 判据）。
> 说明：只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。

### `int32 arkrtos_elf_thread(void *p_svc_ctx, unsigned long child_stack, u`

```c
int32 arkrtos_elf_thread(void *p_svc_ctx, unsigned long child_stack, unsigned long child_tls, int32 *p_child_task, void (*p_hook)(int32 parent, int32 child));
```

**在当前任务的**同一份地址空间**里再起一个任务（U-25：CLONE_THREAD）**
- `p_svc_ctx`：当前线程这次系统调用的 trap 帧（模板）
- `child_stack`：子线程的用户栈顶（非 0、16 字节对齐；只给栈顶，不给大小）
- `child_tls`：CLONE_SETTLS 时子线程的 $tp，否则传 0 表示照抄父线程
- `p_child_task`：可为 0；成功时写回子任务号
- `p_hook`：可为 0；子任务**在离开临界区之前**被回调一次，
参数是（父任务号, 子任务号）。Linux ABI 层用它把子线程
绑到父的进程状态槽上 —— 晚一步绑定，子线程第一次进
ABI 会给自己惰性分配一份新槽，于是它有自己的 fd 表，
而这正是线程语义的反面。回调里只许做纯记账（不许
睡眠、不许拷贝用户内存）。
**返回**：ARKRTOS_ELF_OK / ARKRTOS_ELF_ERR_PARAM / ARKRTOS_ELF_ERR_NOMEM
与 arkrtos_elf_fork 的差别只有一条，但它是全部差别的来源：子任务
绑到**父任务那个空间**，不复制任何帧。于是父子看到的是同一份内存
（那正是线程要的），trap 帧落在 child_stack 顶上下一个帧长处。
初始返回值 A0 = 0，其余寄存器继承父线程，ERTN 回到父线程系统调用
的下一条指令。
不管的东西（文档写死）：栈大小不记账（clone 只给栈顶），因此
stack_size = 0、栈底保护字不布防；线程栈靠按需缺页长出来，
帧所在的那一对由 port 当场要帧并清零。
> 说明：只在 ARKRTOS_USE_LINUX_THREAD == 1 时存在。

### `int32 arkrtos_port_set_boot_user_sp(int32 task_id, unsigned long sp);`

```c
int32 arkrtos_port_set_boot_user_sp(int32 task_id, unsigned long sp);
```

**告诉 port「这条任务第一次进用户态时，用户 sp 用哪个值」（可选能力）**
- `task_id`：刚注册出来的任务号（>0）
- `sp`：loader 铺好的初始用户栈指针（非 0、8 字节对齐）
**返回**：0 = 已记下；-1 = 本 port 没有这个能力（回退到 port 自己的首入规则）
为什么需要这条勾子：ARM A7 的异常帧被固定在「任务栈顶 - 帧长」这
一处（A7_TRAP_LOCAL 用进来的 SVC sp 建帧、A7_EXIT 恢复后 SVC sp
= 帧基址 + 帧长），于是首入改写如果只写「帧基址」当用户 sp，程序
的 argc 就落在帧里那条 r0 槽上 —— 读到的是 0 而不是 argc。
本勾子让 loader 把 argv_start 原样交给 port，port 在自己那次首入
改写里优先用它；不带这条勾子（弱实现）的 port 行为逐字节不变。
改了首入规则（例如 MMU_PER_TASK 档把栈搬到用户页尾）的 port 可以
忽略本值 —— 返回值就是让 loader 知道「记下了没有」。
> 说明：只在 ARKRTOS_USE_ELF == 1 时存在；必须是纯记账，不许睡眠、
不许碰用户内存。

### `int32 arkrtos_elf_info(arkrtos_elf_info_t *p_out);`

```c
int32 arkrtos_elf_info(arkrtos_elf_info_t *p_out);
```

**上一次成功装载的读数（最近一次的那个空间）；没有过成功装载时返回 ARKRTOS_ELF_ERR_PARAM**

### `int32 arkrtos_elf_info_space(uint32 space, arkrtos_elf_info_t *p_out);`

```c
int32 arkrtos_elf_info_space(uint32 space, arkrtos_elf_info_t *p_out);
```

**指定空间的那次装载读数**

### `int32 arkrtos_elf_result_info(uint32 space, int32 task_id, uint32 seq,`

```c
int32 arkrtos_elf_result_info(uint32 space, int32 task_id, uint32 seq, arkrtos_elf_info_t *p_out);
```

**取「某一次装载」的结果（按实例序号认人，免疫空间/任务号复用）**
- `space`：装载时得到的那块空间
- `task_id`：装载时得到的那次任务号（info.task）
- `seq`：装载时得到的那次实例序号（info.seq）
- `p_out`：输出读数
**返回**：ARKRTOS_ELF_OK = 这次装载已经有退出码；负值 = 还没有结果或参数不对
空间和任务号都会被后续装载复用，只有 seq 单调加一，所以判断
「这一次」必须用 seq。台账（s_elf_info[space]）还属于这一次时
整份交回；已被后来的装载征用时只保证 task/seq/exit_code/
exit_code_set 四个字段有效，其余字段为 0——不要拿它们当静态读数。
> 说明：之所以要这条接口：本板实测只有一块可用空间，所有演示程序串行复用
空间 0 与任务号 11，读数晚一步就必然读到后来者的码（实测 exit 3）。

### `int32 arkrtos_elf_running_in(uint32 space);`

```c
int32 arkrtos_elf_running_in(uint32 space);
```

**1 = 指定空间里有活的 ELF 任务，0 = 该空间空着（或没有这个空间）**

### `int32 arkrtos_elf_running(void);`

```c
int32 arkrtos_elf_running(void);
```

**1 = 至少有一个 ELF 任务在跑，0 = 所有空间都空着**

### `int32 arkrtos_elf_space_count(void);`

```c
int32 arkrtos_elf_space_count(void);
```

**可用的地址空间数（不分页的构建是 1）**

### `int32 arkrtos_elf_last_space(void);`

```c
int32 arkrtos_elf_last_space(void);
```

**最近一次成功装载落到哪个空间；-1 = 还没有过**

### `const char *arkrtos_elf_error_name(int32 rc);`

```c
const char *arkrtos_elf_error_name(int32 rc);
```

**返回码的短名（只用于打印，不参与判定）**

### `unsigned long arkrtos_elf_image_end(void);`

```c
unsigned long arkrtos_elf_image_end(void);
```

**最近一次成功装载后，镜像在用户窗口里的末尾（8 KB 对齐）；0 = 还没装载过**
静态档 = 主程序 PT_LOAD 末尾；动态档 = 主程序与解释器两者的较大末尾
（8 KB 对齐与 LA64 映射对粒度、lx_image_end 同口径）。Linux ABI 的动态
档堆基点从这里往上接（T127：不再写死 INTERP_BASE + INTERP_SIZE）。

### `void arkrtos_elf_note_task_exit(int32 task_id, int32 code);`

```c
void arkrtos_elf_note_task_exit(int32 task_id, int32 code);
```

**任务退出时把退出码当场落进装载台账**
- `task_id`：退出的任务号（从 1 开始）
- `code`：该任务上报的退出码
装载器原来是在下一次 arkrtos_elf_running()/arkrtos_elf_info() 的轮询里
按任务号回 TCB 读码的。那一步不可靠：**任务号会被复用**，
轮询窗口只要有一次让出 CPU（QEMU 演示里 20 ms 就够），另一个任务
就能占下同一个号并在里面退出，晚到的读取把「后来者」的码记成这次
程序的结果——实测读到模块的返回值 3，而 ELF 夹具的码是 55。
所以退出路径必须当场落账，和 fork 的 wait4 用 generation 认人同一
个理由。这个函数就是那条回调，由 arkrtos_task.c 的退出码落地路径调用。
没开 ARKRTOS_USE_EXIT_CODE 时它只负责释放死掉的槽位，不记码。

## kernelsrc/include/arkrtos_export.h

**内核符号导出表：可下载模块在装载时按名字解析外部引用**
这张表回答的是「模块能按名字调用哪些内核函数」。
它是**白名单**，不是「所有带导出符号的内核函数」：
没进表的符号，模块里的引用会在装载阶段被拒并点出名字，

### `typedef struct {`

```c
typedef struct {
```

**表项：名字 + 地址。地址用 unsigned long，64 位端口上不截断。**

### `int32 arkrtos_export_lookup(const char *name, unsigned long *p_addr);`

```c
int32 arkrtos_export_lookup(const char *name, unsigned long *p_addr);
```

**按名字查一个导出符号**
- `name`：符号名（不是路径，不是 "&name"）
- `p_addr`：收地址；找到时写入
**返回**：0 = 找到；<0 = 没有这个名字

### `const arkrtos_export_t *arkrtos_export_table(uint32 *p_count);`

```c
const arkrtos_export_t *arkrtos_export_table(uint32 *p_count);
```

**取整张表（只读）**
- `p_count`：收表项个数；可为 0
**返回**：表首地址；关闭档返回 0
> 说明：`lkup` 就是照着这张表打印的，不另存一份清单。

## kernelsrc/include/arkrtos_fdt.h

**Ark RTOS flattened device tree (DTB) reader.**
The MCU tier links a const C table generated from the DTS
(arkrtos_dt.h).  The MMU tier is the other shape: a standard
flattened blob sits in the image and is parsed at boot, exactly

### `typedef struct {`

```c
typedef struct {
```

**One node, as a view into the blob (no copy, no allocation).**

### `typedef struct {`

```c
typedef struct {
```

**Walk cursor.  Treat the fields as private.**

### `int arkrtos_fdt_init(const void *blob, uint32 size);`

```c
int arkrtos_fdt_init(const void *blob, uint32 size);
```

**Parse and validate the header; compute the node count.**

### `int arkrtos_fdt_ready(void);`

```c
int arkrtos_fdt_ready(void);
```

**1 when the last init succeeded.**

### `uint32 arkrtos_fdt_node_count(void);`

```c
uint32 arkrtos_fdt_node_count(void);
```

**Number of nodes, root excluded (matches arkrtos_dt_count()).**

### `const char *arkrtos_fdt_model(void);`

```c
const char *arkrtos_fdt_model(void);
```

**The root "model" string, or 0 when the DTS has none.**

### `int arkrtos_fdt_iter_init(arkrtos_fdt_iter_t *it);`

```c
int arkrtos_fdt_iter_init(arkrtos_fdt_iter_t *it);
```

**Start a depth-first walk.  Returns ARKRTOS_FDT_ERR_NOT_INIT if not ready.**

### `int arkrtos_fdt_next(arkrtos_fdt_iter_t *it, arkrtos_fdt_node_t *out);`

```c
int arkrtos_fdt_next(arkrtos_fdt_iter_t *it, arkrtos_fdt_node_t *out);
```

**Next node in depth-first order.**
**返回**：1 and fill *out for a node, 0 at the end of the tree,
a negative ARKRTOS_FDT_ERR_* for a malformed blob.

### `const void *arkrtos_fdt_prop(const arkrtos_fdt_node_t *node, const cha`

```c
const void *arkrtos_fdt_prop(const arkrtos_fdt_node_t *node, const char *name, uint32 *len);
```

**Property value inside the blob.**
- `len`：Receives the byte length (may be 0 for a valueless property).
**返回**：The value pointer, or 0 when the node has no such property.

### `const char *arkrtos_fdt_prop_str(const arkrtos_fdt_node_t *node, const`

```c
const char *arkrtos_fdt_prop_str(const arkrtos_fdt_node_t *node, const char *name);
```

**First string of a string-list property, or 0.**

### `int32 arkrtos_fdt_prop_u32(const arkrtos_fdt_node_t *node, const char `

```c
int32 arkrtos_fdt_prop_u32(const arkrtos_fdt_node_t *node, const char *name, uint32 idx, uint32 *out);
```

**The idx-th 32-bit cell of a property.  Returns -1 on any mismatch.**

### `int arkrtos_fdt_node_enabled(const arkrtos_fdt_node_t *node);`

```c
int arkrtos_fdt_node_enabled(const arkrtos_fdt_node_t *node);
```

**1 when status is absent or "okay" - same rule as the C table.**

### `const void *arkrtos_fdt_blob(void);`

```c
const void *arkrtos_fdt_blob(void);
```

**当前正在被解析的 blob 与它的字节数（未 init 时返回 0）。**

### `int arkrtos_fdt_load(void *dst, uint32 cap, const void *src, uint32 le`

```c
int arkrtos_fdt_load(void *dst, uint32 cap, const void *src, uint32 len);
```

**把 blob 复制进调用方 RAM 再解析——动态装载的落地形态。**
- `dst`：目标缓冲区（4 字节对齐，容量 >= len）
- `cap`：目标缓冲区字节数；len > cap 直接拒绝，不是截断
失败时**保持上一棵树可用**：解析是事务性的，坏 blob 只换来一个
错误码，不会让这台机器"突然一个设备都没有"。
**返回**：ARKRTOS_FDT_OK 或负的错误码（ERR_ARG 含容量不足）

### `int arkrtos_fdt_node_by_path(const char *path, arkrtos_fdt_node_t *out`

```c
int arkrtos_fdt_node_by_path(const char *path, arkrtos_fdt_node_t *out);
```

**按绝对路径取节点（"/soc/serial@1fe001e0"；"/" 是根节点）。**

### `int arkrtos_fdt_alias(const char *name, char *buf, uint32 cap);`

```c
int arkrtos_fdt_alias(const char *name, char *buf, uint32 cap);
```

**/aliases/<name> 指向的路径，拷进 buf（含 NUL）。**

### `const char *arkrtos_fdt_stdout_path(void);`

```c
const char *arkrtos_fdt_stdout_path(void);
```

**/chosen/stdout-path 的原始字符串；没有这个节点或属性就是 0。**

### `const void *arkrtos_fdt_stdout_raw(uint32 *len);`

```c
const void *arkrtos_fdt_stdout_raw(uint32 *len);
```

**/chosen/stdout-path 的原始字节与长度（可能是字符串，也可能是句柄）。**

### `int arkrtos_fdt_node_by_phandle(uint32 ph, arkrtos_fdt_node_t *out);`

```c
int arkrtos_fdt_node_by_phandle(uint32 ph, arkrtos_fdt_node_t *out);
```

**按 phandle 取节点（phandle / linux,phandle 两种属性都认）。**

### `int arkrtos_fdt_path_of_phandle(uint32 ph, char *buf, uint32 cap);`

```c
int arkrtos_fdt_path_of_phandle(uint32 ph, char *buf, uint32 cap);
```

**把一个 phandle 还原成绝对路径，拷进 buf（含 NUL）。**

### `typedef struct {`

```c
typedef struct {
```

**stdout-path 的解析结果（路径 + 选项）。**

### `int arkrtos_fdt_stdout_resolve(arkrtos_fdt_console_t *out);`

```c
int arkrtos_fdt_stdout_resolve(arkrtos_fdt_console_t *out);
```

**解析 /chosen/stdout-path（"serial0:115200n8" 或绝对路径形式）。**
**返回**：OK；ERR_NOT_INIT / ERR_NOT_FOUND（别名/路径不存在）/
ERR_PATH（选项写法不认识——不猜一个默认波特率）

## kernelsrc/include/arkrtos_fdt_console.h

**把 /chosen/stdout-path 变成"控制台绑到哪个设备"的判断**
设备树里说"控制台是这个设备"的字段是 /chosen/stdout-path。读了
它不等于消费它：消费的意思是拿它去决定控制台绑到哪儿，并且在不
一致时**明确拒绝**——把 DTS 与板级常量对不上的事静默吞掉，等于

### `typedef struct {`

```c
typedef struct {
```

**板级期望：控制台应该是什么。字段为 0/NULL 表示"这一项不检查"。**

### `typedef struct {`

```c
typedef struct {
```

**树里读出来、并与板级核对过的结果。**

### `int arkrtos_console_from_fdt(const arkrtos_console_expect_t *expect, a`

```c
int arkrtos_console_from_fdt(const arkrtos_console_expect_t *expect, arkrtos_console_bind_t *out);
```

**解析 /chosen/stdout-path 并与板级期望核对。**
- `expect`：期望（可为 0，表示只解析不核对）
- `out`：解析结果，失败时也尽量填（便于把"读到了什么"打出来）
**返回**：ARKRTOS_CONSOLE_OK 或上面某个负码
> 说明：只读：不改变控制台，也不碰硬件。

### `const char *arkrtos_console_reason(int rc);`

```c
const char *arkrtos_console_reason(int rc);
```

**原因码的稳定短名（用于日志），未知码返回 "?"。**

## kernelsrc/include/arkrtos_fdt_overlay.h

**最小子集的 dtb overlay：把一段 fragment 合并进一棵树，产出新的 blob**
设备树的 overlay 在 Linux 上是一族语法：target-path / target 句柄、
__overlay__ 容器、__fixups__ / __symbols__ 两段标签解析、加上
"删属性/删节点"。**这里只做其中一支，并且明确拒绝其余部分**：

### `int arkrtos_fdt_overlay(void *dst, uint32 cap, const void *base, uint3`

```c
int arkrtos_fdt_overlay(void *dst, uint32 cap, const void *base, uint32 base_len, const void *frag, uint32 frag_len, uint32 *out_len);
```

**把 fragment 合并进 base，写出一个新的 flattened blob。**
- `dst`：输出缓冲区（4 字节对齐，容量 cap）
- `cap`：输出缓冲区字节数
- `base`：基树 blob（含 magic 的完整 dtb）
- `base_len`：基树字节数
- `frag`：fragment blob（同上）
- `frag_len`：fragment 字节数
- `out_len`：成功时写入新 blob 的字节数（含 header）
**返回**：ARKRTOS_FDT_OK / -1..-10（基树或 fragment 本身不合法）/
-11..-15（overlay 语义不支持，见上面的错误码）

### `const char *arkrtos_fdt_overlay_reason(int rc);`

```c
const char *arkrtos_fdt_overlay_reason(int rc);
```

**错误码的文字解释（只用于日志，不参与判定）。**

### `const void *arkrtos_board_fdt_overlay_demo(uint32 *size);`

```c
const void *arkrtos_board_fdt_overlay_demo(uint32 *size);
```

**板级提供的 demo fragment（`fdt overlay` 命令拿它做端到端演示）**
- `size`：输出 fragment 的字节数（成功时写入）
**返回**：fragment blob 首地址；0 表示这个板子没有编进 demo fragment
内核的 shell 只 include 内核头，不 include 板头（port 层刻意把
板级头挡在核心源码之外），所以调用点自己看不到这个函数。这里
给出声明，与 arkrtos_board_shell_register() 属同一类「板级契约」：
ARKRTOS_USE_FDT_OVERLAY == 1 的板子必须提供该符号，否则链接期
就会失败——而不是在调用点靠隐式 int 声明把指针截成 32 位。
实现见 board/qemu_loongarch64/arkrtos_fdt_overlay_blob.c。

## kernelsrc/include/arkrtos_fdt_res.h

**把设备树当**驱动配置源**用：定时器与计数时基的口径核对**
这一层回答的问题是「内核按什么频率在跑定时器」，而这个数字有两个
可能的来源：
1) 板级常量（编译进 port 的 ARKRTOS_PORT_TIMER_HZ 等）；

### `typedef struct {`

```c
typedef struct {
```

**板级期望。字段为 0 表示"这一项不检查"。**

### `typedef struct {`

```c
typedef struct {
```

**树里读出来的资源。has_* 区分「没写」与「值为 0」。**

### `int arkrtos_fdt_res_check(const arkrtos_fdt_res_expect_t *expect, arkr`

```c
int arkrtos_fdt_res_check(const arkrtos_fdt_res_expect_t *expect, arkrtos_fdt_res_t *out);
```

**读取并核对定时器 / 时基资源。**
- `expect`：期望（不可为 0；字段置 0 表示不检查那一项）
- `out`：读到的值（失败时也尽量填满，便于打印）
**返回**：ARKRTOS_RES_OK 或上面某个负码
> 说明：只读。

### `const char *arkrtos_fdt_res_reason(int rc);`

```c
const char *arkrtos_fdt_res_reason(int rc);
```

**原因码的稳定短名（用于日志），未知码返回 "?"。**

## kernelsrc/include/arkrtos_fi.h

**Fault injection and tamper watch (SEC-G16, the software-reachable half)**
IEC 61508 的故障注入问的是「诊断项声称能发现的那类失效，注入进去
之后真的被发现了吗」。没有这一步，诊断覆盖率只是一张清单。本模块
给两件东西，各自的能力边界写死在下面：

### `#define ARKRTOS_FI_DEFAULT_BUDGET   (1u)`

```c
#define ARKRTOS_FI_DEFAULT_BUDGET   (1u)
```

**arm 时预算传 0 表示用这个默认值（1 次）**

### `#define ARKRTOS_FI_WATCH_MAX        (4u)`

```c
#define ARKRTOS_FI_WATCH_MAX        (4u)
```

**篡改监视同时能登记的段数**

### `#define ARKRTOS_FI_SELFTEST_WATCH   (1u << 3) #define ARKRTOS_FI_SELFT`

```c
#define ARKRTOS_FI_SELFTEST_WATCH   (1u << 3) #define ARKRTOS_FI_SELFTEST_ALL     (ARKRTOS_FI_KIND_ALL | ARKRTOS_FI_SELFTEST_WATCH)
```

**自检返回值：三个注入点之外，篡改监视那一条也过了**

### `typedef struct {`

```c
typedef struct {
```

**单个注入点的读数**

### `typedef struct {`

```c
typedef struct {
```

**一段篡改监视的读数**

### `int32 arkrtos_fi_arm(uint32 kind, uint32 budget);`

```c
int32 arkrtos_fi_arm(uint32 kind, uint32 budget);
```

**给一个注入点武装预算。**
- `kind`：ARKRTOS_FI_KIND_xxx；一次只能一个位（用 ALL 逐个武装）。
- `budget`：注入几次；0 表示 ARKRTOS_FI_DEFAULT_BUDGET。
**返回**：ARKRTOS_FI_OK / ARKRTOS_FI_ERR_PARAM

### `int32 arkrtos_fi_disarm(uint32 kind);`

```c
int32 arkrtos_fi_disarm(uint32 kind);
```

**撤防（预算清零）。已注入的次数保留在 fired 里。**
- `kind`：ARKRTOS_FI_KIND_xxx，或 ARKRTOS_FI_KIND_ALL 表示全部撤防并清计数。
**返回**：ARKRTOS_FI_OK / ARKRTOS_FI_ERR_PARAM

### `uint32 arkrtos_fi_armed(uint32 kind);`

```c
uint32 arkrtos_fi_armed(uint32 kind);
```

**剩余预算（0 = 没武装）**

### `uint32 arkrtos_fi_fired(uint32 kind);`

```c
uint32 arkrtos_fi_fired(uint32 kind);
```

**累计注入次数**

### `int32 arkrtos_fi_stat(uint32 kind, arkrtos_fi_slot_t *out);`

```c
int32 arkrtos_fi_stat(uint32 kind, arkrtos_fi_slot_t *out);
```

**读一个注入点的完整读数（含 last_tick）。**
**返回**：ARKRTOS_FI_OK / ARKRTOS_FI_ERR_PARAM（kind 不是单个位或 out 为空）

### `uint32 arkrtos_fi_inject(uint32 kind);`

```c
uint32 arkrtos_fi_inject(uint32 kind);
```

**注入点的实现侧入口：返回 1 表示「这一次按失败处理」。**
只在 hook 站点调用。武装且预算未用完时返回 1 并扣减预算；
预算用满的那一次之后自动撤防，之后恒返回 0。

### `uint32 arkrtos_fi_selftest(void);`

```c
uint32 arkrtos_fi_selftest(void);
```

**框架自检：三个注入点各走一遍「武装 → 注入 → 预算用满 → 自动撤防」，**
再用模块私有的静态缓冲走一遍「登记 → 改一个字节 → 检出 → 还原」。
**返回**：通过的位掩码（期望 ARKRTOS_FI_SELFTEST_ALL）。结束时注入点全部
撤防、临时监视段被摘掉，但 fired 计数与检出的日志/审计会留下 ——
这就是它想留下的证据。
> 说明：篡改监视那一条用 index 0，会覆盖调用方在 0 号槽登记的段。

### `int32 arkrtos_fi_watch(uint32 index, uint32 addr, uint32 len);`

```c
int32 arkrtos_fi_watch(uint32 index, uint32 addr, uint32 len);
```

**登记一段要监视的内存，并把当前内容记为基线。**
- `index`：0 .. ARKRTOS_FI_WATCH_MAX-1
- `addr`：起始地址（非 0）
- `len`：长度（非 0，addr+len 不得回绕）
**返回**：ARKRTOS_FI_OK / ARKRTOS_FI_ERR_PARAM

### `int32 arkrtos_fi_scan(uint32 index);`

```c
int32 arkrtos_fi_scan(uint32 index);
```

**重新算一段的 crc32 并与基线比。不符时 hits++、写审计。**
**返回**：0 = 与基线一致；1 = 检出改动；-1 = 参数错 / 该段没登记。

### `int32 arkrtos_fi_scan_all(void);`

```c
int32 arkrtos_fi_scan_all(void);
```

**扫全部已登记的段，返回检出改动的段数（0/1 以外说明不止一段）。**

### `int32 arkrtos_fi_watch_stat(uint32 index, arkrtos_fi_watch_t *out);`

```c
int32 arkrtos_fi_watch_stat(uint32 index, arkrtos_fi_watch_t *out);
```

**读一段监视的读数。**
**返回**：ARKRTOS_FI_OK / ARKRTOS_FI_ERR_PARAM

### `void arkrtos_fi_module_init(void);`

```c
void arkrtos_fi_module_init(void);
```

**清掉所有注入点与监视段（开机调用；`fi clear` 也走这里）。**

## kernelsrc/include/arkrtos_flashapp.h

**阶段 3c：把 arkc 产物烧进**片内 Flash**，并由内核引导器跳转执行**
与 app run（L1 固定窗口，arkrtos_apprun.h）的差别只有一句话：
- app run 跑的是**读进 RAM 的文件**：代码从 /tmp 拷到 8 KB 代码窗，
掉电即失，每次跑都要重新读一遍。

### `int32 arkrtos_flashapp_write(const char *path, uint32 *p_len);`

```c
int32 arkrtos_flashapp_write(const char *path, uint32 *p_len);
```

**把文件系统里的一个 arkc 裸产物烧进片内 Flash 应用区**
- `path`：卷内绝对路径，如 "/tmp/f1.bin"
- `p_len`：非空时写回本次写入的负载长度（字节）
**返回**：0=已写入并校验通过；负值为 ARKRTOS_FLASHAPP_ERR_x /
ARKRTOS_LOADER_ERR_x / ARKRTOS_MINI_ERR_FS
顺序是「先整份读一遍验形状（长度/向量表/CRC）→ 擦整个区 →
分块读+写 → 写元数据 → 回读逐字节比对」。
先验后擦：一份明显不对的文件不该把已经能跑的那份擦掉。
**不回滚**：擦除一旦开始，失败就是「区里现在是空的」——这一点
在 shell 输出里明说，不做「假装失败没发生」的补偿。

### `int32 arkrtos_flashapp_erase(void);`

```c
int32 arkrtos_flashapp_erase(void);
```

**擦掉 Flash 应用区（连元数据一起）**
**返回**：0=成功；ARKRTOS_FLASHAPP_ERR_FLASH=底层失败

### `int32 arkrtos_flashapp_info(uint32 *p_len, uint32 *p_crc, uint32 *p_en`

```c
int32 arkrtos_flashapp_info(uint32 *p_len, uint32 *p_crc, uint32 *p_entry);
```

**查 Flash 应用区里有没有一份有效产物**
- `p_len`：非空时写回负载长度
- `p_crc`：非空时写回负载 CRC32
- `p_entry`：非空时写回入口地址（向量表 +4，已带 Thumb 位）
**返回**：0=有效；ARKRTOS_FLASHAPP_ERR_META=没有（未烧 / 已擦 / 元数据坏）
只读元数据与向量表，不校验 CRC（CRC 要整份扫一遍，那是 write 的事）。
「有效」的定义是三条：元数据魔数+版本对、长度在 [8, MAX]、向量表
SP 等于 RAM 窗口顶。入口是否在区内由调用方（run）再核一次。

### `int32 arkrtos_flashapp_run(uint32 *task_out);`

```c
int32 arkrtos_flashapp_run(uint32 *task_out);
```

**把 Flash 里的产物跳起来（起任务，从 Flash 直接取指）**
- `task_out`：非空时写回本次起跑的任务号（必须在 activate 之前带出去）
**返回**：0=已启动；负值为 ARKRTOS_FLASHAPP_ERR_x / ARKRTOS_LOADER_ERR_x
顺序与 app run 一致：判并发 → 借窗 → 校验元数据与向量表 →
起任务（非特权、MPU 两窗口）→ 激活。
代码窗口记成 Flash 应用区（只读可执行），RAM 窗口记成借到的
数据块；任务退出时由 arkrtos_flashapp_on_task_exit() 还窗。

### `uint32 arkrtos_flashapp_task_id(void);`

```c
uint32 arkrtos_flashapp_task_id(void);
```

**当前在跑的 Flash 产物任务号；0 = 没有**

### `int32 arkrtos_flashapp_on_task_exit(uint32 task_id);`

```c
int32 arkrtos_flashapp_on_task_exit(uint32 task_id);
```

**主任务退出时的回收钩子（由 arkrtos_task.c 的任务退出路径调用）**

### `const char *arkrtos_flashapp_error_name(int32 rc);`

```c
const char *arkrtos_flashapp_error_name(int32 rc);
```

**错误码的可读名字（只覆盖本路径独有的，其余交调用方）**

## kernelsrc/include/arkrtos_fs.h

**Ark RTOS file system facade - littlefs over a registered block device**
One volume at a time, mounted explicitly. That is a deliberate
limit, not an oversight: the kernel has one caller (the shell today,
an SVC handler later) and a single mount point keeps the RAM cost

### `#ifndef ARKRTOS_FS_PATH_MAX #define ARKRTOS_FS_PATH_MAX   (64u) #endif`

```c
#ifndef ARKRTOS_FS_PATH_MAX #define ARKRTOS_FS_PATH_MAX   (64u) #endif
```

Longest path accepted, including the leading '/' and the terminator.
T134：板级头可以定义本宏（QEMU LA64 取 256）；未定义时仍是 64。

### `#define ARKRTOS_FS_CACHE_SIZE (256u)`

```c
#define ARKRTOS_FS_CACHE_SIZE (256u)
```

Bytes buffered for metadata/reads and for one open file

### `int32 arkrtos_fs_mount(const char *dev, uint32 offset, uint32 size);`

```c
int32 arkrtos_fs_mount(const char *dev, uint32 offset, uint32 size);
```

**Mount the volume described by (dev, offset, size).**
- `dev`：name of a registered block device, e.g. "nor0"
- `offset`：byte offset of the volume inside that device
- `size`：volume length in bytes; 0 = to the end of the device
**返回**：0 on success, -1 on failure (not mounted, nothing in flash, or a
block device that does not exist / is not up)
> 说明：Mounting does NOT format. An unformatted volume fails here, which is
the honest answer - use arkrtos_fs_format() first, on purpose.

### `int32 arkrtos_fs_mount_default(void);`

```c
int32 arkrtos_fs_mount_default(void);
```

**Mount the board's default volume.**
"Where that volume is" belongs to the layout layer, so this module
asks arkrtos_layout_default_volume() for the
(device, offset, size) triple and never includes the partition
header itself. A board with no volume configured
(ARKRTOS_FS_SIZE == 0) answers -1 with last_error = -1003
(ARKRTOS_FS_ERR_NO_VOLUME), which is deliberately different from
the -1001 a volume that does not fit its device returns: "this
board has no file system" and "the volume is misconfigured" are
different problems and must not share a number.

### `int32 arkrtos_fs_unmount(void);`

```c
int32 arkrtos_fs_unmount(void);
```

**Drop the mount. Safe to call when nothing is mounted.**

### `uint8 arkrtos_fs_mounted(void);`

```c
uint8 arkrtos_fs_mounted(void);
```

**1 while a volume is mounted**

### `int32 arkrtos_fs_format(const char *dev, uint32 offset, uint32 size);`

```c
int32 arkrtos_fs_format(const char *dev, uint32 offset, uint32 size);
```

**Erase and create an empty file system on the volume.**
> 说明：Destructive: everything on the volume is lost. Works on a volume that
is not mounted yet, and mounts it on success.

### `int32 arkrtos_fs_stat(uint32 *total, uint32 *used);`

```c
int32 arkrtos_fs_stat(uint32 *total, uint32 *used);
```

**Total and used bytes of the mounted volume (used = blocks in use)**

### `int32 arkrtos_fs_stat_path(const char *path, uint32 *size, uint32 *is_`

```c
int32 arkrtos_fs_stat_path(const char *path, uint32 *size, uint32 *is_dir);
```

**Size and type of one entry (file or directory).**
- `path`：absolute path inside the mounted volume
- `size`：receives the size in bytes, 0 for a directory (may be NULL)
- `is_dir`：receives 1 for a directory, 0 for a file (may be NULL)
**返回**：0 on success, -1 on failure (nothing mounted, bad path, not found)

### `int32 arkrtos_fs_stat_meta(const char *path, uint32 *perm, uint32 *mti`

```c
int32 arkrtos_fs_stat_meta(const char *path, uint32 *perm, uint32 *mtime);
```

**Permission bits and mtime of one entry (littlefs custom attribute).**
- `path`：absolute path inside the volume
- `perm`：receives the ARK_S_PERM permission bits (mode & 0x0FFF); may
be NULL.  An entry without a stored attribute reports the
defaults (0644 file / 0755 directory) the mount policy uses.
- `mtime`：receives the stored modification time in seconds; may be
NULL.  Absent attribute reports 0 ("the volume keeps no
time" for this entry), not 1970-01-01.
**返回**：0 on success, -1 on failure (nothing mounted, bad path, not found)

### `int32 arkrtos_fs_chmod(const char *path, uint32 perm);`

```c
int32 arkrtos_fs_chmod(const char *path, uint32 perm);
```

**Replace the permission bits of one entry, keeping its mtime.**
- `perm`：only the low 12 bits (ARK_S_PERM) are stored; the type bits
are implied by the entry itself.  The bits are reported by
stat/readdir; they are not enforced (no permission model).
**返回**：0 on success, -1 on failure; arkrtos_fs_last_error() has the cause

### `int32 arkrtos_fs_utimes(const char *path, uint32 mtime_sec);`

```c
int32 arkrtos_fs_utimes(const char *path, uint32 mtime_sec);
```

**Replace the stored modification time of one entry (seconds),**
keeping its permission bits.
**返回**：0 on success, -1 on failure; arkrtos_fs_last_error() has the cause

### `int32 arkrtos_fs_truncate(const char *path, uint32 size);`

```c
int32 arkrtos_fs_truncate(const char *path, uint32 size);
```

**Set the length of one file, leaving its content alone up to @p size.**
Shrinking drops the tail, growing fills the new bytes with zeros
(POSIX truncate). The file must already exist: this call never
creates one. Resizing *this* file underneath an open stream on the
same path is the half-true state the facade does not hand out, so
that case is refused with ARKRTOS_FS_ERR_BUSY. Other files are
independent: a stream on /a does not block truncating /b.
**返回**：0 on success, -1 on failure (nothing mounted, bad path, not found,
or this same file is being streamed); arkrtos_fs_last_error()
has the reason.

### `int32 arkrtos_fs_read_file(const char *path, uint8 *buf, uint32 max, u`

```c
int32 arkrtos_fs_read_file(const char *path, uint8 *buf, uint32 max, uint32 *out_len);
```

**Read at most max bytes; *out_len gets the real length**

### `int32 arkrtos_fs_open_read(const char *path);`

```c
int32 arkrtos_fs_open_read(const char *path);
```

**Open one file for chunked (streaming) reading.**
A 20 KiB image does not fit a fixed scratch buffer, so the file
stays open across calls and the caller drives it. One-shot access
and streaming use *separate* file caches, so a stream on /a never
makes a read or write of /b fail. What does refuse is a whole-file
replacement / resize / remove / rename of the *same* path while it
is streamed: that is ARKRTOS_FS_ERR_BUSY.
**返回**：0 on success, -1 on failure (nothing mounted, bad path, not found,
a directory, or another stream already open)

### `int32 arkrtos_fs_read_next(uint8 *buf, uint32 max);`

```c
int32 arkrtos_fs_read_next(uint8 *buf, uint32 max);
```

**Read the next chunk of the open read stream.**
- `buf`：destination, at least max bytes
- `max`：largest chunk to ask for
**返回**：bytes read (1..max), 0 at end of file, -1 on failure
> 说明：0 means "the file ended", never "nothing right now": the call is
synchronous, so a caller loop may stop on it.

### `int32 arkrtos_fs_close_read(void);`

```c
int32 arkrtos_fs_close_read(void);
```

**Close the read stream. Closing when none is open is not an error.**

### `int32 arkrtos_fs_open_write(const char *path);`

```c
int32 arkrtos_fs_open_write(const char *path);
```

**Open one file for chunked writing (creates or truncates).**
**返回**：0 on success, -1 on failure; the rules of arkrtos_fs_open_read apply

### `int32 arkrtos_fs_write_next(const uint8 *buf, uint32 len);`

```c
int32 arkrtos_fs_write_next(const uint8 *buf, uint32 len);
```

**Append one chunk to the open write stream. @return 0 on success**

### `int32 arkrtos_fs_close_write(void);`

```c
int32 arkrtos_fs_close_write(void);
```

**Close the write stream, which is what commits the file.**
**返回**：0 on success, -1 on failure (littlefs reports the reason); closing
when none is open is not an error

### `int32 arkrtos_fs_remove(const char *path);`

```c
int32 arkrtos_fs_remove(const char *path);
```

**Remove a file. @return 0 on success, -1 (not found / is a dir)**

### `int32 arkrtos_fs_mkdir(const char *path);`

```c
int32 arkrtos_fs_mkdir(const char *path);
```

**Create a directory. @return 0 on success, -1 (exists / bad path)**

### `typedef int (*arkrtos_fs_list_cb_t)(const char *name, uint32 size, uin`

```c
typedef int (*arkrtos_fs_list_cb_t)(const char *name, uint32 size, uint8 is_dir, void *arg);
```

**Callback for arkrtos_fs_list(); returns 0 to continue, -1 to stop**

### `int32 arkrtos_fs_list(const char *dir, arkrtos_fs_list_cb_t cb, void *`

```c
int32 arkrtos_fs_list(const char *dir, arkrtos_fs_list_cb_t cb, void *arg);
```

**List one directory ("/" for the root)**

### `int32 arkrtos_fs_read_at(const char *path, uint8 *buf, uint32 len, uin`

```c
int32 arkrtos_fs_read_at(const char *path, uint8 *buf, uint32 len, uint32 off, uint32 *out_len);
```

**Read len bytes starting at byte offset off (random access read).**
A partial read at end of file returns fewer bytes than len, with that
number in *out_len - never an error.

### `int32 arkrtos_fs_write_at(const char *path, const uint8 *buf, uint32 l`

```c
int32 arkrtos_fs_write_at(const char *path, const uint8 *buf, uint32 len, uint32 off);
```

**Write len bytes at byte offset off (random access write).**
The file is created when missing and extended when off+len runs
past the end; bytes outside [off, off+len) are left alone, which
is the difference from arkrtos_fs_write_file() (that one replaces
the whole file). This is what a ring buffer on the volume needs:
one 32-byte record per event instead of rewriting the ring.
A partial failure is a failure - the caller cannot tell how much
landed, so it must not treat a non-zero return as "mostly ok".

### `int32 arkrtos_fs_rename(const char *old_path, const char *new_path);`

```c
int32 arkrtos_fs_rename(const char *old_path, const char *new_path);
```

**Move/rename one entry. Both paths are inside the volume.**

### `int32 arkrtos_fs_list_names(const char *dir, char *out, uint32 out_siz`

```c
int32 arkrtos_fs_list_names(const char *dir, char *out, uint32 out_size, uint32 *count);
```

**Copy the names of one directory into a caller buffer, one per line.**
Only complete entries are copied: when the buffer runs out, the last
partial name is dropped and *count counts what actually fits, so the
caller can tell a full listing from a truncated one.

### `int32 arkrtos_fs_volume(const char **dev, uint32 *offset, uint32 *size`

```c
int32 arkrtos_fs_volume(const char **dev, uint32 *offset, uint32 *size);
```

**Geometry of the volume that is mounted, so a caller can check a**
request against it instead of silently reusing whatever is up.
- `dev/offset/size`：receive the values the mount actually used; a
requested size of 0 is already resolved to "to the end of the device".
**返回**：0 while a volume is mounted, -1 when there is nothing to report.

### `int32 arkrtos_fs_last_error(void);`

```c
int32 arkrtos_fs_last_error(void);
```

**Error of the last failed call on *this* core (0 when none)**
Whatever littlefs returned is passed through unchanged; failures
raised by this facade itself use codes <= -1000 (ARKRTOS_FS_ERR_*).
Print the number, and arkrtos_fs_error_name() adds the symbol.
The slot is per core: on an SMP build another core's failure does
not overwrite the reason this core just observed.

### `uint8 arkrtos_fs_last_is_noent(void);`

```c
uint8 arkrtos_fs_last_is_noent(void);
```

**1 = the last call failed only because the entry does not exist**
"No such entry" is a normal answer, not a fault: a caller that has
to choose between opening and creating (the VFS bridge does) must
be able to tell it apart from a real I/O failure.  It is a separate
predicate instead of "stat failures leave last_error alone",
because clearing the recorded cause would erase the one number an
operator is told to look at.
**返回**：1 when arkrtos_fs_last_error() is LFS_ERR_NOENT, 0 otherwise.

### `uint8 arkrtos_fs_last_is_nospc(void);`

```c
uint8 arkrtos_fs_last_is_nospc(void);
```

**1 = the last call failed only because the backend is out of space**
Resizing a file is the one call where "too big" is a normal answer
a caller can act on (it may retry smaller). littlefs reports it as
LFS_ERR_NOSPC, and this predicate is the single place that number
is turned into a decision, so no other file has to know it.
**返回**：1 when arkrtos_fs_last_error() is LFS_ERR_NOSPC, 0 otherwise.

### `uint8 arkrtos_fs_err_is_unformatted(int32 lfs_err);`

```c
uint8 arkrtos_fs_err_is_unformatted(int32 lfs_err);
```

**1 = this error number means "there is no littlefs volume here"**
A mount over blank NOR, over another file system, or over a volume
whose superblock is damaged returns LFS_ERR_CORRUPT (or INVAL) -
littlefs never formats on its own, and neither does this layer.
The predicate exists so a caller can print the *next step*
("format it on purpose") instead of guessing a cause from the
number.  It is a diagnosis of the failure, never a licence to
write: nothing in this file formats except arkrtos_fs_format().
**返回**：1 when lfs_err is LFS_ERR_CORRUPT or LFS_ERR_INVAL, 0 otherwise.

### `const char *arkrtos_fs_error_name(int32 lfs_err);`

```c
const char *arkrtos_fs_error_name(int32 lfs_err);
```

**Human readable name of an error code, for reports.**
Callers must print the number the file system returned, not a
guessed cause; this only adds the short symbol on top of it.

## kernelsrc/include/arkrtos_gdbstub.h

**GDB 远程串行协议（RSP）目标侧代理 —— 只做「看」，不做「停」（默认关）**
这份代理回答的是「目标里现在是什么」，不是「让目标停下来单步」。
它实现 RSP 的帧格式（`$body#cs`、校验和、ack/无 ack 模式、二进制
转义）与一组**只读为主**的包，让一台标准 gdb 能连上来做现场勘验：

### `typedef struct {`

```c
typedef struct {
```

**计数（只增不减，reset 时才清零）**

### `typedef struct {`

```c
typedef struct {
```

**板级钩子。除 mem_* 外都可以留空（留空即回 E01/空包）**

### `int32 (*byte_get)(uint8 *b);`

```c
int32 (*byte_get)(uint8 *b);
```

取一个字节：1 = 取到，0 = 暂时没有，<0 = 传输错误

### `void  (*byte_put)(uint8 b);`

```c
void  (*byte_put)(uint8 b);
```

发一个字节（无缓冲，调用者即把整包按序写出）

### `int32 (*mem_read)(uint32 addr, uint8 *buf, uint32 len);`

```c
int32 (*mem_read)(uint32 addr, uint8 *buf, uint32 len);
```

读内存：0 = 成功，<0 = 拒绝（不在可访问区间等）

### `int32 (*mem_write)(uint32 addr, const uint8 *buf, uint32 len);`

```c
int32 (*mem_write)(uint32 addr, const uint8 *buf, uint32 len);
```

写内存：0 = 成功，<0 = 拒绝

### `int32 (*reg_read)(uint32 idx, uint32 *val);`

```c
int32 (*reg_read)(uint32 idx, uint32 *val);
```

读第 idx 个寄存器（4 字节值）：0 = 成功，<0 = 拒绝

### `int32 (*reg_write)(uint32 idx, uint32 val);`

```c
int32 (*reg_write)(uint32 idx, uint32 val);
```

写第 idx 个寄存器：0 = 成功，<0 = 拒绝

### `uint32 (*reg_count)(void);`

```c
uint32 (*reg_count)(void);
```

寄存器个数（0 = 本板不给寄存器）

### `int32 (*monitor)(const char *cmd, uint32 len, uint8 *out, uint32 cap);`

```c
int32 (*monitor)(const char *cmd, uint32 len, uint8 *out, uint32 cap);
```

监视命令：把文本写进 out（cap 字节），返回写入长度；<0 = 不支持

### `int32 arkrtos_gdbstub_init(const arkrtos_gdbstub_ops_t *ops);`

```c
int32 arkrtos_gdbstub_init(const arkrtos_gdbstub_ops_t *ops);
```

**装上钩子并复位状态机**
- `ops`：钩子表（调用方保证生命周期长于本模块；至少 byte_put 非空）
**返回**：0 成功，-1 参数错（ops 为空或 byte_put 为空）

### `void arkrtos_gdbstub_reset(void);`

```c
void arkrtos_gdbstub_reset(void);
```

**清空状态机与计数（init 内部会调一次；用例也用它复位）**

### `int32 arkrtos_gdbstub_feed(const uint8 *buf, uint32 len);`

```c
int32 arkrtos_gdbstub_feed(const uint8 *buf, uint32 len);
```

**喂入一段字节（宿主用例、自检与"已经在手上"的传输都走这条）**
**返回**：消耗的字节数（正常等于 len），-1 = 未 init

### `int32 arkrtos_gdbstub_poll(uint32 max_bytes);`

```c
int32 arkrtos_gdbstub_poll(uint32 max_bytes);
```

**从 byte_get 拉最多 max_bytes 个字节并处理（板级主循环/调试任务用）**
**返回**：实际处理的字节数（>= 0），-1 = 未 init 或 byte_get 为空

### `const arkrtos_gdbstub_stat_t *arkrtos_gdbstub_stat(void);`

```c
const arkrtos_gdbstub_stat_t *arkrtos_gdbstub_stat(void);
```

**只读计数表**

## kernelsrc/include/arkrtos_guard.h

**Watchdog gating and the per-slot heartbeat contract**
Two different jobs share one file because they are one decision:
"is the system still making the progress we expect, and if not,
should the hardware put an end to it?"

### `#define ARKRTOS_GUARD_OK          (0u) #define ARKRTOS_GUARD_BAD_AUDIT`

```c
#define ARKRTOS_GUARD_OK          (0u) #define ARKRTOS_GUARD_BAD_AUDIT   (1u << 0)   /* a structure failed the self-audit */ #define ARKRTOS_GUARD_BAD_BEAT    (1u << 1)   /* a declared heartbeat window lapsed */
```

**Verdict bits (ARKRTOS_GUARD_OK means "nothing known to be wrong")**

### `#define ARKRTOS_GUARD_MIN_PERIOD_MS   (100u)`

```c
#define ARKRTOS_GUARD_MIN_PERIOD_MS   (100u)
```

**Shortest contract the kernel can actually check (equal to the**
service period: a window shorter than the sampling interval could
not be judged, and pretending to judge it would be a false verdict).

### `typedef struct {`

```c
typedef struct {
```

**One entry of the per-task heartbeat table, as reported to callers**

### `typedef struct {`

```c
typedef struct {
```

**Module-level status, for the shell and for a boot report**

### `void arkrtos_guard_init(void);`

```c
void arkrtos_guard_init(void);
```

**Bring up the watchdog (when the board asks for it) and clear the**
heartbeat table. Called once, after the partition table is populated.

### `void arkrtos_guard_tick(void);`

```c
void arkrtos_guard_tick(void);
```

**Per-tick bookkeeping: records the running task, and every service**
period re-evaluates the contract and decides whether to feed.
> 说明：Called from the tick handler; does no I/O and no allocation.

### `void arkrtos_guard_svc(int32 task_id);`

```c
void arkrtos_guard_svc(int32 task_id);
```

**Record free evidence: this task called into the kernel.**
- `task_id`：1-based task id; values <= 0 (idle/kernel) are ignored.

### `int32 arkrtos_guard_beat(int32 task_id, uint32 period_ms);`

```c
int32 arkrtos_guard_beat(int32 task_id, uint32 period_ms);
```

**Record an explicit heartbeat, and optionally declare/replace the**
period the caller promises to keep.
- `task_id`：1-based task id; <= 0 is rejected.
- `period_ms`：0 = withdraw the contract; otherwise >= ARKRTOS_GUARD_MIN_PERIOD_MS.
**返回**：0 on success, -1 when the task id or the period cannot be accepted.

### `void arkrtos_guard_status(arkrtos_guard_status_t *p_out);`

```c
void arkrtos_guard_status(arkrtos_guard_status_t *p_out);
```

**Fill in the module status.**

### `int32 arkrtos_guard_task_at(uint32 idx, arkrtos_guard_task_t *p_out);`

```c
int32 arkrtos_guard_task_at(uint32 idx, arkrtos_guard_task_t *p_out);
```

**Walk the heartbeat table.**
- `idx`：0-based table index.
- `p_out`：Receives the entry; task_id is 0 once the table is exhausted.
**返回**：0 on success, -1 when @p idx is past the end.

### `typedef struct {`

```c
typedef struct {
```

**Readable snapshot of one task's contract, for the hot-path judge.**
Same table as arkrtos_guard_task_at(), but addressed by task id and
without pulling in the slot / TCB lookup a report needs. Written for
the swap rollback judge, which runs inside the tick handler and must
not walk a table just to read four words.
- `task_id`：1-based task id; <= 0 or > ARKRTOS_TASK_MAX_NUM is rejected.
- `p_out`：Receives declared / period_ms / misses / state.
**返回**：0 on success, -1 on a bad id or a null output.

### `void arkrtos_guard_rebase(int32 task_id);`

```c
void arkrtos_guard_rebase(int32 task_id);
```

**Restart the contract window of a task without touching its period.**
A hot swap moves a task onto a new image at an SVC boundary: the old
heartbeat is no longer evidence about the new code, but the promise
(period_ms) still stands. Rebasing the beat stamp to "now" makes the
first window start at the moment the new entry began running, which
is the only instant the new image could have reported in.
A task with no contract is left alone (nothing to rebase).
- `task_id`：1-based task id; <= 0 or out of range is ignored.

### `uint32 arkrtos_guard_task_slots(void);`

```c
uint32 arkrtos_guard_task_slots(void);
```

**Number of entries the walk in arkrtos_guard_task_at() covers.**

## kernelsrc/include/arkrtos_hal.h

**Ark RTOS 硬件抽象层接口**
定义内核与硬件的完整解耦接口，分为四个层次：
1) CPU指令层 - CPU核心指令封装（WFI/ISB/DSB等）
2) 上下文层 - 任务上下文结构与栈帧初始化

### `void arkrtos_port_resume_task(unsigned long stack_ptr);`

```c
void arkrtos_port_resume_task(unsigned long stack_ptr);
```

**在异常处理程序内部直接恢复目标任务上下文并异常返回**
- `stack_ptr`：目标任务栈指针（指向其保存的 R4-R11[/EXC_RETURN]）
故障恢复等“已经处于异常处理程序中、不能依赖 PendSV”的场景专用：
Cortex-M 上 HardFault 优先级高于 PendSV，故障处理程序活动期间
PendSV 不会被服务，必须由本函数直接完成恢复 + 异常返回。
本函数不返回；stack_ptr 为 0 时调用方应自行停机，不要调用。

### `unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx);`

```c
unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx);
```

**读取系统调用上下文中的第 idx 个参数（0~3）**
- `p_exc_ctx`：系统调用入口传给内核的上下文指针
- `idx`：参数序号（0 对应 a0/r0）
**返回**：参数值
各架构的栈帧/trap 帧布局不同，由 port 层负责解析，
内核只通过本接口与上面的宏访问参数，不感知任何寄存器布局。

### `void   arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value);`

```c
void   arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value);
```

**写回系统调用返回值（第 0 个参数寄存器）**
- `p_exc_ctx`：系统调用上下文指针
- `value`：返回值

### `uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx);`

```c
uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx);
```

**本次异常是否是 Linux ABI 系统调用，是则返回它的系统调用号**
- `p_exc_ctx`：系统调用入口传给内核的上下文指针
**返回**：Linux 系统调用号；不是 Linux ABI 调用时返回 0xFFFFFFFF
两个 ABI 在同一颗核上用同一条陷入指令，只有号的位置不同：
- LoongArch：Ark 的号在 `syscall` 立即数里（非 0），Linux 用
`syscall 0` + $a7，因此「立即数为 0」是分界；
- RISC-V：两边都经 a7，只能按号段让位（0x10..0x22 归 Ark）。
- Cortex-M / LA32：恒返回 0xFFFFFFFF（没有 Linux ABI 载体）。
由 port 层判定，内核不感知任何寄存器布局。

### `void   arkrtos_port_svc_set_ret_signed(void *p_exc_ctx, int32 value);`

```c
void   arkrtos_port_svc_set_ret_signed(void *p_exc_ctx, int32 value);
```

**按 Linux 约定写回返回值（第 0 个参数寄存器，带符号扩展）**
- `p_exc_ctx`：系统调用上下文指针
- `value`：返回值；负值表示 -errno
与 arkrtos_port_svc_set_ret 的区别只有符号扩展：Linux 的错误
是负数，64 位下若只写低 32 位，程序会把 0x00000000FFFFFFEA
读成一个很大的正数。宁可让返回值正确，也不给看似成功的错答案。

### `unsigned long arkrtos_port_svc_user_reg(void *p_exc_ctx, uint32 id);`

```c
unsigned long arkrtos_port_svc_user_reg(void *p_exc_ctx, uint32 id);
```

**读取用户态 trap 帧里的一个寄存器（信号帧保存/恢复用）**
- `p_exc_ctx`：系统调用入口传给内核的上下文指针
- `id`：寄存器编号：0 = 返回地址（era / pc）、1 = 栈指针、
2 = 链接寄存器（ra / lr）、3 = 线程指针（tp）
**返回**：寄存器当前值；框架不认识该编号时返回 0
与 ARKRTOS_SVC_ARG 同一口径：寄存器布局只在 port 层解析，
内核只按语义编号取值。信号投递要在用户栈上铺一帧、把
「被打断的位置」原样存下来，这一对原语就是那条缝。

### `int32 arkrtos_port_svc_set_user_reg(void *p_exc_ctx, uint32 id, unsign`

```c
int32 arkrtos_port_svc_set_user_reg(void *p_exc_ctx, uint32 id, unsigned long value);
```

**写回用户态 trap 帧里的一个寄存器（信号投递/返回用）**
- `p_exc_ctx`：系统调用上下文指针
- `id`：寄存器编号，同 arkrtos_port_svc_user_reg
- `value`：新值
**返回**：0 = 已写入；-1 = 编号不可用或端口没有这个能力（一个字节都不动）
端口没有该能力时由 arkrtos_linux_abi.c 里的弱定义顶住，
信号相关的号一律回 -ENOSYS，不假装投递成功。

### `uint32 arkrtos_port_svc_frame_bytes(void);`

```c
uint32 arkrtos_port_svc_frame_bytes(void);
```

**trap 帧在内存里的字节数（信号快照用）**
**返回**：帧长；含 FPU 时是 528，LSX 档 1040，默认档 256
信号要「原样保存被打断的现场」，而现场不止四个寄存器：把
帧整块存进用户栈，返回时整块装回去，才不会被处理函数打断
一半的调用约定（$t0 一类的临时寄存器）害死。

### `unsigned long arkrtos_port_svc_frame_reserve(void *p_exc_ctx, uint32 b`

```c
unsigned long arkrtos_port_svc_frame_reserve(void *p_exc_ctx, uint32 bytes);
```

**在用户栈上给信号帧找一块**不和 trap 帧重叠**的地方**
- `p_exc_ctx`：系统调用上下文指针
- `bytes`：这一帧要多少字节（头 + 快照）
**返回**：帧基址（16 字节对齐）；栈不够放时返回 0
内核的 trap 帧就铺在用户 sp 下面 LA_FR_SIZE 字节处，这一块
是内核的、不是用户栈的「空闲区」。信号帧若从 sp 直接往下放
就会整块盖在 trap 帧上——实测症状是返回时 frame 里的 $t5 变成
了信号 magic，随后一条 ret 跳到 0x210（= 帧长 528）。所以
让端口算这个地址：帧长、对齐、保留区都只在端口里出现一次。

### `void arkrtos_port_svc_frame_export(void *p_exc_ctx, void *p_dst);`

```c
void arkrtos_port_svc_frame_export(void *p_exc_ctx, void *p_dst);
```

**把整份 trap 帧拷进内核缓冲（信号投递用）**
- `p_exc_ctx`：系统调用上下文指针
- `p_dst`：目标缓冲，至少 arkrtos_port_svc_frame_bytes() 字节
只做整块拷贝，不改帧。

### `int32 arkrtos_port_svc_frame_import(void *p_exc_ctx, const void *p_src`

```c
int32 arkrtos_port_svc_frame_import(void *p_exc_ctx, const void *p_src);
```

**把内核缓冲里的帧整块装回当前上下文（rt_sigreturn 用）**
- `p_exc_ctx`：系统调用上下文指针
- `p_src`：源缓冲，至少 arkrtos_port_svc_frame_bytes() 字节
**返回**：0 = 已装回；-1 = 端口没有这个能力
唯一被丢弃的字段是 PRMD 的特权级两位：特权级由当前上下文
决定，用户写在栈上的快照不许把它抬高（否则一个用户程序可以
自己铺一帧 PRMD=PLV0 再 sigreturn）。

### `int32  arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entr`

```c
int32  arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry, unsigned long sp, unsigned long tp);
```

**把当前任务的 trap 帧改写成「新镜像的第一条指令」（execve 的落地）**
- `p_exc_ctx`：当前系统调用的上下文指针
- `entry`：新入口（必须在 App 窗口内、4 字节对齐）
- `sp`：新用户栈指针（指向 argc）
- `tp`：新镜像的 TLS 块地址（0 = 这份镜像没有预置 TLS）
**返回**：0 = 帧已改写；-1 = 参数不可用（此时一个字节都不动）
这张帧就是 ertn 要恢复的那一张：改完之后内核直接返回用户态，
**不再回到旧镜像**。通用寄存器一律清零（Linux 在 execve 之后
不保留任何寄存器），PRMD 只留 PPLV、把 PIE 置 1。
port 没有「同任务换镜像」能力时（目前 RISC-V / Cortex-M / LA32），
由 arkrtos_linux_abi.c 里的弱定义顶住，execve 回 -ENOSYS。

### `int32  arkrtos_port_svc_restart(void *p_exc_ctx);`

```c
int32  arkrtos_port_svc_restart(void *p_exc_ctx);
```

**把当前系统调用「退回重放」（ERA 退回一条指令）**
- `p_exc_ctx`：系统调用上下文指针
**返回**：0 = 已退回，被唤醒后从用户态重新发起同一次调用；
-1 = 本 port 不支持（调用方必须改走非阻塞语义，不许假装睡过）
阻塞形态的 wait4 需要它：本内核在 SVC 处理程序里没有真正睡眠的
通路（置 WAIT + 请求切换，切换在异常出口结算，函数本身立刻返回），
所以「等子进程退出」只能做成「睡下 -> 被唤醒 -> 重放这条系统调用
-> 重新扫一遍」。这与 Linux 的可重启系统调用（ERESTARTSYS）是
同一手法：参数寄存器在帧里本来就没被改写，重放读到的就是同一组值。

### `int32  arkrtos_port_set_user_tls(unsigned long tls);`

```c
int32  arkrtos_port_set_user_tls(unsigned long tls);
```

**写用户态 TLS 指针（ARM 私有号 `__ARM_NR_set_tls`，0x0f0005）**
- `tls`：新的线程指针（写进 TPIDRURO / c13,c0,3）
**返回**：0 = 已写入；-1 = 本 port 不支持（调用方回 -ENOSYS）
ARM 没有 `arch_prctl`，TLS 指针只靠这一条私有调用建立。musl 的
`__init_tls` 与 pthread 的每线程 TCB 全指着它；没有实现就不能
把「支持 musl 动态二进制」这件事说出口。写入对当前任务生效，
任务切换时不保存 —— 与 Linux 的 TPIDRURO 语义一致（它是**线程**
状态，由用户态在切换后自己重建）。

### `void   arkrtos_port_user_cache_flush(unsigned long start, unsigned lon`

```c
void   arkrtos_port_user_cache_flush(unsigned long start, unsigned long end, unsigned long flags);
```

**刷用户态指令/数据 cache（ARM 私有号 `__ARM_NR_cacheflush`，0x0f0002）**
- `start`：起始地址（含）
- `end`：结束地址（不含）
- `flags`：0 = 只刷数据（clean+invalidate），其它值如实 -EINVAL
JIT 与「写了代码再执行」的程序靠它。ARMv7 的 I-cache 与 D-cache
不保证一致，不刷就会执行到旧指令。

### `uint32 arkrtos_port_enter_critical(void);`

```c
uint32 arkrtos_port_enter_critical(void);
```

**进入临界区（保存中断使能状态并关中断）**
**返回**：进入前的中断状态，必须原样传给 arkrtos_port_exit_critical
与 ARKRTOS_DISABLE_IRQ 的区别：本接口保存并恢复状态，
支持嵌套，且适配 RISC-V/LoongArch 等需要保存状态寄存器的架构。
新代码建议优先使用本接口。

### `void   arkrtos_port_exit_critical(uint32 state);`

```c
void   arkrtos_port_exit_critical(uint32 state);
```

**退出临界区（恢复此前保存的中断状态）**
- `state`：arkrtos_port_enter_critical 的返回值

### `uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,`

```c
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value);
```

**比较并交换（原子操作）**
- `p_addr`：目标地址（必须 4 字节对齐）
- `expect`：期望的当前值
- `new_value`：期望成立时写入的新值
**返回**：1=交换成功，0=当前值与 expect 不符（未修改）

### `uint32 arkrtos_port_cpu_id(void);`

```c
uint32 arkrtos_port_cpu_id(void);
```

**获取当前 CPU 编号（单核恒返回 0，多核返回硬件核号）**
**返回**：CPU 编号

### `void   arkrtos_port_spin_hint(void);`

```c
void   arkrtos_port_spin_hint(void);
```

**自旋等待提示（降低自旋总线压力，可插入 NOP/WFE/PAUSE）**

### `int32  arkrtos_port_cpu_start(uint32 cpu);`

```c
int32  arkrtos_port_cpu_start(uint32 cpu);
```

**Start a secondary CPU (SMP scaffolding only).**
- `cpu`：hardware core id, 1..ARKRTOS_CPU_NUM-1
**返回**：0 = start request accepted; -1 = this port has no secondary-core path
> 说明：A single-core port returns -1 rather than pretending the core is up.
The started core must enter arkrtos_smp_secondary_main(cpu) as its
first C code, with its stack already in place.

### `int32  arkrtos_port_send_ipi(uint32 cpu);`

```c
int32  arkrtos_port_send_ipi(uint32 cpu);
```

**Send an inter-processor interrupt (SMP scaffolding only).**
- `cpu`：target core id, already checked online by the caller
**返回**：0 = sent; -1 = this port has no IPI path

### `void arkrtos_port_set_psp(uint32 val);`

```c
void arkrtos_port_set_psp(uint32 val);
```

**设置进程栈指针PSP**
- `val`：PSP值

### `uint32 arkrtos_port_swap_frame_bytes(const void *p_exc_ctx, uint32 ava`

```c
uint32 arkrtos_port_swap_frame_bytes(const void *p_exc_ctx, uint32 avail);
```

**这一帧占多少字节；0 = 本架构不认识这一帧（拒绝而不是猜）**
- `p_exc_ctx`：SVC/trap 的帧指针
- `avail`：p_exc_ctx 到旧块末尾还剩多少字节（越界时调用方给 0）
**返回**：32 / 104（Cortex-M 基本帧 / FPU 扩展帧）、144（RV32IMAC）、
256（LA64）；0 = 形状不认识或放不下一帧
形状判断与「一帧多大」是同一件事，所以只留这一个入口：内核拿它
同时做「是不是这个任务的帧」与「边界在哪」两步判断，端口层不必
把同一份判据写两遍。

### `void arkrtos_port_swap_rewrite(void *p_exc_ctx, uint32 entry);`

```c
void arkrtos_port_swap_rewrite(void *p_exc_ctx, uint32 entry);
```

**把帧就地改写成「新镜像入口的第一行」**
- `p_exc_ctx`：帧指针（已经在新的数据块里）
- `entry`：新入口地址
只改与「从哪里取指、用哪段栈、以什么特权级返回」有关的那些字，
其余寄存器按架构语义保留或清零，见各端口的实现注释。

### `void arkrtos_port_swap_activate(void *p_old_ctx, void *p_new_ctx);`

```c
void arkrtos_port_swap_activate(void *p_old_ctx, void *p_new_ctx);
```

**让「本次异常返回」用新帧**
- `p_old_ctx`：旧帧（换下来的那一份）
- `p_new_ctx`：新帧（改写好的那一份）
Cortex-M 把 PSP 挪过去；RISC-V / LoongArch 的恢复帧是 trap C 入口
的返回值，端口在这里记账，由各自的 trap 出口取走。

### `uint32 arkrtos_port_get_control(void);`

```c
uint32 arkrtos_port_get_control(void);
```

**获取CONTROL寄存器值**
**返回**：CONTROL寄存器当前值

### `void arkrtos_port_set_control(uint32 val);`

```c
void arkrtos_port_set_control(uint32 val);
```

**设置CONTROL寄存器值**
- `val`：要写入的值

### `unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*`

```c
unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*entry)(void));
```

**初始化任务栈帧**
- `stack_top`：栈顶地址（高地址，已8字节对齐）
- `entry`：任务入口函数
**返回**：初始化后的栈指针（将存入task->stack_ptr）
不同架构的异常栈帧格式不同：
- ARM Cortex-M: 压入xPSR/PC/LR/R12/R3-R0(硬件) + R4-R11(软件)
- RISC-V: 压入mepc/mstatus/x1-x31
此函数由port层实现，内核无需关心具体布局

### `void arkrtos_port_task_set_tp(unsigned long stack_ptr, unsigned long t`

```c
void arkrtos_port_task_set_tp(unsigned long stack_ptr, unsigned long tp);
```

**把初始栈帧里的线程指针（TLS 用）写成指定值**
- `stack_ptr`：arkrtos_port_stack_init() 返回的帧指针
- `tp`：TLS 块起始地址
只有实现了「TP 写入」的端口才有这个函数（目前是 LoongArch64，
写的是帧里 $r2 的槽）。装载器在 ARKRTOS_USE_ELF_TLS=1 且镜像带
PT_TLS 时调用它；关档时这个声明与实现都不存在，端口体积不变。
其它端口打开 ARKRTOS_USE_ELF_TLS 是编译期错误，不是空操作。

### `void arkrtos_port_enter_idle(unsigned long stack_ptr, uint32 use_priv)`

```c
void arkrtos_port_enter_idle(unsigned long stack_ptr, uint32 use_priv);
```

**切换到空闲任务上下文**
设置PSP/CONTROL寄存器，切换到PSP栈模式
不同架构的特权级切换机制不同，由port层实现
- `psp`：空闲任务栈顶地址
- `use_priv`：是否使用特权分离模式

### `void   arkrtos_port_switch_enable(void);`

```c
void   arkrtos_port_switch_enable(void);
```

**Enable task switching and request the first switch**
Must be called after arkrtos_port_enter_idle() (CPU on PSP) and
arkrtos_port_start_timer(). Switching requests issued before this
call are ignored on purpose.

### `uint32 arkrtos_port_get_system_clock(void);`

```c
uint32 arkrtos_port_get_system_clock(void);
```

**获取系统主频(Hz)**
**返回**：系统主频，单位Hz
不同平台获取方式不同：
- STM32: SystemCoreClock变量
- 其他MCU: 可能是宏或函数
内核通过此接口统一获取，不直接依赖SystemCoreClock

### `uint32 arkrtos_port_get_timer_counter(void);`

```c
uint32 arkrtos_port_get_timer_counter(void);
```

**获取系统节拍定时器当前计数值（自由递减计数器）**
**返回**：当前计数值
ARM 为 SysTick->VAL，RISC-V 可为 mtime 低 32 位，
LoongArch 可为恒定频率定时器计数，由 port 层映射。

### `uint32 arkrtos_port_get_time_ms(void);`

```c
uint32 arkrtos_port_get_time_ms(void);
```

**获取自端口初始化以来的毫秒数（LA64：64 位 rdtime 换算）**
**返回**：毫秒数，从 arkrtos_port_irq_init() 抓取的 epoch 起算；基准未抓前返回 0
仅在 ARKRTOS_USE_RDTIME_MS == 1 时声明与实现。读自由运行的
64 位 rdtime.d，不依赖节拍或中断，因此陷入与关中断期间照常前进；
返回 uint32，约 49.7 天回绕（与旧 tick 毫秒钟契约一致）。

### `int32  arkrtos_port_rtc_epoch_ms(unsigned long long *p_utc_ms);`

```c
int32  arkrtos_port_rtc_epoch_ms(unsigned long long *p_utc_ms);
```

**读取板载实时时钟（RTC）的 UTC 纪元时刻（T148）**
- `p_utc_ms`：出参：Unix 纪元毫秒（自 1970-01-01T00:00:00Z 起的 64 位毫秒）
**返回**：0 = 读到合法时刻并写入 *p_utc_ms；-1 = 本 port 没有 RTC 或读数不可用
由 arkrtos_linux_abi.c 的墙钟首次读数路径惰性调用一次：成功则墙钟
= 开机时长 + (RTC - 当时开机时长)，之后按单调时钟走时；失败（含
没有提供这条符号的 port，由 ABI 层的弱定义顶住）保持 T123 的
「纪元偏移 0」口径。LA64（QEMU virt）读 ls7a-rtc 的 TOY 寄存器，
按 UTC 解释（没有时区库，不做本地时换算）。

### `uint32 arkrtos_port_get_cycle_clock(void);`

```c
uint32 arkrtos_port_get_cycle_clock(void);
```

**周期计数器的频率（Hz），用来把周期差折算成时间**
**返回**：每秒多少个 get_cyccnt() 计数；0 = 未知（调用方必须报"不可用"）
ARM 上 DWT CYCCNT 与内核时钟同源，返回 get_system_clock()；
RISC-V / LoongArch 上 mcycle / TSC 与节拍时基（mtime / rdtime）
不同源，频率由 cyccnt_init() 在开机时用已知时基实测校准，
所以这里返回的是"量出来的比值"，不是抄一个常数。
0 是合法返回值：校准失败就报不可用，不得拿节拍频率顶替
（两者差一个数量级，会把所有微秒读数算错）。

### `int32  arkrtos_port_cycle_clock_measured(void);`

```c
int32  arkrtos_port_cycle_clock_measured(void);
```

**周期计数器频率的来源**
**返回**：0 = 板级常量（ARM：与内核时钟同源）；1 = 运行期实测校准

### `uint32 arkrtos_port_get_timer_reload(void);`

```c
uint32 arkrtos_port_get_timer_reload(void);
```

**获取系统节拍定时器重载值（计数上限）**
**返回**：重载值
ARM 为 SysTick->LOAD，其他架构为等效周期值。

### `void arkrtos_port_start_timer(uint32 tick_period_us);`

```c
void arkrtos_port_start_timer(uint32 tick_period_us);
```

**启动系统节拍定时器**
- `tick_period_us`：节拍周期（微秒）

### `void arkrtos_port_start_timer_counts(uint32 counts);`

```c
void arkrtos_port_start_timer_counts(uint32 counts);
```

**以原始计数编程节拍定时器（tickless 用）**
- `counts`：一个"长节拍"的计数值（= n 个正常节拍）
与 arkrtos_port_start_timer(us) 的区别只在于单位：这里给的是
时钟计数，port 层不再做微秒换算，避免 n*TICK_PERIOD_US 的整数
除法丢相位。计数值必须落在定时器自身位宽内（Cortex-M 的 SysTick
是 24 位），越界由调用者负责（arkrtos_tickless_idle 会先夹住）。

### `uint32 arkrtos_port_timer_countflag_take(void);`

```c
uint32 arkrtos_port_timer_countflag_take(void);
```

**读取并清除节拍定时器的"计到过 0"标志**
**返回**：1 = 自上次读取以来计数器到过 0；0 = 没有
ARM 上是 SysTick->CTRL 的 COUNTFLAG（读 CTRL 会顺带清它）。
tickless 用它区分"睡满了整段"和"被别的中断提前叫醒"：前者
计数器已经回卷，后者没有。没有这个位的架构返回 0，调用方按
"提前唤醒"处理（结果仍然正确，只是少省一次）。

### `uint32 arkrtos_port_timer_sleep_max(void);`

```c
uint32 arkrtos_port_timer_sleep_max(void);
```

**一次 tickless 睡眠最多能编程多少个计数**
**返回**：定时器位宽允许的上限（ARM SysTick = 24 位，RISC-V mtimecmp 用
32 位的一半，LoongArch TCFG = 30 位）
tickless 用它夹住睡眠长度。把上限放在 port 层，是因为"计数器
位宽"和"有没有回卷标志"都是 port 的私事；内核那边只关心
"这次能睡多长"。

### `uint32 arkrtos_port_timer_elapsed_counts(uint32 programmed);`

```c
uint32 arkrtos_port_timer_elapsed_counts(uint32 programmed);
```

**自上次 arkrtos_port_start_timer_counts() 以来实际走过了多少个计数**
- `programmed`：当时编程下去的计数值
**返回**：已走过的计数（>= 1）；计数器不动时返回 1
ARM 用 SysTick 的 COUNTFLAG + VAL（24 位）；RISC-V 的 mtimecmp
是"比较值"、没有回卷标志，所以 port 在编程时留一个时基快照，
用差值算；LoongArch 的 TCFG 是周期定时器，同理用 rdtime 快照
按两个时钟的频率比折算成 TCFG 计数。返回值允许超过 programmed
（被拖得太久），调用方按整拍补。

### `void arkrtos_port_delay_us(uint32 us);`

```c
void arkrtos_port_delay_us(uint32 us);
```

**微秒级忙等延时**
- `us`：延时微秒数
使用硬件定时器实现精确延时，
由port层根据具体定时器实现

### `int32 arkrtos_port_wdg_init(uint32 timeout_ms);`

```c
int32 arkrtos_port_wdg_init(uint32 timeout_ms);
```

**Start the independent watchdog with an approximate timeout.**
- `timeout_ms`：Nominal timeout in milliseconds (0 = reject).
**返回**：0 on success, -1 when the port has no watchdog or cannot
represent the requested timeout.
Called at most once, by whoever owns the decision to enable it
(ARKRTOS_WDG_ENABLE). On STM32 the IWDG cannot be stopped once it
runs, so a wrong timeout here is not recoverable in software.
The timeout the hardware actually got is reported by
arkrtos_port_wdg_timeout_ms() - callers must read that rather than
assume the number they asked for.

### `void arkrtos_port_wdg_feed(void);`

```c
void arkrtos_port_wdg_feed(void);
```

**Reload the watchdog counter.**
Deliberately does nothing else: the kernel guard decides *whether*
to feed, this only performs the register write.

### `uint32 arkrtos_port_wdg_timeout_ms(void);`

```c
uint32 arkrtos_port_wdg_timeout_ms(void);
```

**Timeout the watchdog is actually running with (0 = not started).**

### `void arkrtos_port_board_init(void);`

```c
void arkrtos_port_board_init(void);
```

**板卡硬件初始化**
初始化CPU协处理器（如FPU）、时钟等

### `void arkrtos_board_console_init(void);`

```c
void arkrtos_board_console_init(void);
```

**初始化控制台（8N1 轮询发送）。启动早期调用一次，幂等。**

### `void arkrtos_board_putc(char c);`

```c
void arkrtos_board_putc(char c);
```

**轮询发送一个字符（换行自动补 '\r'）**

### `void arkrtos_board_puts(const char *s);`

```c
void arkrtos_board_puts(const char *s);
```

**发送一个字符串（不要在 ISR 里打长串）**

### `void arkrtos_board_putu(uint32 value);`

```c
void arkrtos_board_putu(uint32 value);
```

**以十进制发送一个无符号整数**

### `void arkrtos_board_puthex(uint32 value);`

```c
void arkrtos_board_puthex(uint32 value);
```

**以十六进制发送一个无符号整数**
契约（2026-12-02 统一，各板原先三种写法）：
输出恰好 10 个字符 —— "0x" + 8 位定宽**小写**十六进制，
不抑制前导零。与 printf("%08x") 同形，只是多了 0x 前缀：
串口读数里地址、掩码、错误码必须与十进制一眼可分。
零填满 8 位是为了列对齐与定宽判据（门禁按行首解析）。

### `void arkrtos_board_reboot(void);`

```c
void arkrtos_board_reboot(void);
```

**整机复位（**可选能力**）**
只在板级配置定义 ARKRTOS_PLATFORM_REBOOT_PORT 时被调用：
Cortex-M 写 AIRCR 就能软复位，用不到它；有专用复位设备的板子
（RISC-V virt 的 sifive_test、LoongArch 仿真复位）在这里落地。
没定义该宏的板子不必实现，内核也不会引用（调用点已条件编译）。

### `void arkrtos_port_irq_init(void);`

```c
void arkrtos_port_irq_init(void);
```

**中断控制器初始化**
配置NVIC优先级分组，设置PendSV/SysTick/SVC优先级

### `void arkrtos_port_irq_inject(uint32 irq);`

```c
void arkrtos_port_irq_inject(uint32 irq);
```

**软件触发一条中断线（**可选能力**）**
只在 port 实现了它时可用：Cortex-A7 走 GICv2 的 GICD_SGIR（SGI 0..15），
Cortex-M / RISC-V 若要支持可走 NVIC->STIR / 软中断位。
存在它的**唯一目的**是让"中断核心"能被证伪地验一遍：直接调处理器
不是中断，只有"控制器投递 → 异常入口 → 分发 → 处理器 → 应答"整条
链路走通才算。门禁与自检用它制造一次真中断。
- `irq`：线号（只接受控制器允许软件触发的号，如 SGI 0..15；
其它值静默忽略 —— 软件触发 SPI/PPI 在硬件上不存在）

### `void arkrtos_port_set_idle_mpu(uint32 task_func, uint32 stack_addr, ui`

```c
void arkrtos_port_set_idle_mpu(uint32 task_func, uint32 stack_addr, uint32 stack_size);
```

**设置空闲任务MPU区域**
当 ARKRTOS_USE_MPU=1 时由port层实现
- `task_func`：任务函数地址
- `stack_addr`：栈地址
- `stack_size`：栈大小

### `int32 arkrtos_port_paging_init(void);`

```c
int32 arkrtos_port_paging_init(void);
```

**建立/确认分页映射**
**返回**：0 = 映射可用；-1 = 本 port 不具备分页通路
LoongArch 的静态映射在 la_mmu_init() 里建好（开中断之前），
本函数只报告那份映射是否已经生效，不重建它。

### `int32 arkrtos_port_paging_check(unsigned long base, uint32 size, arkrt`

```c
int32 arkrtos_port_paging_check(unsigned long base, uint32 size, arkrtos_mpu_mem_t mem);
```

**审计一段地址跨度**
- `base`：起始虚拟地址
- `size`：字节数
- `mem`：期望的内存属性（取自 arkrtos_mpu_mem_t）
**返回**：0 = 已映射且权限满足；-1 = 未映射 / 权限不足 / 该属性本 port 无对应窗口

### `int32 arkrtos_port_paging_alias(uint32 va, uint32 pa, arkrtos_mpu_mem_`

```c
int32 arkrtos_port_paging_alias(uint32 va, uint32 pa, arkrtos_mpu_mem_t mem);
```

**追加一条动态映射（VA -> PA）**
**返回**：0 = 已建立；-1 = 本 port 未实现
动态映射是登记欠账，这里不假装支持。

### `int32 arkrtos_port_paging_unalias(uint32 va);`

```c
int32 arkrtos_port_paging_unalias(uint32 va);
```

**撤销一条动态映射（U-15）**
- `va`：登记的虚拟地址（4 KB 对齐）
**返回**：0 = 已撤销（该页条目写成无效，同对另一页保持原样）；
-1 = 未 4 KB 对齐；-2 = 落在静态跨度里（静态映射从不撤销）；
-4 = 这个 VA 本来就没登记过
撤销靠「按同一个绝对索引把这条条目重写空」完成：动态条目落
MTLB 的绝对槽位，所以不需要 invtlb —— 覆盖后旧翻译就不存在了。
两半都空了才把槽位标成空闲，否则只清被撤的那一半。

### `uint32 arkrtos_port_paging_dyn_used(void);`

```c
uint32 arkrtos_port_paging_dyn_used(void);
```

**当前占用了几条动态映射槽位（pmap 读数用）**
**返回**：已占用槽位数（0..上限）

### `void arkrtos_port_paging_flush(uint32 base, uint32 size);`

```c
void arkrtos_port_paging_flush(uint32 base, uint32 size);
```

**让一段地址的翻译失效**
静态映射从不撤销，所以本 port 是空操作；留这个口是为了让
将来真做动态重映射时有地方落，而不是到时候改契约。

### `int32 arkrtos_port_paging_activate(uint32 space);`

```c
int32 arkrtos_port_paging_activate(uint32 space);
```

**把一个 App 地址空间装进 App 窗口（U-1）**
- `space`：0 .. arkrtos_port_paging_space_count()-1
**返回**：0 = 已是该空间或切换成功；-1 = 空间号越界 / 本 port 无 TLB 通路
本 port 没有硬件页表遍历，所以「每进程页表」= 每个 App 一组
条目、切换时重写 App 窗口那一条 PS=20 条目。空间号即帧号：
space 0 是 PA = ARKRTOS_QEMU_APP_BASE（行为与之前完全一致），
space n 是 ARKRTOS_QEMU_APP_BASE + n * APP_SIZE。
内核的恒等映射与 UART 条目一条都不动。

### `int32 arkrtos_port_paging_switch_to(uint32 space);`

```c
int32 arkrtos_port_paging_switch_to(uint32 space);
```

**调度器用的「装进窗口」：必要时推迟到恢复现场那一刻（U-2）**
- `space`：目标空间号
**返回**：0 = 已装上 / 已记下待装；-1 = 空间号越界 / 本 port 无 TLB 通路
与 activate() 只差一条，但那条是致命的：调度器调它的时候内核
还跑在**被换下任务自己的栈上**，而 App 任务的栈就在 App 窗口里。
此刻重写窗口条目，紧接着的一次 ld.d / 函数返回就会从另一个 App
的帧里取值 —— 实测症状是两个 hello 并发跑时 era=0xcdcdcdcd
（栈填充图案）停机。所以本 port 在「调用者 sp 落在 App 窗口内」
时只记下空间号，由 arkrtos_context.S 的恢复现场路径在读目标帧
之前补上这一刀（la_switch_prepare）。内核任务的 sp 在恒等映射
里，那种情况立即生效，与 activate() 完全等价。

### `uint32 arkrtos_port_paging_space(void);`

```c
uint32 arkrtos_port_paging_space(void);
```

**当前装进 App 窗口的空间号**

### `uint32 arkrtos_port_paging_space_frame(uint32 space);`

```c
uint32 arkrtos_port_paging_space_frame(uint32 space);
```

**空间号对应的物理帧基址；越界返回 0（不猜一个地址出去）**

### `uint32 arkrtos_port_paging_space_count(void);`

```c
uint32 arkrtos_port_paging_space_count(void);
```

**板级给了几个 App 地址空间（>= 1）**

### `int32 arkrtos_port_paging_space_release(uint32 space);`

```c
int32 arkrtos_port_paging_space_release(uint32 space);
```

**Give a space's frames back to the pool (U-3 leftover)**
- `space`：0 .. arkrtos_port_paging_space_count()-1
**返回**：0 = returned (also when the space never took any frames);
-1 = bad space; -2 = this build has no frame pool behind the
window; -3 = the caller is standing inside the window VA
(nothing touched); -4 = the pool refused (its own -1/-3 passed on)
空间回收：把该空间从帧池拿走的帧还回去，并且**先把窗口里属于它的
条目撤掉**。不撤的话，帧已经回到池子、旧条目还指着那块物理页 ——
它被别的空间拿走之后两个空间就共享内存，而且没有任何报错。
只有页级窗口（ARKRTOS_USE_PAGING_PAGES=1）有帧可还；PS=20 的静态
窗口是板级固定地址，没有可回收的东西，返回 -2。
归还之后空间仍然存在（space_count 不变），下一次 activate() 会
重新要帧 —— 语义是「这个空间空着」，不是「这个空间没了」。

### `uint32 arkrtos_port_paging_lookup(unsigned long va, uint32 *index, uin`

```c
uint32 arkrtos_port_paging_lookup(unsigned long va, uint32 *index, uint32 *ppn, uint32 *ps);
```

**读回一个 VA 当前由哪条 TLB 条目翻译（诊断用）**
**返回**：1 = 命中（index/ppn/ps 被写）；0 = 未命中（输出参数不动）
只读，不建映射。用于分辨「tlbwr 没生效」与「生效了但查找命中
另一条陈旧条目」——地址空间切换静默失效时就靠它定位。

### `int32 arkrtos_port_paging_enable_secondary(void);`

```c
int32 arkrtos_port_paging_enable_secondary(void);
```

**让当前核（次核）打开分页：按静态快照重放条目，再置 CRMD.PG (R2)**
**返回**：0  = opened, and one identity entry read back correctly
-1 = nothing to replay (primary never filled the snapshot)
-2 = snapshot overflowed (would open PG with entries missing)
-3 = PG is on but an identity VA does not translate identically
次核不重跑 la_mmu_init()：那一趟会从帧池给 space 0 拿 2 MB、
铺 256 条窗口条目，那是引导核的 App 地址空间。这里重放的是
**引导核真写下去的静态条目**（内核两条 PS=22、内核 UART、
App UART 别名、帧池），并换掉 TLBRENTRY 指向本核自己的重填
入口与故障栈。
-3 与「没打开」必须分开：CRMD.PG 已置位但翻译不对，在串口上
与「没打开」长得一样，只有读回能把它们分开。
> 说明：必须在中断关闭时调用（写 CSR 与重放条目之间不能被节拍打断）。

### `int32 arkrtos_port_paging_install_space_window(uint32 space);`

```c
int32 arkrtos_port_paging_install_space_window(uint32 space);
```

**在**当前核**上把某个地址空间铺进 App 窗口（R3：跨核共享 VA）**
- `space`：0 .. arkrtos_port_paging_space_count()-1
**返回**：0 = 已铺好且读回首尾两页自证通过
-1 = 空间号越界
-2 = 本档没有页级窗口（静态 PS=20 窗口在次核快照里已带着）
-3 = 帧池拒绝（该空间还没拿到那 2 MB；半张窗口不许留）
-4 = 按需档不支持（次核缺页路径未验证）
-5 = 铺完读回对不上（「装上了但映射不对」与「没装」分开报）
与 arkrtos_port_paging_activate() 的分工：那个走引导核的切换
路径并更新 s_pg_app_space；这个只写当前核的 TLB 条目（ASID 档
下连同 CSR.ASID），不碰引导核的记账。次核切到用户任务前调用。
边界：次核拿到的是「此刻的条目」，引导核之后的 COW / 换空间 /
mprotect 重写它看不到 —— 那是 R4（失效回执）的事。

### `int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len);`

```c
int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len);
```

**这段地址是不是落在 App 窗口 VA 里（R3）**
- `va`：起始 VA；len 长度（字节）
**返回**：1 = 整段都在窗口里（访问它要经窗口翻译）；0 = 不在 / 跨出窗口 /
本档的窗口是恒等映射（PAGES=0，装不装都一样）
用途只有一个：决定「切到这个任务之前要不要装窗口」。判据不是
特权级而是**地址**——栈在窗口里的特权任务同样要装窗口，否则它
的每一次压栈都落在别的空间的物理页上。

### `int32 arkrtos_port_paging_relocate_frame(uint32 space, void *frame, un`

```c
int32 arkrtos_port_paging_relocate_frame(uint32 space, void *frame, unsigned long stack_top, void *entry);
```

**在目标空间里重造一份**未运行过的**任务初始帧（R3）**
- `space`：任务要绑定到的空间号
- `frame`：帧起始（task->stack_ptr；不在 App 窗口里时是空操作）
- `stack_top`：任务的栈顶（TCB 里的 stack_top）
- `entry`：任务的入口（TCB 里的 entry）
**返回**：0 = 已经在对的位置（或不需要动）；+1 = 这不是栈顶那一份初始帧，
看过了、一个字都没动（fork 的子进程就是这种）；
-1 = 参数/空间号非法；-3 = 帧池拒绝；-5 = 装窗口失败；
-6 = 帧重造好了但恢复原窗口失败（必须当失败读数）
任务注册时构造初始帧是「按 stack_top 直接写」的，若该栈落在
App 窗口 VA 上而此刻窗口装的是别的空间，这一写就进了别的物理页。
任务第一次被恢复时 ERA/PRMD 是错的，ertn 跳到垃圾地址。
重造而不是搬字节：注册那一写本来就落在错的页上，没有可搬的内容；
初始帧的全部内容就是 stack_init 写的那四个槽，其余全零。
只在页级窗口档有实际动作；静态 PS=20 窗口是恒等映射，返回 0。

### `void arkrtos_port_frame_apply_priv(void *frame, uint32 is_priv);`

```c
void arkrtos_port_frame_apply_priv(void *frame, uint32 is_priv);
```

**把一个特权级写进任意一份栈帧（R3：次核切换用）**
- `frame`：帧起始（各架构自己的帧布局）
- `is_priv`：1 = 恢复成特权态（PLV0 / Thread privileged），0 = 用户态
与 arkrtos_port_set_thread_priv() 不同：那个写的是「下一次引导核
切换要用的」全局状态，这个直接写进交出去的那一帧。帧可能落在
App 窗口里，调用方必须已经装好该帧所属空间。

### `void arkrtos_port_frame_apply_priv_auto(void *frame, uint32 want_user)`

```c
void arkrtos_port_frame_apply_priv_auto(void *frame, uint32 want_user);
```

**按「帧自己的返回地址」决定恢复特权级（R3：次核切换用）**
- `frame`：即将被恢复的帧
- `want_user`：1 = 这个任务应该跑在用户态；0 = 内核任务
与 arkrtos_port_frame_apply_priv() 的唯一差别：want_user 只是
必要条件，还要看帧里的 ERA 落在 App 窗口 VA 里才写 PLV3。
为什么必须多这一条：用户任务卡在系统调用里被换下时，帧是从
内核态存的（ERA 在内核镜像里），只看任务属性会把 PPLV 写成 3，
恢复后以内核身份在 PLV3 上取指 ⇒ Page Privilege error 死循环。
调用方仍须先把帧所属空间铺进本核窗口。

### `int32 arkrtos_port_paging_frame_alloc(uint32 count, uint32 *p_base);`

```c
int32 arkrtos_port_paging_frame_alloc(uint32 count, uint32 *p_base);
```

**Allocate a run of contiguous 4 KB page frames (U-3)**
- `count`：frames wanted (> 0)
- `p_base`：on success, physical base of the first frame
**返回**：0 = allocated; -1 = bad argument; -2 = no run that long
Bookkeeping only: it does not install any mapping and does not
touch the App window.  See ARKRTOS_USE_PAGING_FRAMES.

### `int32 arkrtos_port_paging_frame_free(uint32 base, uint32 count);`

```c
int32 arkrtos_port_paging_frame_free(uint32 base, uint32 count);
```

**Return a run of contiguous 4 KB page frames**
**返回**：0 = returned; -1 = outside the pool / unaligned / bad count;
-3 = the run contains a frame that was not allocated (nothing moved)
All-or-nothing: one stray free frame refuses the whole run, so a
frame can never end up owned by two callers.

### `uint32 arkrtos_port_paging_frame_total(void);`

```c
uint32 arkrtos_port_paging_frame_total(void);
```

**Total frames in the board pool (0 when there is none)**

### `uint32 arkrtos_port_paging_frame_used(void);`

```c
uint32 arkrtos_port_paging_frame_used(void);
```

**Frames currently allocated from the board pool**

### `uint32 arkrtos_port_paging_pair_total(void);`

```c
uint32 arkrtos_port_paging_pair_total(void);
```

**How many 8 KB pairs the App window is made of (0 = no window)**
One PS=12 TLB entry covers two adjacent 4 KB pages, so the
window's accounting unit is a pair, not a page. The number is
the same for every space (the VA side never moves).

### `uint32 arkrtos_port_paging_pair_count(uint32 space);`

```c
uint32 arkrtos_port_paging_pair_count(uint32 space);
```

**How many of those pairs a space currently has mapped**
**返回**：pair count; 0 for a bad space or a space that was never installed
In the demand build this counts the pairs whose two frames have
actually been paid for; in the page-level build an installed
space owns the whole 2 MB run, so it is every pair.

### `uint32 arkrtos_port_paging_pair_pa(uint32 space, uint32 idx);`

```c
uint32 arkrtos_port_paging_pair_pa(uint32 space, uint32 idx);
```

**Physical base of one pair; 0 = that pair is not mapped**
- `space`：address space
- `idx`：0 .. arkrtos_port_paging_pair_total()-1
Read-only: it never faults a pair in, so asking "what is
mapped" cannot change the answer. A pair that has not been
touched yet reports 0 instead of a made-up address.

### `int32 arkrtos_port_paging_space_clone(uint32 src, uint32 dst);`

```c
int32 arkrtos_port_paging_space_clone(uint32 src, uint32 dst);
```

**Copy one space's whole window content into another (U-19, fork)**
- `src`：source space, @param dst destination space (must be empty)
**返回**：0 = copied; -1 = bad space / same space; -2 = dst already has
frames (never overwritten); -3 = frame pool refused, rolled back
Copies the pairs the source actually owns, frame by frame,
through the pool's identity mapping - the App window is NOT
switched, because the caller is running inside it. A pair the
source has swapped out is copied in from the swap area, so the
child sees the same bytes the parent would see, resident.
On failure every frame this call took is returned to the pool.
> 说明：只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。

### `int32 arkrtos_port_paging_write_space(uint32 space, unsigned long va, `

```c
int32 arkrtos_port_paging_write_space(uint32 space, unsigned long va, const unsigned long *words, uint32 n);
```

**Write a few words into a space by physical address (U-19, fork)**
- `space`：target space, @param va window VA (8-byte aligned)
- `words`：source words (8 bytes each), @param n word count
**返回**：0 = written; -1 = out of range, or that pair has no frames
No demand faulting here on purpose: the caller must write into
a pair the parent already made resident, otherwise it rolls
back. Kernel paths do not quietly allocate frames behind the
bookkeeping's back.
> 说明：在 ARKRTOS_USE_LINUX_FORK == 1 或 ARKRTOS_USE_USHELL_ISO == 1 时存在：
fork 用它复制父子栈，SEC-G08 的 upcall 用它写桩页、初始帧与参数区。

### `int32 arkrtos_port_paging_clone_frame(void *p_exc_ctx, uint32 space);`

```c
int32 arkrtos_port_paging_clone_frame(void *p_exc_ctx, uint32 space);
```

**Turn the parent trap frame into the child's first frame (U-19)**
- `p_exc_ctx`：parent's syscall trap frame (also its VA in the child)
- `space`：child space
**返回**：0 = written; <0 = arkrtos_port_paging_write_space's reason
Copies every register slot verbatim and rewrites a0 to 0, so
the child resumes at the same PC with the same stack and sees
clone() returning 0. ERA/sp/tp/fp and the FPU/vector area are
inherited - that IS fork.
> 说明：只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。

### `int32 arkrtos_port_paging_thread_frame(void *p_exc_ctx, uint32 space, `

```c
int32 arkrtos_port_paging_thread_frame(void *p_exc_ctx, uint32 space, unsigned long child_sp, unsigned long child_tls, unsigned long *p_frame_va);
```

**Build a child's first trap frame on its own user stack (U-25 / T132)**
- `p_exc_ctx`：parent's syscall trap frame (the template)
- `space`：the (shared) space the thread is bound to
- `child_sp`：the child's user stack top (16-byte aligned, non-zero)
- `child_tls`：value for the child's $tp when CLONE_SETTLS was given,
ignored otherwise
- `p_frame_va`：may be 0; on success the VA the frame was written at
(child_sp - frame size), which is the child's stack_ptr
**返回**：0 = written; -1 = bad argument / out of window / that pair refused
Unlike fork this frame does NOT live at the parent's VA: the
child runs on a different stack, so the frame goes at
child_sp - LA_FR_SIZE, exactly where the trap entry would have
put it (the entry does `sp -= 1040`), with SP = child_sp, A0 = 0
and every other register inherited from the parent.
The pair holding that VA is taken from the pool and zeroed first:
a fresh pair may carry someone else's bytes, and a thread must not
start on a window into another task's memory.  Pages the child
spills below the frame are demand-faulted as usual.
> 说明：Only exists when ARKRTOS_USE_LINUX_FORK == 1 (thread profile T132
reuses it for CLONE_VM|CLONE_VFORK on a separate stack).

### `int32 arkrtos_port_paging_map_shared(unsigned long va, unsigned long l`

```c
int32 arkrtos_port_paging_map_shared(unsigned long va, unsigned long len);
```

**Create MAP_SHARED anonymous pages (U-19c)**
- `va`：window VA (4 KB aligned), @param len byte count (> 0, 4 KB aligned)
**返回**：0 = created; -1 = bad argument, out of range, that range already
holds private content, or the frame pool refused
The pairs are allocated and zeroed right here instead of on the
first touch: a shared mapping must have an identity before fork,
otherwise parent and child each fault in their own frame and stop
seeing each other.  Uniquely for this port the granularity is one
8 KB pair, so a 4 KB mapping owns the whole pair and a private
mapping that would land in it is refused (all-or-nothing).
> 说明：关档时回 -1（宏），mmap 对 MAP_SHARED 回 -ENOSYS，与打开本开关之前一致。

### `int32 arkrtos_port_paging_pair_acquire(uint32 pa);`

```c
int32 arkrtos_port_paging_pair_acquire(uint32 pa);
```

**Take ownership of an 8 KB pair of frames for a SysV segment**
- `pa`：first frame PA (4 KB aligned, inside the frame pool, unowned)
**返回**：0 = now owned (refcount 1); -1 = bad argument / not in pool / already owned
Unlike map_shared the owner here is the segment, not a space: a SysV
segment must outlive every space that maps it (and survive with no
mapper at all, until IPC_RMID).  pair_acquire takes the pair right
after frame_alloc(); pair_release drops the reference and only frees
the frames when the count reaches zero.
> 说明：关档时回 -1（宏）。

### `int32 arkrtos_port_paging_pair_release(uint32 pa);`

```c
int32 arkrtos_port_paging_pair_release(uint32 pa);
```

**Drop the segment's reference to a pair; frees the frames at zero**
- `pa`：first frame PA
**返回**：0 = released (frames returned when nobody else points at them);
-1 = bad argument / the pair was not owned
> 说明：关档时回 -1（宏）。

### `int32 arkrtos_port_paging_map_foreign(uint32 space, unsigned long va, `

```c
int32 arkrtos_port_paging_map_foreign(uint32 space, unsigned long va, unsigned long len, uint32 pa);
```

**Map a segment-owned PA span into a space's window at va**
- `space`：target space (0 .. ARKRTOS_PAGING_APPS_MAX-1)
- `va`：window VA, 8 KB aligned; @param len bytes, multiple of 8 KB
- `pa`：first frame PA (4 KB aligned, in pool, already pair_acquire'd)
**返回**：0 = mapped; -1 = bad argument / out of range / that range already
holds content / the frames are not owned by a segment
The granularity is the 8 KB pair, so both va and len are pair
sized.  The whole span is validated before any ledger byte is
written (all-or-nothing).  Mapped pairs are flagged shared: a write
must land in the segment frame instead of triggering a copy.  If
the space is the current one its entries are installed immediately;
other spaces pick the pairs up when they demand-fault.
> 说明：关档时回 -1（宏）。

### `int32 arkrtos_port_paging_unmap_foreign(uint32 space, unsigned long va`

```c
int32 arkrtos_port_paging_unmap_foreign(uint32 space, unsigned long va, unsigned long len);
```

**Remove a mapping built by map_foreign (references only, no frames)**
- `space`：target space; @param va window VA, 8 KB aligned; @param len bytes
**返回**：0 = removed; -1 = bad argument / out of range / not mapped
All-or-nothing like map_foreign.  Frames stay alive: the segment
may still be mapped elsewhere, or mapped by nobody at all while it
waits for the next shmat.  pair_release is the only place that frees.
> 说明：关档时回 -1（宏）。

### `int32 arkrtos_port_paging_protect(unsigned long va, unsigned long len,`

```c
int32 arkrtos_port_paging_protect(unsigned long va, unsigned long len, uint32 writable);
```

**Set or clear the write bit of every 4 KB page in a window range (U-22)**
- `va`：window VA, 4 KB aligned
- `len`：byte count (> 0, 4 KB aligned)
- `writable`：1 = restore write access, 0 = make read-only
**返回**：0 = done; -1 = bad argument or out of the window
The per-page bit is recorded even for a pair that has no frame
yet (the demand path reads the ledger when it installs the
entry), so protecting an untouched page is not a silent no-op.
Only the write bit changes: this page-table format has no NR/NX
bit, so PROT_EXEC cannot be enforced and is not pretended to be.
> 说明：关档时回 -1（宏）：mprotect 只接受并记账，条目仍是可写。

### `uint32 arkrtos_port_paging_mprotect_stat(uint32 which);`

```c
uint32 arkrtos_port_paging_mprotect_stat(uint32 which);
```

**mprotect readout (U-22)**
- `which`：0 = protect calls, 1 = write violations caught, 2 = read-only pages
**返回**：the reading; 0 for an unknown selector
只有这一档才有这个符号：关档时一个「永远返回 0 的统计函数」会被
读成「一次违规都没拦住」，那是错答案。

### `#if (ARKRTOS_USE_PAGING_SWAP == 1) uint32 arkrtos_port_paging_swap_sta`

```c
#if (ARKRTOS_USE_PAGING_SWAP == 1) uint32 arkrtos_port_paging_swap_stat(uint32 which);
```

**Page replacement readout (U-16) - only exists when the swap switch is on**
- `which`：0 = swap-outs, 1 = swap-ins, 2 = slots in use, 3 = failures,
4 = resident pairs, 5 = slot count
**返回**：the reading; 0 for an unknown selector
关档时连符号都不给（宏在 arkrtos_mpu.h 里回 0）：一个「永远返回 0
的统计函数」会被读成「一次都没换出过」，那是错答案。

### `int32 arkrtos_port_paging_discard(unsigned long va, unsigned long len)`

```c
int32 arkrtos_port_paging_discard(unsigned long va, unsigned long len);
```

**Discard a window span so the next touch starts from zeroes (MAP_FIXED)**
- `va`：window VA, 4 KB aligned
- `len`：byte count (> 0, 4 KB aligned)
**返回**：0 = done; -1 = bad argument / outside the window / would split a
MAP_SHARED pair; -2 = frame pool empty (the ledger is unchanged)
MAP_FIXED means "replace whatever is there".  On the demand tier a
mapping is a pair of frames plus one 8 KB entry, so this call
zeroes an owned pair in place, copies a COW-shared pair first (the
other space keeps its bytes), frees a swap slot if the pair was
swapped out, clears the mprotect read-only bit for the covered
pages, and installs the entry writable again.  Frames are not
returned to the pool - see the implementation note.
> 说明：只在 ARKRTOS_USE_PAGING_DEMAND == 1 时存在；关档时 mmap 对 MAP_FIXED
仍回 -ENOSYS（不偷偷降级成「在别处分配」）。

### `int32 arkrtos_port_paging_exec_clear(unsigned long va, unsigned long l`

```c
int32 arkrtos_port_paging_exec_clear(unsigned long va, unsigned long len);
```

**execve 可执行区清零（跳过当前内核栈活区，余下延迟到 trap 出口）**
- `va`：window VA, 4 KB aligned
- `len`：byte count (> 0, 4 KB aligned)
**返回**：0 = done; -1 = bad argument / outside the window
与 arkrtos_port_paging_discard 同一套清零语义，区别只有一条：
当前内核正跑在被清范围里的页（clone/vfork 子任务的 child_stack
落在可执行区时，trap 帧与内核 C 栈就在那里）不能当场清。那几页
登记为延迟页，等 trap 出口站到内核静态栈上再清；装载器写过的
延迟页由 arkrtos_port_paging_exec_keep() 标成保留。
> 说明：只在 ARKRTOS_USE_PAGING_DEMAND == 1 时存在；关档时宏回 -1。

### `void arkrtos_port_paging_exec_keep(unsigned long va, unsigned long len`

```c
void arkrtos_port_paging_exec_keep(unsigned long va, unsigned long len);
```

**把 [va, va+len) 命中的延迟页标成「新镜像内容，不许再清」**
- `va`：起始 VA
- `len`：字节数（不要求对齐，按页取交集）
装载器每次往窗口拷入/清零后调用；当前没有延迟页时为无害空操作。

### `unsigned long arkrtos_port_paging_window_va(void);`

```c
unsigned long arkrtos_port_paging_window_va(void);
```

**Virtual base of the App window (same VA for every address space)**
**返回**：the window VA base (0 when the board has no paging window)
The physical side of the window differs per space and comes from
arkrtos_port_paging_space_frame(); the VA side never moves.  Code
that pokes the window must use this instead of the frame base:
with ARKRTOS_USE_PAGING_PAGES=1 the frames come from the pool and
no longer coincide with the window VA.

### `#if (ARKRTOS_USE_PAGING_ASID == 1) unsigned long arkrtos_port_paging_a`

```c
#if (ARKRTOS_USE_PAGING_ASID == 1) unsigned long arkrtos_port_paging_asid_current(void);
```

**Hardware ASID currently in CSR.ASID (U-7); 0 when ASID is off**
关档（ARKRTOS_USE_PAGING_ASID=0）时恒为 0：本 port 把每个 App 空间
摊在一组固定的 TLB way 上、切换靠重写条目，压根没有 ASID 这个
概念，返回一个非零值就是编的。

### `unsigned long arkrtos_port_paging_asid_raw_swap(unsigned long asid);`

```c
unsigned long arkrtos_port_paging_asid_raw_swap(unsigned long asid);
```

**只写一次 CSR.ASID 并返回换之前的值（诊断用，U-7b）**
- `asid`：目标 ASID（只取低 10 位）
**返回**：换之前的 CSR.ASID
与 arkrtos_port_paging_activate() 的差别只有一条但很要紧：
activate 会读回校验、缺什么补什么，所以拿它测「条目还在不在」
测不出来。本函数只做一次 csrwr，不记账不补铺，调用方负责换回
去。生产路径不该用它。

### `void arkrtos_port_paging_inval_va(unsigned long va);`

```c
void arkrtos_port_paging_inval_va(unsigned long va);
```

**按 VA 让翻译失效（invtlb op=3：不看 ASID，global 条目不动）**
- `va`：要失效的虚拟地址
留着它是为了做对照：op=6 的「定向」只有跟 op=3 的连带行为摆
在一起才算证据。生产路径没有调用方。

### `int32  arkrtos_port_flash_erase(uint32 addr, uint32 size);`

```c
int32  arkrtos_port_flash_erase(uint32 addr, uint32 size);
```

**擦除 Flash 区间（按扇区擦除，自动对齐到扇区边界）**
- `addr`：起始地址
- `size`：字节长度
**返回**：0=成功，-1=失败

### `int32  arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32`

```c
int32  arkrtos_port_flash_write(uint32 addr, const uint8 *data, uint32 len);
```

**写入 Flash（按字节编程，写入前该区间必须已擦除）**
- `addr`：起始地址
- `data`：数据指针
- `len`：字节长度
**返回**：0=成功，-1=失败

### `uint32 arkrtos_port_flash_sector_size(uint32 addr);`

```c
uint32 arkrtos_port_flash_sector_size(uint32 addr);
```

**获取指定地址所在扇区的大小（字节）**
- `addr`：Flash 地址
**返回**：扇区大小；地址非法返回 0

### `typedef struct {`

```c
typedef struct {
```

**片内 Flash 的保护状态（只读，不解锁、不写选项字节）**
由板级实现；内核的安全基线自检用它把"读保护/写保护到底什么档"
摆出读数，而不是报一句"没通路"。

### `int32  arkrtos_port_flash_protection(arkrtos_flash_prot_t *p_out);`

```c
int32  arkrtos_port_flash_protection(arkrtos_flash_prot_t *p_out);
```

**读取片内 Flash 的保护状态**
- `p_out`：输出（三个字段全部由实现填写）
**返回**：0=读取成功；其他=读不到（板级未实现 / 该芯片没有这些寄存器）
> 说明：只读操作：不解除 OPTLOCK、不擦除、不改变任何保护位。

### `int32  arkrtos_port_trust_pubkey(const uint8 **pp_key, uint32 *p_len);`

```c
int32  arkrtos_port_trust_pubkey(const uint8 **pp_key, uint32 *p_len);
```

**信任根：从板级一次性槽取镜像公钥（SEC-G12）**
- `pp_key`：输出：公钥字节指针（实现持有，内核只读，不释放）
- `p_len`：输出：公钥字节数（Ed25519 为 32）
**返回**：0=取到；其他=这块板没有 OTP 公钥槽（内核退回落编译进来的公钥）
> 说明：实现可以直接指向一块只读的常量，也可以解密后放进静态缓冲；
但**不得**在每次调用返回不同内容——同一块板子的信任根必须是一样的。
没实现（weak 默认）就返回 -1，等价于"全走编译期公钥"。

### `int32  arkrtos_port_trust_pin(uint8 *p_digest, uint32 write);`

```c
int32  arkrtos_port_trust_pin(uint8 *p_digest, uint32 write);
```

**信任根：读/写板级公钥摘要槽（SEC-G12）**
- `p_digest`：32 字节缓冲
- `write`：0=读（把槽内 32 字节复制进 p_digest）
1=写（把 p_digest 内容烧进槽；一次性槽应在此之后拒绝再写）
**返回**：0=成功；其他=该板没有这个槽 / 读不出来 / 写不进去
> 说明：一次性槽的语义是"烧了就烧了"，但内核**不依赖**它真的只写一次：
内核自己每次开机都会比对，写不进去就锁存。所以弱实现（比如内部的
.noinit + 备份寄存器）也能用，只是保护强度低，须在板级文档里写明。

## kernelsrc/include/arkrtos_hwsafe.h

**Ark RTOS 硬件安全态（"遗言"）机制 —— 内核内部头文件**
App 控制硬件（电机 / 机床 / 机械臂 / 继电器……）时崩溃，绝不能让硬件
带着崩溃前的最后一条指令继续跑。本模块把"设备归谁"和"所有者死掉时
怎么把它带回安全态"记在内核侧，由**内核自己**在任务死亡时执行——

### `typedef int32 (*arkrtos_hwsafe_fn)(arkrtos_dev_hdr_t *obj, uint32 owne`

```c
typedef int32 (*arkrtos_hwsafe_fn)(arkrtos_dev_hdr_t *obj, uint32 owner);
```

**设备安全态回调（"中和"函数）**
- `obj`：该设备已被打开的实例（驱动的私有结构，hdr 在开头）
- `owner`：触发本次中和的（已死）任务号，仅作日志/判断用，可为 0
**返回**：0 = 已带到安全态；非 0 = 驱动自报失败（内核只记账，不重试）
`@warning 调用契约（必须遵守，否则本机制会比不加还危险）：`
- 运行在**任务退出 / 故障恢复路径**，中断可能处于屏蔽态；
- 因此必须**非阻塞**：只做有界的寄存器 / GPIO 写，不得等待、不得
延时、不得调用任何 SVC、不得触碰文件系统或 Flash；
- 不得依赖"当前运行的是哪个任务"这类上下文（此刻上下文正处在死亡
任务的收尾里）；
- 允许被并发/重入调用（内核不保证只调一次），应写成幂等。

### `int32  arkrtos_hwsafe_register(const char *dev_name, arkrtos_hwsafe_fn`

```c
int32  arkrtos_hwsafe_register(const char *dev_name, arkrtos_hwsafe_fn fn);
```

**驱动登记某设备的安全态回调**
- `dev_name`：设备名（与 arkrtos_dev_register 用的一致，最多 7 字符）
- `fn`：中和函数，见 arkrtos_hwsafe_fn 契约
**返回**：0 = 成功；-1 = 表满；-2 = 参数非法 / 同名设备已登记

### `int32  arkrtos_hwsafe_unregister(const char *dev_name);`

```c
int32  arkrtos_hwsafe_unregister(const char *dev_name);
```

**注销某设备的安全态回调**
- `dev_name`：设备名
**返回**：0 = 已注销；-1 = 该设备没有登记过回调
> 说明：设备被 arkrtos_dev_unregister() 注销时，内核会自动调用一次，避免留下
指向已卸载镜像的回调指针（"回调还挂着，代码已经不在了"）。

### `int32  arkrtos_hwsafe_set_will(const char *dev_name, int32 owner, int3`

```c
int32  arkrtos_hwsafe_set_will(const char *dev_name, int32 owner, int32 cmd, int32 val);
```

**所有者（App）为某设备留下一句"遗言"：我死后请对它执行这条 ctrl**
- `dev_name`：设备名（所有者必须当前正持有该设备的 claim）
- `owner`：任务号；内核在它死亡时执行该遗言
- `cmd/val`：传给设备驱动 drv_ctrl(obj, cmd, val) 的命令与参数
**返回**：0 = 已登记；-1 = 该 owner 并未拥有该设备（必须先 open 过）；-2 = 参数非法
> 说明：这是 **App 侧** 的通道：App 的代码在它死后不可依赖，所以遗言是"一条
内核能替它执行的控制命令"，而不是一个回调。执行时调用的仍是**驱动**的
drv_ctrl（常驻代码），因此与"驱动注册回调"走的是同一条可信路径。
若该设备同时登记过回调，遗言优先（更具体）。

## kernelsrc/include/arkrtos_init.h

**Ark RTOS 内核启动初始化接口**
把"内核需要初始化哪些模块、以什么顺序"收敛到唯一一处实现
（arkrtos_init.c 的 arkrtos_kernel_module_init），避免出现两份启动流程
（内核默认入口与工程 main）各自演化、

### `void arkrtos_kernel_module_init(void);`

```c
void arkrtos_kernel_module_init(void);
```

**初始化全部内核模块，并注册内置服务任务**
顺序：事件 → 同步 → 消息队列 → 软定时器 → 故障记录 → 设备 → 板级设备，
然后注册软定时器服务任务，最后（需要时）初始化 MPU。
必须在 arkrtos_cfg_load() 之后、调度启动之前调用。
> 说明：任何启动路径都应调用本函数，不要在工程侧重复逐个调用各模块 init。

## kernelsrc/include/arkrtos_installer.h

**Ark RTOS 内核内安装任务（方案A）**
常驻任务从设备（默认 ttyS0）接收 Ark RTOS 镜像流并安装到空闲槽位，
使 App 的落位方式从「烧录器刷固件」变为「设备自己安装」。
接收协议（与 tools/pack_app.py 的输出直接对接）：

### `int32 arkrtos_installer_init(void);`

```c
int32 arkrtos_installer_init(void);
```

**初始化并注册安装任务**
**返回**：成功返回任务号（>0）；INSTALLER_ENABLE 为 0 时返回 0
需在调度启动之前调用（建议跟在 arkrtos_loader_scan() 之后）。
开启内核 Shell（SHELL_ENABLE == 1）时不要调用本函数：常驻安装任务
会与控制台抢同一个串口 FIFO，此时改用 arkrtos_installer_run_once()
由 `install` 命令触发一次性窗口，串行占用串口。

### `int32 arkrtos_installer_run_once(int32 dev, uint32 timeout_ms);`

```c
int32 arkrtos_installer_run_once(int32 dev, uint32 timeout_ms);
```

**在指定设备上接收并安装一个镜像（阻塞式，带超时）**
- `dev`：已打开的镜像接收设备句柄（控制台复用同一个句柄）
- `timeout_ms`：等待镜像头的超时（ms）；超时后清空接收状态并返回
**返回**：成功返回槽位号（>=0），失败返回 ARKRTOS_LOADER_ERR_x
与常驻任务共用同一套同步/校验/落盘逻辑，区别只在调用方式：
本函数在一个任务上下文内同步跑完「等头 → 落盘 → 按自启标志启动」，
期间调用方不应再去读同一个设备。
是否自启由镜像头 flags（ARKRTOS_APP_FLAG_AUTOSTART）决定。

### `int32 arkrtos_installer_from_file(const char *path);`

```c
int32 arkrtos_installer_from_file(const char *path);
```

**Install an .svcapp that is already sitting in the mounted volume**
- `path`：absolute path inside the mounted volume, e.g. "/APP_DEMO.svcapp"
**返回**：slot id (>=0) on success, ARKRTOS_LOADER_ERR_x on failure
This is the "install it from the device's own storage" entrance:
the image is read in chunks from littlefs and handed to the same
streaming loader the serial window uses, so no image ever has to
fit in RAM. A mounted volume is required; with none mounted it
returns ARKRTOS_LOADER_ERR_PARAM rather than guessing.
Whether the image starts is decided by the header flags, exactly as
on the serial path and at boot - one rule, three entrances.

## kernelsrc/include/arkrtos_irq.h

**内核中断核心：线号账本 + 控制器登记 + 处理器分发**
这个文件只回答一个问题：**一条中断线由谁处理**。
在它之前内核里没有这个答案：每个 port 都把自己的中断源写死在异常
入口里 —— A7 只认节拍 PPI，别的一律记 spurious（`arkrtos_port.c`

### `typedef int32 (*arkrtos_irq_fn)(uint32 irq, void *arg);`

```c
typedef int32 (*arkrtos_irq_fn)(uint32 irq, void *arg);
```

**中断处理器**
- `irq`：线号（全局编号，与控制器表里的 base 同一坐标系）
- `arg`：挂处理器时给的参数（驱动上下文指针）
**返回**：0 = 认领（我处理了）；非 0 = 不是我（内核记 unclaimed）
> 说明：在关中断上下文里调用：不得阻塞、不得睡眠、不得切任务。

### `typedef struct {`

```c
typedef struct {
```

**中断控制器描述（线性域）**
一个控制器负责 [base, base+lines) 这一段线号。三个回调里只有
set_enabled 是必须的：应答（EOI / 清挂起）在某些控制器上是例外
语义（A7 的 GIC 用 GICC_EOIR，Cortex-M 的 NVIC 写 ICPR），而有的
控制器根本没有应答寄存器（写使能位即清）。给 NULL 表示"不需要"，
由 port 在自己的异常出口补上 —— **不要**为了填满结构体而写一个
空实现，那会让"忘记应答"看起来像"应答过了"。

### `int32 (*set_enabled)(uint32 irq, int32 on);`

```c
int32 (*set_enabled)(uint32 irq, int32 on);
```

使能/关闭一条线。on != 0 = 使能；0 = 关闭。0 = 成功，负 = 拒绝。

### `int32 (*ack)(uint32 irq);`

```c
int32 (*ack)(uint32 irq);
```

应答一条线（EOI / 清挂起）。可空。0 = 成功，负 = 拒绝。

### `typedef struct {`

```c
typedef struct {
```

**运行期账本（顺序固定，shell 与门禁按下标读）**

### `int32 arkrtos_irq_chip_register(const arkrtos_irq_chip_t *chip);`

```c
int32 arkrtos_irq_chip_register(const arkrtos_irq_chip_t *chip);
```

**登记一个中断控制器**
**返回**：0 成功；-1 参数非法；-4 与已登记区间重叠或同名；-6 控制器表满
区间重叠一律拒绝：两条线号被两个控制器同时认领，之后谁使能、
谁应答就取决于查表顺序 —— 那正是最难查的一类竞态。

### `int32 arkrtos_irq_chip_unregister(const arkrtos_irq_chip_t *chip);`

```c
int32 arkrtos_irq_chip_unregister(const arkrtos_irq_chip_t *chip);
```

**注销控制器**
**返回**：0 成功；-1 参数非法；-5 还有线挂着处理器（先 detach 再注销）
「先挂线后注销」必须被拒绝：否则线号账本里留下指向已消失控制器的
条目，下一次 dispatch 会回 -3，而驱动以为自己的处理器还在。

### `int32 arkrtos_irq_attach(uint32 irq, arkrtos_irq_fn fn, void *arg, con`

```c
int32 arkrtos_irq_attach(uint32 irq, arkrtos_irq_fn fn, void *arg, const char *name);
```

**为一条线挂处理器（等价 Linux request_irq 的核心部分）**
- `irq`：线号
- `fn`：处理器（不得为空）
- `arg`：传给处理器的参数
- `name`：名字（静态字符串，只存指针；用于 shell 与调试打印）
**返回**：0 成功；-1 参数非法；-2 线号越界；-3 没有控制器覆盖；-4 已挂
挂上即**上使能**（与 Linux request_irq 的 irq_startup 同口径：
驱动不需要再自己 enable 一次）。屏蔽嵌套深度复位为 0。
name 传 NULL 时用 "?"，不为它分配内存。

### `int32 arkrtos_irq_detach(uint32 irq);`

```c
int32 arkrtos_irq_detach(uint32 irq);
```

**摘掉处理器并关这条线**
**返回**：0 成功；-2 线号越界；-5 该线没有挂处理器
无论屏蔽嵌套深度是多少都先关线再清账：留着一条"已关但还有处理器"
的线，下一次有人 attach 时会因为 -4 失败，很难看出是谁没摘干净。

### `int32 arkrtos_irq_enable(uint32 irq);`

```c
int32 arkrtos_irq_enable(uint32 irq);
```

**允许这条线中断（嵌套计数减一，减到 0 才真正开）**
**返回**：0 成功；-2 越界；-5 未挂或已经开过（enable 次数多于 disable）
语义照 Linux：disable_irq 可以嵌套，成对调用才恢复。enable 多于
disable 是调用方的记账错误，返回 -5 而不是静默加一 —— 后者会让
「忘了 disable」永远看不出来。

### `int32 arkrtos_irq_disable(uint32 irq);`

```c
int32 arkrtos_irq_disable(uint32 irq);
```

**屏蔽这条线中断（嵌套计数加一，第一次才真正关）**
**返回**：0 成功；-2 越界；-5 未挂

### `uint32 arkrtos_irq_attached(uint32 irq);`

```c
uint32 arkrtos_irq_attached(uint32 irq);
```

**这条线当前是否挂了处理器（1 = 是）**

### `uint32 arkrtos_irq_is_masked(uint32 irq);`

```c
uint32 arkrtos_irq_is_masked(uint32 irq);
```

**这条线当前是否在屏蔽态（嵌套计数 > 0；1 = 屏蔽）**

### `const char *arkrtos_irq_name(uint32 irq);`

```c
const char *arkrtos_irq_name(uint32 irq);
```

**这条线的名字；没挂或越界返回 NULL**

### `int32 arkrtos_irq_dispatch(uint32 irq);`

```c
int32 arkrtos_irq_dispatch(uint32 irq);
```

**分发一条中断线（由 port 的异常入口在读到线号后调用）**
- `irq`：线号
**返回**：ARKRTOS_IRQ_HANDLED(0) 处理器认领了；
ARKRTOS_IRQ_UNHANDLED(1) 线上没人，或处理器说"不是我"；
负值：线号越界（-2）、没有控制器（-3）、处理器返回了负值（-1）
**应答语义**：控制器给了 `ack` 回调时，本函数在返回前调用它 ——
无论有没有人认领。这是「不吞中断」的口径：一条没人管的线也必须
EOI，否则电平型中断会在异常出口立刻重新挂起，形成活锁。
控制器**没有**给 ack 回调时，返回值告诉 port 自己去应答：
rc >= 0 时 port 仍需自行 EOI（见各 port 的注释）。

### `int32 arkrtos_irq_stats(arkrtos_irq_stats_t *out);`

```c
int32 arkrtos_irq_stats(arkrtos_irq_stats_t *out);
```

**读账本；out 为空返回 -1**

### `uint32 arkrtos_irq_max(void);`

```c
uint32 arkrtos_irq_max(void);
```

**全局线号上限（= 账本长度），供 shell/驱动算边界**

### `int32 arkrtos_irq_reset(void);`

```c
int32 arkrtos_irq_reset(void);
```

**清空账本（只允许在没有任何控制器与处理器时调用）**
**返回**：0 成功；-5 还有控制器或处理器挂着
宿主用例在每段之间复位；目标上在 irq_init 之前也置位。带守卫是
因为「清空一半」会让后面的用例看到上一个用例的残账。

### `typedef struct {`

```c
typedef struct {
```

**App 中断账本（顺序固定，shell 与门禁按下标读）**

### `int32 arkrtos_app_irq_register_internal(uint32 irq, int (*handler)(int`

```c
int32 arkrtos_app_irq_register_internal(uint32 irq, int (*handler)(int, void *arg), void *arg, uint32 plv);
```

**为一个 App 注册一条中断线（SVC 0x24 的内核侧实现）**
- `irq`：线号
- `handler`：App 侧的处理器 `int (*)(int irq, void *arg)`，VA 必须落在
调用者自己的代码窗口内
- `arg`：传给处理器的参数（设备上下文 VA，落在 App 窗口内）
- `plv`：发起注册的调用者特权级（port 从 trap 帧读，硬证据）
**返回**：ARKRTOS_APP_IRQ_OK 或负错误码
只接受 plv == 3 的调用者。成功即把线挂上并使能（与
arkrtos_irq_attach 同口径）。

### `int32 arkrtos_app_irq_unregister(uint32 irq);`

```c
int32 arkrtos_app_irq_unregister(uint32 irq);
```

**注销一条 App 中断线（只允许注册它的那个空间调用）；0 或负错误码**

### `uint32 arkrtos_app_irq_owner(uint32 irq);`

```c
uint32 arkrtos_app_irq_owner(uint32 irq);
```

**这条线注册在哪个空间；没注册返回 0xFFFFFFFF**

### `int32 arkrtos_app_irq_stats_get(arkrtos_app_irq_stats_t *out);`

```c
int32 arkrtos_app_irq_stats_get(arkrtos_app_irq_stats_t *out);
```

**读账本；out 为空返回 -1**

### `void arkrtos_app_irq_release_space(uint32 space);`

```c
void arkrtos_app_irq_release_space(uint32 space);
```

**空间退出时摘掉它注册的全部线（进程收尸路径调用）**

### `uint32 arkrtos_app_irq_pump(void);`

```c
uint32 arkrtos_app_irq_pump(void);
```

**处理一轮 pending（服务任务与宿主用例共用）**
**返回**：1 = 还有 pending 因 busy 未投递，调用方应稍后重试；0 = 本轮清空

### `int32 arkrtos_app_irq_start(void);`

```c
int32 arkrtos_app_irq_start(void);
```

**懒建服务任务与信号量（首次注册时调用）；0 = 就绪，负 = 失败**

### `int32 arkrtos_app_irq_reset(void);`

```c
int32 arkrtos_app_irq_reset(void);
```

**复位（只允许在没有任何在册项时调用）；0 或 -5**

## kernelsrc/include/arkrtos_layout.h

**Kernel-side layout resolution: reads the device-side configuration**
record (if any), validates it and publishes the effective layout.
Called once during boot, right after arkrtos_ptable_init() and before
the pool is scanned: the loader, the installer and the shell all ask

### `void   arkrtos_layout_init(void);`

```c
void   arkrtos_layout_init(void);
```

**Resolve the effective layout and publish it into the partition table.**
Order: start from the compile-time default layout, then try to load
and validate the device-side record; a valid record overrides the
default, anything else (absent / bad magic / bad CRC / hw mismatch /
illegal slot table) keeps the default and stores a reason code that
the shell prints. Never returns an error: a device without a usable
layout still boots.
> 说明：Must be called after arkrtos_ptable_init() (it writes partition-table
fields) and before the pool scan (the scan uses the mode).

### `void   arkrtos_layout_apply_runtime(void);`

```c
void   arkrtos_layout_apply_runtime(void);
```

**Apply the runtime knobs of the effective configuration.**
Called at the end of arkrtos_layout_init(). Only the knobs this
kernel build really honours are applied -- today the log level
and the crash-restart budget, both of which the shared
partition table then carries for the Loader. Every other knob
in the record is rejected by arkrtos_layout_validate() with
ARKRTOS_CFG_ERR_NOT_IMPL rather than accepted and ignored: a
configuration that says one thing and makes the device do
another is the hardest kind of problem to find later.

### `const arkrtos_cfg_slot_t *arkrtos_layout_slots(void);`

```c
const arkrtos_cfg_slot_t *arkrtos_layout_slots(void);
```

**Effective fixed-slot table (ARKRTOS_CFG_SLOT_MAX entries, type 0 = unused).**

### `const arkrtos_cfg_slot_t *arkrtos_layout_slot(uint32 index);`

```c
const arkrtos_cfg_slot_t *arkrtos_layout_slot(uint32 index);
```

**One entry of the effective table, or 0 when index is out of range.**

### `int32  arkrtos_layout_slot_by_base(uint32 addr);`

```c
int32  arkrtos_layout_slot_by_base(uint32 addr);
```

**Index of the fixed slot whose Flash range contains addr.**
**返回**：Slot index, or -1 when no fixed slot covers addr.

### `const char *arkrtos_layout_reason_text(uint32 reason);`

```c
const char *arkrtos_layout_reason_text(uint32 reason);
```

**Human-readable name of a validation reason code (ASCII, for the shell).**

### `int32  arkrtos_layout_default_volume(const char **dev, uint32 *base, u`

```c
int32  arkrtos_layout_default_volume(const char **dev, uint32 *base, uint32 *size);
```

**The board's default file-system volume: device name, offset, size.**
布局层回答"板载默认卷在哪"，文件系统门面只负责挂载，不需要知道机内
还放了什么（因此也不必 include 分区头）。三元组来自
config/arkrtos_partition.h 的 ARKRTOS_FS_DEV_NAME / _BASE / _SIZE。
- `dev`：out: NUL-terminated block-device name (not written on failure)
- `base`：out: volume offset inside that device
- `size`：out: volume size in bytes
**返回**：0 = a volume is configured; 1 = this board has none
(ARKRTOS_FS_SIZE == 0, which is a compile-time fact, not a run-time
probe); -1 = a null pointer was passed

### `uint32 arkrtos_layout_validate(const arkrtos_cfg_record_t *rec);`

```c
uint32 arkrtos_layout_validate(const arkrtos_cfg_record_t *rec);
```

**Validate a record: identity, CRC, hardware match and the whole slot table.**
**返回**：ARKRTOS_CFG_OK or one of the ARKRTOS_CFG_ERR_x codes.
> 说明：The slot table is checked against the kernel's own pool and RAM bounds,
so a record prepared for another board or another memory map is rejected
instead of being applied.

### `int32  arkrtos_layout_write(const uint8 *record, uint32 len, uint32 *p`

```c
int32  arkrtos_layout_write(const uint8 *record, uint32 len, uint32 *p_erased);
```

**Append a validated record to the CONFIG region and adopt it.**
- `record`：exactly ARKRTOS_CFG_RECORD_SIZE bytes as produced by tools/arkrtos_layout.py
- `len`：must equal ARKRTOS_CFG_RECORD_SIZE
- `p_erased`：optional: set to 1 when the region had to be erased first
**返回**：>= 0 = record index written, < 0 = error (see the ARKRTOS_LAYOUT_ERR_x codes)
The kernel stamps seq and hw_compat_id itself and recomputes the CRC,
so a host that sends a slightly stale hw id still gets a record that
matches this kernel. If the region is full it is erased once and
writing restarts at offset 0; a reset during that single erase falls
back to the default layout instead of losing the device.

### `int32  arkrtos_layout_erase(void);`

```c
int32  arkrtos_layout_erase(void);
```

**Erase the CONFIG region and fall back to the compile-time default layout.**
**返回**：0 on success, < 0 on error.

### `int32  arkrtos_layout_read(arkrtos_cfg_record_t *out, uint32 *p_seq);`

```c
int32  arkrtos_layout_read(arkrtos_cfg_record_t *out, uint32 *p_seq);
```

**Read the live record (highest valid seq) from the CONFIG region.**
- `out`：destination buffer
- `p_seq`：optional: seq of the record that was read
**返回**：0 on success, < 0 when the region holds no valid record.

### `uint32 arkrtos_layout_crc(const arkrtos_cfg_record_t *rec);`

```c
uint32 arkrtos_layout_crc(const arkrtos_cfg_record_t *rec);
```

**CRC32 of a record with its crc32 field taken as zero (zlib-compatible).**

## kernelsrc/include/arkrtos_layout_def.h

**On-device layout + runtime configuration record. This is the single**
persistent place where a device's install strategy (fixed slots vs.
automatic placement), its fixed slot table and a small set of runtime
knobs are stored, so a customer can configure a board without

### `typedef struct {`

```c
typedef struct {
```

**One fixed slot: Flash placement + RAM window of a headed or bare image.**

### `typedef struct {`

```c
typedef struct {
```

**The persistent layout + runtime configuration record (512 bytes, no padding).**

## kernelsrc/include/arkrtos_linux_abi.h

**Linux 系统调用 ABI 兼容层（带 MMU / MPU 目标上的 ELF 程序）**
这里只回答一个问题：一个按 Linux 约定发起系统调用的**静态链接**
可执行文件，能不能在 Ark 的 ELF 用户任务里跑起来。答案是"能跑
一个最小集合"，不是"支持 Linux"：

### `int32 arkrtos_linux_abi_try(void *p_svc_ctx);`

```c
int32 arkrtos_linux_abi_try(void *p_svc_ctx);
```

**在 SVC 入口尝试按 Linux ABI 处理本次调用**
- `p_svc_ctx`：系统调用上下文（SVC_Server 收到的那一个）
**返回**：1 = 已处理（返回值已写回 a0）；0 = 不是 Linux 调用，交给 Ark 号表
必须在 Ark 自己的 switch 之前调用。判定完全由 port 层给出，
内核不感知寄存器布局；本函数也不会把 Ark 的 0x10..0x22 吃掉。

### `uint32 arkrtos_linux_abi_stat(uint32 which);`

```c
uint32 arkrtos_linux_abi_stat(uint32 which);
```

**读计数器（内核 / shell 用）**
- `which`：0 = 已处理，1 = 未知号（-ENOSYS），2 = 用户指针被拒，
3 = 其它失败，4 = mprotect 调用（关档接受但不强制、开档真改页）
**返回**：计数值

### `uint32 arkrtos_linux_abi_nr_slots(void);`

```c
uint32 arkrtos_linux_abi_nr_slots(void);
```

**已用槽数（前缀 [0, 返回值) 有效，按首次出现顺序）**

### `uint32 arkrtos_linux_abi_nr_slot(uint32 idx, uint32 *p_nr);`

```c
uint32 arkrtos_linux_abi_nr_slot(uint32 idx, uint32 *p_nr);
```

**读第 idx 个槽**
- `idx`：槽下标
- `p_nr`：出参：系统调用号（可为 NULL）
**返回**：该号的调用次数；越界返回 0

### `uint32 arkrtos_linux_abi_nr_overflow(void);`

```c
uint32 arkrtos_linux_abi_nr_overflow(void);
```

**槽用满之后未记名的调用次数（不静默丢）**

### `uint32 arkrtos_linux_abi_fail_slots(void);`

```c
uint32 arkrtos_linux_abi_fail_slots(void);
```

**环里现有几条（<= 环长）**

### `uint32 arkrtos_linux_abi_fail_count(void);`

```c
uint32 arkrtos_linux_abi_fail_count(void);
```

**累计失败次数（单调，用来判断环有没有绕过圈）**

### `uint32 arkrtos_linux_abi_fail(uint32 idx, uint32 *p_nr, int32 *p_ret, `

```c
uint32 arkrtos_linux_abi_fail(uint32 idx, uint32 *p_nr, int32 *p_ret, uint32 *p_arg);
```

**读环里第 idx 条（0 = 最老）**
- `idx`：下标
- `p_nr`：出参：系统调用号（可为 NULL）
- `p_ret`：出参：返回值（负数，可为 NULL）
- `p_arg`：出参：a0..a2 三个实参（可为 NULL，指向 >=3 个 uint32）
**返回**：1 = 有效；0 = 越界

### `uint32 arkrtos_linux_abi_sigio_pgrp_refused(void);`

```c
uint32 arkrtos_linux_abi_sigio_pgrp_refused(void);
```

**读「进程组主人被拒」计数（T40，仅 SIGIO 档）**
**返回**：进程组目标因不存在被 -ESRCH 拒绝的累计次数（T88 起进程组本身被接受，
仅目标不存在才拒；保留该接口兼容旧读数）；reset 清零

### `uint32 arkrtos_linux_abi_sigio_sent(void);`

```c
uint32 arkrtos_linux_abi_sigio_sent(void);
```

**读「SIGIO 真投递」计数（T40/T89，仅 SIGIO 档）**
**返回**：管道变可读时向主人（PID 或 PGRP 扇出命中成员）真投出去的 SIGIO 次数；reset 清零

### `void arkrtos_linux_abi_reset(void);`

```c
void arkrtos_linux_abi_reset(void);
```

**清空每次 exec 都必须重置的状态（进程槽的 fd 表/信号状态、堆游标）**
由 ELF 装载器在起跑前调用：exec 换的是当前任务的镜像，fd 表按
进程分槽（fork 关档只有槽 0，等价于旧版那张全局表），这里逐槽
清空，并把槽位与任务号的映射一起复位，下一个进 ABI 的任务重新
惰性分配。上一次留下的句柄与信号处理函数不该被下一次继承。

### `void arkrtos_linux_abi_on_task_exit(int32 task_id);`

```c
void arkrtos_linux_abi_on_task_exit(int32 task_id);
```

**任务退出时由内核收尸路径调用（fork 记账收尾 + 唤醒等它的父进程）**
- `task_id`：刚被置为 INVALID 的任务号
只有 ARKRTOS_USE_LINUX_FORK=1 时才有实体：
- 把「正在等这个子进程」的父进程从等待里唤醒（父进程 blocked
in wait4 时才会被唤醒，别的等待原因不动）；
- 按 Linux 的做法给父进程置一个 SIGCHLD 待投递位（默认动作是
忽略，与 Linux 一致，不会把没装处理函数的父进程弄死）；
- 放掉这个进程自己的 fd/信号状态槽（管道引用计数随之递减）。
调用点在 status 已置 INVALID、退出码已写好之后，被唤醒的父进程
读到的必然是终态。fork 关档时本函数编译成空宏，内核侧调用点也在
#if 里，默认档不产生任何符号与体积。

### `uint32 arkrtos_linux_abi_rseq_preempt(void *p_frame);`

```c
uint32 arkrtos_linux_abi_rseq_preempt(void *p_frame);
```

**rseq_cs 的中止点：port 在**真正**切换任务之前调用（LA64 是 la_trap_c**
的出口结算处，且只在被打断的是用户态时）
- `p_frame`：被打断上下文的 trap 帧（用户 PC 就在里面）
**返回**：1 = 真把 PC 改到了 abort_ip；0 = 这一帧不需要动
只处理「该任务注册过 rseq、rseq_cs 非 0 且内容可信、PC 落在
[start_ip, start_ip + post_commit) 里」这一种现场；其余一律不动帧。
默认档（ARKRTOS_USE_LINUX_ABI=0）编译成 0，port 里的调用点也在
#if 里，默认镜像不产生符号、不产生费用。

### `uint32 arkrtos_linux_abi_sig_preempt(void *p_frame);`

```c
uint32 arkrtos_linux_abi_sig_preempt(void *p_frame);
```

**抢占式信号投递：port/调度器在「即将把控制权交回用户态、且打断的是**
用户态」的切换点调用（LA64 是 la_trap_c 出口、对称调度是
sms_sym_switch），直接在被打断点的 trap 帧上铺信号帧
- `p_frame`：被打断上下文的 trap 帧
**返回**：恒 0（调用方只关心帧有没有被改）
只投给当前占用本 ABI 进程状态的任务；不跑 job_stop（停止类默认
动作按忽略计数）；默认档（ARKRTOS_USE_LINUX_ABI=0）编译成 0。

### `void arkrtos_linux_abi_rseq_cpu_update(int32 task_id);`

```c
void arkrtos_linux_abi_rseq_cpu_update(int32 task_id);
```

**把当前核号写回指定任务的 rseq.cpu_id / cpu_id_start（Linux 语义）**
- `task_id`：即将在本核开始运行的任务号；<=0 或不合法时什么都不做
调用点在"本核开始跑某任务"处（对称调度 switch_in），那时页表窗口
已切到该任务。任务没注册 rseq 时是空操作。单核档核号恒 0，写回值
与注册时相同，行为不变。

## kernelsrc/include/arkrtos_loader.h

**Ark RTOS App 镜像加载器（分区内加载 / 校验 / 启动 / 搬移 / 卸载）**
负责把 App 镜像写入池内空闲空间，并按镜像头信息校验后拉起为任务。
镜像格式见 arkrtos_app_image.h；分区布局运行期从共享内存分区表获取
（见 arkrtos_ptable.h），本模块不硬编码任何地址。

### `int32 arkrtos_loader_load_buffer(const uint8 *image, uint32 image_len)`

```c
int32 arkrtos_loader_load_buffer(const uint8 *image, uint32 image_len);
```

**从内存缓冲区加载完整 App 镜像**
- `image`：指向镜像起始（含 256 字节头）的缓冲区
- `image_len`：缓冲区长度（字节），必须 >= 镜像总长
**返回**：成功返回槽位号（>=0），失败返回 ARKRTOS_LOADER_ERR_x
与设备流式路径共用同一套判定：校验头 -> 找空闲区 -> 登记槽位 ->
应用重定位并写入 -> CRC 复核 -> 事务提交 -> 置 LOADED。

### `int32 arkrtos_loader_load_dev(int32 dev, uint32 image_len);`

```c
int32 arkrtos_loader_load_dev(int32 dev, uint32 image_len);
```

**从设备流式加载完整镜像（自行同步并读取镜像头）**
- `dev`：已打开的设备句柄（数据从镜像头之前开始）
- `image_len`：期望的镜像总长（含头）；传 0 表示由镜像头中的 image_size 决定
**返回**：成功返回槽位号（>=0），失败返回 ARKRTOS_LOADER_ERR_x
> 说明：边读边写 Flash，仅使用固定大小分块缓冲，不要求整镜像驻留 RAM。

### `uint32 arkrtos_loader_scan(void);`

```c
uint32 arkrtos_loader_scan(void);
```

**扫描整个镜像池，把 Flash 中已存在且校验通过的镜像标记为 LOADED**
**返回**：有效（可启动）的 App 数量
槽位状态原本只存在于共享 RAM，重启后会丢失；本函数在启动时按
镜像头魔数 + 硬件兼容签名 + CRC32 重新认定槽位，使“先烧录镜像、
再上电运行”的最小闭环成立。
扫描按分配粒度（ARKRTOS_POOL_ALLOC_UNIT）线性遍历整个池：
遇到带头镜像则按头的 type 归类为 App / 驱动；遇到裸镜像则查编译期
开发槽位表（ARKRTOS_DEV_SLOTn_*）判定类型与跨度。
同时执行断电恢复：
- state = UNCOMMITTED 的副本一律作废（搬移中途掉电）；
- 同一 image_id 出现两份有效副本时保留地址较低的那份。
两者都登记为 INVALID，随后由 arkrtos_loader_reclaim() 擦除回收。

### `uint32 arkrtos_loader_scan_driver(void);`

```c
uint32 arkrtos_loader_scan_driver(void);
```

**扫描镜像池，返回其中的驱动数量**
**返回**：有效（可启动）的驱动数量，0=无有效驱动
与 arkrtos_loader_scan() 共用同一份扫描结果（同一次扫描的驱动视图），
因此两者不区分调用顺序，可各自独立调用。

### `void  arkrtos_loader_slot_hint_set(int32 index);`

```c
void  arkrtos_loader_slot_hint_set(int32 index);
```

**指定下一次安装落在配置槽表的哪一条（-1 = 让内核按类型自己挑）**
- `index`：配置槽表下标（0 .. arkrtos_layout_slot_count()-1），-1 表示不指定
只在固定槽位模式下起作用：这条提示只对**下一次**安装有效，
安装一开始就被消费掉（无论成功与否），不会泄漏到后续安装。
自动选址模式忽略它（同时也会消费掉，避免留下一个陈旧的值）。
> 说明：安装窗口由 shell 调用，提示也由 shell 设置；本接口不加锁，
调用者必须保证同一时刻只有一次安装在进行。

### `int32 arkrtos_loader_slot_hint_get(void);`

```c
int32 arkrtos_loader_slot_hint_get(void);
```

**读取当前的安装槽位提示（-1 = 未指定）。 @see arkrtos_loader_slot_hint_set**

### `int32 arkrtos_loader_reclaim(void);`

```c
int32 arkrtos_loader_reclaim(void);
```

**回收死区：把「不含活镜像的扇区」擦成 0xFF，使空间重新可用**
**返回**：本次擦除的扇区数；负值为 ARKRTOS_LOADER_ERR_x
Flash 擦除粒度是整扇区，因此一个扇区里只要有活镜像就不能擦。
本函数对每个含死字节的扇区执行：
1) 扇区内已无活镜像 -> 直接擦；
2) 扇区内仍有活镜像 -> 先把这些镜像搬到池内最低的已擦除空位
（应用重定位，走 UNCOMMITTED -> VALID 事务），再擦。
搬不动的镜像（正在运行、或没有足够空位）会让该扇区保留死区，
函数跳过它并继续处理其它扇区。卸载/安装后调用一次即可。

### `uint32 arkrtos_loader_pool_free(uint32 *p_largest);`

```c
uint32 arkrtos_loader_pool_free(uint32 *p_largest);
```

**查询池内还剩多少可装镜像的物理空间**
- `p_largest`：非空时写入最长的一段连续空闲字节数
**返回**：所有 0xFF 连续段的总字节数

### `int32 arkrtos_loader_uninstall(uint32 slot);`

```c
int32 arkrtos_loader_uninstall(uint32 slot);
```

**卸载一个镜像：停止任务、注销记录，然后回收它占用的空间**
- `slot`：槽位记录号
**返回**：0=成功，负值为 ARKRTOS_LOADER_ERR_x
正在运行的任务会被先停止（镜像字节仍在 Flash，可再次启动）；
随后注销槽位记录并调用 arkrtos_loader_reclaim() 尽量把空间收回来。
> 说明：卸载是破坏性操作：擦除后镜像不可恢复，需要重新安装。

### `int32 arkrtos_loader_start_driver_slot(uint32 slot);`

```c
int32 arkrtos_loader_start_driver_slot(uint32 slot);
```

**启动指定驱动槽位的驱动**
- `slot`：驱动槽位号
**返回**：成功返回任务号（>0），失败返回 ARKRTOS_LOADER_ERR_x
栈从该镜像分配到的 RAM 块顶部切出；RAM 块由伙伴分配器按镜像头
声明的 ram_size 现算，因此不同镜像永不共用 RAM。

### `int32 arkrtos_loader_start_driver_manual(uint32 slot);`

```c
int32 arkrtos_loader_start_driver_manual(uint32 slot);
```

**驱动槽位的人工重试启动（语义同 arkrtos_loader_start_manual）**
- `slot`：槽位号
**返回**：成功返回任务号（>0），失败返回 ARKRTOS_LOADER_ERR_x

### `int32 arkrtos_loader_start_driver(void);`

```c
int32 arkrtos_loader_start_driver(void);
```

**启动 0 号驱动槽（兼容包装）**
**返回**：成功返回任务号（>0），失败返回 ARKRTOS_LOADER_ERR_x

### `int32 arkrtos_loader_stop_driver_slot(uint32 slot);`

```c
int32 arkrtos_loader_stop_driver_slot(uint32 slot);
```

**停止指定驱动槽位的任务（镜像仍保留在 Flash）**
- `slot`：驱动槽位号
**返回**：0=成功，负值为 ARKRTOS_LOADER_ERR_x

### `uint32 arkrtos_loader_state_driver(uint32 slot);`

```c
uint32 arkrtos_loader_state_driver(uint32 slot);
```

**查询驱动槽位状态**
- `slot`：驱动槽位号
**返回**：ARKRTOS_APP_SLOT_x；槽位非法返回 0xffffffff

### `int32 arkrtos_loader_load_dev_hdr(int32 dev, const arkrtos_app_header_`

```c
int32 arkrtos_loader_load_dev_hdr(int32 dev, const arkrtos_app_header_t *p_hdr, uint32 image_len);
```

**从设备流式加载（镜像头已由调用方读出）**
- `dev`：已打开的设备句柄，位置正好在镜像头之后
- `p_hdr`：已读出的镜像头（调用方已完成魔数同步）
- `image_len`：期望镜像总长（含头），传 0 表示由镜像头决定
**返回**：成功返回槽位号（>=0），失败返回 ARKRTOS_LOADER_ERR_x
本函数是**唯一的安装实现**，其余安装入口均为其薄包装。流程：
1) 校验头部（魔数 / 类型 / 兼容签名 / 长度 / 入口 / 重定位表）；
2) 在池内找一段足够大的已擦除空间（首适配，天然紧邻排列）；
3) 登记槽位（INSTALLING）；
4) 写入镜像头（state=UNCOMMITTED）；
5) 流式接收重定位表并落盘；
6) 流式接收负载，逐块按 delta 打补丁后落盘（每块回一个 ACK）；
7) CRC32 复核（头按 crc32/state 归零计算）；
8) 唯一的一个字写入：state = VALID，提交完成；
9) 置 LOADED 并清零故障计数，返回槽位号；自启标志不在本函数内
写入，由调用方（安装模块）按镜像头 flags 填槽位表。
供安装任务使用：先逐字节同步到镜像头魔数，再把头交本函数延续。

### `int32 arkrtos_loader_load_driver(int32 dev, uint32 image_len);`

```c
int32 arkrtos_loader_load_driver(int32 dev, uint32 image_len);
```

**从设备安装驱动镜像（自行读头）**
- `dev`：已打开的设备句柄，位置在镜像头之前
- `image_len`：期望镜像总长（含头），传 0 表示由镜像头决定
**返回**：成功返回驱动槽位号（>=0），失败返回 ARKRTOS_LOADER_ERR_x
> 说明：镜像头的 type 必须为 ARKRTOS_APP_TYPE_DRIVER。

### `int32 arkrtos_loader_load_driver_dev(int32 dev, const arkrtos_app_head`

```c
int32 arkrtos_loader_load_driver_dev(int32 dev, const arkrtos_app_header_t *p_hdr, uint32 image_len);
```

**从设备安装驱动镜像（镜像头已由调用方读出）**
**返回**：成功返回驱动槽位号（>=0），失败返回 ARKRTOS_LOADER_ERR_x
校验 hdr.type 为 DRIVER 后转交 arkrtos_loader_load_dev_hdr()。

### `int32 arkrtos_loader_on_fault(int32 task_id);`

```c
int32 arkrtos_loader_on_fault(int32 task_id);
```

**按“崩溃重启上限”策略处理 App 任务故障**
- `task_id`：发生故障的任务号
**返回**：1=已达上限并已禁用该 App，0=未达上限（调用方应恢复/重启该 App），
-1=不属于任何槽位（内核任务，调用方沿用默认处理）
计数按槽位累计（从分区表反查 task_id 归属）：故障一次加一，
达到 APP_CRASH_RESTART_MAX 后将该槽位置为 INVALID 并让任务脱离调度。
重新安装镜像时计数清零。
> 说明：计数由 arkrtos_crash 记账：共享 RAM 里的 slot_crash_cnt 只反映本次上电，
跨复位活下来的那份在共享 RAM 尾部的 UNINIT 区（CRASH_LOG_BASE）里，
开机由 arkrtos_crash_scan_apply() 采用，因此“崩溃导致整机复位”的启动环
也能被挡住（上限一到即保持禁用、不再自启）。只有掉电才清零。

### `int32 arkrtos_loader_start(uint32 slot);`

```c
int32 arkrtos_loader_start(uint32 slot);
```

**把已加载的槽位拉起为任务（按槽位类型自动分流 App / 驱动）**
- `slot`：槽位号
**返回**：成功返回任务号（>0），失败返回 ARKRTOS_LOADER_ERR_x
> 说明：这个门不接受被内核禁用的槽位：禁用的意思是“除非有人明确要求，
否则别再自己跑起来”。控制台的人工重试用 arkrtos_loader_start_manual()。

### `int32 arkrtos_loader_swap(uint32 old_slot, uint32 new_slot);`

```c
int32 arkrtos_loader_swap(uint32 old_slot, uint32 new_slot);
```

**App 的无缝升级：让 old_slot 里正在跑的任务改跑 new_slot 里的镜像**
- `old_slot`：正在运行（RUNNING）的槽位
- `new_slot`：已装好、未启动（LOADED）的槽位
**返回**：0=已挂上（在目标任务的下一次系统调用里落地）；负值为
ARKRTOS_LOADER_ERR_x（PARAM / STATE）或 ARKRTOS_SWAP_ERR_x
A/B 双 Flash 槽：新镜像由普通的 `app install` 写进第二个槽（它自带
一块自己的 RAM 块），切换在系统调用点就地完成，不重启任务、不擦写
Flash。旧的代码镜像与 RAM 块**保留**，旧槽退回 LOADED —— 那正是
A/B 的另一半：回滚就是把两者反过来再切一次。
> 说明：两块 RAM 必须一样大、槽位类型必须同类：整块搬运的前提。数据段不重置
（这正是「无缝」的含义），因此新版本必须能接受旧版本留下的数据布局。
> 说明：同时只允许一份在途，且与小程序的热切换共用一个内核挂起槽。

### `int32 arkrtos_loader_swap_take(void *p_exc_ctx, int32 task_id);`

```c
int32 arkrtos_loader_swap_take(void *p_exc_ctx, int32 task_id);
```

**App 热切换的落地钩子（由 SVC_Server 在分派之前调用）**
- `p_exc_ctx`：硬件异常栈帧（SVC 入口的 p_svc_ctx）
- `task_id`：当前任务号
**返回**：0=与本模块无关（或已拒绝并清账）；1=已切换（这一帧已是新镜像的入口）

### `int32 arkrtos_loader_check_install(const arkrtos_app_header_t *p_hdr);`

```c
int32 arkrtos_loader_check_install(const arkrtos_app_header_t *p_hdr);
```

**安装前的版本把关：同一 image_id 的已装副本不允许被「不更高」的版本覆盖**
- `p_hdr`：待安装镜像的镜像头（调用方已完成魔数同步与基本校验）
**返回**：0=可以安装；负值为 ARKRTOS_LOADER_ERR_x
三态判定，只按「同一 image_id」比对（image_id 是负载身份，
同一应用两次打包只有版本号不同、image_id 相同）：
- 版本号高于已装最高版本 -> 放行（升级）；
- 版本号相同且 image_size / crc32 也相同 -> ERR_DUP（重复副本）；
- 其余（降级回灌、同版本重建）-> ERR_VERSION。
只统计 state 为 LOADED / RUNNING 的副本：被崩溃终局策略禁用
（INVALID）的副本不算「已装」——重装同一版本正是恢复手段。
> 说明：安装路径在写入任何字节之前调用本函数；上电扫描与搬移不调用。

### `int32 arkrtos_loader_start_manual(uint32 slot);`

```c
int32 arkrtos_loader_start_manual(uint32 slot);
```

**控制台口径的启动：与 arkrtos_loader_start() 是同一道门，多一个人工重试**
- `slot`：槽位号
**返回**：成功返回任务号（>0），失败返回 ARKRTOS_LOADER_ERR_x
若该槽位是被崩溃终局策略禁用的，先用启动扫描的同一套校验
（arkrtos_loader_accept）复验镜像：镜像仍然可用才清掉禁用与计数
（这是操作者说“重新开始”）；复验不过就保持禁用并返回 ERR_STATE。
悄悄放行一个已经损坏的镜像，比它被禁用更糟。

### `int32 arkrtos_loader_stop(uint32 slot);`

```c
int32 arkrtos_loader_stop(uint32 slot);
```

**停止槽位对应的任务（镜像仍保留在 Flash）**
- `slot`：槽位号
**返回**：0=成功，负值为 ARKRTOS_LOADER_ERR_x

### `uint32 arkrtos_loader_state(uint32 slot);`

```c
uint32 arkrtos_loader_state(uint32 slot);
```

**查询槽位状态**
- `slot`：槽位号
**返回**：ARKRTOS_APP_SLOT_x；槽位非法返回 0xffffffff

### `uint32 arkrtos_loader_start_autostart_driver(void);`

```c
uint32 arkrtos_loader_start_autostart_driver(void);
```

**按各驱动槽的自启标志批量启动驱动**
**返回**：实际启动的驱动数量
自启标志在扫描时由镜像头 flags 回填（裸镜像取开发槽位表配置）。
未设自启的驱动不会被拉起，需由上层（如 shell 的 drv start）显式启动。
必须在 arkrtos_loader_scan_driver() 之后调用。

### `uint32 arkrtos_loader_start_autostart(void);`

```c
uint32 arkrtos_loader_start_autostart(void);
```

**按各 App 槽的自启标志批量启动 App**
**返回**：实际启动的 App 数量
与 arkrtos_loader_start_autostart_driver() 同口径。
必须在 arkrtos_loader_scan() 之后调用。

### `int32 arkrtos_loader_check_header(const arkrtos_app_header_t *p_hdr, c`

```c
int32 arkrtos_loader_check_header(const arkrtos_app_header_t *p_hdr, const uint32 *p_rel, uint32 types_mask);
```

**校验镜像头：字段级约束 + 重定位表表体合法性**
- `p_hdr`：镜像头（调用方已读进可寻址内存）
- `p_rel`：重定位表表体地址；传 0 表示表体此刻还不在可寻址的地方，
此时只校字段，调用方必须在表体可用后补一次带地址的调用
- `types_mask`：接受的镜像类型位掩码（`ARKRTOS_APP_TYPE_MASK_x`）
**返回**：0=通过，负值为 ARKRTOS_LOADER_ERR_x
> 说明：表体校验覆盖：条目数上限、编码版本、`payload_offset` 自洽、每个条目的
对齐要求与「落在负载范围内」、以及偏移必须升序。这些规则只能有一份，
否则「池内安装」与「小程序装载」会对同一个文件给出不同判定。

### `uint32 arkrtos_loader_reloc_apply(uint8 *buf, uint32 buf_off, uint32 l`

```c
uint32 arkrtos_loader_reloc_apply(uint8 *buf, uint32 buf_off, uint32 len, const arkrtos_app_header_t *p_hdr, const uint32 *p_rel, uint32 *p_idx, uint32 delta_rom, uint32 delta_ram);
```

**给一段负载打重定位补丁，并给出本段可安全落盘的末尾**
- `buf`：装载缓冲（对应镜像内偏移 buf_off 起的连续 len 字节）
- `buf_off`：该缓冲在**镜像内**的起始偏移（不是内存地址）
- `len`：缓冲长度
- `p_hdr`：镜像头（提供表项数与两条标称基址）
- `p_rel`：重定位表表体（可以是整表，也可以是一段滑动窗口，只要
`p_rel[idx]` 是第 idx 条全局条目）
- `p_idx`：表前进指针（跨调用必须复用同一个变量）
- `delta_rom`：给 ROM 类表项叠加的增量
- `delta_ram`：给 RAM 类表项叠加的增量
**返回**：本段可以落盘的末尾偏移（镜像内）。正常等于 buf_off + len；若段尾
恰好切开一条 8 字节指令类表项，则等于该表项起始偏移，调用方必须把
这段之后的字节留到下一段开头一起处理。
> 说明：表项按偏移升序，所以只需要一个前进指针；但返回的"可落盘末尾"不是
可选的：忽略它会让被切开的表项在下一次调用里落到
「偏移落在本段之前」那条防御分支上而**静默丢掉一次修补**。

### `uint32 arkrtos_loader_crc_header(const arkrtos_app_header_t *p_hdr);`

```c
uint32 arkrtos_loader_crc_header(const arkrtos_app_header_t *p_hdr);
```

**算镜像头部（前 256 字节）的 CRC，供流式装载方接续计算**
- `p_hdr`：镜像头（调用方已读进可寻址内存）
**返回**：只覆盖头部 256 字节的 CRC 值（crc32 / state / runtime_ram_base 三个
字段按四个 0 字节代入）
> 说明：完整镜像 CRC = 本值继续喂入「重定位表」与「负载」两段**标称形态**的字节。
小程序的负载是边读边落 RAM、边打补丁的，所以只能在收到字节的那一刻
算 CRC，不能在打完补丁之后再回读——回读的是 relocation 之后的形态，
与打包工具算的标称形态必然不同。

### `#if (ARKRTOS_USE_IMAGE_CRC_RECHECK == 1) int32 arkrtos_loader_crc_rech`

```c
#if (ARKRTOS_USE_IMAGE_CRC_RECHECK == 1) int32 arkrtos_loader_crc_recheck(const uint8 *p_img, uint32 base, uint32 cap, uint32 *p_got);
```

**反算标称形态后复核镜像 CRC（开机/巡检用，SEC-G17）**
- `p_img`：镜像在 Flash 中的起始地址（必须等于 base）
- `base`：镜像落点（槽位基址），用于反算 ROM 类表项的增量
- `cap`：该槽位可读字节数（0 = 不检查）；小于镜像总长时返回 ERR_SIZE
- `p_got`：出参：按标称形态重算出来的 CRC（失败时也会被写，便于报数）
**返回**：0 = 与头里的 crc32 一致；ARKRTOS_LOADER_ERR_CRC = 不一致（真被改坏）；
其他负值为"算不出来"（头字段不成立 / runtime_ram_base 未固化 / 表项退化）
Flash 上躺着的是**打过重定位补丁**的字节，而头里的 crc32 覆盖的是
打包时的标称形态。本函数把两个增量（ROM 与 RAM）从头部字段与当前落点
反算出来，逐表项减回去，再按与打包工具同一套公式重算 CRC 并与头里的
值比对。因此它能在**安装之后**发现静默损坏，而不只是在安装期。
> 说明：返回 ERR_CRC 才是"不合格"；返回其他负值说明这一份镜像当前
无法复核（例如 runtime_ram_base 尚未固化），调用方必须把它
报成"没看到"而不是 PASS —— 两者混同就是假绿。
> 说明：反算沿用打包工具已证明的性质（表项升序、互不重叠）与 32 位
加减互逆，不需要任何额外的落盘记账，因此不改镜像头 ABI。
> 说明：只有 ARKRTOS_USE_IMAGE_CRC_RECHECK 打开时才编入（默认关）。

### `#if ((ARKRTOS_USE_IMAGE_SIGN == 1) && (ARKRTOS_USE_IMAGE_ACCEPT_VERIFY`

```c
#if ((ARKRTOS_USE_IMAGE_SIGN == 1) && (ARKRTOS_USE_IMAGE_ACCEPT_VERIFY == 1)) int32 arkrtos_loader_sign_recheck(const uint8 *p_img, uint32 base, uint32 cap);
```

**认领镜像时重验签名（SEC-G09，需要 IMAGE_SIGN 与 ACCEPT_VERIFY 同时开）**
- `p_img`：镜像在 Flash 中的起始地址（必须等于 base）
- `base`：镜像落点（槽位基址），用于反算 ROM 类表项的增量
- `cap`：可读字节数（0 = 不检查）；小于镜像总长时返回 ERR_SIZE
**返回**：0 = 签名与镜像一致；ARKRTOS_LOADER_ERR_SIGN = 不一致（拒绝认领）；
其他负值为"算不出来"（头字段不成立 / runtime_ram_base 未固化 / 表项退化）
与安装期走同一个流式校验入口（arkrtos_sign_stream_*）与同一份覆盖
规则：先把落盘形态按两个增量反算回标称形态，再逐段喂进去。安装期
验过不等于永远成立——这一档回答的是"池里这一份现在还是不是当初
被签过的那一份"，所以它同时能发现损坏与伪造。
> 说明：只有 ((ARKRTOS_USE_IMAGE_SIGN == 1) &&
(ARKRTOS_USE_IMAGE_ACCEPT_VERIFY == 1)) 时才编入。
> 说明：返回 ERR_SIGN 才是"不合格"；返回其他负值说明这一份当前无法
复核，调用方必须当成"没看到"而不是 PASS——两者混同就是假绿。

### `void arkrtos_loader_halt_image(uint32 task_id);`

```c
void arkrtos_loader_halt_image(uint32 task_id);
```

**硬停同一 RAM 窗口内的所有任务（镜像级停止）**
- `task_id`：该镜像的主任务号（1 起）
> 说明：RAM 窗口就是归属判据：镜像的代码块/数据块由装载方交给主任务，
它自己创建的线程其栈必须落在同一块内（由内核的创建校验保证），
内核内置任务住在内核 RAM 区，永远不会匹配。
池内卸载与小程序停止必须用同一份判据，不能各写一套。

## kernelsrc/include/arkrtos_log.h

**Ark RTOS 内核日志：分级输出 + 运行期过滤（内核侧接口）**
设计沿用 mcu_framework 的 log 组件思路，并补上 Ark RTOS 需要的一环：
- 级别：NONE(0) < ERROR(1) < WARNING(2) < INFO(3) < DEBUG(4)，
数值越大越啰嗦（定义见 arkrtos_log_defs.h，与用户态共用）。

### `void   arkrtos_log_init(void);`

```c
void   arkrtos_log_init(void);
```

**日志模块初始化（打开控制台串口，装载配置里的初始级别）**
需在设备框架初始化之后、调度启动之前调用；重复调用无害。

### `void   arkrtos_log_set_level(uint32 level);`

```c
void   arkrtos_log_set_level(uint32 level);
```

**设置运行期日志级别**
- `level`：ARKRTOS_LOG_NONE..ARKRTOS_LOG_DEBUG
> 说明：超出范围的值不改变当前级别（避免误配导致全体静音）。

### `uint32 arkrtos_log_get_level(void);`

```c
uint32 arkrtos_log_get_level(void);
```

**取当前运行期日志级别**

### `void   arkrtos_log_emit(uint32 level, const char *tag, uint32 line, co`

```c
void   arkrtos_log_emit(uint32 level, const char *tag, uint32 line, const char *msg);
```

**输出一条已完成格式化的日志（内核内部与 SVC 0x19 共用此出口）**
- `level`：级别；高于当前运行期级别时直接丢弃
- `tag`：标签（短字符串，通常是大写模块名）
- `line`：源码行号；用户态传 0 时不打印行号
- `msg`：正文（已格式化，为空时直接返回）

### `int32  arkrtos_log_svc(uint32 level, const char *tag, const char *msg)`

```c
int32  arkrtos_log_svc(uint32 level, const char *tag, const char *msg);
```

**SVC 0x19 的服务入口（用户态 App / 驱动调用）**
- `level`：级别
- `tag`：标签字符串地址（已由分发层校验）
- `msg`：正文地址（已由分发层校验）
**返回**：0=已处理（含被级别过滤），-1=参数非法

### `int32  arkrtos_console_handle(void);`

```c
int32  arkrtos_console_handle(void);
```

**Console device handle, negative while the console is not open**

### `int32  arkrtos_console_is_handle(int32 handle);`

```c
int32  arkrtos_console_is_handle(int32 handle);
```

**Is this handle the console device?**
**返回**：1 = yes, 0 = no

### `int32  arkrtos_console_write(const uint8 *p_data, uint32 len);`

```c
int32  arkrtos_console_write(const uint8 *p_data, uint32 len);
```

**Write one complete output unit atomically**
- `p_data`：byte stream, need not be NUL terminated
- `len`：byte count
**返回**：bytes accepted, -1 when the console is not open

### `uint32 arkrtos_console_tx_drop_count(void);`

```c
uint32 arkrtos_console_tx_drop_count(void);
```

**Console bytes the writer gave up on (real output loss)**
Counts bytes that were still not accepted after the whole wait
budget, i.e. output that never left the MCU.  Distinguishes a
retry (FIFO full, room appeared) from a loss.  Non zero means
the transmit pipe stayed full for the entire budget; raise
ARKRTOS_CONSOLE_TX_WAIT or slow the producers down.

### `int32  arkrtos_console_lock(void);`

```c
int32  arkrtos_console_lock(void);
```

**Take the console across several write calls**
For composite output such as colour escape + prompt + reset.
**返回**：1 = held, 0 = console stayed busy and the caller must not release

### `void   arkrtos_console_unlock(void);`

```c
void   arkrtos_console_unlock(void);
```

**Release the console**
> 说明：Must only be called when arkrtos_console_lock() returned 1.

### `#define ARKRTOS_CONSOLE_LINE_BEGIN()      arkrtos_console_lock()`

```c
#define ARKRTOS_CONSOLE_LINE_BEGIN()      arkrtos_console_lock()
```

**One output line assembled from several raw writes (kernel tasks only)**
arkrtos_board_puts()/putu() 是板级的裸字节出口，它们不加锁：
由几段拼出来的一行（例如演示任务的心跳行）会被「拿着控制台锁
的写者」从中间劈开——内核日志行、Shell 一次命令输出、用户态经
SVC 转发的写都走 arkrtos_console_write()，它们都持锁。所以
自拼行的内核任务必须整行持锁：
int32 held = ARKRTOS_CONSOLE_LINE_BEGIN();
arkrtos_board_puts("[A] round="); ... arkrtos_board_puts("\n");
ARKRTOS_CONSOLE_LINE_END(held);
ARKRTOS_USE_LOG=0 时锁退化为「没拿到」，宏照常展开，调用方直写。
持锁时间必须是一行的量级：不要在锁内做阻塞等待或长计算。
**返回**：1 = 已持有，0 = 控制台一直忙（照写，但不要解别人持有的锁）

### `#define ARKRTOS_CONSOLE_LINE_END(held)    \ do { if((held) != 0) { ark`

```c
#define ARKRTOS_CONSOLE_LINE_END(held)    \ do { if((held) != 0) { arkrtos_console_unlock(); } } while(0)
```

**Release a line taken by ARKRTOS_CONSOLE_LINE_BEGIN()**
- `held`：ARKRTOS_CONSOLE_LINE_BEGIN() 的返回值

### `int32  arkrtos_console_puts(const char *s);`

```c
int32  arkrtos_console_puts(const char *s);
```

**写出一整行（取一次控制台锁，整串交给板级出口）**
「一行 = 一次调用」的推荐写口。与 arkrtos_board_puts() 的区别只有
一点：整串在锁内写完，别人插不进来。示例里的心跳行、报告行都应
走这个入口（或下面的 ARKRTOS_CONSOLE_PRINTF），而不是几次 board
裸写自己拼。
- `s`：NUL 结尾的字符串；板级出口负责 '\n' -> "\r\n"
**返回**：写出的字符数；参数为空返回 ARKRTOS_LOG_ERR_PARAM

### `uint32 arkrtos_console_busy_count(void);`

```c
uint32 arkrtos_console_busy_count(void);
```

**How many times a console unit was written without the lock**
Non zero means the console was busy for longer than the bounded
spin budget; output is intact but may have been spliced.  A
diagnostic counter, not an error path.

### `uint32 arkrtos_log_ring_capacity(void);`

```c
uint32 arkrtos_log_ring_capacity(void);
```

**日志环容量（字节）；0 表示环被编译期关闭**

### `uint32 arkrtos_log_ring_used(void);`

```c
uint32 arkrtos_log_ring_used(void);
```

**环内当前有效的字节数**

### `uint32 arkrtos_log_ring_dump(void (*put)(const char *data, uint32 len,`

```c
uint32 arkrtos_log_ring_dump(void (*put)(const char *data, uint32 len, void *arg), void *arg);
```

**把环内容按「最旧→最新」顺序交给回调（可能分两段调用，跨越环尾）**
- `put`：回调：data/len 为一段连续字节（不保证 NUL 结尾）
- `arg`：透传给回调
**返回**：交给回调的总字节数（= arkrtos_log_ring_used()）

### `void   arkrtos_log_ring_clear(void);`

```c
void   arkrtos_log_ring_clear(void);
```

**清空日志环**

## kernelsrc/include/arkrtos_mempool.h

**Ark RTOS 固定块内存池模块（内核内部头文件）**
把一段**由调用者提供**的内存切成 N 个等长块，分配与释放都是 O(1)：
空闲块用侵入式单链表串起来（空闲块自己的前几个字节存 next），
所以池本身不额外占 RAM，也不需要堆。没有外部碎片，回收不合并。

### `typedef arkrtos_mpool_stat_t arkrtos_mempool_stat_t;`

```c
typedef arkrtos_mpool_stat_t arkrtos_mempool_stat_t;
```

**池的只读快照，供 shell / 自检使用（定义在 arkrtos.h，两侧共用一份）**

### `void  arkrtos_mempool_module_init(void);`

```c
void  arkrtos_mempool_module_init(void);
```

**对象表初始化；由 arkrtos_kernel_init() 调用**

### `int32 arkrtos_mempool_create_internal(const char *name, void *pool, ui`

```c
int32 arkrtos_mempool_create_internal(const char *name, void *pool, uint32 block_size, uint32 block_count);
```

**在一个调用者提供的内存区上创建池**
- `name`：池名，非空，长度 < ARKRTOS_MEMPOOL_NAME_MAX
- `pool`：内存区首地址（调用者保证其生命周期不短于池）
- `block_size`：每块字节数，必须 >= sizeof(void*) 且按指针宽度对齐
- `block_count`：块数，必须 > 0
**返回**：>=0 句柄；-1 参数非法 / 名字重复 / 对象表已满

### `void *arkrtos_mempool_alloc_internal(int32 handle);`

```c
void *arkrtos_mempool_alloc_internal(int32 handle);
```

**取一块；无空闲块时返回 0（不阻塞）**
**返回**：块指针；0 表示当前无空闲块或句柄非法

### `int32 arkrtos_mempool_free_internal(int32 handle, void *p);`

```c
int32 arkrtos_mempool_free_internal(int32 handle, void *p);
```

**归还一块**
**返回**：0 = 归还成功；-1 = 句柄非法或指针不属于本池（池状态不变）

### `int32 arkrtos_mempool_delete_internal(int32 handle);`

```c
int32 arkrtos_mempool_delete_internal(int32 handle);
```

**销毁池（对象表项释放；调用者提供的内存区不受影响） @return 0/-1**

### `int32 arkrtos_mempool_is_alive(int32 handle);`

```c
int32 arkrtos_mempool_is_alive(int32 handle);
```

**1 = 句柄指向活着的池（不是仅落在下标范围内）**

### `int32 arkrtos_mempool_query_internal(int32 handle, arkrtos_mempool_sta`

```c
int32 arkrtos_mempool_query_internal(int32 handle, arkrtos_mempool_stat_t *out);
```

**取池快照 @return 0 = 成功；-1 = 句柄非法**

### `void  arkrtos_mempool_release_task(int32 task_id);`

```c
void  arkrtos_mempool_release_task(int32 task_id);
```

**回收某个任务创建的池（任务下线时由内核调用）**
> 说明：只释放对象表项；池占用的内存区属于调用者，不在这里释放。
内核/无人认领（creator_id==0）的池不会被任何任务下线带走。

### `uint32 arkrtos_mempool_quota_limit(void);`

```c
uint32 arkrtos_mempool_quota_limit(void);
```

**SEC-G07 余项：每 App 在单个池里最多同时占多少块**
**返回**：>0 = 配额值；0 = 未启用（默认档；此时下面三个查询恒回 0/空）
> 说明：记账只覆盖 block_count <= 128 的池，且每池最多同时记 8 个 owner；
内核任务（app_owner==0）不受限。这些边界是**故意的**，写在这里
免得把"没记账"读成"没超限"。

### `uint32 arkrtos_mempool_quota_failed(int32 handle);`

```c
uint32 arkrtos_mempool_quota_failed(int32 handle);
```

**该池因配额被拒的分配次数（未启用恒 0；句柄非法也回 0）**

### `int32 arkrtos_mempool_owner_held(int32 handle, uint32 owner, uint32 *p`

```c
int32 arkrtos_mempool_owner_held(int32 handle, uint32 owner, uint32 *p_held);
```

**查某个 owner 在该池手里记着多少块**
**返回**：0 = 成功（*p_held 已填）；-1 = 句柄非法或 *p_held 为空

### `int32 arkrtos_mempool_quota_slot(int32 handle, uint32 index, uint32 *p`

```c
int32 arkrtos_mempool_quota_slot(int32 handle, uint32 index, uint32 *p_owner, uint32 *p_held);
```

**枚举该池的 owner 记账槽（shell 读数用）**
**返回**：1 = 该槽在册（*p_owner / *p_held 已填）；0 = 空槽或不记账的池；
-1 = 句柄非法或 index 越界（index < 8）

## kernelsrc/include/arkrtos_mini.h

**Ark RTOS 小程序（MiniApp）：文件系统里的负载按需 load 进 RAM 执行**
小程序与 App 的关系，一句话说清：
- 容器相同：同一种镜像（256 字节头 + 重定位表 + 负载），同一种入口约定，
同一个 App SDK（oslib 直接复用）。差别只在镜像头里的 type 字段。

### `int32 arkrtos_mini_last_read_error(void);`

```c
int32 arkrtos_mini_last_read_error(void);
```

**最近一次读镜像时底层给出的错误码（0 = 无错误）**
取值是读失败那一层（由 ARKRTOS_MINI_READ_VFS 决定是 ark_vfs 还是
arkrtos_fs）的错误码，或 ARKRTOS_MINI_ERR_SHORT_READ。只在
arkrtos_mini_run() 返回 ARKRTOS_MINI_ERR_FS 时有意义。

### `typedef struct {`

```c
typedef struct {
```

**一次小程序装载的结果（arkrtos_mini_info() 的输出）**

### `int32 arkrtos_mini_run(const char *path);`

```c
int32 arkrtos_mini_run(const char *path);
```

**从文件系统装载并启动一个小程序**
- `path`：串口侧路径：文件系统卷内的绝对路径，如 "/mini/hello.svcm"
**返回**：0=已启动；负值为 ARKRTOS_LOADER_ERR_x、ARKRTOS_MINI_ERR_FS 或
ARKRTOS_MINI_ERR_DISABLED（这个程序崩溃到上限，已被禁用）
> 说明：同一时刻能跑几个由 ARKRTOS_MINI_MAX（编译期上限）与运行期收紧值共同
决定；项满了报 BUSY，**不会**挤掉正在跑的那个、也不会静默共用一个块。
> 说明：装载本身是串行的：装载期间持有调度器锁（与 SVC 层访问文件系统同一
套约定），文件系统只有一份缓存，两个任务交错读镜像会把彼此的窗口
顶偏。所以「多个」是**同时运行**多个，不是同时装载多个。

### `int32 arkrtos_mini_stop(void);`

```c
int32 arkrtos_mini_stop(void);
```

**停止**全部**在跑的小程序并归还它们的 RAM 块**
**返回**：0=至少停掉了一个；ARKRTOS_LOADER_ERR_STATE=本来就没有在跑
> 说明：逐个停（shell 想只停某一个用 arkrtos_mini_stop_at）
停止顺序不能反：先把镜像（含它自己创建的线程）踢出调度，再归还块。
反过来的话，块可能立刻被下一个装载者拿去写代码，而原任务还在跑。

### `int32 arkrtos_mini_info(arkrtos_mini_info_t *p_out);`

```c
int32 arkrtos_mini_info(arkrtos_mini_info_t *p_out);
```

**读出第一个在跑的小程序的状态（兼容旧调用）**
**返回**：0=有在跑的（*p_out 有效）；-1=没有在跑（*p_out 已清零）
> 说明：要列出全部用 arkrtos_mini_running() + arkrtos_mini_info_at()。

### `uint32 arkrtos_mini_running(void);`

```c
uint32 arkrtos_mini_running(void);
```

**当前在跑的小程序个数（0 = 没有）**
**返回**：运行中的实例数
> 说明：这是「密集编号」的上界：编号 0 .. 返回值-1 都可用 arkrtos_mini_info_at 查到
（编号按实例池顺序排列，中间不会因为停下来而空号）。

### `int32 arkrtos_mini_info_at(uint32 index, arkrtos_mini_info_t *p_out);`

```c
int32 arkrtos_mini_info_at(uint32 index, arkrtos_mini_info_t *p_out);
```

**按下标读一个小程序的状态**
- `index`：0 .. arkrtos_mini_running()-1（密集编号，不是实例池下标）
**返回**：0=*p_out 有效；-1=没有这么多在跑的

### `int32 arkrtos_mini_stop_at(uint32 index);`

```c
int32 arkrtos_mini_stop_at(uint32 index);
```

**停止其中一个（按 arkrtos_mini_info_at 的同一个编号）**
**返回**：0=已停止；ARKRTOS_LOADER_ERR_STATE=这个编号没有在跑的

### `uint32 arkrtos_mini_max_count(void);`

```c
uint32 arkrtos_mini_max_count(void);
```

**读 / 写「同一时刻最多跑几个」的运行期上限**
**返回**：arkrtos_mini_set_max_count: 0=已生效，ARKRTOS_LOADER_ERR_PARAM=超出 [1, ARKRTOS_MINI_MAX]
上限不能在运行期放宽到超过编译期的 ARKRTOS_MINI_MAX：那是个会把
「说好了 8 个」变成一句看不出来的谎话的设置（结构体、共享表数组、
每次崩溃记账的容量都是按编译期值算的），所以超范围直接报错。

### `int32 arkrtos_mini_forget(const char *path);`

```c
int32 arkrtos_mini_forget(const char *path);
```

**清除某个路径的崩溃记忆（让被禁用的小程序重新可跑）**
- `path`：与 arkrtos_mini_run 同一个路径
**返回**：0=已清；-1=路径为空

### `int32 arkrtos_mini_on_fault(int32 task_id);`

```c
int32 arkrtos_mini_on_fault(int32 task_id);
```

**故障钩子（由 arkrtos_loader_on_fault 对「没有槽位的任务」调用）**
**返回**：1=这是某个小程序的主任务，已按小程序的规则记账（可能已禁用）；
0=与本模块无关，调用方按原来的默认故障处理走

### `uint32 arkrtos_mini_max_bytes(void);`

```c
uint32 arkrtos_mini_max_bytes(void);
```

**读出「单个小程序能占用的最大块字节数」这个运行期上限**
**返回**：当前上限（字节，2 的幂）
默认值就是编译期的 SLOT_RAM_MAX_BLOCK。这个上限**可以在运行期收紧**
（shell: mini limit <字节>），但**不能放宽到超过 SLOT_RAM_MAX_BLOCK**：
那个常量同时还是池单块物理上限、App 镜像校验上限与 MPU 能给出的数据
窗口上限（ARKRTOS_MPU_RAM_BLOCK_MAX）。往上放会掉进 arkrtos_mpu.c 的
「内核 RAM 兜底窗口」分支——那是一种会静默把任务放进错误窗口的失败，
不应该由一次调参触发。要真正放开天花板，得改 SLOT_RAM_MAX_BLOCK
并同时满足池与 MPU 的静态断言。

### `int32 arkrtos_mini_set_max_bytes(uint32 bytes);`

```c
int32 arkrtos_mini_set_max_bytes(uint32 bytes);
```

**设置单个小程序的体积上限（块的字节数）**
- `bytes`：2 的幂，范围 [SLOT_RAM_MIN_BLOCK, SLOT_RAM_MAX_BLOCK]；0 = 恢复编译期默认
**返回**：0=已生效；ARKRTOS_LOADER_ERR_PARAM=不在范围内或不是 2 的幂（不静默夹取）
> 说明：只影响**下一次**装载；已经在跑的小程序不受影响（它的块已经借出去了）。

### `int32 arkrtos_mini_task_is_main(uint32 task_id);`

```c
int32 arkrtos_mini_task_is_main(uint32 task_id);
```

**判断 task_id 是否某个『正在跑』小程序的主任务（只读）**
- `task_id`：任务号
**返回**：1=是某个 RUN 状态小程序的主任务；0=不是
给硬件安全态机制用：小程序主任务「正常退出」是无缝升级的交接，
此刻只摘设备台账、不驱动硬件（见 ARKRTOS_MINI_EXIT_IS_HANDOVER）。
必须在 arkrtos_mini_on_task_exit 之前调用——后者会把状态改成 LOAD。

### `typedef int (*arkrtos_mini_auto_cb_t)(const char *path, void *arg);`

```c
typedef int (*arkrtos_mini_auto_cb_t)(const char *path, void *arg);
```

**遍历自启清单（只读）；callback 返回 0 继续、-1 提前结束**
- `cb`：每个条目调一次，path 是已去掉首尾空白的路径（'#' 注释与空行不回调）
**返回**：0=遍历完成；-1=清单读不了（不存在也是 -1，见 arkrtos_mini_autostart_now）
超长（> ARKRTOS_MINI_PATH_MAX-1）的条目**不截断也不回调**：截断会让两个
不同路径共享同一个身份，崩溃记账会串号。该条目会被记一条错误日志后跳过。

### `int32 arkrtos_mini_autostart_now(void);`

```c
int32 arkrtos_mini_autostart_now(void);
```

**按自启清单启动一遍**
**返回**：>=0=成功启动的个数；ARKRTOS_MINI_ERR_FS=清单读不了
> 说明：逐条调 arkrtos_mini_run()，所以并发上限、崩溃禁用、体积上限这些判据
与手工 `mini run` 完全同一条路径，不另立一套。

### `uint32 arkrtos_mini_boot_autostart(void);`

```c
uint32 arkrtos_mini_boot_autostart(void);
```

**卷刚挂上时的自启入口（内核在挂载成功后调用）**
**返回**：本次真正启动的个数；本次开机已经做过（或清单读不到）则为 0
只在本次开机的**第一次成功挂载**上做一次。小程序的可执行字节就在这个
卷里，所以「卷可用」是它唯一能起来的时刻；内核自己不去猜哪个设备上有
文件系统（那是板级知识），挂载由上层发起——谁把它挂上，就在这里被带上。

### `int32 arkrtos_mini_autostart_set(const char *path, uint32 on);`

```c
int32 arkrtos_mini_autostart_set(const char *path, uint32 on);
```

**把 path 加进（on!=0）/移出（on==0）自启清单**
- `path`：与 `mini run` 同一种写法（必须以 '/' 开头的卷内路径）
**返回**：0=已生效（含「本来就是这样、未改动」）；ARKRTOS_LOADER_ERR_PARAM=路径不合法；
ARKRTOS_LOADER_ERR_NOSPACE=清单文件装不下；ARKRTOS_MINI_ERR_FS=写盘失败
> 说明：空改动不落盘：已经在清单里再加、或本来就不在清单里再删，都不重写文件。

### `int32 arkrtos_mini_swap_at(uint32 index, const char *path);`

```c
int32 arkrtos_mini_swap_at(uint32 index, const char *path);
```

**小程序的无缝升级：把第 index 个在跑的小程序换成 path 这份镜像**
- `index`：与 arkrtos_mini_info_at / arkrtos_mini_stop_at 同一个密集编号
- `path`：新镜像（文件系统内的路径，写法与 mini run 相同）
**返回**：0=已挂上（在目标任务的下一次系统调用里落地）；负值为
ARKRTOS_LOADER_ERR_x / ARKRTOS_MINI_ERR_x / ARKRTOS_SWAP_ERR_LAYOUT
A/B 双缓冲：新版本装进**第二对**块，旧的一对在切换落地那一刻才还池，
因此峰值是两套（不是三套）。切换不重启任务、不进一次调度、不写 Flash。
新旧的代码块大小 / RAM 块大小 / 镜像头 RAM 需求必须全等：整块搬运的
前提。布局不一致的升级只能走交接协议（docs/无缝升级例程.md）。
> 说明：同时只允许一份在途（能排队第二份就等于承认需要第三份）。装载期间与
`mini run` 共用同一道串行闸门，所以两者不会同时进行。

### `int32 arkrtos_mini_swap_take(void *p_exc_ctx, int32 task_id);`

```c
int32 arkrtos_mini_swap_take(void *p_exc_ctx, int32 task_id);
```

**热切换的落地钩子（由 SVC_Server 在分派之前调用）**
- `p_exc_ctx`：硬件异常栈帧（SVC 入口的 p_svc_ctx）
- `task_id`：当前任务号
**返回**：0=与本模块无关（或已拒绝并清账）；1=已切换（这一帧已是新镜像的入口）

## kernelsrc/include/arkrtos_modld.h

**VxWorks 式可下载模块：把 ET_REL 目标文件在板上现场链接再跑起来**
与 arkrtos_elf.h 是**两种应用模型**，不是同一件事的两步：
|            | Linux 式（exec）        | VxWorks 式（ld）           |
|------------|-------------------------|----------------------------|

### `typedef struct {`

```c
typedef struct {
```

**一次装载的可读结果（全部是实测值，不是推算值）**

### `int32 arkrtos_mod_load(const char *path, int32 argc, char *argv[]);`

```c
int32 arkrtos_mod_load(const char *path, int32 argc, char *argv[]);
```

**装载一个 ET_REL 模块并起跑它的入口**
- `path`：VFS 路径（如 "/mnt/ram/modhello.o"）
- `argc`：传给 module_main 的参数个数（含 argv[0]）；0 表示自动补 1 个
- `argv`：参数数组；0 时按 argc=0 处理
**返回**：0 = 已装并起跑；负值 = ARKRTOS_MOD_ERR_*
> 说明：起跑后立刻返回（不等待模块结束）。要等结束由调用者按 task 号看。

### `int32 arkrtos_mod_count(void);`

```c
int32 arkrtos_mod_count(void);
```

**当前驻留的模块个数**

### `int32 arkrtos_mod_info(int32 index, arkrtos_mod_info_t *p_out);`

```c
int32 arkrtos_mod_info(int32 index, arkrtos_mod_info_t *p_out);
```

**取第 index 个驻留模块（index 是「第几个」，不是槽号） @return 0/-1**

### `int32 arkrtos_mod_unload(int32 index);`

```c
int32 arkrtos_mod_unload(int32 index);
```

**卸掉一个模块（按装载顺序的下标） @return 0 / ARKRTOS_MOD_ERR_***

### `const char *arkrtos_mod_error_name(int32 rc);`

```c
const char *arkrtos_mod_error_name(int32 rc);
```

**返回码的短名（只用于打印，不参与判定）**

### `const char *arkrtos_mod_missing_symbol(void);`

```c
const char *arkrtos_mod_missing_symbol(void);
```

**最近一次装载失败缺失的外部符号名**
**返回**：符号名；空串表示上次失败不是符号问题
> 说明：只在 ARKRTOS_MOD_ERR_SYMBOL 之后有意义，其余情况返回空串。

### `uint32 arkrtos_mod_bad_reloc(void);`

```c
uint32 arkrtos_mod_bad_reloc(void);
```

**最近一次装载失败遇到的重定位类型号**
**返回**：LoongArch 重定位类型号；0 表示上次失败不是重定位问题

## kernelsrc/include/arkrtos_mpu.h

**Ark RTOS memory protection manager (kernel internal interface)**
Kernel code calls only this layer; all MPU register access lives in
the port layer (arkrtos_port_mpu_*). Porting to a new architecture
therefore only needs a new port implementation.

### `int32 arkrtos_paging_map_span(uint32 va, uint32 pa, uint32 size, arkrt`

```c
int32 arkrtos_paging_map_span(uint32 va, uint32 pa, uint32 size, arkrtos_mpu_mem_t mem);
```

**Register a run-time dynamic mapping (4 KB granularity)**
- `va`：Virtual base, must be 4 KB aligned
- `pa`：Physical base, must be 4 KB aligned
- `size`：Bytes, must be a non-zero multiple of 4 KB and at most
ARKRTOS_PAGING_MAP_MAX_PAGES * 4 KB
- `mem`：One of ARKRTOS_MPU_MEM_RAM / _ROM / _PERIPH_RO / _PERIPH_RW
**返回**：0 = every page is in the TLB and in the audit span list;
<0 = refused, with the port's own reason passed through
(-1 parameter/attribute, -2 overlaps a static span, -3 table full)
This is the driver-side "register this MMIO region" entry. It is
deliberately restricted to kernel-visible mappings: App pages need
their own ASID and per-process tables, which is not built yet, and
pretending otherwise here would be an authoritative-looking wrong
answer. A failed call does not roll back the pages that already
went in - there is no unmap path yet (debt U-15), and the count
from arkrtos_paging_map_pages() is how a caller sees how far it got.

### `uint32 arkrtos_paging_map_pages(void);`

```c
uint32 arkrtos_paging_map_pages(void);
```

**How many pages this layer has registered (cumulative readout)**

### `int32 arkrtos_paging_unmap_span(uint32 va, uint32 size);`

```c
int32 arkrtos_paging_unmap_span(uint32 va, uint32 size);
```

**Undo pages registered through arkrtos_paging_map_span() (U-15)**
- `va`：Base of the span, must be 4 KB aligned
- `size`：Bytes, must be a non-zero multiple of 4 KB
**返回**：0 = every page is gone; <0 = the port's own reason for the page
that failed (-1 parameter, -2 static span, -4 not registered)
Only pages registered through map_span() can be taken out: static
spans are the kernel's own and the port refuses them. A span that
was only partly mapped reports the reason instead of a "done".

### `uint32 arkrtos_paging_dyn_used(void);`

```c
uint32 arkrtos_paging_dyn_used(void);
```

**How many dynamic mapping slots are in use right now (readout)**

### `int32 arkrtos_copy_from_user(void *dst, const void *usrc, uint32 len);`

```c
int32 arkrtos_copy_from_user(void *dst, const void *usrc, uint32 len);
```

**Copy from a user buffer into a kernel buffer**
- `dst`：Kernel destination
- `usrc`：User source (validated against the calling task's windows)
- `len`：Bytes
**返回**：0 = copied; -1/-2/-3/-4 as listed above
The caller is arkrtos_task_get_current(). On a build where the
calling task is a kernel task there is no user window, and the
answer is -2 instead of an unchecked memcpy.

### `int32 arkrtos_copy_to_user(void *udst, const void *src, uint32 len);`

```c
int32 arkrtos_copy_to_user(void *udst, const void *src, uint32 len);
```

**Copy from a kernel buffer into a user buffer**
**返回**：0 = copied; -1/-2/-3/-4 as listed above

### `int32 arkrtos_copy_from_user_task(arkrtos_task_t *p_task, void *dst, c`

```c
int32 arkrtos_copy_from_user_task(arkrtos_task_t *p_task, void *dst, const void *usrc, uint32 len);
```

**Same, for a task named explicitly (kernel internal)**
Used where the kernel works on behalf of a task that is not the
current one - a loader writing a program's argument block, for
instance. The caller must have installed that task's address
space first; if it did not, the copy is refused with -4 instead
of quietly reaching into whatever frame is installed.

### `int32 arkrtos_paging_user_copy(unsigned long rom_start, uint32 rom_siz`

```c
int32 arkrtos_paging_user_copy(unsigned long rom_start, uint32 rom_size, unsigned long ram_start, uint32 ram_size, uint32 space, uint32 installed, void *kern, const void *user, uint32 len, uint8 write);
```

**The check-and-copy body, with the task's windows passed as numbers**
- `rom_start/rom_size`：Code window (read only), 0 when there is none
- `ram_start/ram_size`：Data window (read/write), 0 when there is none
- `space`：Address space the task is bound to
- `installed`：Space currently installed in the App window
- `kern`：Kernel side buffer
- `user`：User side address
- `len`：Bytes
- `write`：1 = user is the destination, 0 = user is the source
**返回**：0 = copied; -1/-2/-3/-4 as listed above
This exists so the QEMU self-test can exercise every refusal
without manufacturing a fake TCB: the guards are the same code
the task-based entry points run, only the numbers arrive
directly. Kernel internal; Apps never see it.

### `uint32 arkrtos_paging_space_count(void);`

```c
uint32 arkrtos_paging_space_count(void);
```

**How many address spaces the board provides (>= 1)**

### `uint32 arkrtos_paging_space_frame(uint32 space);`

```c
uint32 arkrtos_paging_space_frame(uint32 space);
```

**Physical frame base behind a space; 0 when the space does not exist**

### `unsigned long arkrtos_paging_window_va(void);`

```c
unsigned long arkrtos_paging_window_va(void);
```

**Virtual base of the App window (the same VA for every space)**
**返回**：the window VA base; 0 when the build has no paging backend
Use this - not arkrtos_paging_space_frame() - when poking the
window by address.  With ARKRTOS_USE_PAGING_PAGES=1 the frames come
from the frame pool, so a frame base is no longer a VA.

### `uint32 arkrtos_paging_space_current(void);`

```c
uint32 arkrtos_paging_space_current(void);
```

**Which space is currently installed in the App window**

### `int32 arkrtos_paging_space_activate(uint32 space);`

```c
int32 arkrtos_paging_space_activate(uint32 space);
```

**Install a space right now (kernel-side, e.g. before writing a load)**
**返回**：0 = installed or already there; -1 = bad space / no TLB path
The scheduler also does this on every switch to an App, from the
task's binding. Calling it from a kernel task is what lets a loader
write into a frame the kernel is not currently "in".

### `int32 arkrtos_paging_bind_task(arkrtos_task_t *p_task, uint32 space);`

```c
int32 arkrtos_paging_bind_task(arkrtos_task_t *p_task, uint32 space);
```

**Bind a task to an address space (default for every task is 0)**
**返回**：0 = bound; -1 = bad task or bad space
Only App tasks (is_priv == 0) trigger a switch on schedule; a
kernel task leaves whatever space is installed alone, because
kernel access to a frame is a deliberate, momentary thing.

### `uint32 arkrtos_paging_space_of(arkrtos_task_t *p_task);`

```c
uint32 arkrtos_paging_space_of(arkrtos_task_t *p_task);
```

**Space a task is bound to (0 when unknown)**

### `uint32 arkrtos_paging_space_task_live(uint32 space);`

```c
uint32 arkrtos_paging_space_task_live(uint32 space);
```

**1 = the space has a live task whose stack lives in the App window**

### `int32 arkrtos_paging_space_clone(uint32 src, uint32 dst);`

```c
int32 arkrtos_paging_space_clone(uint32 src, uint32 dst);
```

**把一个空间的整份窗口内容复制到另一个空间（U-19 fork 的落地）**
- `src`：父空间，@param dst 子空间（必须空着）
**返回**：0 / -1 参数 / -2 dst 已有帧 / -3 帧池拒绝（已回滚）
纯搬运，不切窗口；只在按需分页的 LoongArch64 端口上实现。
开关条件（PAGING_PAGES + PAGING_DEMAND）由 features.h #error 把住。

### `int32 arkrtos_paging_space_release(uint32 space);`

```c
int32 arkrtos_paging_space_release(uint32 space);
```

**Give an address space's frames back to the pool (U-3 leftover)**
- `space`：0 .. arkrtos_paging_space_count()-1
**返回**：0 = returned (also when it never took any); -1 = bad space;
-2 = no frame pool behind the window; -3 = refused because the
caller is standing inside the window VA; -4 = pool refused
Call it only when no App task is alive in that space: the window
entries of that space are dropped first, so anyone still running
there would fault on its next fetch. The space itself stays
(space_count does not change); the next activate() asks for fresh
frames again, which is what makes repeated exec runs stop draining
the pool.

### `int32 arkrtos_paging_frame_alloc(uint32 count, uint32 *p_base);`

```c
int32 arkrtos_paging_frame_alloc(uint32 count, uint32 *p_base);
```

**Allocate a run of contiguous 4 KB page frames**

### `int32 arkrtos_paging_frame_free(uint32 base, uint32 count);`

```c
int32 arkrtos_paging_frame_free(uint32 base, uint32 count);
```

**Return a run of contiguous 4 KB page frames (all-or-nothing)**

### `uint32 arkrtos_paging_frame_total(void);`

```c
uint32 arkrtos_paging_frame_total(void);
```

**Total frames in the board pool (0 when there is none)**

### `uint32 arkrtos_paging_frame_used(void);`

```c
uint32 arkrtos_paging_frame_used(void);
```

**Frames currently allocated from the board pool**

### `uint32 arkrtos_paging_pair_total(void);`

```c
uint32 arkrtos_paging_pair_total(void);
```

**Pair-level window readout (fine-grained demand-paging view)**
The window is accounted in 8 KB pairs because one PS=12 entry
covers two 4 KB pages. Read-only: asking what is mapped never
faults anything in. total() is 0 on a build without a paged
window; count()/pa() answer 0 for a space that is not installed
(or for a pair that has not been paid for yet).

### `#if (ARKRTOS_USE_PAGING_SWAP == 1) uint32 arkrtos_paging_swap_stat(uin`

```c
#if (ARKRTOS_USE_PAGING_SWAP == 1) uint32 arkrtos_paging_swap_stat(uint32 which);
```

**Page replacement readout (U-16)**
- `which`：0 = swap-outs, 1 = swap-ins, 2 = slots in use, 3 = failures,
4 = resident pairs, 5 = slot count
只在 ARKRTOS_USE_PAGING_SWAP=1 的镜像里存在；关档回 0（宏），
调用点因此不必套 #if —— 但 shell 里仍然套了，因为「这台板上没有
页替换」和「有页替换、一次没换过」是两句话。

## kernelsrc/include/arkrtos_net.h

**内核侧网络服务（SVC 0x1E）的入口。**
为什么不是"SVC 里直接调 lwIP"：lwIP 的 socket API 会把请求投给
tcpip 线程并等它的完成信号量，也就是要阻塞；而 SVC 处理程序里
不能阻塞（PendSV 不会抢占 SVC，见 arkrtos_hal.h 的

### `#define ARKRTOS_NET_TASK_PRIO        (14u)`

```c
#define ARKRTOS_NET_TASK_PRIO        (14u)
```

**网络服务任务的优先级。tcpip 线程是 12（见 lwipopts.h），**
服务任务要低一些，让 tcpip 能先跑完它投递的消息。

### `#ifndef ARKRTOS_NET_TASK_STACK_WORDS #define ARKRTOS_NET_TASK_STACK_WO`

```c
#ifndef ARKRTOS_NET_TASK_STACK_WORDS #define ARKRTOS_NET_TASK_STACK_WORDS (2048u) #endif
```

**服务任务栈（字）。**
这里跑的是**真 lwIP 的函数**（lwip_recvfrom / lwip_send / lwip_accept），
调用链是 netconn -> api_msg -> tcpip 同步消息，深度不受我们控制。实测
384 字（1.5 KB）在 LA64 上会打穿：QEMU 上表现为任务 13 的栈底守卫字被
覆盖（"[STK] task 13: stack bottom flag overwritten"），随后 recv 请求
再也不回（调用方看到的是「一直等不到数据」的超时，而不是一个错误码）。
4 KB 是实测跑完 TCP/UDP 收发与 accept 都留有余量的档位。

### `int32 arkrtos_net_start(void);`

```c
int32 arkrtos_net_start(void);
```

**起网络服务任务（幂等）。由 lwIP 任务在 tcpip_init() 之后调用，**
这样服务任务开始受理请求时 tcpip 线程一定已经在跑。
**返回**：0=成功，负值=服务未编入（ARKRTOS_USE_LWIP=0）/任务表满

### `uint8 arkrtos_net_ready(void);`

```c
uint8 arkrtos_net_ready(void);
```

**网络服务是否已经起来。App 侧用它区分"服务没编进去"和"请求失败"。**
**返回**：1=可用，0=不可用

### `int32 arkrtos_net_svc(void *p_svc_ctx);`

```c
int32 arkrtos_net_svc(void *p_svc_ctx);
```

**SVC 0x1E 的分发入口。**不阻塞**：登记请求或取回结果，随即返回。**
- `p_svc_ctx`：系统调用上下文（ARKRTOS_SVC_ARG/RET 用）
**返回**：见 arkrtos_net_abi.h 的返回约定

### `void arkrtos_net_release_task(int32 task_id);`

```c
void arkrtos_net_release_task(int32 task_id);
```

**归还某个任务名下的所有 socket。任务被卸载/故障回收时调用，**
否则泄漏的是内核侧 socket 槽 —— 一个 App 反复崩溃会把它们耗干。
- `task_id`：目标任务号（1 起）

### `int32 arkrtos_net_reply_ready(int32 owner);`

```c
int32 arkrtos_net_reply_ready(int32 owner);
```

**某条在飞请求的回复是否已经落地（供 Linux ABI 层在睡时间片前询问）**
- `owner`：发起者任务号
**返回**：1 = 回复已就绪且属于该任务，可直接重放；0 = 还没好（照旧睡时间片）

### `int32 arkrtos_net_call(uint32 op, uint32 a1, uint32 a2, uint32 a3, uin`

```c
int32 arkrtos_net_call(uint32 op, uint32 a1, uint32 a2, uint32 a3, uint32 a4, uint32 a5);
```

**内核内的网络调用口（Linux ABI 层用，U-23）。**
与 arkrtos_net_svc 同一条请求状态机，区别只在参数块来自内核栈：
不需要用户指针校验。返回约定与 SVC 完全一致，包括
ARKRTOS_NET_EPENDING（请求已登记，稍后用同样的参数再问）与
ARKRTOS_NET_EBUSY（别人的请求在飞）。
- `op`：子命令号（ARKRTOS_NET_SUB_*）
- `a1..a5`：子命令参数，含义见 arkrtos_net_abi.h
**返回**：见 arkrtos_net_abi.h

### `void   arkrtos_net_host_step(void);`

```c
void   arkrtos_net_host_step(void);
```

**宿主用例专用：只承接队列里的一条消息并执行（生产构建里不存在）。**

### `uint32 arkrtos_net_host_req_state(void);`

```c
uint32 arkrtos_net_host_req_state(void);
```

**宿主用例专用：请求槽当前状态（IDLE / PENDING / DONE）。**

### `int32  arkrtos_net_host_sock_fd(uint32 index);`

```c
int32  arkrtos_net_host_sock_fd(uint32 index);
```

**宿主用例专用：socket 表第 index 行的 lwIP fd（-1 = 空行）。**

### `int32  arkrtos_net_host_sock_owner(uint32 index);`

```c
int32  arkrtos_net_host_sock_owner(uint32 index);
```

**宿主用例专用：socket 表第 index 行的 owner（-1 = 孤儿）。**

### `int32  arkrtos_net_host_req_result(void);`

```c
int32  arkrtos_net_host_req_result(void);
```

**宿主用例专用：请求槽里最后一次执行的原样结果（主人已死时也只能经此读到）。**

### `void   arkrtos_net_host_reset(void);`

```c
void   arkrtos_net_host_reset(void);
```

**宿主用例专用：把请求槽强制恢复成空闲，用例之间互不继承。**

## kernelsrc/include/arkrtos_net_dev.h

**以太网设备端口契约：板级给内核一张网卡，内核把它接到 lwIP**
这一层只搬「一整帧以太网报文」，不认识 IP、不认识 ARP，也不
认识 lwIP 的 pbuf。分工如此，是因为三件事的分界线本来就在这里：
1) **板上**（例如 board/qemu_loongarch64/drvnet.c）负责找到

### `int32 arkrtos_net_dev_init(void);`

```c
int32 arkrtos_net_dev_init(void);
```

**找到并初始化网卡**
**返回**：0 = 成功（此后 tx/rx 可用）；负值 = 失败，调用方据此**不建 netif**
> 说明：可重复调用：第二次直接返回上一次的结果，不重新复位设备。
失败必须如实返回负值——"没找到设备"绝不能变成一个看上去正常的
网卡，否则上层看到的是"包发出去了但没人回"，那是另一种 bug。

### `const uint8 *arkrtos_net_dev_mac(void);`

```c
const uint8 *arkrtos_net_dev_mac(void);
```

**取本卡 MAC（6 字节，驱动内静态存储）**
**返回**：指针；init 之前调用返回 0

### `int32 arkrtos_net_dev_tx(const uint8 *frame, uint16 len);`

```c
int32 arkrtos_net_dev_tx(const uint8 *frame, uint16 len);
```

**发送一整帧**
**返回**：0 = 已交给硬件（不代表对方收到）；负值 = 丢弃（环满 / 未初始化）

### `int32 arkrtos_net_dev_rx(uint8 *buf, uint16 max_len, uint16 *out_len);`

```c
int32 arkrtos_net_dev_rx(uint8 *buf, uint16 max_len, uint16 *out_len);
```

**取一整帧**
- `buf`：接收缓冲
- `max_len`：buf 的字节数
- `out_len`：实际帧长（成功时写）
**返回**：1 = 取到一帧；0 = 暂时没有；负值 = 硬件错误（调用方计数，不重试）
> 说明：每次只取一帧：一轮里取多少帧由调用方的节拍决定，驱动不擅自循环，
否则"收得多"和"收得慢"在读数上分不开。

### `void arkrtos_net_dev_stats(uint32 *tx_ok, uint32 *tx_drop, uint32 *rx_`

```c
void arkrtos_net_dev_stats(uint32 *tx_ok, uint32 *tx_drop, uint32 *rx_ok, uint32 *rx_drop);
```

**计数器快照（全部单调递增）**
- `tx_ok`：已交硬件的帧数（成功返回 0 的那些）
- `tx_drop`：发送被拒/丢弃的帧数
- `rx_ok`：已交给上层的帧数
- `rx_drop`：收到但因缓冲不足或驱动错误丢掉的帧数

### `int32 arkrtos_net_dev_link_up(void);`

```c
int32 arkrtos_net_dev_link_up(void);
```

**链路是否已就绪（初始化成功且设备状态为 DRIVER_OK）**
**返回**：1 = 就绪；0 = 未就绪

### `const char *arkrtos_net_dev_name(void);`

```c
const char *arkrtos_net_dev_name(void);
```

**控制器名字（一行文本，给 shell / 演示打读数用）**
**返回**：指向常量字符串；未初始化时返回 "none"

## kernelsrc/include/arkrtos_ptable.h

**Ark RTOS 分区表运行期接口（内核侧）**
把 config/arkrtos_partition.h 中的编译期布局，在启动时镜像到共享内存的
arkrtos_partition_table_t 中，供内核、Loader、App 在运行期统一读取；
并集中维护统一镜像池的**空闲区分配**与镜像 RAM 池的**伙伴分配**。

### `void arkrtos_ptable_init(void);`

```c
void arkrtos_ptable_init(void);
```

**初始化共享内存中的分区表**
用编译期布局填充布局字段，并把所有槽位记录清为空。
必须在任务调度启动之前调用（建议在 arkrtos_kernel_init 阶段）。

### `arkrtos_partition_table_t *arkrtos_ptable_get(void);`

```c
arkrtos_partition_table_t *arkrtos_ptable_get(void);
```

**获取分区表指针**
**返回**：指向共享内存中分区表的指针；未初始化时同样返回有效地址

### `int32 arkrtos_ptable_range_check(uint32 base, uint32 size);`

```c
int32 arkrtos_ptable_range_check(uint32 base, uint32 size);
```

**校验一段镜像区间是否落在可分配范围内**
- `base`：镜像起始地址
- `size`：镜像占用的字节数
**返回**：0=合法；-1=越界或未按分配粒度对齐
只检查「池内 + 不越过压实余量 + 落点按 ARKRTOS_POOL_ALLOC_UNIT 对齐」。
是否与其它镜像重叠由 arkrtos_ptable_alloc 判定。

### `int32 arkrtos_ptable_find_free(uint32 size, uint32 *p_base, uint32 *p_`

```c
int32 arkrtos_ptable_find_free(uint32 size, uint32 *p_base, uint32 *p_aligned);
```

**在池里找一段能放下 size 字节的空闲区间（首适配）**
- `size`：需要的字节数
- `p_base`：输出落点
- `p_aligned`：输出落点是否是「2 的幂对齐落点」（1=是，可以构造精确 MPU 窗口；
0=落点只是为了塞进缺口，ROM 窗口要退化为包含窗口）
**返回**：0=找到；-1=没有足够大的空闲区间
落点策略（对应「优先精确隔离、退让给容量」）：
1. 优先把落点向上取整到 2^n（2^n >= 区间长度）后放置，使镜像
自身的跨度成为 2 的幂且基址按该跨度对齐 —— MPU 单区域可精确覆盖；
2. 只有当对齐落点放不下而缺口起点放得下时，才用缺口起点做落点，
并把 p_aligned 置 0。

### `int32 arkrtos_ptable_alloc(uint32 type, uint32 base, uint32 size);`

```c
int32 arkrtos_ptable_alloc(uint32 type, uint32 base, uint32 size);
```

**在池内登记一段镜像区间（不碰 Flash）**
- `type`：ARKRTOS_SLOT_APP / ARKRTOS_SLOT_DRIVER
- `base`：镜像起始地址
- `size`：镜像占用的字节数
**返回**：成功返回槽位记录号（>=0），失败返回 -1（区间非法/重叠/无空闲记录）
登记成功的记录状态为 INSTALLING：写入完成前不可启动，掉电则由扫描
依 CRC 判定为 INVALID。同一区间重复登记会复用原记录（覆盖安装）。
安装失败时调用方必须 arkrtos_ptable_free()。

### `int32 arkrtos_ptable_alloc_raw(uint32 type, uint32 base, uint32 size, `

```c
int32 arkrtos_ptable_alloc_raw(uint32 type, uint32 base, uint32 size, uint32 entry);
```

**登记一段「不参与分配」的区间（开发期裸镜像）**
- `type`：ARKRTOS_SLOT_APP / ARKRTOS_SLOT_DRIVER
- `base`：区间起始地址
- `size`：区间字节数
- `entry`：入口地址（裸镜像入口就是区间基址 | Thumb）
**返回**：槽位记录号（>=0）或 -1
状态置为 ARKRTOS_APP_SLOT_RAW：分配器把它当已占用，压实逻辑跳过它。

### `void arkrtos_ptable_free(uint32 slot);`

```c
void arkrtos_ptable_free(uint32 slot);
```

**释放一条槽位记录（同时释放它占用的 Flash 区间与 RAM 块）**
- `slot`：槽位记录号

### `int32 arkrtos_ptable_move(uint32 slot, uint32 new_base);`

```c
int32 arkrtos_ptable_move(uint32 slot, uint32 new_base);
```

**把一条记录的 Flash 落点改到别处（搬移镜像时用）**
- `slot`：槽位记录号
- `new_base`：新落点（必须已通过区间校验且不与其它记录重叠）
**返回**：0=成功，-1=失败
搬移时镜像内容被重新写到新落点，入口地址也要跟着平移，
由调用方负责（entry 不在这里算，因为只有 loader 知道负载偏移）。

### `int32 arkrtos_ptable_find_addr(uint32 addr, uint32 *p_base, uint32 *p_`

```c
int32 arkrtos_ptable_find_addr(uint32 addr, uint32 *p_base, uint32 *p_size);
```

**查找区间内的任意地址所属的槽位记录**
- `addr`：待查地址
- `p_base`：输出该记录的起始地址（可为 0）
- `p_size`：输出该记录的字节数（可为 0）
**返回**：槽位记录号（>=0），未命中返回 -1

### `int32 arkrtos_ptable_find_task(uint32 task_id);`

```c
int32 arkrtos_ptable_find_task(uint32 task_id);
```

**查找任务号对应的槽位记录**
**返回**：槽位记录号（>=0），未命中返回 -1

### `int32 arkrtos_ptable_slot_info(uint32 slot, uint32 *p_type, uint32 *p_`

```c
int32 arkrtos_ptable_slot_info(uint32 slot, uint32 *p_type, uint32 *p_base, uint32 *p_size);
```

**读取槽位记录的类型 / 基址 / 字节数**
**返回**：0=成功，-1=槽位非法

### `int32 arkrtos_ptable_read_header(uint32 slot, arkrtos_app_header_t *ou`

```c
int32 arkrtos_ptable_read_header(uint32 slot, arkrtos_app_header_t *out);
```

**读取指定槽位 Flash 中的镜像头**
- `slot`：槽位记录号
- `out`：输出镜像头（可为 0，仅做存在性校验）
**返回**：0=成功且镜像有效，-1=槽位非法或该槽位是裸镜像，-2=镜像头魔数错误
> 说明：Flash 已被映射到地址空间，可直接按地址读取。

### `int32 arkrtos_ptable_set_slot(uint32 slot, uint32 state, uint32 entry,`

```c
int32 arkrtos_ptable_set_slot(uint32 slot, uint32 state, uint32 entry, uint32 task_id);
```

**更新槽位运行期状态**
- `slot`：槽位记录号
- `state`：ARKRTOS_APP_SLOT_x
- `entry`：入口地址（直接赋值，清空槽位时传 0）
- `task_id`：任务号（直接赋值，未启动时传 0）
**返回**：0=成功，-1=槽位非法
> 说明：三个字段在自旋锁保护下作为一组更新：故障处理路径（可能运行在异常
上下文）与安装任务都可能同时改写同一个槽位，否则读者会看到
state/entry/task_id 互相不匹配的中间态。

### `int32 arkrtos_ptable_get_slot(uint32 slot, uint32 *p_state, uint32 *p_`

```c
int32 arkrtos_ptable_get_slot(uint32 slot, uint32 *p_state, uint32 *p_entry, uint32 *p_task_id);
```

**原子读取一个槽位的状态三元组**
- `slot`：槽位记录号
- `p_state`：输出状态（可为 0）
- `p_entry`：输出入口地址（可为 0）
- `p_task_id`：输出任务号（可为 0）
**返回**：0=成功，-1=槽位非法

### `int32 arkrtos_ptable_ram_alloc(uint32 bytes, uint32 *p_base, uint32 *p`

```c
int32 arkrtos_ptable_ram_alloc(uint32 bytes, uint32 *p_base, uint32 *p_size);
```

**从镜像 RAM 池里按 2 的幂分配一块**
- `bytes`：镜像头声明的 ram_size
- `p_base`：输出块基址
- `p_size`：输出块大小（2 的幂字节数）
**返回**：0=成功，-1=没有合适的块
块大小 = max(2^n >= bytes, slot_ram_min_block)，并受 slot_ram_max_block 限制。
落点必须按块大小对齐 —— 否则单个 MPU region 覆盖不了整块 RAM。

### `int32 arkrtos_ptable_ram_reserve(uint32 base, uint32 size);`

```c
int32 arkrtos_ptable_ram_reserve(uint32 base, uint32 size);
```

**按指定基址预留一块 RAM（复现「已固化在镜像头里的那一个块」）**
- `base`：要预留的块基址（必须按 size 对齐）
- `size`：块大小（必须是 2 的幂）
**返回**：0=成功，-1=越界 / 未对齐 / 与已占用的块重叠
与 arkrtos_ptable_ram_alloc() 的唯一区别是地址不是现算的、而是人给的。
存在的理由：RAM 重定位在安装时已经按某个基址固化进了 Flash，
上电重建必须原样占用同一个基址 —— 重新分配会给出另一个地址，
镜像里已固化的绝对地址就全部作废（一启动就 MemManage）。

### `int32 arkrtos_ptable_ram_bind(uint32 slot, uint32 base, uint32 size);`

```c
int32 arkrtos_ptable_ram_bind(uint32 slot, uint32 base, uint32 size);
```

**把 RAM 块记到槽位记录上**
**返回**：0=成功，-1=槽位非法

### `int32 arkrtos_ptable_ram_info(uint32 slot, uint32 *p_base, uint32 *p_s`

```c
int32 arkrtos_ptable_ram_info(uint32 slot, uint32 *p_base, uint32 *p_size);
```

**读出一条记录已绑定的 RAM 块**
**返回**：0=成功，-1=槽位非法（未绑定时 *p_base / *p_size 输出 0）

### `int32 arkrtos_ptable_mini_alloc(uint32 code_bytes, uint32 ram_bytes, u`

```c
int32 arkrtos_ptable_mini_alloc(uint32 code_bytes, uint32 ram_bytes, uint32 *p_index, uint32 *p_code_base, uint32 *p_code_size, uint32 *p_ram_base, uint32 *p_ram_size);
```

**借出**小程序的代码块与 RAM 块**（两块一起借、一起记账，同一把锁内）**
- `code_bytes`：代码块需要的字节数（负载长度按 8 字节上取整，调用方已算好）
- `ram_bytes`：RAM 块需要的字节数（镜像声明的 RAM 需求，本身就是 2 的幂）
- `p_code_base`：/ p_code_size 输出代码块基址与字节数（2 的幂）
- `p_index`：输出本次借出的块在共享表里占了哪一项（0..ARKRTOS_MINI_ARRAY_MAX-1）；
归还时必须把同一个下标交回来，它是「还哪两块」的唯一凭据
- `p_ram_base`：/ p_ram_size  输出 RAM 块基址与字节数（2 的幂）
**返回**：0=成功；-1=没有合适的块 / 参数非法 / 项已满
与 arkrtos_ptable_ram_alloc() 的区别：那个只算地址、记账要靠调用方
再调 ram_bind() 挂到某个槽位上；而小程序**没有槽位（它在文件系统里，
不在镜像池里）**，所以分配与记账必须在同一把锁里完成，否则两次
分配会拿到同一个块。借用期间两块对伙伴分配器都表现为占用
（见 arkrtos_pt_collect）。
为什么两块而不是一块：池的分配粒度是 2 的幂，把代码与 RAM 塞进
同一个 pow2 块会让「代码远小于 RAM」的常见情形接近翻倍
（代码 1KB + RAM 8KB -> 一块 16KB，而两块只要 1KB + 8KB）。
两块各自对齐自己的大小，正好各占一个 MPU 区域。
> 说明：两块**同生同死**：要么都借到、要么一块都不借（先给代码块找地方，
找不到合适的 RAM 块就把代码块的记账一并放弃）；没有「半借」状态，
否则归还路径要处理一种谁也没见过的组合。
> 说明：同一时刻不止一个：数组里有几项空着就能借几份（上限
ARKRTOS_MINI_ARRAY_MAX，运行期同时允许几个由 ARKRTOS_MINI_MAX 管）。
每一项各记一组块，互不共用。

### `int32 arkrtos_ptable_mini_free(uint32 index);`

```c
int32 arkrtos_ptable_mini_free(uint32 index);
```

**归还某一项的块（把该项的四个字段全部清回 0）**
- `index`：arkrtos_ptable_mini_alloc 交回来的下标
**返回**：0=成功，-1=下标越界或该项本就空（如实报错，不假装归还成功）
只清记账，不擦内存内容：调用方（装载失败路径与任务退出路径）必须
无论如何都把账还回去，否则每跑一次小程序漏两块 RAM。

### `int32 arkrtos_ptable_mini_info(uint32 index, uint32 *p_code_base, uint`

```c
int32 arkrtos_ptable_mini_info(uint32 index, uint32 *p_code_base, uint32 *p_code_size, uint32 *p_ram_base, uint32 *p_ram_size);
```

**读出某一项的两块（调试 / shell 展示）**
**返回**：0=成功（空项时对应输出为 0），-1=下标越界或四个指针全为空
> 说明：允许逐个传 0：只关心 RAM 块的调用者不必准备四个变量。

### `int32 arkrtos_ptable_mini_used(uint32 *p_used, uint32 *p_max);`

```c
int32 arkrtos_ptable_mini_used(uint32 *p_used, uint32 *p_max);
```

**统计小程序块的项数与在用项数**
- `p_used`：在用项数（可为 0）
- `p_max`：数组容量（= ARKRTOS_MINI_ARRAY_MAX）
**返回**：0=成功

### `int32 arkrtos_ptable_stats(uint32 *p_used, uint32 *p_total, uint32 *p_`

```c
int32 arkrtos_ptable_stats(uint32 *p_used, uint32 *p_total, uint32 *p_frag);
```

**取池的统计值（供 shell 的 info 命令展示）**
- `p_used`：已占用字节数（不含压实余量与裸镜像？含全部占用，便于对账）
- `p_total`：池可分配总字节数（= pool_usable_size）
- `p_frag`：空闲区间个数（>1 表示存在碎片）
**返回**：0=成功

## kernelsrc/include/arkrtos_rollback.h

**Explicit, bounded rollback to a known-good image (SEC-G11)**
The install path refuses any image whose version is not higher than
the copy already in the pool (arkrtos_loader_check_install). That
rule is what stops a downgrade attack, and it is also what stops the

### `int32 arkrtos_rollback_arm(uint32 image_id, uint32 version, uint32 use`

```c
int32 arkrtos_rollback_arm(uint32 image_id, uint32 version, uint32 uses);
```

**Arm one rollback target from the copy already installed in the pool.**
- `image_id`：payload identity of the image to roll back to
- `version`：version of that image
- `uses`：admissions to grant; 0 means ARKRTOS_ROLLBACK_USES
**返回**：ARKRTOS_ROLLBACK_OK, ERR_PARAM, ERR_NOTFOUND when no LOADED/RUNNING
copy of (image_id, version) with a valid header is in the pool, or
ERR_FULL when the whitelist has no free entry.
Reading the anchor out of the pool is the point: the operator names
a version, the device decides which bytes that means. Re-arming the
same target adds to its budget instead of creating a second entry.
A copy whose state is INVALID (disabled by the crash policy) is not
a usable anchor - reinstall it first if that is what you want back.

### `int32 arkrtos_rollback_arm_ex(uint32 image_id, uint32 version, uint32 `

```c
int32 arkrtos_rollback_arm_ex(uint32 image_id, uint32 version, uint32 image_size, uint32 crc32, uint32 uses);
```

**Arm an explicit target with the caller-supplied anchor values.**
Same as above without the pool lookup. Provided for a host test and
for a bootloader-style caller that already holds the header; the
console path must use arkrtos_rollback_arm() so the crc comes from
the pool rather than from a number somebody typed.

### `int32 arkrtos_rollback_clear(void);`

```c
int32 arkrtos_rollback_clear(void);
```

**Drop every entry and the permit counter. Returns OK always.**

### `int32 arkrtos_rollback_allow(const arkrtos_app_header_t *p_hdr);`

```c
int32 arkrtos_rollback_allow(const arkrtos_app_header_t *p_hdr);
```

**Ask whether this incoming image is an armed rollback, and consume one**
admission if it is.
- `p_hdr`：the incoming image header (the same one check_install holds)
**返回**：ARKRTOS_ROLLBACK_OK when admitted (one use consumed), ERR_PARAM on a
null header, ERR_NOENTRY when nothing matches or the matching entry's
budget is exhausted.
Called from arkrtos_loader_check_install() only, and only for a
version strictly below the installed best - an equal or higher
version never needs this path.

### `uint32 arkrtos_rollback_list(arkrtos_rollback_entry_t *p_out, uint32 m`

```c
uint32 arkrtos_rollback_list(arkrtos_rollback_entry_t *p_out, uint32 max);
```

**Copy out the current entries; returns how many were written.**

### `uint32 arkrtos_rollback_permits(void);`

```c
uint32 arkrtos_rollback_permits(void);
```

**Admissions granted since the last reset (each one was a rollback).**

## kernelsrc/include/arkrtos_rt.h

**实时性度量：中断入口、唤醒、抢占、临界区的最坏值（内核内部头文件）**
打开 ARKRTOS_USE_RTSTAT 后，内核在几个固定位置打时间戳，用 DWT
周期计数器（1 个 CPU 周期分辨率）累计一组"最坏值"读数，供 shell 的
`rt` 命令打印。它回答的是认证/验收会问的那几个问题：

### `typedef struct {`

```c
typedef struct {
```

**一行读数（周期 + 微秒两种单位，微秒按当前主频折算）**

### `#define ARKRTOS_RT_ROWS                 5u`

```c
#define ARKRTOS_RT_ROWS                 5u
```

**读数行数上限（由 arkrtos_rt_snapshot 填）**

### `void   arkrtos_rt_init(void);`

```c
void   arkrtos_rt_init(void);
```

**模块初始化：打开周期计数器、算出每拍周期数、清空统计**

### `int32  arkrtos_rt_counter_alive(void);`

```c
int32  arkrtos_rt_counter_alive(void);
```

**重新武装周期计数器并确认它真的在走（1 = 在走，0 = 转不动）**
不是纯读：会写 DEMCR.TRCENA / DWT.CYCCNTENA。调试器断开时
会把这两位清掉，所以每次开测前都调一次，而不是假定开机时
打开的就一直有效。不碰统计量。

### `void   arkrtos_rt_tick_enter(void);`

```c
void   arkrtos_rt_tick_enter(void);
```

**节拍中断入口/出口时间戳（由 arkrtos_kernel_tick_body 调用）**

### `void   arkrtos_rt_crit_enter(void);`

```c
void   arkrtos_rt_crit_enter(void);
```

**临界区入口/出口（由移植层 enter/exit_critical 调用，带嵌套计数）**

### `int32  arkrtos_rt_measure_wake(uint32 n);`

```c
int32  arkrtos_rt_measure_wake(uint32 n);
```

**场景一：当前任务自己按 1 ms 延时循环 n 次，量"节拍 → 本任务继续跑"**
- `n`：采样次数
**返回**：0 = 完成；-1 = 采样器未就绪（周期计数器不可用）
每醒来一次记一个 delta = 现在 - 最近一次节拍入口的时间戳。
一个正常样本必然小于一拍；超过一拍的样本不参与统计，计入
late_n 单独报出来——那是"低优先级任务被更高优先级挡了一会儿"，
不是唤醒延迟。

### `int32  arkrtos_rt_measure_preempt(uint32 n);`

```c
int32  arkrtos_rt_measure_preempt(uint32 n);
```

**场景二：最高优先级任务被 post 唤醒的延迟**
- `n`：采样次数
**返回**：0 = 完成；-1 = 采样器未就绪 / 辅助任务建不起来
第一次调用时按需创建一个优先级 1 的辅助任务（静态栈 1 KB），
本任务（调用者）自己当"发信号的一方"：记时间戳 → post → 等回执。
辅助任务在醒来后的第一行取时间戳，所以这个数包含 post 路径、
抢占判定、两层上下文切换。

### `uint32 arkrtos_rt_snapshot(arkrtos_rt_row_t *rows, uint32 max_rows);`

```c
uint32 arkrtos_rt_snapshot(arkrtos_rt_row_t *rows, uint32 max_rows);
```

**取一份读数快照（按名称固定顺序，未测量的行 n = 0）**
**返回**：行数

### `uint32 arkrtos_rt_jitter(int32 *min_c, int32 *max_c, uint32 *n);`

```c
uint32 arkrtos_rt_jitter(int32 *min_c, int32 *max_c, uint32 *n);
```

**节拍抖动（有符号周期，正 = 比标称晚）：返回 0 表示还没有样本**

### `void   arkrtos_rt_reset(void);`

```c
void   arkrtos_rt_reset(void);
```

**清空所有统计（不影响已经建好的辅助任务）**

### `uint32 arkrtos_rt_cycles_per_tick(void);`

```c
uint32 arkrtos_rt_cycles_per_tick(void);
```

**一个节拍标称多少 CPU 周期（0 = 周期计数器不可用）**

### `uint32 arkrtos_rt_to_us(uint32 c);`

```c
uint32 arkrtos_rt_to_us(uint32 c);
```

**周期数 -> 微秒（与读数行同一套换算，shell 也用这个）**
- `c`：周期数
**返回**：微秒；时钟未知时返回 0
内部按千赫拆开，不调用 64 位除法（RV32 没有 libgcc 那条）。

### `int32  arkrtos_rt_last_error(void);`

```c
int32  arkrtos_rt_last_error(void);
```

**上一次准备失败的原因码（0 = 没失败）**
1/2 = 两个信号量创建失败（多半是信号量池满）；
5 = 辅助任务登记失败（返回值 -1，窗口/优先级校验不过）；
其它非 0 只说明失败，具体码由实现给出。

## kernelsrc/include/arkrtos_sec.h

**安全基线自检（Security baseline self-check）。开关 ARKRTOS_USE_SECCHECK。**
这个模块回答一个问题：**这块板子现在这套构建，按安全基线该有的东西
有哪些真的在、有哪些不在了**。它做三件事，且只做这三件：
1. 读编译期开关，报「基线要求的那几项是不是都编进来了」；

### `#define ARKRTOS_SEC_ITEM_MAX        (16u)`

```c
#define ARKRTOS_SEC_ITEM_MAX        (16u)
```

**自检项上限（超过的检查不会进报告，见 arkrtos_sec_add 的返回值）**

### `#define ARKRTOS_SEC_PASS            (0u) #define ARKRTOS_SEC_FAIL     `

```c
#define ARKRTOS_SEC_PASS            (0u) #define ARKRTOS_SEC_FAIL            (1u) #define ARKRTOS_SEC_FINDING         (2u) #define ARKRTOS_SEC_SKIP            (3u)
```

**单项结论**

### `#define ARKRTOS_SEC_ERR_NO_PORT     (-1)`

```c
#define ARKRTOS_SEC_ERR_NO_PORT     (-1)
```

**板级弱符号的返回值：本板没有实现这条自查通路（不是"检查通过"）。**
与上面的 PASS/FAIL/FINDING/SKIP 是两套语义：那是检查结果，这是
「根本没有读数」。值不得单独修改。

### `typedef struct {`

```c
typedef struct {
```

**一条自检项**
说明文字不做字符串拼接：模块只给出 printf 风格的格式串与最多 4 个
整数，由**外壳**去格式化。理由是内核里另起一套 snprintf 会把代码
体积翻着涨，而外壳本来就有格式化能力。

### `typedef struct {`

```c
typedef struct {
```

**一次自检的完整报告**

### `uint32 arkrtos_sec_run(arkrtos_sec_report_t *p_out);`

```c
uint32 arkrtos_sec_run(arkrtos_sec_report_t *p_out);
```

**跑一遍安全基线自检**
- `p_out`：报告输出（必须非空）
**返回**：FAIL 的条数（0 = 没有硬失败；FINDING 不计入）

### `uint32 arkrtos_sec_count(const arkrtos_sec_report_t *p_rep, uint32 sta`

```c
uint32 arkrtos_sec_count(const arkrtos_sec_report_t *p_rep, uint32 state);
```

**报告里某一档的条数（外壳打印用；state 越界返回 0）**

### `const char *arkrtos_sec_state_name(uint32 state);`

```c
const char *arkrtos_sec_state_name(uint32 state);
```

**结论名：pass / fail / finding / skip**

## kernelsrc/include/arkrtos_selftest.h

**Startup and runtime self-test (SEC-G14): RAM window, CPU core,**
image CRC, clock cross-check.
IEC 61508 的诊断覆盖率问的不是「有没有测过」，而是「开机与运行期
各自能发现哪一类失效」。本模块给四类，每一类都写清覆盖范围与

### `typedef struct {`

```c
typedef struct {
```

**单项结果**

### `typedef struct {`

```c
typedef struct {
```

**一次运行的完整报告（固定四项，栈上放得下）**

### `int32 arkrtos_selftest_run(uint32 mask, arkrtos_selftest_report_t *out`

```c
int32 arkrtos_selftest_run(uint32 mask, arkrtos_selftest_report_t *out);
```

**跑指定项，结果写进 @p out。**
- `mask`：ARKRTOS_SELFTEST_ITEM_xxx 的或
- `out`：结果（不可为空）
**返回**：OK / ERR_PARAM / ERR_OFF / ERR_FAIL
> 说明：可在任务上下文与启动早期调用；不分配内存、不碰文件系统。

### `int32 arkrtos_selftest_patrol(arkrtos_selftest_report_t *out);`

```c
int32 arkrtos_selftest_patrol(arkrtos_selftest_report_t *out);
```

**运行期巡检：重算 RAM 窗口、只读区间 crc32 与开机值比对、时钟比值。**
- `out`：结果（可为空；为空时只返回码）
**返回**：同 arkrtos_selftest_run()
> 说明：巡检的 RAM 只测那块专用窗口 —— 运行中的其它内存不能写，写就是
制造故障而不是发现故障。

### `uint32 arkrtos_selftest_flash_crc(void);`

```c
uint32 arkrtos_selftest_flash_crc(void);
```

**开机那次算出的只读区间 crc32。**
**返回**：crc32；没算过（关档 / 板级没给区间）返回 0。

### `int32 arkrtos_selftest_forget(void);`

```c
int32 arkrtos_selftest_forget(void);
```

**忘掉已学到的基线（只读区间 crc 与时钟比值）。**
受控更新之后要重新学基线时用；忘了之后第一次巡检只学不比，
那一项报 SKIP。
**返回**：ARKRTOS_SELFTEST_OK

### `uint32 arkrtos_selftest_boot(void);`

```c
uint32 arkrtos_selftest_boot(void);
```

**开机自检入口：跑全部项，有 FAIL 就记日志与持久审计。**
**返回**：失败的位掩码（0 = 没有失败）
> 说明：由 arkrtos_init 在调度启动前后调（见 arkrtos_init.c 的接线）。失败
不阻止启动：诊断的职责是留下证据，要不要停机是产品策略。

### `int32 arkrtos_port_selftest_flash_span(uint32 *start, uint32 *len);`

```c
int32 arkrtos_port_selftest_flash_span(uint32 *start, uint32 *len);
```

**告诉自检「本板的只读镜像区间在哪」。**
- `start`：[out] 起始地址（物理地址 / 运行地址，按板子的映射给）
- `len`：[out] 字节长度
**返回**：0 = 支持；负 = 不支持

### `int32 arkrtos_port_selftest_clock(uint32 *now);`

```c
int32 arkrtos_port_selftest_clock(uint32 *now);
```

**第二路独立计数器（不能与 OS 节拍同源）。**
- `now`：[out] 当前读数（自由运行的 32 位计数，允许回绕）
**返回**：0 = 支持；负 = 不支持

## kernelsrc/include/arkrtos_sha256.h

**SHA-256 (FIPS 180-4), shared by the image/payload signature code and**
the console login (SEC-G01).
This used to be a static block inside arkrtos_sign.c, which meant the
only way to hash a runtime string was to turn the *image signature*

### `#define ARKRTOS_SHA256_LEN          (32u)`

```c
#define ARKRTOS_SHA256_LEN          (32u)
```

**Digest length in bytes.**

### `typedef struct {`

```c
typedef struct {
```

**Incremental hash context (caller owns it; may live on the stack).**

### `ARKRTOS_SHA256_UNUSED static void arkrtos_sha256_hash(const uint8 *dat`

```c
ARKRTOS_SHA256_UNUSED static void arkrtos_sha256_hash(const uint8 *data, uint32 len, uint8 out[32]) {
```

**One shot: digest of a single buffer (console login, small payloads).**

## kernelsrc/include/arkrtos_share.h

**Ark RTOS 共享内存分区表（内核 / Loader / App 运行期接口）**
分区布局在编译期由 config/arkrtos_partition.h 唯一定义，但该头文件
**只允许内核工程包含**。Loader 与 App 工程在运行期通过共享内存中的
本结构体获取布局信息（SVC 0x18 子命令 1 返回其地址），

### `#define ARKRTOS_PARTITION_MAGIC     (0x50415254u)`

```c
#define ARKRTOS_PARTITION_MAGIC     (0x50415254u)
```

**分区表魔数 "PART"，用于校验共享内存中的分区表是否有效**

### `#define ARKRTOS_PARTITION_VERSION   (10u)`

```c
#define ARKRTOS_PARTITION_VERSION   (10u)
```

**分区表结构版本。**
v1 -> v2: driver 区状态由「单槽四个平铺字段」改为「与 App 同构的槽位数组」。
v2 -> v3: 末尾追加每槽 autostart 标志。
v3 -> v4: 驱动区与 App 区合并为**统一镜像池**，槽位表按「镜像」而非
「固定分区槽」组织：每条记录带自己的类型（App/驱动）、基址与
占用单元数。
v4 -> v5: 池分配改为细粒度字节粒度（pool_alloc_unit），镜像可被搬移与
压实（新增 pool_usable_size / pool_reserve_sectors）；记录的
「占用单元数」换成「字节数」；镜像 RAM 由伙伴分配器按镜像
声明的 ram_size 现算，因此每条记录新增 ram_base / ram_size，
且槽位数组长度从 8 扩到 16。布局字段与记录字段再次全变，
版本必须升位。
v5 -> v6: 新增设备端布局配置区（安装模式 + 固定槽位表），分区表追加
layout_mode / layout_source / config_base / config_size /
cfg_slot_count 五个字段；Flash 布局变为
BOOT -> KERNEL -> CONFIG -> IMAGE_POOL，池基址随之后移
（旧镜像与旧工具必须同步升级），硬件兼容签名低 16 位升到 5。
v6 -> v7: 设备端配置区里原本只能写 0 的两个旋钮开始生效——
boot_delay_ms（自启前的调试器挂接窗口）与 flags 的
RAW_ALLOW 位（是否接受池内直接烧录的裸镜像）。分区表末尾
追加 cfg_boot_delay_ms / cfg_raw_allow 两个生效值，
让上位机能一眼看出设备到底按哪套配置在跑。
v7 -> v8: 小程序（MiniApp，见 arkrtos_mini.h）需要一个**瞬态** RAM 块：
运行时从镜像 RAM 池借、退出即归还，因此它不属于任何镜像槽位，
没法记在 slot_ram_* 里。末尾追加 mini_ram_base / mini_ram_size
两个字段专门给这个块记账，伙伴分配器把非零的它当作一个占用
区间（同一时刻最多一个小程序，所以一组字段就够）。
纯追加，已有字段偏移不变；硬件兼容签名不受影响（那是镜像侧的
代号，与分区表 ABI 无关）。
v8 -> v9: 小程序的内存布局由「一个 pow2 块」改成「代码块 + RAM 块」两块。
原来把代码与 RW/ZI+栈塞进同一块、块大小取
pow2_ceil(代码 + RAM)：pow2 是池的分配粒度，于是最常见的
「代码远小于 RAM」会被放大到接近两倍——代码 1KB + RAM 8KB 要
一块 16KB，分两块只要 1KB + 8KB。两块各自取 pow2、各自对齐
自己的大小，正好各占一个 MPU 区域（代码窗 / 数据窗），
数据窗也就不必再与代码窗共用「可执行」属性。
末尾追加 mini_code_base / mini_code_size；mini_ram_* 含义不变。
纯追加，已有字段偏移不变。
v9 -> v10: 小程序支持**同一时刻多个**：原来 4 个标量字段（mini_code_base /
mini_code_size / mini_ram_base / mini_ram_size）只能记一组块，
等于把「一个小程序」写进了 ABI。改成 4 个长度为
ARKRTOS_MINI_ARRAY_MAX 的数组，下标记同一个小程序的两块。
本次是**改字段**（标量变数组），不是纯追加：结构体尺寸变了，
共享 RAM 里的旧版本记录必须被识别成旧版本而不是按新布局读——
这正是 version 字段存在的理由，开机校验不过就整表重建。

### `#define ARKRTOS_MINI_ARRAY_MAX      (4u)`

```c
#define ARKRTOS_MINI_ARRAY_MAX      (4u)
```

**小程序块数组的固定长度（ABI 形状常量）。**
运行期同时能跑几个小程序由 ARKRTOS_MINI_MAX 决定（见 arkrtos_features.h），
它必须 <= 本值；数组长度写死是为了让结构体尺寸与偏移跨版本稳定。

### `#define ARKRTOS_SLOT_ARRAY_MAX      (16u)`

```c
#define ARKRTOS_SLOT_ARRAY_MAX      (16u)
```

**槽位数组的固定长度（ABI 形状常量）。**
实际使用的槽位数由运行期字段 slot_max 决定，必须 <= 本值；
数组长度写死是为了让结构体尺寸与偏移跨版本稳定。

### `#define ARKRTOS_SLOT_FREE           (0u)   /* 记录未使用，对应 Flash 区间可被分配 */`

```c
#define ARKRTOS_SLOT_FREE           (0u)   /* 记录未使用，对应 Flash 区间可被分配 */ #define ARKRTOS_SLOT_APP            (1u)   /* 用户应用镜像 */ #define ARKRTOS_SLOT_DRIVER         (2u)   /* 用户驱动镜像 */
```

**槽位类型（与 arkrtos_app_image.h 的 ARKRTOS_APP_TYPE_x 同值）**

### `#define ARKRTOS_APP_SLOT_EMPTY      (0u)    /* 空槽位 */ #define ARKRTOS_`

```c
#define ARKRTOS_APP_SLOT_EMPTY      (0u)    /* 空槽位 */ #define ARKRTOS_APP_SLOT_LOADED     (1u)    /* 已写入镜像并通过校验 */ #define ARKRTOS_APP_SLOT_RUNNING    (2u)    /* 已注册为任务并运行 */ #define ARKRTOS_APP_SLOT_INVALID    (3u)    /* 槽位有内容但校验失败（魔数/兼容签名/CRC 不符） */ #define ARKRTOS_APP_SLOT_INSTALLING (4u)    /* 正在安装：写入未完成，不可启动（掉电后由 CRC 判定为 INVALID） */ #define ARKRTOS_APP_SLOT_RAW        (5u)    /* 开发期裸镜像（无镜像头）：占用区间不参与分配，也不参与压实 */
```

**槽位状态**

### `typedef struct {`

```c
typedef struct {
```

**分区表（存放于共享内存起始处）**
由内核在启动时填充静态布局，运行期由 Loader 更新槽位状态。
Loader / App 只读布局字段，写状态字段前须确认自己拥有该槽位。
Flash 统一镜像池：pool_base 起、pool_size 字节，按
pool_alloc_unit 粒度做首适配分配（镜像向后紧邻排列），
尾部 pool_reserve_sectors 个扇区始终留空作为压实的搬移余量。
pool_sector 只是芯片的物理擦除单位，与分配粒度无关。
RAM：镜像的 .data/.bss/栈由伙伴分配器从 slot_ram_base 起、
slot_ram_total 字节的池里按镜像头声明的 ram_size 切块，
块大小落在 [slot_ram_min_block, slot_ram_max_block]。
每条记录带自己的 ram_base / ram_size，两块镜像永不共用 RAM。

## kernelsrc/include/arkrtos_shell.h

**Ark RTOS 内核 Shell 控制台（ark-shell 移植）对外接口**
控制台任务独占 SHELL_DEV_NAME 串口，提供 App/驱动/任务的启停与
查询、故障读数、串口安装等人机命令。
串口归属约定：开启 shell 后不再注册常驻安装任务（见

### `int32 arkrtos_shell_init(void);`

```c
int32 arkrtos_shell_init(void);
```

**初始化并注册内核 Shell 控制台任务**
**返回**：成功返回任务号（>0）；SHELL_ENABLE 为 0 时返回 0
需在调度启动之前调用（紧跟 arkrtos_loader_start_autostart*() 之后）。

### `int32 arkrtos_shell_uart_handle(void);`

```c
int32 arkrtos_shell_uart_handle(void);
```

**取控制台已打开的串口句柄**
**返回**：设备句柄；尚未打开时返回 -1
安装窗口复用同一个句柄收镜像，语义上比再 open 一次更清楚。

### `int32 arkrtos_shell_uart_open(void);`

```c
int32 arkrtos_shell_uart_open(void);
```

**打开控制台串口（已打开则直接返回既有句柄）**
**返回**：设备句柄；打开失败返回 -1

### `int32 arkrtos_shell_ext_register(const arkrtos_ushell_cmd_t *cmd);`

```c
int32 arkrtos_shell_ext_register(const arkrtos_ushell_cmd_t *cmd);
```

**往内核控制台注册一条用户态（App / 驱动）命令**
- `cmd`：用户态描述符；name / help 会被复制进内核 RAM，
所以镜像卸载后不会留下指向已擦除 Flash 的悬垂指针
**返回**：ARKRTOS_USHELL_OK 或负错误码（见 arkrtos_ushell.h）
供内核分发层（SVC 0x1A 子命令 1）调用；用户态请用
arkrtos_shell_cmd_register()，不要直接调用本函数。

### `int32 arkrtos_shell_ext_unregister(const char *name);`

```c
int32 arkrtos_shell_ext_unregister(const char *name);
```

**注销一条用户态命令（按名字，不区分大小写）**
**返回**：ARKRTOS_USHELL_OK 或负错误码

### `int32 arkrtos_shell_release_task(uint32 task_id);`

```c
int32 arkrtos_shell_release_task(uint32 task_id);
```

**Drop every user command registered by one task**
- `task_id`：owner task id (0 = kernel, nothing to drop)
**返回**：number of entries released
Hooked into task teardown so an App cannot leave its command name
reserved after it is stopped or uninstalled.

### `int32 arkrtos_board_shell_register(int32 idx);`

```c
int32 arkrtos_board_shell_register(int32 idx);
```

**板级命令扩展点（板级实现，内核在命令表建好后调用一次）**
- `idx`：命令表里第一个空闲槽位
**返回**：追加完成后新的表长；没有追加就原样返回 idx
调用点在 register_kernel_commands() 末尾，也就是 ark_shell_init()
重建命令表之后。板级命令只能在这里登记：在那之前写 g_cmd_table
会被整表覆盖，现场表现是命令凭空消失（"sdram: command not found"）。
返回表长的约定与 arkvim_shell_register()/arkc_shell_register() 一致。

### `int32 arkrtos_shell_print_n(const char *msg, uint32 len);`

```c
int32 arkrtos_shell_print_n(const char *msg, uint32 len);
```

**向控制台输出一段有界长度的文本（不追加换行）**
- `msg`：文本首地址
- `len`：输出长度；由分发层先探测上限，避免在内核侧做无界 strlen
**返回**：ARKRTOS_USHELL_OK 或负错误码
SVC 处理运行在用户任务的 PSP 上（App 栈 4K、驱动栈 1K），
因此这里用内核静态缓冲分段输出，不在调用者栈上开临时数组。

### `int32 arkrtos_shell_resolve_path(const char *in, char *out, uint32 cap`

```c
int32 arkrtos_shell_resolve_path(const char *in, char *out, uint32 cap);
```

**把一个用户输入的路径解析成命名空间绝对路径**
- `in`：用户输入的路径（绝对、相对、~/ 都接受）
- `out`：输出缓冲；解析失败时内容不动
- `cap`：输出缓冲长度
**返回**：0=成功；-1=参数非法或解析结果装不下
相对路径按 shell 当前目录解析，"." 与 ".." 按 Linux 语义消化。
存在的理由是「一个 shell 只该有一个 cwd 语义」：组件（如 vim
命令）要接受用户给的路径时，必须和提示符下敲同一个路径得到同
一个文件，而不是各写一份略有差别的拼接规则。
装不下时返回 -1 而不是悄悄截断——截断后的路径会指向另一个文件。
> 说明：只在 ARKRTOS_USE_VFS=1 的构建里存在（分辨率依赖 VFS 路径语义）。

## kernelsrc/include/arkrtos_shell_auth.h

**Console login for the kernel shell (SEC-G01).**
Four entry points:
arkrtos_shell_auth_init()   - reset the state (boot starts locked)
arkrtos_shell_auth_gate()   - the shell's gate hook: 0 lets the

### `void arkrtos_shell_auth_init(void);`

```c
void arkrtos_shell_auth_init(void);
```

**Reset to "locked, no failures".  Called once from the shell task.**

### `int arkrtos_shell_auth_gate(const char *name);`

```c
int arkrtos_shell_auth_gate(const char *name);
```

**Gate hook: 0 = allowed, -1 = refused (reason already printed).**

### `int arkrtos_shell_auth_locked(void);`

```c
int arkrtos_shell_auth_locked(void);
```

**1 while the console refuses everything but login/logout/help.**

### `int arkrtos_shell_auth_cmd_login(int argc, char **argv);`

```c
int arkrtos_shell_auth_cmd_login(int argc, char **argv);
```

**`login <password>`**

### `int arkrtos_shell_auth_cmd_logout(int argc, char **argv);`

```c
int arkrtos_shell_auth_cmd_logout(int argc, char **argv);
```

**`logout`**

## kernelsrc/include/arkrtos_sign.h

**App image signature check (HMAC-SHA256).  Optional: ARKRTOS_USE_IMAGE_SIGN.**
The image header has always carried a `signature[64]` placeholder that
nothing read.  This module finally fills it in: the packer computes an
HMAC-SHA256 over the image and stores it in the first 32 bytes of that

### `#define ARKRTOS_SIGN_LEN            (32u)`

```c
#define ARKRTOS_SIGN_LEN            (32u)
```

**Signature length in bytes (HMAC-SHA256 output).**
> 说明：Stored in signature[0..32); signature[32..64) stays zero.

### `#define ARKRTOS_SIGN_KEY_LEN        (32u)`

```c
#define ARKRTOS_SIGN_KEY_LEN        (32u)
```

**Pre-shared key length in bytes.**

### `void arkrtos_sign_image(const uint8 *image, const arkrtos_app_header_t`

```c
void arkrtos_sign_image(const uint8 *image, const arkrtos_app_header_t *p_hdr, uint8 out[ARKRTOS_SIGN_LEN]);
```

**Compute an image's signature into out[ARKRTOS_SIGN_LEN].**
- `image`：start of the image (header + reloc table + payload)
- `p_hdr`：its parsed header
- `out`：receives ARKRTOS_SIGN_LEN bytes
> 说明：Only exists in the HMAC build.  The Ed25519 build has no private key on
the device, so it genuinely cannot compute a signature - the symbol is
absent rather than present-and-wrong.

### `void arkrtos_sign_digest(const uint8 *image, const arkrtos_app_header_`

```c
void arkrtos_sign_digest(const uint8 *image, const arkrtos_app_header_t *p_hdr, uint8 out[32]);
```

**SHA-256 digest of exactly the bytes the signature covers.**
- `image`：start of the image (header + reloc table + payload)
- `p_hdr`：its parsed header
- `out`：receives 32 bytes
> 说明：The Ed25519 signature in p_hdr->signature[0..64) is over this digest,
so packing-side and device-side agree iff both hash the same fields.
Exposed because the device holds no private key: reading the digest
reveals nothing that reading the image does not.

### `int32 arkrtos_sign_verify(const uint8 *image, const arkrtos_app_header`

```c
int32 arkrtos_sign_verify(const uint8 *image, const arkrtos_app_header_t *p_hdr);
```

**Check the signature stored in p_hdr->signature against the image.**
**返回**：0 = matches, -1 = does not.
> 说明：HMAC build: 32-byte MAC compared in constant time.
Ed25519 build: 64-byte signature over a SHA-256 digest of the same
covered bytes; the comparison is the signature check itself, so an
early exit leaks nothing beyond "invalid".

### `void  arkrtos_sign_stream_begin(const uint8 *image);`

```c
void  arkrtos_sign_stream_begin(const uint8 *image);
```

Streaming MAC, for the install path that never holds the whole nominal
image in RAM.  Feed the header (as written to Flash), then the nominal
reloc table and payload bytes exactly as they arrive over the wire, then
compare against p_hdr->signature.  Same coverage as arkrtos_sign_image();
one such transfer is in flight at a time, so the state is module-static.

### `void arkrtos_sign_payload(const uint8 *data, uint32 len, uint8 out[ARK`

```c
void arkrtos_sign_payload(const uint8 *data, uint32 len, uint8 out[ARKRTOS_SIGN_LEN]);
```

**一次算出 data[0..len) 的 tag；out 收 ARKRTOS_SIGN_LEN 字节**

### `int32 arkrtos_sign_payload_check(const uint8 *data, uint32 len, const `

```c
int32 arkrtos_sign_payload_check(const uint8 *data, uint32 len, const uint8 tag[ARKRTOS_SIGN_LEN]);
```

**比较 data[0..len) 的 MAC 与 tag（常量时间）**
**返回**：0 = 一致，-1 = 不符

### `void  arkrtos_sign_payload_begin(void);`

```c
void  arkrtos_sign_payload_begin(void);
```

**流式三件套（begin / update / end）：装载器不把整份文件读进 RAM 时用**
> 说明：一次只能有一路在算（状态是模块静态的），装载路径本身是串行的。

### `void  arkrtos_sign_payload_update(const uint8 *data, uint32 len);`

```c
void  arkrtos_sign_payload_update(const uint8 *data, uint32 len);
```

**喂一块数据给流式 MAC；没 begin 过就调用会被静默丢弃**

### `int32 arkrtos_sign_payload_end(const uint8 tag[ARKRTOS_SIGN_LEN]);`

```c
int32 arkrtos_sign_payload_end(const uint8 tag[ARKRTOS_SIGN_LEN]);
```

**返回**：0 = 一致，-1 = 不符（或没有 begin 过）

## kernelsrc/include/arkrtos_smp.h

**SMP 骨架：每核状态、次核启动入口、核间中断通路（默认关）**
必须先把话说清楚：**本内核的调度器是单核设计**——当前任务号
是全局的（arkrtos_current_task_id）、就绪表是全局位图、延迟
队列也是全局一份。打开 ARKRTOS_USE_SMP 不会把这些变成每核一份，

### `typedef struct {`

```c
typedef struct {
```

**单核状态块**
online 由次核自己在启动入口里置位（CPU0 由 init 置位）；
started 只表示"port 层接受了启动请求"。

### `int32 arkrtos_smp_init(void);`

```c
int32 arkrtos_smp_init(void);
```

**引导次核**
CPU0（调用者）直接标记上线；1..ARKRTOS_CPU_NUM-1 逐个调用
arkrtos_port_cpu_start()。
**返回**：启动请求被接受的核数（含 CPU0）；port 层不支持的核不计入
> 说明：返回 N 只代表"N 个核的启动请求被接受"，上线与否要看掩码。

### `void arkrtos_smp_secondary_main(uint32 cpu);`

```c
void arkrtos_smp_secondary_main(uint32 cpu);
```

**次核启动入口（由 port 层在次核上调用）**
- `cpu`：硬件核号（必须落在 1..ARKRTOS_CPU_NUM-1）
> 说明：会把该核标记上线、开中断，然后进入空转循环，永不返回。
核号越界时什么都不标记，直接空转——宁可停在那里，也不要让一个
不知道自己是几号核的 CPU 去改别人的状态。

### `void arkrtos_smp_cpu_online(uint32 cpu);`

```c
void arkrtos_smp_cpu_online(uint32 cpu);
```

**把指定核标记为上线（幂等）**
- `cpu`：硬件核号，越界直接忽略
> 说明：次核启动入口内部调用它；移植层若自己完成了启动，也可以直接调。

### `arkrtos_smp_cpu_t *arkrtos_smp_cpu_self(void);`

```c
arkrtos_smp_cpu_t *arkrtos_smp_cpu_self(void);
```

**当前核的状态块**
> 说明：arkrtos_port_cpu_id() 返回值越界时收敛到核 0：核号读错不应该变成
越界写。

### `uint32 arkrtos_smp_online_count(void);`

```c
uint32 arkrtos_smp_online_count(void);
```

**在线核数（按掩码统计）**

### `uint32 arkrtos_smp_online_mask_get(void);`

```c
uint32 arkrtos_smp_online_mask_get(void);
```

**在线核掩码**

### `void arkrtos_smp_tick(void);`

```c
void arkrtos_smp_tick(void);
```

**记一拍（由各核的 tick 中断调用），只累加当前核的计数**

### `int32 arkrtos_smp_send_ipi(uint32 cpu);`

```c
int32 arkrtos_smp_send_ipi(uint32 cpu);
```

**发核间中断**
- `cpu`：目标核号
**返回**：0 = 已交给 port 层发出；-1 = 核号越界 / 该核未上线 / port 不支持

### `int32 arkrtos_smp_ping_main(uint32 cpu);`

```c
int32 arkrtos_smp_ping_main(uint32 cpu);
```

**请指定次核在下一个 IPI 上顺手回一个 IPI 给 CPU0（R1 的回执读数）**
- `cpu`：目标次核号（1..ARKRTOS_CPU_NUM-1）
**返回**：0 = 已登记并已发出；-1 = 核号越界 / 该核未上线 / port 不支持
这不是「失效回执」，只是「主核那条接收路径真的通」的读数：
次核在 arkrtos_smp_ipi_handler() 里看到 ipi_back_req 就把本核
ipi_back++ 并 arkrtos_smp_send_ipi(0)，CPU0 侧则读自己的
ipi_count。send_ipi(0) 两侧都必须被允许，否则这条路径不存在。
> 说明：关档（ARKRTOS_USE_SMP=0）时不存在。

### `void arkrtos_smp_ipi_handler(void);`

```c
void arkrtos_smp_ipi_handler(void);
```

**核间中断服务例程（由 port 层的 IPI 中断调用）**
> 说明：默认实现累加当前核的 ipi_count；若该核的 ipi_back_req 被登记为 1，
顺手回一个 IPI 给 CPU0 并把 ipi_back++（R1 的双向读数）。需要真实
动作（例如踢调度）时，应用提供同名强符号即可覆盖（__weak）。

### `void arkrtos_smp_idle_loop(void);`

```c
void arkrtos_smp_idle_loop(void);
```

**次核空转一步：累加 idle_count 后 WFI**
> 说明：默认次核循环就是它；将来接每核调度器时，把这一步换成 idle 任务的
调度入口。

## kernelsrc/include/arkrtos_smp_sched.h

**调度分核（AMP）：次核自己的运行队列 + 显式任务迁移（默认关）**
先把边界说清楚，免得被读成"支持对称多核"：
**全局调度器没有改**。arkrtos_current_task_id、就绪位图、延时链
仍然是 CPU0 那一份，单核行为逐字节不变。本模块只做一件事：

### `#define ARKRTOS_SMP_SCHED_NIL           (-1)`

```c
#define ARKRTOS_SMP_SCHED_NIL           (-1)
```

**"本核空闲"的哨兵值（队列里/当前任务号都用它表示没有任务）**

### `void arkrtos_smp_sched_enter(uint32 cpu);`

```c
void arkrtos_smp_sched_enter(uint32 cpu);
```

**次核进入调度域（不返回）**
- `cpu`：硬件核号（必须 1..ARKRTOS_CPU_NUM-1）
由 arkrtos_smp_secondary_main() 调用：本核节拍定时器起来后，
在 WFI 循环里等第一拍——第一拍把空闲帧存进本核的 idle 槽，
之后的每一拍都从这里换到（或被换回）任务帧。
> 说明：第一次节拍之前本核不跑任何任务。本核栈由汇编入口
(arkrtos_smp_secondary_entry) 设好，这里不再动 sp。

### `int32 arkrtos_smp_sched_task_to(int32 task_id, uint32 cpu);`

```c
int32 arkrtos_smp_sched_task_to(int32 task_id, uint32 cpu);
```

**把任务迁到指定次核**
- `task_id`：任务号（1..task_count）
- `cpu`：目标核号（1..ARKRTOS_CPU_NUM-1；0 不走这里）
**返回**：0=已入次核运行队列；-1=任务号/核号非法；-2=目标核是 0（应调
arkrtos_smp_sched_task_back）；-3=任务不是 READY（RUNNING/WAIT/
DELAY/INVALID 一律拒绝）；-4=任务已归别的核；-5=目标队列满；
-6=任务正在 CPU0 上跑（运行中的任务仍挂在就绪链上，迁它等于
让两核共用一份栈帧，必须先等它阻塞或让出）
> 说明：只在本核（CPU0）调用：它会摘 CPU0 的就绪链，那是全局结构。

### `int32 arkrtos_smp_sched_task_back(int32 task_id);`

```c
int32 arkrtos_smp_sched_task_back(int32 task_id);
```

**把迁出去的任务要回 CPU0**
- `task_id`：任务号
**返回**：0=请求已登记（下一拍生效）；-1=任务号非法；-4=该任务本来就在 CPU0
只是置请求位，不搬任何链表：次核在下一次节拍里把任务摘出来、
置回 CPU0 归属并登记归还；CPU0 每拍 arkrtos_smp_sched_poll()
把它重新挂回就绪链。请求登记后重复调用是幂等的。

### `uint32 arkrtos_smp_sched_switch(uint32 cpu, uint32 frame);`

```c
uint32 arkrtos_smp_sched_switch(uint32 cpu, uint32 frame);
```

**次核节拍上下文里的调度决策**
- `cpu`：本核号
- `frame`：本次异常压在被中断上下文栈上的帧指针
**返回**：要 ertn 回去的帧指针（可能已换成另一个任务，或换回本核空闲帧）
> 说明：只在次核的异常入口调用，且调用时中断已关（在异常里）。它自己
用本核自旋锁与 CPU0 的迁移/回收动作互斥。

### `void arkrtos_smp_sched_tick(uint32 cpu);`

```c
void arkrtos_smp_sched_tick(uint32 cpu);
```

**次核记一拍（由次核的定时器中断调用）**

### `void arkrtos_smp_sched_poll(void);`

```c
void arkrtos_smp_sched_poll(void);
```

**CPU0 每拍回收"要回来"的任务**
> 说明：由 arkrtos_kernel_tick_handler 的节拍体调用（仅在开关打开时编译）。
没有待回收任务时是一次常数级判断。

### `int32 arkrtos_smp_sched_cur(uint32 cpu);`

```c
int32 arkrtos_smp_sched_cur(uint32 cpu);
```

**当前在指定核上运行的任务下标**
**返回**：-1=该核空闲（或核号非法）

### `int32 arkrtos_smp_sched_sym_stat(uint32 cpu, uint32 *out);`

```c
int32 arkrtos_smp_sched_sym_stat(uint32 cpu, uint32 *out);
```

**对称档读数：次核上"用户任务真的跑起来"的证据（给 QEMU 夹具用）**
- `cpu`：次核号（1..CPU_NUM-1；0 号核没有这条读数）
- `out`：至少 4 个字的数组：[0] 切入 PLV3 任务的次数（>=1 即证据）、
[1] 本核换帧次数、[2] 本核当前任务下标（0xFFFFFFFF=空闲）、
[3] 本核节拍计数
**返回**：0=成功；-1=out 为空 / 核号非法
> 说明：只在 `ARKRTOS_USE_SMP_SYMMETRIC=1` 时存在；关档不声明符号。

### `uint32 arkrtos_smp_sched_resume(uint32 cpu, uint32 frame);`

```c
uint32 arkrtos_smp_sched_resume(uint32 cpu, uint32 frame);
```

**故障摘任务后、次核现场「续上」新任务（对称档专用）**
- `cpu`：本核号（必须是次核）
- `frame`：已由 arkrtos_cpu_fault_kill() 换成的新任务帧
**返回**：要 ertn 恢复的帧
与 arkrtos_smp_sched_switch() 的区别只有「换人」这一步：故障路径里
arkrtos_sched_activate() 已经换过了，这里只补本核记账与出口计划
（装窗口 / 补 PRMD 在次核汇编出口的 arkrtos_smp_sched_prepare 落地）。
> 说明：只能在**次核异常里、且已经换帧之后**调用；调用时本核仍持有 trap
入口那一层内核锁（出口还会 bkl_leave 一次）。

### `uint8 arkrtos_smp_sched_owned_by_other(int32 task_idx);`

```c
uint8 arkrtos_smp_sched_owned_by_other(int32 task_idx);
```

**该任务是否归别的核**
- `task_idx`：任务下标（0 起）
**返回**：1=归次核（CPU0 的就绪集/自检必须跳过它），0=归 CPU0
> 说明：开关关着时不存在这个符号；CPU0 侧的调用点都在同一开关内。

### `int32 arkrtos_smp_sched_selftest(uint32 *out);`

```c
int32 arkrtos_smp_sched_selftest(uint32 *out);
```

**读数快照（给自测/串口打印用）**
- `out`：至少 8 个字的数组，依次写：
[0] 次核当前任务下标（-1=idle 转成 0xFFFFFFFF 报）
[1] 次核运行队列长度
[2] 次核切换次数
[3] 迁入次数
[4] 迁出次数
[5] 次核节拍计数
[6] 待回收队列非空标志
[7] 次核归属任务数（全表统计）
**返回**：0=成功；-1=out 为空或没有次核

### `void arkrtos_smp_sched_prepare(void *frame);`

```c
void arkrtos_smp_sched_prepare(void *frame);
```

**次核恢复现场前的最后一步：装窗口 + 补帧特权级（R3）**
- `frame`：即将被 ertn 恢复的帧
**只能由 arkrtos_context.S 的次核异常入口调用**，且必须在切到
本核静态栈之后（此刻 sp 还指向被打断任务的栈，可能就在旧窗口里，
就地写栈会改到别人的帧）。其余核/其余上下文调用等于自己把窗口
换掉，调用方的栈可能当场失效。

### `uint32 arkrtos_smp_trap_stack_base(void);`

```c
uint32 arkrtos_smp_trap_stack_base(void);
```

**本核静态 trap 栈的地址区间（含头不含尾）**
次核异常入口与调度器用它判断「这个帧指针是不是落在 trap 栈上」。
落在上面只说明一件事：这次异常打断的是上一次异常的处理程序
（嵌套异常）。此时帧不能当成任务上下文保存/恢复，栈也要接着被
打断的那一段往下用 —— 详见 arkrtos_context.S 次核入口的注释。

### `int32 arkrtos_smp_sched_win_stat(uint32 *out);`

```c
int32 arkrtos_smp_sched_win_stat(uint32 *out);
```

**次核窗口读数（R3）**
- `out`：至少 3 个字的数组：[0] 次核装窗口成功的次数；
[1] 最近一次 install 的返回码（0=成功，负值=该档不支持/失败）；
[2] 次核当前装着的空间号（0xFFFFFFFF=没装过）
**返回**：0=成功；-1=out 为空 / 没有次核 / 本档没有次核窗口这条路

### `uint32 arkrtos_smp_sched_win_space(uint32 cpu);`

```c
uint32 arkrtos_smp_sched_win_space(uint32 cpu);
```

**某核当前装着的窗口空间号（R4：失效回执要判断「该不该撤」）**
- `cpu`：硬件核号
**返回**：空间号；0xFFFFFFFF = 不知道 / 该核没装过 / 本档没有每核窗口
> 说明：「不知道」不许当成 0：空间 0 是真实空间，混起来会让目标核去撤一个
它根本没有的条目，然后回一个看起来成功的回执。

### `#define ARKRTOS_SMP_BALANCE_MAX        4`

```c
#define ARKRTOS_SMP_BALANCE_MAX        4
```

**自动均衡候选表的上限**
> 说明：候选表是"任务号"的固定小数组，不占 TCB、不改任务结构。上限是
有意压低的一个常数：这套策略只该服务少数几个纯计算任务，放进
几十个只会让"谁被迁走了"变得不可解释。

### `int32 arkrtos_smp_sched_auto_add(int32 task_id);`

```c
int32 arkrtos_smp_sched_auto_add(int32 task_id);
```

**把一个任务登记为可自动迁移的候选**
- `task_id`：任务号（1..task_count）
**返回**：0=已登记；-1=任务号非法；-2=候选表满；-3=已经在表里
调用方必须自己保证这个任务**不发 SVC、不调任何内核 API**：
次核没有跨核保护，自动迁移一个会发 SVC 的任务等于让它当场
致命停机。本模块无法从任务体看出这件事，所以登记是显式的。

### `int32 arkrtos_smp_sched_auto_del(int32 task_id);`

```c
int32 arkrtos_smp_sched_auto_del(int32 task_id);
```

**把一个任务从候选表里摘掉**
**返回**：0=已摘掉；-1=任务号非法；-4=本来就不在表里
> 说明：只改候选表，不搬任何队列：已经迁到次核的任务仍然归次核，
要它回来请调 arkrtos_smp_sched_task_back()。

### `uint32 arkrtos_smp_sched_auto_count(void);`

```c
uint32 arkrtos_smp_sched_auto_count(void);
```

**当前候选任务数**

### `int32 arkrtos_smp_sched_balance_stat(uint32 *out);`

```c
int32 arkrtos_smp_sched_balance_stat(uint32 *out);
```

**读数快照（给自测/串口打印用）**
- `out`：至少 4 个字的数组，依次写：自动迁出次数 / 自动要回次数 /
"次核空闲但没有可迁候选"的拍数 / 本策略跑了多少拍
**返回**：0=成功；-1=out 为空

## kernelsrc/include/arkrtos_smp_shootdown.h

**跨核 TLB 失效 + 回执（R4，默认关）**
这里做的**不是**「发个 IPI 然后假定目标核已经失效」。协议是：
发起核：给每个在线核写一条请求（空间 / VA / 页数 / 序号），
发 IPI，然后**等那个核把 ack 写回序号**；

### `typedef struct {`

```c
typedef struct {
```

**每个目标核一条请求槽：seq 是发布点（最后写），ack 是回执**
arkrtos_smp_ipi_handler() 在打开 ARKRTOS_USE_SMP_TLB_SD 后于尾部调用
arkrtos_smp_sd_target_poll()，它按本核下标取槽，先读 seq 再读参数：
发起侧先写 space/va/pages/last_rc 再写 seq（两条 __sync_synchronize
夹住），所以目标核看到新 seq 时参数一定已经是这条请求的。
目标核处理完把 ack 写成同一个 seq —— 回执由目标核写、发起核只读。

### `int32 arkrtos_smp_tlb_shootdown(uint32 space, unsigned long va, uint32`

```c
int32 arkrtos_smp_tlb_shootdown(uint32 space, unsigned long va, uint32 pages);
```

**让所有在线核失效某个空间的一段 VA（R4）**
- `space`：空间号
- `va`：起始 VA（按 4 KB 对齐）
- `pages`：页数（>= 1）
**返回**：0 = 全部目标核都回了执
**返回**：-1 = 参数/环境不允许（页数为 0、VA 未对齐、没有第二个在线核）
**返回**：-2 = 有目标核在迭代上限内没回执（如实失败，绝不当成功）
**返回**：-3 = IPI 发不出去
发起核自己**不**在这里撤条目：它的窗口由调用方按自己的上下文
管（activate / install_space_window 都会在改完账本后自行撤铺），
在这里再撤一次只会把调用方的栈搞掉。
> 说明：只能在任务上下文调用（这里会自旋等回执，占着 CPU 不放）；
中断上下文调用会把目标核饿死。

### `void arkrtos_smp_sd_target_poll(void);`

```c
void arkrtos_smp_sd_target_poll(void);
```

**目标侧：在 IPI 处理里处理本核的请求槽（R4）**
arkrtos_smp_ipi_handler() 在打开本开关后会调用它。幂等：
同一个 seq 处理过一次就不再处理（ack 已经是它了）。

## kernelsrc/include/arkrtos_smp_symmetric.h

**对称调度的准入锁：全局内核锁（BKL，默认关）**
本模块只提供一样东西——**所有核的内核入口共用的一把锁**。它不
调度、不改任务表，也不假装自己让内核变成可伸缩 SMP。
## 为什么是一把大锁，而不是逐对象的细粒度锁

### `uint32 arkrtos_smp_bkl_enter(void);`

```c
uint32 arkrtos_smp_bkl_enter(void);
```

**拿内核锁（可重入：本核已持有时只加深嵌套）**
**返回**：拿锁之后的嵌套深度（>=1）
> 说明：只在关中断的异常上下文调用。第一次拿锁会自旋等另一颗核出内核。
自旋是**无上限**的：另一颗核的内核临界区都是有限长的（没有睡眠、
没有 IO 等待），所以"自旋到死"只可能出现在纪律被违反时——那时
机器本来也已经错了，用超时兜住只会把死锁变成静默的数据竞争。

### `void arkrtos_smp_bkl_leave(void);`

```c
void arkrtos_smp_bkl_leave(void);
```

**放内核锁（嵌套深度减一，减到 0 才真正释放）**
> 说明：未持有时调用是空操作（防御性，不破坏锁状态）。

### `uint32 arkrtos_smp_bkl_depth(void);`

```c
uint32 arkrtos_smp_bkl_depth(void);
```

**本核当前的嵌套深度**
**返回**：0=本核没持有

### `uint32 arkrtos_smp_bkl_held(void);`

```c
uint32 arkrtos_smp_bkl_held(void);
```

**本核是否持有**
**返回**：1=持有，0=没持有

### `uint32 arkrtos_smp_bkl_release_all(void);`

```c
uint32 arkrtos_smp_bkl_release_all(void);
```

**彻底放锁，返回放之前的深度**
**返回**：放之前的嵌套深度（0 表示本来就没持有）
切任务前调用：把深度存进被换下任务的 TCB，等它被恢复时再用
arkrtos_smp_bkl_restore() 拿回同一深度。

### `void arkrtos_smp_bkl_restore(uint32 depth);`

```c
void arkrtos_smp_bkl_restore(uint32 depth);
```

**把锁拿回到指定深度**
- `depth`：arkrtos_smp_bkl_release_all() 的返回值
> 说明：只用于恢复被换下任务的现场；depth 为 0 时是空操作。

### `int32 arkrtos_smp_bkl_stat(uint32 *out);`

```c
int32 arkrtos_smp_bkl_stat(uint32 *out);
```

**读数快照（自测/串口打印用）**
- `out`：至少 8 个字的数组，依次写：
[0] 最外层获取次数（重入不计）  [1] 重入获取次数
[2] 自旋轮询总数                [3] 单次自旋最大轮询数
[4] "进来时已被占"的次数        [5] 观察到的最大嵌套深度
[6] 当前持有者核号（0xFFFFFFFF=空闲）
[7] 当前持有者的嵌套深度
**返回**：0=成功；-1=out 为空

### `void arkrtos_smp_sym_set_running(uint32 cpu, int32 task_id);`

```c
void arkrtos_smp_sym_set_running(uint32 cpu, int32 task_id);
```

**登记"任务 X 在这个核上跑"**
- `cpu`：硬件核号
- `task_id`：任务号（0 = 空闲任务）

### `int32 arkrtos_smp_sym_running(uint32 cpu);`

```c
int32 arkrtos_smp_sym_running(uint32 cpu);
```

**该核当前在跑的任务号**
**返回**：任务号；-2 = 该核没跑任何东西（尚未启动）

### `int32 arkrtos_smp_sym_busy_elsewhere(int32 task_idx);`

```c
int32 arkrtos_smp_sym_busy_elsewhere(int32 task_idx);
```

**该任务是否正在**别的**核上跑**
- `task_idx`：任务下标（0 起）
**返回**：1 = 正在别的核上跑（本核的就绪选择必须跳过它）
判据是"登记的运行核不是本核"，不是任务状态：一个 status=RUNNING
的任务在 CPU0 的模型里仍然挂在就绪桶里（时间片轮转靠这个），
所以只看 status 会把次核上正在跑的任务再挑一遍。

### `void arkrtos_smp_sym_depth_store(int32 task_id, uint32 depth);`

```c
void arkrtos_smp_sym_depth_store(int32 task_id, uint32 depth);
```

**换下任务时：记下它被换下时的内核锁嵌套深度**
- `task_id`：被换下的任务号（0 = 空闲任务）
- `depth`：arkrtos_smp_bkl_release_all() 的返回值

### `void arkrtos_smp_sym_depth_restore(int32 task_id);`

```c
void arkrtos_smp_sym_depth_restore(int32 task_id);
```

**恢复任务时：把内核锁拿回到它被换下时的深度**
- `task_id`：即将恢复的任务号（0 = 空闲任务）
> 说明：新任务从没存过深度，按 0 处理（拿 0 次锁）。

### `void arkrtos_smp_sym_switch_out(int32 old_id);`

```c
void arkrtos_smp_sym_switch_out(int32 old_id);
```

**换下任务时的两件事：放掉内核锁、把深度记到该任务名下**
- `old_id`：被换下的任务号（0 = 空闲任务）
> 说明：由调度切换路径在**真正 ertn 到新帧之前**调用。此后到新任务恢复
现场之间，本核不在内核里，另一颗核可以自由进内核。

### `void arkrtos_smp_sym_switch_in(int32 task_id);`

```c
void arkrtos_smp_sym_switch_in(int32 task_id);
```

**恢复任务时的两件事：登记"本核在跑它"、把锁拿回同一深度**
- `task_id`：即将恢复的任务号（0 = 空闲任务）
> 说明：由端口层的 trap 出口在拿到新帧之后调用——那时本核已经回到
"内核里"，与 entry 处的 arkrtos_smp_bkl_enter() 严格配对。

### `void arkrtos_smp_sym_switch_in_task(int32 task_id);`

```c
void arkrtos_smp_sym_switch_in_task(int32 task_id);
```

**恢复任务的「就地切换路径」版本：只把任务自己的深度拿回来**
- `task_id`：即将恢复的任务号
> 说明：与 arkrtos_smp_sym_switch_in() 的差别只有一处：**不加入口那一层**。
异常路径在入口已经 bkl_enter() 过、出口还会 bkl_leave()，而就地
切换路径 ertn 之后 C 栈就没了、没有人会再 leave，两层计数口径必须
分开，否则任务的锁深度会一次比一次深。

### `int32 arkrtos_smp_sym_stat(uint32 *out);`

```c
int32 arkrtos_smp_sym_stat(uint32 *out);
```

**读数快照（自测/串口打印用）**
- `out`：至少 4 个字的数组，依次写：登记的运行核数 / 观察到
"别的核正在跑"的次数 / 因换任务而放锁的次数 / 恢复拿锁的次数
**返回**：0=成功；-1=out 为空

### `void arkrtos_smp_sym_go(void);`

```c
void arkrtos_smp_sym_go(void);
```

**打开调度启动门闩（只由引导核在首次激活任务后调用）**
> 说明：幂等；重复调用不改变语义。

### `int32 arkrtos_smp_sym_is_go(void);`

```c
int32 arkrtos_smp_sym_is_go(void);
```

**门闩是否已打开**
**返回**：1=已打开（次核可以参与调度）；0=未打开

### `int32 arkrtos_smp_sym_set_affinity(int32 task_idx, uint32 mask);`

```c
int32 arkrtos_smp_sym_set_affinity(int32 task_idx, uint32 mask);
```

**设置任务的 CPU 亲和性掩码**
- `task_idx`：任务下标（0 起）
- `mask`：允许运行的核掩码（bit i = 核 i）；空掩码或含
>= ARKRTOS_CPU_NUM 的位一律 -1
**返回**：0=成功；-1=下标/掩码非法
只改掩码位，不跨核换帧：若该任务此刻正跑在一个不被允许的核上，
给那个核置一次「亲和性自迁移」标记，由它的下一次节拍把它送回
全局就绪集，再由允许的核接手。自迁移因此是"延后一拍生效"的，
与 AMP 档"请求 + 轮询"同一取向。

### `uint32 arkrtos_smp_sym_get_affinity(int32 task_idx);`

```c
uint32 arkrtos_smp_sym_get_affinity(int32 task_idx);
```

**读任务的 CPU 亲和性掩码**
**返回**：掩码；下标非法时返回 0

### `void arkrtos_smp_sym_affinity_reset(int32 task_idx);`

```c
void arkrtos_smp_sym_affinity_reset(int32 task_idx);
```

**把某个任务槽位的亲和性复位成「全部核」**
槽位复用不许继承上一个任务的亲和性。任务表是静态表，`INVALID`
的槽位会被下一个任务原样拿走；若不在注册时复位，一个被钉在某颗
核上的老任务退出后，新任务会莫名其妙只能在那颗核上跑。这不是
理论风险：`linux_rseq` 的 tick 抢占夹具（两线程都钉 CPU0）就曾
因此间歇性跑不起来——槽位复用带来的旧掩码把兄弟线程钉在了次核，
主线程在本核上一个人忙等，节拍永远切不到别人。
真正的「从父任务继承」由装载器在注册之后调
`arkrtos_smp_sym_affinity_inherit()` 补上（与 Linux 的 fork 一致：
只继承父的，不继承"上一个占这个坑的"）。
- `task_idx`：0 起算的任务下标

### `int32 arkrtos_smp_sym_affinity_inherit(int32 child_idx, int32 parent_i`

```c
int32 arkrtos_smp_sym_affinity_inherit(int32 child_idx, int32 parent_idx);
```

**子任务继承父任务的 CPU 亲和性（fork/clone/exec 的既有语义）**
Linux 的 fork/clone 让子任务继承父任务的 CPU 掩码；execve 也保留。
注册时掩码已被复位成「全部核」，这里再覆盖成父的那一份。
必须在「新任务对另一颗核可见」之后仍成立：调用点在装载器关中断
并持内核锁的段内，另一颗核进不了内核，看不到中间态。
- `child_idx`：子任务下标（0 起算）
- `parent_idx`：父任务下标（0 起算）；非法时子任务保持「全部核」
**返回**：0=已写入；-1=下标非法（不改任何状态）

### `int32 arkrtos_smp_sym_priv_pinned(int32 task_idx);`

```c
int32 arkrtos_smp_sym_priv_pinned(int32 task_idx);
```

**该任务是否只能留在 CPU0（特权/内核态任务）**
对称档的适用面是「非特权任务可以上多核」：非特权任务进内核只能
走异常入口，内核入口持 BKL；而特权任务直接调内核 API，BKL 盖不到
它们。返回 1 表示该任务被硬边界钉在 CPU0。
**返回**：1=只能跑 CPU0；0=可以跑任一核（下标非法按 1 处理，宁严不宽）

### `int32 arkrtos_smp_sym_cpu_allowed(int32 task_idx, uint32 cpu);`

```c
int32 arkrtos_smp_sym_cpu_allowed(int32 task_idx, uint32 cpu);
```

**该任务是否被允许跑在指定核上**
**返回**：1=允许；0=不允许（下标/核号非法、或特权任务被问到非 0 号核，都算 0）

### `int32 arkrtos_smp_sym_take_migrate(uint32 cpu);`

```c
int32 arkrtos_smp_sym_take_migrate(uint32 cpu);
```

**取走本核的「亲和性自迁移」标记（读后清零）**
**返回**：1=本核当前任务必须离开（亲和性已不允许它留在这里）；0=不需要

## kernelsrc/include/arkrtos_softbus.h

**软总线（ark_softbus）在内核里的接入面**
组件本体是 ark_softbus 源仓库的同步副本（kernelsrc/components/
ark_softbus，见那边的 VENDOR.md）。内核这一层只做三件事：
1) 把板级三钩子装进总线 HAL（board/<板>/arkrtos_bus_port.c）；

### `int32 arkrtos_softbus_init(void);`

```c
int32 arkrtos_softbus_init(void);
```

**建立板内软总线（幂等）**
装 HAL、建 loopback 链路、起本节点与常驻对端节点。
重复调用只会把两个节点复位重来。
**返回**：0 = 成功，负值 = 失败

### `int32 arkrtos_softbus_pump(uint32 rounds);`

```c
int32 arkrtos_softbus_pump(uint32 rounds);
```

**推进一次总线事件循环（本节点 + 常驻对端各一轮）**
- `rounds`：轮数，0 表示 1 轮
**返回**：0

### `int32 arkrtos_softbus_info(void);`

```c
int32 arkrtos_softbus_info(void);
```

**打印本节点、常驻对端与计数**
**返回**：0

### `int32 arkrtos_softbus_selftest(void);`

```c
int32 arkrtos_softbus_selftest(void);
```

**端到端自检：协议编解码、发现、发布/订阅、定向+ACK、QoS 重传、**
RPC 请求应答、数据平面分块、错误路径
**返回**：失败项数（0 = 全部通过）；每项一行 PASS/FAIL 输出到控制台

### `int arkrtos_softbus_shell_cmd(int argc, char **argv);`

```c
int arkrtos_softbus_shell_cmd(int argc, char **argv);
```

**控制台命令 `bus` 的处理器（内核 Shell 命令表里注册的就是它）**

### `int32 arkrtos_softbus_set_key(const uint8_t *key, uint16 len);`

```c
int32 arkrtos_softbus_set_key(const uint8_t *key, uint16 len);
```

**给板内这条总线装预共享密钥（本节点与常驻对端都装，两者同信任域）**
装了密钥之后，本节点发出的每一帧都带 HMAC-SHA256 截断标签，收到
的帧先验签再分发；带标签但验不过的帧、以及**根本没有标签**的帧
一律丢弃（fail-closed：否则攻击者把标签剥掉就能伪造 src_id）。
开 ARKRTOS_USE_BUS_ENCRYPT 时载荷同时用 ChaCha20 加密
（encrypt-then-MAC）。
对真实的第二个节点（另一块板 / PC），两端必须装同一把密钥、用
同一个标签长度，并各自调用自己的 set_key——本函数只装本固件内的
两个实例。
> 说明：密钥只在调用瞬间被复制进总线实例，调用方应当把自己那份
清掉；本函数不保留指针。长度 1..ARK_BUS_CRYPTO_KEY_MAX。
- `key`：密钥字节
- `len`：密钥长度
**返回**：0 = 成功，负值 = 参数非法

### `void arkrtos_softbus_clear_key(void);`

```c
void arkrtos_softbus_clear_key(void);
```

**卸掉密钥：总线退回「不打标签、也不拒未打标签的帧」**
用于轮换密钥：先 clear 再 set，两端必须都做，中间那段时间的帧
会因验签失败被丢弃（这是有意的，不静默降级）。

### `uint32 arkrtos_softbus_crypto_state(void);`

```c
uint32 arkrtos_softbus_crypto_state(void);
```

**当前总线的加密状态：bit0 = 已装密钥，bit1 = 编译了加密，**
bit2 = 编译了重放窗口

## kernelsrc/include/arkrtos_softbus_line.h

**软总线物理线：两个节点、一根真线（第二条 UART，默认关）**
`arkrtos_softbus.c` 那条链路是**板内 loopback**：两个 ark_bus_t 实例
走真实的帧编解码/环形缓冲/收发路径，但字节没有出过芯片。本文件补
的是另一半 —— 同样的总线核心，传输层换成组件自带的 UART 适配器

### `typedef struct {`

```c
typedef struct {
```

**物理线的统计读数（全部单调递增）**
前八项取自总线核心的 ark_bus_stats_t，后三项是本层自己的账：
uart_tx_timeout 由板上端口给出（发送器不 ready），msg_count 与
rpc_served 是本节点作为接收方看到的量。它们分开记是为了让
「线坏了」与「对端没答」在控制台上是两行不同的数。

### `int32 arkrtos_softbus_line_init(uint32 node_id, uint32 node_type);`

```c
int32 arkrtos_softbus_line_init(uint32 node_id, uint32 node_type);
```

**在本节点上架起物理线并启动总线**
装板级三钩子与线端口，把 UART 传输层接到总线核心，再以给定 id
启动节点。重复调用会按新 id 重新来过（先停后起，不清硬件）。
- `node_id`：本节点 id，0 非法（0 是总线保留的广播/空标识）
- `node_type`：节点类型（1 = MCU 边缘节点，2 = 执行器，见 ark_bus_types.h）
**返回**：0 = 成功，负值 = 参数非法或启动失败

### `int32 arkrtos_softbus_line_pump(uint32 rounds);`

```c
int32 arkrtos_softbus_line_pump(uint32 rounds);
```

**推进物理线：抽干接收 FIFO → 喂帧解析器 → poll 一轮总线**
- `rounds`：轮数，0 表示 1 轮
**返回**：0 = 成功，负值 = 尚未 init

### `int32 arkrtos_softbus_line_subscribe(const char *topic, ark_bus_msg_cb`

```c
int32 arkrtos_softbus_line_subscribe(const char *topic, ark_bus_msg_cb_t cb, void *user);
```

**订阅一个主题（收到时回调）**
- `topic`：主题名（最长 ARK_BUS_TOPIC_NAME_MAX - 1）
- `cb`：收到消息的回调
- `user`：回调上下文
**返回**：主题 id（> 0）或负的 ARK_BUS_E_* 值

### `int32 arkrtos_softbus_line_publish(uint32 target_id, const char *topic`

```c
int32 arkrtos_softbus_line_publish(uint32 target_id, const char *topic, const void *payload, uint16 len);
```

**定向发布（带 QoS1：对端 ACK 前会重传）**
- `target_id`：对端节点 id
- `topic`：主题名
- `payload`：载荷
- `len`：载荷长度（<= ARK_BUS_MSG_MAX_SIZE）
**返回**：交给传输层的字节数，或负的 ARK_BUS_E_* 值

### `int32 arkrtos_softbus_line_rpc(uint32 target_id, uint16 method, const `

```c
int32 arkrtos_softbus_line_rpc(uint32 target_id, uint16 method, const void *params, uint16 len, ark_bus_rpc_cb_t cb, void *user);
```

**发一次远程调用**
回复可能在若干次 pump 之后才到，回调由 ark_bus_poll 触发；没有
回复时回调拿到 ARK_BUS_E_TIMEOUT，本函数本身**不阻塞等待**。
- `target_id`：对端节点 id
- `method`：方法号（两端必须一致，见 ark_bus_protocol.h）
- `params`：参数
- `len`：参数长度
- `cb`：回复回调（可为 NULL）
- `user`：回调上下文
**返回**：交给传输层的字节数，或负的 ARK_BUS_E_* 值

### `int32 arkrtos_softbus_line_rpc_register(uint16 method, ark_bus_rpc_han`

```c
int32 arkrtos_softbus_line_rpc_register(uint16 method, ark_bus_rpc_handler_t handler, void *user);
```

**注册一个远程调用方法供对端调用**
- `method`：方法号
- `handler`：处理器（返回 ARK_BUS_OK 并按 rlen 给出回复）
- `user`：处理器上下文
**返回**：0 = 成功，负的 ARK_BUS_E_* 值 = 失败

### `int32 arkrtos_softbus_line_probe(uint32 lines);`

```c
int32 arkrtos_softbus_line_probe(uint32 lines);
```

**直接往线上写一行文本（接线核验用，不是总线帧）**
只用来回答「第二路 UART 到底连上没有」这一个问题：它绕开帧编码，
对端任何字节都收得到。收方会把它当作坏帧丢掉并记 rx_dropped ——
这是预期行为，不是缺陷。
- `lines`：行数（0 表示 1 行）
**返回**：写出的字节数，或负值

### `uint32 arkrtos_softbus_line_node_id(void);`

```c
uint32 arkrtos_softbus_line_node_id(void);
```

**取本节点 id**
**返回**：本节点 id，未 init 时为 0

### `int32 arkrtos_softbus_line_stats(arkrtos_softbus_line_stats_t *out);`

```c
int32 arkrtos_softbus_line_stats(arkrtos_softbus_line_stats_t *out);
```

**读一份统计快照**
- `out`：输出缓冲（不可为空）
**返回**：0 = 成功，负值 = 参数非法或尚未 init

## kernelsrc/include/arkrtos_spin.h

**Ark RTOS 自旋锁与临界区（内核/驱动侧）**
提供架构无关的自旋锁实现，用于：
1) 内核内部短小临界区保护（对象表、设备表等）；
2) 中断服务程序与任务共享数据的保护；

### `typedef struct {`

```c
typedef struct {
```

**自旋锁对象**
lock 为原子访问的锁字（0 空闲 / 1 占用），owner 记录持有者 CPU，
nest 记录同一 CPU 的嵌套层数。

### `#define ARKRTOS_SPINLOCK_INIT          { 0u, 0xffffffffu, 0u }`

```c
#define ARKRTOS_SPINLOCK_INIT          { 0u, 0xffffffffu, 0u }
```

**Static initialiser for a global lock object.**
> 说明：Must match arkrtos_spin_init(): owner 0xffffffff means "no owner", so a
freshly defined lock cannot be mistaken for one held by CPU 0.

### `#define ARKRTOS_SPINLOCK_DEFINE(name)  arkrtos_spinlock_t name = ARKRT`

```c
#define ARKRTOS_SPINLOCK_DEFINE(name)  arkrtos_spinlock_t name = ARKRTOS_SPINLOCK_INIT
```

**定义并初始化一把全局自旋锁**
- `name`：锁变量名
ARKRTOS_SPINLOCK_DEFINE(g_dev_lock);

### `static inline void arkrtos_spin_init(arkrtos_spinlock_t *p_lock) {`

```c
static inline void arkrtos_spin_init(arkrtos_spinlock_t *p_lock) {
```

**初始化（或重新初始化）自旋锁**
- `p_lock`：锁对象指针
> 说明：仅可在确认无人持有该锁时调用。

### `static inline int32 arkrtos_spin_trylock(arkrtos_spinlock_t *p_lock) {`

```c
static inline int32 arkrtos_spin_trylock(arkrtos_spinlock_t *p_lock) {
```

**尝试获取自旋锁（非阻塞）**
- `p_lock`：锁对象指针
**返回**：1=获取成功，0=锁已被其他 CPU 持有
> 说明：同一 CPU 重入时直接累加嵌套计数并返回成功，避免自死锁。

### `static inline void arkrtos_spin_lock(arkrtos_spinlock_t *p_lock) {`

```c
static inline void arkrtos_spin_lock(arkrtos_spinlock_t *p_lock) {
```

**获取自旋锁（阻塞自旋直到成功）**
- `p_lock`：锁对象指针
> 说明：只能在任务或中断上下文短暂自旋，禁止在持锁期间调用任何
可能引起任务切换或长时间阻塞的接口。

### `static inline void arkrtos_spin_unlock(arkrtos_spinlock_t *p_lock) {`

```c
static inline void arkrtos_spin_unlock(arkrtos_spinlock_t *p_lock) {
```

**释放自旋锁**
- `p_lock`：锁对象指针
> 说明：非持有者调用时直接返回（防御性处理，不破坏锁状态）。

### `static inline void arkrtos_spin_lock_irqsave(arkrtos_spinlock_t *p_loc`

```c
static inline void arkrtos_spin_lock_irqsave(arkrtos_spinlock_t *p_lock, uint32 *p_state) {
```

**关中断并获取自旋锁（中断与任务共用数据的标准做法）**
- `p_lock`：锁对象指针
- `p_state`：输出参数，保存进入前的中断状态，供解锁时恢复
> 说明：顺序为「先关中断，再抢锁」，与 unlock_irqrestore 严格对称。

### `static inline void arkrtos_spin_unlock_irqrestore(arkrtos_spinlock_t *`

```c
static inline void arkrtos_spin_unlock_irqrestore(arkrtos_spinlock_t *p_lock, uint32 state) {
```

**释放自旋锁并恢复中断状态**
- `p_lock`：锁对象指针
- `state`：arkrtos_spin_lock_irqsave 保存的中断状态

### `static inline int32 arkrtos_spin_is_locked(arkrtos_spinlock_t *p_lock)`

```c
static inline int32 arkrtos_spin_is_locked(arkrtos_spinlock_t *p_lock) {
```

**查询自旋锁当前是否被持有**
- `p_lock`：锁对象指针
**返回**：1=已持有，0=空闲

## kernelsrc/include/arkrtos_svc_abi.h

**SVC sub-command numbers: one table per service, shared by both sides.**
An SVC call carries a service number in the instruction immediate
(ARKRTOS_SVC_* in arkrtos_def.h) and, for every service that has
more than one operation, a sub-command in p[0] / parameters[0].

### `typedef unsigned long arkrtos_svc_arg_t;`

```c
typedef unsigned long arkrtos_svc_arg_t;
```

**参数块里的一个字：原生指针宽度（宽档 = 8 字节）。**

### `#define ARKRTOS_SVC_SUB(sub)            ((arkrtos_svc_arg_t)((unsigned`

```c
#define ARKRTOS_SVC_SUB(sub)            ((arkrtos_svc_arg_t)((unsigned long)(sub) | ARKRTOS_SVC_SUB_WORD))
```

**宽档写子命令字：置位标记，窄档内核据此拒绝而不是误读。**

### `#define ARKRTOS_SVC_SUB_OF(w)           ((unsigned long)(w) & ~ARKRTOS`

```c
#define ARKRTOS_SVC_SUB_OF(w)           ((unsigned long)(w) & ~ARKRTOS_SVC_SUB_WORD)
```

**从子命令字取回子命令号（两档都能用）。**

### `#define ARKRTOS_SVC_ARG_BYTES(n)        ((unsigned long)(n) * (sizeof(`

```c
#define ARKRTOS_SVC_ARG_BYTES(n)        ((unsigned long)(n) * (sizeof(arkrtos_svc_arg_t) / 4u)) #else typedef unsigned int arkrtos_svc_arg_t;
```

**参数块里 n 个 32 位字对应的字节数：窄档 n，宽档 2n。**

## kernelsrc/include/arkrtos_svc_call.h

**Toolchain-independent SVC entry helpers for the App / Driver SDK.**
The unprivileged side (App, Driver) never touches kernel internals:
every system service is reached with an SVC instruction carrying the
service number as its 8-bit immediate. How that instruction is

### `#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)          ret __svc(num)`

```c
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)          ret __svc(num) name(t0);
```

Declare an SVC service that takes one argument and returns a value.

### `#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)      ret __svc(num)`

```c
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)      ret __svc(num) name(t0, t1);
```

Declare an SVC service that takes two arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)  ret __svc(num)`

```c
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)  ret __svc(num) name(t0, t1, t2);
```

Declare an SVC service that takes three arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_V1(num, name, t0)              void __svc(num`

```c
#define ARKRTOS_SVC_DECL_V1(num, name, t0)              void __svc(num) name(t0);
```

Declare an SVC service that takes one argument and returns nothing.

### `#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)          void __svc(num`

```c
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)          void __svc(num) name(t0, t1);
```

Declare an SVC service that takes two arguments and returns nothing.

### `#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                        `

```c
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                            \ ARKRTOS_INLINE ret name(t0 a0)                                        \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \ __asm volatile ("ecall" : "+r"(r_a0) : "r"(r_a7) : "memory");      \
```

Declare an SVC service that takes one argument and returns a value.

### `#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                    `

```c
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                        \ ARKRTOS_INLINE ret name(t0 a0, t1 a1)                                 \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \ register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \
```

Declare an SVC service that takes two arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                `

```c
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                    \ ARKRTOS_INLINE ret name(t0 a0, t1 a1, t2 a2)                          \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \ register unsigned long r_a2 __asm("a2") = (unsigned long)(a2);     \
```

Declare an SVC service that takes three arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_V1(num, name, t0)                            `

```c
#define ARKRTOS_SVC_DECL_V1(num, name, t0)                                \ ARKRTOS_INLINE void name(t0 a0)                                       \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \ __asm volatile ("ecall" : "+r"(r_a0) : "r"(r_a7) : "memory");      \
```

Declare an SVC service that takes one argument and returns nothing.

### `#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                        `

```c
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                            \ ARKRTOS_INLINE void name(t0 a0, t1 a1)                                \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \ register unsigned long r_a7 __asm("a7") = (unsigned long)(num);    \
```

Declare an SVC service that takes two arguments and returns nothing.

### `#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                        `

```c
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                            \ ARKRTOS_INLINE ret name(t0 a0)                                        \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ __asm volatile ("syscall " ARKRTOS_STR(num) : "+r"(r_a0) : : "memory"); \ return (ret)r_a0;                                                 \
```

Declare an SVC service that takes one argument and returns a value.

### `#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                    `

```c
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                        \ ARKRTOS_INLINE ret name(t0 a0, t1 a1)                                 \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \ __asm volatile ("syscall " ARKRTOS_STR(num)                        \
```

Declare an SVC service that takes two arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                `

```c
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                    \ ARKRTOS_INLINE ret name(t0 a0, t1 a1, t2 a2)                          \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \ register unsigned long r_a2 __asm("a2") = (unsigned long)(a2);     \
```

Declare an SVC service that takes three arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_V1(num, name, t0)                            `

```c
#define ARKRTOS_SVC_DECL_V1(num, name, t0)                                \ ARKRTOS_INLINE void name(t0 a0)                                       \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ __asm volatile ("syscall " ARKRTOS_STR(num) : "+r"(r_a0) : : "memory"); \ }
```

Declare an SVC service that takes one argument and returns nothing.

### `#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                        `

```c
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                            \ ARKRTOS_INLINE void name(t0 a0, t1 a1)                                \ {                                                                     \ register unsigned long r_a0 __asm("a0") = (unsigned long)(a0);     \ register unsigned long r_a1 __asm("a1") = (unsigned long)(a1);     \ __asm volatile ("syscall " ARKRTOS_STR(num)                        \
```

Declare an SVC service that takes two arguments and returns nothing.

### `#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                        `

```c
#define ARKRTOS_SVC_DECL_1(ret, num, name, t0)                          \ ARKRTOS_INLINE ret name(t0 a0)                                     \ {                                                                 \ register unsigned int r0 __asm("r0") = (unsigned int)a0;      \ __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \ ARKRTOS_SVC_ASM_END : "+r"(r0) : : "memory"); \
```

Declare an SVC service that takes one argument and returns a value.

### `#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                    `

```c
#define ARKRTOS_SVC_DECL_2(ret, num, name, t0, t1)                      \ ARKRTOS_INLINE ret name(t0 a0, t1 a1)                              \ {                                                                 \ register unsigned int r0 __asm("r0") = (unsigned int)a0;      \ register unsigned int r1 __asm("r1") = (unsigned int)a1;      \ __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \
```

Declare an SVC service that takes two arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                `

```c
#define ARKRTOS_SVC_DECL_3(ret, num, name, t0, t1, t2)                  \ ARKRTOS_INLINE ret name(t0 a0, t1 a1, t2 a2)                       \ {                                                                 \ register unsigned int r0 __asm("r0") = (unsigned int)a0;      \ register unsigned int r1 __asm("r1") = (unsigned int)a1;      \ register unsigned int r2 __asm("r2") = (unsigned int)a2;      \
```

Declare an SVC service that takes three arguments and returns a value.

### `#define ARKRTOS_SVC_DECL_V1(num, name, t0)                            `

```c
#define ARKRTOS_SVC_DECL_V1(num, name, t0)                              \ ARKRTOS_INLINE void name(t0 a0)                                    \ {                                                                 \ register unsigned int r0 __asm("r0") = (unsigned int)a0;      \ __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \ ARKRTOS_SVC_ASM_END : "+r"(r0) : : "memory"); \
```

Declare an SVC service that takes one argument and returns nothing.

### `#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                        `

```c
#define ARKRTOS_SVC_DECL_V2(num, name, t0, t1)                          \ ARKRTOS_INLINE void name(t0 a0, t1 a1)                             \ {                                                                 \ register unsigned int r0 __asm("r0") = (unsigned int)a0;      \ register unsigned int r1 __asm("r1") = (unsigned int)a1;      \ __asm volatile (ARKRTOS_SVC_ASM_BEGIN "svc #" ARKRTOS_STR(num) \
```

Declare an SVC service that takes two arguments and returns nothing.

## kernelsrc/include/arkrtos_swap_rollback.h

**Failure judge and automatic rollback for a hot swap (A/B seam).**
`ARKRTOS_USE_TASK_SWAP` moves a running task onto another image at
its next SVC and keeps the old slot LOADED - that is the raw material
for a rollback. This module answers the question the swap itself

### `typedef struct {`

```c
typedef struct {
```

**One readable snapshot of the judge, for the shell and for reports.**

### `void arkrtos_swap_rollback_init(void);`

```c
void arkrtos_swap_rollback_init(void);
```

**Clear the judge. Called from kernel init.**

### `int32 arkrtos_swap_rollback_arm(int32 task_id, uint32 old_slot, uint32`

```c
int32 arkrtos_swap_rollback_arm(int32 task_id, uint32 old_slot, uint32 new_slot);
```

**Arm the judge after a swap has landed.**
Reads the task's heartbeat contract to size the window (three
periods, at least two ticks). Refuses when the task has no contract:
an unjudgeable image is left alone rather than rolled back on a
guess.
- `task_id`：1-based task id that was just moved.
- `old_slot`：Slot that still holds the previous image (must stay LOADED).
- `new_slot`：Slot the task was moved into (stopped on rollback).
**返回**：0 when armed; ARKRTOS_ROLLBACK_ERR_x otherwise.

### `int32 arkrtos_swap_rollback_cancel(int32 task_id);`

```c
int32 arkrtos_swap_rollback_cancel(int32 task_id);
```

**Drop a judgement without acting on it.**
Used when the operator stops/uninstalls either slot underneath us,
or when a second swap supersedes this one.
- `task_id`：The judged task; 0 cancels whatever is armed.
**返回**：0 when cancelled (or nothing was armed), -1 when another task is armed.

### `void arkrtos_swap_rollback_tick(void);`

```c
void arkrtos_swap_rollback_tick(void);
```

**One tick of judgement. Runs inside the tick handler.**
> 说明：Reads the guard table and writes this module's state; never touches the
scheduler, the file system or the slot table.

### `void arkrtos_swap_rollback_service(void);`

```c
void arkrtos_swap_rollback_service(void);
```

**Carry out a failed verdict. Runs in task context (SVC entry path).**
Stops the new slot (it goes back to LOADED, its tasks are taken out
of the scheduler) and starts the old slot again. Runs at most once
per verdict; a failed restart is reported, not retried, so a broken
image cannot cause a restart storm.

### `int32 arkrtos_swap_rollback_status(arkrtos_swap_rollback_status_t *p_o`

```c
int32 arkrtos_swap_rollback_status(arkrtos_swap_rollback_status_t *p_out);
```

**Fill in the status snapshot.**

### `int32 arkrtos_swap_rollback_pending(void);`

```c
int32 arkrtos_swap_rollback_pending(void);
```

**1 when a verdict is waiting for service(), else 0 (cheap check).**

## kernelsrc/include/arkrtos_task.h

**Ark RTOS 任务与调度相关定义（内核内部头文件）**
定义任务控制块、任务状态、SVC 上下文结构，以及任务管理和调度器函数。
这些是内核内部接口，应用/驱动一般不直接包含本文件，而是通过 SDK 或 arkrtos.h 使用。
其中 stack_ptr 字段用于保存/恢复任务的栈指针，是上下文切换的关键。

### `typedef struct {`

```c
typedef struct {
```

**任务控制块（TCB）**
保存一个任务的全部运行信息：内存区域、优先级、栈、状态、调度计时等。
所有任务的 TCB 排成 arkrtos_task_table 数组。其中 stack_ptr 在任务被切走时
保存其 PSP，切回时据此恢复现场；mpu 是该任务的 MPU 区域快照。

### `void   arkrtos_sched_relax_internal(void);`

```c
void   arkrtos_sched_relax_internal(void);
```

**只把调度器锁嵌套计数减回去，不在这里补调度**
arkrtos_sched_unlock_internal() 在计数归零时会立刻发起一次任务切换；
对「释放点可能正处在别人的临界区里」的调用方，那一次切换会带着关中断
的状态进切换路径。控制台整行输出就是这种调用方（见 arkrtos_log.c 的
arkrtos_console_unpin）：它持锁期间压住任务切换，释放后把补偿交给
下一拍节拍，最多推迟 1 ms。

### `int32 arkrtos_task_block_in_critical(uint32 timeout_ms);`

```c
int32 arkrtos_task_block_in_critical(uint32 timeout_ms);
```

**在调用方已持有的临界区内阻塞当前任务（供信号量/互斥锁/消息队列使用）**
- `timeout_ms`：>0 定时等待（ms）；<=0 无限等待（只能被显式唤醒）
> 说明：这是内核内部原语，不直接对外。调用方（sem/mtx/mq/event）必须先把
对外 API 的“0=不等待、负值=永久等待”约定归一化后再调用，
不能把对外的 0 直接传进来（那会被本原语解释成无限等待）。
**返回**：0=被显式唤醒（已获得资源），1=等待超时，-1=未能进入阻塞（调用方需自行摘除队列）
调用约定：进入时中断已关，返回时中断仍关（调用方在同一临界区内继续处理等待队列）。
与 arkrtos_task_wait_internal 的区别：后者会自行开关中断，
对“先把自己挂进等待队列、再睡下”的原语来说，那中间存在唤醒丢失窗口
（ISR 的唤醒会投给一个还没睡下的任务）。本函数把置状态与切走放在同一临界区内。

### `int32 arkrtos_task_wakeup_internal(int32 task_id);`

```c
int32 arkrtos_task_wakeup_internal(int32 task_id);
```

**唤醒一个正在等待的任务（可在别的任务上下文里调用）**
- `task_id`：目标任务号（1 起）
**返回**：0 = 已从 WAIT 置为 READY；-1 = 目标任务不存在或不处于等待态
与各同步对象里手写的唤醒三件套同形（wake_reason / status /
arkrtos_ready_add），但收在一处、自带保存-恢复临界区。
只动 status == ARKRTOS_TASK_WAIT 的任务：对就绪/运行/无效的任务
调用不产生任何状态变化，因此不会把一个已经死掉的任务从旧栈
"复活"（收尸清掉等待登记之后仍可能有迟到的唤醒）。
当前唯一使用者是 Linux ABI 兼容层（子进程退出唤醒等它的父进程、
跨任务信号唤醒目标进程）；默认档没有调用点，符号也不产生。

### `void arkrtos_task_exec_watch_arm(uint8 target_prio, uint32 timeout_ms)`

```c
void arkrtos_task_exec_watch_arm(uint8 target_prio, uint32 timeout_ms);
```

**Shell exec 30 s 窗口看门狗：arm / bind / disarm（T139）**
- `target_prio`：后台 ELF 任务的优先级（到点把 shell 有效优先级临时提到 target_prio - 1）
- `timeout_ms`：从 arm 起算的毫秒上限（到点判定在节拍中断里完成，不依赖 shell 任务被调度）
arm 记下当前任务（shell）与截止时刻；bind 在装载器返回、读到
info.task 后补上目标任务号；disarm 撤销并恢复 shell 的有效优先级。
到点由节拍体里的 arkrtos_exec_watch_tick() 把 shell 有效优先级临时
提到 target_prio - 1（只改 priority、不动 base_priority）并在 shell
处于 WAIT 时按 ARKRTOS_WAKE_HANDOFF 唤醒；目标变 INVALID 后自动恢复。
单槽：重叠 arm 会先恢复旧提升。只在 ARKRTOS_USE_ELF == 1 下编译。

### `void arkrtos_task_release_resources(int32 task_id);`

```c
void arkrtos_task_release_resources(int32 task_id);
```

**任务下线收尸：清理该任务在同步对象/消息队列中的等待登记与锁持有关系**
- `task_id`：目标任务号（从 1 开始）
用于任务自杀（kill）、故障恢复、覆盖安装前硬停任务等场景。
不做收尸的后果：post/unlock 会把一个已经不在等待的任务置为 READY
（从旧栈“复活”）；它持有的互斥锁永久锁死，等待者全部饿死。
本函数自带保存-恢复语义的临界区，可在已有临界区内安全调用。

### `void   arkrtos_thread_exit_code_internal(int32 code);`

```c
void   arkrtos_thread_exit_code_internal(int32 code);
```

**带退出码结束当前任务（U-8）。**
- `code`：退出码，原样记进 TCB 的 exit_code 并置 exit_code_set=1。
> 说明：只对「当前任务」有意义；内核线程调用等价于 arkrtos_thread_exit_internal()。
ARKRTOS_USE_EXIT_CODE=0 时不提供这两个入口（不占一个字节）。

### `void   arkrtos_thread_exit_signal_internal(int32 sig);`

```c
void   arkrtos_thread_exit_signal_internal(int32 sig);
```

**以「被信号杀死」结束当前任务（Linux 的默认动作）。**
- `sig`：信号号（1..63）。退出码仍记 128+sig（shell 口径），但 TCB 的
exit_by_signal 置 1，wait4 因此报 WIFSIGNALED(sig) 而不是
WIFEXITED(128+sig)。
> 说明：两个读数都要有：只改退出码会让父进程把「被 SIGSEGV 打死」读成
「自己 exit(139)」；只置标志不记码则 shell 侧拿不到 139。见
arkrtos_cpu_fault_kill() 与 lx_sig_pick() 的默认动作分支。

### `int32  arkrtos_task_exit_code(int32 task_id, int32 *p_code);`

```c
int32  arkrtos_task_exit_code(int32 task_id, int32 *p_code);
```

**读某个任务上报的退出码。**
- `task_id`：任务号（1 起）
- `p_code`：可为 0；成功时写回退出码
**返回**：1 = 该任务上报过退出码，0 = 没上报过 / 任务号非法

### `int32  arkrtos_task_dl_set(int32 task_id, uint32 runtime_ns, uint32 de`

```c
int32  arkrtos_task_dl_set(int32 task_id, uint32 runtime_ns, uint32 deadline_ns, uint32 period_ns);
```

**把任务设成 deadline 类（成立则替换它原来的 deadline 参数）**
- `task_id`：任务号（1 起）
- `runtime_ns`：每周期预算（ns，> 0）
- `deadline_ns`：相对截止时间（ns，>= runtime，<= period）
- `period_ns`：周期（ns，> 0）
**返回**：0 成功；-1 参数非法或任务号不存在；-2 准入失败（带宽不足）；
-3 该任务正持有互斥锁/在等待队列上（不能中途换类）
> 说明：带宽已满时回 -2 且不改动任何字段：拒绝比改一半好。
任务原来就是 deadline 类的，先释放它的旧带宽再按新参数准入。

### `void   arkrtos_task_dl_clear(int32 task_id);`

```c
void   arkrtos_task_dl_clear(int32 task_id);
```

**退出 deadline 类（释放带宽；幂等）**
> 说明：节流中的任务会被重新挂回就绪集，否则它会永远醒不过来。

### `int32  arkrtos_task_dl_get(int32 task_id, uint32 *p_runtime_ns, uint32`

```c
int32  arkrtos_task_dl_get(int32 task_id, uint32 *p_runtime_ns, uint32 *p_deadline_ns, uint32 *p_period_ns);
```

**读回某任务的 deadline 参数**
**返回**：1 = 该任务是 deadline 类（三个输出都写）；0 = 不是（不写）

### `unsigned long long arkrtos_task_dl_bw_ns(void);`

```c
unsigned long long arkrtos_task_dl_bw_ns(void);
```

已用带宽（ns / s），准入与读数用。用 unsigned long long 而不是自造
uint64：内核里没有这个 typedef，32 位端口也要能算 64 位乘积。

### `unsigned long arkrtos_cpu_fault_kill(uint32 fault_type);`

```c
unsigned long arkrtos_cpu_fault_kill(uint32 fault_type);
```

**摘掉当前任务并切走，不重启（U-22：mprotect 违规写的处置）**
- `fault_type`：故障类型（只用于记录）
**返回**：可恢复的任务栈指针（非 0 时由板级层 resume_task 完成切换）；0 = 无可切换任务
> 说明：与 arkrtos_cpu_fault_handler 的唯一差别是**不重启**：重启会回到同一条
违规指令上，形成无限重启。fork 出来的子任务被摘掉后，父进程 wait4 照常
收尸（收尾里调了 arkrtos_linux_abi_on_task_exit）。
ARKRTOS_USE_PAGING_MPROTECT=1 或 (PAGING=1 && ELF=1) 时存在这个符号
（后者是 T131：动态 ELF 用户任务故障同样要终止而不是重启）。

### `unsigned long arkrtos_cpu_fault_kill_sig(uint32 fault_type, int32 sig)`

```c
unsigned long arkrtos_cpu_fault_kill_sig(uint32 fault_type, int32 sig);
```

**同 arkrtos_cpu_fault_kill，但按调用方给的信号号记账（T131）**
- `fault_type`：故障类型（只用于记录）
- `sig`：信号号（11=SIGSEGV、4=SIGILL、5=SIGTRAP）
> 说明：退出码落成「被信号终止」：exit_code = sig、exit_by_signal = 1，
fork 父进程的 wait4 因此报 WIFSIGNALED(sig)。

## kernelsrc/include/arkrtos_tickless.h

**Ark RTOS tickless idle（内核内部头文件）**
打开 ARKRTOS_USE_TICKLESS 后，idle 循环不再一拍一次 WFI，而是
先算"下一次真正要干活"离现在还有几拍，再把 SysTick 重新编程成
一段更长的节拍、睡完一次、醒来把这几十拍一次补齐。

### `#define ARKRTOS_TICKLESS_NO_EVENT   0xFFFFFFFFu`

```c
#define ARKRTOS_TICKLESS_NO_EVENT   0xFFFFFFFFu
```

无事件（延时链空 / 没有活动定时器）的哨兵值，给 plan 用

### `uint32 arkrtos_tickless_plan(uint32 delay_ticks, uint32 timer_ticks, u`

```c
uint32 arkrtos_tickless_plan(uint32 delay_ticks, uint32 timer_ticks, uint32 cap);
```

**纯计算：这一次最多能睡几拍**
- `delay_ticks`：延时链最近到期还有几拍（无事件给 NO_EVENT）
- `timer_ticks`：软件定时器最近到期还有几拍（无事件给 NO_EVENT）
- `cap`：上限（ARKRTOS_TICKLESS_MAX_TICKS）
**返回**：>= 1 的拍数；< 2 表示"不值得跳"，调用方走普通 WFI
取两者最小，再夹到 [1, cap]。已经是 1 拍也返回 1：调用方据此
走普通 WFI，不做任何重新编程。

### `void arkrtos_tickless_split(uint32 elapsed_counts, uint32 counts_per_t`

```c
void arkrtos_tickless_split(uint32 elapsed_counts, uint32 counts_per_tick, uint32 *ticks, uint32 *remain_counts);
```

**纯计算：实际过去的计数折成"整拍 + 余数"**
- `elapsed_counts`：自编程以来过去的时钟计数
- `counts_per_tick`：一个正常节拍的计数
- `ticks`：输出：整拍数（可以为 0）
- `remain_counts`：输出：不足一拍的余数（相位补偿用）
elapsed < cpt 时 ticks = 0，表示"被提前叫醒但没有走满一拍"。

### `uint32 arkrtos_tickless_idle(void);`

```c
uint32 arkrtos_tickless_idle(void);
```

**idle 循环里的"睡一觉"入口（替代 ARKRTOS_WFI）**
**返回**：本次跳过并在醒来后补发掉的整拍数（0 = 没有跳）
只有在跑到这里时确定"至少两拍内没人需要 CPU"才会重新编程；
否则退化为一次普通 WFI。返回时所有被跳过的节拍都已经补发，
调用方可以直接进入下一轮。

### `uint32 arkrtos_tickless_wake_ticks(void);`

```c
uint32 arkrtos_tickless_wake_ticks(void);
```

**tick 冲突入口：本次 SysTick 中断该补几拍**
**返回**：0 = 没有处在长节拍里（按普通一拍处理）；n > 0 = 一共 n 拍
由 arkrtos_kernel_tick_handler 在中断入口调用一次。它顺带把
SysTick 恢复成正常周期（含相位余数），所以调用之后的中断间隔
立刻回到一拍。读序为"先读 COUNTFLAG 再读 VAL"：读 CTRL 会清
标志，两次读取必须来自同一次结账。
相位不为 0 时恢复出来的是"补满这一拍"的短周期，并在那一次
中断里自己恢复成整拍：短周期若不被收回，之后每一拍都会变短，
节拍就永久性地快了。

### `void arkrtos_tickless_stats(uint32 *isrs, uint32 *sleeps);`

```c
void arkrtos_tickless_stats(uint32 *isrs, uint32 *sleeps);
```

**累计读数：SysTick 中断次数与长睡眠次数**
- `isrs`：输出：进入 SysTick 中断的次数（一个中断算一次，不管它补了几拍）
- `sleeps`：输出：成功编程为长节拍并进 WFI 的次数（0 = 没睡过）
板端唯一能证明"tickless 真的在睡"的读数：没有它，"节拍没变慢"
与"开关没生效"在串口上长得一模一样。两个指针都可以传空。
"跳过的拍数"不单独计数，直接用 `arkrtos_kernel_get_tick() - isrs`
算：每个中断至少贡献一拍，剩下的必然是补发路径走完的。
所以 `节拍总数 == isrs + skipped` 是定义而不是测得量。
真正有信息量的是 `isrs` 与节拍总数的比值（4 倍睡眠时约 1:4）。
计数只增不清，复位才归零。

## kernelsrc/include/arkrtos_trust.h

**Trust root for the image verification key (SEC-G12)**
Verification answers one question: "did the holder of this key sign
these bytes". It cannot answer "is this key the one the vendor
meant", because the key has to come from somewhere. When the public

### `int32 arkrtos_trust_boot(void);`

```c
int32 arkrtos_trust_boot(void);
```

**Resolve the verification key, pin its digest, latch a mismatch.**
**返回**：ARKRTOS_TRUST_OK when the pin matched or was written now;
ARKRTOS_TRUST_ERR_MISMATCH when the pinned digest is different - the
latch is set and stays set until reset; ARKRTOS_TRUST_ERR_PIN when
the slot was blank and could not be written (no root established,
but no latch: a store that cannot be written is not evidence of
tampering).
Safe to call once per boot, before any image is claimed. Calling it
again repeats the comparison; a latch is never cleared by it.
A board whose pin store is missing is reported as UNAVAILABLE and
does NOT latch: "this part has no OTP" is not evidence of tampering.

### `uint32 arkrtos_trust_locked(void);`

```c
uint32 arkrtos_trust_locked(void);
```

**1 when the pinned digest contradicts the key in force.**

### `int32 arkrtos_trust_status_get(arkrtos_trust_status_t *p_out);`

```c
int32 arkrtos_trust_status_get(arkrtos_trust_status_t *p_out);
```

**Copy the last boot's status out.**
- `p_out`：destination; zeroed first
**返回**：ARKRTOS_TRUST_OK, or ERR_PARAM on a null pointer

### `const char *arkrtos_trust_src_name(uint32 source);`

```c
const char *arkrtos_trust_src_name(uint32 source);
```

**Human-readable names, for the sec report and the shell.**

### `int32 arkrtos_port_trust_pubkey(const uint8 **pp_key, uint32 *p_len);`

```c
int32 arkrtos_port_trust_pubkey(const uint8 **pp_key, uint32 *p_len);
```

**Read the image verification public key from non-volatile board storage.**
- `pp_key`：set to the key bytes (kept valid for the caller's use)
- `p_len`：set to the length; the Ed25519 profile expects exactly 32
**返回**：0 when a key was returned; anything else means "this board has none"
> 说明：Called once per boot. An implementation that reads OTP must not write
it, and must not return a key it synthesised: a key computed at run
time is not a root.

### `int32 arkrtos_port_trust_pin(uint8 *p_digest, uint32 write);`

```c
int32 arkrtos_port_trust_pin(uint8 *p_digest, uint32 write);
```

**Read or write the 32-byte key digest pin.**
- `p_digest`：32 bytes in/out
- `write`：0 = read the stored digest, 1 = write p_digest
**返回**：0 on success; non-zero when the part has no pin store (read) or the
write was refused (one-time storage already programmed, protection
on, ...)
> 说明：A blank slot is all-0x00 or all-0xFF; the caller writes it once.

## kernelsrc/include/arkrtos_ulog.h

**Ark RTOS 用户态服务接口：日志（SVC 0x19）与控制台 Shell（SVC 0x1A）**
这是 App / 驱动固件侧唯一需要包含的两个「内核外设」头文件之一
（另一个是 arkrtos.h / arkrtos_driver_sdk.h）。它同时解决两件事：
1) 日志

### `ARKRTOS_UFMT_INLINE int arkrtos_ufmt_v(char *out, uint32 size, const c`

```c
ARKRTOS_UFMT_INLINE int arkrtos_ufmt_v(char *out, uint32 size, const char *fmt, va_list ap) {
```

**格式化核心：参数已取成 va_list（供带 ... 的包装函数复用）**
**返回**：实际写入的字符数（不含结尾 '\0'）

### `ARKRTOS_UFMT_INLINE int arkrtos_ufmt(char *out, uint32 size, const cha`

```c
ARKRTOS_UFMT_INLINE int arkrtos_ufmt(char *out, uint32 size, const char *fmt, ...) {
```

**把格式化结果写入 out（最多 size-1 个字符 + '\0'）**
**返回**：实际写入的字符数（不含结尾 '\0'）

### `int32 arkrtos_log_print(uint32 level, const char *tag, const char *msg`

```c
int32 arkrtos_log_print(uint32 level, const char *tag, const char *msg);
```

**输出一条日志（级别过滤在核内统一完成）**
- `level`：ARKRTOS_LOG_NONE..ARKRTOS_LOG_DEBUG
- `tag`：标签（短字符串，NUL 结尾，位于调用者自身固件或 RAM 均可）
- `msg`：正文（NUL 结尾）
**返回**：0=已提交内核；-1=参数被内核拒绝

### `ARKRTOS_UFMT_INLINE int32 arkrtos_log_printf(uint32 level, const char `

```c
ARKRTOS_UFMT_INLINE int32 arkrtos_log_printf(uint32 level, const char *tag, const char *fmt, ...) {
```

**格式化并输出一条日志**
- `level`：级别
- `tag`：标签
- `fmt`：格式串（子集见文件头说明）
> 说明：在用户侧完成格式化，只需一条 SVC；不需要额外的符号实现。

### `ARKRTOS_UFMT_INLINE int32 arkrtos_shell_printf(const char *fmt, ...) {`

```c
ARKRTOS_UFMT_INLINE int32 arkrtos_shell_printf(const char *fmt, ...) {
```

**格式化并打印到内核 Shell 控制台**
> 说明：与 arkrtos_log_printf 同样在用户侧完成格式化。

## kernelsrc/include/arkrtos_ushell.h

**用户态 Shell 控制台服务：描述符与接口（SVC 0x1A）**
内核分发层需要按同样的内存布局读取用户传来的命令描述符，
用户侧要按同样的布局填写它，所以结构体与长度上限定义在这一个
头文件里，两侧共同包含，避免「各写一份、改一处忘一处」。

### `typedef struct {`

```c
typedef struct {
```

**用户态 Shell 命令描述符**
> 说明：注册时内核会复制 name / help 指向的字符串，所以用户侧可以用
字符串常量，也可以在注册完成后释放自己的缓冲。
func 必须是注册者自身固件区内的函数：内核会按「调用者自己的
ROM 区间」校验，防止借 Shell 的特权态去执行别人的代码。

### `int32 arkrtos_shell_cmd_register(const arkrtos_ushell_cmd_t *cmd);`

```c
int32 arkrtos_shell_cmd_register(const arkrtos_ushell_cmd_t *cmd);
```

**在内核 Shell 控制台上注册一条命令**
- `cmd`：描述符（必须位于用户可见 RAM）
**返回**：ARKRTOS_USHELL_OK 或负错误码

### `int32 arkrtos_shell_cmd_unregister(const char *name);`

```c
int32 arkrtos_shell_cmd_unregister(const char *name);
```

**注销一条命令（按名字，不区分大小写）**
**返回**：ARKRTOS_USHELL_OK 或负错误码

### `int32 arkrtos_shell_print(const char *msg);`

```c
int32 arkrtos_shell_print(const char *msg);
```

**向内核 Shell 控制台输出一段文本**
- `msg`：NUL 结尾字符串；是否换行由调用者决定（要换行就带 "\r\n"）
**返回**：ARKRTOS_USHELL_OK 或负错误码

## kernelsrc/include/arkrtos_ushell_upcall.h

**SEC-G08 隔离执行：App 命令的 upcall 线程（ready / call / ret）**
这份头是内核内部契约，**不是**给 App 用的 API：
- 注册路径（arkrtos_shell_ext_register）用 ready() 判断「这个空间
能不能把 App 回调放到自己的地址空间里以 PLV3 跑」；

### `int32 arkrtos_ushell_upcall_ready(uint32 space);`

```c
int32 arkrtos_ushell_upcall_ready(uint32 space);
```

**这个空间现在能不能把 App 回调隔离执行**
- `space`：地址空间号
**返回**：1 = 能（有 upcall 区 + port 提供桩），0 = 不能
> 说明：只看「静态前提」，不看忙闲：注册那一刻恰好有一次回调在跑，不该把
注册拒掉。忙闲由 call() 判。

### `int32 arkrtos_ushell_upcall_call(uint32 space, uint32 owner_task, int `

```c
int32 arkrtos_ushell_upcall_call(uint32 space, uint32 owner_task, int (*func)(int, char **argv), int argc, char **argv, int32 *p_rc);
```

**在本 App 的空间里起一条 upcall 线程执行 func，并等它返回**
- `space`：地址空间号（= 注册者装载时所在的空间）
- `owner_task`：注册这条命令的任务号（用来继承 App 配额身份）
- `func`：回调入口（VA 必须落在该空间的 ELF 段内，由跳板先校验）
- `argc/argv`：内核侧的参数（跳板手里那份）；本函数在起跑前把字符串
与指针数组搬进 App 窗口，桩拿到的是窗口内的副本
- `p_rc`：成功时写回回调的返回值
**返回**：ARKRTOS_USHELL_UP_*

### `int32 arkrtos_ushell_upcall_call_raw(uint32 space, uint32 owner_task, `

```c
int32 arkrtos_ushell_upcall_call_raw(uint32 space, uint32 owner_task, int (*func)(int, void *arg), uint32 a0, uint32 a1, int32 *p_rc);
```

**同上，但把两个**整数**直接塞进初始帧的 a0/a1（寄存器型入口）**
- `func`：回调 int(*)(int, void *)：a0 = a0，a1 = a1（a1 常是设备参数的
VA，必须落在该 App 窗口内，按普通指针用）
用于 App 注册中断：handler 拿到的是线号与设备上下文，而不是一条
命令行。参数不搬家、只走寄存器，因此不需要 argv 那种窗口内副本。
与 call() 共用同一段尾流程（占 busy / 建任务 / 写桩 / 等返回）。

### `int32 arkrtos_ushell_upcall_ret(int32 rc, uint32 plv);`

```c
int32 arkrtos_ushell_upcall_ret(int32 rc, uint32 plv);
```

**upcall 线程的返回通道（SVC 0x23）：记账后终止自己**
- `rc`：回调的返回值
- `plv`：这次 syscall 从哪个特权级发出（trap 帧保存的 PPLV）
**返回**：正常路径不返回（线程已退出）；调用者不是 upcall 线程时回
ARKRTOS_USHELL_UP_ERR_CALLER，且不改动任何状态
> 说明：plv 是**证据**不是装饰：跳板打的那行 `plv=N` 直接来自它，N != 3 就
说明回调没有在 PLV3 跑过（隔离执行不成立）。由 port 的
arkrtos_port_svc_caller_plv() 从 trap 帧里读，内核不认识帧布局。

### `uint32 arkrtos_port_svc_caller_plv(void *p_exc_ctx);`

```c
uint32 arkrtos_port_svc_caller_plv(void *p_exc_ctx);
```

**本次 trap 是从哪个特权级进来的（trap 帧保存的 PRMD.PPLV）**
- `p_exc_ctx`：系统调用入口传给内核的上下文指针
**返回**：0..3；帧为空时回 0（按内核态报，不给一个好看的数字）
只有提供这条能力的 port 才编出隔离执行（目前是 LoongArch64：
帧里 PRMD 的低两位就是「回到哪个 PLV」，硬件在进异常时写好了）。
其它 port 的构建上 ARKRTOS_USE_USHELL_ISO == 0，本符号不被引用。

## kernelsrc/include/arkrtos_utest.h

**板端单元测试框架（utest）——用例自动注册 + 断言记账 + 汇总报告**
形态对齐 RT-Thread 的 utest / Zephyr 的 ztest：
- 用例用 UTEST_CASE(id) 定义，由静态初始化期构造函数自动登记，
不需要维护任何中心清单；

### `typedef void (*ark_utest_fn_t)(void);`

```c
typedef void (*ark_utest_fn_t)(void);
```

用例函数：无参无返回，失败通过断言宏记账

### `typedef struct {`

```c
typedef struct {
```

一条用例：展示名（建议 "模块.场景"）+ 函数

### `typedef struct {`

```c
typedef struct {
```

一次运行的汇总账

### `typedef void (*ark_utest_out_t)(const char *s);`

```c
typedef void (*ark_utest_out_t)(const char *s);
```

输出汇：框架把每一行交给它；默认 NULL 表示丢弃输出

### `void ark_utest_register(const ark_utest_case_t *c);`

```c
void ark_utest_register(const ark_utest_case_t *c);
```

用例自注册。通常由 UTEST_CASE 宏自动调用；重复注册同一指针会被忽略。
缺结构 / 缺名 / 缺函数的登记请求一律忽略（名是运行期的匹配键，
留 NULL 会在过滤时解引用踩空）。

### `uint32_t ark_utest_list(void);`

```c
uint32_t ark_utest_list(void);
```

列出全部已注册用例（名字 + 序号）；返回用例数

### `uint32_t ark_utest_run(const char *pattern, ark_utest_summary_t *out);`

```c
uint32_t ark_utest_run(const char *pattern, ark_utest_summary_t *out);
```

**运行用例**
- `pattern`：子串过滤；NULL 或空串表示全部
- `out`：若非 NULL，填汇总账
**返回**：失败用例数（0 表示全过）

### `void ark_utest_bump(void);`

```c
void ark_utest_bump(void);
```

记一条断言（无论成败都计数）；仅可在用例函数内调用

### `void ark_utest_fail(const char *file, int line, const char *expr, cons`

```c
void ark_utest_fail(const char *file, int line, const char *expr, const char *detail);
```

记一条失败；detail 可为 NULL

### `void ark_utest_fail_num(const char *file, int line, const char *expr, `

```c
void ark_utest_fail_num(const char *file, int line, const char *expr, long a, long b);
```

记一条数值不等；以有符号十进制与十六进制两种口径打印

### `int  ark_utest_ctx_failed(void);`

```c
int  ark_utest_ctx_failed(void);
```

当前用例是否已出现失败（供 UTEST_REQUIRE 提前收手）

### `void ark_utest_skip(const char *reason);`

```c
void ark_utest_skip(const char *reason);
```

记一条跳过并置位；调用方随后 return

### `int  ark_utest_ctx_skipped(void);`

```c
int  ark_utest_ctx_skipped(void);
```

当前用例是否已被跳过

### `#define ARK_UTEST_CASE_DEF(_ident)                                    `

```c
#define ARK_UTEST_CASE_DEF(_ident)                                        \ static void utest_body_##_ident(void);                                \ static const ark_utest_case_t utest_case_##_ident = {                 \ #_ident, utest_body_##_ident };                                   \ static void __attribute__((constructor)) utest_autoreg_##_ident(void) \ {                                                                     \
```

注册一条用例（文件作用域辅助）：供 UTEST_CASE 宏展开使用

### `#define UTEST_CASE(_ident) ARK_UTEST_CASE_DEF(_ident)`

```c
#define UTEST_CASE(_ident) ARK_UTEST_CASE_DEF(_ident)
```

**定义一条用例**
- `_ident`：唯一标识符（同一翻译单元内不得重名）；同时作为展示名
用法：
UTEST_CASE(mempool_alloc_free)
{
...
UTEST_CHECK_EQ(a, b);
}

### `#define UTEST_CHECK(_expr)                                        \ do`

```c
#define UTEST_CHECK(_expr)                                        \ do {                                                          \ ark_utest_bump();                                         \ if(!(_expr))                                              \ {                                                         \ ark_utest_fail(__FILE__, __LINE__, #_expr, (const char *)0); \
```

真值断言：失败只记账，继续跑后面的断言

### `#define UTEST_REQUIRE(_expr)                                      \ do`

```c
#define UTEST_REQUIRE(_expr)                                      \ do {                                                          \ UTEST_CHECK(_expr);                                       \ if(ark_utest_ctx_failed())                                \ {                                                         \ return;                                               \
```

前置断言：失败记一条账后**立即返回**（后续断言不再执行）。
用于"不满足就没法继续"的前置条件，避免拿坏状态继续跑出假绿。

### `#define UTEST_CHECK_EQ(_a, _b)                                    \ do`

```c
#define UTEST_CHECK_EQ(_a, _b)                                    \ do {                                                          \ long utest_a_ = (long)(_a);                               \ long utest_b_ = (long)(_b);                               \ ark_utest_bump();                                         \ if(utest_a_ != utest_b_)                                  \
```

数值相等（long 口径）

### `#define UTEST_CHECK_NE(_a, _b)                                    \ do`

```c
#define UTEST_CHECK_NE(_a, _b)                                    \ do {                                                          \ long utest_a_ = (long)(_a);                               \ long utest_b_ = (long)(_b);                               \ ark_utest_bump();                                         \ if(utest_a_ == utest_b_)                                  \
```

数值不等（long 口径）

### `#define UTEST_CHECK_RANGE(_lo, _x, _hi)                           \ do`

```c
#define UTEST_CHECK_RANGE(_lo, _x, _hi)                           \ do {                                                          \ long utest_lo_ = (long)(_lo);                             \ long utest_x_  = (long)(_x);                              \ long utest_hi_ = (long)(_hi);                             \ ark_utest_bump();                                         \
```

区间断言：lo <= x && x <= hi

### `#define UTEST_FAIL(_msg)                                          \ do`

```c
#define UTEST_FAIL(_msg)                                          \ do {                                                          \ ark_utest_bump();                                         \ ark_utest_fail(__FILE__, __LINE__, "FAIL", (_msg));       \ } while(0)
```

无条件失败（用于"走到这里本不该发生"的分支）

### `#define UTEST_SKIP(_reason)                                       \ do`

```c
#define UTEST_SKIP(_reason)                                       \ do {                                                          \ ark_utest_skip(_reason);                                  \ return;                                                   \ } while(0)
```

主动跳过当前用例（其后内容不再执行）

## kernelsrc/include/arkrtos_version.h

**Ark RTOS release version, defined in exactly one place.**
The kernel, the shell and any application that includes arkrtos.h read
these macros, so the version never has to be retyped as a string.
The git tag and the README badge carry the same three numbers and

### `#define ARKRTOS_VERSION_MAJOR     0   /*!< Major, matches the first ta`

```c
#define ARKRTOS_VERSION_MAJOR     0   /*!< Major, matches the first tag field.  */ #define ARKRTOS_VERSION_MINOR     0   /*!< Minor, matches the second tag field. */ #define ARKRTOS_VERSION_PATCH     3   /*!< Patch, matches the third tag field.  */
```

### `#define ARKRTOS_VERSION_NUM       (((unsigned)ARKRTOS_VERSION_MAJOR <<`

```c
#define ARKRTOS_VERSION_NUM       (((unsigned)ARKRTOS_VERSION_MAJOR << 24) | \ ((unsigned)ARKRTOS_VERSION_MINOR << 16) | \ ((unsigned)ARKRTOS_VERSION_PATCH << 8))
```

The three numbers packed into one word: major << 24 | minor << 16 | patch << 8.

## kernelsrc/include/arkrtos_vfs.h

**Ark RTOS 的 Linux 风格路径命名空间（基于 ark_vfs）**
内核里原本只有「设备名」这一种名字（arkrtos_dev_open("uart0")）和
littlefs 的「卷内路径」这一种路径，两者互不相通。本模块把
ark_vfs 挂到内核上，让所有资源都落在同一棵目录树里：

### `#ifndef ARKRTOS_VFS_PATH_MAX #define ARKRTOS_VFS_PATH_MAX   (64u) #end`

```c
#ifndef ARKRTOS_VFS_PATH_MAX #define ARKRTOS_VFS_PATH_MAX   (64u) #endif
```

路径缓冲长度，含结尾 0。与 ark_vfs 的 ARK_VFS_PATH_MAX 必须一致。
T134：板级头可以定义本宏（QEMU LA64 取 256，MMU 平台资源放开）；
未定义时仍是 64，单片机档不变。

### `#define ARKRTOS_VFS_ENOSYS     (-12)`

```c
#define ARKRTOS_VFS_ENOSYS     (-12)
```

**本构建未启用 ARKRTOS_USE_VFS 时，全部门面调用返回此码。**
> 说明：值与 ark_vfs 的 ARK_E_NOSYS 相同，arkrtos_vfs.c 里有一条静态断言
盯着这个等式（开启构建里会检查），所以两个数字不会走偏。
用法上和 ARK_E_NOSYS 一样：这是「本构建没这个功能」，不是
「你写的路径不存在」，报告时不要混为一谈。

### `#define ARKRTOS_VFS_EINVAL     (-2)`

```c
#define ARKRTOS_VFS_EINVAL     (-2)
```

**参数不合法（路径指针/长度/缓冲越出调用者自己的 RAM，或标志组合**
本身矛盾）。值与 ark_vfs 的 ARK_E_INVAL 相同。
> 说明：内核侧的参数校验失败必须回这个码，不能回 -1：-1 是 ARK_E_NOENT，
回 -1 会让 App 把「你的路径太长」读成「文件不存在」——那正是
「看似权威的错答案」。所以 11..18 各分支的校验失败一律用它。

### `typedef struct {`

```c
typedef struct {
```

**挂载点的一行信息，用于 shell 的 mount 命令**
> 说明：fs/source 两个指针指向只读常量，调用者不得释放或改写。

### `typedef struct {`

```c
typedef struct {
```

**一个目录项／一个节点的元数据，字段含义与 POSIX struct stat 对齐。**
> 说明：uid/gid 是数字。这里没有用户数据库，所以不去把 0 翻译成 "root"——
那会是一个看着权威、却查无此人的答案。mtime 为 0 表示该文件系统
不存时间，不是「1970-01-01」。

### `typedef int (*arkrtos_vfs_list_cb_t)(const char *name, const arkrtos_v`

```c
typedef int (*arkrtos_vfs_list_cb_t)(const char *name, const arkrtos_vfs_stat_t *st, void *arg);
```

**目录列举回调，返回 0 继续、-1 停止**

### `int32 arkrtos_vfs_init(void);`

```c
int32 arkrtos_vfs_init(void);
```

**启用 VFS：装钩子、挂 / 与 /dev。**
**返回**：0=成功；负值为 ark_vfs 错误码（见 arkrtos_vfs_error_name）
> 说明：幂等：重复调用不会重复挂载。卷（/mnt/...）不在这里挂——哪块设备
上放着文件系统是板级知识，内核不该猜。

### `uint8 arkrtos_vfs_ready(void);`

```c
uint8 arkrtos_vfs_ready(void);
```

**1=arkrtos_vfs_init() 已经成功过**

### `int32 arkrtos_vfs_mount_volume(const char *dev, uint32 offset, uint32 `

```c
int32 arkrtos_vfs_mount_volume(const char *dev, uint32 offset, uint32 size, const char *target);
```

**把一块设备窗口作为持久卷挂到 target，并同时挂上 littlefs。**
- `dev`：已注册的块设备名，如 "nor0"
- `offset`：卷在设备内的起始字节
- `size`：卷长度，0=到设备末尾
- `target`：挂载点，如 "/mnt/nor"
**返回**：0=成功；ARK_E_INVAL 参数/窗口非法；ARK_E_NOENT 设备不存在；
ARK_E_IO 设备起不来；ARK_E_EXIST 该点已挂或已有卷占用；
ARK_E_NOSYS 本构建未启用文件系统或 littlefs 桥（见 arkrtos_features.h）
> 说明：必须先 arkrtos_vfs_init()。卷格式不对（未 format）会返回 ARK_E_IO：
挂载不格式化，这是有意的——格式化是破坏性动作，得有人明确下令。

### `int32 arkrtos_vfs_mount_fat(const char *dev, uint32 offset, uint32 siz`

```c
int32 arkrtos_vfs_mount_fat(const char *dev, uint32 offset, uint32 size, const char *target);
```

**把一块设备窗口作为 FAT（12/16/32）卷挂到 target。**
- `dev`：已注册的块设备名
- `offset`：卷在设备内的起始字节
- `size`：卷长度，0=到设备末尾
- `target`：挂载点，如 "/mnt/fat"
**返回**：0=成功；ARK_E_INVAL 参数/窗口非法；ARK_E_NOENT 设备不存在；
ARK_E_IO 设备起不来或卷不是 FAT；ARK_E_EXIST 该点已挂或已有 FAT 卷占用；
ARK_E_BUSY 后端被占用；ARK_E_NOSYS 本构建未启用 VFS
> 说明：必须先 arkrtos_vfs_init()。FAT 只有一个静态卷状态，同一时刻只挂一卷；
挂载不格式化：未格式化的窗口返回 ARK_E_IO（或 ARK_E_INVAL）。
该文件系统的 chmod/chown/utimes 无回调，返回 ARK_E_NOSYS。

### `int32 arkrtos_vfs_mount_ext2(const char *dev, uint32 offset, uint32 si`

```c
int32 arkrtos_vfs_mount_ext2(const char *dev, uint32 offset, uint32 size, const char *target);
```

**把一块设备窗口作为只读 ext2 卷挂到 target。**
**返回**：同 arkrtos_vfs_mount_fat()；任何写/创建/删除返回 ARK_E_ROFS。
> 说明：ext2 只读且只有一个静态卷状态；同样要求先 arkrtos_vfs_init()。

### `int32 arkrtos_vfs_format_fat(const char *dev, uint32 offset, uint32 si`

```c
int32 arkrtos_vfs_format_fat(const char *dev, uint32 offset, uint32 size, uint8 fat_type, uint8 sectors_per_cluster);
```

**把一块设备窗口格式化成 FAT 卷（破坏性；不留下挂载）。**
- `dev`：已注册的块设备名
- `offset`：卷窗口起始字节
- `size`：卷窗口长度（0=到设备末尾），至少 64 个 512 B 扇区
- `fat_type`：0=按容量自动选，12/16/32=指定类型
- `sectors_per_cluster`：1/2/4/.../128，0 当作 1
**返回**：0=成功；ARK_E_INVAL 参数/几何非法；ARK_E_NOENT 设备不存在；
ARK_E_IO 写入被后端拒绝；ARK_E_BUSY 已有 FAT 卷在挂载；
ARK_E_NOSYS 本构建未启用 VFS

### `int32 arkrtos_vfs_umount(const char *target);`

```c
int32 arkrtos_vfs_umount(const char *target);
```

**卸载 target 处的挂载点，并在它是持久卷时同步卸载 littlefs**

### `int32 arkrtos_vfs_mount_info(uint32 idx, arkrtos_vfs_mount_info_t *out`

```c
int32 arkrtos_vfs_mount_info(uint32 idx, arkrtos_vfs_mount_info_t *out);
```

**取第 idx 个挂载点信息。**
**返回**：0=成功，-1=越界

### `int32 arkrtos_vfs_mount_count(void);`

```c
int32 arkrtos_vfs_mount_count(void);
```

**挂载点数量**

### `int32 arkrtos_vfs_read_file(const char *path, uint8 *buf, uint32 max, `

```c
int32 arkrtos_vfs_read_file(const char *path, uint8 *buf, uint32 max, uint32 *out_len);
```

**读整个文件；*out_len 收实际长度（可为 NULL）**
> 说明：缓冲区必须装得下整个文件，否则报错而不是给你一半——
要看大小不确定的文件（如 shell 的 cat）用下面三个流式入口。

### `int32 arkrtos_vfs_read_at(const char *path, uint8 *buf, uint32 len, ui`

```c
int32 arkrtos_vfs_read_at(const char *path, uint8 *buf, uint32 len, uint32 off, uint32 *out_len);
```

**从指定偏移读一段字节（一次性开、读、关，不把句柄交给调用方）。**
- `path`：路径；buf 目标缓冲；len 想读的字节数；off 文件内起始偏移
- `out_len`：收实际读到的字节数（== len 表示读满；< len 表示到文件尾）
**返回**：0=成功（含「文件短于 off+len」这种正常情况）；负值为 ark_vfs 错误码
> 说明：为什么需要它、而不是让调用方 open+seek+read：装载路径（mini）读的是
「镜像头 / 重定位表 / 负载分块」三段定长片段，用 read_file 读整个文件
会把一份大镜像整份塞进 RAM；自己拼 open+seek+read 又要在三个地方各自
记一遍「lseek 的返回值不能当新偏移用」（ramfs 回新偏移、littlefs 桥回 0）。
门面只回「读到多少字节」，短读是读数而不是错误。
> 说明：线程/中断约束与 open_read 相同：同一时刻只能有一个读者拿着这份文件缓存，
调用方负责串行化（mini 在调度器锁内调用）。

### `int32 arkrtos_vfs_size(const char *path, uint32 *out_size);`

```c
int32 arkrtos_vfs_size(const char *path, uint32 *out_size);
```

**取一个文件的字节数（等价于 stat 里的 size 字段）。**
- `path`：路径；out_size 收字节数（失败时置 0）
**返回**：0=成功；负值为 ark_vfs 错误码
> 说明：为什么单独一个门面：装载器要判断「文件末尾 32 字节之外还有没有内容」，
需要文件总长，而 open+seek(END) 的返回值各后端约定不同（ramfs 回新
偏移、littlefs 桥回 0），拿它当长度会静默偏掉。这里只回 size，一个数。

### `int32 arkrtos_vfs_open_read(const char *path);`

```c
int32 arkrtos_vfs_open_read(const char *path);
```

**按路径只读打开一个文件。**
**返回**：>=0 文件句柄；负值为 ark_vfs 错误码
> 说明：只放出只读打开这一种：写清一色走 arkrtos_vfs_write_file()，
多一个半成品标志集只会让人以为那几种组合都试过了。
句柄用 arkrtos_vfs_close() 归还，不要跨挂载卸载一直拿着。

### `int32 arkrtos_vfs_read(int32 fd, uint8 *buf, uint32 len);`

```c
int32 arkrtos_vfs_read(int32 fd, uint8 *buf, uint32 len);
```

**从当前偏移读取。**
**返回**：>0 实际读到的字节数；0 文件尾；负值为 ark_vfs 错误码

### `int32 arkrtos_vfs_close(int32 fd);`

```c
int32 arkrtos_vfs_close(int32 fd);
```

**归还句柄；负值为 ark_vfs 错误码**

### `int32 arkrtos_vfs_write_file(const char *path, const uint8 *buf, uint3`

```c
int32 arkrtos_vfs_write_file(const char *path, const uint8 *buf, uint32 len);
```

**写整个文件（创建或截断）**
**返回**：0=成功；负值为 ark_vfs 错误码。**成功时不返回字节数**：
实现走 ark_vfs_write_all()，它的返回值是 ARK_VFS_OK(0)，
不是长度；拿 rc 跟 len 比会把写成功的文件判成失败。
容量不够这类短写由底层返回负码，不会给你“写了一半=成功”。

### `int32 arkrtos_vfs_write_at(const char *path, const uint8 *buf, uint32 `

```c
int32 arkrtos_vfs_write_at(const char *path, const uint8 *buf, uint32 len, uint32 off, uint32 *out_len);
```

**按偏移写一段字节（无句柄，一次性解析路径、写、返回）。**
- `path`：路径；buf 源缓冲；len 要写的字节数；off 文件内起始偏移
- `out_len`：收实际写入的字节数（短写时 < len，可为 NULL）
**返回**：0=成功；负值为 ark_vfs 错误码（ARK_E_NOENT 文件不存在、
ARK_E_ISDIR、ARK_E_ROFS 只读挂载、ARK_E_NOSPC 装不下）
> 说明：为什么需要它：littlefs 桥的写句柄打开即截断且只能顺序写，
不能拿它承担 pwrite 这类随机写；门面直接走 ark_vfs_write_at()，
对实现 write_at 回调的后端不截断、跨 EOF 补零、单次调用即提交。
文件必须已经存在（与 POSIX pwrite 一致，不在这里创建）。

### `int32 arkrtos_vfs_remove(const char *path);`

```c
int32 arkrtos_vfs_remove(const char *path);
```

**删除一个文件**

### `int32 arkrtos_vfs_chmod(const char *path, uint32 mode);`

```c
int32 arkrtos_vfs_chmod(const char *path, uint32 mode);
```

**改访问权限位（只用 mode 的 ARKRTOS_VFS_S_PERM 部分）。**
**返回**：0=成功；负值为 ark_vfs 错误码。文件系统没有 chmod 回调时回
ARK_E_NOSYS（-12）——「这个卷不支持」而不是「改好了」。

### `int32 arkrtos_vfs_chown(const char *path, uint32 uid, uint32 gid);`

```c
int32 arkrtos_vfs_chown(const char *path, uint32 uid, uint32 gid);
```

**改属主（数字 uid/gid，这里没有用户数据库）。**
**返回**：0=成功；负值为 ark_vfs 错误码。文件系统没有 chown 回调时，
uid/gid 为 0 或 -1 按单身份内核作 no-op 成功，其它属主回
ARK_E_PERM（-17）；有回调的后端照旧交给回调。

### `int32 arkrtos_vfs_list(const char *dir, arkrtos_vfs_list_cb_t cb, void`

```c
int32 arkrtos_vfs_list(const char *dir, arkrtos_vfs_list_cb_t cb, void *arg);
```

**列一层目录**

### `const char *arkrtos_vfs_error_name(int32 rc);`

```c
const char *arkrtos_vfs_error_name(int32 rc);
```

**把 ark_vfs 错误码翻成短符号名，用于报告。**
> 说明：报告里必须同时打印数字：符号只是附加说明，不能代替设备/文件系统
自己给出的原因。

### `#define ARKRTOS_VFS_O_RDONLY     (0x0000u) #define ARKRTOS_VFS_O_WRONL`

```c
#define ARKRTOS_VFS_O_RDONLY     (0x0000u) #define ARKRTOS_VFS_O_WRONLY     (0x0001u) #define ARKRTOS_VFS_O_RDWR       (0x0002u) #define ARKRTOS_VFS_O_ACCMODE    (0x0003u) #define ARKRTOS_VFS_O_CREAT      (0x0004u) #define ARKRTOS_VFS_O_TRUNC      (0x0008u)
```

**open 标志。数值是 Ark RTOS 自己的，arkrtos_vfs.c 里逐位映射到**
ark_vfs 的 ARK_O_*——App 不 include ark_vfs 的头，所以上游的值
不能当 ABI 用。

### `#define ARKRTOS_VFS_S_IFIFO      (0x1000u) #define ARKRTOS_VFS_S_IFCHR`

```c
#define ARKRTOS_VFS_S_IFIFO      (0x1000u) #define ARKRTOS_VFS_S_IFCHR      (0x2000u) #define ARKRTOS_VFS_S_IFDIR      (0x4000u) #define ARKRTOS_VFS_S_IFBLK      (0x6000u) #define ARKRTOS_VFS_S_IFREG      (0x8000u) #define ARKRTOS_VFS_S_IFLNK      (0xA000u)
```

**stat 的文件类型位，与 POSIX 的 S_IFMT 同形，映射到 ARK_S_IF*。**

### `#define ARKRTOS_VFS_S_IRUSR      (0x0100u) #define ARKRTOS_VFS_S_IWUSR`

```c
#define ARKRTOS_VFS_S_IRUSR      (0x0100u) #define ARKRTOS_VFS_S_IWUSR      (0x0080u) #define ARKRTOS_VFS_S_IXUSR      (0x0040u) #define ARKRTOS_VFS_S_IRGRP      (0x0020u) #define ARKRTOS_VFS_S_IWGRP      (0x0010u) #define ARKRTOS_VFS_S_IXGRP      (0x0008u)
```

**权限位，布局与 POSIX 的 rwx 三元组一致，数值与 ark_vfs 的**
ARK_S_I* 相同（arkrtos_vfs.c 里有静态断言盯着这个等式）。
类型位在 ARKRTOS_VFS_S_PERM 之上，两者可分别用 S_IFMT / S_PERM
取出。设备节点（/dev 下）按惯例是 0666，普通文件 0644、目录 0755。

### `#define ARKRTOS_VFS_SEEK_SET     (0u) #define ARKRTOS_VFS_SEEK_CUR    `

```c
#define ARKRTOS_VFS_SEEK_SET     (0u) #define ARKRTOS_VFS_SEEK_CUR     (1u) #define ARKRTOS_VFS_SEEK_END     (2u)
```

**seek 起点，与 POSIX 的 SEEK_* 同值**

### `#define ARKRTOS_VFS_HANDLE_FLAG  (0x01300000)`

```c
#define ARKRTOS_VFS_HANDLE_FLAG  (0x01300000)
```

**句柄号的高位标志：句柄 = 标志 | (序号 << 8) | 槽号。**
序号 1..255（0 留给「从没用过」），槽号 < 256；槽被回收后重新
发出去时序号加一，所以旧号码在新持有者那里一律 BADF。
与设备句柄的 ARKRTOS_DEV_HANDLE_FLAG 不同值，两者不会互相误认。

### `#define ARKRTOS_VFS_HANDLE_MAX   (8u)`

```c
#define ARKRTOS_VFS_HANDLE_MAX   (8u)
```

**同时打开的 VFS 句柄数。注意底层 ark_vfs 的 fd 表全机器只有**
ARK_VFS_MAX_FDS 张，与内核自身（shell 的 cat/ls 等）共用，
所以打满时 open 回 ARK_E_FULL(-3) 而不是静默成功。

### `int32 arkrtos_vfs_app_open(const char *path, uint32 flags);`

```c
int32 arkrtos_vfs_app_open(const char *path, uint32 flags);
```

**按路径打开一个文件或目录。**
- `path`：命名空间路径，绝对路径（"/mnt/nor/a.txt"、"/dev/uart0"、"/tmp"）
- `flags`：ARKRTOS_VFS_O_* 的组合
**返回**：0 以上是句柄；负值为 ark_vfs 错误码
> 说明：带 ARKRTOS_VFS_O_DIRECTORY 时打开的是目录（用于 readdir）。
目录只能只读打开。

### `int32 arkrtos_vfs_app_read(int32 handle, uint8 *buf, uint32 len);`

```c
int32 arkrtos_vfs_app_read(int32 handle, uint8 *buf, uint32 len);
```

**从当前偏移读。返回值 = 读到的字节数，0 = 文件尾，负值 = 错误**

### `int32 arkrtos_vfs_app_write(int32 handle, const uint8 *buf, uint32 len`

```c
int32 arkrtos_vfs_app_write(int32 handle, const uint8 *buf, uint32 len);
```

**从当前偏移写。返回值 = 写入的字节数，负值 = 错误**

### `int32 arkrtos_vfs_app_seek(int32 handle, int32 off, uint32 whence);`

```c
int32 arkrtos_vfs_app_seek(int32 handle, int32 off, uint32 whence);
```

**移动读写偏移。whence 用 ARKRTOS_VFS_SEEK_*。**
**返回**：新的绝对偏移（>= 0）；负值为错误码，且失败时偏移不动。
> 说明：返回的是内核自己记账的位置，不是下层文件系统的返回值——
ramfs 与 littlefs 桥对 seek 的返回约定不一样（前者回新偏移、
后者回 0），直接用下层的会让 lseek 在某个卷上静默回错值。
允许 seek 越过文件尾（POSIX 语义）；能不能写在那里由下层决定。
越界或非法的移动由下层拒绝，此时位置保持不变。

### `int32 arkrtos_vfs_app_readdir(int32 handle, char *name, uint32 cap, ui`

```c
int32 arkrtos_vfs_app_readdir(int32 handle, char *name, uint32 cap, uint32 *mode, uint32 *size);
```

**取目录里的下一条。**
- `name`：输出名字的缓冲区（不含路径，只一层）
- `mode`：收文件类型位（可 NULL）
- `size`：收文件大小（可 NULL）
**返回**：0 = 取到一条；1 = 目录已列完（不是错误，POSIX 的 readdir 在这里回 NULL）；
负值 = 错误

### `int32 arkrtos_vfs_app_close(int32 handle);`

```c
int32 arkrtos_vfs_app_close(int32 handle);
```

**归还句柄。目录句柄与文件句柄走同一个入口**

### `int32 arkrtos_vfs_app_stat(const char *path, uint32 *size, uint32 *mod`

```c
int32 arkrtos_vfs_app_stat(const char *path, uint32 *size, uint32 *mode);
```

**按路径取类型与大小（不打开）。mode 收 ARKRTOS_VFS_S_IF* 类型位**
**加上** S_I* 权限位——chmod 之后 stat 必须看得见，只回类型位
会让 `ls -l` 把每个文件都印成 `----------`。
> 说明：只要大小和类型的老调用方可以继续用它，按位与 S_IFMT 即可。

### `typedef struct {`

```c
typedef struct {
```

**文件系统几何（statfs/fstatfs 用）。**
> 说明：bfree 恒为 0：本层没有卷级空闲块会计，如实报 0 而不是编一个
「空闲=总量」。blocks 由挂载后端容量按 bsize 归一得到，后端没有
容量（be==NULL）时为 0。type 由文件系统名映射。

### `int32 arkrtos_vfs_app_statfs(const char *path, arkrtos_vfs_space_t *ou`

```c
int32 arkrtos_vfs_app_statfs(const char *path, arkrtos_vfs_space_t *out);
```

**取 @p path 所在挂载的文件系统几何。**
**返回**：0=成功；负值为 ark_vfs 错误码（路径不在任何挂载之下为 -ENOENT）。

### `typedef struct {`

```c
typedef struct {
```

**一个路径的完整元数据，字段与 POSIX stat 对齐（缺 atime/ctime）。**
> 说明：mtime 的口径是「开机以来的秒数」，不是墙钟：本机没有 RTC 也没有
epoch，能排序两次改动，说不出它们发生在什么时候。0 表示「这个
文件系统不存时间」，不是「1970-01-01」。
ino 是核心按路径算出的 inode 身份（与 linux_abi 的 st_ino 同值）：
同一 inode 的硬链接报同一个数；符号链接自己的 lstat 报自己的数。

### `int32 arkrtos_vfs_app_stat_meta(const char *path, arkrtos_vfs_app_meta`

```c
int32 arkrtos_vfs_app_stat_meta(const char *path, arkrtos_vfs_app_meta_t *out);
```

**按路径取完整元数据（不打开），末级符号链接会被跟随。**
**返回**：0=成功；ARK_E_INVAL 参数非法或 VFS 未初始化；ARK_E_NOENT 不存在；
其余为下层错误码
> 说明：与 app_stat 是同一份数据的两种宽度：那个只要大小/类型，这个连
权限位、属主、时间、inode、硬链接数一起给。实现上 app_stat 就是
它的薄封装。

### `int32 arkrtos_vfs_app_lstat_meta(const char *path, arkrtos_vfs_app_met`

```c
int32 arkrtos_vfs_app_lstat_meta(const char *path, arkrtos_vfs_app_meta_t *out);
```

**同 app_stat_meta，但**不跟随**末级符号链接（lstat 语义）。**
> 说明：对符号链接本身，mode 报 ARKRTOS_VFS_S_IFLNK，size 是链接文本长度；
硬链接别名仍报共享 inode 的元数据（硬链接是同一个 inode）。

### `int32 arkrtos_vfs_app_ino_of(const char *path, unsigned long long *out`

```c
int32 arkrtos_vfs_app_ino_of(const char *path, unsigned long long *out_ino);
```

**取一个路径条目的 inode 号（lstat 语义，不跟随末级符号链接）。**
- `out_ino`：输出；失败时置 0
**返回**：0=成功；负值为 ark_vfs 错误码
> 说明：getdents64 的 d_ino 用它：同一 inode 的硬链接 d_ino 相同，符号链接
报链接自己的 inode。

### `int32 arkrtos_vfs_app_readlink(const char *path, char *buf, uint32 cap`

```c
int32 arkrtos_vfs_app_readlink(const char *path, char *buf, uint32 cap, uint32 *out_len);
```

**读一个符号链接的文本（readlink 的内核侧）。**
- `buf`：输出缓冲（不加结尾 0，与 readlink(2) 同义）
- `cap`：缓冲长度
- `out_len`：收链接文本的完整长度（可 NULL）；截断时它仍报全长
**返回**：0=成功；ARK_E_INVAL 不是符号链接或参数非法；ARK_E_NOENT 不存在；
其余为下层错误码

### `int32 arkrtos_vfs_app_symlink(const char *target, const char *linkpath`

```c
int32 arkrtos_vfs_app_symlink(const char *target, const char *linkpath);
```

**建一个符号链接（symlink 的内核侧）。**
- `target`：链接文本（原样保存，不要求存在）
- `linkpath`：新链接的路径
**返回**：0=成功；ARK_E_EXIST 名字已占用（含悬空链接）；ARK_E_NOENT 父目录
不存在；ARK_E_NOTDIR 父路径不是目录；ARK_E_ROFS；ARK_E_FULL 表满；
ARK_E_NOSYS 本构建裁掉了特殊节点

### `int32 arkrtos_vfs_app_link(const char *old_path, const char *new_path,`

```c
int32 arkrtos_vfs_app_link(const char *old_path, const char *new_path, uint32 follow);
```

**建一个硬链接（link 的内核侧）。**
- `old_path`：已有文件
- `new_path`：新名字
- `follow`：非 0 时跟随 old_path 的末级符号链接（linkat 的
AT_SYMLINK_FOLLOW），0 时链接符号链接本身
**返回**：0=成功；ARK_E_XDEV 跨挂载点；ARK_E_PERM 源是目录；ARK_E_EXIST
新名字已占用；其余为下层错误码

### `int32 arkrtos_vfs_app_mknod(const char *path, uint32 mode, uint32 rdev`

```c
int32 arkrtos_vfs_app_mknod(const char *path, uint32 mode, uint32 rdev);
```

**建一个特殊节点（mknod 的内核侧）：FIFO、字符设备或块设备。**
- `mode`：类型位（IFIFO/IFCHR/IFBLK）+ 权限位
- `rdev`：设备号（仅 IFCHR/IFBLK 有意义）
**返回**：0=成功；ARK_E_INVAL 类型位不是这三种；ARK_E_EXIST；ARK_E_NOENT；
ARK_E_ROFS；ARK_E_FULL；ARK_E_NOSYS 本构建裁掉了特殊节点
> 说明：核心只保存节点元数据；真正打开/读写设备或 FIFO 是 port 层的事。

### `int32 arkrtos_vfs_app_chmod(const char *path, uint32 mode);`

```c
int32 arkrtos_vfs_app_chmod(const char *path, uint32 mode);
```

**改一个路径的访问权限位（POSIX chmod 的内核侧）。**
- `mode`：只用 ARKRTOS_VFS_S_PERM 那 12 位，类型位由文件系统自己给
**返回**：0=成功；ARK_E_NOENT 不存在；ARK_E_ROFS 只读挂载；
ARK_E_NOSYS 该文件系统不存权限位（littlefs、devfs、procfs）
> 说明：不做权限检查：VFS 没有「当前用户」，所以谁调谁就是 root。
这一点写在已知限制里，不假装有属主语义。

### `int32 arkrtos_vfs_app_chown(const char *path, uint32 uid, uint32 gid);`

```c
int32 arkrtos_vfs_app_chown(const char *path, uint32 uid, uint32 gid);
```

**改一个路径的属主（数字 uid/gid）。**
**返回**：0=成功；ARK_E_NOENT；ARK_E_ROFS；ARK_E_NOSYS 该文件系统不存属主；
ARK_E_INVAL 数值超出该文件系统能存的宽度（ramfs 只存 1 字节）

### `int32 arkrtos_vfs_app_lchown(const char *path, uint32 uid, uint32 gid)`

```c
int32 arkrtos_vfs_app_lchown(const char *path, uint32 uid, uint32 gid);
```

**同 app_chown，但不跟随末级符号链接（lchown 语义）。**
> 说明：对符号链接本身生效；对普通文件/硬链接别名与 app_chown 等价。

### `int32 arkrtos_vfs_app_utimes(const char *path, uint32 mtime_sec);`

```c
int32 arkrtos_vfs_app_utimes(const char *path, uint32 mtime_sec);
```

**改一个路径的修改时间（POSIX utimensat 的内核侧）。**
- `mtime_sec`：秒；调用方给的时钟域原样存下（ABI 层用开机秒数）
**返回**：0=成功；ARK_E_NOENT；ARK_E_ROFS；ARK_E_NOSYS 该文件系统不存时间
> 说明：只有 mtime：VFS 没有 atime/ctime，硬造两个永远同步变化的列只会让
stat 看起来更丰富而不更可信。

### `int32 arkrtos_vfs_app_lutimes(const char *path, uint32 mtime_sec);`

```c
int32 arkrtos_vfs_app_lutimes(const char *path, uint32 mtime_sec);
```

**同 app_utimes，但不跟随末级符号链接（lutimes 语义）。**
> 说明：对符号链接本身生效；对普通文件/硬链接别名与 app_utimes 等价。

### `int32 arkrtos_vfs_app_unlink(const char *path);`

```c
int32 arkrtos_vfs_app_unlink(const char *path);
```

**删除一个文件（目录不可用这个入口删）**

### `int32 arkrtos_vfs_app_sock_bind(const char *path);`

```c
int32 arkrtos_vfs_app_sock_bind(const char *path);
```

**创建一个命名 socket 节点（AF_UNIX 的 bind 落盘点）。**
- `path`：归一化前也可，交由 ark_vfs 归一化
**返回**：0=成功；ARK_E_EXIST 已被文件/目录/socket 占用；
ARK_E_NOENT 父目录不存在；ARK_E_NOTDIR 父路径不是目录；
ARK_E_ROFS 只读挂载；ARK_E_FULL socket 表已满；
编译裁掉 socket 节点时返回 ARKRTOS_VFS_ENOSYS
> 说明：节点由 ark_vfs 核心自己保存，所有挂载点通用；stat/readdir 报
ARKRTOS_VFS_S_IFSOCK，open 报 ARK_E_NXIO。

### `int32 arkrtos_vfs_app_sock_release(const char *path);`

```c
int32 arkrtos_vfs_app_sock_release(const char *path);
```

**删除一个命名 socket 节点（AF_UNIX 的 unlink 落盘点）。**
**返回**：0=成功；ARK_E_NOENT 该路径没有 socket 节点；ARK_E_ROFS；
编译裁掉时返回 ARKRTOS_VFS_ENOSYS

### `int32 arkrtos_vfs_app_mkdir(const char *path);`

```c
int32 arkrtos_vfs_app_mkdir(const char *path);
```

**在命名空间里建一个目录（只一层，父目录必须已存在）**
**返回**：0=成功；负值为 ark_vfs 错误码

### `int32 arkrtos_vfs_app_rmdir(const char *path);`

```c
int32 arkrtos_vfs_app_rmdir(const char *path);
```

**删除一个空目录（非空时报 ARK_E_NOTEMPTY）**
> 说明：不能删文件：那是 arkrtos_vfs_app_unlink 的事。

### `int32 arkrtos_vfs_app_rename(const char *old_path, const char *new_pat`

```c
int32 arkrtos_vfs_app_rename(const char *old_path, const char *new_path);
```

**重命名/移动（同一挂载点内）**
**返回**：跨挂载点的重命名会被拒绝（ARK_E_NOSYS），不会悄悄做成一次拷贝

### `int32 arkrtos_vfs_app_truncate(int32 handle, uint32 size);`

```c
int32 arkrtos_vfs_app_truncate(int32 handle, uint32 size);
```

**改一个已打开文件的长度（POSIX 的 ftruncate）。**
- `size`：新长度；变小丢尾部，变大用 0 填充
**返回**：0=成功；ARK_E_ISDIR / ARK_E_ROFS / ARK_E_NOSPC / ARK_E_NOSYS
或下层错误码
> 说明：只改长度，不删条目：长度 0 的文件还在。日志、环形缓冲这类
「用过就清空」的用法靠它，不必 unlink 再 create。
偏移不动（POSIX）：落在新长度之外不算错，下一次读就是文件尾。
写流打开着的文件不支持（那个驱动一边顺写一边改长度会产出
半真半假的状态），会报 ARK_E_NOSYS 而不是近似一个答案。

### `int32 arkrtos_vfs_app_truncate_path(const char *path, uint32 size);`

```c
int32 arkrtos_vfs_app_truncate_path(const char *path, uint32 size);
```

**按路径改长度（POSIX 的 truncate）。**
**返回**：0=成功；名字不存在时 ARK_E_NOENT（**绝不**顺手建一个空文件）；
目录 ARK_E_ISDIR；只读挂载 ARK_E_ROFS；文件系统不支持 ARK_E_NOSYS

### `int32 arkrtos_vfs_app_writable(const char *path);`

```c
int32 arkrtos_vfs_app_writable(const char *path);
```

**问这个路径所在的挂载点是否可写（只读挂载 -> ARK_E_ROFS）。**
**返回**：0=可写；ARK_E_ROFS 只读挂载；ARK_E_NOENT 没有挂载点覆盖该路径；
其余为 ark_vfs 错误码
> 说明：只看挂载标志，不看文件是否存在（调用方自己 stat）。ABI 层的
open 写意图与 access(W_OK) 用它把「只读卷」与「文件不存在」分开报。

### `void arkrtos_vfs_app_task_exit(uint32 task_id);`

```c
void arkrtos_vfs_app_task_exit(uint32 task_id);
```

**关掉 task_id 名下全部句柄。任务退出/崩溃路径调用。**
> 说明：必须在任务还被标记为有效时调用（表里靠任务号比对），且对没有
句柄的任务是无副作用的空操作。

## kernelsrc/port/arm/cortex-a7/arkrtos_a7_paging.c

**Cortex-A7（ARMv7-A 短描述符）分页后端：每空间页表 + 4 KB 小页 + 帧池**
这一份给 arkrtos_paging.c 提供 port 侧那一组接口，形态与 LoongArch
那边不同，原因写在下面三条里，读之前先看清：
1) **本 port 有真正的硬件页表遍历**。LA64 的 QEMU 载体没有 PTW，

### `static void a7pg_tlb_flush_all(void) {`

```c
static void a7pg_tlb_flush_all(void) {
```

整 TLB 失效（短描述符：MCR p15,0,Rt,c8,c7,0 = TLBIALL）。
> 说明：本 port 不用 ASID，切空间只能整表失效。真硅上这一条是几十微秒量级，
正确性优先的取舍写在 a7_mmu_init 的「已知边界」里，口径一致。

### `static void a7pg_load(uint32 table_pa) {`

```c
static void a7pg_load(uint32 table_pa) {
```

把一张表装进 TTBR0 并让旧翻译失效

### `static const uint32 *a7pg_cur_l1(void) {`

```c
static const uint32 *a7pg_cur_l1(void) {
```

当前生效视图的一级表（内核视图 = 无空间装在上面）

### `static void a7pg_kern_build(void) {`

```c
static void a7pg_kern_build(void) {
```

内核表 = 平台层恒等映射表的逐条副本（16 KB 拷贝，只在 init 与别名变更时做）

### `static uint32 a7pg_page_from_section(uint32 sec, uint32 pa) {`

```c
static uint32 a7pg_page_from_section(uint32 sec, uint32 pa) {
```

**由段描述符派生同属性的 4 KB 小页描述符**
- `sec`：段描述符（属性位从这里取）
- `pa`：该页物理基址（4 KB 对齐）
属性位在两种描述符里的位置并不一一对应（XN：段 bit4 / 页 bit0；
AP[2]：段 bit15 / 页 bit9；AP[1:0]：段 bit11:10 / 页 bit5:4），
所以必须显式搬，不能整字拷贝。

### `static void a7pg_space_build(uint32 space) {`

```c
static void a7pg_space_build(uint32 space) {
```

**按「内核恒等表 + 用户窗口小页」编一张空间表**
- `space`：空间号（0 .. A7PG_SPACES-1）
先在整表上复制内核视图（保证恒等映射在切表前后一字不变），再把窗口
覆盖的那几条一级表项换成粗表描述符。窗口内每一页都指向该空间自己的
帧，属性是 PL0/PL1 可读写、可执行、普通内存。二次表与一级表在建完
后才装进 TTBR0（见 a7pg_install），构建期没有并发现场。

### `static uint32 a7pg_space_has_frames(uint32 space) {`

```c
static uint32 a7pg_space_has_frames(uint32 space) {
```

该空间是否在窗口 VA 里落着帧（0 = 没有）

### `static int32 a7pg_space_frames(uint32 space) {`

```c
static int32 a7pg_space_frames(uint32 space) {
```

给空间整块拿窗口帧并清零；已拿过就是 0

### `static int32 a7pg_install(uint32 space) {`

```c
static int32 a7pg_install(uint32 space) {
```

把空间表装进 TTBR0；空间缺帧或建表失败一律 -1，不留半装状态

### `static void a7pg_use_kernel(void) {`

```c
static void a7pg_use_kernel(void) {
```

装回内核视图（内核任务跑在恒等映射上）

### `static void a7pg_refresh_views(void) {`

```c
static void a7pg_refresh_views(void) {
```

内核表变了（动态别名）：所有空间表作废，当前视图立刻重建

### `static uint32 a7pg_walk(uint32 va, uint32 *p_pa, uint32 *p_wr, uint32 `

```c
static uint32 a7pg_walk(uint32 va, uint32 *p_pa, uint32 *p_wr, uint32 *p_ps) {
```

**在当前视图里走一遍页表**
**返回**：1 = 命中（*p_pa 填物理地址、*p_wr 填「PL1 可写」、*p_ps 填 12/20）；
0 = 未映射（描述符类型不认识或二级表项无效）
只读表，不改任何东西。D-cache 关闭，读表即读到最新值。

### `static uint32 a7pg_static_hit(uint32 va) {`

```c
static uint32 a7pg_static_hit(uint32 va) {
```

这段 VA 是否落在「不许动态别名」的静态跨度里（窗口 / 镜像 / 数据区）

### `int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len) {`

```c
int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len) {
```

**VA 段是否整段落在 App 窗口里（R3）**
与 LA64 port 同一份契约：目的只有一个——
决定「切到这个任务之前要不要装窗口」，判据是
地址不是特权级。半截在窗口里的段不算：这种栈
不是「装窗口」能解决的问题。
- `va`：起始 VA
- `len`：长度（字节）
**返回**：1 = 整段都在窗口里；0 = 不在 / 跨出 / len 为 0

## kernelsrc/port/arm/cortex-a7/arkrtos_a7_platform.c

### `void a7_mmu_per_task_register(int32_t tid, uint32_t page) {`

```c
void a7_mmu_per_task_register(int32_t tid, uint32_t page) {
```

**给任务登记它自己那一页用户内存（4 KB 对齐，取整页）**
- `tid`：任务号（1..ARKRTOS_TASK_MAX_NUM；其它值忽略）
- `page`：页基址（低 12 位被忽略）
只记账，不建表。表在**第一次切到该任务**时建：这一刻之前该任务
还没跑过，没人能观察到「表还没建」这个中间态。

### `uint32_t a7_mmu_user_page(int32_t tid) {`

```c
uint32_t a7_mmu_user_page(int32_t tid) {
```

**该任务登记的用户页基址（0 = 没登记）**
诊断读数：门禁据此证明「两个用户任务各有一页、地址不同」。

### `void a7_mmu_per_task_register_ro(int32_t tid, uint32_t page) {`

```c
void a7_mmu_per_task_register_ro(int32_t tid, uint32_t page) {
```

**再给任务登记一页用户**只读**内存（4 KB 对齐，取整页）**
- `tid`：任务号（1..ARKRTOS_TASK_MAX_NUM；其它值忽略）
- `page`：页基址（低 12 位被忽略）
只记账。该页映射成 PL0 只读 / PL1 可读写：用户态能读、写就权限中止
（DABT），内核装载期照样写得进去。不参与用户栈与首入规则，用来在
同一地址空间里同时给出「可写页」和「只读页」两种权限。
与 a7_mmu_per_task_register 登记的可写页相同则按只读页处理。

### `uint32_t a7_mmu_user_ro_page(int32_t tid) {`

```c
uint32_t a7_mmu_user_ro_page(int32_t tid) {
```

**该任务登记的只读页基址（0 = 没登记）**
诊断读数：门禁据此证明「第二条 DABT 的 far 就是这页」。

### `uint32_t a7_mmu_user_stack_top(int32_t tid) {`

```c
uint32_t a7_mmu_user_stack_top(int32_t tid) {
```

**该任务用户栈的栈顶（页尾；0 = 没登记页）**
用户栈长在用户页尾部（向下生长），与内核帧不再共用生长区：共享
会让用户改写自己 trap 帧里保存的 CPSR，一条 `msr spsr` 就提权。
首入改写用它填帧的字 13（见 arkrtos_port.c 的 a7_first_entry_fixup）。

### `static void a7_mmu_task_table_build(int32_t tid) {`

```c
static void a7_mmu_task_table_build(int32_t tid) {
```

**建该任务的一级/二级表（幂等）**
四步：内核表为底收 AP → 镜像区改 PL0 只读 → 用户页那 1 MiB 换小节表
并只把该任务自己那一页打开 → （可选）只读页同样按页映射。全程只写
本任务自己的表，不碰内核表。

### `static void a7_mmu_load(uint32_t ttbr) {`

```c
static void a7_mmu_load(uint32_t ttbr) {
```

**把 TTBR0 换成新表并让 TLB 全部失效**
顺序不能换：写 TTBR0 之前 DSB 保证之前的访问都完成，写完之后必须
TLBIALL —— 旧表留下的 TLB 项与 ASID 0 相同，不刷掉就会「换了表还
按旧权限走」。ISB 让后续取指看见新表。

### `void a7_mmu_use_kernel_table(void) {`

```c
void a7_mmu_use_kernel_table(void) {
```

**切回内核表（不重复装载）**

### `uint32_t a7_mmu_use_task_table(int32_t tid) {`

```c
uint32_t a7_mmu_use_task_table(int32_t tid) {
```

**切到该任务自己的表**
**返回**：1 = 已在该任务的表上；0 = 该任务没有登记的页（调用方应视为配置错误）
没登记用户页时**退回内核表**并打一条告警，不做静默降级：用户任务
若真被切上去，第一次压栈就会权限中止，读起来像无关的 bug。

## kernelsrc/port/arm/cortex-a7/arkrtos_port.c

### `#include "arkrtos_hal.h" #include "arkrtos_task.h" #include "arkrtos_c`

```c
#include "arkrtos_hal.h" #include "arkrtos_task.h" #include "arkrtos_config.h" #include "arkrtos_cfg.h"        /* arkrtos_task_table：用户态故障回收要读 is_priv */ #include "arkrtos_irq.h"       /* 内核中断核心：GIC 作为控制器登记，线号交给它分发 */ #if (ARKRTOS_USE_A7_USER_FAULT == 1)
```

**Ark RTOS Cortex-A7（ARMv7-A，A32 状态）移植层实现**
实现 arkrtos_hal.h 声明的全部硬件抽象接口。目标载体是 QEMU 的
`mcimx6ul-evk`（i.MX6ULL）与真硅 i.MX6ULL，两者只有 GIC/UART/定时器
的基址不同，这些常量全部来自板级配置头，本文件只出现架构约定。
## 与 Cortex-M 移植的对应关系（内核侧零改动）
| Cortex-M              | 本移植（A-profile）                |
|-----------------------|------------------------------------|
| SVC 异常（8 位立即数）| SVC 异常（A32 立即数低 8 位同一口径）|
| PendSV 切换           | **就地切换**（无 PendSV 可用）      |
| SysTick 节拍          | ARMv7 通用定时器 CNTP（PPI 29/30）  |
| 硬件自动压栈异常帧    | SRSDB + stmia 手写 72 字节帧        |
| PRIMASK               | CPSR.I（cpsid i / cpsie i）         |
| IPSR != 0 判在中断里  | 软件计数 s_in_trap                  |
## 为什么没有「挂起切换」
ARMv7-A 没有 PendSV：异常向量是固定的 8 条，没有可编程优先级的
软件异常（GIC 的 SGI 是核间/等级中断，拿它做单核切换会让「谁
打断谁」不可判定）。于是与 LoongArch64 同一套拆分：任务上下文里
就地构造帧并 rfeia；异常里只置 s_switch_pending，由 a7_trap_c()
出口结算。两条路径共用同一种 72 字节帧。
## GIC 只用 group0（实测结论，不是偏好）
QEMU 的 A7MPCore 模型 `GICD_TYPER.bit10 = 1`（有安全扩展），但
**group1 中断不投递**：pending 位竖着、GICC_IAR/HPPIR 回 1022
（GICv2 里 1022 = 该中断所属组在本接口上不投递）。同一根线改成
group0 之后立刻正常（实测 IAR=0x1d、spurious=0）。真硅上 group0
走 nFIQ，所以 `_fiq` 与 `_irq` 接的是同一段入口；两种载体对上层
完全一致。这条实测记录同步写在
docs/QEMU模拟器移植与验证.md §15.3。
## 定时器用 CNTP（PPI 29/30）
ARMv7 的 CP15 `CNTP_*` 按 SCR.NS 分组：复位后 SCR.NS=0，CP15
操作的是「安全态物理定时器」，中断号是 **PPI 29**；非安全态
（Linux 在 NS 世界）看到的是 **PPI 30**。本 port 两条都使能、
分发器两条都认，并在 irq_init 里打印实际投递号（可证伪）。
## 已知识别不了的边界
1) **User 模式已支持，但只有「特权级」这一层隔离**：
- 帧里有用户 sp 槽（字 13），每次恢复前由 A7_EXIT 装上 r13_usr；
- 首入只改帧（字 13 = 帧基址、CPSR 模式位 = User），
降权动作完全走 A7_EXIT 的同一条分支（见 a7_first_entry_fixup）；
- 内核帧压在任务栈顶，用户 sp 从帧基址往下长；两者**共用
同一个生长区** —— 用户代码向上越界就能压到内核帧，
这条要靠 MMU 页权限才堵得住，登记为欠账；
- 默认关（板级 ARKRTOS_USE_PRIV=0）：打开它是为了让 ELF/App
能以用户身份起跑，不是默认行为；
2) 没有 VFP/NEON 现场保存（板级 ARKRTOS_USE_FPU=0）；
3) MMU **已打开**（SCTLR.M=1，4096 条 1 MiB 恒等映射段），但段表
是唯一一张：所有段 AP = 0x0C00（PL1 与 PL0 都可读写）⇒ 用户任务
能访问全部物理内存。按任务页表未做，这一条与上面「共用生长区」
是同一个缺口的两面；
4) 未定义/中止默认致命：打印现场后 wfi，不假装能恢复。
唯一的例外是 ARKRTOS_USE_A7_USER_FAULT == 1：当故障帧的 CPSR
模式位是 User、且当前任务在任务表里标注为 is_priv == 0 时，
判为「用户任务自己踩雷」，打印现场后**复用**内核既有的
arkrtos_cpu_fault_handler() 重启该任务（重建初始帧、任务号不变）；
内核上下文的故障仍一律致命（内核 bug 被悄悄重启比停机更危险）。
详见 a7_user_fault_recover()。
`@author xw`

### `static void a7_trap_stack_pool_init(void) {`

```c
static void a7_trap_stack_pool_init(void) {
```

**池子整体填图案（水位线基线）**
只在初始化调用一次；之后任何写入都会破坏图案，从而留下水位线。

### `static void a7_trap_stack_select(int32 tid) {`

```c
static void a7_trap_stack_select(int32 tid) {
```

**把异常 C 段栈切到 tid 对应的那一块（0 / 越界 = idle 块）**
- `tid`：即将恢复的任务号（arkrtos_current_task_id 的口径，0 = idle）
只在两条出口调用，且调用时**已经不在**目标任务的异常栈上：
正要返回它，或被切到它。因此不需要任何重入保护。

### `uint32 arkrtos_port_trap_stack_base(int32 tid) {`

```c
uint32 arkrtos_port_trap_stack_base(int32 tid) {
```

**该任务的异常栈顶地址（0 / 越界 = idle 块的栈顶）**
用于门禁证明「每个任务用的是不同的物理栈」，不参与调度。

### `uint32 arkrtos_port_trap_stack_watermark(int32 tid) {`

```c
uint32 arkrtos_port_trap_stack_watermark(int32 tid) {
```

**该任务异常栈的历史最深用量（字节；0 = 从没用过）**
从池底往上找第一处非图案字：它以下的字数就是最深用量。容量不足
时返回值会顶到 A7_TRAP_STACK_WORDS*4，门禁据此判红。

### `uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {
```

**本次异常是否是 Linux ABI 系统调用，是则返回 Linux 系统调用号**
分界与 LoongArch64 同一口径：Ark 自己的服务号写在 SVC 的立即数
低 8 位（非 0），Linux 用 `svc 0` 并把号放进 r7。所以「立即数为 0」
就是 Linux 侧，两边不会撞号。

### `unsigned long arkrtos_port_svc_frame_reserve(void *p_exc_ctx, uint32 b`

```c
unsigned long arkrtos_port_svc_frame_reserve(void *p_exc_ctx, uint32 bytes) {
```

**在**用户栈**上给信号帧找一块地方**
基准是帧里保存的用户 sp，不是内核 sp，也不是 trap 帧基址：
A7 的异常 C 段在独立 trap 栈上跑，trap 帧留在任务栈（PL1 独占）；
User 任务在 MMU 按任务页表档下更有一页自己的栈。信号帧是铺给
**用户态处理函数**用的，必须落在用户能读写的那一页里。
下界：登记了用户页就取该页页首（用户越不出去）；没有页（本档未开
按任务 MMU）时退回任务栈底 —— 那种情况下用户栈与内核帧共用一个
生长区（见文件头边界 1），页边界不存在。

### `int32 arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry`

```c
int32 arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry, unsigned long sp, unsigned long tp) {
```

**把当前任务的 trap 帧改写成「新镜像的第一条指令」（execve 落地）**
改完之后 A7_EXIT 直接按帧恢复：PC = entry、CPSR = User|ARM、
用户 sp = sp，中间不再回到旧镜像。通用寄存器一律清零（Linux 在
execve 之后不保留任何寄存器），r7 也清零 —— 它现在是系统调用号
槽，不清的话新镜像的第一条系统调用之前读到的是旧号。
写代码之后必须 DSB + ICIALLU + ISB：execve 是**就地覆盖**，
那些地址的旧指令可能还在 I-cache 里（当前 a7_mmu_init 没开
I-cache，但这条路径不能依赖「碰巧没开」）。

### `static uint32 *a7_first_entry_fixup(uint32 *p_next, int32 tid) {`

```c
static uint32 *a7_first_entry_fixup(uint32 *p_next, int32 tid) {
```

**首入改写：把一个「还没跑过」的任务帧改成该跑的样子**
- `p_next`：即将恢复的帧
- `tid`：这条帧属于哪个任务（>0）；装载器可能给它交接了用户 sp
**返回**：同一个帧指针（就地改写）
stack_init() 造的帧在保留字里带着 A7_BOOT_MAGIC，表示「这个任务
一次都没跑过」。此刻若它应当跑用户态，就**只改帧本身**：把字 13
写成用户栈顶、CPSR 模式位写成 User。r13_usr 是 CPU bank，C 写不了；
但不需要写 —— A7_EXIT 的 User 分支本来就会用字 13 去装 r13_usr，
与「用户任务从 SVC 返回」走的是同一条宏。
魔数一律清掉（内核任务也清），否则任务被切走再切回来会被再改一次。
**两条出口路径必须共用本函数**：任务上下文就地切换（a7_switch_inline）
与异常出口结算（a7_trap_c）都可能「第一次」把某个任务切上 CPU。
只在前者改写、后者漏掉的话，一个经 trap 出口首调的 User 任务会以
SVC 特权身份从 entry 起跑 —— 特权级形同虚设（2026-11-29 修）。
为什么早期版本用 a7_user_bootstrap（SVC 帧 + `movs pc, lr` 降权），
现在改成帧内直接描述（2026-11-29 修）：bootstrap 隐含一个约定
——「进入时 sp 必须正好是帧基址 + 72」。故障回收路径里帧由
stack_init() 就地重建，这条约定一旦不成立，bootstrap 的
`sub ip, sp, #72` 就把 r13_usr 装成垃圾（实测 0），任务以 user 态
从 entry 起跑、第一次 push 就写 0xFFFFFFF8 数据中止，然后无限重启。
改成「帧里写死用户栈顶」后，恢复路径不再依赖任何寄存器约定。

### `static void a7_fp_switch(int32 prev, int32 next) {`

```c
static void a7_fp_switch(int32 prev, int32 next) {
```

**切换时的 FP 现场交接：存 outgoing、装 incoming**
- `prev`：切换前在跑的任务号（0 = idle）
- `next`：切换后要跑的任务号（0 = idle）
只在「真的换了任务」时动寄存器：prev == next（调度器算出下一个还是
自己）时保存再恢复是等价操作，但会白白多走 33 个字、还会把
「故障回收刚清零的槽」用故障点现场写回去，所以直接返回。
idle 没有 FP 上下文（它只 WFI），两侧都跳过。

### `uint32 *a7_switch_inline(uint32 *frame) {`

```c
uint32 *a7_switch_inline(uint32 *frame) {
```

**就地切换的 C 半段（由 arkrtos_context.S 调用）**
- `frame`：刚构造好的当前帧
**返回**：要恢复的帧；不需要切换时原样返回
与 LoongArch64 的 la_switch_inline 同一职责：问调度器「下一个
是谁」，拿到目标帧。0 = 切到 idle（内核用 0 表示空闲上下文），
这时返回原帧（idle 上下文由 enter_idle 那套栈，不在这里换）。

### `void arkrtos_port_switch_task(void) {`

```c
void arkrtos_port_switch_task(void) {
```

**请求一次任务切换**
两种落点与 LoongArch64 相同：异常里只置挂起，由 a7_trap_c()
出口结算；任务上下文里直接走汇编的就地切换路径。

### `static uint32 a7_user_fault_recover(uint32 kind, uint32 *frame, uint32`

```c
static uint32 a7_user_fault_recover(uint32 kind, uint32 *frame, uint32 **pp_new) {
```

**用户任务故障判定与回收**
- `kind`：A7_TRAP_UNDEF / A7_TRAP_PABT / A7_TRAP_DABT
- `frame`：故障帧
- `pp_new`：输出：要恢复的新帧（成功时写；调用方据此替换返回值）
**返回**：1 = 已回收（不要停机，用 *pp_new 返回）；0 = 不是用户任务故障
（调用方走致命路径）
回收动作**复用内核既有的 arkrtos_cpu_fault_handler()**，不自己拼
一套「摘就绪 + 重建帧 + 选下一个」：那条链已经带了 App 连续故障
上限（arkrtos_loader_on_fault）、资源回收、优先级复位，并且它是
**唯一**会在故障路径里调 arkrtos_sched_activate() 的地方 —— 一并
复用它才不会出现「port 自己切一次、退出结算又切一次」的双切。
踩过的坑（2026-11-29）：早先这里直接调 arkrtos_task_recover()，
它只把切换请求挂起（s_switch_pending=1），指望 a7_trap_c 的出口
结算去落地。但故障任务往往是**当时唯一就绪的任务**，调度器算出来
「下一个还是它自己」→ arkrtos_sched_is_switching() 返回
ARKRTOS_TASK_NONE(-1) → 结算整段被跳过 → 返回的仍是那块被
stack_init() 就地重建过的内存 → 任务以 SVC 特权从 entry 起跑，
用户态形同虚设（实测 psr=0x13 二次 UNDEF 停机）。

### `unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*`

```c
unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*entry)(void)) {
```

**构造初始栈帧（与异常入口同格式的 64 字节帧）**
第一个任务从这里开始：rfeia 把 PC 装成 entry、CPSR 装成 0x13
（SVC 模式、ARM 态、IRQ/FIQ 开）。lr 装成
arkrtos_task_entry_return，任务函数真的返回时按自我结束收尸，
而不是跳到地址 0 报一条和野指针同形的取指中止。

### `__attribute__((naked)) void arkrtos_port_enter_idle(unsigned long stac`

```c
__attribute__((naked)) void arkrtos_port_enter_idle(unsigned long stack_ptr, uint32 use_priv) {
```

**把 CPU 切到空闲上下文（栈换成 idle 栈、开中断）**
A-profile 上就是「改 sp + 开中断」：之后 switch_enable() 会在
这块栈上构造第一份帧并就地切换。use_priv 参数在 A-profile 上
没有对应动作（任务恒在 SVC 模式，见文件头边界 1）。

### `void arkrtos_port_start_timer(uint32 tick_period_us) {`

```c
void arkrtos_port_start_timer(uint32 tick_period_us) {
```

**启动节拍定时器**
- `tick_period_us`：节拍周期（微秒）
CNTP 是「写 TVAL 就倒数、到 0 触发中断」的定时器（不是自动重装），
所以重装在中断里做（a7_trap_c 里先写 TVAL 再进节拍体）。
64 位乘除法在这里是必需的：62.5 MHz * 1000 us = 6.25e10 超过 32 位。

### `static void a7_fatal(uint32 kind, uint32 *frame) {`

```c
static void a7_fatal(uint32 kind, uint32 *frame) {
```

**致命异常：打印现场后停机（不做假恢复）**
- `kind`：异常种类
- `frame`：帧指针

### `static void a7_irq_dispatch(void) {`

```c
static void a7_irq_dispatch(void) {
```

**中断分发（IRQ 与 FIQ 共用）**
顺序是硬的：**先重装 TVAL 再进节拍体**。定时器是电平型中断
（ICFGR 两位清 0），不重装的话 EOI 之后立刻重新挂起，形成
「进了中断出不去」的活锁。

### `uint32 *a7_trap_c(uint32 *frame, uint32 kind) {`

```c
uint32 *a7_trap_c(uint32 *frame, uint32 kind) {
```

**统一的异常 C 入口（由 arkrtos_context.S 调用）**
- `frame`：帧指针（可能被换成另一个任务的帧）
- `kind`：异常种类（A7_TRAP_*）
**返回**：要 rfeia 恢复的帧

### `void arkrtos_port_irq_init(void) {`

```c
void arkrtos_port_irq_init(void) {
```

**中断控制器初始化（内核在任务注册之后调用）**
顺序：装向量表 → 初始化 GIC → 使能通用定时器的两条 PPI。
向量表必须在任何中断使能之前装好，否则第一条中断会落到 VBAR=0
（NOR 地址 0 上是向量表还是别的，真硅上不一定）。

### `void arkrtos_port_irq_inject(uint32 irq) {`

```c
void arkrtos_port_irq_inject(uint32 irq) {
```

**软件触发一条中断线（GICv2 SGI，见 arkrtos_hal.h 的"可选能力"）**
只接受 SGI（0..15）：PPI/SPI 在 GICv2 上不能软件触发，写 SGIR 也
不会让它们挂起。传别的号静默忽略 —— 这是「参数非法」，不是
「中断丢了」，用它的只有自检与门禁。
目标过滤位 [25:24] = 0b10（只投给发起请求的这颗核）：多核上必须写，
0b00 会广播给所有核，自检会看到两倍的次数。

## kernelsrc/port/arm/cortex-m3/arkrtos_port.c

**Ark RTOS Cortex-M3 架构适配层**
实现 arkrtos_hal.h 中声明的所有架构相关函数。
Cortex-M3 无FPU、MPU可选。
此文件仅依赖CMSIS核心头文件，不依赖任何厂商HAL库。

### `uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,`

```c
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value) {
```

**比较并交换（原子操作）**
- `p_addr`：目标地址（4 字节对齐）
- `expect`：期望值
- `new_value`：期望成立时写入的新值
**返回**：1=成功，0=当前值不是 expect（未修改）

### `uint32 arkrtos_port_cpu_id(void) {`

```c
uint32 arkrtos_port_cpu_id(void) {
```

**获取当前 CPU 编号**
**返回**：单核 MCU 固定返回 0，多核移植时返回硬件核号

### `void arkrtos_port_spin_hint(void) {`

```c
void arkrtos_port_spin_hint(void) {
```

**自旋等待提示**
> 说明：单核无总线争用，用 NOP 即可；多核可改为 __WFE() 降低功耗与争用。

### `uint32 arkrtos_port_enter_critical(void) {`

```c
uint32 arkrtos_port_enter_critical(void) {
```

**进入临界区，保存 PRIMASK 并关中断**
**返回**：进入前的中断状态

### `void arkrtos_port_exit_critical(uint32 state) {`

```c
void arkrtos_port_exit_critical(uint32 state) {
```

**退出临界区，恢复进入前的中断状态**

### `unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx) {`

```c
unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx) {
```

**读取系统调用参数（0~3，对应 R0~R3）**
Cortex-M 硬件压栈顺序为 R0,R1,R2,R3,R12,LR,PC,xPSR，
使用栈帧指针直接索引即可。

### `void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value) {`

```c
void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value) {
```

**写回系统调用返回值（R0）**

### `int32 arkrtos_port_cyccnt_init(void) {`

```c
int32 arkrtos_port_cyccnt_init(void) {
```

**使能 DWT 周期计数器（不清零：它是自由运行计数器，**
清零会让另一处正在计时的时间戳突然对不上）
**返回**：0 成功

### `uint32 arkrtos_port_get_cyccnt(void) {`

```c
uint32 arkrtos_port_get_cyccnt(void) {
```

**读 DWT 周期计数器 (自然回绕)**
**返回**：当前周期计数

## kernelsrc/port/arm/cortex-m4/arkrtos_port.c

**Ark RTOS Cortex-M4 移植层实现**
实现 arkrtos_hal.h 中声明的所有硬件抽象接口，包括：
CPU 控制、中断开关、寄存器访问、任务栈帧初始化、
系统时钟与微秒延时、MPU 配置等。

### `uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,`

```c
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value) {
```

**比较并交换（原子操作）**
- `p_addr`：目标地址（4 字节对齐）
- `expect`：期望值
- `new_value`：期望成立时写入的新值
**返回**：1=成功，0=当前值不是 expect（未修改）

### `uint32 arkrtos_port_cpu_id(void) {`

```c
uint32 arkrtos_port_cpu_id(void) {
```

**获取当前 CPU 编号**
**返回**：单核 MCU 固定返回 0，多核移植时返回硬件核号

### `void arkrtos_port_spin_hint(void) {`

```c
void arkrtos_port_spin_hint(void) {
```

**自旋等待提示**
> 说明：单核无总线争用，用 NOP 即可；多核可改为 __WFE() 降低功耗与争用。

### `uint32 arkrtos_port_enter_critical(void) {`

```c
uint32 arkrtos_port_enter_critical(void) {
```

**进入临界区，保存 PRIMASK 并关中断**
**返回**：进入前的中断状态

### `void arkrtos_port_exit_critical(uint32 state) {`

```c
void arkrtos_port_exit_critical(uint32 state) {
```

**退出临界区，恢复进入前的中断状态**

### `unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx) {`

```c
unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx) {
```

**读取系统调用参数（0~3，对应 R0~R3）**
Cortex-M 硬件压栈顺序为 R0,R1,R2,R3,R12,LR,PC,xPSR，
使用栈帧指针直接索引即可。

### `void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value) {`

```c
void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value) {
```

**写回系统调用返回值（R0）**

### `int32 arkrtos_port_cyccnt_init(void) {`

```c
int32 arkrtos_port_cyccnt_init(void) {
```

**使能 DWT 周期计数器（不清零：它是自由运行计数器，**
清零会让另一处正在计时的时间戳突然对不上）
**返回**：0 成功

### `uint32 arkrtos_port_get_cyccnt(void) {`

```c
uint32 arkrtos_port_get_cyccnt(void) {
```

**读 DWT 周期计数器 (自然回绕)**
**返回**：当前周期计数

## kernelsrc/port/arm/cortex-m7/arkrtos_port.c

**Ark RTOS Cortex-M7 移植层实现**
实现 arkrtos_hal.h 中声明的所有硬件抽象接口，包括：
CPU 控制、中断开关、寄存器访问、任务栈帧初始化、
系统时钟与微秒延时、MPU 配置等。

### `uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,`

```c
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value) {
```

**比较并交换（原子操作）**
- `p_addr`：目标地址（4 字节对齐）
- `expect`：期望值
- `new_value`：期望成立时写入的新值
**返回**：1=成功，0=当前值不是 expect（未修改）

### `uint32 arkrtos_port_cpu_id(void) {`

```c
uint32 arkrtos_port_cpu_id(void) {
```

**获取当前 CPU 编号**
**返回**：单核 MCU 固定返回 0，多核移植时返回硬件核号

### `void arkrtos_port_spin_hint(void) {`

```c
void arkrtos_port_spin_hint(void) {
```

**自旋等待提示**
> 说明：单核无总线争用，用 NOP 即可；多核可改为 __WFE() 降低功耗与争用。

### `uint32 arkrtos_port_enter_critical(void) {`

```c
uint32 arkrtos_port_enter_critical(void) {
```

**进入临界区，保存 PRIMASK 并关中断**
**返回**：进入前的中断状态

### `void arkrtos_port_exit_critical(uint32 state) {`

```c
void arkrtos_port_exit_critical(uint32 state) {
```

**退出临界区，恢复进入前的中断状态**

### `unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx) {`

```c
unsigned long arkrtos_port_svc_get_arg(void *p_exc_ctx, uint32 idx) {
```

**读取系统调用参数（0~3，对应 R0~R3）**
Cortex-M 硬件压栈顺序为 R0,R1,R2,R3,R12,LR,PC,xPSR，
使用栈帧指针直接索引即可。

### `void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value) {`

```c
void arkrtos_port_svc_set_ret(void *p_exc_ctx, unsigned long value) {
```

**写回系统调用返回值（R0）**

### `int32 arkrtos_port_cyccnt_init(void) {`

```c
int32 arkrtos_port_cyccnt_init(void) {
```

**使能 DWT 周期计数器（不清零：它是自由运行计数器，**
清零会让另一处正在计时的时间戳突然对不上）
**返回**：0 成功

### `uint32 arkrtos_port_get_cyccnt(void) {`

```c
uint32 arkrtos_port_get_cyccnt(void) {
```

**读 DWT 周期计数器 (自然回绕)**
**返回**：当前周期计数

## kernelsrc/port/loongarch/la32/arkrtos_port.c

**Ark RTOS LoongArch32 移植层实现**
实现 arkrtos_hal.h 声明的全部硬件抽象接口。与 la64 版逐函数对应，
必须不同的只有两处：**帧槽 4 字节（帧 128 字节）**、以及
**`rdtime` 在 LA32 上按寄存器对返回**。

### `static uint32 la_rdtime(void) {`

```c
static uint32 la_rdtime(void) {
```

**读稳定计数器低 32 位**
LA32 的 `rdtime.d rd, rj` 是**寄存器对**形式：低 32 位写 rd、
高 32 位写 rj。这里只取低半部（HAL 的计数器就是 32 位），高半部
写进一个临时寄存器后丢弃。
> 说明：不能用 `rdtime.w`：本工具链的 binutils 在 la32 上不认这条助记符
（实测 `rdtime.w` / `rdtimeh.w` 均报 "no match insn"），而 `.d` 形式
会被接受——这也是本文件里唯一一处看起来像 64 位、实际合法的指令。

### `static uint32 la_us_to_counts(uint32 us) {`

```c
static uint32 la_us_to_counts(uint32 us) {
```

**微秒 -> 定时器计数**
> 说明：定时器时钟是 25 MHz 的整数倍关系，按「先约分再相乘」拆开避免
64 位乘除；与 RISC-V 版同一写法（那边是因为工具链没有对应 libgcc）。

### `uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,`

```c
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value) {
```

**比较并交换（LL/SC 实现）**
LoongArch 的 `ll.w` / `sc.w` 是真原子指令。单核下关中断也算
正确，但这套写法在 SMP 上同样成立，将来换多核不用重写。
> 说明：用 `.w` 而不是 `.d` 与内核的 uint32 宽度严格对应：内核的原子量
是 32 位，用 64 位原子会读写到相邻字段。

### `uint32 arkrtos_port_syscall_num(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_syscall_num(void *p_exc_ctx) {
```

**从异常帧里取系统调用号**
LoongArch 的 `syscall code` 把号码编在指令里（15 位），所以这里
从「指令字」解出来，而不是从某个寄存器槽读。
**注意**: la_trap_c() 在调 SVC_Server() 之前已经把帧里的 ERA 加了 4
（syscall 指令占 4 字节），所以此刻 ERA 指向下一条指令，被调用的
syscall 在 ERA - 4 处。两条路径（谁先谁后）在文件头注释里写死，
改动时两处必须同时改。
解出的指令若不是 syscall 形式，返回 0xFFFFFFFF：调用方会落到
default 分支拒绝这次服务，而不是拿一个看似合法的号去执行。

### `uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {
```

**LA32 没有 Linux ABI 的载体**
Linux/LoongArch 只有 64 位；LA32 上不存在可供兼容的 Linux 用户
态 ABI，因此返回「不是 Linux 调用」，由 Ark 自己的号表继续处理。
这里不猜一个号，也不假装支持。

### `uint32 arkrtos_port_enter_critical(void) {`

```c
uint32 arkrtos_port_enter_critical(void) {
```

**进入临界区，返回进入前的 CRMD**
与 RISC-V 版「一次读改写」同一口径：先 csrrd 读旧值，再
csrxchg 清 IE。csrxchg 的 rd 同时是新值来源，不能一次搞定两者，
所以这里是两条指令 —— 它们之间若来中断也不改变语义：临界区
的调用方随后会发现自己拿到的 state 里 IE=1，退出时会重新打开。

### `void arkrtos_port_switch_task(void) {`

```c
void arkrtos_port_switch_task(void) {
```

**请求一次任务切换**
两种落点：
- 在异常处理程序里调用：只置 s_switch_pending，由 la_trap_c()
的出口结算（等价于 RISC-V 那次软中断，但不需要真的再进一次
trap）——绝不能在 trap 里就地 ertn 换栈，那会把异常处理程序
自己丢掉；
- 在任务上下文里调用：交给汇编的就地切换路径，构造同格式帧后
ertn（见 arkrtos_context.S）。
门闩未打开时两种落点都退化为「什么都不做」。

### `unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*`

```c
unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*entry)(void)) {
```

**构造任务初始 trap 帧**
- `stack_top`：栈顶（高地址）
- `entry`：任务入口
**返回**：帧指针（存入 task->stack_ptr）
帧格式与 arkrtos_context.S 完全一致。任务第一次被恢复时会走
「eentry 的恢复半段」：ERA←entry、PRMD←LA_PRMD_INIT（PIE=1、
PPLV=0，值为 0x4）、
sp←stack_top，然后 ertn 跳进任务，此时 CRMD.IE 已经打开。
ra 置 0：任务函数返回就等于跳到 0 取指，会立刻进致命异常，
与 Cortex-M 版（LR=0）同一处理口径。

### `void arkrtos_port_start_timer(uint32 tick_period_us) {`

```c
void arkrtos_port_start_timer(uint32 tick_period_us) {
```

**启动节拍定时器**
- `tick_period_us`：节拍周期（微秒）
TCFG 是自动重装的周期定时器（Periodic 位），硬件负这个责，
异常处理里只需要清 TICLR 并调内核节拍处理。
定时器中断的使能位（ECFG.LIE[11]）也在这里才放行 —— 与 RISC-V
版同一顺序：irq_init() 只开全局中断，节拍在调度数据结构就绪后
才允许进来。

### `la_frame_word *la_switch_inline(la_frame_word *frame) {`

```c
la_frame_word *la_switch_inline(la_frame_word *frame) {
```

**就地切换的 C 半段（由 arkrtos_context.S 的立即切换路径调用）**
- `frame`：刚构造好的当前帧
**返回**：要恢复的帧；不需要切换时原样返回

### `la_frame_word *la_trap_c(la_frame_word *frame) {`

```c
la_frame_word *la_trap_c(la_frame_word *frame) {
```

**异常帧的统一 C 入口**
- `frame`：当前上下文保存的帧指针（eentry 里由 s0 传入）
**返回**：要恢复的帧指针：发生任务切换时换成另一个任务的帧，否则原样返回
三条路径：
- 中断（Ecode = 0）：本移植只用定时器（IS bit11），清 TICLR 后
交给内核节拍处理；
- syscall（Ecode = 0xB = SYS）：ERA += 4 后进 SVC_Server；
- 其余 Ecode 一律按致命异常处理（报 Ecode/ESTAT/ERA 后停机，
不做假恢复）。
出口处结算 s_switch_pending：这是「没有软中断」的补偿点。

### `ARKRTOS_WEAK void arkrtos_port_irq_init(void) {`

```c
ARKRTOS_WEAK void arkrtos_port_irq_init(void) {
```

**安装异常入口并打开全局中断**
三件事：
1) EENTRY = eentry（异常入口只有这一个，Ecode 全在 ESTAT 里）；
2) 清 TICLR，避免复位值留下挂起位；
3) CRMD.IE = 1 —— 相当于 Cortex-M 复位后 PRIMASK 为 0。
定时器中断使能（ECFG.LIE[11]）**不**在这里开：那时内核的调度
数据结构还没初始化，节拍在 trap 里改调度状态是不安全的。

## kernelsrc/port/loongarch/la64/arkrtos_port.c

**把一个地址空间装进 App 窗口**
- `space`：空间号（0 .. 板级 ARKRTOS_PAGING_APPS_MAX-1）
**返回**：0 = 已是该空间或切换成功；-1 = 空间号越界
只换 App 窗口那一条 PS=20 条目。调用方（调度器切到某个 App）

### `#include "arkrtos_hal.h" #include "arkrtos_task.h" #include "arkrtos_f`

```c
#include "arkrtos_hal.h" #include "arkrtos_task.h" #include "arkrtos_fault.h" #if (ARKRTOS_USE_LINUX_ABI == 1) #include "arkrtos_linux_abi.h"   /* rseq_cs 的中止点（见 la_trap_c 出口） */ #endif
```

**Ark RTOS LoongArch64 移植层实现**
实现 arkrtos_hal.h 声明的全部硬件抽象接口。目标平台是 QEMU 的
`virt` 机器（单核、PLV0、无页表），但本文件里只有 CSR 编号、
定时器与 UART 的常量是平台相关的，其余都是 LoongArch 架构本身
的约定，换到真实的 LA64 芯片时只需要改板级头。
## 与 Cortex-M / RISC-V 移植的对应关系
| Cortex-M              | RISC-V                  | 本移植                       |
|-----------------------|-------------------------|------------------------------|
| SVC 异常              | `ecall`（号经 a7）      | `syscall code`（号在指令里） |
| PendSV 切换           | CLINT 软件中断          | **就地切换**（无软中断可用） |
| SysTick 节拍          | CLINT 机器定时器        | TCFG/TICLR 定时器            |
| 硬件自动压栈异常帧    | trap_entry 手写 144 字节| eentry 手写 256 字节帧       |
| PRIMASK               | mstatus.MIE             | CRMD.IE                      |
| IPSR != 0 判在中断里  | 软件计数 s_in_trap      | 软件计数 s_in_trap           |
## 为什么没有「挂起切换」
LoongArch 的 CSR.IPI 只向**其他核**发中断：单核上 `csrwr` 自触发
实测不产生任何中断（docs 里有探针记录），所以没有 RISC-V 中
MSIP/PendSV 那样的「置挂起位、异常返回后再进一次 trap」的机制。
于是切换分成两种落点，共用同一种 256 字节帧：
- **任务上下文调用**（arkrtos_port_switch_task）：直接在调用者栈上
构造同格式帧并 ertn，见 arkrtos_context.S 的
`arkrtos_port_switch_task`。此时若在异常内部则只置
`s_switch_pending`，由异常出口结算。
- **异常内部调用**（节拍 / SVC 处理程序里）：置 `s_switch_pending`，
la_trap_c() 在返回前调一次 arkrtos_sched_is_switching() /
activate()，等价于 RISC-V 那次「异常返回后立刻进的软中断」。
## 已经知道的边界（不得当成「已有隔离」对外表述）
1) **PLV3 用户态隔离已打开**（ARKRTOS_USE_PRIV=1）：内核低 20 MB
（RAM 16 MB 档；RAM 8 MB 档仍是 16 MB）、
内核 UART 都是 PLV0 页，App 只拿到一页 2 MB（PLV3）加一页 UART
别名。App 碰内核页 = PPI(7)、碰未映射地址 = 重填异常(1/2/3)、
执行 CSR = IPE(14)，三条都走内核的故障恢复而不是停机。
**没有做的**：没有软件页表（TLB 条目是启动时写死的静态映射，
没有按需换页、没有 swap）、App 页是整页 RWX（不做 W^X）、
App 的 sp 由 App 自己决定 —— 它若指向内核页，trap 帧就会按它
给的位置写；
2) 普通异常（eentry）与被中断的任务共用同一个栈（没有独立 handler
栈）；只有 TLB 重填这条入口用静态故障栈（la_refill_stack），
因为重填可能是「被打断的 sp 本身就是坏的」引起的；
3) trap 不可嵌套：进异常时 CRMD.IE 已被硬件清零，处理程序全程关中断；
4) `syscall` 之后 ERA 由本层加 4（硬件不会自己前进，不加上就是死循环）；
5) **64 位指针、32 位内核**：内核的地址字段是 uint32，本 port 在两处
（sched_activate 的帧指针、任务栈指针）显式截断到 32 位再回填。
QEMU virt 的 RAM 全在低 4 GB 内，所以截断不丢信息；换到高地址
布局的机器上必须先改内核的地址宽度，不能靠这个 port。
`@author xw`

### `static uint32 la_us_to_counts(uint32 us) {`

```c
static uint32 la_us_to_counts(uint32 us) {
```

**微秒 -> 定时器计数**
> 说明：定时器时钟是 25 MHz 的整数倍关系，按「先约分再相乘」拆开避免
64 位乘除；与 RISC-V 版同一写法（那边是因为工具链没有对应 libgcc）。

### `uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,`

```c
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value) {
```

**比较并交换（LL/SC 实现）**
LoongArch 的 `ll.w` / `sc.w` 是真原子指令。单核下关中断也算
正确，但这套写法在 SMP 上同样成立，将来换多核不用重写。
> 说明：用 `.w` 而不是 `.d` 与内核的 uint32 宽度严格对应：内核的原子量
是 32 位，用 64 位原子会读写到相邻字段。

### `static void la_ipi_clear_pending(void) {`

```c
static void la_ipi_clear_pending(void) {
```

**清本核挂起的 IPI（读 STATUS 0x1000 → 写 CLEAR 0x100C）**
> 说明：写 1 的位被清。不清的话 ertn 回去立刻再进一次，变成中断风暴。
这段序列原来只存在于「调度分核」那一档的次核路径里；R1 把主核
也接上了 IPI 入口，两处因此共用这一份（次核汇编路径仍在汇编里
自己清，那是它进 C 之前必须做的事）。

### `static void la_tlb_fill(unsigned long vaddr, uint32 ps, uint32 index, `

```c
static void la_tlb_fill(unsigned long vaddr, uint32 ps, uint32 index, unsigned long lo0, unsigned long lo1) {
```

**填一条 TLB 条目**
- `vaddr`：虚拟地址基址（必须按 2^(ps+1) 对齐）
- `ps`：页大小指数（12 = 4 KB，22 = 4 MB）
- `lo0`：偶页 TLBELO（映射 vaddr）
- `lo1`：奇页 TLBELO（映射 vaddr + 2^ps）
走 `tlbfill` 而不是自己算索引：QEMU 的 tlbfill 按 PS 自动选表 ——
PS == STLBPS(12) 进 STLB（8 路 × 256 组），PS != 12 进 MTLB
（绝对索引 2048..2111）。而**查找**时 STLB 的每一路都按
stlb_ps(12) 去比 VPPN，所以大页条目一旦被塞进 STLB 就永远匹配
不上（症状是「地址明明有映射却一直报重填」）。tlbfill 替你
选了正确的表，这是用它而不是手工写索引的唯一理由。

### `static void la_tlb_write(unsigned long vaddr, uint32 ps, uint32 index,`

```c
static void la_tlb_write(unsigned long vaddr, uint32 ps, uint32 index, unsigned long lo0, unsigned long lo1) {
```

**确定性写一条 TLB 条目（不经过 tlbfill 的随机选路）**
- `vaddr`：虚拟地址基址
- `ps`：页大小指数
- `index`：绝对条目号（STLB 用 way*256+组，MTLB 用 2048 起）
`tlbfill` 在 PS == STLBPS 时会替调用方随机挑一路，好处是不用
知道 STLB 的索引布局，坏处是运行期反复调用会**随机顶掉同组里
已有的条目**（内核 UART 与动态页恰好同组时就踩到过：登记完一条
动态映射，紧接着控制台第一次打印就 KERNEL refill）。
运行期登记不能用那种「碰运气」的写法，所以这里直接 `tlbwr`，
索引由调用方算好。
4 KB 页刻意写进 **MTLB**（2048 起的绝对条目）而不是 STLB：
MTLB 是确定索引、查找时按条目自己的 PS 比 VPPN，不会和内核那几条
静态 4 KB 条目抢同一组的 8 路，也不需要知道 STLB 的 way 布局。
代价是 MTLB 只有 64 条，所以动态表的上限由它决定（见 LA_PG_DYN_PAIRS）。

### `static uint32 la_tlb_read_at(uint32 index, unsigned long *ehi, unsigne`

```c
static uint32 la_tlb_read_at(uint32 index, unsigned long *ehi, unsigned long *lo0, unsigned long *lo1) {
```

**按**绝对条目号**读回一条 TLB 条目（自证用）**
- `index`：绝对条目号，编码与 la_tlb_write() 相同（STLB: way*256+组、
MTLB: 2048 起）
- `ehi`：TLBELHI.VPPN（写入时给的那个 VA 基址）
- `lo0`：偶页 TLBELO
- `lo1`：奇页 TLBELO
**返回**：1 = 条目有效（TLBIDX.NE == 0）；0 = 条目无效
**为什么不用 tlbsrch**：本载体的 QEMU 9.x 上 `tlbsrch` 不可靠 ——
MTLB 条目按 VA 查找一律报未命中（`tlbrd` 也读成 invalid：见
[T] idx=2048/2059 全 0x800008xx），STLB 条目同样会报 miss，而
同一条窗口条目用**按索引**的 `tlbrd` 读得出来、内容逐位正确。
拿 tlbsrch 当映射自证会得到稳定的假阴性（activate 曾因此恒
返回 -2、install_space_window 恒 -5）。这里改成「按索引读回刚
写下去的那一条」，验证的正是 install 做的事：条目在、内容与
期望逐位相同。真机上两种读法都成立，所以这条改动不是降级。

### `static unsigned long la_asid_get(void) {`

```c
static unsigned long la_asid_get(void) {
```

**读 CSR.ASID（10 位，本 port 只用到 1..ARKRTOS_PAGING_APPS_MAX）**

### `static unsigned long la_asid_swap(unsigned long asid) {`

```c
static unsigned long la_asid_swap(unsigned long asid) {
```

**换 CSR.ASID，返回换之前的值**
- `asid`：目标 ASID（只取低 10 位）
`csrwr` 把旧值写回同一个寄存器，所以一次指令就够 —— 切换路径上
每一次多余的 CSR 访问都是白花钱。

### `static void la_tlb_fill_refill(unsigned long vaddr, unsigned long lo0,`

```c
static void la_tlb_fill_refill(unsigned long vaddr, unsigned long lo0, unsigned long lo1) {
```

**在 TLB 重填上下文里装一条 4 KB 对（只能在 refill 入口里用）**
- `vaddr`：页对基址（8 KB 对齐）
- `lo0`：偶页 TLBELO、lo1 奇页 TLBELO
**为什么不能在这里用 la_tlb_write()**：重填异常里 TLBRERA.ISTLBR=1，
此刻 `tlbwr` 与 `tlbfill` 取的都不是 TLBEHI/TLBELO0/TLBELO1，而是
TLBR* 那一组镜像 CSR。实测（QEMU 9.2.3）：重填处理里写 TLBEHI 再
`tlbwr`，条目按硬件填的 TLBREHI（= 出错地址的 VPPN）落进去、
TLBELO 取 TLBRELO0/1 的旧值 ⇒ V=0，于是**下一次访问变成
TLBRET_INVALID 走 eentry 的 PIS**（不是重填，因为 tlbfill 只对
"查不到"置 ISTLBR），直接撞上「PLV0 致命异常」停机。
正确形态就是硬件重填处理惯用的那一套：写 TLBREHI/TLBRELO0/
TLBRELO1 再 `tlbfill`。TLBREHI 的 PS 字段在 [5:0]，VPPN 从 bit13
起 ⇒ 页基址直接或上 12 就是完整值。
索引由 tlbfill 按 VA 自己算（PS==STLBPS 时进 STLB，way 0..7 由
硬件随机挑）：窗口里每个 8 KB 对占一个 STLB 组、一组 8 路只用 1
路，所以随便落哪一路都不会与别的对撞。

### `#if ((ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PRIV == 1) && \ (`

```c
#if ((ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_PRIV == 1) && \ (ARKRTOS_USE_PAGING == 1))
```

**建立静态映射并打开分页**
必须在开中断之前调用（节拍一进来就要过 TLB），也必须在
所有任务注册之后调用不需要 —— 帧内容与映射方式无关，
帧所在的地址在 DA 模式下写和分页模式下写是同一块内存。

### `static void la_mmu_fill_static(void) {`

```c
static void la_mmu_fill_static(void) {
```

**铺本核的静态映射条目（不含「打开 PG」这一步）**
R2 把 la_mmu_init() 拆成「铺条目」与「开 PG」两半，因为次核需要
前者的一种**不同来源**：它不重跑这一趟，而是重放引导核留下的
静态条目快照（见 arkrtos_port_paging_enable_secondary）。拆开
之后「开 PG」那一刻做什么也就只有一处实现。
> 说明：本函数只由引导核调用一次（开中断之前）。次核**不**调它。

### `static void la_mmu_enable_paging(void) {`

```c
static void la_mmu_enable_paging(void) {
```

**打开本核的分页：先关 DA 再开 PG**
两件事必须一起做：只开 PG 不关 DA，取指仍走直译；只关 DA 不开 PG，
下一条取指就没有地址翻译。开完之后 `ibar 0` 让流水线里的旧取指
全部作废。
> 说明：次核走的是同一个函数（见 arkrtos_port_paging_enable_secondary）：
「怎么开 PG」只有一处实现，免得两边口径分叉。

### `static uint32 la_pg_identity_ok(unsigned long va, uint32 ppn, uint32 p`

```c
static uint32 la_pg_identity_ok(unsigned long va, uint32 ppn, uint32 ps) {
```

**判断读回的条目是否把 va 恒等映射（自证用）**
- `va`：查询用的虚拟地址
- `ppn`：arkrtos_port_paging_lookup() 读回的 PPN
- `ps`：同一个 lookup 读回的页指数
**返回**：1 = 是恒等映射；0 = 不是（或页指数不可信）
两条容易读错的口径：
1) **PPN 是页基址**，不是 va —— 拿 `va & ~0xFFF` 去比在 PS=22 的
大页上必然假失败（首轮实测就是这么错的，on=0 rc=-3）；
2) lookup() 只读 **TLBELO0（偶页）**。一条条目管一对页：偶页映射
[base, base+2^ps)、奇页映射 [base+2^ps, base+2^(ps+1))。所以
va 落在奇页时要给 PPN 加上一个页大小再比 —— 内核 .bss 有
4.9 MB，跨过了 4 MB 边界，正好落在奇页里（实测第二错）。

### `int32 arkrtos_port_paging_enable_secondary(void) {`

```c
int32 arkrtos_port_paging_enable_secondary(void) {
```

**让**当前核**（次核）打开分页：按静态快照重放条目，再置 CRMD.PG**
**返回**：0  = 已打开，且读回一条恒等映射自证通过
-1 = 没有可重放的条目（引导核还没铺 / 快照没开）
-2 = 快照溢出（条目数超过 LA_PG_SNAP_MAX），不许带着缺条目的映射开 PG
-3 = PG 已置位，但读回的翻译不是恒等映射（「开了但映射不对」）
顺序是有讲究的：
1) 先写本核的 ASID / STLBPS 并清 TLB —— 这两条是**每核 CSR**，
引导核写的那份在这里不存在（QEMU 上 STLBPS 复位值是 0，不写
就有一个只在 QEMU 上现形的坑，见 la_mmu_init 的注释）；
2) 重放条目用 la_tlb_write（tlbwr + 确定的绝对索引），不用
tlbfill：后者的路号是随机的，次核不该靠运气和引导核撞同一组；
3) 换掉 TLBRENTRY —— 次核必须用自己的静态故障栈，两核同时重填
时共用一份帧会互相踩掉对方保存的 GPR；
4) 打开 PG；
5) **读回自证**：拿一个必然恒等映射的内核地址做 tlbsrch，
对不上就返回 -3。这一步不能省 —— 「CRMD.PG 打开了但翻译到了
别处」与「没打开」在串口上长得一样，只有读回能把它们分开。
> 说明：调用者必须在**中断还没打开**的时候调（写 CSR 与重放条目之间不能被
节拍打断），本 port 的次核入口满足这一点。

### `static void la_frame_priv_auto(la_frame_word *f, uint32 want_user) {`

```c
static void la_frame_priv_auto(la_frame_word *f, uint32 want_user) {
```

**定一帧的恢复特权级：**意图**（该不该是用户任务）与**地址**取交集**
- `f`：即将被 ertn 恢复的帧
- `want_user`：1 = 调度器说这是用户任务；0 = 内核任务
只改 PRMD.PPLV（低 2 位），PIE/PWE 原样保留：ertn 按
PRMD.PPLV 写 CRMD.PLV、按 PRMD.PIE 写 CRMD.IE，所以「回到
PLV3 且开中断」= PPLV=3 + PIE=1 = 0x7。
为什么不能只看 want_user：一个用户任务**卡在系统调用里**被换下时，
它的帧是从内核态存下来的（ERA 落在内核镜像里），这时写 PLV3 会让
它以内核身份在 PLV3 上继续取指 —— 下一条指令就是取指越权（PPI），
而 PPI 不写 ERA、恢复回来又落在同一条指令上，实测表现是整机停住、
串口一个字都不再出（2026-11-23 R3，QEMU -d int 抓到
pc=0x0024E540 task_shva_chk+0x170 反复 PPI）。
判据用**帧自己的返回地址**：ERA 落在 App 窗口 VA 里才是「回用户
代码」，写 PLV3；否则一律回内核，写 PLV0。App 窗口 VA 在页级窗口
与静态 PS=20 窗口两档里是同一个区间，所以这里只看地址区间
（LA_FRAME_IN_APP），不经过 TLB。
> 说明：这条不变式对**所有**恢复路径成立：本核 trap 出口、切换路径、
次核 prepare，谁写 PRMD 都必须过这里。

### `static void la_frame_apply_priv(la_frame_word *frame) {`

```c
static void la_frame_apply_priv(la_frame_word *frame) {
```

**把「下一个任务的特权级」写进要恢复的帧**
- `frame`：即将被 ertn 恢复的帧
s_next_pplv 由 arkrtos_port_set_thread_priv() 按**任务属性**写入，
这里再与帧的 ERA 取交集（见 la_frame_priv_auto）：用户任务卡在
系统调用里被换下时，帧的 ERA 在内核镜像里，必须回落 PLV0。

### `void arkrtos_port_frame_apply_priv(void *frame, uint32 is_priv) {`

```c
void arkrtos_port_frame_apply_priv(void *frame, uint32 is_priv) {
```

**把一个特权级直接写进「任意一份」帧（R3：次核切换用）**
- `frame`：指向栈帧的起始（la_frame_word 数组）
- `is_priv`：1 = 恢复成 PLV0，0 = 恢复成 PLV3
与 la_frame_apply_priv 的差别只有一条：那个读写的是 port 自己
记着的 s_next_pplv（只有引导核的切换路径会更新它），次核切换
路径不能借用那份全局状态 —— 它要写的是「本次交出去的这一帧」。
只改 PRMD 低 2 位，PIE/PWE 原样保留。
> 说明：帧地址可能落在 App 窗口里：调用方必须保证此刻装着的窗口就是
这一帧所属空间（次核的调用点在装完窗口之后，见
arkrtos_smp_sched_prepare）。

### `void arkrtos_port_frame_apply_priv_auto(void *frame, uint32 want_user)`

```c
void arkrtos_port_frame_apply_priv_auto(void *frame, uint32 want_user) {
```

**按「帧自己的返回地址」决定恢复特权级，并写进这一帧（R3）**
- `frame`：即将被 ertn 恢复的帧
- `want_user`：1 = 这个任务「应该」跑在用户态；0 = 内核任务
为什么不能只看 want_user：用户任务卡在系统调用里被换下时，它
的帧是从**内核态**存下来的（ERA 落在内核镜像里，PRMD.PPLV=0），
把 PPLV 硬写成 3 会让它以内核身份回到 PLV3 上取指 —— 恢复序列
第一条 ld.d 就 PPI，异常又 ertn 回同一条指令，实测表现是整机
在那一刻停住、串口一个字都不再出来（QEMU -d int 抓到的 ERA
0x002203C4 = arkrtos_task_wait_internal+0xa4）。
判据换成地址：ERA 落在 App 窗口 VA 里才是「回用户代码」，写
PLV3；否则一律回内核，写 PLV0。这条对两种窗口都成立 ——
页级窗口与静态 PS=20 窗口的 App VA 的是同一个区间，所以这里
用纯区间判断（LA_FRAME_IN_APP），不经过 TLB 语义。
> 说明：调用方仍须先把这一帧所属的空间铺进本核的窗口（帧本身可能就在
窗口页里）。

### `static uint32 la_pg_app_frame(uint32 space) {`

```c
static uint32 la_pg_app_frame(uint32 space) {
```

空间号 -> 物理帧基址（2 MB 对齐，满足 PS=20 条目要求）

### `static void la_tlb_inval_page(unsigned long va) {`

```c
static void la_tlb_inval_page(unsigned long va) {
```

**让某个 VA 的翻译失效（含 QEMU 的地址翻译缓存）**
`invtlb` op=3：按 VA 清掉命中的 TLB 条目，并整表 flush 掉 QEMU
的 softmmu 缓存。（旧注释写「按 (ASID, VA)」是错的：pmap
asidinval 在 QEMU 上量出来的是「不看 ASID」，详见下面的 op 表。）
为什么必须显式做：QEMU 的 tlbwr 只清它覆盖到的地址范围，而它算
**奇页**地址的那句写错成 `addr & pagesize`（应为 `| pagesize`），
于是 PS=20 条目的上半 1 MB 永远留在 softmmu 缓存里 —— 重写条目
后经那半页读写仍是旧物理帧，症状正是「切换静默失效」。
顺序要紧：先 invtlb 再写新条目（invtlb 会按旧条目的 PS 匹配）。
U-7b 实测（QEMU 9.2.3，pmap invop 逐 op 取证，别再试一遍）：
op 0 / 1 / 2 / 6 ：一次调用把**整张表**打掉（含内核恒等映射），
紧接着取指就 KERNEL refill fatal。op 6 不是
「按 (ASID, VA) 清一条」，别指望它。
op 4 / 5          ：活下来，窗口条目一个都没掉 —— 在本载体上
等价于空操作。
op 7              ：非法指令（estat ecode=0xd）。
op 3              ：按 VA 失效，只清这个 VA，内核不受影响 ——
这条是本 port 唯一敢用的失效手段。
于是「只清某个 ASID 的条目」在本载体上**做不到**：想只撤一个空间的
窗口，只能先切到它的 ASID 再按 VA 撤（撤完把当前空间补铺回来），
这就是 activate / space_release 现在走的那条路。

### `static uint32 la_pg_page_ro(uint32 space, uint32 idx, uint32 high) {`

```c
static uint32 la_pg_page_ro(uint32 space, uint32 idx, uint32 high) {
```

这一对里某一页是否被 mprotect 记成只读（bit0 = 低半页 / bit1 = 高半页）

### `static uint32 la_pg_mprotect_hit(unsigned long badv) {`

```c
static uint32 la_pg_mprotect_hit(unsigned long badv) {
```

badv 落在窗口内、且那一页被 mprotect 记成只读 ⇒ 1（这是 mprotect 违规写）
判据只看台账，不猜故障码：同一对里「低半页只读、高半页可写」
是合法的（4 KB 粒度），所以必须按页判，不能按对判。

### `static void la_pg_pair_pte(uint32 space, uint32 idx, uint32 pa, uint32`

```c
static void la_pg_pair_pte(uint32 space, uint32 idx, uint32 pa, uint32 writable, unsigned long *p_lo0, unsigned long *p_lo1) {
```

按「可写意图 + mprotect 台账」算出这一对的两条条目
- `writable`：1 = 调用方希望这一对可写（COW 共享对会先被调用方挡成 0）
只有在 writable 为真时才看台账：COW 共享对本来就必须只读，
那时 mprotect 记的是「自己加的一位」，撤掉它不该把共享对放开
（放开就是绕过写时复制，两个进程从此各写各的帧）。

### `static void la_pg_install_pair(uint32 space, uint32 idx, uint32 pa, ui`

```c
static void la_pg_install_pair(uint32 space, uint32 idx, uint32 pa, uint32 writable) {
```

把某一对按「可写 / 只读」装进某个空间的窗口
先按 VA 撤旧条目再写新的：旧条目可能落在**别的路上**（按需
缺页是用 tlbfill 由硬件随机选路的），留着就是一条权限相反的
同名条目 —— 查找命中它的时候 COW 整条链就绕过去了。

### `static uint32 la_pg_frame_slot(uint32 pa) {`

```c
static uint32 la_pg_frame_slot(uint32 pa) {
```

物理地址 -> 帧池槽号；不在池里回 LA_PG_COW_SLOT_NONE

### `static int32 la_pg_stack_pair(uint32 idx) {`

```c
static int32 la_pg_stack_pair(uint32 idx) {
```

某一对（8 KB）是否落在**当前任务**的栈范围内
栈页在 COW 下必须私有。本内核的异常入口 eentry 第一件事就是
sp -= 256、把通用寄存器写进 App 自己的栈（见 arkrtos_context.S），
而内核在 PLV0 往只读页写是 PME —— 帧还没落地就嵌套异常，
C 处理器根本没机会救（实测：FATAL ecode=4 era 落在 eentry 里）。
所以 fork 时把栈页复制一份给子进程、父进程保持可写，两边都不
留「共享只读」的时间窗；粒度仍是 8 KB 对，语义不变。
**返回**：1 = 相交；0 = 不相交 / 当前任务没登记栈 / 下标越界

### `static void la_pg_pair_own(uint32 pa) {`

```c
static void la_pg_pair_own(uint32 pa) {
```

一对新帧归某个空间所有（分配之后调用一次）

### `static void la_pg_pair_ref_up(uint32 pa) {`

```c
static void la_pg_pair_ref_up(uint32 pa) {
```

又多一个空间指向这一对（fork 共享）

### `static uint32 la_pg_pair_ref_down(uint32 pa) {`

```c
static uint32 la_pg_pair_ref_down(uint32 pa) {
```

少一个空间指向这一对；回 1 = 还有别人指着（不许还帧），0 = 现在没人了

### `static int32 la_pg_pair_shr(uint32 space, uint32 idx) {`

```c
static int32 la_pg_pair_shr(uint32 space, uint32 idx) {
```

某一对是否被标成 MAP_SHARED（越界/非法一律按「不是」处理）

### `static void la_pg_copy_pair_words(uint32 *dst, const uint32 *src) {`

```c
static void la_pg_copy_pair_words(uint32 *dst, const uint32 *src) {
```

8 KB 复制：故障/克隆上下文里没有 libc，也不能睡眠

### `static int32 la_pg_cow_break(uint32 space, uint32 idx) {`

```c
static int32 la_pg_cow_break(uint32 space, uint32 idx) {
```

**把某一对私有化（共享则复制一份，独占则什么都不做）**
- `space`：目标空间、@param idx 对号
**返回**：0 = 现在这一对归 space 独占（条目还没换）；-1 = 没有帧 / 池空
只改 PA 账本，不动 TLB：调用者按自己的上下文决定要不要装条目
（写故障要装、内核按 PA 写（write_space）不用装）。
**引用计数只在这里减** —— 其它任何地方少一个持有者都必须走
la_pg_pair_ref_down()，否则帧会被提前还回池子。

### `static unsigned long la_badv_read(void) {`

```c
static unsigned long la_badv_read(void) {
```

CSR.BADV：通用异常里的出错地址（重填用的是 TLBRBADV，不是这个）

### `static int32 la_pg_cow_fault(unsigned long badv) {`

```c
static int32 la_pg_cow_fault(unsigned long badv) {
```

**COW 写故障：把当前空间的那一对复制出来、换成可写**
- `badv`：出错地址（CSR.BADV）
**返回**：1 = 已复制并装好可写条目，调用方应 ertn 回原指令；
0 = 不是 COW 能处理的情形（交给原来的故障路径）
三条判据缺一不可：
1. badv 在窗口里、对号合法；
2. 这一对挂着帧，且**引用计数 > 1**（独占页上的写故障是真的
权限问题，复制它只会把一个明确的报错变成静默的越权）；
3. 帧池还能给出两帧。
PLV0 与 PLV3 一视同仁：内核经窗口写（copy_to_user / 装载器）
落在共享页上时是**同一条** PIS 故障，不拦就会停机。

### `static int32 la_pg_space_ensure(uint32 space) {`

```c
static int32 la_pg_space_ensure(uint32 space) {
```

给空间从帧池里拿一整块 2 MB；已经拿过就什么都不做

### `static void la_pg_install_space(uint32 space) {`

```c
static void la_pg_install_space(uint32 space) {
```

把该空间的 512 页铺进窗口（256 条 PS=12 条目，占该空间自己那一路）

### `static uint32 la_pg_win_entry_ok(uint32 space, uint32 last) {`

```c
static uint32 la_pg_win_entry_ok(uint32 space, uint32 last) {
```

**窗口首/末那一对条目的读回自证**
- `space`：空间号
- `last`：0 = 第 0 对（VA 最低）；1 = 第 255 对（VA 最高）
**返回**：1 = 条目在且 TLBELHI/TLBELO0/TLBELO1 与期望逐位相同；0 = 对不上
这是 install_space_window / activate 的失败判据。与旧的
tlbsrch 版本相比只换了一件事实来源：条目号由**我们写了哪一条**
决定，而不是由「硬件找到哪一条」决定 —— 在本载体上前者可靠、
后者不可靠（见 la_tlb_read_at 的说明）。

### `static void la_pg_drop_window(void) {`

```c
static void la_pg_drop_window(void) {
```

把整段窗口 VA 的旧翻译清掉（逐 4 KB：QEMU 按 (ASID, VA) 匹配条目）

### `int32 arkrtos_port_paging_install_space_window(uint32 space) {`

```c
int32 arkrtos_port_paging_install_space_window(uint32 space) {
```

**在**当前核**上把某个地址空间铺进 App 窗口（R3：跨核共享 VA）**
- `space`：空间号（0 .. ARKRTOS_PAGING_APPS_MAX-1）
**返回**：0 = 已铺好并读回首末两页自证通过
-1 = 空间号越界
-2 = 这一档没有页级窗口（静态 PS=20 窗口/无帧池）
-3 = 帧池拒绝（该空间还没拿到 2 MB；半张窗口不许留）
-4 = 按需档不支持（次核缺页路径未验证，不能假装能跑）
-5 = 铺完读回对不上（「装上了但映射不对」与「没装」必须分开报）
与 arkrtos_port_paging_activate() 的分工：那个是通用切换路径，
先看命中捷径再重铺；这个是无条件重铺（给「另一个核要装一个它自己
从没装过的空间」用）。两个都写**本核**的 TLB 条目、（ASID 档下）
CSR.ASID 与 s_pg_app_space —— 后者是每核一份的（s_pg_cpu_space[]），
改的永远只是调用核的那一份。以前这里刻意不改缓存，留下的是
「硬件装了 A、缓存还写着 B」的不一致窗口（见下方 s_pg_app_space
赋值处注释）。
三条硬口径：
1) 先 drop 再铺：上一个任务可能是别的空间（同一段 VA 上残留的
旧条目在非 ASID 档下会直接翻译到别人的帧）；
2) ASID 档下装完**不还原** CSR.ASID —— 紧接着 ertn 回去的就是
这个空间里的代码，还原成内核 ASID 会让它当场 refill；
3) 读回校验首尾两页（末页要给偶页基址，见 activate 里那段注释）。
**边界**：次核装上的是「此刻的条目」。引导核之后再对这个空间做
COW / 换空间 / mprotect 重写条目，次核看不到 —— 那正是 R4
（失效回执）要解决的事，本函数不假装解决了它。

### `static void la_pg_copy_pair(uint32 *dst, const uint32 *src) {`

```c
static void la_pg_copy_pair(uint32 *dst, const uint32 *src) {
```

8 KB 拷贝：重填上下文里没有 libc，也不能取锁/阻塞，只能是裸循环

### `static int32 la_pg_swap_slot_alloc(uint32 *p_slot) {`

```c
static int32 la_pg_swap_slot_alloc(uint32 *p_slot) {
```

找一个空交换槽并占住；没有返回 -1

### `static void la_pg_swap_slot_free(uint32 slot) {`

```c
static void la_pg_swap_slot_free(uint32 slot) {
```

放掉一个交换槽

### `static uint32 la_pg_swap_slots_used(void) {`

```c
static uint32 la_pg_swap_slots_used(void) {
```

占用的槽数（读数用）

### `static uint32 la_pg_pair_resident_count(void) {`

```c
static uint32 la_pg_pair_resident_count(void) {
```

驻留（有帧）的对数（读数用）

### `static int32 la_pg_swap_out_one(uint32 skip_space, uint32 skip_idx) {`

```c
static int32 la_pg_swap_out_one(uint32 skip_space, uint32 skip_idx) {
```

**换出一对：内容抄进交换槽、两帧还回池子**
- `skip_space`：正在缺页的空间（第一轮避开它）
- `skip_idx`：该空间里绝不换出的对号（正在换入的那一对）
**返回**：0 = 换出了；-1 = 没有驻留的对可换；-2 = 交换槽满；-3 = 帧池拒绝
两轮挑选：第一轮只挑**别的空间**的对 —— 它们此刻一条条目都没装着，
换掉不产生额外缺页；本空间的对可能正被这条取指路径用着，第二轮
才轮到它们（仍然避开 skip_idx）。轮转指针跨调用保持，免得每次都
盯着同一对换（那会退化成「只有一对在挪」）。

### `static int32 la_pg_take_pair(uint32 space, uint32 idx, uint32 *p_pa) {`

```c
static int32 la_pg_take_pair(uint32 space, uint32 idx, uint32 *p_pa) {
```

**给一对 8 KB 要到两帧：池里有就直接拿，没有就先换出一对**
- `space`：正在缺页的空间
- `idx`：正在缺页的对号（绝不换出它自己）
- `p_pa`：成功时写回首帧物理基址
**返回**：0 = 拿到；-1 = 池空且换不出东西
换出一对还回的是两帧连续帧，所以正常一次就够；留 8 次循环是给
「换出成功但那两帧拼不出一次两帧分配」的碎片情形当余量。

### `uint32 arkrtos_port_paging_swap_stat(uint32 which) {`

```c
uint32 arkrtos_port_paging_swap_stat(uint32 which) {
```

**页替换读数（U-16）**
- `which`：0 = 换出次数、1 = 换回次数、2 = 占用槽数、3 = 失败次数、
4 = 驻留对数、5 = 槽总数
**返回**：对应的读数；which 越界返回 0

### `uint32 arkrtos_port_paging_pair_total(void) {`

```c
uint32 arkrtos_port_paging_pair_total(void) {
```

**窗口由多少对 8 KB 组成（细粒度读数）**
一条 PS=12 条目管相邻两页，所以窗口的记账单位是「对」而不是
「页」；对每个空间是同一个数（VA 侧不动）。没有页级窗口的档
如实回 0，而不是把「一对 4 KB」这种不存在的粒度编出来。

### `uint32 arkrtos_port_paging_pair_count(uint32 space) {`

```c
uint32 arkrtos_port_paging_pair_count(uint32 space) {
```

**某个空间现在挂着几对 8 KB**
**返回**：对数；空间号越界（或这一档没有页级窗口）返回 0
按需档数的是**真的付过费**（拿了两帧并装了条目）的对；页级档
下装过的空间是整块 512 帧铺满窗口，所以等于总对数。

### `uint32 arkrtos_port_paging_pair_pa(uint32 space, uint32 idx) {`

```c
uint32 arkrtos_port_paging_pair_pa(uint32 space, uint32 idx) {
```

**某一对的物理基址；0 = 这一对没挂着**
- `space`：空间号
- `idx`：对号（0 .. pair_total()-1）
只读：按需档下它不会替调用方把这一对缺进来 —— 问「现在挂着
什么」不能改变答案。没挂的对如实回 0，不编一个地址。

### `static void la_fork_copy_pair(uint32 *dst, const uint32 *src) {`

```c
static void la_fork_copy_pair(uint32 *dst, const uint32 *src) {
```

8 KB 对拷贝：fork 档不开 swap 也要能搬，因此单独一份，不借用
la_pg_copy_pair()（那个只在 swap 档定义）。
只在「没有 COW」或「有 swap」的档里才有人调它：COW 档的常驻对只挂引用、
一个字节都不搬，唯一要搬的是换出去的对（那要 SWAP）。不加这层守卫时，
six-flag 档（COW=1、SWAP=0）会报一条 -Wunused-function。

### `int32 arkrtos_port_paging_space_clone(uint32 src, uint32 dst) {`

```c
int32 arkrtos_port_paging_space_clone(uint32 src, uint32 dst) {
```

**把 src 空间的整份窗口内容复制到 dst 空间**
**返回**：0 = 已复制；-1 = 参数非法；-2 = dst 已经有帧（不覆写别人）；
-3 = 帧池拒绝，本次已回滚
只复制**父空间真正挂着**的对（按需档下父也可能只摸了一部分）。
父的对若在交换区里（swap 档），子拿到的是该内容的**驻留副本**：
fork 的语义是「子看到与父此刻相同的内容」，父的换出状态不是子
该继承的东西。失败一律回滚成 dst 空着，绝不留半份地址空间。

### `int32 arkrtos_port_paging_write_space(uint32 space, unsigned long va, `

```c
int32 arkrtos_port_paging_write_space(uint32 space, unsigned long va, const unsigned long *words, uint32 n) {
```

**按 PA 往某个空间里写一小段字（不切窗口）**
- `space`：目标空间号
- `va`：窗口内的虚拟地址（调用方保证 8 字节对齐）
- `words`：源字数组（8 字节 / 字）
- `n`：字数
**返回**：0 = 已写；-1 = 参数越界，或目标 VA 所在的那一对没有帧
这一档**不做按需缺页**：调用方要写的地址必须已经驻留，否则
回 -1 让它回滚。在内核路径里临时拿帧会绕开「谁欠谁」的账本，
而且 fork 的初始帧本来就落在父任务已经摸过的栈页里。
两个消费者：fork（强制按需缺页档，PA 记在 s_pg_pair_pa，
共享对还要先破 COW）与 SEC-G08 的 upcall（默认档关掉按需缺页、
整块 2 MB 连续，PA = 空间帧基址 + 窗口内偏移）。两者的差别
只有「PA 从哪来」，边界判据、跨对切分、8 字节对齐完全同形，
所以放在同一个函数里按编译开关分叉，而不是抄一份会各自漂移的写法。

### `int32 arkrtos_port_paging_clone_frame(void *p_exc_ctx, uint32 space) {`

```c
int32 arkrtos_port_paging_clone_frame(void *p_exc_ctx, uint32 space) {
```

**把父任务的 trap 帧复制成子任务的初始帧（同一 VA）**
- `p_exc_ctx`：父任务这次系统调用的 trap 帧（同时是它在子空间里的 VA）
- `space`：子空间
**返回**：0 = 已写；-1/-2 透出 write_space / 越界的原因
只改一格：a0。Linux 的 clone 约定是「父返回 pid、子返回 0」，
而子恢复现场时唯一不同的就是返回值寄存器。ERA/sp/tp 与所有
通用/浮点/向量寄存器原样继承 —— 包括 fp，于是子的调用栈与父
逐字相同（这正是 fork 要的）。

### `int32 arkrtos_port_paging_thread_frame(void *p_exc_ctx, uint32 space, `

```c
int32 arkrtos_port_paging_thread_frame(void *p_exc_ctx, uint32 space, unsigned long child_sp, unsigned long child_tls, unsigned long *p_frame_va) {
```

**在子线程自己的用户栈上造它的初始 trap 帧（U-25）**
- `p_exc_ctx`：父线程这次系统调用的 trap 帧（模板）
- `space`：子线程绑定的空间（与父线程是**同一份**）
- `child_sp`：子线程的用户栈顶（非 0、16 字节对齐）
- `child_tls`：CLONE_SETTLS 时子线程的 $tp，否则无效
- `p_frame_va`：可为 0；成功时回写帧的 VA（child_sp - 帧长），
也就是子任务的 stack_ptr
**返回**：0 = 已写；-1 = 参数非法 / 越出 App 窗口 / 帧池拒绝
与 fork 不同，这一帧**不在父线程的 VA 上**：子线程换了一条栈，
所以帧落在 child_sp - LA_FR_SIZE —— 正是 trap 入口那句
`sp -= 1040` 会把它放的位置，而帧里的 SP 写 child_sp、A0 写 0、
其余寄存器（含 ERA/PRMD/浮点向量区）原样继承父线程。子线程
被第一次恢复时，ertn 回到父线程系统调用的下一条指令，返回值 0。
帧所在的对必须先驻留：内核路径不做按需缺页，拿不到帧就回 -1
让上层回滚。这一档和 fork 有一个关键差别 —— fork 的子空间是
父空间的副本，帧落的那一对父线程早就摸过；线程的栈是**新页**，
所以这里得自己去帧池要，并且**显式清零**：帧池里的对可能是别人
刚还回来的，线程不能从一个装着别人内容的窗口上起跑。
非 SWAP 档帧池刚起来是干净的，但换出/换入一旦发生这个前提就不
成立，所以清零是无条件的。
> 说明：只在 ARKRTOS_USE_LINUX_FORK == 1 时存在（T132 起线程档与
vfork 形态共用它）。

### `static int32 la_pg_demand_fault(unsigned long badv) {`

```c
static int32 la_pg_demand_fault(unsigned long badv) {
```

**按需缺页：给 badv 所在的那一对 8 KB 拿帧并装条目**
- `badv`：触发 refill 的地址（CSR.TLBRBADV）
**返回**：1 = 条目已装好，调用方应 ertn 回到出错的那条指令重试；
0 = 不归这一档管（不在窗口里 / 帧池空了），交给原来的故障路径
粒度是**一对**而不是一页：一条 PS=12 条目同时给出两页，所以
「装半条」根本表达不出来 —— 要么两帧一起拿，要么一条都不装。
这一档刻意不区分 PLV：内核经窗口拷贝（ELF 装载、pmap 自测）
与 App 自己访问走的是同一条路，否则装载器第一笔写就死在
「KERNEL refill -> fatal」上。
没有帧就返回 0，让原来的路径去报错/杀任务 —— 这里绝不假装
装好了（装一条 V=0 的条目会让 ertn 回到同一条指令上无限重填）。

### `int32 arkrtos_port_paging_discard(unsigned long va, unsigned long len)`

```c
int32 arkrtos_port_paging_discard(unsigned long va, unsigned long len) {
```

**Discard a window span so the next touch sees zeroes (MAP_FIXED)**
- `va`：window VA, 4 KB aligned
- `len`：byte count (> 0, 4 KB aligned); (va + len) must not wrap
**返回**：0 = the span is "never touched" again; -1 = bad argument / out of the
window / would split a shared pair; -2 = frame pool empty (nothing
was changed)
Linux MAP_FIXED means "throw away whatever is there and hand me a
fresh mapping".  In this port a mapping is a pair of frames plus an
8 KB TLB entry, so "throw away" is expressed as:
1. a pair that is not resident (no frame) is simply forgotten; a
swap slot, if any, is freed because its bytes are about to
become unreachable;
2. an owned pair (ref == 1, not MAP_SHARED) is zeroed **in place**.
Zeroing instead of returning the frames keeps the pair address
stable and makes the next store a plain store (no second
fault, no second allocation);
3. a pair shared through COW (ref > 1) is **copied first**: the
other space keeps its bytes, ours gets a fresh pair.  Copying
the whole pair and then zeroing only the covered 4 KB is what
keeps the untouched neighbour page intact - this mapping
cannot split a pair, so the neighbour becomes private to us
from now on, which is strictly safer than sharing it;
4. a MAP_SHARED pair can be discarded only when the **whole pair**
falls inside the span.  Replacing half of a shared pair would
leave the neighbour page shared while this half is private, a
state this page-table format cannot describe, so that case is
refused with -1 instead of being silently half-done.
The mprotect read-only bit is cleared for the discarded pages (a
fresh mapping is writable), and the entry is installed writable so
the first store after MAP_FIXED does not fault again.
Nothing here frees frames back to the pool: a space's frames are
already only borrowed (see the note above map_span), and a discard
that silently shrank the pool would make the next allocation fail
somewhere unrelated to this call.

### `static void la_exec_note_trap(void *p_frame) {`

```c
static void la_exec_note_trap(void *p_frame) {
```

记下本次 trap 帧的顶端（= 异常发生时的原始 sp）：延迟清零的上界。
只有最外层 trap 的帧才是 execve 要保护的那一帧：内核里嵌进来的 COW/缺页
trap 帧比它更低，拿嵌套帧当上界会把外层帧留在延迟表之外、被当场清零。

### `static la_frame_word *la_exec_deferred_finish(la_frame_word *f) {`

```c
static la_frame_word *la_exec_deferred_finish(la_frame_word *f) {
```

trap 出口：清掉未受保护的延迟页；帧压在待清页里就先拷进静态缓冲

### `int32 arkrtos_port_paging_map_shared(unsigned long va, unsigned long l`

```c
int32 arkrtos_port_paging_map_shared(unsigned long va, unsigned long len) {
```

**建一段 MAP_SHARED 匿名共享页（整对分配、清零、标记共享）**
- `va`：窗口内 VA（4 KB 对齐）
- `len`：字节数（> 0、4 KB 对齐）
**返回**：0 = 已建好；-1 = 参数非法 / 越界 / 这一段已经有私有内容 / 帧池空
与私有 mmap 的差别只有一条：**页在 mmap 那一刻就真的存在**。
私有映射靠按需缺页在第一次摸到时拿帧，谁摸到算谁的；共享映射
必须在 fork 之前就有实体，否则父进程 fork 时子进程拿到的只是
「还没付过费」的状态，第一个写的人拿到一份新帧，两个人从此各看
各的 —— 那不是共享，是两次私有的 malloc。
三条不猜的规矩：
1. 一段里只要有一对已经挂着私有内容就**整段拒绝**：半共享半私有
的映射没有可命名的语义；
2. 分配失败要把本次已经拿到的帧全部还回去、标记清掉，子状态
回到调用之前（「建了一半」比「没建」更难查）；
3. 帧必须显式清零：帧池在 swap 档之后不再保证干净，共享页交出
去带着上一任的字节就是一次静默的数据泄漏。
粒度仍然是 8 KB 对：一段 4 KB 的共享映射也会独占那一对，后面的
私有 mmap 落在同一对里会被拒绝（调用方错开地址即可）。

### `int32 arkrtos_port_paging_pair_acquire(uint32 pa) {`

```c
int32 arkrtos_port_paging_pair_acquire(uint32 pa) {
```

**让「段」认领一对帧（引用计数从 0 置 1）**
- `pa`：段首帧物理地址（4 KB 对齐、落在帧池内、当前没人认领）
**返回**：0 = 现在归调用者独占；-1 = 参数非法 / 不在池内 / 已经有人认领
帧本身必须先由 arkrtos_port_paging_frame_alloc() 拿到（它会清零），
这里只登记所有权。引用计数非 0 还来认领，就是双重释放的前半段，
必须如实拒绝而不是把计数加到 2。

### `int32 arkrtos_port_paging_pair_release(uint32 pa) {`

```c
int32 arkrtos_port_paging_pair_release(uint32 pa) {
```

**段放开一对帧（引用计数 -1，归零才还帧）**
- `pa`：段首帧物理地址
**返回**：0 = 已放开（归零时帧已还回池子）；-1 = 参数非法 / 本来没人认领
「减到 0 才还帧」是本原语与 unmap_foreign 的共同前提：只要还有
空间挂着这段，ref 就不为 0，帧就不会被别的空间拿走。

### `int32 arkrtos_port_paging_map_foreign(uint32 space, unsigned long va, `

```c
int32 arkrtos_port_paging_map_foreign(uint32 space, unsigned long va, unsigned long len, uint32 pa) {
```

**把段持有的一段 PA 映射进某个空间的窗口（同 PA 跨 space）**
- `space`：目标空间号（0 .. ARKRTOS_PAGING_APPS_MAX-1）
- `va`：窗口内 VA（8 KB 对齐）
- `len`：字节数（> 0、8 KB 的整数倍）
- `pa`：段首帧物理地址（4 KB 对齐、落在帧池内、已 pair_acquire）
**返回**：0 = 已映射；-1 = 参数非法 / 越界 / 这一段已经有内容 / 帧不是段持有的
粒度是 8 KB 对：一条 PS=12 条目同时给出 lo0/lo1，表达不出「一段
从 4 KB 偏移开始」。所以 VA 必须 8 KB 对齐、长度必须是 8 KB 的
整数倍；4 KB 粒度的段由 ABI 层把长度向上取整。
整段 all-or-nothing：先把每一对的「空槽 + 帧归属」全部验证完，
再改账本。半段装上的映射没有可命名的语义。
装进去的对标成 MAP_SHARED：写就该写进段的那一帧，不应该触发
一次写时复制（复制会把两个空间里的段断开）。当前空间则立即装
条目，别的空间等它 activate 之后由缺页路径按账本装。

### `int32 arkrtos_port_paging_unmap_foreign(uint32 space, unsigned long va`

```c
int32 arkrtos_port_paging_unmap_foreign(uint32 space, unsigned long va, unsigned long len) {
```

**撤掉一段 map_foreign 建立的映射（只减引用，不还帧）**
- `space`：空间号
- `va`：窗口内 VA（8 KB 对齐）
- `len`：字节数（> 0、8 KB 的整数倍）
**返回**：0 = 已撤销；-1 = 参数非法 / 越界 / 这一段本来就没装着
同样 all-or-nothing：有一段没装着就整段拒绝，先验证再改账本。
帧不在这里还：段可能还挂在别的空间上，或者根本没人挂载仍在
等下一次 shmat —— 归零与还给帧池由 pair_release 负责。

### `int32 arkrtos_port_paging_protect(unsigned long va, unsigned long len,`

```c
int32 arkrtos_port_paging_protect(unsigned long va, unsigned long len, uint32 writable) {
```

**把一个窗口范围内的 4 KB 页设成只读或可写（U-22）**
- `va`：窗口内 VA（4 KB 对齐）
- `len`：字节数（> 0、4 KB 对齐）
- `writable`：1 = 恢复可写，0 = 设成只读
**返回**：0 = 已生效；-1 = 参数非法 / 越出窗口
两遍走：
1. 先改台账（**包括还没驻留的对**）。按需档的条目是第一次摸到
才装的，只改条目等于「保护一个没人碰过的页 = 什么都没做」，
下一次缺页就按可写装回来了；
2. 再按台账重装**已经驻留**的对：只有这些才有硬件条目可改。
粒度 4 KB：一对里只保护一页时，另一页照旧可写（这正是「按页」
与「按对」的差别，夹具里有一条读数专门咬它）。
三条不猜的规矩：
1. 整段落在窗口外就整段拒绝（-1），不做「能保护多少保护多少」
—— 半生效的保护是最难查的那一种；
2. 重装走 la_pg_install_pair()：它会先按 VA 失效再写条目，旧
条目可能落在别的路上（按需档是硬件选路的），留着就是一条
权限相反的同名条目；
3. COW 共享对（引用计数 > 1）一律按只读装：撤掉 mprotect 那一
位不能顺手把共享只读也撤了 —— 那是唯一的写时复制触发点。

### `static void la_pg_boot_map(void) {`

```c
static void la_pg_boot_map(void) {
```

开分页之前的首次铺窗口：只铺 space 0（其它空间等 activate 时再要帧）

### `int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len) {`

```c
int32 arkrtos_port_paging_va_in_window(unsigned long va, uint32 len) {
```

**这段地址是不是落在 App 窗口 VA 里（R3：跨核共享 VA 的前置）**
- `va`：起始 VA；len 长度（字节）
**返回**：1 = 整段都在窗口里；0 = 不在 / 跨出窗口 / 本档窗口是恒等映射
判据只有一条：页级窗口档（PAGES=1）下窗口 VA 与物理帧是两套地址，
任何经窗口的访问都必须先装对应空间；这之外的地址（内核恒等映射、
外设页）都不需要装窗口。所以「要不要装」就是「这段地址在不在窗口里」。
静态 PS=20 窗口是恒等映射（VA 就是 PA），装不装都一样，按 0 返回。

### `int32 arkrtos_port_paging_relocate_frame(uint32 space, void *frame, un`

```c
int32 arkrtos_port_paging_relocate_frame(uint32 space, void *frame, unsigned long stack_top, void *entry) {
```

**在目标空间里重造一份**未运行过的**任务初始帧（R3：跨核共享 VA 的前置）**
- `space`：任务要绑定到的空间号
- `frame`：帧起始（task->stack_ptr；不在 App 窗口里时什么都不做）
- `stack_top`：任务的栈顶（TCB 里的 stack_top）
- `entry`：任务的入口（TCB 里的 entry）
**返回**：0 = 已经在对的位置（或不需要动）；+1 = 这不是栈顶那一份初始帧，
看过了、一个字都没动（fork 的子进程就是这种）；
-1 = 参数/空间号非法；-3 = 帧池拒绝；-5 = 装窗口失败；
-6 = 帧重造好了但恢复原窗口失败（必须当失败读数）
为什么需要它：任务注册时 arkrtos_port_stack_init() 按 stack_top
算出帧地址并**直接写**。若这个栈落在 App 窗口 VA 上，而此刻窗口
装的不是该任务的空间，这一写就落进了别的物理页 —— 页级档下各空间
的 2 MB 是帧池里各自拿的一块，互不相干。之后任务第一次被恢复，
ERA/PRMD 是从错的物理页读出来的，ertn 就跳到垃圾地址。
为什么是「重造」而不是「搬字节」：注册那一写本来就落在错的页上，
没有可搬的内容；而 fork 的子进程帧是 clone_frame 拷过来的**活现场**
（a0 已经被改成 0），把它重建成初始帧会让子进程从函数头上重跑一遍。
所以判据是**形状**：只有「帧地址正好是 stack_top 下面紧贴的一帧」
（stack_init 的唯一算法）才重造，否则一个字都不动、返回 +1。
边界：本函数只在 PRIV=1 且页级窗口（PAGES=1）时才有实际动作；
静态 PS=20 窗口是恒等映射，VA 就是 PA，直接返回 0。
栈守卫对窗口里的栈不成立（内核在别的窗口下复核栈底字），
这类任务由调用方显式关掉 stack_guard_armed，本函数不碰。

### `static void la_pg_assert_window(void) {`

```c
static void la_pg_assert_window(void) {
```

**把 App 窗口那一条 PS=20 条目按当前空间重写一遍**
映射内容不变，只是重新落一条有效条目。存在的理由是实测出来的：
QEMU 的 `invtlb 3`（按 VA 失效）**会连带打掉这条 PS=20 条目**
—— pmap test 末尾撤销动态映射之后再 pmap look 0x02000000 报
no entry，紧接着任何一次窗口访问都是 KERNEL refill (plv0)。
真机上按 VA 失效不该波及其他页，但这条修复在真机上也只是一次
tlbwr，代价可忽略，换来的是「invtlb 之后窗口一定还在」。

### `static uint32 la_pg_pair_expect(uint32 space, uint32 idx) {`

```c
static uint32 la_pg_pair_expect(uint32 space, uint32 idx) {
```

这一对 8 KB 在这个空间里「应该」翻译到哪；0 = 这一档说不出该是什么

### `static int32 la_pg_pair_check(uint32 space, uint32 idx) {`

```c
static int32 la_pg_pair_check(uint32 space, uint32 idx) {
```

读回校验一对 8 KB：期望值为 0（这一档还没付费）时视为通过

### `static uint32 la_sp_in_app_window(void) {`

```c
static uint32 la_sp_in_app_window(void) {
```

调用者此刻的 sp 是否落在 App 窗口里

### `static void la_rseq_cpu_fixup(void) {`

```c
static void la_rseq_cpu_fixup(void) {
```

**真切换之后，把本核核号写回目标任务的 rseq.cpu_id**
只在「窗口已经装成目标任务的」这一刻调用（la_switch_prepare 的
窗口安装段之后）。rseq 快路径由 glibc 直接读用户内存，迁移之后
不刷新它，per-CPU 变量就会被算到旧的那一核上——这是 Linux 在
上下文切换时做 rseq_update_cpu_id 的同一条理由。
内核任务（含 idle）不写：它们的窗口不一定是自己的，写用户内存
可能落到别人的地址空间里。单核档整段不编（核号恒 0，注册值已对）。

### `int32 arkrtos_port_paging_switch_to(uint32 space) {`

```c
int32 arkrtos_port_paging_switch_to(uint32 space) {
```

**调度器换窗口：调用者自己站在窗口里时必须推迟（U-2）**
详见 arkrtos_hal.h 的声明。判据就是「我此刻的 sp 在不在窗口里」，
它精确对应危险条件：恢复现场要用的那一帧（以及本函数的返回地址）
正压在同一个窗口 VA 上。推迟不等于不换 —— 换的时机交给
arkrtos_context.S：那里已经不再碰被换下任务的栈了。

### `static void la_target_of_current(uint32 *p_space, uint32 *p_want_user)`

```c
static void la_target_of_current(uint32 *p_space, uint32 *p_want_user) {
```

**本核「当前任务」应有的地址空间与特权级（唯一真源：任务表）**
- `p_space`：输出：该任务的地址空间；LA_PG_PENDING_NONE = 内核态/idle
- `p_want_user`：输出：1 = 用户任务，0 = 内核任务/idle
调度器在 arkrtos_sched_activate() 里已经把 current_task_id 改成目标
任务、也已经调过 arkrtos_port_set_thread_priv()，所以「这一次切换
到底切给谁、该装哪个空间」读任务表就是权威答案。
为什么不沿用 s_pg_pending_space 这条侧信道：它只在
arkrtos_port_paging_switch_to() 里被写，而
arkrtos_mpu_set_app() 对 is_priv 任务直接 return —— 「切到内核任务」
这一路上根本没人写它，于是 prepare 会拿一个过期的空间号当真话。
五档全开时那几次 odd-ERA 停机就是这条路上读到了错的页。

### `la_frame_word *la_switch_prepare(la_frame_word *new_frame, la_frame_wo`

```c
la_frame_word *la_switch_prepare(la_frame_word *new_frame, la_frame_word *old_frame) {
```

**恢复现场之前：装好目标任务的窗口，再把特权级写进目标帧**
- `new_frame`：即将恢复的帧
- `old_frame`：被换下任务的帧（本实现不再需要，保留以对齐汇编调用约定）
**返回**：要恢复的帧（本实现在坏帧上直接停机，正常路径原样返回 new_frame）
本函数由汇编入口在**一块内核静态栈**上调用：进入时 sp 可能还指向
App 窗口里的栈，而它自己一落地就要开始写栈 —— 所以汇编侧先把 sp
换到 la_switch_stack，再进来。返回之后汇编侧不再碰任何栈，只按
$a0 指向的目标帧恢复寄存器。
顺序是硬的，这就是本函数存在的理由：
① 先装窗口（此刻 sp 在内核静态栈上，换窗口不会撤掉任何人的栈）；
② 再判目标帧的取指地址；
③ 最后写 PRMD —— PRMD 写的是目标帧本身，而目标帧就落在目标空间
的页里，窗口没装对的时候写进去的是上一个空间的同 VA 内存。
2026-11-26 之前 ②③ 都在 la_switch_inline / la_trap_c 里，
也就是**窗口还停在被换下任务时**执行：闸门读到的是别人的页（形同
虚设），PRMD 写进别人的栈。这是 fork+cow+shm+futex+filemap+socket
十档全开时那次 ecode=0x0D（INE）停机的根因。
resume 路径（arkrtos_port_resume_task）也走这里：见 .S 的同名注释。

### `int32 arkrtos_port_paging_space_release(uint32 space) {`

```c
int32 arkrtos_port_paging_space_release(uint32 space) {
```

**把一个地址空间的物理帧还给帧池**
- `space`：空间号
**返回**：0 = 已归还（本来就没拿过也算 0，幂等）；-1 = 空间号越界；
-2 = 这一档没有帧池可还（PS=20 静态窗口）；-3 = 调用者正站在
这个窗口里（调用者自己的栈就在这块窗口里），此时一个字节都不动；-4 = 帧池拒绝
（它的 -1/-3 原样透出，账本保持原样）
归还之前先把窗口里属于这个空间的东西撤掉，理由只有一条但足够：
帧还回池子之后会被别的空间拿走，而旧条目仍然指着它 —— 两个空间
共享同一块物理页，没有任何报错，只在很久以后显形。
撤法按档走：页级窗口整段逐页 invtlb（QEMU 的 softmmu 缓存按 VA
记翻译）；按需档没有「整块帧」，逐对 free 并清账本。
s_pg_app_space 保持原值：这个空间仍然存在，只是空着；下一次
activate() 会重新要帧（ensure 看到基址 0 就再要一块）。这与
「sid 不存在」是两件事，压成一个状态会让 activate 的短路判据骗人。

### `la_frame_word *la_switch_prepare(la_frame_word *new_frame, la_frame_wo`

```c
la_frame_word *la_switch_prepare(la_frame_word *new_frame, la_frame_word *old_frame) {
```

没有窗口可换：恢复现场前没有要补做的事

### `uint32 arkrtos_port_paging_space(void) {`

```c
uint32 arkrtos_port_paging_space(void) {
```

当前装进 App 窗口的空间号

### `uint32 arkrtos_port_paging_space_frame(uint32 space) {`

```c
uint32 arkrtos_port_paging_space_frame(uint32 space) {
```

空间号对应的物理帧基址；越界返回 0（不猜一个地址出去）

### `uint32 arkrtos_port_paging_space_count(void) {`

```c
uint32 arkrtos_port_paging_space_count(void) {
```

板级给了几个地址空间（>= 1）

### `unsigned long arkrtos_port_paging_window_va(void) {`

```c
unsigned long arkrtos_port_paging_window_va(void) {
```

App 窗口的 VA 基址：各空间共用同一个 VA，物理侧才按空间换

### `unsigned long arkrtos_port_paging_asid_current(void) {`

```c
unsigned long arkrtos_port_paging_asid_current(void) {
```

**读当前硬件的 CSR.ASID（U-7）**
**返回**：0..1023
只读，不改状态。地址空间切换之后用它回报「现在跑在谁的视图里」，
这是 ASID 档下判断「切换到底做了没有」的唯一直接读数。

### `uint32 arkrtos_port_paging_asid_of(uint32 space) {`

```c
uint32 arkrtos_port_paging_asid_of(uint32 space) {
```

**空间号对应的 ASID（空间 s -> ASID s+1，0 留给内核默认视图）**
- `space`：0 .. arkrtos_port_paging_space_count()-1
**返回**：ASID 值；空间号越界时返回 0（不猜一个别空间的号）

### `uint32 arkrtos_port_paging_window_way(uint32 space) {`

```c
uint32 arkrtos_port_paging_window_way(uint32 space) {
```

**空间的窗口条目落在哪一条 STLB way 上**
- `space`：0 .. arkrtos_port_paging_space_count()-1
**返回**：way 号；越界返回 0
ASID 档下每个空间占一条独立 way，所以「两个空间的窗口条目并存」
这件事在硬件上是看得见的（不同的 way）；关档时全部挤在 way 0，
切换必须重写条目。

### `unsigned long arkrtos_port_paging_asid_raw_swap(unsigned long asid) {`

```c
unsigned long arkrtos_port_paging_asid_raw_swap(unsigned long asid) {
```

**只写一次 CSR.ASID 并返回换之前的值（诊断用，U-7b）**
- `asid`：目标 ASID（只取低 10 位）
**返回**：换之前的 CSR.ASID
与 activate() 的差别只有一条但很要紧：activate 会读回校验、缺
什么补什么，所以拿它测「条目还在不在」测不出来 —— 它会当场把
缺的补上。这个函数只做一次 csrwr：不记账、不补铺、不改
s_pg_app_space，调用方负责换回去。生产路径不该用它。

### `void arkrtos_port_paging_inval_va(unsigned long va) {`

```c
void arkrtos_port_paging_inval_va(unsigned long va) {
```

**按 VA 让翻译失效：`invtlb` op=3，不看 ASID、global 条目不动**
- `va`：要失效的虚拟地址
这就是 U-7 里那个「会连带打掉别的空间同 VA 条目」的操作。留着
它不是给生产路径用的，而是给 pmap asidinval 做对照 —— 「op=6 是
定向的」这句话只有跟 op=3 的连带行为摆在一起才算证据。

### `uint32 arkrtos_port_paging_lookup(unsigned long va, uint32 *index, uin`

```c
uint32 arkrtos_port_paging_lookup(unsigned long va, uint32 *index, uint32 *ppn, uint32 *ps) {
```

**读回一个 VA 当前由哪条 TLB 条目翻译（诊断用）**
- `va`：要查的虚拟地址
- `index`：命中条目的绝对号（STLB 0..2047 / MTLB 2048..）
- `ppn`：命中条目的偶页物理基址（TLBELO0 的 PPN）
- `ps`：命中条目的页大小指数（12 = 4 KB，22 = 4 MB）
**返回**：1 = 命中；0 = 未命中（此时三个输出参数不被写）
`tlbsrch` 按 TLBEHI.VPPN 查找，命中时把命中条目的 INDEX/PS 写回
TLBIDX、把 TLBELO0/1 写回 CSR。未命中时 TLBIDX 的 EHINV 位
（bit 31）置 1。这条接口只读，不建映射、不改状态。
存在的理由：tlbwr 写完一条条目后，「查找到底命中谁」在 C 层
看不见；地址空间切换曾经**静默失效**（写进 space 1 的数据在
space 0 里读得到），就是靠它把「写进去了但没生效」和「生效了
但命中另一条」分开的。

### `static uint32 la_pg_static_hit(uint32 base, uint32 size) {`

```c
static uint32 la_pg_static_hit(uint32 base, uint32 size) {
```

这段 VA 是否落在静态跨度里（重叠即算）

### `static unsigned long la_pg_dyn_lo(uint32 pa, arkrtos_mpu_mem_t mem) {`

```c
static unsigned long la_pg_dyn_lo(uint32 pa, arkrtos_mpu_mem_t mem) {
```

mem -> TLBELO；0 表示这条属性不提供动态映射
> 说明：开 ASID 档时四条都带 G（全局）：动态别名是**内核**的 MMIO 通路
（PLV0），它不属于任何一个 App 空间，绑死在某一个 ASID 上就会出现
「换个空间就 VFS 读不动 / 控制台写不出」这种只在开档后显形的形态。

### `static uint32 la_pg_dyn_mask(arkrtos_mpu_mem_t mem) {`

```c
static uint32 la_pg_dyn_mask(arkrtos_mpu_mem_t mem) {
```

属性掩码：RW 的页同时满足 RO 的审计，反过来不行

### `int32 arkrtos_port_paging_alias(uint32 va, uint32 pa, arkrtos_mpu_mem_`

```c
int32 arkrtos_port_paging_alias(uint32 va, uint32 pa, arkrtos_mpu_mem_t mem) {
```

**追加一条动态映射（一页 4 KB）**
**返回**：0 = 已进 TLB 且可审计（同一页同一属性重复登记也是 0）；
-1 = 参数/属性不支持；-2 = 与静态映射重叠；-3 = 动态表满；
-5 = 同一 VA 已登记成别的物理页/属性

### `int32 arkrtos_port_paging_unalias(uint32 va) {`

```c
int32 arkrtos_port_paging_unalias(uint32 va) {
```

**撤销一条动态映射（U-15）**
**返回**：0 = 已撤销；-1 = 未 4 KB 对齐；-2 = 落在静态跨度里；-4 = 没登记过
动态条目落在 MTLB 的绝对索引上（LA_MTLB_INDEX + LA_MTLB_DYN_FIRST
+ slot），撤销时按同一个索引 tlbwr 写回一条 V=0 的条目。
**但只重写 MTLB 不够**：这个 VA 一旦被访问过，STLB 与 QEMU 的
softmmu 缓存里还留着旧翻译，tlbwr 只改 machine TLB，不会回头看
STLB（实测症状：look 报 no entry，可经这个 VA 读出来的仍是旧物理
页）。所以两半都先 invtlb 再写。静态映射一律拒绝（-2）：那是内核
自己的条目，撤掉它下一次取指就 KERNEL refill。
只清被撤的那一半：一对 8 KB 里另一半还登记着就不能一起丢。两半
都空了才把槽位标回空闲，让下一个调用方能用上它 —— 这正是 U-15 缺
的那一半能力（「动态映射只增不减」）。

### `uint32 arkrtos_port_paging_dyn_used(void) {`

```c
uint32 arkrtos_port_paging_dyn_used(void) {
```

**已占用的动态映射槽位数**
只会数 used 标志，不去读 TLB：读回路径（tlbsrch/tlbrd）在
撤销之后不一定还能告诉你「槽位空着」，而槽位书是真的。

### `int32 arkrtos_port_paging_init(void) {`

```c
int32 arkrtos_port_paging_init(void) {
```

**报告分页通路可用**
**返回**：0 = 本 port 有分页通路
本函数**不**建映射：映射由 la_mmu_init() 在 arkrtos_port_irq_init()
里建好，而 arkrtos_mpu_module_init() 可能比它更早被调用。在这里
读 CRMD.PG 判断「是否已生效」会得到一个与调用时机有关的答案，
那不是这条接口要回答的问题。真正建映射失败时 la_mmu_init 之后的
首条取指就会 refill 致命，不会静默。

### `int32 arkrtos_port_paging_check(unsigned long base, uint32 size, arkrt`

```c
int32 arkrtos_port_paging_check(unsigned long base, uint32 size, arkrtos_mpu_mem_t mem) {
```

**审计一段地址跨度是否被静态映射覆盖**
- `base`：起始虚拟地址
- `size`：字节数
- `mem`：期望属性
**返回**：0 = 已覆盖且权限满足；-1 = 未覆盖 / 权限不足 / 参数非法
判定按「整段必须落在单条跨度之内」：跨两条条目的跨度不在这里
接受，因为调用方（TCB 窗口）本来就是单块连续内存，跨条目只可能
是记录坏了 —— 那种情况下报 -1 才是诚实的。

### `void arkrtos_port_paging_flush(uint32 base, uint32 size) {`

```c
void arkrtos_port_paging_flush(uint32 base, uint32 size) {
```

**让一段地址的翻译失效**
静态映射从不撤销：真去 invtlb 会把内核自己的条目打掉，下一次
取指就走 TLBRENTRY。所以这里是空操作，而不是「尽力而为」。

### `static uint32 la_fr_test(uint32 i) {`

```c
static uint32 la_fr_test(uint32 i) {
```

该帧是否已分配

### `static void la_fr_mark(uint32 i) {`

```c
static void la_fr_mark(uint32 i) {
```

标记已分配（调用方保证之前是空闲）

### `static void la_fr_clear(uint32 i) {`

```c
static void la_fr_clear(uint32 i) {
```

标记空闲（调用方保证之前是已分配）

### `int32 arkrtos_port_paging_frame_alloc(uint32 count, uint32 *p_base) {`

```c
int32 arkrtos_port_paging_frame_alloc(uint32 count, uint32 *p_base) {
```

**分配一段连续的 4 KB 页帧**
- `count`：需要的帧数（> 0）
- `p_base`：成功时写回首帧的物理基址
**返回**：0 = 成功；-1 = 参数非法；-2 = 没有这么长的连续空闲段
从低帧号往高扫，取第一段满足的 run（first-fit）。不做碎片整理：
整理会移动别人正在用的帧，那不是分配器该悄悄做的事。

### `int32 arkrtos_port_paging_frame_free(uint32 base, uint32 count) {`

```c
int32 arkrtos_port_paging_frame_free(uint32 base, uint32 count) {
```

**归还一段连续 4 KB 页帧**
- `base`：首帧物理基址（必须 4 KB 对齐、落在池内）
- `count`：帧数（> 0）
**返回**：0 = 已归还；-1 = 不在池内 / 未对齐 / count 越界；
-3 = 这段里本来就有没分配过的帧（此时**一帧都不动**）
「先全部验证再改」：只要有一帧本来空闲，整段拒绝。否则同一个
帧会被两个持有者同时以为归自己，那个 bug 只在很久以后显形。

### `uint32 arkrtos_port_paging_frame_total(void) {`

```c
uint32 arkrtos_port_paging_frame_total(void) {
```

帧总数

### `uint32 arkrtos_port_paging_frame_used(void) {`

```c
uint32 arkrtos_port_paging_frame_used(void) {
```

已分配帧数

### `uint32 arkrtos_port_syscall_num(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_syscall_num(void *p_exc_ctx) {
```

**从异常帧里取系统调用号**
LoongArch 的 `syscall code` 把号码编在指令里（15 位），所以这里
从「指令字」解出来，而不是从某个寄存器槽读。
**注意**: la_trap_c() 在调 SVC_Server() 之前已经把帧里的 ERA 加了 4
（syscall 指令占 4 字节），所以此刻 ERA 指向下一条指令，被调用的
syscall 在 ERA - 4 处。两条路径（谁先谁后）在文件头注释里写死，
改动时两处必须同时改。
解出的指令若不是 syscall 形式，返回 0xFFFFFFFF：调用方会落到
default 分支拒绝这次服务，而不是拿一个看似合法的号去执行。

### `uint32 arkrtos_port_svc_caller_plv(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_svc_caller_plv(void *p_exc_ctx) {
```

**本次 trap 是从哪个特权级进来的（帧里 PRMD 的低两位 = PPLV）**
硬件进异常时把「回到哪个 PLV」写进 PRMD.PPLV，异常处理程序
再把它按原样留在 trap 帧里（见 arkrtos_port_swap_frame_bytes 与
mprotect 分支对同两位的用法）。所以这里不需要额外记账：帧就是
唯一真源。SEC-G08 隔离执行用它证「回调真的在 PLV3 跑过」。
帧为空回 0：按内核态报，绝不给一个看起来像用户态的数。

### `uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {
```

**Linux/LoongArch ABI 的系统调用号（syscall 0 + $a7）**
Ark 自己的服务号写在 `syscall` 的 15 位立即数里，Linux 用
`syscall 0` 并把号放进 $a7。因此「立即数是否为 0」就是分界，
不需要按号段猜，两边也不会撞号。

### `int32 arkrtos_port_svc_restart(void *p_exc_ctx) {`

```c
int32 arkrtos_port_svc_restart(void *p_exc_ctx) {
```

**把当前系统调用退回重放：ERA 减 4（回到 syscall 指令本身）**
- `p_exc_ctx`：系统调用上下文指针
**返回**：0 = 已退回；-1 = 参数不可用（一个字节都不动）
本 port 的阻塞只在异常出口结算：SVC 处理程序内部「置 WAIT +
请求切换」之后函数立刻返回，真正的切换发生在 la_trap_c 末尾。
于是「睡到事件发生再继续」的系统调用（wait4 阻塞形态）不能靠
函数内等待实现，只能让任务醒来后从用户态**重放**同一次调用。
帧里的参数寄存器（a0~a3）在内核这一路本来就没被改写，重放读到的
就是同一组参数 —— 与 Linux 用 ERESTARTSYS 重启系统调用同一手法。

### `uint32 arkrtos_port_svc_frame_bytes(void) {`

```c
uint32 arkrtos_port_svc_frame_bytes(void) {
```

**整份 trap 帧的字节数与整块存取（信号快照用）**
信号不能只存 era/sp/ra/tp：处理函数是普通 C 函数，会把
$t0 一类的临时寄存器改成自己的东西，返回后被打断的调用
约定就断了（实测症状是恢复后 ld.w 用了一个已经变成 2 的
基址）。所以快照必须是整帧。
import 唯一不认的是 PRMD 的特权级两位：那一层由当前上下文
决定，用户铺的帧不许抬高特权级。

### `#define LA_UREG_ERA         (0u) #define LA_UREG_SP          (1u) #def`

```c
#define LA_UREG_ERA         (0u) #define LA_UREG_SP          (1u) #define LA_UREG_RA          (2u) #define LA_UREG_TP          (3u) #define LA_UREG_A1          (4u)    /* U-31：SA_SIGINFO 的第二个参数 */ #define LA_UREG_A2          (5u)    /* U-31：SA_SIGINFO 的第三个参数 */
```

**读写用户态 trap 帧里的寄存器（信号帧保存/恢复用）**
帧布局见 arkrtos_context.S：era 在 [30]、sp 在 [2]、tp 在 [1]、
a0..a7 在 [3..10]；ra 就是 [0] 那格（`.S` 的恢复路径 `ld.d $ra`）。
语义编号六个：0 = era、1 = sp、2 = ra、3 = tp、4 = a1、5 = a2
（后两个给 SA_SIGINFO 的三参处理函数用）。写 era 不改
PRMD：信号处理程序与被打断的代码同处 PLV3，特权级不该被这一层动。

### `int32 arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry`

```c
int32 arkrtos_port_svc_exec_frame(void *p_exc_ctx, unsigned long entry, unsigned long sp, unsigned long tp) {
```

**把当前任务的 trap 帧改写成「新镜像的第一条指令」（execve 落地）**
帧布局见 arkrtos_context.S 文件头：ERA 在 [30]、PRMD 在 [31]、
sp 在 [2]、tp 在 [1]、a0..a7 在 [3..10]。这张帧就是 la_trap_c
返回给 eentry 恢复的那一张，所以改完之后 ertn 直接跳进新镜像，
中间不再经过任何用户态代码。
入口必须在 App 窗口内：窗口外的地址一恢复就会从别处取指，
那是「跑起来了但跑的不是这个文件」——宁可拒绝。
写代码之后必须 dbar + ibar：新镜像的指令刚刚由内核写进同一个
VA（execve 是**就地覆盖**，这些地址的旧指令很可能还在 I-cache 里）。
QEMU 会按页作废翻译块，看不出差别；真机上省掉这两条就是
「跑了旧程序的半截」。

### `uint32 arkrtos_port_enter_critical(void) {`

```c
uint32 arkrtos_port_enter_critical(void) {
```

**进入临界区，返回进入前的 CRMD**
与 RISC-V 版「一次读改写」同一口径：先 csrrd 读旧值，再
csrxchg 清 IE。csrxchg 的 rd 同时是新值来源，不能一次搞定两者，
所以这里是两条指令 —— 它们之间若来中断也不改变语义：临界区
的调用方随后会发现自己拿到的 state 里 IE=1，退出时会重新打开。

### `void arkrtos_port_switch_task(void) {`

```c
void arkrtos_port_switch_task(void) {
```

**请求一次任务切换**
两种落点：
- 在异常处理程序里调用：只置 s_switch_pending，由 la_trap_c()
的出口结算（等价于 RISC-V 那次软中断，但不需要真的再进一次
trap）——绝不能在 trap 里就地 ertn 换栈，那会把异常处理程序
自己丢掉；
- 在任务上下文里调用：交给汇编的就地切换路径，构造同格式帧后
ertn（见 arkrtos_context.S）。
门闩未打开时两种落点都退化为「什么都不做」。

### `void arkrtos_port_set_thread_priv(uint32 is_priv) {`

```c
void arkrtos_port_set_thread_priv(uint32 is_priv) {
```

**记录下一个任务的特权级（由 arkrtos_sched_activate 每次切换时调用）**
- `is_priv`：1 = 内核任务（PLV0），0 = App（PLV3）
这里**不能**直接写 CRMD.PLV：本函数在 sched_activate() 内部被
调用，此刻还不知道要恢复哪个帧；而 ertn 恢复特权级只认帧里的
PRMD.PPLV。所以只记下来，由拿帧的一方用 LA_PRIV_APPLY 补写。

### `unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*`

```c
unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*entry)(void)) {
```

**构造任务初始 trap 帧**
- `stack_top`：栈顶（高地址）
- `entry`：任务入口
**返回**：帧指针（存入 task->stack_ptr）
帧格式与 arkrtos_context.S 完全一致。任务第一次被恢复时会走
「eentry 的恢复半段」：ERA←entry、PRMD←LA_PRMD_INIT（PIE=1、
PPLV=0，值为 0x4）、
sp←stack_top，然后 ertn 跳进任务，此时 CRMD.IE 已经打开。
ra 置 0：任务函数返回就等于跳到 0 取指，会立刻进致命异常，
与 Cortex-M 版（LR=0）同一处理口径。

### `void arkrtos_port_task_set_tp(unsigned long stack_ptr, unsigned long t`

```c
void arkrtos_port_task_set_tp(unsigned long stack_ptr, unsigned long tp) {
```

**把初始栈帧里的 TP（$r2）写成给定值**
- `stack_ptr`：arkrtos_port_stack_init() 返回的帧指针
- `tp`：TLS 块起始地址
帧偏移 8 就是上下文里保存 $tp 的那一格（见
arkrtos_context.S 顶上的帧表）；第一次 ertn 进用户态时由
`ld.d $tp, ...` 还原。装载器在 PT_TLS 存在时调用这里，于是
程序第一句就可能读到的 __thread 变量已经是真值。
关档时本函数整段不编译：默认镜像与符号表逐字节不变。

### `void arkrtos_port_start_timer(uint32 tick_period_us) {`

```c
void arkrtos_port_start_timer(uint32 tick_period_us) {
```

**启动节拍定时器**
- `tick_period_us`：节拍周期（微秒）
TCFG 是自动重装的周期定时器（Periodic 位），硬件负这个责，
异常处理里只需要清 TICLR 并调内核节拍处理。
定时器中断的使能位（ECFG.LIE[11]）也在这里才放行 —— 与 RISC-V
版同一顺序：irq_init() 只开全局中断，节拍在调度数据结构就绪后
才允许进来。

### `la_frame_word *la_switch_inline(la_frame_word *frame) {`

```c
la_frame_word *la_switch_inline(la_frame_word *frame) {
```

**就地切换的 C 半段（由 arkrtos_context.S 的立即切换路径调用）**
- `frame`：刚构造好的当前帧
**返回**：要恢复的帧；不需要切换时原样返回
> 说明：这里还有一道栈帧合法性闸门：next_sp 必须落在内核 RAM 窗内且按
16 字节对齐，否则拒绝切换并计数（不拿野指针去 ld.d）。

### `void la_switch_inline_finish(void) {`

```c
void la_switch_inline_finish(void) {
```

**就地切换在 ertn 之前的最后一步（由 arkrtos_context.S 调用）**
就地切换路径的 C 栈在 ertn 之后就被丢弃（ERA 指向
arkrtos_port_switch_task_inline 的返回地址），所以新任务头上
"把内核锁拿回它被换下时的深度"必须在这里完成，不能等回到 C。
只在真的换了帧（s_pg_commit）时调：没换人时本核仍是原任务，
它的锁深度没动过。

### `static void la_fatal_dump(la_frame_word *frame) {`

```c
static void la_fatal_dump(la_frame_word *frame) {
```

**致命异常时把出错上下文的寄存器打出来**
ERA/ESTAT/BADI 只说明「在哪条指令、什么类型的错」，要定位「为什么」
还得看出错那一刻的通用寄存器。帧指针由 eentry 传进 la_trap_c，
这里直接从帧里取，不必再读硬件寄存器（那几个早被本函数改掉了）。
本函数只在致命路径上调用，不影响正常路径的性能与时序。
- `frame`：出错上下文保存的帧

### `static int32 la_fault_sig_from_ecode(uint32 ecode) {`

```c
static int32 la_fault_sig_from_ecode(uint32 ecode) {
```

**App（PLV3）故障的统一收尾：记录 → 交内核恢复 → 不返回**
与 RISC-V 的 arkrtos_port_fault_dispatch() 同一语义：
内核的 arkrtos_cpu_fault_handler() 负责计数、按崩溃策略
决定「重建栈帧重启」还是「禁用该 App」，并返回下一个要跑的
帧；本函数只负责把它恢复起来。
帧在这里已经是内核态产物（可能是重建后的新帧），不再回到
出错的那条指令。

### `void la_app_fault_c(la_frame_word *frame, uint32 ecode) {`

```c
void la_app_fault_c(la_frame_word *frame, uint32 ecode) {
```

**从 eentry 抓到的 App 故障（PPI / IPE / 其它）**
- `frame`：eentry 压好的帧（在 App 自己的栈上）
- `ecode`：ESTAT.Ecode
> 说明：不返回。调用者（arkrtos_context.S 的 la_app_fault_switch）已经先把
sp 换到静态故障栈 la_fault_stack：本函数末尾会走
arkrtos_task_recover_pending() -> arkrtos_task_stack_init()，那一步
把**整个任务栈**重填一遍，若还跑在 App 栈上，自己的 C 帧就被抹掉
（RV32 移植踩过，见 c05f1a6）。帧本身（frame 参数）仍在 App 栈上，
所以下面要先把要用的字段取成局部量。

### `void la_refill_c(void) {`

```c
void la_refill_c(void) {
```

**TLB 重填的处理（由 arkrtos_context.S 的 tlb_refill_entry 调入）**
硬件进这条入口时：不保存任何通用寄存器、CRMD.DA=1、PG=0、
PLV=0、IE=0，出错的信息只在 TLBRBADV / TLBRERA / TLBRPRMD 里。
所以入口第一件事是换到静态故障栈（被打断的 sp 本身就可能是坏的）。
两种来源必须分开：
- TLBRPRMD.PPLV != 0：App 摸了未映射地址 ⇒ 正常保护，记一条并恢复；
- PPLV == 0：内核自己摸了未映射地址 ⇒ 移植 bug，直接停机，
绝不能拿「重启任务」把它掩掉（那会让 bug 变成随机重启）。
**恢复时必须写 TLBRERA/TLBRPRMD**：ertn 看到 TLBRERA.ISTLBR=1 就
走重填的返回分支，只认这对镜像 CSR，并把 CRMD.DA 清 0、PG 置 1。
写错了的症状是「ertn 回到出错的那条指令」——无限重填。

### `int32 la_refill_demand_c(void) {`

```c
int32 la_refill_demand_c(void) {
```

**refill 入口在按需档下的 C 入口（由 arkrtos_context.S 调入）**
**返回**：1 = 条目已装好，汇编侧恢复被打断的全部寄存器后 ertn 回原指令；
0 = 不是这一档能处理的（调用方落回 la_refill_c，那条不返回）
与 la_refill_c() 的关键差别：**它要回到出错的那条指令**。
la_refill_c() 的出口只有「换到另一个任务」和「停机」两种，
所以它不需要、也从来没有保存过通用寄存器；按需缺页必须回到原
指令重试，因此保存/恢复放在汇编入口里（见 arkrtos_context.S
的 tlb_refill_entry），这里只负责装条目。
TLBRERA / TLBRPRMD 一个字都不碰：ertn 会按 TLBRERA.ISTLBR=1
回到 era 并把 CRMD.DA/PG 恢复成分页态。

### `static const char *la_ecode_name(uint32 ecode) {`

```c
static const char *la_ecode_name(uint32 ecode) {
```

**异常码的短名（只用于打印，不参与判定）**

### `static int32 la_write_fault_handle(uint32 ecode, uint32 estat, la_fram`

```c
static int32 la_write_fault_handle(uint32 ecode, uint32 estat, la_frame_word **p_frame) {
```

**写类故障（PIS/PME）的统一处置：mprotect 判据在 COW 之前**
- `ecode`：异常码（只有 2 = PIS「写无效页」与 4 = PME「写只读页」归这里管）
- `estat`：ESTAT 原值（PLV0 致命路径打印用）
- `p_frame`：入: 当前帧；出: 若已换成别的任务的帧则改写
**返回**：0 = 不归这里管（调用方继续走 App 故障/致命路径）
1 = 已就地处置（COW 已复制 / 任务已被摘掉但帧未换），出口按原帧结算
2 = 任务已被摘掉且帧已换成别的任务
**引导核与次核共用这一份判据**。次核原来没有 COW 分支，后果是
fork 出来的子进程在次核上写自己的 COW 页时直接致命停机
（2026-12-07 实测 estat=40000 ecode=0x4，badi 解出 st.w）。
一处实现、两份入口 —— 两条 trap 路径各写一份必然慢慢分叉，
而分叉出来的错误只在「任务恰好被分到另一颗核」时出现。
顺带纠正一处易误读的地方：LoongArch 把「写只读页」报成两种码，
V=0 是 PIS(2)、V=1 且 WE=0 是 PME(4)。COW 条目是后者 ——
只认 2 会把它当成越权写打进致命路径。
mprotect 的违规写**必须排在 COW 前面判**：只读条目上的一次写，若
那是 mprotect 要的只读，交给 COW 就等于把一次明确的拒绝变成一次
悄悄成功的复制。处置按 Linux 的默认动作：终止该任务（SIGSEGV 语义），
**不重启** —— 重启会回到同一条违规指令上，成为无限重启。
> 说明：本函数**不碰 s_pg_commit**：那是「引导核 la_switch_prepare 的交接
暗号」，只有引导核的 la_trap_c 出口会消费它；次核走的是
arkrtos_smp_sched_prepare 装窗口。次核若在这里置位，会在自己放锁
之后被引导核的下一次出口误读成「我也换了帧」。由调用方按返回值置位。

### `la_frame_word *la_trap_c(la_frame_word *frame) {`

```c
la_frame_word *la_trap_c(la_frame_word *frame) {
```

**异常帧的统一 C 入口**
- `frame`：当前上下文保存的帧指针（eentry 里由 s0 传入）
**返回**：要恢复的帧指针：发生任务切换时换成另一个任务的帧，否则原样返回
三条路径：
- 中断（Ecode = 0）：本移植只用定时器（IS bit11），清 TICLR 后
交给内核节拍处理；
- syscall（Ecode = 0xB = SYS）：ERA += 4 后进 SVC_Server；
- 其余 Ecode 一律按致命异常处理（报 Ecode/ESTAT/ERA 后停机，
不做假恢复）。
出口处结算 s_switch_pending：这是「没有软中断」的补偿点。

### `la_frame_word *la_smp_trap_c(la_frame_word *frame, uint32 cpu) {`

```c
la_frame_word *la_smp_trap_c(la_frame_word *frame, uint32 cpu) {
```

**次核异常的统一 C 入口（只在调度分核打开时存在）**
- `frame`：次核入口在被打断上下文栈上压好的 256 字节帧
- `cpu`：本核号（汇编按 CSR.TID 传入）
**返回**：要 ertn 回去的帧指针（定时器路径可能换成另一个任务的帧）
三条路径，全都只用"本核"状态：
- 定时器中断：清 TICLR → 本核计一拍 → 调度器决定下一个帧；
- IPI：清挂起 → 默认处理函数（计数，应用可覆盖强符号）；
- 其余一律致命：次核不许发 SVC（对象表/文件系统/同步对象都没有
跨核保护），也不做 App 故障恢复（那套页表与窗口逻辑属于 CPU0）。
绝不把次核的 SYS 静默放行——放过去就是数据竞争，报错停机是唯一
诚实的处理。

### `void arkrtos_port_smp_trap_leave(void) {`

```c
void arkrtos_port_smp_trap_leave(void) {
```

**次核异常出口：真正离开本核 trap 栈时归还 s_in_trap**
与 la_smp_trap_c() 入口的 s_in_trap++ 配对。必须由汇编在
arkrtos_smp_sched_prepare() 之后、`move $sp, $s1` 之前调用 ——
那之前 sp 还在本核静态 trap 栈上，之后 sp 已经是目标任务的帧
（可能落在尚未安装的 App 窗口里）。详见 la_smp_trap_c 出口注释。

### `ARKRTOS_WEAK void arkrtos_port_irq_init(void) {`

```c
ARKRTOS_WEAK void arkrtos_port_irq_init(void) {
```

**安装异常入口并打开全局中断**
三件事：
1) EENTRY = eentry（异常入口只有这一个，Ecode 全在 ESTAT 里）；
2) 清 TICLR，避免复位值留下挂起位；
3) CRMD.IE = 1 —— 相当于 Cortex-M 复位后 PRIMASK 为 0。
定时器中断使能（ECFG.LIE[11]）**不**在这里开：那时内核的调度
数据结构还没初始化，节拍在 trap 里改调度状态是不安全的。

## kernelsrc/port/riscv/rv32imac/arkrtos_port.c

**Ark RTOS RISC-V RV32IMAC 移植层实现**
实现 arkrtos_hal.h 声明的全部硬件抽象接口。目标平台是 QEMU 的
`virt` 机器（单 hart、M 模式、CLINT + 16550 UART），但本文件里
只有「内核移交点」与 CLINT 地址是平台相关的，其余都是 RISC-V

### `void arkrtos_port_plic_enable(uint32 irq, uint32 prio) {`

```c
void arkrtos_port_plic_enable(uint32 irq, uint32 prio) {
```

**打开一个 PLIC 中断源（优先级 > 0 + 使能位 + 阈值放行）**
- `irq`：中断号（virt 机器：UART0 = 10，UART1 = 11，VIRTIO = 1..8）
- `prio`：优先级 1..7，0 表示永久关闭
> 说明：阈值固定为 0（= 只要优先级 > 0 就放行）。做优先级分组需要它，
但这套内核的中断优先级在 ARM 侧是 NVIC 的寄存器，语义不通用，
所以这里不假装支持抢占级。

### `void arkrtos_port_plic_disable(uint32 irq) {`

```c
void arkrtos_port_plic_disable(uint32 irq) {
```

**关闭一个 PLIC 中断源**

### `static void rv_plic_dispatch(void) {`

```c
static void rv_plic_dispatch(void) {
```

**外部中断分发：claim -> 板级处理 -> complete**
必须先 claim 拿到 id、处理完再 complete，否则同一源会一直
挂起（电平触发），trap 退不出去。

### `uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect,`

```c
uint32 arkrtos_port_atomic_cas(volatile uint32 *p_addr, uint32 expect, uint32 new_value) {
```

**比较并交换（LR/SC 实现）**
QEMU 的 rv32 带 A 扩展，`lr.w` / `sc.w` 是真原子指令，不需要
退化成「关中断近似」。单核下关中断也算正确，但这套写法在 SMP
上同样成立，将来换多 hart 时不用重写。

### `void rv_smp_trap_c(uint32 mcause) {`

```c
void rv_smp_trap_c(uint32 mcause) {
```

**次核异常入口的 C 部分（由 arkrtos_context.S 的 rv_smp_trap_entry 调用）**
次核只认一种来源：机器软件中断（msip = IPI）。其余原因一律按
致命异常处理并停机——次核没有可用的内核状态（共享的 s_in_trap、
g_rv_next_mpp、中断栈都是主核一份），把它放进完整 trap 分派
只会在别人的状态上乱写。
> 说明：次核不开机器定时器中断（mie.MTIE 保持 0），所以不会有「次核 tick」。

### `uint32 arkrtos_port_syscall_num(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_syscall_num(void *p_exc_ctx) {
```

**从 trap 帧里取系统调用号**
RISC-V 的 `ecall` 没有立即数字段（ARKRTOS_ARCH_SVC_NUM_BITS = -1），
号由约定寄存器携带：本移植用 a7，与 Linux/RISC-V 的习惯一致。

### `uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {`

```c
uint32 arkrtos_port_linux_syscall_num(void *p_exc_ctx) {
```

**Linux/RISC-V ABI 的系统调用号（a7）**
本移植的 Ark 服务号本来就走 a7。两个 ABI 共用同一寄存器与同一条
`ecall`，只能按号段让位：0x10..0x23 是 Ark 自己的服务号
（ARKRTOS_SVC_LOG .. ARKRTOS_SVC_USHELL_RET），永远归 Ark；
其余号交给 Linux 表，不认识的由兼容层回 -ENOSYS，不会静默当成功。

### `uint32 arkrtos_port_enter_critical(void) {`

```c
uint32 arkrtos_port_enter_critical(void) {
```

**进入临界区，返回进入前的 mstatus（只关心 MIE 位）**
用 csrrc 一次完成「读旧值 + 清 MIE」，比先读后写少一条指令，
也不会被两条指令之间的中断打断。

### `void arkrtos_port_switch_task(void) {`

```c
void arkrtos_port_switch_task(void) {
```

**触发一次任务切换**
置 CLINT 软件中断挂起位。这是 RISC-V 里 PendSV 的对应物：
- 在中断上下文里调用：此刻 mstatus.MIE = 0，中断被挂起，
等 mret 之后立刻进 trap → 切换，不会在 tick 处理中途换栈；
- 在线程上下文里调用：立刻进 trap 完成切换。
两种情形都与内核「置挂起、稍后切」的假设一致。

### `void arkrtos_port_set_thread_priv(uint32 is_priv) {`

```c
void arkrtos_port_set_thread_priv(uint32 is_priv) {
```

**设定「下一次 mret 回到哪个特权级」**
- `is_priv`：非 0 = 内核任务（M 模式），0 = App 任务（U 模式）
本函数在 trap 处理程序里被调用（切换路径），此刻 CPU 已在 M 模式，
所以改的是「即将恢复的任务」而不是自己。真正的落笔位置是汇编恢复
半段的 mstatus.MPP —— 见 arkrtos_context.S 的注释。
不在 C 里直接改帧的原因：arkrtos_sched_activate() 返回的帧指针
要到它返回之后才拿到，而本函数是在它内部被调用的。

### `unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*`

```c
unsigned long arkrtos_port_stack_init(unsigned long stack_top, void (*entry)(void)) {
```

**构造任务初始 trap 帧**
- `stack_top`：栈顶（高地址）
- `entry`：任务入口
**返回**：帧指针（存入 task->stack_ptr）
帧格式与 arkrtos_context.S 完全一致。任务第一次被恢复时会走
「trap_entry 的恢复半段」：mepc←entry、mstatus←0x1880、sp←stack_top，
然后 mret 跳进任务，此时 MIE 已经打开。
ra 置 0：任务函数返回就等于跳到 0 取指，会立刻进致命异常，
与 Cortex-M 版（LR=0）同一处理口径。
gp 取当前内核上下文里的值（start.S 设好了 __global_pointer$），
否则链接器的 gp 相对松弛在小任务里会读到错误地址。

### `void arkrtos_port_start_timer(uint32 tick_period_us) {`

```c
void arkrtos_port_start_timer(uint32 tick_period_us) {
```

**启动节拍定时器**
- `tick_period_us`：节拍周期（微秒）
用 CLINT 的 mtimecmp 做「下一次比较」：每进一次定时器中断就
重装 mtime + s_tick_counts，硬件负不了这个责，由 riscv_trap_c 补。

### `uint32 *riscv_trap_c(uint32 *frame) {`

```c
uint32 *riscv_trap_c(uint32 *frame) {
```

**trap 帧的统一 C 入口**
- `frame`：当前上下文保存的帧指针（trap_entry 里由 tp 传入）
**返回**：要恢复的帧指针：发生任务切换时换成另一个任务的帧，否则原样返回
三条路径：
- 机器定时器中断（0x80000007）：重装 mtimecmp 后交给内核节拍处理；
- 机器软件中断（0x80000003）：清挂起位，做一次调度决策；
- 环境调用（11 = M 模式 ecall）：mepc + 4 后进 SVC_Server。
其余原因一律按致命异常处理（打印后停机，不做假恢复）。

### `ARKRTOS_WEAK void arkrtos_port_irq_init(void) {`

```c
ARKRTOS_WEAK void arkrtos_port_irq_init(void) {
```

**安装异常入口并打开 M 模式中断**
三件事：
1) mtvec = trap_entry（直接模式，基址 4 字节对齐）；
2) mie 打开 MSIE（软件中断，任务切换用）与 MTIE（定时器节拍）；
3) mstatus.MIE = 1 —— 相当于 Cortex-M 复位后 PRIMASK 为 0。
不在这里打开的话，switch_enable 置的软件中断永远不会被取走，
第一个任务也就永远启动不了。

### `int32 arkrtos_port_mpu_encode(arkrtos_arch_mpu_t *p_mpu, uint32 idx, u`

```c
int32 arkrtos_port_mpu_encode(arkrtos_arch_mpu_t *p_mpu, uint32 idx, uint32 base, uint32 size, arkrtos_mpu_mem_t mem) {
```

**把一个区域编码进任务上下文（不碰硬件）**
只算 pmpaddr / pmpcfg 两个数。写 CSR 在 set_app() 里做，
因为切换时必须「先关后写」，中间态不能让 U 模式看到。

### `void arkrtos_port_mpu_set_app(const arkrtos_arch_mpu_t *p_mpu) {`

```c
void arkrtos_port_mpu_set_app(const arkrtos_arch_mpu_t *p_mpu) {
```

**把一份任务上下文写进 PMP**
顺序很关键：先把所有 entry 关掉，再写 pmpaddr，最后一次性写
pmpcfg。反过来的话，U 模式可能在「新地址 + 旧属性」的窗口里
访问到一块本来不该给它的内存。
传 0 表示「没有可给 U 模式的东西」——idle 任务与未配置的任务用它。

### `void arkrtos_port_mpu_set_region(uint32 rom_addr, uint32 rom_size, uin`

```c
void arkrtos_port_mpu_set_region(uint32 rom_addr, uint32 rom_size, uint32 ram_addr, uint32 ram_size) {
```

**捕获空闲任务的保护上下文（与 M4 移植同名接口的语义对齐）**
本目标上空闲任务跑 M 模式，不需要任何 U 模式权限，所以这里
只接收参数不建 region。

### `void arkrtos_port_fault_dispatch(uint32 mcause, uint32 from_priv) {`

```c
void arkrtos_port_fault_dispatch(uint32 mcause, uint32 from_priv) {
```

**访问异常的实际处理体**
- `mcause`：硬件原因号（1/5/7）
- `from_priv`：出事时的特权级（0=U，3=M）
入口是汇编的 rv_fault_enter：它先把 sp 换成 rv_fault_stack_top_addr，
再 tail 进来。换栈的理由只有一个但很硬：内核的故障恢复会重建
肇事任务的栈（整段填 0xcdcdcdcd），如果处理程序还在那段栈上跑，
重建一完成，处理程序自己取回的 ra 就是填充图案，返回就飞了。
本函数永不返回：要么装上下一个任务的上下文（resume_task），
要么停机等调试器。

## kernelsrc/sdk/app_sdk/arkrtos_app_main.c

**Ark RTOS App SDK - 入口与退出胶水**
入口是**用户自己写的标准 C `main()`**：
#include <stdio.h>
int main(void)

### `void arkrtos_app_exit(int code) {`

```c
void arkrtos_app_exit(int code) {
```

**标准 C 的退出路径：结束当前线程（带退出码）**
- `code`：退出码；ARKRTOS_USE_EXIT_CODE=1 时交给内核（SVC 0x1B/4），
之后 shell 的 exec / wait 能读到；关档时忽略，行为与之前的
普通退出逐位相同
> 说明：不会返回。App 的其它线程不受影响。

## kernelsrc/sdk/app_sdk/arkrtos_stdio.c

**Ark RTOS App / 小程序 SDK - 标准 C 控制台输出**
让用户源码里最常见的这几句直接可用：
#include <stdio.h>
printf("Hello, World!\n");

### `static void stdio_out(const char *s) {`

```c
static void stdio_out(const char *s) {
```

**把一段文本送到内核控制台，`'\n'` → `"\r\n"`**
- `s`：NUL 结尾字符串（可为 NULL）
> 说明：分段发送：每段不超过 ARKRTOS_STDIO_CHUNK 字节，因为内核 SVC 0x1A
子命令 3 会拒收 128 字节及以上的串。分段是按字节边界切的，切点只可能
落在两个完整字节之间，不会把 `"\r\n"` 拆坏（`'\r'` 先入缓冲）。

### `int printf(const char *fmt, ...) {`

```c
int printf(const char *fmt, ...) {
```

**格式化并输出到内核控制台（标准 C `printf` 语义）**
**返回**：写入的字符数（不含结尾 NUL）；被截断时返回实际格式化的字符数

### `int puts(const char *s) {`

```c
int puts(const char *s) {
```

**输出字符串并追加换行（标准 C `puts` 语义）**
**返回**：成功返回非负数，参数为空返回 -1

### `int putchar(int c) {`

```c
int putchar(int c) {
```

**输出单个字符（标准 C `putchar` 语义）**
**返回**：写出的字符；参数为 EOF 时返回 EOF

## kernelsrc/sdk/app_sdk/tests/test_stdio_host.c

**App / 小程序 SDK 的 `printf` / `puts` / `putchar` 宿主门禁**
编 `kernelsrc/sdk/app_sdk/arkrtos_stdio.c`，用一份桩替换
`arkrtos_shell_print()`（板上是 SVC 0x1A），把送出去的字节收进缓冲，
再逐字节与期望值比对。

### `static void cap_reset(void) {`

```c
static void cap_reset(void) {
```

**清空捕获缓冲，并把它当作"一个屏幕"的开始**

### `static int cap_len(void) {`

```c
static int cap_len(void) {
```

**捕获内容里有多少个字节**

## kernelsrc/sdk/driver_sdk/arkrtos_driver_sdk.h

**Ark RTOS Driver SDK - 驱动开发接口**
驱动有两种部署形态，注册/注销/计数接口相同，
驱动代码不需要区分自己是哪种形态：
由宏 ARKRTOS_DRV_USER_MODE 选择：

### `typedef int32 (*arkrtos_hwsafe_fn)(void *obj, uint32 owner);`

```c
typedef int32 (*arkrtos_hwsafe_fn)(void *obj, uint32 owner);
```

**Hardware safe-state ("will") callback a driver declares for a device**
- `obj`：the device instance that was opened (driver private struct; hdr first)
- `owner`：the (already dead) task that owned it; for logging only
**返回**：0 = brought to its safe state; non-zero = the driver reports failure
`@warning Runs from the task-exit / fault-recovery path, possibly with`
interrupts masked. Must be non-blocking (bounded register / GPIO
writes only - no wait, no delay, no SVC, no filesystem or Flash)
and idempotent. See docs/App崩溃硬件安全与遗言机制.md.

## kernelsrc/sdk/mini_sdk/arkc/arkrtos.h

**小程序 SDK 的 arkc 版最小内核声明（只够编 miniapp）**
这份头为什么存在：`sdk/mini_sdk/arkrtos_mini_main.c` 里写的是
`#include "arkrtos.h"`，而完整的那一份（`kernelsrc/include/arkrtos.h`）
把内核对外的一整套类型、SVC 门面、日志接口都摊开，编进小程序时：

### `void arkrtos_thread_exit(void);`

```c
void arkrtos_thread_exit(void);
```

**结束当前小程序，把代码块与 RAM 块交还给内核**
> 说明：实现见 sdk/mini_sdk/arkc/arkrtos_mini_rt_arkc.c：SVC 0x1B 子命令 3，
与 app_sdk 的 arkrtos_oslib.c 是同一条。

## kernelsrc/sdk/mini_sdk/arkc/arkrtos_mini_rt_arkc.c

**小程序 SDK 的 arkc 运行时：POSIX 控制台写出 + 线程退出**
这个小程序为什么需要它，而 Keil / GCC 的小程序不需要：
Keil / GCC 的小程序把 `sdk/app_sdk/arkrtos_oslib.c` 链接进来，
那份门面把内核的每一个服务都封成 SVC 调用。arkc 编得动它（实测

### `int write(int fd, const void *buf, unsigned int len) {`

```c
int write(int fd, const void *buf, unsigned int len) {
```

**POSIX write：fd 1/2 写控制台，其余返回 -1**
**返回**：实际交给内核的字节数（= len），失败 -1
> 说明：已知限制：控制台接口按 NUL 结尾字符串输出，所以负载里出现 0 字节时
只有它之前的部分会出来。往控制台打二进制本来就没有意义，这里不假装
支持（不转义、不拆分），如实记在文档里。

### `void _exit(int code) {`

```c
void _exit(int code) {
```

**POSIX _exit：小程序没有进程，交还自己占的两块 RAM**
> 说明：与 app_sdk 的 arkrtos_thread_exit() 是同一条 SVC。main() 正常返回时
由启动桩调用它，程序里显式调用也合法（提前结束）。

### `void arkrtos_thread_exit(void) {`

```c
void arkrtos_thread_exit(void) {
```

**App SDK 的退出接口，供 sdk/mini_sdk/arkrtos_mini_main.c 使用**
> 说明：那个文件按 SDK 约定调 arkrtos_thread_exit()。Keil / GCC 的小程序由
oslib 提供它；arkc 的小程序由本文件提供，语义完全相同。

### `int arkrtos_mini_printf_words(const char *fmt, const u32 *w) {`

```c
int arkrtos_mini_printf_words(const char *fmt, const u32 *w) {
```

**printf 的格式化主体：按格式串从 w[] 里取参数**
- `fmt`：格式串
- `w`：12 个字：w[0] 是格式串本身（桩一起落进槽里），参数从 w[1] 起
**返回**：写出的字符数
> 说明：只给本文件的 printf 桩调用，不要直接call

## kernelsrc/sdk/mini_sdk/arkc/stdio.h

**小程序 SDK 的 POSIX 控制台输出子集（arkc 版）：printf / puts / putchar**
这里只有「打印到控制台」这一件事，目的是让一份标准写法的程序
（`#include <stdio.h>` + `printf("...")` + `int main(void)`）原样
在板上编出来跑。文件、格式化输入、缓冲区管理一概没有。

### `int printf(const char *fmt, ...);`

```c
int printf(const char *fmt, ...);
```

**按格式串输出到控制台**
- `fmt`：格式串，支持的转换见文件头
**返回**：写出的字符数
> 说明：一次调用最多 8 个参数（含格式串）。格式化结果按 96 字节一段写出，
不会因为调用方的缓冲而截断。

### `int puts(const char *s);`

```c
int puts(const char *s);
```

**输出一个字符串再加一个换行**
**返回**：非负值（成功）／-1（空指针）
> 说明：与 C 库一致：换行由 puts 加，字符串本身不要带。

### `int putchar(int c);`

```c
int putchar(int c);
```

**输出一个字符**
- `c`：要输出的字符（只用低 8 位）
**返回**：写出的字符（即 c）

## kernelsrc/sdk/mini_sdk/arkc/unistd.h

**小程序 SDK 的 POSIX 控制台子集（arkc 版）**
这里只有一件事：让「标准 POSIX 的 hello world」原样编译。
和 `kernelsrc/sdk/posix/unistd.h` 的关系：那一份是 **App SDK**
的完整兼容层，`write` 会被映射到 `arkrtos_posix_write()`，后面拖着

### `int write(int fd, const void *buf, unsigned int len);`

```c
int write(int fd, const void *buf, unsigned int len);
```

**把 buf 里的 len 个字节写到标准流**
- `fd`：1 或 2（都写同一个控制台）；其它值返回 -1
**返回**：交给内核的字节数（= len），失败 -1
> 说明：控制台接口收 NUL 结尾字符串，负载里的 0 字节会截断这一块输出；
往终端打二进制不在支持范围内（见 arkrtos_mini_rt_arkc.c 的说明）。

### `void _exit(int code);`

```c
void _exit(int code);
```

**结束本小程序，把代码块与 RAM 块交还内核**
> 说明：等价于 main() 正常返回；调用后不会再回到本程序。

## kernelsrc/sdk/mini_sdk/arkrtos_mini_main.c

### `#if defined(__ARK_CC__) #error "arkc: do not add mini_main.c; write in`

```c
#if defined(__ARK_CC__) #error "arkc: do not add mini_main.c; write int main(void) in your own source instead" #endif
```

**Ark RTOS 小程序 SDK - 入口与退出胶水（Keil / GCC 档）**
入口是**用户自己写的标准 C `main()`**：
#include <stdio.h>
int main(void)
{
printf("Hello, World!\n");
return 0;
}
启动桩（`arkrtos_mini_start.s` / `arkrtos_mini_start_gcc.s`）完成
`.data` 初值拷贝与 `.bss` 清零后直接调用 `main()`。SDK **不再
提供 `main()`**，也不再要求用户写 `MiniMain()`。
返回语义：小程序是"跑完就退"的一次性程序，`main` 返回（或调用
`exit()`）即结束任务，内核立刻归还代码块与 RAM 块——与标准 C
的进程退出一致。`ARKRTOS_USE_EXIT_CODE=1` 的构建里 `main` 的返回
值一路变成任务退出码（SVC 0x1B/4），shell 的 `wait <task id>` 能
读到；关档时忽略码、行为与改动前逐位相同。小程序没有"父进程"，
所以这个码是**旁观者读数**，不会有人被唤醒。
arkc 档**不要编这个文件**：arkc 的入口同样是工程自己的
`int main(void)`，但它的退出由启动桩
（`arkrtos_mini_start_arkc.c`）负责，不需要这里的胶水；更重要的
是 arkc 把每个 `.c` 编成自包含对象，同一翻译单元内的调用在汇编期
就绑死，多一份骨架只会让入口静默失效。这里直接 `#error`。

### `void arkrtos_mini_exit(int code) {`

```c
void arkrtos_mini_exit(int code) {
```

**标准 C 的退出路径：结束当前小程序任务（带退出码）**
- `code`：退出码；ARKRTOS_USE_EXIT_CODE=1 时交给内核（SVC 0x1B/4），
shell 的 wait 能读到；关档时忽略，行为与之前的普通退出逐位相同
> 说明：不会返回。内核在任务退出钩子里归还代码块与 RAM 块。

## kernelsrc/sdk/posix/arkrtos_libc_glue.c

**Wire the toolchain C library's bottom end to the kernel: printf works.**
The compatibility layer in this directory gives a program the POSIX
names. This file is the other half: it makes the names it does *not*
re-implement - the C library's own `printf`, `puts`, `strcpy`,

### `static void glue_open(void) {`

```c
static void glue_open(void) {
```

**Open the console once, on first use.**
> 说明：A failure is remembered on purpose: retrying on every byte would turn
one missing device into thousands of SVC calls, and the answer will
not change by itself.

### `void arkrtos_stdio_init(void) {`

```c
void arkrtos_stdio_init(void) {
```

**Prepare stdio. Optional - the first output call does it too.**

### `int arkrtos_stdio_ready(void) {`

```c
int arkrtos_stdio_ready(void) {
```

**1 while the console is usable**

### `static int glue_write(const unsigned char *buf, unsigned len) {`

```c
static int glue_write(const unsigned char *buf, unsigned len) {
```

**Write a byte run to the console; returns bytes written or -1**

### `int fputc(int ch, FILE *f) {`

```c
int fputc(int ch, FILE *f) {
```

**The one hook every printf-family call funnels through.**
> 说明：Returning EOF on a failed write is the only honest answer: claiming
the character went out would hide a console that is not there.

### `void _ttywrch(int ch) {`

```c
void _ttywrch(int ch) {
```

**Char-by-char console output (used by debuggers and some library paths)**

### `int fgetc(FILE *f) {`

```c
int fgetc(FILE *f) {
```

**Input side.**
> 说明：There is no stdin on this board: no line discipline, no echo, and the
console belongs to whoever opened it. Reporting end of input is the
truthful answer; inventing a blocking read here would take the
console away from the shell without saying so.

### `void arkrtos_glue_exit(int code) {`

```c
void arkrtos_glue_exit(int code) {
```

**Process exit: end the calling thread.**
`main` 返回与 `exit()` 在标准 C 里是同义语——进程结束。板上没有进程，
只有任务，所以这里结束调用线程（SVC 0x1B 子命令 3），由内核回收它的
栈；本 App 的其它线程继续运行。
这里**不能**改成"挂起任务等一会儿"：那会让 `return 0` 变成"永远不退"，
与 `arkrtos_app_main.c` / `arkrtos_mini_main.c` 给出的语义不一致，
而用户写的是一段标准 C 程序。
> 说明：本文件提供 `_sys_exit` / `_exit`，`arkrtos_app_main.c` 也提供，
两者不要编进同一个工程（用 libc_glue 的工程就不需要 app_main.c）。

### `static int glue_streq(const char *a, const char *b) {`

```c
static int glue_streq(const char *a, const char *b) {
```

**NUL terminated string equality, without <string.h>: this file is**
the bottom of the C library and should not depend on it.

### `int _sys_istty(FILE *f) {`

```c
int _sys_istty(FILE *f) {
```

**1 = interactive terminal, so the library goes through fputc/fgetc.**
That is the path we want: unbuffered, one byte per write.

### `int _sys_seek(FILE *f, long pos) {`

```c
int _sys_seek(FILE *f, long pos) {
```

**A console has no file position, so it cannot be seeked.**

### `int _sys_ensure(FILE *f) {`

```c
int _sys_ensure(FILE *f) {
```

**Flush request. Output is unbuffered, so there is nothing to do.**

### `long _sys_flen(FILE *f) {`

```c
long _sys_flen(FILE *f) {
```

**Length is unknown for a console stream.**

## kernelsrc/sdk/posix/arkrtos_posix.c

### `#include <stdarg.h> #include "arkrtos_posix.h" #include "arkrtos_win_c`

```c
#include <stdarg.h> #include "arkrtos_posix.h" #include "arkrtos_win_compat.h" #include "arkrtos_features.h"  /* feature gates: ARKRTOS_USE_POSIX */ #include "arkrtos_net_abi.h"   /* wire contract of SVC 0x1E (sockets) */ #include "arkrtos_svc_call.h"  /* ARKRTOS_SVC_DECL_1 for the call itself */
```

**Ark RTOS POSIX compatibility layer - implementation.**
Three blocks, in this order:
1. errno        - one cell per thread, addressed through SVC 0x1B
2. heap         - first fit arena with coalescing, in App RAM
3. the facades  - pthread / semaphore / mqueue / unistd / time
pthread_create deserves a word. The kernel thread service takes a
bare "void (*)(void)", while POSIX hands over a start routine plus
an argument. The bridge is a trampoline plus one slot per thread:
the creator builds the slot, then starts the thread, and only then
releases a start gate semaphore. The trampoline finds its own slot
through the kernel task id - which is why thread creation cannot
simply run and hope the slot is filled in: the gate makes the
ordering explicit instead of relying on luck with preemption.
`@author xw`

## kernelsrc/sdk/posix/arkrtos_posix_types.h

**Base POSIX types for the Ark RTOS compatibility layer.**
Kept in one place so every POSIX header agrees on the width of
ssize_t / off_t / time_t. The widths are fixed (int32 / uint32)
because Ark RTOS is a 32-bit only kernel and pretending otherwise

### `#define ARKRTOS_CLOCK_REALTIME   0 #define ARKRTOS_CLOCK_MONOTONIC  1`

```c
#define ARKRTOS_CLOCK_REALTIME   0 #define ARKRTOS_CLOCK_MONOTONIC  1
```

POSIX clock ids. Only MONOTONIC is backed by anything here: Ark RTOS has a
boot relative tick, there is no wall clock, so REALTIME is aliased to it
rather than reported as a different (and wrong) time base.

## kernelsrc/sdk/posix/arpa/inet.h

**Byte order and IPv4 text helpers for Ark RTOS Apps.**
All four conversions are userspace arithmetic - the kernel is not
involved - so they behave exactly as the names promise and cost
nothing but a few instructions.

### `in_addr_t    arkrtos_posix_inet_addr(const char *cp);`

```c
in_addr_t    arkrtos_posix_inet_addr(const char *cp);
```

"127.0.0.1" -> network order address, or INADDR_NONE on a bad string.

### `char        *arkrtos_posix_inet_ntoa(struct in_addr in);`

```c
char        *arkrtos_posix_inet_ntoa(struct in_addr in);
```

Network order address -> text, in a static buffer this call owns.

### `int          arkrtos_posix_inet_pton(int af, const char *src, void *ds`

```c
int          arkrtos_posix_inet_pton(int af, const char *src, void *dst);
```

af must be AF_INET; returns 1 on success, 0 on a bad address, -1 with
errno=ENOSYS for a family this layer does not have.

### `const char  *arkrtos_posix_inet_ntop(int af, const void *src, char *ds`

```c
const char  *arkrtos_posix_inet_ntop(int af, const void *src, char *dst, socklen_t dst_size);
```

The reverse; dst_size must be at least 16 bytes for AF_INET.

## kernelsrc/sdk/posix/dirent.h

**opendir()/readdir()/closedir() for Ark RTOS Apps.**
DIR is opaque and comes out of a small fixed pool: the App has no
way to know how much RAM it may spend on one directory stream, and
a bounded number is the honest answer. When the pool is empty,

### `#ifndef ARKRTOS_POSIX_NAME_MAX #define ARKRTOS_POSIX_NAME_MAX  (32u) #`

```c
#ifndef ARKRTOS_POSIX_NAME_MAX #define ARKRTOS_POSIX_NAME_MAX  (32u) #endif
```

Longest entry name a dirent can carry, NUL included. One path component,
not a path.

### `#ifndef ARKRTOS_POSIX_DIR_MAX #define ARKRTOS_POSIX_DIR_MAX  (2u) #end`

```c
#ifndef ARKRTOS_POSIX_DIR_MAX #define ARKRTOS_POSIX_DIR_MAX  (2u) #endif
```

How many directory streams can be open at once. Tunable before including.

## kernelsrc/sdk/posix/errno.h

**POSIX errno for Ark RTOS Apps.**
errno is per thread. Ark RTOS reaches the kernel through SVC, but
errno itself is pure userspace state - no kernel capability is
involved - so it is stored here, in the App's own RAM, in one cell

### `int32 *arkrtos_posix_errno_location(void);`

```c
int32 *arkrtos_posix_errno_location(void);
```

Address of the calling thread's errno cell; never NULL.

## kernelsrc/sdk/posix/pthread.h

**POSIX threads for Ark RTOS Apps.**
Ark RTOS has threads, a scheduler and synchronization, but no user
mode way to create a thread: a thread needs a TCB and a scheduler
slot, and only the kernel owns those. pthread_create therefore goes

### `typedef struct {`

```c
typedef struct {
```

Thread attributes. Anything left at 0 takes the built-in default, so a
plain pthread_create(t, NULL, fn, arg) call needs no attributes at all.

## kernelsrc/sdk/posix/semaphore.h

**POSIX unnamed semaphores for Ark RTOS Apps.**
Backed by the kernel semaphore service (SVC 0x15). sem_t holds the
kernel handle, so sem_init / sem_destroy are the only lifecycle
calls and no static storage is needed.

### `typedef struct {`

```c
typedef struct {
```

Opaque to the caller: only arkrtos_posix.c knows what is inside.

## kernelsrc/sdk/posix/sys/stat.h

**stat()/fstat() for Ark RTOS Apps.**
The struct is deliberately small: the fields the VFS can actually
answer are here, and the ones it cannot (st_ino, st_nlink, st_uid,
st_mtime as a real clock) are absent rather than filled in with a

### `int arkrtos_posix_stat(const char *path, struct stat *st);`

```c
int arkrtos_posix_stat(const char *path, struct stat *st);
```

Stat a path in the namespace. Returns 0, or -1 with errno set.

### `int arkrtos_posix_fstat(int fd, struct stat *st);`

```c
int arkrtos_posix_fstat(int fd, struct stat *st);
```

Stat an open descriptor. A device reports S_IFCHR with size 0.

### `int arkrtos_posix_mkdir(const char *path, arkrtos_mode_t mode);`

```c
int arkrtos_posix_mkdir(const char *path, arkrtos_mode_t mode);
```

Create a directory (one level; the parent must exist). Returns 0, or -1
with errno set. The mode argument is accepted so plain POSIX source
compiles unchanged, but it is not applied: this namespace has no
per-file permission model, and pretending otherwise would be a lie.

## kernelsrc/sdk/posix/unistd.h

**Minimal <unistd.h> for Ark RTOS Apps.**
Maps the POSIX names a portable C program actually uses onto the
App SDK: read/write/close/lseek act on a file descriptor from
open() (a path or a device), sleep/usleep map onto the scheduler,

### `arkrtos_off_t   arkrtos_posix_lseek(int fd, arkrtos_off_t off, int whe`

```c
arkrtos_off_t   arkrtos_posix_lseek(int fd, arkrtos_off_t off, int whence);
```

Move the offset of an open path. Returns the new absolute offset, or -1
with errno set; ESPIPE when the descriptor is a device (no offset).

### `int           arkrtos_posix_unlink(const char *path);`

```c
int           arkrtos_posix_unlink(const char *path);
```

Remove a file by path. A directory needs rmdir, never unlink.

### `int           arkrtos_posix_rmdir(const char *path);`

```c
int           arkrtos_posix_rmdir(const char *path);
```

Remove an empty directory. A file is refused, not silently taken.

### `int           arkrtos_posix_rename(const char *old_path, const char *n`

```c
int           arkrtos_posix_rename(const char *old_path, const char *new_path);
```

Rename or move a path inside one mount. Returns 0, or -1 with errno set.

### `int           arkrtos_posix_truncate(const char *path, arkrtos_off_t l`

```c
int           arkrtos_posix_truncate(const char *path, arkrtos_off_t length);
```

Set the length of a named file. The file must exist - "truncate" is not
"create empty". Growing the file zero-fills. With the current drivers a
file that is open for writing cannot be resized: the write stream is
sequential and was cleared at open, so a length change would leave a
half-true state, and the call refuses instead of approximating it.

### `int           arkrtos_posix_ftruncate(int fd, arkrtos_off_t length);`

```c
int           arkrtos_posix_ftruncate(int fd, arkrtos_off_t length);
```

Set the length of an open file. EINVAL on a descriptor that is not open
for writing (POSIX: resizing is a write, even when the new length is 0),
EISDIR on a directory. The offset is pulled back if it now points past
the end.

### `int           arkrtos_posix_link(const char *old_path, const char *new`

```c
int           arkrtos_posix_link(const char *old_path, const char *new_path);
```

Hard links do not exist in this namespace: always EPERM, never a silent
copy. POSIX's own answer for "filesystem without hard links".

### `int           arkrtos_posix_symlink(const char *target, const char *li`

```c
int           arkrtos_posix_symlink(const char *target, const char *linkpath);
```

Symbolic links do not exist here either: always EPERM.

### `arkrtos_ssize_t arkrtos_posix_readlink(const char *path, char *buf, ui`

```c
arkrtos_ssize_t arkrtos_posix_readlink(const char *path, char *buf, uint32 bufsiz);
```

Read a symbolic link. There is nothing to read: a missing path answers
with errno ENOENT and an existing non-link with EINVAL, exactly as POSIX
describes, rather than a fake empty success.

### `uint32 arkrtos_posix_sleep(uint32 seconds);`

```c
uint32 arkrtos_posix_sleep(uint32 seconds);
```

Suspend the calling thread for whole seconds (scheduler based).

### `int    arkrtos_posix_usleep(arkrtos_useconds_t usec);`

```c
int    arkrtos_posix_usleep(arkrtos_useconds_t usec);
```

Suspend the calling thread for microseconds. Ark RTOS waits in ms, so the
value is rounded UP: a sleep never returns early.

### `int    arkrtos_posix_nanosleep(const struct timespec *req, struct time`

```c
int    arkrtos_posix_nanosleep(const struct timespec *req, struct timespec *rem);
```

Suspend until the given absolute time on the chosen clock.

### `arkrtos_time_t arkrtos_posix_time(arkrtos_time_t *tloc);`

```c
arkrtos_time_t arkrtos_posix_time(arkrtos_time_t *tloc);
```

Wall clock seconds since boot - Ark RTOS has no RTC.

## kernelsrc/src/arkrtos_apppack.c

**四遍链接结果的差分打包（纯计算，见 arkrtos_apppack.h 的设计说明）**
三个「为什么这么写」值得单独留在这里：
1. **按 Thumb 指令长度扫描，而不是按 4 字节字扫描。**
Thumb-2 指令是半字对齐、长度 2 或 4 字节的；32 位绝对地址既可能

### `static int32 apppack_scan(const uint8 *a, const uint8 *b, const uint8 `

```c
static int32 apppack_scan(const uint8 *a, const uint8 *b, const uint8 *c, uint32 len, uint32 delta, uint32 *table, apppack_count_t *count) {
```

**差分一遍：把 (相对偏移, 类型) 编码进 table，或只计数**
- `table`：非 0 时逐个写入编码后的表项（偏移相对负载，未加表长）
- `stats`：非 0 时按类型计数（table 为 0 的纯计数模式也用它）

## kernelsrc/src/arkrtos_cfg.c

**Ark RTOS 任务配置加载模块**
管理任务表和任务栈初始化。
栈帧格式由port层的 arkrtos_port_stack_init() 实现，
内核不再硬编码任何架构特定的寄存器布局。

### `void arkrtos_task_stack_fill(uint32 *stack_bottom, uint32 stack_size) `

```c
void arkrtos_task_stack_fill(uint32 *stack_bottom, uint32 stack_size) {
```

**用填充图案覆盖整段任务栈（跳过下标 0 的栈底保护字）**
- `stack_bottom`：栈底地址
- `stack_size`：栈大小（字节）
任务运行过程中会不断覆盖该图案，查询栈用量时扫描仍保持图案的
连续区域即可得到“从未使用过”的栈空间，换算后即为峰值用量。

## kernelsrc/src/arkrtos_cpp.c

**C++ 运行期支撑：__cxa_* 符号、静态析构登记、静态 arena 堆与**
operator new/delete。
头文件把「为什么需要这些符号」写清了（arkrtos_cpp.h）。这里只记
实现上的五条硬约定：

### `static void cpp_fatal(const char *why) {`

```c
static void cpp_fatal(const char *why) {
```

**记一条 CPPFAIL 故障并停机（关中断，不返回）。**
- `why`：停机原因（静态字符串，不打格式化：停机路径越短越好）

## kernelsrc/src/arkrtos_dev.c

### `#include "arkrtos_dev.h" #if ARKRTOS_HW_SAFE #include "arkrtos_task.h"`

```c
#include "arkrtos_dev.h" #if ARKRTOS_HW_SAFE #include "arkrtos_task.h"      /* arkrtos_current_task_id: ownership ledger key */ #include "arkrtos_hwsafe.h"    /* App-crash hardware safe-state (will) mechanism */ #endif
```

**Ark RTOS 设备驱动框架实现**
提供统一的设备驱动接口和动态驱动注册机制
内置驱动和可安装驱动共用同一套设备表
`@author xw`
`@date 2026.05.03`

## kernelsrc/src/arkrtos_elf.c

**ELF 装载器（32/64 位）：把 VFS 里的可执行文件搬进 App 窗口并降权起跑**
装载是**流式**的：先读 64 字节 ELF 头，再按 e_phoff 读程序头表，
最后按每个 PT_LOAD 的 p_offset 用 arkrtos_vfs_read_at() 直接读进
目标地址。整份镜像从不进临时缓冲——窗口本身就只有 2 MB，

### `static int32 elf_check_header(const uint8 *h, elf_word_t *p_entry, elf`

```c
static int32 elf_check_header(const uint8 *h, elf_word_t *p_entry, elf_word_t *p_phoff, uint16 *p_phnum, uint16 *p_phentsize, uint16 *p_type) {
```

**校验 ELF 头，把 entry / phoff / phnum / phentsize 取出来**
> 说明：e_machine 单独返回 ERR_ARCH，是为了让「这是 x86 的 ELF」和
「这不是 ELF」在日志里能分开——两者的修法完全不同。

### `static int32 elf_measure_image(const char *path, elf_word_t phoff, uin`

```c
static int32 elf_measure_image(const char *path, elf_word_t phoff, uint16 phnum, uint16 phentsize, elf_word_t entry, unsigned long bias, elf_image_t *p_img) {
```

**量一遍段表：装载会落在哪一段地址上**
- `bias`：ET_DYN 的装载基址；ET_EXEC 传 0（vaddr 本身已经是绝对地址）
这里只读不写，所以任何不合法都能在"写坏字节之前"拒绝。
同时算出程序头表在内存里的地址（AT_PHDR 要它）：只有 phdr 真的
被某个 PT_LOAD 的 file range 盖住，这个地址才存在；否则留 0，
由调用方决定是拒绝还是不给 AT_PHDR。

### `static int32 elf_check_range(const elf_image_t *p_img, unsigned long l`

```c
static int32 elf_check_range(const elf_image_t *p_img, unsigned long lo_limit, unsigned long hi_limit) {
```

**镜像必须整段落在 [lo_limit, hi_limit) 里（含端点判据用减法写）**

### `typedef struct {`

```c
typedef struct {
```

**一段「文件真的带着字节」的地址区间 [lo, hi)**

### `static int32 elf_load_file_spans(const char *path, elf_word_t phoff, u`

```c
static int32 elf_load_file_spans(const char *path, elf_word_t phoff, uint16 phnum, uint16 phentsize, unsigned long bias, elf_span_t *spans, uint32 cap) {
```

**收集 PT_LOAD 里「文件背书」的那部分地址区间**
**返回**：区间条数（>=0）；读段表失败或条数超过 ELF_TLS_SPAN_MAX 时返回 -1
「这段字节镜像里已经有了吗」只能按 p_filesz 判，**不能按 p_memsz**：
.tbss 是 NOBITS，它在运行地址上会与后面的 .init_array/.data 重叠
（真实 glibc 静态二进制实测：.tbss 0x120083638+0x50 与 .init_array
同地址）。按 p_memsz 清零就是把构造表抹成 0，程序随后从空指针
call 出去 —— 那正是 2026-11-20 那条 PPI(pc=0) 死循环的根因。

### `static int32 elf_write_tls_piece(const char *path, uint32 space, const`

```c
static int32 elf_write_tls_piece(const char *path, uint32 space, const elf_span_t *spans, uint32 n, unsigned long va, uint32 len, uint32 file_off, uint32 zero, uint32 *p_wrote) {
```

**写（或清零）一段 TLS 字节，跳过镜像里已经文件背书的部分**
- `zero`：1 = 清零；0 = 从文件 file_off 处拷 len 字节
- `p_wrote`：真写了至少一个字节就置 1（调用方据此决定要不要预置 TP）
TLS 段可能**半覆盖**：.tdata 在被 LOAD 背书的区段里（那几字节
本来就等于文件内容，重抄一遍是空操作），.tbss 落在最后一个 LOAD
之后（夹具就是这种形态）。所以按「有没有被某个 LOAD 的 file range
盖住」逐段切，被盖住的直接跳过。

### `static int32 elf_write_tls(const char *path, uint32 space, elf_word_t `

```c
static int32 elf_write_tls(const char *path, uint32 space, elf_word_t phoff, uint16 phnum, uint16 phentsize, unsigned long bias, uint32 *p_placed) {
```

**把 PT_TLS 模板里「镜像还没有」的那部分铺进窗口**
语义从「整块照抄 + 整块清零」收紧成「只补缺口」：
一个字节如果已经被某个 PT_LOAD 的 file range 背书，就**一个字节
都不动** —— 镜像里那份就是文件里那份。只有落在背书范围之外的
部分（典型是最后一个 LOAD 之后的 .tbss）才清零/补数据。
这样处理的原因是一条实测：真实 glibc 静态二进制的 .tbss 与
.init_array 同地址（.tbss 是 NOBITS，文件里那个位置放的是
.init_array 的字节），旧实现按 p_memsz 清零会把构造表抹成 0，
程序在 __libc_csu_init 里 call 空指针，PLV3 取指 0x0 无限 PPI。
- `p_placed`：出参：真往窗口写过字节置 1。**只有置 1 时才允许给任务
预置 TP** —— 全程被镜像覆盖意味着那个地址上躺的是别的数据，
TLS 块由程序自己的 C 运行时去建（glibc 就是这么干的）。
**返回**：ARKRTOS_ELF_OK / 负错误码（读文件失败时原样透出）

### `static int32 elf_find_interp(const char *path, elf_word_t phoff, uint1`

```c
static int32 elf_find_interp(const char *path, elf_word_t phoff, uint16 phnum, uint16 phentsize, char *out, uint32 cap) {
```

**找 PT_INTERP，并把解释器路径拷出来**
**返回**：1 = 有解释器（out 里是路径）；0 = 静态 ELF；负值 = 路径不合法
路径按 Linux 约定是"文件里的字符串"，以 NUL 结尾。这里不信文件
的 NUL：读到 p_filesz 个字节后强制补一个，超长直接拒绝——把
截断的路径当成"另一个文件"去装是最难查的静默失败。

### `static int32 elf_build_stack(unsigned long win_top, unsigned long argv`

```c
static int32 elf_build_stack(unsigned long win_top, unsigned long argv_start, int32 argc, const char *const argv[], int32 envn, const char *const envp[], elf_aux_t *aux, uint32 auxn, unsigned long *p_sp, unsigned long *p_execfn) {
```

**把 argv 与 auxv 铺成 Linux 的形状，返回初始 sp**
布局（地址从高到低）：
字符串区（argv[i] 的字节）
AT_NULL 的 0/0、auxv 键值对、NULL(envp)、NULL(argv 结束)、
argv[argc-1..0]、argc  <- sp
字符串从窗口顶端往下写，数组紧贴在 argv_start 之上。
**返回**：0 = 成功（*p_sp / *p_execfn 有效）；否则为负错误码

### `static uint32 elf_app_owner_new(void) {`

```c
static uint32 elf_app_owner_new(void) {
```

发一个新的 App 身份（0 保留给"没有身份"）

### `static uint32 elf_app_task_count(uint32 owner) {`

```c
static uint32 elf_app_task_count(uint32 owner) {
```

这个 owner 名下的活任务数

### `static void elf_inherit_affinity(int32 child_id, int32 parent_idx) {`

```c
static void elf_inherit_affinity(int32 child_id, int32 parent_idx) {
```

**让新任务继承父任务的 CPU 亲和性（fork / clone / exec 的既有语义）**
注册时 `arkrtos_task_register()` 已把该槽位的掩码复位成「全部核」
（槽位复用不许继承上一个任务的，见 `arkrtos_smp_sym_affinity_reset`）。
Linux 的契约是「子任务继承父任务的掩码、execve 保留掩码」，所以
这里再把父的那一份覆盖上去。
**必须在调用方的临界区里做**：`arkrtos_task_register()` 返回时新
任务已经挂进全局就绪集，一放出去另一颗核就可能把它取走；那时再改
掩码，读数上就成了「先跑在错的核上、下一拍再迁回来」。
- `child_id`：新任务号（1 起）
- `parent_idx`：父任务下标（0 起）；非法时保持「全部核」

### `static int32 elf_interp_path(const char *in, char *out, uint32 cap) {`

```c
static int32 elf_interp_path(const char *in, char *out, uint32 cap) {
```

**把 PT_INTERP 的绝对路径映射成本文件命名空间里的真实路径**
- `in`：PT_INTERP 原样路径（真发行版是 /lib64/ld.so.1）
- `out`：输出缓冲
- `cap`：缓冲字节数（含结尾 NUL）
**返回**：ARKRTOS_ELF_OK / ARKRTOS_ELF_ERR_INTERP（拼出来放不下）
`ARKRTOS_ELF_INTERP_ROOT` 为空串时**逐字节原样拷贝**——这是默认档，
行为与引入这一项之前完全一致；非空时把它当 chroot 的根，只作用于
「读解释器这个文件」，不改进程看到的路径，也不改 ld.so 自己的搜索
路径（那是 LD_LIBRARY_PATH / DT_RUNPATH 的事）。重复的斜杠在这里
归一，不做任何其它规范化（不改写 `..`，不解析符号链接）。

### `static int32 elf_load_interp(elf_load_state_t *st, const char *interp_`

```c
static int32 elf_load_interp(elf_load_state_t *st, const char *interp_path, unsigned long interp_lo, unsigned long interp_hi, elf_image_t *p_interp) {
```

**把解释器（ld.so）装进板级给定的区间，并做完全部越界检查**
- `st`：交接块；只读 space，累加 bytes
- `interp_path`：PT_INTERP 解析出的解释器路径
- `interp_lo`：板级给定的解释器区间下界（ET_DYN 的装载基址）
- `interp_hi`：板级给定的解释器区间上界
- `p_interp`：成功时写回解释器的镜像账（lo/hi/entry/phdr）
**返回**：ARKRTOS_ELF_OK 或错误码；失败一律折成 ERR_INTERP，
因为对调用方而言「主程序没问题、解释器装不上」就是同一个结果
ET_DYN 解释器装到 interp_lo；ET_EXEC 解释器必须本来就链在那里
（它的 vaddr 是绝对的，装到别处等于让它跳进空地址）。
与主程序分开写成一份：两边共用的只有 elf_measure_image /
elf_check_range，而拒绝码不同（主程序给 ERR_LAYOUT，解释器给
ERR_INTERP），混在一起最容易把两种失败报成一种。

### `static int32 elf_load_dynamic(elf_load_state_t *st, const char *interp`

```c
static int32 elf_load_dynamic(elf_load_state_t *st, const char *interp_path) {
```

**动态档分支：装主程序、装解释器、铺 Linux 那套 auxv**
- `st`：交接块；img / bytes / segs / tp / task_entry / auxn 在这里落地
- `interp_path`：PT_INTERP 解析出的解释器路径
**返回**：ARKRTOS_ELF_OK 或错误码；写镜像之前的所有拒绝都发生在动窗口之前

### `static int32 elf_load_static(elf_load_state_t *st) {`

```c
static int32 elf_load_static(elf_load_state_t *st) {
```

**静态档分支：主程序按 e_vaddr 落位，入口就是 e_entry**
- `st`：交接块；字段含义同 elf_load_dynamic
行为与引入 DYNLOAD 之前逐位一致：判入口、量镜像、查范围、写段、
记 tp/segs，再铺一份含 AT_RANDOM / AT_CLKTCK 的 auxv。

### `static int32 elf_load_finish(elf_load_state_t *st) {`

```c
static int32 elf_load_finish(elf_load_state_t *st) {
```

**收尾：铺用户栈与 argv/auxv，填装载信息，按需起任务**
- `st`：交接块；两个装载分支已经写好 img / bytes / segs / tp / task_entry / auxn
**返回**：ARKRTOS_ELF_OK 或错误码
execve 档（start_task == 0）一个任务都不起，只把入口 / 栈指针 / TLS
交回调用方；起任务档里「清兼容层状态 → 注册 → 降权 → MPU 写回」
必须是原子段（理由见函数内注释）。

### `static int32 elf_load(uint32 space, const char *path, int32 argc, char`

```c
static int32 elf_load(uint32 space, const char *path, int32 argc, char *argv[], int32 envn, char *envp[], arkrtos_elf_info_t *p_info, uint32 start_task, unsigned long *p_tp, uint32 reset_space) {
```

**把一份 ELF 装进指定地址空间（可选择顺手起一个降权任务）**
- `space`：目标地址空间（0 .. 空间数-1）；窗口 VA 在每个空间里相同
- `p_info`：成功时填装载读数（不接收失败值）
- `start_task`：1 = 起一个降权任务（exec / exec_space 这条老路）；
0 = 一个任务都不起，只把入口/栈指针/TLS 交回给调用方
（execve 要把**当前任务自己**的镜像换掉，见
arkrtos_elf_exec_replace）
- `p_tp`：可为 0；非 0 时写回新镜像的 TLS 块地址（0 = 没有预置）
- `reset_space`：1 = 校验通过、第一次写窗口前把可执行区的驻留页清零
（execve 原地换镜像，见 elf_reset_space）；0 = 不动
静态档与动态档的区别只在「要不要先装一个解释器、入口跳谁」：
- 静态档：段按 e_vaddr 落位，入口就是 e_entry；
- 动态档（PT_INTERP 存在，ARKRTOS_USE_DYNLOAD=1）：主程序照样落位，
解释器装在板级给定的区间里，入口改成解释器的入口，并把
AT_PHDR / AT_BASE / AT_ENTRY 等 auxv 铺在用户栈上——这正是
Linux 传给 ld.so 的那一套。解释器自己负责加载共享库。
没有解释器文件或解释器路径不合法时返回 ERR_INTERP，不半跑。

### `int32 arkrtos_elf_exec_space(const char *path, int32 argc, char *argv[`

```c
int32 arkrtos_elf_exec_space(const char *path, int32 argc, char *argv[], uint32 *p_space) {
```

**装一个 ELF 程序，返回它落到哪个地址空间**
- `path`：VFS 路径
- `argc`：argv 个数（0 或缺省 argv 时按 Linux 习惯填成 path）
- `argv`：argv 数组
- `p_space`：可为 0；成功时写回这次装载用的空间号
**返回**：ARKRTOS_ELF_OK / 负错误码（含 ARKRTOS_ELF_ERR_BUSY：空间全占着）
U-2（2026-11-17）：装载不再假设"只有一块窗口"。先挑一个没有
活实例的空间，把它装进窗口，把段写进那块帧，任务绑上去，然后把
内核任务原来的视图装回去。挑空间只看台账，不看地址：窗口 VA
在所有空间里都是同一个值，这个值本身不携带任何身份。

### `int32 arkrtos_elf_exec_space_env(const char *path, int32 argc, char *a`

```c
int32 arkrtos_elf_exec_space_env(const char *path, int32 argc, char *argv[], int32 envn, char *envp[], uint32 *p_space) {
```

**同 arkrtos_elf_exec_space，另带 envn/envp（T119）**
envn/envp 原样交给 elf_load 铺到新程序栈上（argv 之后、auxv
之前，与 Linux 同一布局）。校验（数量、数组非空、单项长度）
都在 elf_load 里、动窗口之前做完，这里不另写一套。

### `static int32 elf_fork_common(void *p_svc_ctx, unsigned long child_stac`

```c
static int32 elf_fork_common(void *p_svc_ctx, unsigned long child_stack, int32 *p_child_task, uint32 *p_child_space) {
```

**fork / vfork 共用实现（U-19 + T132）**
- `p_svc_ctx`：当前任务这次系统调用的 trap 帧（同时是子空间里的同一 VA）
- `child_stack`：0 = 子帧落在父帧的同一 VA（fork）；非 0 = 子帧造在
child_stack 顶下（CLONE_VM|CLONE_VFORK，vfork 形态）
- `p_child_task`：可为 0；成功时写回子任务号
- `p_child_space`：可为 0；成功时写回子任务绑定的空间号
实现顺序刻意是「先复制、后注册」：
1) 挑一个没有活实例、且不是父自己的空间；
2) 先释放它上一轮的帧（一定没有活实例），再整份复制父空间；
3) 把父这次系统调用的 trap 帧写成子空间里的同一 VA（a0 = 0），
或按 child_stack 在子栈顶下造帧（SP = child_stack、a0 = 0）；
4) 最后才在一个临界区里注册任务、把 TCB 的窗口/栈/入口改成
子任务自己的值、绑定空间。
顺序不能反：register 会把任务直接挂进就绪集，而「降权 / 窗口
写回 / 绑定」是它之后的事 —— 被 tick 切走就会得到一个跑在错帧
上的半配置任务（与装载器那条路径同一个坑，见 elf_start_task）。
前三步都可回滚（失败就把子空间还回池子）；第四步之后不再失败。
child_stack 非 0 时栈字段沿用线程写法（只给栈顶、栈大小记 0、
不布防栈底保护字），并在 bind_task 之后再写 stack_ptr（帧 VA）。

### `int32 arkrtos_elf_fork(void *p_svc_ctx, int32 *p_child_task, uint32 *p`

```c
int32 arkrtos_elf_fork(void *p_svc_ctx, int32 *p_child_task, uint32 *p_child_space) {
```

**复制当前任务（U-19：Linux clone/fork 的内核落地）**
见 elf_fork_common；child_stack == 0，子帧与父帧同一 VA。
> 说明：只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。

### `int32 arkrtos_elf_fork_stack(void *p_svc_ctx, unsigned long child_stac`

```c
int32 arkrtos_elf_fork_stack(void *p_svc_ctx, unsigned long child_stack, int32 *p_child_task, uint32 *p_child_space) {
```

**复制当前任务并让子任务从指定的用户栈起跑（T132：CLONE_VM|CLONE_VFORK）**
- `p_svc_ctx`：当前任务这次系统调用的 trap 帧（模板）
- `child_stack`：子任务的用户栈顶（非 0、16 字节对齐）
- `p_child_task`：可为 0；成功时写回子任务号
- `p_child_space`：可为 0；成功时写回子任务绑定的空间号
**返回**：同 arkrtos_elf_fork；child_stack 为 0 或未对齐时 PARAM
与 arkrtos_elf_fork 走同一条「挑空间 / 复制 / 登记 / 台账」路径，
唯一差别是子初始帧造在子空间里 child_stack - 帧长（SP =
child_stack、a0 = 0、其余寄存器继承父）。这是 fork 复制语义，
不是真正共享地址空间的 vfork（父子各一份空间，边界见 T132 判据）。
> 说明：只在 ARKRTOS_USE_LINUX_FORK == 1 时存在。

### `int32 arkrtos_elf_thread(void *p_svc_ctx, unsigned long child_stack, u`

```c
int32 arkrtos_elf_thread(void *p_svc_ctx, unsigned long child_stack, unsigned long child_tls, int32 *p_child_task, void (*p_hook)(int32 parent, int32 child)) {
```

**在当前任务的同一份地址空间里再起一个任务（U-25：CLONE_THREAD）**
顺序与 fork 同源，但少了「挑空间 / 复制空间 / 写同一 VA 的帧」：
1) 帧直接造在 child_stack 顶上下一个帧长处（port 负责要帧、清零、
写寄存器）；
2) 临界区里注册任务，把 TCB 的窗口/入口/栈改成线程自己的；
3) **先 bind_task，再改 stack_ptr**：bind_task 在 SMP 档会检查
「stack_ptr + 帧长 == stack_top」，正好成立时会把这一帧当初始
帧重造（ERA 改成 entry）。线程的现场是真的现场，不能被重造。
失败时那几对新帧留在空间里（它们已经记在空间账上，空间回收时一起
还回去）；这里不逐个还帧，因为还帧要把对号从空间账上抹掉，而抹错
一格就是别的线程的栈。
台账不维护计数器：组长死没死由 elf_slot_live 现场数（见那里的注释）。

### `int32 arkrtos_elf_exec(const char *path, int32 argc, char *argv[]) {`

```c
int32 arkrtos_elf_exec(const char *path, int32 argc, char *argv[]) {
```

**兼容入口：装一个 ELF 程序，不关心它落到哪个空间**

### `int32 arkrtos_elf_exec_replace(const char *path, int32 argc, char *arg`

```c
int32 arkrtos_elf_exec_replace(const char *path, int32 argc, char *argv[], int32 envn, char *envp[], arkrtos_elf_info_t *p_info, unsigned long *p_tp) {
```

**把当前任务自己的镜像原地换掉（Linux execve 的内核落地）**
三件事决定了它不能走 arkrtos_elf_exec_space()：
1) 不起新任务——execve 换的是镜像，不是进程；任务号必须保持不变，
否则程序里的 getpid() 前后不同，fd 与定时器也没了归属；
2) 写的是**自己现在这块空间**：新镜像覆盖旧镜像的段。窗口 VA 在
所有空间里相同，所以这一步不需要换页表；内核自己也跑在别的
地址上（低 16 MB），覆盖 App 页不影响正在执行的代码；
3) 旧镜像的用户栈只被**帧之外**的部分复用：新镜像的段必须落在
stack_bottom 以下（elf_check_range 已经守住），而 trap 帧与
内核 C 栈在 stack_bottom..argv_start 之间，一个字节都不重叠。
这一步之后旧镜像的代码/数据已经不可用，所以调用者必须在调用**之前**
把 argv 字符串拷到内核里（见 arkrtos_linux_abi.c 的 lx_execve）。
失败时窗口里可能已经躺着半个新镜像（与 arkrtos_elf_exec_space 同一
口径）：旧镜像的段若已被覆盖就回不去了，所以调用者要按 Linux 的
语义返回错误——这条路径上「失败」意味着程序状态已不可信。实际
顺序是：先只校验（量镜像、判范围）再写，校验不过时窗口一个字节
未动，旧镜像继续跑。
T129：这块空间可能是 fork 克隆来的（整包留着父进程的驻留页），所以
在校验通过、真正落笔之前先把可执行区的驻留页清零（reset_space = 1），
新程序的堆/匿名 mmap 才能拿到真正的零页；否则旧程序的数据会留在新
程序的零页里（xargs fork 后 exec tree 时 ld.so 断言失败就是这么来的）。

## kernelsrc/src/arkrtos_eset.c

**Ark RTOS 32 位事件集实现**
位掩码等待（OR / AND）+ 累加式置位 + 可选清除。
创建 / 等待 / 置位 / 清除 / 查询 / 删除 六条路径，
以及任务下线收尸。语义与边界见 arkrtos_eset.h 文件头。

### `#if defined(ARKRTOS_ESET_HOST_TEST) arkrtos_eset_obj_t arkrtos_esets[A`

```c
#if defined(ARKRTOS_ESET_HOST_TEST) arkrtos_eset_obj_t arkrtos_esets[ARKRTOS_ESET_NUM];
```

对象表。宿主门禁（-DARKRTOS_ESET_HOST_TEST）把它导出，好让测试直接摆
两个等待槽，验证「谁先拿」「带 CLEAR 的位只交给一个等待者」这类判定；
默认构建里它就是本文件内部的 static。

## kernelsrc/src/arkrtos_exports.c

**内核符号导出表：可下载模块能按名字用到的那一份白名单**
表的每一行都是「模块里写 extern，装载器按名字找到这里」。
三条约束写死在这里：
1. **只导出内核自己的符号**，不导出示例程序里的东西

### `int32 arkrtos_mod_printf(const char *fmt, ...);`

```c
int32 arkrtos_mod_printf(const char *fmt, ...);
```

**模块用的 printf：%s %c %d %i %u %x %p %% ，其余按字面输出**
**返回**：写进控制台的字节数
> 说明：不支持宽度/精度/浮点——模块要精确格式就自己拼。
这里故意不做「尽量支持」：半支持的 printf 会让人以为 %5.2f 能用。

## kernelsrc/src/arkrtos_fs.c

**littlefs port + Ark RTOS file system facade - see arkrtos_fs.h**
Structure of this file:
1) the three board callbacks littlefs needs (read/prog/erase),
each one a translation from "block + offset" into a call on a

### `static int32 fs_impl_stat_path(const char *path, uint32 *size, uint32 `

```c
static int32 fs_impl_stat_path(const char *path, uint32 *size, uint32 *is_dir) {
```

**Size and type of one entry (file or directory).**
- `path`：absolute path inside the mounted volume
- `size`：receives the size in bytes, 0 for a directory (may be NULL)
- `is_dir`：receives 1 for a directory, 0 for a file (may be NULL)
**返回**：0 on success, -1 on failure (nothing mounted, bad path, not found)

## kernelsrc/src/arkrtos_guard.c

**Watchdog gating and the per-slot heartbeat contract - see arkrtos_guard.h**

### `#define ARKRTOS_GUARD_AGE_NONE       (0xFFFFFFFFu)`

```c
#define ARKRTOS_GUARD_AGE_NONE       (0xFFFFFFFFu)
```

**"no evidence recorded yet"**

## kernelsrc/src/arkrtos_installer.c

**Ark RTOS 内核内安装模块实现（常驻任务 + 命令触发一次性窗口）**
安装流程：
1) 打开镜像接收设备（默认 ttyS0）；
2) 在字节流中搜索镜像头魔数 "SVCA" 完成逐字节同步；

### `static int32 arkrtos_installer_pump(int32 dev) {`

```c
static int32 arkrtos_installer_pump(int32 dev) {
```

**推进接收状态机**
- `dev`：设备句柄
**返回**：0=已收满一个完整镜像头（内容在 arkrtos_installer_hdr），-1=本轮还没收完
先用 4 字节窗口匹配魔数，不匹配则逐字节左移继续找，
因此串口上混杂的杂散字节会被自动跳过。
达到空转上限时**保留已收字节**直接返回，由调用方让出 CPU 后继续。

## kernelsrc/src/arkrtos_linux_abi.c

**Linux 系统调用 ABI 兼容层（静态 ELF 用户任务）**
目标只有一个：让按 Linux 约定写成的**静态链接**程序在 Ark 的
PLV3 / U 模式任务里跑起来，而不是让 Ark 变成 Linux。
实现原则（与全仓其它模块一致）：

### `static uint32 lx_nr_arm_to_canon(uint32 nr) {`

```c
static uint32 lx_nr_arm_to_canon(uint32 nr) {
```

**硬件号 → 内部规范号（asm-generic 值）**
- `nr`：port 层从寄存器取到的号
**返回**：规范号；0xFFFFFFFF = 不认识（调用方回 -ENOSYS 并计数）
私有号段（`__ARM_NR_*`）先按偏移分派，其余查 `s_arm_nr` 表。
表里没有的号**必须**回 0xFFFFFFFF，不能退回 asm-generic 直通：
那会把 ARM 的 getppid(64) 当成 asm-generic 的 write(64) 去执行。

### `static uint32 lx_nr_norm(uint32 nr) {`

```c
static uint32 lx_nr_norm(uint32 nr) {
```

**把 port 层给出的号翻成内部规范号**
ARM EABI 档以外的架构原样返回（asm-generic 就是规范号）。
**只在 Linux ABI 入口调用一次**：之后 switch 用的全是规范号，
所以 dispatch 表不需要第二份，也不会出现「同一动作两处实现」。

### `static int32 lx_copy_user_str(unsigned long uaddr, char *out, uint32 c`

```c
static int32 lx_copy_user_str(unsigned long uaddr, char *out, uint32 cap) {
```

**把用户地址上的 NUL 结尾串拷进内核缓冲**
**返回**：0 成功；-EFAULT 指针非法；-ENAMETOOLONG 在 cap 内没有 NUL

### `static int32 lx_flock(void *p_ctx) {`

```c
static int32 lx_flock(void *p_ctx) {
```

**flock(2)：整文件（按打开文件描述记账的）建议锁**
与 Linux 一致的部分：同一份打开文件描述上重复加锁只是改型，不和
自己冲突；不同打开文件描述之间「同一个路径 + 我要写或它要写」才算
冲突；LOCK_NB 冲突回 -EAGAIN（Linux 的 EWOULDBLOCK 就是 EAGAIN），
不带 LOCK_NB 就挂起等；LOCK_UN 放下自己那把锁，没有锁也回 0。
边界：文件身份只有路径（无 inode）；表 6 格，满回 -ENOLCK；
管道 / 套接字没有路径可作身份、控制台本体没有槽，三者回 -EINVAL。
- `p_ctx`：系统调用上下文（a0 = fd，a1 = op）
**返回**：0 成功；负数 errno；LX_RET_RETRY 表示挂起后重放

### `static int32 lx_rt_sigsuspend(void *p_ctx) {`

```c
static int32 lx_rt_sigsuspend(void *p_ctx) {
```

**rt_sigsuspend(2)：换一份信号掩码并挂起，直到有信号到达**
语义：原子地把当前屏蔽字换成 set 指定的那份并挂起；一个「不在这份
掩码里、且真会打断系统调用」的信号到达时返回 -EINTR，并把屏蔽字装
回调用前的那一份（POSIX：sigsuspend 返回时掩码复原）。SIGKILL/SIGSTOP
永远屏蔽不掉。本内核没有在 SVC 内真睡的通路，靠时间片重放；没有可
重放的端口就如实回 -ENOSYS。
- `p_ctx`：系统调用上下文（a0 = set 指针，a1 = sigsetsize）
**返回**：成功不会返回（总被信号打断）；负数 errno；LX_RET_RETRY 表示挂起重放

### `static int32 lx_clone_thread(void *p_ctx, uint32 flags, unsigned long `

```c
static int32 lx_clone_thread(void *p_ctx, uint32 flags, unsigned long child_stack, unsigned long ptid, unsigned long ctid, unsigned long tls) {
```

**clone(2) 的线程分支：共享地址空间 + 共享进程状态槽**
与 fork 分支的差别有三条，每条都必须做对：
1) 地址空间**不复制**（arkrtos_elf_thread 直接绑父的那个 space），
于是父子的全局变量是同一份 —— 这正是线程要的；
2) 进程状态槽**共用**：子线程用 lx_thread_bind_hook 在装载器的
临界区里就被绑到父的槽上。晚一步，子线程第一次进 ABI 会给自己
惰性分配一份新槽，于是它有自己的 fd 表 —— 而这种错不报错，
只表现为「线程里 close 不掉主线程的 fd」；
3) 不登记 s_child[]：Linux 的 wait4 看不见线程（它们不是子进程），
只有整组退出才由组长那一份记账收尾。
flags 判据：认 LX_CLONE_THREAD_OK 里的位，多一位就 -EINVAL；
CLONE_VM 与 CLONE_THREAD 必须同时给（只给 VM 是「共享内存但独立
进程状态」，本内核没有这一档）；child_stack 必须非 0 且 16 字节
对齐（LA64 的 ABI 要求 sp 16 对齐，帧就压在它下面）。

### `static int32 lx_task_quiesce(int32 t) {`

```c
static int32 lx_task_quiesce(int32 t) {
```

**让一个受害者先回到 CPU0 手上，再允许调用方摘链**
**返回**：0 = 现在可以安全摘链（不归次核、不在任何核的 cur 上）
-1 = 等到上限仍没交还，调用方必须跳过这个任务
> 说明：只在 CPU0 的 SVC 上下文调用；中断在此处是关着的，次核不受影响。

### `static void lx_thread_group_exit(int32 code) {`

```c
static void lx_thread_group_exit(int32 code) {
```

**exit_group(2)：把同组全部任务按「正常退出」收掉，退出码记在每人身上**
为什么不只退自己：Linux 的 exit_group 是「结束整个线程组」，
组长那一份 TCB 上的退出码才是 wait4 要读的东西 —— 一个线程自己
退掉、把组留给别人，会让父进程永远等不到那一组结束。
做法与 arkrtos_task_kill_internal / arkrtos_cpu_fault_kill 同一套：
摘出就绪链与延时链、置 INVALID、调 ABI 退出钩子（futex/select/
socket 的等待登记 + 本线程的 CLEARTID 清零）、再回收资源。
任务号先收集再动手：收集那一遍在临界区里，动手那一遍不可能在
临界区里（ABI 钩子要调 VFS / 拷贝用户内存）。
**SMP 边界**：这里强杀的是「可能正在另一核上跑」的任务。打开
ARKRTOS_USE_LINUX_SMP_KILL 时，每个受害者摘链前先过一遍
lx_task_quiesce()：登记归还 + 有界自旋，等到它不再归次核、也
不在任何核的 cur 上才动手；等到上限就**跳过**它并留一行诊断 ——
留一个活的组员是泄漏，硬摘别的核正在踩的栈是崩溃，取前者。
该开关默认关（关档下强杀路径与单核逐字节相同），且它只覆盖
「被显式迁移到次核」的任务：次核任务不许发 SVC，所以真正会发
SVC 的线程在现行 AMP 设计里到不了次核。别把这一档读成「多核
线程已支持」。

### `static int32 lx_clone_core(void *p_ctx, uint32 flags, unsigned long ch`

```c
static int32 lx_clone_core(void *p_ctx, uint32 flags, unsigned long child_stack, unsigned long ptid, unsigned long ctid, unsigned long tls) {
```

**clone(2)：fork 与成对 CLONE_VM|CLONE_VFORK，不做线程**
接受 CSIGNAL 为 0 或 SIGCHLD，以及 CLONE_PARENT_SETTID /
CLONE_CHILD_SETTID / CLONE_CHILD_CLEARTID（glibc 的 fork 发
SIGCHLD|CHILD_SETTID|CHILD_CLEARTID）。
T132 起另接受成对的 CLONE_VM|CLONE_VFORK：此时 child_stack 必须
非 0 且 16 字节对齐，子初始帧造在 child_stack 顶下（走
arkrtos_elf_fork_stack；按 fork 复制语义，不共享地址空间）；
child_stack == 0 的 fork 形态保持原路径。只给 CLONE_VM 或只给
CLONE_VFORK 仍 -EINVAL；CLONE_THREAD / CLONE_SETTLS / CLONE_FILES
等一律 -EINVAL。
CHILD_SETTID 写的是**子空间**那一份（fork 的副本），父内存不动；
CLEARTID 登记到子任务退出时清零。
成功时父返回子 pid（任务号），子返回 0（那一格已经在子帧里改好）。

### `static int32 lx_wait4(void *p_ctx) {`

```c
static int32 lx_wait4(void *p_ctx) {
```

**wait4(2)：只支持 options == 0 / WNOHANG**
三条与 Linux 不同的边界（文档里写死）：
1) **不能阻塞**：子进程还活着且没给 WNOHANG 时回 -EAGAIN，
因为本内核没有「在系统调用里睡眠等事件」这条通路；
2) 状态只有「上报过退出码」这一种：exit_code_set == 0（故障 /
在别处被杀）时回 -EIO 并放掉记账 —— 编一个 0 会看起来像成功；
3) 槽位被复用后回 -ECHILD（靠注册代次认出来），不把新任务当儿子。
rusage 指针忽略、一个字节都不写。

### `static int32 lx_pselect6(void *p_ctx, uint8 layout) {`

```c
static int32 lx_pselect6(void *p_ctx, uint8 layout) {
```

**pselect6(2)：对文件/管道描述符做就绪等待**
与 Linux 一致的部分：readfds/writefds 轮询一次，就绪位写回用户
表、非就绪位清除，返回值是就绪描述符个数；timeout=0 是纯轮询，
timeout=NULL 是无限等待（本内核按时间片重放）；timeout 是相对时长
且不被写回。
T32：第六个参数是 struct sigset_argpack { sigset_t *p; size_t size; }
临时信号掩码。p==NULL 忽略 size 成功；非 NULL 且 size!=8 回 -EINVAL；
拷贝失败回 -EFAULT；成功则以该掩码临时替换当前掩码，返回前复原
（-EINTR 也先复原再返回；只有 LX_RET_RETRY 重放期间保持）。
判序：本层先读/校验 argpack 并 arm，再走 nfds/timeout（见冻结文档
§1.2 第 4 条；Linux 是 timespec 先于 set_user_sigmask）。
其余边界（都在文档里写死）：
- exceptfds 接受但永不上报（没有带外数据/异步错误队列）；
- 就绪判据按本层对象定义：管道读端有数据或写端全关、管道写端
有空间或读端全关、普通文件永远就绪、stdin 可读、stdout/stderr
可写；没有任何对象支撑的描述符被选中回 -EBADF；
- 没有可重放端口时阻塞路径回 -EAGAIN，不假装睡过。

### `static int32 lx_ppoll(void *p_ctx, uint8 layout) {`

```c
static int32 lx_ppoll(void *p_ctx, uint8 layout) {
```

**ppoll(2)：poll 版就绪等待**
与 Linux 一致的部分：逐个 pollfd 判就绪、把 revents 写回用户表，返回
就绪 fd 个数；负 fd 忽略、未打开 fd 报 POLLNVAL；管道读端写者全关报
POLLHUP、写端读者全关报 POLLERR（不受 events 约束）；第 4 个参数是
「这次调用期间的临时信号掩码」，语义与 rt_sigsuspend 相同。
边界：POLLPRI/RDBAND/WRBAND 永不置位；nfds>64 回 -EINVAL；sigmask 非空
但 sigsetsize!=8 回 -EINVAL；timeout=0 是纯轮询立即回 0，timeout=NULL
按时间片重放（没有可重放端口就回 -EAGAIN，不假装睡过）。
- `p_ctx`：系统调用上下文（a0=fds a1=nfds a2=timespec a3=sigmask a4=setsz）
- `layout`：时间结构布局（73 自然宽度，414 两个 int64）
**返回**：就绪个数；负数 errno；LX_RET_RETRY 表示挂起后重放

### `static int32 lx_execve_core(void *p_ctx, uint32 path_arg, uint32 argv_`

```c
static int32 lx_execve_core(void *p_ctx, uint32 path_arg, uint32 argv_arg, uint32 envp_arg, const char *pre_path) {
```

**execve(path, argv, envp)：把**当前任务自己**的镜像换掉**
与 Linux 一致的部分：任务号不变、fd 保留、成功不返回、失败
返回负 errno 且旧镜像继续跑。
与 Linux 不一致的部分（都在文档里写死）：
- envp 照 Linux 约定拷成字符串表交给装载器（真 ld.so / glibc
要读 PATH、LD_*、TZ 这些），但内核自身不解释它们；
- 地址空间不复制（没有 fork），所以没有「父子」这回事；
- 旧镜像的堆游标作废（新镜像的 brk/mmap 从零开始），但**已分配
的地址不做任何回收声明**——旧镜像已经没了，没有谁还在用它们。
参数纪律：path 与 argv 都在用户内存里，且马上要被新镜像覆盖，
所以全部先拷进内核再装载。

### `void arkrtos_linux_abi_on_task_exit(int32 task_id) {`

```c
void arkrtos_linux_abi_on_task_exit(int32 task_id) {
```

**进程退出收尾（fork 记账 + 父进程通知 + 状态还池）**
调用点在 arkrtos_task_kill_internal()：status 已是 INVALID、
退出码已写好。这里做三件事：
1) 对每一条「pid == 刚死的任务、代次也对得上」的记账，唤醒
正在 wait4 里等它的父进程，并置 SIGCHLD 待投递位；
2) 把该进程的 fd 全部关掉（管道读写端引用计数递减，与 close
同一条路径）；
3) 信号动作表与槽位还池，并解除任务号绑定。
第 1 步只唤醒「登记过自己在 wait4」的父进程（s_lx_wait），
不打扰因为别的原因在等的任务；父进程没在等就只是 pending。

## kernelsrc/src/arkrtos_loader.c

**在池内找一段足够长、且不越过压实余量的已擦除空间**
- `size`：需要的字节数
- `skip_base`：需要避开的区间起点（0 = 不回避）
- `skip_size`：需要避开的区间长度

### `#include "arkrtos_loader.h" #include "arkrtos_ptable.h" #include "arkr`

```c
#include "arkrtos_loader.h" #include "arkrtos_ptable.h" #include "arkrtos_crash.h" #include "arkrtos_share.h" #include "arkrtos_layout_def.h"   /* strategy constants (reclaim mode) */ #include "arkrtos_layout.h"       /* effective mode + fixed slot table */
```

**Ark RTOS 镜像加载器实现（动态装载：安装 / 扫描 / 重定位 / 搬移 / 回收 / 启停）**
加载流程：
1) 校验镜像头（魔数 / 兼容签名 / 长度 / 入口 / 重定位表）；
2) 在池里找第一段足够长的**已擦除**空间（首适配），
因此镜像按实际长度紧邻排列，密度 = 实际占用之和；
3) 分配镜像 RAM 块（2 的幂、按块对齐），登记槽位记录；
4) 写入镜像头（state = UNCOMMITTED）；
5) 流式接收重定位表并落盘；
6) 流式接收负载，逐块按 ROM / RAM 增量就地打补丁后落盘；
7) CRC32 复核；成功后唯一的一个字写入：state = VALID（提交）；
8) 置 LOADED，返回槽位号。
启动时把入口地址注册为内核任务（优先级 / 栈 / 周期按镜像类型取分区配置）。
为什么分配不维护任何元数据：Flash 里「连续 0xFF 段」就是可用空间，
而活镜像必然含非 0xFF 字节（镜像头魔数），所以一次物理扫描同时
完成了「找空位」与「避开已装镜像」。重启后不需要恢复分配器状态，
也不会出现「元数据与实际内容不一致」这种只能靠猜的故障。
回收同样受物理规律约束：擦除粒度是整扇区，因此一个扇区里只要还有
活镜像就不能擦。arkrtos_loader_reclaim() 先把该扇区的活镜像搬到池内
更低处的已擦除空位（应用重定位，走 UNCOMMITTED -> VALID 事务），
再擦扇区。搬不动的（正在运行 / 无空位）跳过，不影响其它扇区。
> 说明：本模块只能由内核特权态调用（经 SVC 0x18 分发）。

### `static uint32 arkrtos_loader_mov_imm16(uint16 h1, uint16 h2) {`

```c
static uint32 arkrtos_loader_mov_imm16(uint16 h1, uint16 h2) {
```

**从 MOVW/MOVT 的一对半字里取出 imm16**
- `h1`：前缀半字（11110 i 10 0100 imm4）
- `h2`：第二个半字（0 imm3 Rd imm8）

### `static void arkrtos_loader_mov_set_imm16(uint16 *p_h1, uint16 *p_h2, u`

```c
static void arkrtos_loader_mov_set_imm16(uint16 *p_h1, uint16 *p_h2, uint32 imm16) {
```

**把 imm16 写回 MOVW/MOVT 的一对半字（Rd 与指令种类保持不变）**

### `static void arkrtos_loader_reloc_movw(uint8 *p, uint32 delta) {`

```c
static void arkrtos_loader_reloc_movw(uint8 *p, uint32 delta) {
```

**给一对相邻的 MOVW+MOVT 立即数打补丁**
- `p`：指向 MOVW 指令（半字对齐）
- `delta`：要叠加到这条 32 位地址上的增量
编译器把 32 位绝对地址拆成「MOVW 低 16 位 + MOVT 高 16 位」两条指令时，
链接期填进去的是指令内的立即数，字节变化不是「整字加增量」，只能解码
成 32 位值、加上增量、再重新编码。低 16 位会被进位的连带影响，所以两条
必须一起算，不能拆成两个独立表项。

### `uint32 arkrtos_loader_reloc_apply(uint8 *buf, uint32 buf_off, uint32 l`

```c
uint32 arkrtos_loader_reloc_apply(uint8 *buf, uint32 buf_off, uint32 len, const arkrtos_app_header_t *p_hdr, const uint32 *p_rel, uint32 *p_idx, uint32 delta_rom, uint32 delta_ram) {
```

**给一段负载打重定位补丁，并给出本块可以安全落盘的末尾**
- `buf`：装载缓冲（对应镜像内偏移 buf_off 起的连续 len 字节）
- `buf_off`：该缓冲在镜像内的起始偏移
- `len`：缓冲长度
- `p_hdr`：镜像头（提供表项数与两条标称基址）
- `p_rel`：重定位表表体地址（流式安装指向刚落盘的 Flash 表，
池内搬移指向旧副本的表，RAM 缓冲路径指向缓冲里的表）
- `idx`：重定位表前进指针（跨块调用时必须复用同一个变量）
- `delta_rom`：本次要给 ROM 类表项叠加的增量
- `delta_ram`：本次要给 RAM 类表项叠加的增量
**返回**：本块可以落盘的末尾偏移（镜像内）。正常等于 buf_off + len；若块尾
恰好切开一条指令类表项，则等于该表项的起始偏移，调用者必须把这段
之后的字节留到下一块开头一起处理。
表项按偏移升序，只要记住走到第几条，就能边收边改，不必把整表读进
RAM。数据类表项是整字、4 字节对齐，永远不会跨块；指令类表项
（MOVW/MOVT）长 8 字节且只保证半字对齐，「表项不跨块」这条对它们
不成立，所以要把可提交长度交回调用者。

### `int32 arkrtos_loader_check_install(const arkrtos_app_header_t *p_hdr) `

```c
int32 arkrtos_loader_check_install(const arkrtos_app_header_t *p_hdr) {
```

**安装前的版本把关：同一 image_id 的已装副本不允许被「不更高」的版本覆盖**
- `p_hdr`：待安装镜像的镜像头（调用方已完成魔数同步与基本校验）
**返回**：0=可以安装；负值为 ARKRTOS_LOADER_ERR_x
只按「同一 image_id」比对：image_id 是负载身份（标称形态的 crc32），
同一个应用的两次打包只有版本号不同、image_id 相同。三态判定：
- 新版本号 > 已装最高版本号 -> 放行（升级）；
- 版本号相同、且 image_size 与 crc32 也相同 -> ERR_DUP
（同一份镜像，装第二遍没有任何意义，还白占一份池空间）；
- 其余（降级回灌、同版本重建）-> ERR_VERSION。
只统计 state 为 LOADED / RUNNING 的副本：被崩溃终局策略禁用
（INVALID）的副本不算「已装」，否则一次崩溃风暴会让同一个镜像
再也装不回来——重装同一版本正是恢复手段。
> 说明：这里读的是 Flash 上的镜像头，只用到 version / image_id / image_size /
crc32 四个「标称形态」字段，它们不参与重定位，落盘后仍然可信。
不做 CRC 复核：那对不上（见 arkrtos_loader_accept 的说明）。

## kernelsrc/src/arkrtos_log.c

### `#include "arkrtos_config.h" #include "arkrtos_log.h" #include "arkrtos`

```c
#include "arkrtos_config.h" #include "arkrtos_log.h" #include "arkrtos_dev.h" #include "arkrtos_hal.h" #include "arkrtos_task.h"       /* arkrtos_kernel_get_time(): 日志时间戳 */ #if ARKRTOS_USE_LOG
```

**Ark RTOS 内核日志：分级输出与运行期过滤的实现**
输出目标是内核控制台串口（SHELL_DEV_NAME）。这里不复用 shell 的
平台层句柄，而是自己惰性打开一次：日志允许在 shell 之前使用
（比如启动横幅），也允许在 SHELL_ENABLE=0 的裁剪配置里单独存在。
两次 open 拿到的是同一个设备对象，写接口串行调用，互不干扰。
级别过滤分两道：
- 编译期：ARKRTOS_LOG_LEVEL 决定哪些宏展开成空语句（见 arkrtos_log.h）；
- 运行期：本文件的 g_log_level，可由 shell 的 `log <level>` 或
SVC 0x19 之外的内部调用改变，全局生效（内核 + 所有 App/驱动）。
行内不做重入保护：日志只能在任务上下文调用，这是设备框架的
写接口本身的前提（见 arkrtos_dev.h）。
> 说明：本模块由内核特权态调用；用户态经 SVC 0x19 进入 arkrtos_log_svc()。

## kernelsrc/src/arkrtos_mempool.c

### `#include "arkrtos_mempool.h" #include "arkrtos_hal.h" #include "arkrto`

```c
#include "arkrtos_mempool.h" #include "arkrtos_hal.h" #include "arkrtos_task.h" #include "arkrtos_fi.h"                       /* 故障注入 hook（SEC-G16） */ #if (ARKRTOS_USE_APP_QUOTA == 1) && (ARKRTOS_APP_MAX_POOL_BLOCKS > 0) #include "arkrtos_cfg.h"                     /* arkrtos_task_table（取 app_owner） */
```

**Ark RTOS 固定块内存池模块实现**
见头文件的口径说明。实现上只有三件事：
- 创建：把调用者给的区按 block_size 切成 block_count 块，
用侵入式单链表把所有空闲块串起来（块自己的前 sizeof(void*) 字节存 next）；
- 分配：摘链头，O(1)；
- 释放：先校验指针确实落在本池的某个块首，再插回链头。
进入临界区是因为 free_list 是共享可变状态，任务与中断都可能碰。
分配与释放本身不阻塞、不切任务，所以临界区极短。

## kernelsrc/src/arkrtos_mini.c

**Ark RTOS 小程序（MiniApp）：从文件系统按需 load 进 RAM 执行**
装载全程只有六步，每一步都在处理「RAM 是借来的、随时要还」这件事：
1. 读 256 字节镜像头 → 只校字段；
2. 读重定位表（<= 4KB）→ 再校一次表体；

### `typedef struct {`

```c
typedef struct {
```

**一个在跑（或在装载/拆除）的小程序**

## kernelsrc/src/arkrtos_modld.c

**ET_REL 目标文件在板上现场链接（节放置 + GOT + SOP 栈机重定位）**
这条路径与 arkrtos_elf.c 的区别不在「读文件」，而在**谁决定地址**：
ET_EXEC 的地址是链接期写死的，ET_REL 的地址由装载器现在给，
于是所有 PC 相对与 GOT 相对的重定位都得在这里现算。

### `static int32 mod_sym(const mod_link_t *c, uint32 idx, const char **p_n`

```c
static int32 mod_sym(const mod_link_t *c, uint32 idx, const char **p_name, uint32 *p_shndx, unsigned long *p_value) {
```

**取一个符号的 (名字, 节下标, 值)；符号表坏了返回 -1**

### `static int32 mod_sym_value(mod_link_t *c, uint32 idx, unsigned long *p`

```c
static int32 mod_sym_value(mod_link_t *c, uint32 idx, unsigned long *p_out) {
```

**求一个符号的最终地址**
三种情况分开算，不能合并：
- 空名字符号 0：值是 0（汇编器用它发 PUSH_ABSOLUTE 常量）；
- 定义在本模块里的符号：所在节的装载地址 + st_value；
- 未定义符号：查内核导出表；_GLOBAL_OFFSET_TABLE_ 指向本模块的 GOT 基址。

### `static int32 mod_got_alloc(mod_link_t *c) {`

```c
static int32 mod_got_alloc(mod_link_t *c) {
```

**按「首次被 GPREL 引用的顺序」给外部数据符号分 GOT 槽**
只有**未定义**符号需要槽：模块里自己定义的数据，编译器发的是
pcalau12i 直接算地址；外部数据才走 `ld.d $r12,$r12,slot`。
给本地符号也开槽也能跑，但会多一层间接，且和真实链接器不同。

### `static int32 mod_fits(long v, uint32 bits) {`

```c
static int32 mod_fits(long v, uint32 bits) {
```

**有符号立即数是否装得下 bits 位**

### `static int32 mod_one_rela(mod_link_t *c, uint32 target, uint32 off, ui`

```c
static int32 mod_one_rela(mod_link_t *c, uint32 target, uint32 off, uint32 type, uint32 symidx, long addend, unsigned long *st, uint32 *p_sp) {
```

**一条 rela 记录：在 SOP 栈机上求值后写回指令字**

## kernelsrc/src/arkrtos_mpu.c

**Ark RTOS memory protection manager (the kernel's only MPU entry point)**
Kernel code calls this file; MPU register access lives entirely in the
port layer (arkrtos_port_mpu_*). Everything here is architecture
independent: this file decides *which* windows a task may touch, the

### `static uint8 arkrtos_mpu_code_in_ram(const arkrtos_task_t *p_task) {`

```c
static uint8 arkrtos_mpu_code_in_ram(const arkrtos_task_t *p_task) {
```

Is this task's code window in RAM instead of the flash image pool?
True for MiniApps only (they are loaded into RAM and run there, see
arkrtos_mini.c); every App / Driver / kernel task answers no. The test is on
the recorded window, not on a flag: a window in the image RAM pool can only
have been put there by the MiniApp loader.

## kernelsrc/src/arkrtos_paging.c

**Ark RTOS isolation backend #2: page table (MMU)**
This file implements exactly the same five entry points as
arkrtos_mpu.c (see arkrtos_mpu.h): the kernel keeps calling
arkrtos_mpu_module_init/_build_task/_set_app/_set_idle/_reset, and

### `static uint8 arkrtos_paging_code_in_ram(const arkrtos_task_t *p_task) `

```c
static uint8 arkrtos_paging_code_in_ram(const arkrtos_task_t *p_task) {
```

Is this task's code window in the RAM pool (a MiniApp block) rather than in
the flash image pool? Same test as the window backend uses, and for the same
reason: it is the recorded window that says so, not a flag that could lie.

### `uint32 arkrtos_paging_space_count(void) {`

```c
uint32 arkrtos_paging_space_count(void) {
```

**How many address spaces the board provides**
1 means "only the frame this port has always used": nothing about
the build changes until the board asks for more.

### `uint32 arkrtos_paging_space_frame(uint32 space) {`

```c
uint32 arkrtos_paging_space_frame(uint32 space) {
```

**Physical frame base behind an address space**
**返回**：frame base, or 0 when the space does not exist (never a guess)

### `unsigned long arkrtos_paging_window_va(void) {`

```c
unsigned long arkrtos_paging_window_va(void) {
```

**Virtual base of the App window (the same VA for every space)**
窗口的 VA 是 port 的属性，物理侧才按空间换。页级窗口
（ARKRTOS_USE_PAGING_PAGES=1）下帧来自帧池，帧基址不再是 VA，
所以按地址摸窗口的代码必须问这一条。

### `uint32 arkrtos_paging_space_current(void) {`

```c
uint32 arkrtos_paging_space_current(void) {
```

**Which space is currently installed in the App window**

### `int32 arkrtos_paging_space_activate(uint32 space) {`

```c
int32 arkrtos_paging_space_activate(uint32 space) {
```

**Install an address space now**
- `space`：0 .. arkrtos_paging_space_count()-1
**返回**：0 = installed or already installed; -1 = bad space / no TLB path
The scheduler calls this indirectly on every switch to an App
(arkrtos_mpu_set_app -> the task's binding). A kernel task calls it
directly when it is about to write into a frame that is not the one
currently installed - the ELF loader will do exactly that once
second-instance loading exists (debt U-2).

### `int32 arkrtos_paging_bind_task(arkrtos_task_t *p_task, uint32 space) {`

```c
int32 arkrtos_paging_bind_task(arkrtos_task_t *p_task, uint32 space) {
```

**Bind a task to an address space**
**返回**：0 = bound; -1 = bad task pointer / bad space
Binding only stores a number; the switch happens lazily, at the next
schedule to that task. That is deliberate: binding inside the loader
must not change the translation of the frame it is still writing.

### `uint32 arkrtos_paging_space_of(arkrtos_task_t *p_task) {`

```c
uint32 arkrtos_paging_space_of(arkrtos_task_t *p_task) {
```

**Space a task is bound to (0 for unbound / unknown)**

### `uint32 arkrtos_paging_space_task_live(uint32 space) {`

```c
uint32 arkrtos_paging_space_task_live(uint32 space) {
```

**Has this space a live task whose stack sits in the App window**
- `space`：0 .. arkrtos_port_paging_space_count()-1
**返回**：1 = yes (a bound task is still running on it), 0 = no
The loader must not hand a space to a new program while some task
still runs on it: exec/fork release the space when the program
exits, and that recycles the frames of the live task (its next
resume reads a zero page and ertn jumps to address 0).
arkrtos_paging_space_of() alone cannot answer this: an unbound task
reports 0 as well, so "space 0" would look busy forever. A binding
is only real for a task whose stack lives in the App window VA
(that is exactly what the loader and the R3 demo bind), so the
window test is the binding test.
Callers: arkrtos_elf.c, picking a space for exec and for fork.
Cold path only (one walk over the task table while a program loads).

### `#if (ARKRTOS_USE_LINUX_FORK == 1)`

```c
#if (ARKRTOS_USE_LINUX_FORK == 1)
```

**把一个地址空间的帧还给帧池（空间回收，U-3 遗留）**
- `space`：0 .. arkrtos_paging_space_count()-1
**返回**：0 = 已归还（本来就没拿过也算 0，幂等）；-1 = 空间号越界；
-2 = 这一档没有帧池（PS=20 静态窗口）；-3 = 调用者正站在窗口里，
本轮一个字节都不动；-4 = 帧池拒绝（原样透出它的 -1/-3）
调用点只有装载器：它挑中的空间一定没有活实例（台账判据），所以
撤窗口条目不会打断任何正在跑的程序。撤条目的理由见 port 侧注释
—— 帧回到池子里而旧条目还指着它，是「两个空间共享同一块物理页」
这种只在很久以后才显形的错。归还之后空间仍然存在，下一次
activate() 重新要帧，于是反复 exec 不再把池子一格一格吃掉。

### `int32 arkrtos_paging_space_clone(uint32 src, uint32 dst) {`

```c
int32 arkrtos_paging_space_clone(uint32 src, uint32 dst) {
```

**Copy one space's window content into another (U-19, fork)**
**返回**：0 = copied; -1 = bad space / same space; -2 = dst already has
frames; -3 = frame pool refused (everything taken was rolled back)
Thin forward. The caller (the ELF loader) has already checked that
dst has no live instance; the port re-checks that dst is empty so a
bug there cannot overwrite another process's memory silently.

### `int32 arkrtos_paging_frame_alloc(uint32 count, uint32 *p_base) {`

```c
int32 arkrtos_paging_frame_alloc(uint32 count, uint32 *p_base) {
```

**Allocate a run of contiguous 4 KB page frames from the board pool**

### `int32 arkrtos_paging_frame_free(uint32 base, uint32 count) {`

```c
int32 arkrtos_paging_frame_free(uint32 base, uint32 count) {
```

**Return a run of contiguous 4 KB page frames (all-or-nothing)**

### `uint32 arkrtos_paging_frame_total(void) {`

```c
uint32 arkrtos_paging_frame_total(void) {
```

**Total frames in the board pool (0 when there is none)**

### `uint32 arkrtos_paging_frame_used(void) {`

```c
uint32 arkrtos_paging_frame_used(void) {
```

**Frames currently allocated from the board pool**

### `uint32 arkrtos_paging_pair_total(void) {`

```c
uint32 arkrtos_paging_pair_total(void) {
```

**Pair-level window readout: forwards to the port's ledger**
This layer adds no arithmetic on purpose. "Which pairs are
mapped" is a property of the port's TLB/ledger, and a second
copy of that truth here is exactly how the two drift apart.

### `uint32 arkrtos_paging_swap_stat(uint32 which) {`

```c
uint32 arkrtos_paging_swap_stat(uint32 which) {
```

**Page replacement readout (U-16): forwards to the port's ledger**

### `int32 arkrtos_paging_map_span(uint32 va, uint32 pa, uint32 size, arkrt`

```c
int32 arkrtos_paging_map_span(uint32 va, uint32 pa, uint32 size, arkrtos_mpu_mem_t mem) {
```

**Register a run-time dynamic mapping, page by page**
- `va`：virtual base (4 KB aligned)
- `pa`：physical base (4 KB aligned)
- `size`：bytes (non-zero multiple of 4 KB)
- `mem`：RAM / ROM / PERIPH_RO / PERIPH_RW
**返回**：0 = all pages registered and auditable; -1 = refused
The port owns the TLB, so it also owns the decision of what may be
added at run time (static-overlap refusal, STLB way budget). This
layer only does the arithmetic: alignment, the page count cap, and
the page-by-page loop so a caller never has to remember that one
TLB entry covers two pages.
A failure part-way leaves the earlier pages in place. That is not a
silent partial success: the return code is -1 and
arkrtos_paging_map_pages() shows how many pages did land. The honest
reason is that there is no unmap path on this port yet (debt U-15),
and pretending to roll back would need one.

### `uint32 arkrtos_paging_map_pages(void) {`

```c
uint32 arkrtos_paging_map_pages(void) {
```

**How many pages have been registered through map_span()**
**返回**：cumulative page count (0 on any build without the paging backend)

### `int32 arkrtos_paging_unmap_span(uint32 va, uint32 size) {`

```c
int32 arkrtos_paging_unmap_span(uint32 va, uint32 size) {
```

**Undo pages registered through map_span() (U-15)**
- `va`：Base of the span, 4 KB aligned
- `size`：Bytes, non-zero multiple of 4 KB
**返回**：0 = every page is gone; <0 = the port's own reason for the page that
failed (-1 alignment, -2 static span, -4 not registered)
The loop stops at the first refusal on purpose: a caller that asks
to unmap a span it never mapped should hear about it instead of
getting a "done" that quietly skipped half the pages. Pages already
unmapped stay unmapped (same honest partial-progress rule as
map_span(), and for the same reason: no rollback without a re-map).
s_pg_map_pages counts pages that ARE mapped, so it drops by exactly
the number of pages this call took out.

### `uint32 arkrtos_paging_dyn_used(void) {`

```c
uint32 arkrtos_paging_dyn_used(void) {
```

**How many dynamic mapping slots are in use right now**
**返回**：used slot count (0 on any build without the paging backend)
This is the readout that was missing while maps could only be
added: a driver that registered eight 4 KB pages had no way to see
how close it was to the table being full.

### `static uint8 arkrtos_paging_span_has(unsigned long base, uint32 size, `

```c
static uint8 arkrtos_paging_span_has(unsigned long base, uint32 size, unsigned long uva, uint32 len) {
```

**整段是否落在给定窗口里**
- `base/size`：窗口（base 不为 0 才算有效）
- `uva/len`：待判的一段
**返回**：1 = 整段在窗口内；0 = 不在 / 窗口记录坏了
判据是「整段」不是「首地址」：只查首字节时，一个刚好跨出窗口
末尾的指针会让拷贝循环走进未映射页，在内核态变成 refill 致命
—— 那正是这条接口要消灭的「内核陪着 fault」。

### `int32 arkrtos_paging_user_copy(unsigned long rom_start, uint32 rom_siz`

```c
int32 arkrtos_paging_user_copy(unsigned long rom_start, uint32 rom_size, unsigned long ram_start, uint32 ram_size, uint32 space, uint32 installed, void *kern, const void *user, uint32 len, uint8 write) {
```

**受控访问用户地址的本体（读写两个方向共用一套判据）**
**返回**：0 = 已拷贝；-1 参数非法；-2 没有用户窗口；-3 整段不在窗口内；
-4 当前装着的不是调用者自己的地址空间
拷贝走的是「当前装着的那份翻译」，所以 -4 不是多余的保守：
空间不对时读到的是另一个 App 的帧，那是**静默错答案**，比报错
糟得多。判据全部在第一次 load/store 之前完成，因此拒绝一次非法
指针不会在内核态产生任何异常。

### `int32 arkrtos_copy_from_user_task(arkrtos_task_t *p_task, void *dst, c`

```c
int32 arkrtos_copy_from_user_task(arkrtos_task_t *p_task, void *dst, const void *usrc, uint32 len) {
```

**从指定任务的用户缓冲区拷到内核缓冲区（内核内部）**
**返回**：0 = 已拷贝；-1/-2/-3/-4 同上
内核任务（is_priv != 0）一律 -2：它没有用户窗口，拿一个「用户
指针」进来是契约错误，不应该被当成合法调用。

### `int32 arkrtos_copy_to_user_task(arkrtos_task_t *p_task, void *udst, co`

```c
int32 arkrtos_copy_to_user_task(arkrtos_task_t *p_task, void *udst, const void *src, uint32 len) {
```

**从内核缓冲区拷到指定任务的用户缓冲区（内核内部）**

### `int32 arkrtos_copy_from_user(void *dst, const void *usrc, uint32 len) `

```c
int32 arkrtos_copy_from_user(void *dst, const void *usrc, uint32 len) {
```

**从当前任务的用户缓冲区拷出**

### `int32 arkrtos_copy_to_user(void *udst, const void *src, uint32 len) {`

```c
int32 arkrtos_copy_to_user(void *udst, const void *src, uint32 len) {
```

**往当前任务的用户缓冲区拷入**

### `int32 arkrtos_paging_stats(uint32 *p_checked, uint32 *p_bad, uint32 *p`

```c
int32 arkrtos_paging_stats(uint32 *p_checked, uint32 *p_bad, uint32 *p_bad_base) {
```

**Read the audit counters (kernel/shell only).**
- `p_checked`：Receives the number of spans audited, may be 0.
- `p_bad`：Receives the number of spans no mapping covers, may be 0.
- `p_bad_base`：Receives the base of the first bad span, may be 0.
**返回**：0 when the port brought the page tables up, -1 when it did not.

## kernelsrc/src/arkrtos_smp.c

**SMP 骨架实现：每核状态、次核启动、核间中断（默认关）**
这个文件只做四件事，不多做一件：
1) 维护每核状态表与在线掩码；
2) 引导次核（CPU0 直接上线，其余交给 port 层）；

### `static void smp_mask_set(uint32 cpu) {`

```c
static void smp_mask_set(uint32 cpu) {
```

**原子置位在线掩码的某一位**
> 说明：用 CAS 重试而不是读-改-写：两个次核同时上线时，读-改-写会丢掉一个。

## kernelsrc/src/arkrtos_smp_sched.c

**调度分核（AMP）实现：每核运行队列 + 显式迁移 + 次核切换**
五件事，按调用者分：
- CPU0 任务侧：arkrtos_smp_sched_task_to / _task_back（迁移）；
- CPU0 节拍侧：arkrtos_smp_sched_poll（收回归还的任务）；

### `uint32 arkrtos_smp_trap_stack_base(void) {`

```c
uint32 arkrtos_smp_trap_stack_base(void) {
```

**本核静态 trap 栈的地址区间（含头不含尾）**
次核异常入口与调度器用它回答一个问题：**这个帧指针是不是落在
trap 栈上**。落在上面只有一个解释——这次异常打断的是上一次异常的
处理程序（嵌套异常），此时帧不能当成任务上下文保存/恢复，栈也要
接着被打断的那一段往下用（见 arkrtos_context.S 次核入口）。

### `static int32 sms_balance_step(void) {`

```c
static int32 sms_balance_step(void) {
```

**策略主体：在 CPU0 的节拍里跑一次**
**返回**：本次自动迁出的任务数
> 说明：只在 CPU0 调用；它读 CPU0 的就绪集、改次核队列，两者都已有锁。

### `static uint32 sms_sym_switch(uint32 cpu, uint32 frame) {`

```c
static uint32 sms_sym_switch(uint32 cpu, uint32 frame) {
```

**对称档的次核切换：完全复用全局调度器，只补两件本核的事**
与 AMP 档的差别只有"选谁"：AMP 从本核小队列里选，对称档从全局
就绪集里选（`arkrtos_sched_is_switching()` 内部走 `arkrtos_sym_pick`，
会自动跳过"正在别的核上跑"的任务）。保存帧、改状态、换窗口、写
PRMD 全部由 `arkrtos_sched_activate()` 那条既有路径完成——次核
与 CPU0 走同一份实现，这是"对称"二字的实际含义。
两件本核独有的收尾：
1) 装窗口的计划要在换帧**之前**算好（`sms_plan_prepare`），
因为真正的安装发生在 `arkrtos_smp_sched_prepare` 里，那时
sp 已经切到本核静态栈；
2) 换完之后要把内核锁拿回到目标任务被换下时的深度，并登记
"本核在跑它"（`arkrtos_smp_sym_switch_in`）。

### `uint32 arkrtos_smp_sched_resume(uint32 cpu, uint32 frame) {`

```c
uint32 arkrtos_smp_sched_resume(uint32 cpu, uint32 frame) {
```

**故障摘任务后、次核现场「续上」新任务**
- `cpu`：本核号（必须是次核）
- `frame`：已由 arkrtos_cpu_fault_kill() 换成的新任务帧
**返回**：要 ertn 恢复的帧（当前原样返回）
与 sms_sym_switch 的区别只有「换人」这一步：故障路径里
arkrtos_sched_activate() 已经把 current 换成别人了，这里只补
两件本核的事：
1) 算好装窗口/补 PRMD 的计划（s_pend_space / s_pend_priv）——
真正的安装在次核汇编出口的 arkrtos_smp_sched_prepare() 里，
那时 sp 已切到本核静态栈；
2) 登记「本核在跑它」并把内核锁拿回到目标任务被换下时的深度。
为什么不直接调 arkrtos_smp_sched_switch：它开口就问
arkrtos_sched_is_switching()，而故障路径已经换完人，答案必然是
「不用换」，于是本核的 s_cur / user_in / 窗口计划全部停在旧任务上。
> 说明：「半配置任务」在这里不做拒绝：sms_plan_prepare 的载荷检查只在
装载窗口里可能出现，而装载全程持内核锁，本核此刻正处在这条故障
路径上，天然不可能与它重叠。即便真碰上，也只会退化成「这一拍不装
窗口」，绝不比停在旧任务上更糟。

### `void arkrtos_smp_sched_prepare(void *frame) {`

```c
void arkrtos_smp_sched_prepare(void *frame) {
```

**次核恢复现场前的最后一步：装窗口 + 补帧特权级（R3）**
- `frame`：即将被 ertn 恢复的帧（可能就是另一个任务的帧）
由 arkrtos_context.S 的次核异常入口在**切到本核静态栈之后**调用，
与引导核的 la_switch_prepare 同形。三件事的顺序不能换：
1) 先装窗口（帧本身可能就在新空间的页里，不先装就对不上）；
2) 再按请求补 PRMD.PPLV；
3) 清请求（一次性消费，绝不残留给下一次恢复）。
装失败时把 s_win_space 复位成「没装过」并把返回码记下来 ——
下一个用户任务在次核上必然取指失败，读数会如实报 FAIL，
这里不假装成功。

### `int32 arkrtos_smp_sched_sym_stat(uint32 cpu, uint32 *out) {`

```c
int32 arkrtos_smp_sched_sym_stat(uint32 cpu, uint32 *out) {
```

**对称档读数：次核上"用户任务真的跑起来"的证据**
- `cpu`：核号（必须是次核；0 号核走引导核自己的统计）
- `out`：至少 4 个字的数组，依次写：
[0] 切入非特权（PLV3）任务的次数（只数成功换帧的那一次）
[1] 本核换帧次数
[2] 本核当前任务下标（0xFFFFFFFF = 空闲）
[3] 本核节拍计数
**返回**：0=成功；-1=out 为空 / 核号非法 / 该核没有对称调度
> 说明：给 QEMU 夹具用。`out[0] >= 1` 是"用户任务在次核上跑过"的硬证据，
不需要靠串口时序或日志先后去猜。

## kernelsrc/src/arkrtos_task.c

**查询任务栈使用情况（峰值法）**
- `task_id`：任务号（从 1 开始）
- `out3`：输出数组：out3[0]=总字节，out3[1]=峰值已用字节，out3[2]=剩余字节
**返回**：0=成功，-1=参数非法

### `#include "arkrtos_cfg.h" #include "arkrtos_log.h" #include "arkrtos_sh`

```c
#include "arkrtos_cfg.h" #include "arkrtos_log.h" #include "arkrtos_shell.h" #include "arkrtos_task.h" #include "arkrtos_guard.h" #if (ARKRTOS_USE_SWAP_ROLLBACK == 1)
```

**Ark RTOS 任务调度与系统调用分发实现**
实现任务调度器、上下文切换的 C 侧逻辑、SVC 系统调用分发，以及任务控制接口。
中断入口（SysTick_Handler/HardFault_Handler）在 board/ 中实现，
它们最终调用本文件的 arkrtos_kernel_tick_handler / arkrtos_hardfault_handler。
微秒级延时由 port 层 arkrtos_port_delay_us() 实现，依赖系统主频 SystemCoreClock。
`@author xw`
`@date 2026.05.03`

### `unsigned long arkrtos_cpu_fault_kill_sig(uint32 fault_type, int32 sig)`

```c
unsigned long arkrtos_cpu_fault_kill_sig(uint32 fault_type, int32 sig) {
```

**把「当前任务」直接摘掉并切走，不重启，按信号 sig 记账（T131）**
- `fault_type`：故障类型（只用于记录）
- `sig`：终止该任务的信号号（Linux 语义：11=SIGSEGV、4=SIGILL、5=SIGTRAP）
**返回**：可恢复的任务栈指针（非 0 时由板级层 resume_task 完成切换）；
0 表示没有可切换的任务，板级层应停机
与 arkrtos_cpu_fault_handler() 的差别只有一条，但这条决定一切：
**不调 arkrtos_task_recover_mark()**。故障若按「重启该任务」处理，
重启后第一条指令还是那次故障，于是无限重启（T131 实测：动态 ELF
程序在 ld.so 入口上重跑，指针变成垃圾，最后把内核拖进 refill
fatal）；按 Linux 的默认动作（SIGSEGV/SIGILL/SIGTRAP = 终止）摘掉
才对。fork 出来的子任务被摘掉后，父进程的 wait4 会照常收尸
（arkrtos_linux_abi_on_task_exit 就在这里调）。
收尾顺序与 arkrtos_task_kill_internal() 里那段一样，只是把
「自己切走」换成「返回下一个任务的栈指针」：本函数是在异常里调用的，
异常出口要靠返回的帧来 ertn，不能让 kill_internal 里那条
ARKRTOS_SWITCH_TASK() 在异常上下文中执行。
资源回收（互斥锁交接、VFS 句柄）刻意不在这里做：与
arkrtos_cpu_fault_handler() 的禁用分支同一取舍 —— 故障路径里不做
文件 I/O，句柄由 arkrtos_vfs_app_open() 在下次打开时回收。

### `unsigned long arkrtos_cpu_fault_kill(uint32 fault_type) {`

```c
unsigned long arkrtos_cpu_fault_kill(uint32 fault_type) {
```

**摘掉当前任务并切走，不重启（U-22：mprotect 违规写的处置；信号固定 SIGSEGV）**
- `fault_type`：故障类型（只用于记录）
**返回**：可恢复的任务栈指针（非 0 时由板级层 resume_task 完成切换）；0 = 无可切换任务

### `int32 arkrtos_stack_guard_check(int32 slot) {`

```c
int32 arkrtos_stack_guard_check(int32 slot) {
```

**校验一个任务的栈底保护字（0 基槽位）**
**返回**：1 = 保护字已被踩，0 = 正常或该任务未布防
判据是「栈底那一个字还是不是 ARKRTOS_STACK_END_FLAG_VAL」。
和「保存的 PSP 低于栈底」不是同一件事：陷阱帧、越界指针、
DMA 写穿都能让栈底被改写而保存下来的 PSP 仍在上方。
报一次就置 reported，避免每个节拍都往故障环里塞同一条记录；
布防位保持不清，这样切换路径仍会据此把任务摘除。

### `static int32 arkrtos_sym_pick(void) {`

```c
static int32 arkrtos_sym_pick(void) {
```

**对称档的就绪选择：跳过"正在别的核上跑"的任务**
与 arkrtos_ready_top() 是同一条两级位图查找，只多两条判据：
1) 同优先级桶要沿环形链表走，找第一个不在别的核上跑的任务；
不能只看桶头——桶头很可能正是次核上跑着的那一个（status 仍是
RUNNING、仍挂在桶里，时间片轮转依赖这一点）。
2) 整个桶都被别的核占了就继续看下一个优先级，而不是返回它。
位图自愈的两条判据与 arkrtos_ready_top() 完全一致（组有位而组内
无位、位有而桶头为空/越界），这里不另立一套。

### `static int32 arkrtos_sched_lock_blocks(void) {`

```c
static int32 arkrtos_sched_lock_blocks(void) {
```

**检查调度器锁是否被持有（阻塞类接口的编程错误防护）**
**返回**：1=已锁定（调用方应忽略本次阻塞请求），0=未锁定
在调度器锁定期间调用阻塞接口会破坏任务状态一致性，
此处忽略请求并记录一条故障记录，便于定位问题代码。

### `void arkrtos_task_entry_return(void) {`

```c
void arkrtos_task_entry_return(void) {
```

**任务入口函数返回时的回收入口**
内核约定任务入口要么死循环、要么显式调 arkrtos_task_kill_internal()。
入口一旦返回，旧实现里初始栈帧的 ra 是 0，PC 跳到地址 0 取指，
硬件报 INE（ecode=0x0d）、era=0 —— 现场与「野指针打飞」完全同形，
排查代价极高（docs/QEMU模拟器移植与验证 §5.13.4 记的就是这一族）。
现在移植层把初始 ra 指向本函数：返回即按「自我结束」收尸，日志留痕，
然后停在本任务上下文里 wfi，等调度器把本核切给别的任务。
> 说明：不返回。PLV3 的任务走不到这里（特权级不允许直呼内核函数），
它们返回时仍落到 App 故障处理（重启该 App）。

### `void arkrtos_sched_lock_internal(void) {`

```c
void arkrtos_sched_lock_internal(void) {
```

**获取调度器锁（用户任务经 SVC 调用）**
累加嵌套计数后禁止任务切换，但不关闭中断。
临界区内不得调用阻塞接口（会被忽略并记录故障）。

### `uint32 arkrtos_sched_unlock_internal(void) {`

```c
uint32 arkrtos_sched_unlock_internal(void) {
```

**释放调度器锁**
**返回**：剩余嵌套层数（0 表示已完全解锁）
计数归零时主动触发一次任务切换，补偿锁定期间被推迟的调度。

### `int32 arkrtos_sched_lock_count_internal(void) {`

```c
int32 arkrtos_sched_lock_count_internal(void) {
```

**查询调度器锁嵌套层数**
**返回**：当前嵌套层数（0 表示未锁定）

## kernelsrc/src/arkrtos_tickless.c

**Ark RTOS tickless idle 实现**
设计取舍见 arkrtos_tickless.h。这里只补四件实现上的事：
1) 相位（phase）必须由软件记住，不能只看硬件。
被别的中断提前叫醒时，走过的计数往往不是整拍，余数如果丢掉，

### `static uint32 arkrtos_tl_settle(void) {`

```c
static uint32 arkrtos_tl_settle(void) {
```

**结算这一次中断：算出走过几个整拍，并把硬件摆回正确相位**
**返回**：整拍数（可以为 0：这次中断本身就是那一拍，由调用方补 1 次节拍体）

## kernelsrc/src/arkrtos_vfs_lfs.c

**把 Ark RTOS 的老门面 arkrtos_fs（littlefs）接成 ark_vfs 的一个文件系统**
目的只有一个：让 /mnt/<卷> 这条 Linux 风格路径真的能读写文件，
而不是再造一个 littlefs 绑定。这里不 include 任何 lfs 头，
只用 arkrtos_fs.h 已经公开的那几个入口。

### `static int32_t p_abs(const char *rel, char *out, uint32_t cap) {`

```c
static int32_t p_abs(const char *rel, char *out, uint32_t cap) {
```

**rel（相对挂载点、无前导 '/'）-> 卷内绝对路径**

### `static int32_t p_io(const char *what, const char *path) {`

```c
static int32_t p_io(const char *what, const char *path) {
```

**出错时把原始错误码落到日志，再返回统一的 ARK_E_IO**

### `static int32_t p_open_create_err(const char *path) {`

```c
static int32_t p_open_create_err(const char *path) {
```

**新建/截断失败时把原因说准：父目录不存在不是 backend error**
littlefs 在 LFS_O_CREAT 时，若父目录不存在就回 LFS_ERR_NOENT。
这一条曾经统一走 p_io()，于是在 /mnt/nor/nodir/x.txt 上打印的是
"FAILED (-11: backend error)"——把一个「父目录不存在」报成了
「驱动出错」。而父目录存在时同一个调用是成功的，所以这不是
「新建文件只能落卷根」，是错误码把原因吃掉了。
