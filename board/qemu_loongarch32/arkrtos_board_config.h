/**
* @file arkrtos_board_config.h
* @brief Ark RTOS 板级配置 - 通用 LoongArch32 参考目标（单核，PLV0）
* @note  **LoongArch32 的支持面是 MCU 级**（2026-12-02 用户裁定）：市面上只有
*        MCU 级 LA32 芯片，没有带 MMU 的 LA32，所以本目标跑 PLV0、不开分页、不做
*        特权分离。执行载体是本机自建的 `qemu-system-loongarch32`（源
*        gitee.com/loongson-edu/la32r-QEMU，机器 `ls3a5k32`），已实跑六组读数；
*        构建方法见 `docs/QEMU模拟器移植与验证.md` §6.1。
* @details 这一份配置同时承担两件事：
*
*          1) **芯片几何**：沿用 LoongArch virt 的约定（DRAM 0x0 起 128 MB、
*             低 1 MB 归 boot_info、内核镜像从 2 MB 起、静态区从 3 MB 起）。
*             这些数字在 la64 上是实测标定过的，**在 LA32 上没有任何实测**：
*                 DRAM   base 0x00000000  size 128 MB（低 1 MB 归 boot_info）
*                 UART   ns16550a @ 0x1FE001E0
*                 EENTRY 异常入口（CSR 0xC），无独立向量表基址
*                 rdtime 100 MHz / 定时器 TCFG 计数 25 MHz（la64 实测值）
*
*          2) **功能面**：与 la64 的 QEMU 目标对齐 —— 控制台 Shell、日志环、
*             块设备（RAM 模拟 NOR）/ littlefs / VFS / procfs、UTEST 全部打开，
*             介质由板级 drvblk.c 在 RAM 里提供。看门狗与 Flash 控制器仍然
*             关掉：这台参考映射上没有它们。
*
*          ## 验证状态（必读）
*
*          **已在本机自建的 `qemu-system-loongarch32`（机器 `ls3a5k32`）上实跑**，
*          读数包括：节拍 1000 tick / 500 ms（5 轮以上）、[A]/[B] 双向唤醒、
*          存储栈 `[FS] PASS`（含「不擦除就覆写必须被拒」的负对照）、Shell 的
*          `version` / `info` / `task` / `stack check`（栈底水位最差 47%）。
*          门禁是 `tools/la32_mcu_gate.py`（ci_gate 项 `la32-mcu`）。
*
*          **但这是模拟器的读数，不是硅片的读数**：QEMU 不建模总线时序、
*          cache、真实 Flash 电离与外部中断延迟，且没有 LA32 实板可对照。
*          时序类结论（周期抖动、唤醒延迟）只能当「逻辑上成立」，
*          不能当「LA32 硬件上达到某指标」。
*          UART / rdtime 的频率常量与本文件几何仍沿用 la64 virt 约定
*          （`ls3a5k32` 的串口地址恰好一致），换真板必须重新标定。
*
* @note 本文件先于 config/arkrtos_partition.h 被包含（见 arkrtos_config.h
*       的加载顺序），所以这里定义的 CHIP_* 就是最终值——分区头里的同名
*       宏都带 #ifndef 守卫。
* @author xw
*/

#ifndef __ARKRTOS_BOARD_CONFIG_H__
#define __ARKRTOS_BOARD_CONFIG_H__

/* ============================================================
 * 一、架构选择
 * @brief 必须在 arkrtos_arch.h 被包含之前定义 ARKRTOS_ARCH_CORE，否则
 *        arch.h 会按未定义的 ARKRTOS_CPU_ARCH 走 #error 分支。
 *        这里不能写 ARKRTOS_CPU_CORE_LA64（那个宏此刻还不存在），
 *        只能写它的字面值 0x0302，注释标明来源。
 * ============================================================ */
#undef  ARKRTOS_ARCH_CORE
#define ARKRTOS_ARCH_CORE           0x0301u   /* = ARKRTOS_CPU_CORE_LA32 */

/* ============================================================
 * 二、芯片几何（参考映射：LoongArch virt 约定 / LoongArch32）
 * ============================================================ */

/* 内核镜像区间：ELF 装载器把 PT_LOAD 段直接拷到这里。
 * 基址 2 MB 沿用 la64 virt 的要求（低 1 MB 是 boot_info）。本目标当前没有
 * 可运行的装载器，这个值只是与 la64 保持同一套几何，便于将来接真实板。 */
#define CHIP_FLASH_BASE              0x00200000u
#define CHIP_FLASH_SIZE              (1024 * 1024)

/* 静态数据 / 内核 RAM 池区间：从内核镜像区间之上开始，8 MB。
 * KERNEL_RAM_BASE = CHIP_RAM_BASE + SHARE_RAM_SIZE（见分区头的推导）。 */
#define CHIP_RAM_BASE                0x00300000u
#define CHIP_RAM_SIZE                (8 * 1024 * 1024)

/* 没有 CCM / TCM。填 0 让分区头不派生 CCM 段，链接脚本也就不生成它。 */
#define CHIP_CCM_BASE                0u
#define CHIP_CCM_SIZE                0u

/* ============================================================
 * 三、平台常量（供 port 与板级代码使用）
 * ============================================================ */

/* TCFG 定时器的计数时钟。实测标定：InitVal = 2,000,000 时 10 s 内进入
 * 125 次中断（80 ms/次），折合 25 MHz；InitVal = 1,000,000 测得 245 次，
 * 略低于线性预期，以 2M 那组为准。 */
#define ARKRTOS_PORT_TIMER_HZ        25000000u

/* rdtime 的计数时钟。实测：rdtime.d 走 1e9 ticks 用掉约 10.0 s 主机时间
 * （含启动约 10.19 s），折合 100 MHz。delay_us 与 get_timer_counter 用它。 */
#define ARKRTOS_PORT_RDTIME_HZ       100000000u

/* ns16550a（控制台）。寄存器按字节寻址，与 16550 布局一致。 */
#define ARKRTOS_QEMU_UART_BASE       0x1FE001E0u
#define ARKRTOS_QEMU_UART_REG_SHIFT  0u

/* ============================================================
 * 四、能力开关
 * @details LA64 硬件有 FPU，但这一版没有启用 FPU 上下文保存（任务切换不存
 *          FPR/ FCCR），所以 FPU 开关必须关掉：打开却没有上下文管理，
 *          多任务共用浮点寄存器会静默算错。
 *          MPU / 特权分离同样关掉——本移植只跑 PLV0，没有页表或地址窗口
*           隔离，关掉不等于"做不到"，只是这一版没有搭起来。
 * ============================================================ */
#undef  ARKRTOS_USE_FPU
#define ARKRTOS_USE_FPU              0
#undef  ARKRTOS_USE_MPU
#define ARKRTOS_USE_MPU              0
#undef  ARKRTOS_USE_PRIV
#define ARKRTOS_USE_PRIV             0

/* 平台复位入口：shell 的 reboot 命令走 arkrtos_board_reboot()。本目标没有
 * 复位机制，那个实现会打印一句说明后停机 —— 但入口必须存在，否则命令
 * 会变成"未实现的静默成功"。 */
#define ARKRTOS_PLATFORM_REBOOT_PORT 1

/* 心跳合同：没有看门狗，守卫真咬人的前提不存在，直接关掉。 */
#undef  ARKRTOS_USE_KERNEL_GUARD
#define ARKRTOS_USE_KERNEL_GUARD     1
#undef  ARKRTOS_WDG_ENABLE
#define ARKRTOS_WDG_ENABLE           0

/* ============================================================
 * 五、功能面（与 la64 的 QEMU 目标对齐：控制台 + 存储栈 + 自检）
 * @details 打开的是「能在 la64 上跑通的那一组」：LOG / LOG_RING / BLK / FS /
 *          VFS / VFS_LFS / PROCFS / SHELL / UTEST。这样做的目的是让编译面
 *          与 la64 的实跑面**同一套代码路径**，而不是「la32 编一个小内核」。
 *
 *          **读数来自自建的 qemu-system-loongarch32（ls3a5k32），不是硅片**：
 *          下面每一个打开的功能都在模拟器上跑过（读数清单见本文件顶部）。
 *          仍要读清的边界：模拟器不建模 cache / 总线时序 / Flash 电离 /
 *          外部中断延迟，「la64 全绿」与「la32 模拟器全绿」都不能推出
 *          「LA32 硬件全绿」。
 * ============================================================ */

#undef  ARKRTOS_USE_LOG
#define ARKRTOS_USE_LOG              1
#undef  ARKRTOS_USE_LOG_RING
#define ARKRTOS_USE_LOG_RING         1

/* 存储栈：没有 NOR / eMMC，介质由 board/qemu_loongarch32/drvblk.c 在 RAM 里
 * 模拟 NOR 语义（擦除 4 KB、写只能 1->0），与 la64 目标同一份约定。 */
#undef  ARKRTOS_USE_BLK
#define ARKRTOS_USE_BLK              1
#undef  ARKRTOS_USE_FS
#define ARKRTOS_USE_FS               1
#undef  ARKRTOS_USE_VFS
#define ARKRTOS_USE_VFS              1
#undef  ARKRTOS_USE_VFS_LFS
#define ARKRTOS_USE_VFS_LFS          1
#undef  ARKRTOS_USE_PROCFS
#define ARKRTOS_USE_PROCFS           1

/* 动态装载 / MiniApp / POSIX / 网络：仍然关掉。APPPACK / APPRUN 需要的是
 * 装载器 + 地址窗口（la32 侧连执行载体都没有），POSIX / LWIP / SOFTBUS 与
 * 「移植」本身无关，打开只会把编译面撑大而不增加任何证据。 */
#undef  ARKRTOS_USE_MINIAPP
#define ARKRTOS_USE_MINIAPP          0
#undef  ARKRTOS_USE_POSIX
#define ARKRTOS_USE_POSIX            0
#undef  ARKRTOS_USE_LWIP
#define ARKRTOS_USE_LWIP             0
#undef  ARKRTOS_USE_SOFTBUS
#define ARKRTOS_USE_SOFTBUS          1
#undef  ARKRTOS_USE_SHELL
#define ARKRTOS_USE_SHELL            1
#undef  ARKRTOS_USE_APPPACK
#define ARKRTOS_USE_APPPACK          0
#undef  ARKRTOS_USE_APPRUN
#define ARKRTOS_USE_APPRUN           0
#undef  ARKRTOS_USE_FLASHAPP
#define ARKRTOS_USE_FLASHAPP         0
#undef  ARKRTOS_USE_IMAGE_SIGN
#define ARKRTOS_USE_IMAGE_SIGN       1
#undef  ARKRTOS_USE_QSPI
#define ARKRTOS_USE_QSPI             0
#undef  ARKRTOS_AUTOMOUNT_NOR
#define ARKRTOS_AUTOMOUNT_NOR        0

/* 调试 / 度量 / 自检：RTSTAT 需要周期计数器（本 port 明确返回 -1），
 * SCHED_STAT 量的是 DWT CYCCNT（本 port 明确返回 0），开着只会得到
 * "每次切换都是 0 周期" 的假读数，所以一并关掉。 */
#undef  ARKRTOS_USE_RTSTAT
#define ARKRTOS_USE_RTSTAT           0
#undef  ARKRTOS_USE_SCHED_STAT
#define ARKRTOS_USE_SCHED_STAT       0
#undef  ARKRTOS_USE_MDK_TRACE
#define ARKRTOS_USE_MDK_TRACE        1
#undef  ARKRTOS_USE_CM_BACKTRACE
#define ARKRTOS_USE_CM_BACKTRACE     0
#undef  ARKRTOS_USE_CRASH_LOG
#define ARKRTOS_USE_CRASH_LOG        1
#undef  ARKRTOS_USE_AUDIT
#define ARKRTOS_USE_AUDIT            1
#undef  ARKRTOS_USE_UTEST
#define ARKRTOS_USE_UTEST            1
#undef  ARKRTOS_USE_SECCHECK
#define ARKRTOS_USE_SECCHECK         1
#undef  ARKRTOS_HW_SAFE
#define ARKRTOS_HW_SAFE              1

/* 单核：SMP 关掉。没有 LA32 运行载体，多核连调度行为都无从观察。 */
#undef  ARKRTOS_USE_SMP
#define ARKRTOS_USE_SMP              0

/* 软定时器服务任务的栈（字）。本 port 的陷阱帧压在被中断任务的栈上，
 * 一帧 128 B（arkrtos_context.S: addi.w $sp,$sp,-128），C 处理链每层序言 128 B。
 * 96 字 = 384 B 撑不住「深层休眠 sp + 一帧 + 处理链」，一旦溢出会向下踩坏紧邻
 * 的静态量（LA64 上就因此把 g_hwsafe_dev_n 写成 trace 返回地址，见
 * docs/MMU进程模型与ELF装载.md 的排查记录）。给 256 字 = 1 KB。 */
#undef  ARKRTOS_TIMER_TASK_STACK_WORDS
#define ARKRTOS_TIMER_TASK_STACK_WORDS (256)

/* 启动/idle 上下文栈守卫：与 qemu_loongarch64 同档打开，否则这一档就拿不到
 * 实测余量读数（见 docs/QEMU模拟器移植与验证.md 5.13.4）。 */
#undef  ARKRTOS_USE_STACK_GUARD
#define ARKRTOS_USE_STACK_GUARD      1


#endif /* __ARKRTOS_BOARD_CONFIG_H__ */
