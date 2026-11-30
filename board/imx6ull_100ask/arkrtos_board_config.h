/**
* @file arkrtos_board_config.h
* @brief Ark RTOS 板级配置 - QEMU `mcimx6ul-evk` / 百问网 100ask i.MX6ULL
* @details 这一份配置同时承担两件事：
*
*          1) **芯片几何**：QEMU 的 `mcimx6ul-evk` 把 512 MB DDR 挂在
*             0x80000000（`hw/arm/fsl-imx6ul.c`，`-m 512M` 到 0xA0000000 为止，
*             再往上是 A7 私有区 GIC 等，不许当 RAM 用）。这里把镜像区放在
*             DDR 起始 2 MB，数据区紧随其后 8 MB —— 两者都是 DDR，`-kernel`
*             收 ELF 时按 PT_LOAD 的 paddr 直接搬进去，.data 的 LMA 与 VMA
*             相同，启动代码不用搬运 .data。
*
*          2) **功能裁剪**：这是 Cortex-A7 在内核里的第一个 bring-up 档，
*             只要求三条链路：CNTP 节拍、就地任务切换、UART1 串口读数。
*             MPU（A-profile 本来就没有）/ MMU 按任务分页 / 特权分离 /
*             文件系统 / Shell / 日志 / 软总线全部关掉，让第一次上板失败
*             时的可疑面最小。关掉的功能不会在二进制里留下半截桩，这一点
*             由 features.h 的 #ifndef 保证。
*
* @note 本文件先于 config/arkrtos_partition.h 被包含（见 arkrtos_config.h
*       的加载顺序），所以这里定义的 CHIP_* 就是最终值 —— 分区头里的同名
*       宏都带 #ifndef 守卫。
* @author xw
*/

#ifndef __ARKRTOS_BOARD_CONFIG_H__
#define __ARKRTOS_BOARD_CONFIG_H__

/* ============================================================
 * 一、架构选择
 * @brief 必须在 arkrtos_arch.h 被包含之前定义 ARKRTOS_ARCH_CORE，否则
 *        arch.h 会按未定义的 ARKRTOS_CPU_ARCH 走 #error 分支。
 *        这里不能写 ARKRTOS_CPU_CORE_CORTEX_A7（那个宏此刻还不存在），
 *        只能写它的字面值 0x0104，注释标明来源（见 arkrtos_arch.h:38）。
 * ============================================================ */
#undef  ARKRTOS_ARCH_CORE
#define ARKRTOS_ARCH_CORE           0x0104u   /* = ARKRTOS_CPU_CORE_CORTEX_A7 */

/* ============================================================
 * 二、芯片几何（QEMU mcimx6ul-evk / 100ask i.MX6ULL）
 * ============================================================ */

/* 镜像区：DDR 起始。ELF 的 PT_LOAD 由 QEMU 的 -kernel 装载器按 p_paddr
 * 拷进内存；A-profile 复位后 SP 由软件自己装（QEMU 传 0），向量表由启动
 * 代码写 VBAR 指向镜像里的表，所以镜像区只要求「落在 DDR 里、入口在
 * _reset」。2 MB 对当前镜像（内核 + 示例）绰绰有余。 */
#define CHIP_FLASH_BASE              0x80000000u
#define CHIP_FLASH_SIZE              (2 * 1024 * 1024)

/* 数据区：镜像区之后 8 MB。 */
#define CHIP_RAM_BASE                0x80200000u
#define CHIP_RAM_SIZE                (8 * 1024 * 1024)

/* A-profile 没有片内 CCM / TCM 的说法，填 0 让分区头不派生 CCM 段。 */
#define CHIP_CCM_BASE                0u
#define CHIP_CCM_SIZE                0u

/* ============================================================
 * 三、平台常量
 * ============================================================ */

/* 架构定时器频率：ARMv7 CP15 CNTFRQ 的复位值由 SOC 决定，i.MX6ULL 是
 * 8 MHz？——不，实测（见 docs/QEMU模拟器移植与验证.md §15）CNTFRQ
 * 读出 62500000 Hz，port 层 get_system_clock() 优先读 CNTFRQ，这里只是
 * CNTFRQ 为 0 时的兜底值，取同一个数。 */
#define ARKRTOS_MACHINE_TIMER_HZ     62500000u

/* Cortex-A7 平台层的 SoC 事实（DDR 窗口、UART1/GIC/GPT 基址、故障标记）
 * 全在这份头里，port 目录的 .c 只认 A7_* 名字。它单独成头是因为
 * `arkrtos_a7_platform.c` 与 `tools/qemu_a7_boot_gate.py` 要在**不包含**
 * 本文件（没有内核）的前提下编出来，见那份头的说明。 */
#include "arkrtos_a7_platform_cfg.h"

/* i.MX6UL UART1（ttymxc0）基址：控制台轮询输出。数值的唯一真源已经上移到
 * arkrtos_a7_platform_cfg.h 的 A7_UART1_BASE，这里只是板级旧名字的别名。 */
#define ARKRTOS_IMX6ULL_UART1_BASE   A7_UART1_BASE

/* 复位：A-profile 没有 AIRCR.SYSRESETREQ 这种标准写法（那是 M-profile），
 * 这里不定义 ARKRTOS_PLATFORM_REBOOT_PORT，port 层的软复位返回不支持。 */

/* ============================================================
 * 四、能力开关
 * @details A7 硬件上有 FPU（VFPv4）但本档：
 *          - FPU 关：用 -mfloat-abi=soft 构建，上下文切换里不该出现
 *            S16-S31 的存取（VFP 现场保存尚未实现，开关与编译选项必须
 *            一致，否则切出来的帧对不上）；
 *          - MPU 关：A-profile 的内存保护是 MMU + 特权级，不是 MPU 窗口；
 *          - PRIV 默认关：任务跑 SVC 特权模式。打开后任务首次被切上 CPU
 *            时由 port 改初始帧落到 User(0x10)：帧第 13 字写用户栈顶、
 *            CPSR 模式位写 User，出口宏 A7_EXIT 据此装 r13_usr
 *            （r13_usr 是 CPU bank，不随任务走，所以逐任务存在帧里）。这是可选档，
 *            只提供「特权级」一层隔离，用户栈与内核帧共用生长区，越界要
 *            MMU 页权限才堵得住，见 arkrtos_context.S 文件头与
 *            docs/QEMU模拟器移植与验证.md §17。用命令行 -D 覆盖时写法见
 *            Makefile 的 PRIV 变量。
 * ============================================================ */
#undef  ARKRTOS_USE_FPU
#define ARKRTOS_USE_FPU              0
#undef  ARKRTOS_USE_MPU
#define ARKRTOS_USE_MPU              0
/* 用 #ifndef 而不是 #undef+#define：这一档要允许 `-DARKRTOS_USE_PRIV=1`
 * 从命令行打开（Makefile 的 PRIV 变量），写死会让 -D 撞「宏重定义」。 */
#ifndef ARKRTOS_USE_PRIV
#define ARKRTOS_USE_PRIV             0
#endif

/* 用户态故障回收（同理用 #ifndef 允许 -DARKRTOS_USE_A7_USER_FAULT=1 覆盖）：
 * User 任务里的 UNDEF/ABT 记故障并重启该任务，不停机；内核上下文的同类异常
 * 仍一律致命。默认 0，只有 PRIV=1 的档位才有意义（见示例 Makefile）。 */
#ifndef ARKRTOS_USE_A7_USER_FAULT
#define ARKRTOS_USE_A7_USER_FAULT    0
#endif

/* MMU 按任务页表（同理用 #ifndef 允许 -DARKRTOS_USE_MMU_PER_TASK=1 覆盖，
 * Makefile 的 MMU 变量跟 PRIV 一起开）：用户任务只看得见只读镜像区与自己
 * 那一页 4 KB，其它一律 PL1 独占。默认 0 = 用户任务仍在内核表下跑。 */
#ifndef ARKRTOS_USE_MMU_PER_TASK
#define ARKRTOS_USE_MMU_PER_TASK     0
#endif

/* VFP/NEON 现场保存（同理允许 -DARKRTOS_USE_A7_FPU=1 覆盖，Makefile 的 FPU
 * 变量跟 PRIV 一起开）：任务切换时把 s0-s31 + FPSCR 存进每任务 FP 区。
 * 默认 0 = 不做浮点现场保存（本档浮点是 soft ABI，编译器不生成 VFP 代码）。 */
#ifndef ARKRTOS_USE_A7_FPU
#define ARKRTOS_USE_A7_FPU           0
#endif

/* 分页后端（ARKRTOS_USE_PAGING）：每空间页表 + 4 KB 小页 + 帧池，
 * 实现在 kernelsrc/port/arm/cortex-a7/arkrtos_a7_paging.c。默认 0，由命令行
 * -DARKRTOS_USE_PAGING=1 打开（与 PRIV=1 成对，见 config 的三条 #error）。
 * 下面四个量是这块板的几何，改之前先看 paging.c 文件头的三条前提。 */
#ifndef ARKRTOS_USE_PAGING
#define ARKRTOS_USE_PAGING           0
#endif
/* 用户窗口 VA：0x40000000 一带在 i.MX6UL 上没有设备，拿来当用户虚拟窗口
 * 不会和任何真实 MMIO 撞；窗口在每空间表里被整段换成 4 KB 用户页。 */
#ifndef ARKRTOS_A7_PG_WIN_BASE
#define ARKRTOS_A7_PG_WIN_BASE       0x40000000u
#endif
#ifndef ARKRTOS_A7_PG_WIN_SIZE
#define ARKRTOS_A7_PG_WIN_SIZE       (4u * 1024u * 1024u)
#endif
/* 帧池：DDR 0x89000000 起 16 MB（4096 帧）。必须落在 0xA0000000 以下，
 * paging.c 有 #error 守这一条。 */
#ifndef ARKRTOS_A7_PG_POOL_BASE
#define ARKRTOS_A7_PG_POOL_BASE      0x89000000u
#endif
#ifndef ARKRTOS_A7_PG_POOL_FRAMES
#define ARKRTOS_A7_PG_POOL_FRAMES    4096u
#endif
/* 地址空间数：每个空间占满整个窗口（4 MB = 1024 帧）。4 个空间 = 16 MB
 * 帧池刚好用满。 */
#ifndef ARKRTOS_PAGING_APPS_MAX
#define ARKRTOS_PAGING_APPS_MAX      4u
#endif

/* Linux 可执行文件档（LX=1：ELF 装载 + Linux 系统调用 ABI + VFS/ramfs）。
 * 可执行窗口就是分页窗口那一段 VA：装载器按空间把段写进帧，段地址、
 * 用户栈、argv 区全在这 4 MB 里，和 ARKRTOS_A7_PG_WIN_* 必须逐字节
 * 相同（两处分开改就会「写得进去、跑不起来」）。
 *
 * 机器类型：ELF 头 e_machine 必须等于 40（EM_ARM），否则装载器按
 * 默认的 243（RISC-V）校验，ARM 程序会被当成「不是给这台机器的」拒掉——
 * 那是本板与 riscv32 板唯一必须分开的一条。 */
#ifndef ARKRTOS_ELF_WINDOW_BASE
#define ARKRTOS_ELF_WINDOW_BASE      ARKRTOS_A7_PG_WIN_BASE
#endif
#ifndef ARKRTOS_ELF_WINDOW_SIZE
#define ARKRTOS_ELF_WINDOW_SIZE      ARKRTOS_A7_PG_WIN_SIZE
#endif
#ifndef ARKRTOS_ELF_MACHINE
#define ARKRTOS_ELF_MACHINE          40u   /* EM_ARM */
#endif

/* 心跳合同：QEMU 上没有看门狗，守卫真咬人的前提不存在，关掉。 */
#undef  ARKRTOS_USE_KERNEL_GUARD
#define ARKRTOS_USE_KERNEL_GUARD     0
#undef  ARKRTOS_WDG_ENABLE
#define ARKRTOS_WDG_ENABLE           0

/* ============================================================
 * 五、功能裁剪（第一档只留调度 + 节拍 + 串口）
 * ============================================================ */
#undef  ARKRTOS_USE_LOG
#define ARKRTOS_USE_LOG              0
#undef  ARKRTOS_USE_LOG_RING
#define ARKRTOS_USE_LOG_RING         0
/* BLK / VFS 用 #ifndef 允许命令行覆盖：LX 档（Linux 可执行文件）要
 * ramfs 命名空间，而 VFS 的前提是块设备层在场（VFS 的挂载后端就是 blk
 * 窗口）。默认 0 = 本档不编这两层。 */
#ifndef ARKRTOS_USE_BLK
#define ARKRTOS_USE_BLK              0
#endif
#ifndef ARKRTOS_USE_VFS
#define ARKRTOS_USE_VFS              0
#endif
#undef  ARKRTOS_USE_FS
#define ARKRTOS_USE_FS               0
#undef  ARKRTOS_USE_VFS_LFS
#define ARKRTOS_USE_VFS_LFS          0
#undef  ARKRTOS_USE_PROCFS
#define ARKRTOS_USE_PROCFS           0
#undef  ARKRTOS_USE_MINIAPP
#define ARKRTOS_USE_MINIAPP          0
#undef  ARKRTOS_USE_POSIX
#define ARKRTOS_USE_POSIX            0
#undef  ARKRTOS_USE_LWIP
#define ARKRTOS_USE_LWIP             0
#undef  ARKRTOS_USE_SOFTBUS
#define ARKRTOS_USE_SOFTBUS          0
#undef  ARKRTOS_USE_SHELL
#define ARKRTOS_USE_SHELL            0
#undef  ARKRTOS_USE_APPPACK
#define ARKRTOS_USE_APPPACK          0
#undef  ARKRTOS_USE_APPRUN
#define ARKRTOS_USE_APPRUN           0
#undef  ARKRTOS_USE_FLASHAPP
#define ARKRTOS_USE_FLASHAPP         0
#undef  ARKRTOS_USE_IMAGE_SIGN
#define ARKRTOS_USE_IMAGE_SIGN       0
#undef  ARKRTOS_USE_QSPI
#define ARKRTOS_USE_QSPI             0
#undef  ARKRTOS_AUTOMOUNT_NOR
#define ARKRTOS_AUTOMOUNT_NOR        0

/* 度量 / 自检：本档不开。RTSTAT 依赖周期计数器（A7 上要用户态使能 PMU，
 * 本档没做），SCHED_STAT 量的是 M-profile 的 DWT，其余依赖字符串格式化
 * 或真实硬件。 */
#undef  ARKRTOS_USE_RTSTAT
#define ARKRTOS_USE_RTSTAT           0
#undef  ARKRTOS_USE_SCHED_STAT
#define ARKRTOS_USE_SCHED_STAT       0
#undef  ARKRTOS_USE_MDK_TRACE
#define ARKRTOS_USE_MDK_TRACE        0
#undef  ARKRTOS_USE_CM_BACKTRACE
#define ARKRTOS_USE_CM_BACKTRACE     0
#undef  ARKRTOS_USE_CRASH_LOG
#define ARKRTOS_USE_CRASH_LOG        0
#undef  ARKRTOS_USE_AUDIT
#define ARKRTOS_USE_AUDIT            0
#undef  ARKRTOS_USE_UTEST
#define ARKRTOS_USE_UTEST            0
#undef  ARKRTOS_USE_SECCHECK
#define ARKRTOS_USE_SECCHECK         0
#undef  ARKRTOS_HW_SAFE
#define ARKRTOS_HW_SAFE              0

/* SMP：Cortex-A7 单核（mcimx6ul-evk 默认 1 核），恒 0；写成 #ifndef 只为
 * 让命令行 -D 不会撞宏重定义。 */
#ifndef ARKRTOS_USE_SMP
#define ARKRTOS_USE_SMP              0
#endif

/* 软定时器服务任务的栈（字）。A-profile 的软件帧是 64 字节整帧（16 字），
 * 256 字 = 1 KB，与其它 QEMU 目标同档，避免「换个目标就换一套余量」。 */
#undef  ARKRTOS_TIMER_TASK_STACK_WORDS
#define ARKRTOS_TIMER_TASK_STACK_WORDS (256)

/* 启动/idle 上下文栈守卫：这一档也打开，拿得到 idle 栈的实测余量读数。 */
#undef  ARKRTOS_USE_STACK_GUARD
#define ARKRTOS_USE_STACK_GUARD      1

#endif /* __ARKRTOS_BOARD_CONFIG_H__ */
