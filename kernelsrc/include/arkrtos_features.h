/**
* @brief Ark RTOS 功能选配表（feature gate）
* @details 这个文件只回答一个问题：**这次构建要哪些功能**。
*          它与另外三层正交，写新功能前先确认自己属于哪一层：
*            - 能力层 board/<chip>/arkrtos_board_config.h：这块板/芯片**有什么**
*              （FPU / MPU / 特权级 / 时钟 / 看门狗）。硬件事实，内核只给兜底默认值。
*            - 契约层 kernelsrc/include/arkrtos_hal.h：内核要求硬件**提供什么接口**。
*            - 布局层 config/arkrtos_partition.h：东西**放在哪个地址**。
*          能力层的三个开关（ARKRTOS_USE_FPU / ARKRTOS_USE_MPU / ARKRTOS_USE_PRIV）
*          不在本文件，它们紧跟架构派生留在 arkrtos_config.h 与板级配置里。
*
*          四条规则（新增功能时必须遵守）：
*            1. 任何"不是每个用户都想要"的复杂功能，必须在这里有开关；
*            2. 默认值写在 #ifndef 里，板级或工程可用 -D 覆盖；
*            3. 关掉一个开关后 kernelsrc 必须仍能编译通过（CI 门禁会做裁剪构建）；
*            4. 开关之间的依赖用 #error 显式报出，不要让它烂成链接错误。
*
* @note 时序：arkrtos_config.h 先 include ARKRTOS_BOARD_CONFIG，再 include 本文件，
*       所以板级的 #undef/#define 对这里生效；本文件在 arkrtos_arch.h 之后被包含。
*/

#ifndef __ARKRTOS_FEATURES_H__
#define __ARKRTOS_FEATURES_H__

/* 先吃 Kconfig 生成值。本文件下面每一条开关都是 `#ifndef` 兜底默认值，
 * 而 autoconf.h 里的每一条也是 `#ifndef`——谁先定义谁赢。若这里不先包含
 * autoconf.h，任何「直接 include features.h」的翻译单元就会拿到本文件的
 * 默认值（多为 1），Kconfig 里明明写了 n 也关不掉；实测症状是关档构建
 * 编出实体代码、链接期报 L6218E 未定义符号（arkrtos_fs_mkdir /
 * ark_bus_port_lock …）。命令行 -D 仍优先，因为它在任何头文件之前生效。 */
/* T149 粗粒度 Linux 兼容全档（ARKRTOS_USE_LINUX_COMPAT）。
 *
 * 展开块在 arkrtos_types.h（所有翻译单元最早吃 autoconf.h 的地方，必须赶在
 * 它前面；用 #undef + #define 压过板级头先钉的 DEMAND/LWIP=0），这里 include
 * 它即可——直接 include 本文件的翻译单元也走同一条路。
 */
#include "arkrtos_types.h"

#include <arkrtos_autoconf.h>

/* ============================================================
 * 一、内核基础机制
 * ============================================================ */

/* 内核自旋锁（arkrtos_spin.h）。关掉后不是没有锁，而是换成纯关中断的
 * 降级实现：单核下够用，省掉原子 CAS 那套 SMP 预留。
 * 不要把它当纯预留开关——对象表、设备表都用它，置 0 仍有锁语义。 */
#ifndef ARKRTOS_USE_SPINLOCK
#define ARKRTOS_USE_SPINLOCK            1
#endif

/* 用户态调度器锁：禁止任务切换的轻量临界区（SVC 0x1B 的 lock/unlock）。
 * 这不是可选项：锁语义没有诚实的降级方式——要么真的不切任务，要么整个
 * 调用作废——内核侧的调用点也就没有关闭分支。置 0 直接报错，别让它
 * 静默退化成一个「永远成功」的空锁。 */
#ifndef ARKRTOS_USE_SCHED_LOCK
#define ARKRTOS_USE_SCHED_LOCK          1
#endif
#if (ARKRTOS_USE_SCHED_LOCK != 1)
#error "ARKRTOS_USE_SCHED_LOCK must stay 1: the scheduler lock has no honest fallback."
#endif

/* SMP 骨架（arkrtos_smp.c / arkrtos_smp.h）。
 * 为什么默认关、并且不许把它读成"支持多核"：本内核的调度器是单核设计
 * （全局当前任务号、全局就绪位图、全局延迟队列），打开这个开关不会把
 * 调度器变成多核。它只提供多核的地基——每核状态块、次核启动入口、核间
 * 中断通路、在线核掩码。关档下类型与符号都不存在，体积与行为逐位不变；
 * 打开后次核只跑 WFI 空转，不参与调度。 */
#ifndef ARKRTOS_USE_SMP
#define ARKRTOS_USE_SMP                 0
#endif

/* 调度分核（AMP）：次核上跑一个**自己的**小调度器，任务可显式迁移到次核
 * 执行（arkrtos_smp_sched_task_to），迁回由 CPU0 每拍回收。
 * 它与 ARKRTOS_USE_SMP 是两层：USE_SMP 给地基（每核状态、次核启动、IPI），
 * USE_SMP_SCHED 才让次核真的跑任务。依赖（SMP=1、CPU_NUM>=2）在
 * arkrtos_config.h 里用 #error 拦下——那里才看得到 ARKRTOS_CPU_NUM。
 *
 * 为什么是 AMP 而不是对称调度：内核的当前任务号 / 就绪位图 / 延时链都是
 * 全局一份，改成每核一份要动调度器主体，风险与验证量都远超一次交付。
 * AMP 只新增每核运行队列，全局调度器一行不改，单核行为逐位不变。
 *
 * 次核上的任务受三条限制（文档写死，代码里按致命处理，不静默跑错）：
 *   1) 不得发 SVC、不得调用内核 API（同步对象/文件/设备表都没有并发保护）；
 *   2) 不支持延时/阻塞：迁移只接受 READY 任务，次核没有延时链；
 *   3) 次核节拍只累加本核计数，不推进全局 arkrtos_kernel_tick。
 */
#ifndef ARKRTOS_USE_SMP_SCHED
#define ARKRTOS_USE_SMP_SCHED           0
#endif

/* AMP 自动负载均衡：在上一档（每核运行队列 + 显式迁移）之上只加一条策略，
 * 不碰全局调度器——CPU0 每拍看一眼次核：次核空闲、且有已登记的候选任务
 * 在 CPU0 就绪集里，就把它迁过去；次核排了两个以上、而 CPU0 手上一件
 * 就绪任务都没有时，要回一个。
 *
 * **它不是对称调度**：次核仍然不许发 SVC、不许调内核 API，所以只允许
 * 调用方把「纯计算、不碰内核对象」的任务登记进候选表
 * （arkrtos_smp_sched_auto_add）。登记是显式的，因为这个模块没有办法
 * 从任务体看出它会不会发 SVC；自动迁移一个会发 SVC 的任务等于让它当场
 * 停机。这条限制是这份实现的边界，不是"暂未实现"。
 *
 * 依赖：ARKRTOS_USE_SMP_SCHED=1 且 ARKRTOS_CPU_NUM >= 2（在
 * arkrtos_config.h 里用 #error 拦）。默认关，关档下模块的候选表与策略
 * 一行都不编进来。 */
#ifndef ARKRTOS_USE_SMP_BALANCE
#define ARKRTOS_USE_SMP_BALANCE         0
#endif

/* 对称调度（实验档，默认关）：让**任一核**都能从同一份就绪结构取任务、
 * 并且任一核都能进内核（SVC / 异常 / 锁）。
 *
 * 与 ARKRTOS_USE_SMP_SCHED（AMP 分核）的区别只有两条，但这两条决定了
 * 整个语义：
 *   1) 任务不再"归某个核"：就绪集是共用的，谁空谁取；每核只记自己的
 *      current，`owned_by_other()` 这类 AMP 归属判断在对称档下不再成立；
 *   2) 次核可以发 SVC。代价是内核必须能同时被两个核进入，所以全局只有
 *      一把**内核锁**（BKL，`arkrtos_smp_bkl_enter/leave`）：所有核的
 *      内核入口（trap / SVC / 中断）先拿它，出内核再放。这把锁把"两个核
 *      同时在内核里"退化成"任何时刻只有一个核在内核里"，于是内核里所有
 *      单核时代的全局结构（任务表、就绪位图、延时链、同步对象、文件表）
 *      仍然成立，不需要逐对象改造成细粒度锁。
 *
 * **这不是可伸缩的 SMP**：BKL 的语义就是串行化内核，两个核同时抢内核时
 * 一个在自旋。它换来的是"正确性可论证"，而不是"并行加速"。VxWorks 用
 * 的是细粒度锁，Linux 2.0→2.6 走的正是这条 BKL 路，本档刻意选后者：
 * 先让"任一核进内核"成立并可被读数证明，再谈把锁拆细。
 *
 * 边界（写进已知限制，不许读成"完整 SMP"）：
 *   - 全局 tick 仍由 CPU0 推进；次核节拍只做本核抢占，不累加全局时间；
 *   - 抢内核锁是自旋，不是睡眠：持锁期间不得阻塞，也不得在持锁期间等
 *     另一个核回执（除 shootdown 那种自有回执协议）；
 *   - 真机竞态仍未验证（R5），QEMU `-smp 2` 只能证明"两核都进了内核且
 *     状态对得上"。
 *
 * 依赖：ARKRTOS_USE_SMP=1、ARKRTOS_USE_SMP_SCHED=1（复用它的次核帧切换
 * 与窗口安装）、ARKRTOS_USE_SPINLOCK=1、ARKRTOS_CPU_NUM>=2，四条都在
 * arkrtos_config.h 里用 #error 拦。默认关：关档下本模块一个符号都不产生，
 * 镜像体积与行为逐位不变。 */
#ifndef ARKRTOS_USE_SMP_SYMMETRIC
#define ARKRTOS_USE_SMP_SYMMETRIC       0
#endif

/* 跨核 TLB 失效 + 回执（R4）：在 SMP/IPI 之上只加一条协议 ——
 * 「发起核写请求 → 发 IPI → 目标核自己失效并把序号写回 → 发起核等到序号」。
 * 回执由**目标核**写，所以「发完就返回 0」的假实现会被负控制（sd_drop）
 * 当场打出来：发起核只能拿到 -2。
 *
 * 为什么需要它：R3 只保证「次核在切换那一刻拿到的是当时的条目」，引导核
 * 之后对这个空间做 COW / 换空间 / mprotect 重写条目，次核看不到。
 *
 * 边界：等待是迭代上限而不是时间上限；目标核只有在「它当前装着的窗口就是
 * 这个空间」时才真去撤（否则记 skip 并照样回执）；真机未验证（R5）。
 * 依赖 ARKRTOS_USE_SMP=1 且 CPU_NUM>=2（在 arkrtos_config.h 里拦）。
 * 默认关，关档下模块一个符号都不产生。 */
#ifndef ARKRTOS_USE_SMP_TLB_SD
#define ARKRTOS_USE_SMP_TLB_SD          0
#endif

/* 任务栈用量统计：填充图案 + 最低栈指针双手段，算每任务峰值 */
#ifndef ARKRTOS_USE_STACK_USAGE
#define ARKRTOS_USE_STACK_USAGE         1
#endif

/* 栈溢出检测：靠栈尾标志被踩判定 */
#ifndef ARKRTOS_USE_STACK_CHECK
#define ARKRTOS_USE_STACK_CHECK         1
#endif

/* 栈底守卫字：切换与异常入口读 stack_bottom[0] 是否仍是
 * ARKRTOS_STACK_END_FLAG_VAL。与 STACK_CHECK 判的不是同一件事：陷阱帧、
 * 越界指针、DMA 都能改写栈底而保存的 PSP 仍在上面。默认关，关档时
 * 标志字照写但从不读，行为与体积逐字节不变。 */
#ifndef ARKRTOS_USE_STACK_GUARD
#define ARKRTOS_USE_STACK_GUARD         0
#endif

/* 调度器统计：每任务切换次数与耗时 */
#ifndef ARKRTOS_USE_SCHED_STAT
#define ARKRTOS_USE_SCHED_STAT          1
#endif

/* CPU 负载统计：实时空闲率 */
#ifndef ARKRTOS_USE_CPU_LOAD
#define ARKRTOS_USE_CPU_LOAD            1
#endif

/* 节拍按需拉 PendSV：没有更高优先级就绪任务时不触发切换中断 */
#ifndef ARKRTOS_USE_FAST_TICK_SWITCH
#define ARKRTOS_USE_FAST_TICK_SWITCH    1
#endif

/* 故障任务恢复：异常路径回收槽位与资源 */
#ifndef ARKRTOS_USE_FAULT_RECOVER
#define ARKRTOS_USE_FAULT_RECOVER       1
#endif

/* Cortex-A7（A-profile）用户态故障回收：User(0x10) 上下文里发生
 * 未定义/取指中止/数据中止时，记录故障 + 重建该任务的栈帧 + 重新调度，
 * 而不是整机 `wfi` 停机。内核上下文里的同类异常仍然一律致命 ——
 * 把内核 bug 悄悄重启成「没事」比停机更危险。
 *
 * 默认 **0**：这是新增行为，且只在 ARKRTOS_USE_PRIV == 1 的档位有意义。
 * 打开的前提是同时具备 ARKRTOS_USE_PRIV == 1 与 ARKRTOS_USE_FAULT_RECOVER == 1，
 * 缺任一条在 arkrtos_config.h 里以 #error 拦下（不做静默降级）。 */
#ifndef ARKRTOS_USE_A7_USER_FAULT
#define ARKRTOS_USE_A7_USER_FAULT       0
#endif

/* Cortex-A7（A-profile）MMU 按任务页表：给每个用户任务编一张一级表（外加一张
 * 4 KB 粒度的小节表），把权限收成「镜像区只读可执行 + 自己那一页 4 KB 可读写 +
 * 其余一律 PL1 独占」。关掉时用户任务在 MMU 的内核表下跑，能读写整个物理空间
 * —— 这正是它默认关的原因：本开关是**新增行为**，且必须是可选档。
 *
 * 打开的前提：ARKRTOS_USE_PRIV == 1（没有非特权态就谈不上用户页权限），
 * 且调用方要给每个用户任务登记它自己的那一页（a7_mmu_per_task_register）。
 * 没有登记页的用户任务会退回内核表并打印一条告警 —— 不做静默降级，也不假装
 * 隔离生效。机制与边界见 docs/QEMU模拟器移植与验证.md §20。 */
#ifndef ARKRTOS_USE_MMU_PER_TASK
#define ARKRTOS_USE_MMU_PER_TASK        0
#endif

/* Cortex-A7（VFPv4）浮点现场保存：任务切换时把 s0-s31 与 FPSCR 一起存进
 * 每任务一块的 FP 区，恢复时整块装回。**默认关**：本档本来是 -mfloat-abi=soft
 * （没有编译器生成的 VFP 代码），关掉时行为逐字节不变；打开后内核才保证
 * 「一个任务用浮点、另一个任务也把 s0-s31 当草稿纸」不会互相踩。
 *
 * 打开的前提：ARKRTOS_USE_PRIV == 1（用户态档才需要跨任务隔离的完整现场，
 * 也是本档的演示口径）。只覆盖「整份 VFP 现场」，不做 lazy stacking、
 * 不区分 NEON（D 寄存器与 S 寄存器共用物理寄存器，存 s0-s31 已覆盖 d0-d15）。
 * 边界见 docs/QEMU模拟器移植与验证.md §21。 */
#ifndef ARKRTOS_USE_A7_FPU
#define ARKRTOS_USE_A7_FPU              0
#endif

/* 隔离后端：0 = 窗口（ARM MPU / RISC-V PMP），1 = 页表（MMU）。
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING）。打开后 arkrtos_paging.c
 * 接管 arkrtos_mpu_* 这一套契约；它要求芯片真有页表部件
 * （ARKRTOS_ARCH_HAS_PAGING_HW == 1）且与 ARKRTOS_USE_MPU 互斥，
 * 三条都在 arkrtos_config.h 里以 #error 拦下，不做静默降级。 */
#ifndef ARKRTOS_USE_PAGING
#define ARKRTOS_USE_PAGING              0
#endif

/* ELF 装载器：0 = 关（空 TU，零体积），1 = 把 ELF64 可执行文件装进
 * 板级给定的用户窗口并以 PLV3 任务起跑（Linux 式入口约定：sp 指向
 * argc/argv）。要求 ARKRTOS_USE_PRIV == 1 且板级给出
 * ARKRTOS_ELF_WINDOW_BASE / ARKRTOS_ELF_WINDOW_SIZE，缺一即 #error。
 * 由 Kconfig 选择（config ARKRTOS_USE_ELF）。 */
#ifndef ARKRTOS_USE_ELF
#define ARKRTOS_USE_ELF                 0
#endif

/* ark_vm（RV32I 应用级虚拟机）：1 = 编译内核侧的实例管理、端口与 `vm` 命令，
 * 用解释器跑 .arkvm 镜像；0 = 整目录不参与编译，镜像与本开关引入前逐字节相同。
 * 由 Kconfig 选择（config ARKRTOS_USE_ARKVM）。要求 VFS（镜像从文件系统读）。
 *
 * 隔离强度：逻辑沙箱。guest 只能碰自己的 arena（core 每次访存都查边界），
 * 但解释器与内核同地址空间 —— 不是 MPU/PMP/页表级隔离，文档里必须这么写。
 *
 * MCU 档（没有 MMU 的目标，如 Cortex-M4）另有两个构建宏，都在 Makefile 里给：
 *   ARKVM_LIBC_SKIP_MEM=1  宿主已经提供 memcpy/memset/memmove/memcmp 时
 *                           必须给（产物自带这四份实现，否则重复定义）；
 *   ARKVM_NO_LINUX=1       裁掉 Linux 号表（Cortex-M3 -Os 省 2 964 B）：
 *                           裁后 `vm run --linux` 由适配层明确拒绝，
 *                           `vm info` 打 linux=off。 */
#ifndef ARKRTOS_USE_ARKVM
#define ARKRTOS_USE_ARKVM               0
#endif

/* `vm` shell 命令：与 ARKRTOS_USE_ARKVM 分开，是为了"有核无命令"的构建
 * （SHELL_ENABLE=0 时命令表不存在，代码里由同一个条件退出）。
 * 缺省与 Kconfig 的 default y 一致。 */
#ifndef ARKRTOS_ARKVM_SHELL
#define ARKRTOS_ARKVM_SHELL             1
#endif

/* Linux 系统调用 ABI（带 MMU / MPU 目标上的兼容入口，ARKRTOS_USE_LINUX_ABI）。
 * 打开后，ELF 程序可以用 Linux 的调用约定发起请求：RISC-V 上仍是 `ecall`，
 * 但号放在 a7（本移植本来就这么干，因此按号段让位给 Ark 的 0x10..0x22）；
 * LoongArch64 上用 `syscall 0` 并把号放在 $a7（Ark 自己的号写在指令立即数
 * 里，"立即数为 0" 就是两个 ABI 的分界）。号命中 Linux 表就按 Linux 语义
 * 处理，不命中则原样交给 Ark 的 SVC 号表。
 *
 * 这是**兼容层**，不是 Linux 内核：只覆盖静态链接程序启动所需的最小集合
 * （openat/close/read/write/exit/exit_group/set_tid_address/clock_gettime/
 * uname/getpid/getuid/geteuid/brk/mmap/munmap），其余一律返回 -ENOSYS 并
 * 计数，绝不静默当成功。动态链接（PT_INTERP）、fork、信号、fd 继承、真
 * mmap 语义（页级映射与权限）明确不支持，逐条写在
 * docs/Linux可执行文件兼容-系统调用ABI.md 里。
 *
 * 默认关：关档时 arkrtos_linux_abi.c 整文件不参与编译，port 层的两个新
 * 接口也不编译，镜像体积与行为与本开关引入前逐字节相同。
 * 由 Kconfig 选择（config ARKRTOS_USE_LINUX_ABI）。 */
#ifndef ARKRTOS_USE_LINUX_ABI
#define ARKRTOS_USE_LINUX_ABI           0
#endif
#if (ARKRTOS_USE_LINUX_ABI == 1) && (ARKRTOS_USE_ELF != 1)
#error "ARKRTOS_USE_LINUX_ABI=1 requires ARKRTOS_USE_ELF=1 (only ELF user tasks are routed)"
#endif

/* 粗粒度 Linux 兼容全档（T149，config ARKRTOS_USE_LINUX_COMPAT）：一个开关把
 * 全部 Linux ABI 子档一起打开（fork / 线程 / futex / select / socket+lwIP /
 * sched+deadline / SIGIO / 按需缺页 / COW / 共享页 / 文件映射 / mprotect /
 * 动态链接，以及它们依赖的帧池、页级窗口与退出码通道）。默认关；关档与
 * 逐档手开之前逐字节相同。Kconfig 路径由 select 展开；非 Kconfig 路径由
 * arkrtos_types.h（autoconf 之前）的同名单展开，COMPAT=1 时 18 个一律为 1
 * （#undef 压过板级头/命令行的显式 0，与 select 压过 defconfig 的 n 同义）。 */
#ifndef ARKRTOS_USE_LINUX_COMPAT
#define ARKRTOS_USE_LINUX_COMPAT        0
#endif

/* 动态链接演示夹具（elf_demo.c 的 [dyn] 段 + 5 份夹具 blob）是否编进镜像：
 * 它和内核能力 ARKRTOS_USE_DYNLOAD 是两件事。Makefile 只在 EXTRA_CFLAGS 显式
 * 给了 -DARKRTOS_USE_DYNLOAD=1 时才把它定义为 1（并构建那 5 份夹具）；粗粒度
 * 全档（COMPAT）只打开内核 DYNLOAD 能力，不嵌 ~160 KB 的演示夹具（叠满全部
 * 子档后那会把 QEMU LA64 的 1 MB 内核窗口撑破）。缺省 0。 */
#ifndef ARKRTOS_USE_DYN_DEMO
#define ARKRTOS_USE_DYN_DEMO             0
#endif
#if (ARKRTOS_USE_LINUX_COMPAT == 1) && (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_LINUX_COMPAT=1 requires ARKRTOS_USE_LINUX_ABI=1 (enable ELF + Linux ABI on the board first)"
#endif

/* ARM(32 位) Linux EABI 号表（2026-11-30）。
 *
 * 背景：`LX_SYS_*` 目前全是 asm-generic 值，只有 RISC-V 与 LoongArch 的 Linux
 * UAPI 用这一套。ARM 32 位的 EABI 号段**完全不同**（`write`=4、`read`=3、
 * `exit`=1、`mmap2`=192、`openat`=322……），把 asm-generic 的表直接搬到
 * Cortex-A7 上，每一次调用都会落到**另一个**系统调用上——那是「看起来在跑、
 * 实际全错」的失败模式，比拒绝加载更糟。
 *
 * 打开后：内核在入口处把硬件号（ARM EABI）翻成内部规范号（仍用 asm-generic
 * 的值，dispatch 表不需要第二份），翻译表只覆盖真正实现了的号；没覆盖的号
 * 一律 -ENOSYS 并计数，**不做近似映射**。ARM 私有号段（`0x0f0000`）另走一条
 * 路：`set_tls` 有实现、`cacheflush` 有实现、其余如实 -ENOSYS。
 *
 * 默认值：`__arm__` 且 Linux ABI 档打开时为 1，其余为 0（Kconfig 的
 * `ARKRTOS_LINUX_ABI_ARM_EABI` 走 autoconf 时会先定义，所以 defconfig 驱动的
 * 构建必须显式打开它 —— 忘了开时下面那条 `#error` 会当场报错，而不是让每个
 * 调用静默落到另一个号上）。宿主上可以显式定义成 1 来跑翻译表的单测
 * （表是纯数据，与寄存器无关）。 */
#ifndef ARKRTOS_LINUX_ABI_ARM_EABI
#if defined(__arm__) && (ARKRTOS_USE_LINUX_ABI == 1)
#define ARKRTOS_LINUX_ABI_ARM_EABI      1
#else
#define ARKRTOS_LINUX_ABI_ARM_EABI      0
#endif
#endif
#if (ARKRTOS_LINUX_ABI_ARM_EABI == 1) && (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_LINUX_ABI_ARM_EABI=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#if defined(__arm__) && (ARKRTOS_USE_LINUX_ABI == 1) && (ARKRTOS_LINUX_ABI_ARM_EABI != 1)
#error "ARM Linux ABI builds must use the 32-bit EABI numbering: set ARKRTOS_LINUX_ABI_ARM_EABI=1 (Kconfig: ARM 32-bit EABI system call numbering). With it 0 every call would land on a different syscall."
#endif


/* 内核中断核心（arkrtos_irq.c / arkrtos_irq.h）。
 *
 * 它回答的问题只有一个：**一条中断线由谁处理**。在它之前，每个 port 都把自己
 * 的中断源写死在异常入口里（A7 只认节拍 PPI，别的一律记 spurious；Cortex-M
 * 走向量表静态绑定），驱动想要一条线只能去改 port —— 那是「每加一个带中断的
 * 驱动，就动一次内核核心 + 每个架构的 port」。
 *
 * 1 = 内核有控制器表（线性域）+ 线号账本 + 分发入口：驱动/板级可以
 *     `arkrtos_irq_chip_register()` / `arkrtos_irq_attach()`，
 *     port 的异常入口改调 `arkrtos_irq_dispatch()`；Linux shim 的
 *     request_irq/free_irq/enable_irq/disable_irq 也落在这一层。
 * 0 = 关：arkrtos_irq.c 编成空 TU，port 维持原来的静态分发，镜像逐字节不变。
 *
 * 边界（与 Linux 中断子系统的差距，写在这里免得被读成"全兼容"）：
 *   - **不共享中断线**（一条线一个处理器，没有 IRQF_SHARED）；
 *   - **无中断嵌套**：处理器在关中断上下文里跑，不得阻塞/睡眠/切任务
 *     （与 RT-Thread 同口径）；
 *   - 无 threaded IRQ、无 CPU 亲和性、无 irq domain 树（线性域够用）；
 *   - 没有人认领的线仍会应答（EOI），只在统计里记 unclaimed —— 不吞中断。
 *
 * 依赖：无（与 PRIV/MMU/PAGING 正交）。被 ARKRTOS_USE_LINUX_DRV 依赖
 * （request_irq 需要这本账，见 arkrtos_config.h 的 #error）。
 * 由 Kconfig 选择（config ARKRTOS_USE_IRQ）。 */
#ifndef ARKRTOS_USE_IRQ
#define ARKRTOS_USE_IRQ                 0
#endif

/* App 注册中断的 ABI（SVC 0x24，`ARKRTOS_USE_APP_IRQ`）。
 *
 * 0 = 关（默认）：arkrtos_irq.c 里的 App 表、服务任务与 SVC 0x24 都不编入，
 *     `nm` 查不到任何 `arkrtos_app_irq_*`；镜像与本开关引入前逐字节相同。
 * 1 = 开：未特权 App 可以用 `arkrtos_app_irq_register()` 把自己的一条中断线
 *     挂上，handler 地址由内核校验落在**调用者自己的代码区**；中断到来时
 *     内核 ISR 只置挂起位并投递一个信号量，真正的 App handler 由内核服务
 *     任务通过 SEC-G08 的 upcall 通道在**该 App 的 PLV3 上下文**里执行。
 *
 * 为什么需要这条 ABI：内核的 `arkrtos_irq_attach()` 是特权态入口，App 拿不到
 * 它的调用权；没有这条通道，「未特权 App + handler 态」这一组合在 ABI 层
 * 根本不存在（32 位事件集的那条验证档位就是卡在这里）。
 *
 * 依赖：`ARKRTOS_USE_IRQ=1`（挂线要有账本）、`ARKRTOS_USE_USHELL_ISO=1`
 * （要 upcall 通道；后者要求 PRIV + PAGING + LA64 port）。依赖不满足时
 * arkrtos_config.h 直接 #error，不留给链接期。
 *
 * 边界（写死，别读成全功能）：
 *   - 一条线一个 App，**不共享**；已被内核驱动占用的线注册会失败；
 *   - handler 在 upcall 线程里跑（与 App 本体并发），不是「在 App 原栈上
 *     插一帧」，所以 ISR 到 handler 之间有一次任务切换与一次线程创建；
 *   - 同一空间同一时刻只有一条 upcall 在跑，连续中断**合并**（coalesce），
 *     计数进 `coalesced`；不排队、不丢事件以外的东西（电平型线天然可合并，
 *     边沿型线请 App 自己读 FIFO 直到空）；
 *   - handler 不得依赖 TLS（upcall 线程 tp=0），不得长阻塞——这是 SDK 的
 *     写法约束，不是内核能在运行期挡住的；
 *   - 不做中断亲和性、不共享、不嵌套（与 ARKRTOS_USE_IRQ 的口径一致）。
 * 由 Kconfig 选择（config ARKRTOS_USE_APP_IRQ）。 */
#ifndef ARKRTOS_USE_APP_IRQ
#define ARKRTOS_USE_APP_IRQ             0
#endif

/* Linux 驱动源码级移植层（kernelsrc/linuxshim/ + arkrtos_ldrv.c）。
 *
 * 0 = 关：arkrtos_ldrv.c / arkrtos_ldrv_gpio_mxc.c 都编成空 TU，头文件不进
 * 任何搜索路径，镜像体积与行为与本开关引入前逐字节相同。
 * 1 = 驱动可以**按 Linux 的写法**编进内核：platform_driver / probe() /
 * gpio_chip / readl / devm_kzalloc / of_match_table / dev_info 这一套。
 *
 * 边界先写死在文档里（docs/Linux驱动源码级移植-shim.md），这里重申三条：
 *   1) **源码级**兼容，不是二进制兼容：.ko 不在范围内，驱动是编译期编进
 *      内核的源码（`module_platform_driver()` 生成的是注册函数，不是模块）；
 *   2) 设备树是**静态 C 表**（板级 ARK_LDRV_PROP_U32 写死），MCU 档没有
 *      FDT blob；LA64 开 ARKRTOS_USE_FDT 时由一个桥把 blob 填成同样的表；
 *   3) 只覆盖驱动最常用的那一小撮 API（platform/devres/gpiolib/gpiod/clk/
 *      regmap/pinctrl/DMA 映射/scatterlist/dma_pool/dmaengine/i2c/IOMMU/
 *      sysfs/debugfs/printk/kmalloc/readl/of_property/中断）。runtime PM 与
 *      hwmon 设备类**明确不做**——它们的语义依赖 Linux 的电源管理/设备类
 *      框架，MCU 档不存在，硬做只会得到"编得过、跑不起来"的骨架。
 *      sysfs/debugfs 的**文件系统层**是独立开关 ARKRTOS_USE_LDRVFS（默认 0）。
 *
 * 依赖：`ARKRTOS_USE_IRQ=1`。request_irq 一族挂在内核中断账本上；没有账本
 * 时它只能返回 -ENOSYS，那是"接口在、语义不在"，不算实现 —— 依赖关系由
 * arkrtos_config.h 的 #error 拦下，不留给链接期。除此之外这一层不依赖
 * ELF/Linux ABI/VFS，MCU 档（PRIV=0、无 MMU）一样能开——它只要求板级把
 * platform_device 登记进总线。
 * 由 Kconfig 选择（config ARKRTOS_USE_LINUX_DRV）。 */
#ifndef ARKRTOS_USE_LINUX_DRV
#define ARKRTOS_USE_LINUX_DRV           0
#endif

/* Linux 驱动层的 **文件系统出口**：把 shim 的 sysfs 属性表与 debugfs 值表
 * 暴露成命名空间里的两个挂载点 ——
 *
 *     /sys/devices/<dev>/<attr>     sysfs 属性（show/store，按 mode 判权）
 *     /sys/kernel/debug/<key>       debugfs 值（u8..u64 / x8..x64 / bool）
 *
 * 关档（默认 0）时整个 TU 编成空目标，命名空间里没有 /sys，镜像逐字节不变。
 * 开档依赖 ARKRTOS_USE_LINUX_DRV=1（属性/值表在内核核心）与
 * ARKRTOS_USE_VFS=1（挂载点只能落在命名空间里）；缺一个由 arkrtos_config.h
 * 的 #error 拦下。内容每次读取时现从活的表生成，不占存储。
 * 由 Kconfig 选择（config ARKRTOS_USE_LDRVFS）。 */
#ifndef ARKRTOS_USE_LDRVFS
#define ARKRTOS_USE_LDRVFS              0
#endif

/* 退出码通道（U-8）：0 = 关（TCB 无字段、SVC 子 4 不认、shell 不打印，
 * 整个功能不占一个字节），1 = 任务可以用 EXIT_CODE 子命令上报 int32
 * 退出码，装载器在任务变 INVALID 时取走，exec 打印 exit code N。
 * 关档时 arkrtos_thread_exit_code() 仍存在（退化成 arkrtos_thread_exit），
 * 调用点不需要 #if。由 Kconfig 选择（config ARKRTOS_USE_EXIT_CODE）。 */
#ifndef ARKRTOS_USE_EXIT_CODE
#define ARKRTOS_USE_EXIT_CODE           0
#endif

/* native SVC 参数块字宽（U-18 剩余项）：0 = 参数块仍是 32 位字数组
 * （默认档，指针字段在窗口 VA 高于 4 GB 时会被截断，宽 VA 的 App 必须
 * 走 Linux ABI 传指针），1 = 参数块改成原生字宽（64 位目标上每字 8
 * 字节）并给子命令字置 bit31，宽 VA 的 App 可以用 native SVC 传指针。
 * 32 位目标上 unsigned long 就是 4 字节，开关为空档。
 * 内核与 App 必须用同一个开关编译：混用时调用会**失败**（宽档内核拒绝
 * 没有标记的块并打一行日志，窄档内核认不出带标记的子命令），不会给出
 * 看似权威的错答案。协议形状见 arkrtos_svc_abi.h。
 * 默认关：默认档的代码、体积与行为零变化。 */
#ifndef ARKRTOS_USE_WIDE_SVC_ARGS
#define ARKRTOS_USE_WIDE_SVC_ARGS       0
#endif

/* 分页帧池（U-3）：0 = 关（port 不定义帧池、四个接口退化成返回 -1/0），
 * 1 = port 在板级给定的物理区间里维护一个 4 KB 页帧位图，提供
 * alloc/free/total/used 四个接口，并在 la_mmu_init() 里给帧池补一条
 * PS=22 恒等映射（否则帧池在内核里不可触及）。要求 ARKRTOS_USE_PAGING == 1
 * 且板级给出 ARKRTOS_QEMU_FRAME_BASE / ARKRTOS_QEMU_FRAME_COUNT（8 MB 对齐、
 * 上限 2048 帧 = 8 MB）。由 Kconfig 选择（config ARKRTOS_USE_PAGING_FRAMES）。
 *
 * 它只是「页帧从哪来」这一层：**不改**现有的 App 窗口映射（那条仍是
 * 每条目 2 MB 的 PS=20），所以打开它不会让任何既有行为变一个字节。
 * 把窗口切成 4 KB 页、按需缺页是后续两阶段（各有自己的开关）。 */
#ifndef ARKRTOS_USE_PAGING_FRAMES
#define ARKRTOS_USE_PAGING_FRAMES       0
#endif

/* 页级 App 窗口（U-3 第二阶）：0 = 关（窗口仍是每个空间一条 2 MB 的 PS=20
 * 条目，与第一阶逐字节相同），1 = 窗口切成 4 KB 页 —— 每个地址空间从帧池
 * 里整块拿 512 帧（2 MB），切换地址空间时重写覆盖窗口的那 256 条 STLB
 * 条目（一条 PS=12 条目管相邻两页）。要求 ARKRTOS_USE_PAGING == 1 且
 * ARKRTOS_USE_PAGING_FRAMES == 1（帧只能从池里来）。由 Kconfig 选择
 * （config ARKRTOS_USE_PAGING_PAGES）。
 *
 * 它只换「窗口怎么映射」这一层：装载仍是 eager 的整块拷贝，退出也不还
 * 帧（空间回收仍欠），没有按需缺页（那是第三阶）。 */
#ifndef ARKRTOS_USE_PAGING_PAGES
#define ARKRTOS_USE_PAGING_PAGES        0
#endif

/* 按需缺页（U-3 第三阶 / U-5）：0 = 关（窗口在 activate 时一次铺满 256 条
 * 条目，与第二阶逐字节相同），1 = 窗口只在**第一次访问**到某一对 8 KB 时
 * 才从帧池取两帧、装一条 PS=12 条目 —— App 的 2 MB 窗口按摸到的页付费。
 * 要求 ARKRTOS_USE_PAGING_PAGES == 1 且 ARKRTOS_USE_PRIV == 1。
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING_DEMAND）。
 *
 * 它改的是「什么时候装」：打开这一档时 refill 入口先保存被打断的全部通用
 * 寄存器（关档不保存，镜像与行为逐字节不变），再由 la_refill_demand_c()
 * 装好条目并 ertn 回到**出错的那条指令**重试。仍然不还帧。 */
#ifndef ARKRTOS_USE_PAGING_DEMAND
#define ARKRTOS_USE_PAGING_DEMAND       0
#endif

/* Linux ABI 的 fork/clone + wait4（U-19）：0 = 关（ABI 层不认识 220/260，
 * 与打开本开关之前逐字节相同），1 = 给 Linux ABI 用户任务补上「复制一份
 * 地址空间继续跑」这件事：
 *
 *   - clone(220) 接受 flags == 0 或 flags == SIGCHLD(17)、child_stack 为 0；
 *     T132 起另接受成对的 CLONE_VM|CLONE_VFORK（只给其一仍 -EINVAL），
 *     child_stack 非 0 时须 16 字节对齐、子初始帧造在 child_stack 顶下
 *     （按 fork 复制语义实现，不共享地址空间、不挂起父进程）；CLONE_THREAD /
 *     CLONE_SETTLS 等一律 -EINVAL；
 *   - 子进程拿到**父进程地址空间的逐字副本**（8 KB 对级拷贝），trap 帧里的
 *     a0 改成 0，于是父返回子 pid、子返回 0；
 *   - wait4(260) 只支持 options == 0 或 WNOHANG(1)。
 *
 * 硬边界（文档里逐条写死，不假装修好了）：
 *   1) fd 表 / 信号动作 / 信号屏蔽 / pending 按进程一份（fork 时复制父的），
 *      管道对象与文件才是共享的并带引用计数 —— 子进程 close 不影响父进程；
 *   2) wait4 的 options == 0 是**真阻塞**：置 WAIT + 请求切换，被唤醒后由
 *      port 的 arkrtos_port_svc_restart() 把 ERA 退回 syscall 重放这次调用
 *      （Linux ERESTARTSYS 的同型做法）。没有重放能力的 port 如实回 -EAGAIN；
 *   3) 子进程必须在任务槽位被复用前 reap。TCB 带一个注册代次，靠它把
 *      「同一个任务号上的新旧两个实例」区分开，晚到的那次如实报 -ECHILD。
 *   4) 地址空间复制默认是整块克隆；ARKRTOS_USE_PAGING_COW=1 时改成写时复制。
 *
 * 要求 ARKRTOS_USE_LINUX_ABI == 1、ARKRTOS_USE_EXIT_CODE == 1、
 * ARKRTOS_USE_PAGING_PAGES == 1、ARKRTOS_USE_PAGING_DEMAND == 1（地址空间
 * 复制只在按需分页的 LoongArch64 端口上实现），缺一即 #error。
 * 由 Kconfig 选择（config ARKRTOS_USE_LINUX_FORK）。
 * 默认关：关档时 port 的三个新接口、装载器的 fork 入口、ABI 的 220/260
 * 两个号全部不编译，镜像体积与行为零变化。 */
#ifndef ARKRTOS_USE_LINUX_FORK
#define ARKRTOS_USE_LINUX_FORK          0
#endif
#if (ARKRTOS_USE_LINUX_FORK == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_LINUX_FORK=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#if (ARKRTOS_USE_EXIT_CODE != 1)
#error "ARKRTOS_USE_LINUX_FORK=1 requires ARKRTOS_USE_EXIT_CODE=1 (wait4 can only report a status the child did report)"
#endif
#if (ARKRTOS_USE_PAGING != 1) || (ARKRTOS_USE_PAGING_PAGES != 1) || (ARKRTOS_USE_PAGING_DEMAND != 1)
#error "ARKRTOS_USE_LINUX_FORK=1 requires ARKRTOS_USE_PAGING_PAGES=1 and ARKRTOS_USE_PAGING_DEMAND=1"
#endif
#endif

/* U-25 多线程：clone(220) 带 CLONE_VM|CLONE_THREAD，子任务**共享父任务的
 * 地址空间**（不复制窗口），有自己的用户栈（child_stack）与自己的 trap 帧。
 *
 * 与 fork 档的分工（两条都开时以 flags 分流）：
 *   - flags == 0 / SIGCHLD，child_stack == 0  -> 走 arkrtos_elf_fork（复制空间）；
 *   - flags 同时带 CLONE_VM 与 CLONE_THREAD   -> 走 arkrtos_elf_thread（共享空间）。
 *
 * 共享的：地址空间（同一个 space，同一份物理帧）、fd 表、信号动作与屏蔽字
 * （同一份进程状态槽，带引用计数）。独立的：任务号、trap 帧、用户栈、退出
 * 时机、futex 等待登记。
 *
 * 硬边界（文档里逐条写死，不假装修好了）：
 *   1) 必须同时给 CLONE_VM 与 CLONE_THREAD，且 child_stack 非 0 且 16 字节
 *      对齐；T132 起成对的 CLONE_VM|CLONE_VFORK（不带 CLONE_THREAD）走
 *      fork 复制 + 子栈造帧那一支（不是真 vfork 共享写，见 T132 判据）；
 *      只给 CLONE_VM 不给任一配对位仍是 -EINVAL；
 *   2) CLONE_SETTLS 接受：a2 就是新线程的 $tp，写进它的初始帧（LA64 有 tp
 *      寄存器；不做 TLS 模块分配，那是 libc 的事）；
 *   3) CLONE_PARENT_SETTID / CLONE_CHILD_SETTID / CLONE_CHILD_CLEARTID 接受：
 *      前者写父给的地址、中者写子给的地址、后者在子退出时把那个字清零并
 *      FUTEX_WAKE 一次（pthread_join 的等待就落在这条路上）；
 *   4) wait4 看不到线程：线程不登记子进程记账；组长退出时若同组还有线程，
 *      wait4 仍按「活着」处理；
 *   5) exit(93) 只结束当前线程；exit_group(94) 结束同组全部线程，退出码记在
 *      组长那份 TCB 上（wait4 读的就是它）；
 *   6) getpid(172) 返回**线程组号**（组长任务号），gettid(178) 返回本线程号。
 *      LA64 跟的是 asm-generic 表（178 是 gettid），186 那是 x86_64 的号。
 *
 * 要求 ARKRTOS_USE_LINUX_FORK == 1（复用 fork 的分页档与装载器台账）。
 * 由 Kconfig 选择（config ARKRTOS_USE_LINUX_THREAD）。默认关：port 的新接口、
 * 装载器的线程入口、clone 的线程分支与 gettid 全部不编译，镜像体积与行为
 * 零变化。 */

#ifndef ARKRTOS_USE_LINUX_THREAD
#define ARKRTOS_USE_LINUX_THREAD        0
#endif
#if (ARKRTOS_USE_LINUX_THREAD == 1)
#if (ARKRTOS_USE_LINUX_FORK != 1)
#error "ARKRTOS_USE_LINUX_THREAD=1 requires ARKRTOS_USE_LINUX_FORK=1"
#endif
#endif

/* 跨核 exit_group：线程档下把「同组其它任务可能正在另一颗核上跑」这件事
 * 显式处理掉（默认关）。
 *
 * 为什么需要单独一个开关：本内核的调度器是单核设计（全局当前任务号 /
 * 全局就绪位图 / 全局延时链），线程档也只在单核配置下验证过。只要没有
 * 把任务迁到次核（ARKRTOS_USE_SMP_SCHED 的显式迁移），exit_group 强杀
 * 的目标就一定在 CPU0 上，摘链即可；一旦允许 AMP 迁移，强杀就必须先让
 * 目标核**停下那个任务**，否则摘掉的是另一颗核正在踩的栈。
 *
 * 打开后 lx_thread_group_exit() 对每个受害者先做一遍 quiesce：
 *   1) 若任务归次核（或任一核的 cur 指向它），登记归还请求
 *      （arkrtos_smp_sched_task_back，幂等）；
 *   2) 在 CPU0 上有界自旋，等「不归次核且不在任何核的 cur 上」；
 *   3) 等到了才摘链/置 INVALID/回收；等不到就**跳过**这个任务并打一行
 *      诊断 + 计数，绝不硬摘别的核正在跑的栈。
 *
 * 边界（写死，不当成已解决）：
 *   - 等待是**迭代上限**而不是时间上限：SVC 处理期间 CPU0 是关中断的，
 *     arkrtos_get_time_ms() 不会前进，用时间做上限会变成死等。次核有自己
 *     的定时器与节拍，所以它的交接进度不依赖 CPU0 的节拍；
 *   - 超时被跳过的任务是**泄漏**（组里留一个活的），比毁栈可控，但它不会
 *     自己消失，退出码也只记在能收掉的那些任务上；
 *   - 本协议只覆盖「被显式迁移到次核」的任务。次核任务不许发 SVC、不许调
 *     内核 API，所以真正会发 SVC 的线程在现行设计里根本到不了次核——这一档
 *     打开是为了让「将来真的迁过去」时不至于静默毁栈，而不是宣称多核线程。
 *
 * 依赖：ARKRTOS_USE_LINUX_THREAD=1 且 ARKRTOS_USE_SMP=1 且
 * ARKRTOS_USE_SMP_SCHED=1 且 ARKRTOS_CPU_NUM>=2（在 arkrtos_config.h 里
 * 用 #error 拦，那里才看得到 CPU_NUM）。默认关：关档下不产生任何符号，
 * 强杀路径与单核逐字节相同。 */
#ifndef ARKRTOS_USE_LINUX_SMP_KILL
#define ARKRTOS_USE_LINUX_SMP_KILL      0
#endif

/* U-28 调度策略：SCHED_DEADLINE 的 EDF 调度类 + Linux sched_* 翻译层。
 *
 * 两个开关分开，是因为「内核里有一个 deadline 类」与「按 Linux 的号说话」
 * 是两件事：
 *   - ARKRTOS_USE_SCHED_DEADLINE：调度器加一个 deadline 类（TCB 多一组字段、
 *     就绪选择先过它、每拍结算预算并补回）。关档下调度器逐字节不变。
 *   - ARKRTOS_USE_LINUX_SCHED：ABI 层的 sched_* 十二个号（118..127、
 *     274/275）。关档下这些号回 -ENOSYS。
 * 请求 SCHED_DEADLINE 要求两个开关都为 1；只开 ABI 开关时期望的
 * -EINVAL（本内核没有 deadline 类），而不是假装接受了再按优先级跑。
 *
 * 语义（与 Linux 的对应与差异，写死）：
 *   1) SCHED_DEADLINE：runtime / deadline / period 单位 ns，硬约束
 *      runtime <= deadline <= period；准入按带宽 sum(runtime/period) <= 95%
 *      （Linux 的默认 RT 带宽），超了回 -EBUSY；选中按绝对截止时刻最早者
 *      （EDF），同刻按任务号小者；deadline 类比 FIFO / RR / OTHER 都高。
 *   2) 预算按拍结算：当前任务每拍扣一拍预算，扣光即节流（从就绪集摘下），
 *      到周期边界补满并顺延截止时刻；系统里只有它一条 deadline 任务时不
 *      节流（Linux 同型：没有竞争者就没有可抢占的对象）。
 *   3) SCHED_FIFO=1 / SCHED_RR=2：Linux 优先级 1..99 映射到内核优先级
 *      100-priority（优先级 99 -> 内核 1，优先级 1 -> 内核 99；内核里 0 最高）；
 *      RR 的时间片就是内核时间片，轮转由 tick 提供。
 *   4) SCHED_OTHER=0：nice -20..19 映射到内核优先级 108..147（nice 0 = 128）。
 *      这是本内核的固定优先级映射，不是 CFS 权重：内核里没有红黑树与
 *      vruntime，别把 nice 当权重读。
 *   5) sched_setaffinity / getaffinity 只认 CPU0（单核），掩码不带 0 号位
 *      回 -EINVAL；sched_yield 只把自己挪到同优先级队尾。
 *   6) 近似与边界：SCHED_IDLE=5 与 SCHED_BATCH=3 只按固定优先级落格：
 *      IDLE 要求 priority 为 0 且落在普通档最末格 147（不是“只在空闲时跑”，
 *      内核里没有空闲让路判定），BATCH 与 OTHER 同一个 nice 映射（没有延迟
 *      唤醒，内核里没有 CFS）。不实现组调度、cgroup 带宽，也不实现
 *      SCHED_RESET_ON_FORK / SCHED_FLAG_RECLAIM / SCHED_FLAG_DL_OVERRUN：
 *      sched_flags 或系统调用 flags 只要非 0 就回 -EINVAL，不认了不做。
 */
#ifndef ARKRTOS_USE_SCHED_DEADLINE
#define ARKRTOS_USE_SCHED_DEADLINE      0
#endif
#ifndef ARKRTOS_USE_LINUX_SCHED
#define ARKRTOS_USE_LINUX_SCHED        0
#endif
#if (ARKRTOS_USE_LINUX_SCHED == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_LINUX_SCHED=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#endif

/* U-29 异步 I/O 通知（fcntl 的 F_SETOWN / F_GETOWN 与 O_ASYNC + SIGIO）。
 *
 * 关闭（默认）时 fcntl 里没有这两条 cmd 的分支、F_SETFL 不认 O_ASYNC 位、
 * fd 槽里没有 owner 字段，管道写完也不会去看谁在等通知 —— 行为与本开关
 * 存在之前逐位相同（F_SETOWN/F_GETOWN 回 -EINVAL，和记录锁、租约一样的
 * 「本层没有这个实体」口径）。
 *
 * 打开后说清楚做到哪一步，不做到哪一步（写死，不靠读者猜）：
 *   1) F_SETOWN(fd, 0) = 清主人；正数 = 那个任务号（本层 pid 与任务号同一套
 *      编号）；负数 = 进程组（T88 按 Linux 语义：同号任务活着即存在，F_GETOWN
 *      回负数）；目标不存在 -ESRCH。F_GETOWN 回登记的主人，没有主人回 0。
 *   2) O_ASYNC 走 F_SETFL 置/清，F_GETFL 读得回（0x2000）。只有**置了
 *      O_ASYNC 且登记了主人**的 fd 才会收到通知，两条缺一不发。
 *   3) 只在「fd 变成可读」时发 SIGIO(29)：管道写入有读端登记、socket 收到
 *      数据。可写方向、边缘触发、每个事件只发一次（同一批数据里再写不再
 *      发）这些 Linux 侧细节本层不做，避免把「一直震」当成「有事件」。
 *   4) SIGIO 不带载荷：既有信号层没有 siginfo 队列，si_fd / si_band 没有
 *      存放处，所以不发假值。需要 si_fd 的程序必须自己 poll，边界写进
 *      已知限制。
 *   5) 主人是任务号：主人不在或已退出时通知直接丢弃（不投给别的任务），
 *      与 Linux「fd 的主人消失就没人收」一致。
 */
#ifndef ARKRTOS_USE_LINUX_SIGIO
#define ARKRTOS_USE_LINUX_SIGIO        0
#endif
#if (ARKRTOS_USE_LINUX_SIGIO == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_LINUX_SIGIO=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#endif

/* SEC-G07 每 App 任务配额：0 = 关（任务表里没有 app_owner 字段、fork/clone
 * 里没有计数与拒绝分支，镜像与打开本开关之前逐字节相同），1 = 每次 ELF 装载
 * 分配一个非零 owner 号，fork 与 clone(CLONE_THREAD) 继承它，同一 owner 的活
 * 任务数达到 ARKRTOS_APP_MAX_TASKS 时创建失败并回 -EAGAIN（另有 [appq] 日志）。
 *
 * 只数活任务（status != INVALID），所以子进程退出后额度立刻回来。范围写死：
 * 只管任务表；fd 表每进程本来就只有 LX_MAX_FD 个槽，App 的页帧本来就被自己
 * 那块地址窗口卡住，这两项都不是一个 App 能"耗尽"的。
 *
 * 要求 ARKRTOS_USE_ELF == 1。由 Kconfig 选择（config ARKRTOS_USE_APP_QUOTA）。 */
#ifndef ARKRTOS_USE_APP_QUOTA
#define ARKRTOS_USE_APP_QUOTA           0
#endif
#ifndef ARKRTOS_APP_MAX_TASKS
#define ARKRTOS_APP_MAX_TASKS           8
#endif
#if (ARKRTOS_USE_APP_QUOTA == 1)
#if (ARKRTOS_USE_ELF != 1)
#error "ARKRTOS_USE_APP_QUOTA=1 requires ARKRTOS_USE_ELF=1"
#endif
#endif

/* SEC-G07 内存那一半：同一 App 从**同一个固定块池**里同时最多拿多少块。
 * 0 = 不限制（默认；池的分配路径与计数字段全部编掉，镜像逐字节不变），
 * >0 = 每次分配记到调用者任务的 app_owner 名下，超限时把刚摘下来的块挂回
 * 空闲链并返回 0（与"池空了"同一个返回值，另有 quota_fail 计数与 shell
 * 读数把它分开）。
 *
 * 为什么需要它：块的内存区虽然由调用者提供，但**内核建的池是共享的**，
 * 而 App 经 SVC 0x20 可以用任何一个句柄去取块（句柄是小整数，猜得到），
 * 于是"一个 App 把共享池抽干"是可达的；即便内存区属于 App 自己，把它
 * 抽干也会让同一个 App 的兄弟任务拿不到块。配额是这条路上唯一的闸。
 *
 * 与任务配额的关系：共用 owner 号（装载时发、fork / clone 继承），所以
 * 同一个 App 的所有进程线程共用一个额度。内核任务（owner 0）不受限。
 *
 * 记账精度（写死，别读成"所有池都管得住"）：每池最多记 128 块（
 * block_count 超过 128 的池不记账，如实不受配额管）；每池最多同时记 8 个
 * owner（第 9 个 owner 在这个池上拿不到块，失败关闭而不是悄悄放行）。
 * 要求 ARKRTOS_USE_APP_QUOTA == 1 且 ARKRTOS_USE_MEMPOOL == 1。 */
#ifndef ARKRTOS_APP_MAX_POOL_BLOCKS
#define ARKRTOS_APP_MAX_POOL_BLOCKS     0
#endif
#if (ARKRTOS_APP_MAX_POOL_BLOCKS < 0) || (ARKRTOS_APP_MAX_POOL_BLOCKS > 64)
#error "ARKRTOS_APP_MAX_POOL_BLOCKS out of range 0..64"
#endif
#if (ARKRTOS_APP_MAX_POOL_BLOCKS > 0)
#if (ARKRTOS_USE_APP_QUOTA != 1)
#error "ARKRTOS_APP_MAX_POOL_BLOCKS>0 requires ARKRTOS_USE_APP_QUOTA=1 (the owner id lives there)"
#endif
#if (ARKRTOS_USE_MEMPOOL != 1)
#error "ARKRTOS_APP_MAX_POOL_BLOCKS>0 requires ARKRTOS_USE_MEMPOOL=1"
#endif
#endif

/* U-19b 写时复制：0 = 关（fork 把父空间逐对实体拷贝，与打开本开关之前逐字节
 * 相同），1 = fork 只把父空间挂着的每一对 8 KB 指给子空间（引用计数 1 变 2）、
 * 把两边的 TLB 条目降成只读；第一次写命中只读条目时由 la_pg_cow_fault()
 * 复制那一对并换成可写。引用计数归零之前不还帧。
 *
 * 三条与关档不同的语义（都是 fork 本来就该有的，不是"放宽"）：
 *   - 复制粒度是这个端口的最小映射单位**一对 8 KB**（一条 PS=12 条目同时
 *     给出 lo0/lo1，WE 位整条共用，拆不出"这一页可写、那一页只读"）；
 *   - 换出去（swap 档）的对不参与共享：内容在属于某个空间的交换槽里，
 *     fork 遇到这种对退化成实体复制；
 *   - 复制失败（帧池空）如实走回原来的故障路径（杀任务），绝不装一条半成品
 *     的可写条目 —— 那会让两个进程真的共享一页，比崩溃更坏。
 *
 * 要求 ARKRTOS_USE_LINUX_FORK == 1 与 ARKRTOS_USE_PAGING_DEMAND == 1。
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING_COW）。
 * 默认关：关档时不编译引用计数表、故障处理与任何一行日志，fork 仍是整块
 * 克隆，镜像与行为零变化。 */
#ifndef ARKRTOS_USE_PAGING_COW
#define ARKRTOS_USE_PAGING_COW          0
#endif
#if (ARKRTOS_USE_PAGING_COW == 1)
#if (ARKRTOS_USE_LINUX_FORK != 1)
#error "ARKRTOS_USE_PAGING_COW=1 requires ARKRTOS_USE_LINUX_FORK=1 (COW exists only for fork)"
#endif
#if (ARKRTOS_USE_PAGING_DEMAND != 1)
#error "ARKRTOS_USE_PAGING_COW=1 requires ARKRTOS_USE_PAGING_DEMAND=1"
#endif
#endif

/* U-19c MAP_SHARED 匿名共享页：0 = 关（mmap 收到 MAP_SHARED 一律 -ENOSYS，
 * 与打开本开关之前逐字节相同），1 = mmap(MAP_SHARED|MAP_ANONYMOUS) 在 mmap 那
 * 一刻就把整对帧建出来、清零并标记共享；fork 时这些对只加引用计数，父子看到
 * 同一份物理页，写不再触发复制。
 *
 * 三条写死的边界（都是「不支持」，不是欠验）：
 *   - 粒度是 8 KB 对：一段 4 KB 的共享映射独占一对，同一对里不能再落私有
 *     映射（整段拒绝，不造半共享半私有的映射）；
 *   - 只随 fork 继承共享：没有 shm_open / 文件映射 / fd 传递，两个无关进程
 *     之间无法建立共享，共享关系只有「祖先进程建过、后代 fork 出来」这一条路；
 *   - 引用计数是 COW 档的账本，所以本开关要求 ARKRTOS_USE_PAGING_COW == 1。
 *
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING_SHM）。默认关：关档时不编译共享
 * 标记表、映射入口与任何一行日志，mmap 对 MAP_SHARED 仍回 -ENOSYS，镜像零变化。 */
#ifndef ARKRTOS_USE_PAGING_SHM
#define ARKRTOS_USE_PAGING_SHM          0
#endif
#if (ARKRTOS_USE_PAGING_SHM == 1)
#if (ARKRTOS_USE_PAGING_COW != 1)
#error "ARKRTOS_USE_PAGING_SHM=1 requires ARKRTOS_USE_PAGING_COW=1"
#endif
#endif

/* futex（六档 op：WAIT / WAKE / REQUEUE / CMP_REQUEUE / WAIT_BITSET /
 * WAKE_BITSET，外加相对/绝对超时）：0 = 关（futex 号走 default 分支回 -ENOSYS，
 * 与打开本开关之前逐字节相同），1 = 让 futex 真正排队与唤醒。键取自「物理帧 +
 * 页内偏移」而不是虚拟地址：每个进程有自己的对窗口，同一个 VA 在父子身上指向
 * 不同帧，而 futex 要的是同一个字；两张共享同一帧的进程因此落在同一个键上。
 *
 * 四条写死的边界（都是「不支持」，不是欠验）：
 *   - PI / FD 类 op 一律 -ENOSYS，也没有 robust list 清理；
 *   - 存的是截止时刻不是时长，时间片重放不会把时钟重新起算；本机没有墙钟，
 *     FUTEX_CLOCK_REALTIME 带超时时回 -ENOSYS，不拿开机时长冒充绝对时刻；
 *     不给 timeout 时按 LX_WAIT_SLICE_MS 时间片重放，值没变就继续睡；
 *   - 开了分页窗口时只有落在窗口里的字有键，栈上的字回 -ENOSYS（窗口外没有
 *     可查的帧）；没有分页窗口时（MPU 后端）虚拟地址本身就是键；
 *   - 被 requeue 的等待者把期望值更新为 uaddr2 当前字：requeue 不唤醒它，但
 *     下次时间片醒来不能把「两个地址字不同」误判成「已唤醒」。
 *
 * 要求 ARKRTOS_USE_LINUX_ABI == 1。
 * 由 Kconfig 选择（config ARKRTOS_USE_LINUX_FUTEX）。默认关：关档时不编译等待
 * 槽、键解析与任何一行日志，镜像零变化。 */
#ifndef ARKRTOS_USE_LINUX_FUTEX
#define ARKRTOS_USE_LINUX_FUTEX         0
#endif
#if (ARKRTOS_USE_LINUX_FUTEX == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_LINUX_FUTEX=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#endif

/* pselect6（U-22）：0 = 关（72 号走 default 分支回 -ENOSYS，与打开本开关之前
 * 逐字节相同），1 = 让 pselect6(72) 对已有的文件与管道描述符真正做就绪等待。
 * 这是 glibc select()/poll() 包装的落点，也是「管道能用」到「一个任务能多路
 * 复用几条管道」之间缺的那一块。
 *
 * 四条写死的边界（都是「不支持」，不是欠验）：
 *   - 就绪判据按本层已有的对象定义：管道读端有数据或写端全关（读回 0=EOF）、
 *     管道写端有空间或读端全关（写回 -EPIPE）、普通文件永远就绪、stdin 可读、
 *     stdout/stderr 可写；没有任何对象支撑的描述符号被选中时回 -EBADF；
 *   - exceptfds 接受但永不上报：本层没有带外数据与异步错误队列；
 *   - 第六个参数（每次调用临时信号掩码）不支持，如实回 -ENOSYS 而不是悄悄
 *     忽略；要屏蔽信号请在调用前后用 sigprocmask；
 *   - 存的是截止时刻不是时长，时间片重放不会把时钟重新起算；没有可重放端口
 *     时回 -EAGAIN，不假装睡过；nfds 上限 FD_SETSIZE（1024）。
 *
 * 要求 ARKRTOS_USE_LINUX_ABI == 1。
 * 由 Kconfig 选择（config ARKRTOS_USE_LINUX_SELECT）。默认关：关档时不编译扫描
 * 辅助、截止时刻槽与任何一行日志，镜像零变化。 */
#ifndef ARKRTOS_USE_LINUX_SELECT
#define ARKRTOS_USE_LINUX_SELECT        0
#endif
#if (ARKRTOS_USE_LINUX_SELECT == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_LINUX_SELECT=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#endif

/* Linux ABI 套接字层（U-23）：0 = 关（198/200/201/202/203/204/205/206/207/208/
 * 209/210/242 这些号走 default 分支回 -ENOSYS，与打开本开关之前逐字节相同），
 * 1 = 把这些号接到内核网络服务（SVC 0x1E）的 socket/bind/listen/accept/
 * connect/sendto/recvfrom/setsockopt/getsockopt/getsockname/getpeername/
 * shutdown/poll 上，并让 pselect6 把套接字也当作可等待的对象。
 *
 * 作用的范围（写死，都是边界而不是欠验）：
 *   - 只有 AF_INET（v4）与 SOCK_STREAM/SOCK_DGRAM；type 里的 SOCK_NONBLOCK
 *     与 SOCK_CLOEXEC 都接受（后者只记录不生效，本层没有 exec 继承这回事），
 *     其它 family / type / protocol 如实拒绝而不是近似；
 *   - 内核侧协议栈始终是非阻塞的，本层用「时间片重放」把 blocking 语义补上：
 *     一次 send/recv/accept/connect 在没就绪时 arm 重放、睡一个时间片再问，
 *     没有可重放端口时回 -EAGAIN（与 futex/wait4/pselect6 同一手法）；
 *   - socket() 建出来的描述符**不跨 fork 继承**：净层没有 dup 这回事，子进程
 *     继承一张指向别人 handle 的 fd 表只会得到一个查不出来的错答案，所以
 *     fork 时子进程的套接字槽被清掉；
 *   - pselect6 的套接字就绪靠网络服务的 poll 子命令，一次只能问一个套接字
 *     （请求槽全系统只有一个）：多套接字同轮等待时按轮询收敛，代价写在文档
 *     §8.9 里，不假装一次扫描就能全问完。
 *
 * 要求 ARKRTOS_USE_LINUX_ABI == 1 且 ARKRTOS_USE_LWIP == 1（没有协议栈就没有
 * 可等待的对象）。
 * 由 Kconfig 选择（config ARKRTOS_USE_LINUX_SOCKET）。默认关：关档时一个字节的
 * 状态都不多（fd 表不加字段、不新增符号）。 */
#ifndef ARKRTOS_USE_LINUX_SOCKET
#define ARKRTOS_USE_LINUX_SOCKET        0
#endif
#if (ARKRTOS_USE_LINUX_SOCKET == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_LINUX_SOCKET=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#if (ARKRTOS_USE_LWIP != 1)
#error "ARKRTOS_USE_LINUX_SOCKET=1 requires ARKRTOS_USE_LWIP=1"
#endif
#endif

/* U-21 文件映射与写回：0 = 关（mmap 收到非 MAP_ANONYMOUS 一律 -ENOSYS，与打
 * 开本开关之前逐字节相同），1 = mmap(fd, ...) 把文件内容装进 App 窗口的一段
 * 堆区，MAP_SHARED 且可写的映射在 msync / munmap / 进程退出三处写回文件。
 *
 * 六条写死的边界（都是「不支持」，不是欠验）：
 *   - 每个进程一份私有帧：两个进程映射同一个文件，在写回之前互相看不见对方
 *     的写；这不是 Linux 的共享映射语义，是「写回即落盘」；
 *   - 写回要整文件进内核缓冲，超过 ARKRTOS_LX_FILEMAP_WB_MAX（8 KB）的文件
 *     在 mmap 那一刻就 -ENOMEM，不给一个「后面写一半」的假承诺；
 *   - 越过 EOF 的写在写回时被丢掉（文件不因此变长），读到 EOF 之后是零而不是
 *     SIGBUS；
 *   - openat 仍拒绝 O_CREAT / O_TRUNC / O_WRONLY，只多放一个「已存在的文件
 *     以 O_RDWR 打开」，那是可写共享映射的前提（Linux 否则回 -EACCES）；
 *   - 写回记账按进程，不跨 fork 继承：子进程要同步就用自己的那条记账同步；
 *   - 页不归还：munmap 只写回并忘掉记账，地址仍留在堆游标之前，下一次 mmap
 *     不会把同一段发出去。
 *
 * 要求 ARKRTOS_USE_LINUX_ABI == 1、ARKRTOS_USE_PAGING == 1、
 * ARKRTOS_USE_PAGING_PAGES == 1 与 ARKRTOS_USE_PAGING_DEMAND == 1（映射靠按
 * 需缺页拿帧，没有 DEMAND 就没有帧可装）。
 *
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING_FILEMAP）。默认关：关档时不编译
 * 记账表、msync 号与写回缓冲，mmap 对文件描述符回 -ENOSYS，镜像零变化。 */
#ifndef ARKRTOS_USE_PAGING_FILEMAP
#define ARKRTOS_USE_PAGING_FILEMAP      0
#endif
#if (ARKRTOS_USE_PAGING_FILEMAP == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_PAGING_FILEMAP=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#if (ARKRTOS_USE_PAGING != 1)
#error "ARKRTOS_USE_PAGING_FILEMAP=1 requires ARKRTOS_USE_PAGING=1"
#endif
#if (ARKRTOS_USE_PAGING_PAGES != 1)
#error "ARKRTOS_USE_PAGING_FILEMAP=1 requires ARKRTOS_USE_PAGING_PAGES=1"
#endif
#if (ARKRTOS_USE_PAGING_DEMAND != 1)
#error "ARKRTOS_USE_PAGING_FILEMAP=1 requires ARKRTOS_USE_PAGING_DEMAND=1"
#endif
#endif

/* U-22 页级写保护（mprotect 真生效）：0 = 关（mprotect 只接受并记账，整窗仍是
 * RWX —— 与打开本开关之前逐字节相同），1 = mprotect 按 4 KB 页改硬件条目的
 * WE 位，写保护页上的写会真的触发故障（PIS/PME），不再被静默放过。
 *
 * 五条写死的边界（都是「不支持」，不是欠验）：
 *   - 只强制「可写 / 只读」一位。PROT_EXEC 与 PROT_NONE 照 Linux 的号码收下并
 *     记账，但**不强制**：LA64 这一级页表没有 NR/NX 位，硬件根本拦不住取指；
 *     PROT_NONE 在本档等于只读（读仍允许），不是「谁都不许碰」；
 *   - 粒度是 4 KB（条目本来就是两条 4 KB 各一个 WE 位），但**必须整对驻留**：
 *     按需档的条目按 8 KB 对装，保护一对里的一页不会替另一页拿帧；
 *   - 违规写按当前任务的故障策略处理（fork 出来的子任务被摘下、父进程 wait4
 *     收尸；App 主任务仍按「重启该 App」），本档不引入 SIGSEGV 送达；
 *   - 与 COW 共享对（引用计数 > 1）叠加时，写保护撤不掉共享只读：那一对本来
 *     就必须只读，才会在写时复制。mprotect(RW) 只把「自己加的那一位」撤掉；
 *   - 换出/换入与 fork 复制都不搬这一位：mprotect 的登记是**每个空间自己的**，
 *     子进程继承的是 fork 那一刻的条目，不是父进程后续的 mprotect。
 *
 * 要求 ARKRTOS_USE_LINUX_ABI == 1、ARKRTOS_USE_PAGING == 1、
 * ARKRTOS_USE_PAGING_PAGES == 1 与 ARKRTOS_USE_PAGING_DEMAND == 1。
 *
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING_MPROTECT）。默认关：关档时不编译
 * 那一张页级只读台账，条目一律按可写装，mmap 的整窗 RWX 语义不变，镜像零变化。 */
#ifndef ARKRTOS_USE_PAGING_MPROTECT
#define ARKRTOS_USE_PAGING_MPROTECT     0
#endif
#if (ARKRTOS_USE_PAGING_MPROTECT == 1)
#if (ARKRTOS_USE_LINUX_ABI != 1)
#error "ARKRTOS_USE_PAGING_MPROTECT=1 requires ARKRTOS_USE_LINUX_ABI=1"
#endif
#if (ARKRTOS_USE_PAGING != 1)
#error "ARKRTOS_USE_PAGING_MPROTECT=1 requires ARKRTOS_USE_PAGING=1"
#endif
#if (ARKRTOS_USE_PAGING_PAGES != 1)
#error "ARKRTOS_USE_PAGING_MPROTECT=1 requires ARKRTOS_USE_PAGING_PAGES=1"
#endif
#if (ARKRTOS_USE_PAGING_DEMAND != 1)
#error "ARKRTOS_USE_PAGING_MPROTECT=1 requires ARKRTOS_USE_PAGING_DEMAND=1"
#endif
#endif

/* U-16 页替换（swap）：0 = 关（一个字节都不编进镜像），1 = 帧池空了就把某一对
 * 8 KB 换出到内核静态交换区、把两帧还回池子，缺页时再换回来。
 * 要求 ARKRTOS_USE_PAGING_DEMAND == 1 —— 只有按需档才有「这一对还没驻留」
 * 这个状态可以换；页级窗口档（第二阶）里 2 MB 是一整块，没有可换的单位。
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING_SWAP）。
 *
 * 为什么交换区是内核 .bss 而不是文件：换出发生在重填上下文里（ISTLBR=1），
 * 那里不能调 VFS、不能睡眠、不能取锁，能做的只有内存到内存的拷贝。所以这一
 * 档验证的是**账本与搬运的正确性**（换出的内容换回来逐字不变、帧数回到原值），
 * 不是「省了内存」：静态交换区自己也占内存。要变成真的省内存，得先有可写的
 * 持久交换介质，那属于块设备那一层的活。 */
#ifndef ARKRTOS_USE_PAGING_SWAP
#define ARKRTOS_USE_PAGING_SWAP         0
#endif

/* ASID / 空间标签（U-7）：0 = 关（ASID 恒 0，切地址空间靠整段 invtlb +
 * 重铺 256 条 PS=12 条目，与 U-3 第二阶逐字节相同），1 = 每个地址空间一个
 * ASID（空间 s -> ASID s+1，内核默认视图是 space 0 的 ASID），窗口条目按
 * ASID 区分、每个空间独占**一段连续 STLB way**（段基址 (s * LA_PG_WIN_WAYS) % 8，
 * 一条 way 装 256 条 8 KB 对 = 2 MB），切换空间只剩一次 CSR.ASID 写入 ——
 * 关档每次切换要 512 次 invtlb + 重铺整窗条目。
 * 要求 ARKRTOS_USE_PAGING_PAGES == 1（PS=20 的静态窗口没有「每空间一组
 * 条目」可复用）且 ARKRTOS_PAGING_APPS_MAX * LA_PG_WIN_WAYS <= 6（way 6/7
 * 留给两条 UART 页）。默认几何 4 MB 窗口 = 2 条 way，APPS_MAX 最多 3；
 * T132 起 qemu_loongarch64 板板级 APPS_MAX=4（flex 三次 fork 需父 + 3 个
 * 子），该板因此不与本档并用（4 × 2 way = 8 > 6，会触发编译断言；本档
 * 默认关）。
 * 由 Kconfig 选择（config ARKRTOS_USE_PAGING_ASID）。
 *
 * 这一档改的是**切换的代价与条目的归属**，不是隔离强度：关档下切空间会
 * 把旧空间的条目整段失效，开档下它们留在 TLB 里只是换了 ASID，别的空间
 * 仍然翻译不到（条目 ASID 不匹配就是未命中）。 */
#ifndef ARKRTOS_USE_PAGING_ASID
#define ARKRTOS_USE_PAGING_ASID         0
#endif

/* VxWorks 式可下载模块：0 = 关（空 TU，零体积），1 = 把 ET_REL 目标文件
 * 现场链接进内核模块区并以 PLV0 任务起跑（按名字解析内核导出符号）。
 * 这是与 ARKRTOS_USE_ELF **并列的另一种应用模型**，不是它的替代：
 * 前者是「内核插件（放弃隔离）」，后者是「用户程序（PLV3 隔离）」。
 * 两者可以同时打开（四种组合都能编）。要求 ARKRTOS_USE_PRIV == 1、
 * 板级给出 ARKRTOS_MOD_AREA_SIZE、64 位端口，
 * 缺一即 #error。由 Kconfig 选择（config ARKRTOS_USE_MODLOAD）。 */
#ifndef ARKRTOS_USE_MODLOAD
#define ARKRTOS_USE_MODLOAD             0
#endif

/* MPU 上下文差异应用缓存：同一任务重复进入时不重写 MPU 寄存器 */
#ifndef ARKRTOS_USE_MPU_APPLY_CACHE
#define ARKRTOS_USE_MPU_APPLY_CACHE     1
#endif

/* ============================================================
 * 二、同步原语与 IPC
 * @note 信号量 / 互斥锁 / 条件变量 / 事件组属于内核核心，不提供关断：
 *       设备框架、POSIX 层、加载器都建立在它们之上，关掉会连锁。
 * ============================================================ */

/* 固定块内存池（arkrtos_mempool.c）。内核不拥有堆，长时间运行的组件
 * （将来的 socket 请求、加载器暂存）需要一块"不会碎"的内存时用它。
 * 池的存储区由调用者提供，模块只维护对象表（ARKRTOS_MEMPOOL_NUM 项）。 */
#ifndef ARKRTOS_USE_MEMPOOL
#define ARKRTOS_USE_MEMPOOL             1
#endif

/* 消息队列（SVC 0x16） */
#ifndef ARKRTOS_USE_MQ
#define ARKRTOS_USE_MQ                  1
#endif

/* 软件定时器（SVC 0x17） */
#ifndef ARKRTOS_USE_TIMER
#define ARKRTOS_USE_TIMER               1
#endif

/* 流缓冲 / 消息缓冲（SVC 0x1F）。
 * 为什么默认关：它是一块按 ARKRTOS_SBUF_NUM * ARKRTOS_SBUF_BUF_SIZE 静态
 * 驻留的字节区，只有真正要跟串口字节流 / 变长帧打交道的工程才需要；
 * 默认关时既不占 RAM，也不产生任何符号。 */
#ifndef ARKRTOS_USE_SBUF
#define ARKRTOS_USE_SBUF                0
#endif

/* 32 位事件集（SVC 0x21，arkrtos_eset.c）。
 * 为什么单独一个开关、且默认关：arkrtos_event 的"单标志 + 广播 + 自动复位"
 * 已经覆盖现有全部调用点（POSIX 门面、驱动框架、小程序）；事件集是另一套
 * 契约——32 个独立位、按位掩码等待（OR / AND）、可选命中后清除。默认关时
 * 本模块完全不编：对象表、等待槽、SVC 分派项都不存在，体积与行为逐位不变。 */
#ifndef ARKRTOS_USE_ESET
#define ARKRTOS_USE_ESET                0
#endif

/* 递归互斥锁（同步服务子命令 ARKRTOS_SYNC_SUB_MTX_CREATE_RECURSIVE=17）。
 * 默认关：创建函数、SVC 子命令 case、SDK 包装都不编进来；关档下普通锁的
 * 重复加锁仍返回 RECURSIVE(-1)，体积与行为逐位不变。打开后也只有显式用
 * arkrtos_mtx_create_recursive 创建的锁可递归，普通锁语义不变。 */
#ifndef ARKRTOS_USE_MTX_RECURSIVE
#define ARKRTOS_USE_MTX_RECURSIVE       0
#endif
/* 等待者容量：默认每个对象固定 ARKRTOS_MAX_SYNC_WAITERS（4）个等待槽。
 * 打开这个开关后槽位放大到任务表容量（ARKRTOS_TASK_MAX_NUM）。理由：一个
 * 任务同一时刻只能等一个对象，所以任何对象的等待者数不可能超过任务数——
 * 对本内核来说这就是「无上限」，不需要链表也不需要堆。代价是所有对象表
 * 一起线性变大（每个槽 4 字节 × 所有对象表的排队数目），因此默认关。 */
#ifndef ARKRTOS_USE_WAIT_UNBOUNDED
#define ARKRTOS_USE_WAIT_UNBOUNDED       0
#endif

/* 多对象同时就绪探测（SVC 0x22）。
 * 一次问一组句柄「谁已就绪」，只报状态、不消费令牌；带超时的等待由
 * SDK 侧轮询完成。默认关时本模块、SVC 分派项与 SDK 包装都不编进来。 */
#ifndef ARKRTOS_USE_WAITMULTI
#define ARKRTOS_USE_WAITMULTI           0
#endif

/* tickless idle。
 * 为什么默认关：省的是 idle 期间的中断次数，代价是唤醒路径要自己重建
 * "这段时间过去了多少"，属于改调度时序的功能；默认关时 idle 循环就是
 * 一次 WFI，行为与没有这个开关时逐位相同。 */
#ifndef ARKRTOS_USE_TICKLESS
#define ARKRTOS_USE_TICKLESS            0
#endif

/* 一次最多跳过的节拍数（仅 tickless 打开时有意义）。默认 8 拍 = 4 ms
 * （500 us 一拍）：够让 idle 的 tick 中断从 2000/s 降到 ~125/s，
 * 又保证唤醒后补发的节拍只有几拍。 */
#ifndef ARKRTOS_TICKLESS_MAX_TICKS
#define ARKRTOS_TICKLESS_MAX_TICKS      8
#endif

/* 毫秒钟改由 LA64 自由运行的 64 位 rdtime 换算（T138）。
 * 为什么默认关：tick 换算的旧公式在多数档位够用，而 LA64 陷入期间
 * 关中断、节拍不涨，guest 毫秒钟会停走（T137 实测 wall/N 7.8-92.7x）。
 * 打开后 arkrtos_kernel_get_time() 改调 arkrtos_port_get_time_ms()，
 * 只有 LA64 端口实现（其它核开档在下方编译期 #error）；默认关时
 * 端口函数不编入、行为与旧 tick 公式逐位相同。 */
#ifndef ARKRTOS_USE_RDTIME_MS
#define ARKRTOS_USE_RDTIME_MS           0
#endif

/* 实时性度量（周期数器）。
 * 为什么默认关：它在节拍中断和临界区里多读一次周期计数器，
 * 开着它测到的关中断时长包含测量自身的开销；
 * 默认关时这些点全是死代码，体积与行为零变化。 */
#ifndef ARKRTOS_USE_RTSTAT
#define ARKRTOS_USE_RTSTAT              0
#endif

/* 安全基线自检（sec 命令）。只读：不改任何结构、不装任何策略。
 * 十二项逐条给 PASS/FAIL/FINDING/SKIP，SKIP 必须写清为什么测不了。
 * 默认关时整个 .c 不编入、shell 命令表不变：体积与行为零变化。 */
#ifndef ARKRTOS_USE_SECCHECK
#define ARKRTOS_USE_SECCHECK            0
#endif

/* 扁平设备树解析器（MMU 档）。
 * MCU 档不解析任何东西：dtc_lite.py 直接生成一张 const 平表。带 MMU 的
 * 档位按正常 Linux 形态项目走——镜像里放一块标准 .dtb，启动时解析。
 * 默认关时 arkrtos_fdt.c 整文件不产生符号，shell 命令表不变，
 * 镜像与没有这个开关时逐字节相同。 */
#ifndef ARKRTOS_USE_FDT
#define ARKRTOS_USE_FDT                 0
#endif

/* 设备树的第二件事：消费 /chosen/stdout-path。默认 0，关档时
 * arkrtos_fdt_console.c 整文件不产生符号、启动日志一行不多。 */
#ifndef ARKRTOS_USE_FDT_CONSOLE
#define ARKRTOS_USE_FDT_CONSOLE         0
#endif

/* 设备树的第三件事：dtb overlay（最小子集）。
 * 认：target-path 与 target = <&label>（经 fragment 的 __fixups__ + 基树
 * __symbols__ 还原）、属性覆盖 / 新属性、新子节点追加、长度 0 删属性、
 * __delete 标记删子节点。拒：fragment 侧的 __symbols__ / __local_fixups__、
 * 已解析的 phandle、相对路径、同名子节点。默认 0：关档时
 * arkrtos_fdt_overlay.c 整文件不产生符号。 */
#ifndef ARKRTOS_USE_FDT_OVERLAY
#define ARKRTOS_USE_FDT_OVERLAY         0
#endif

/* ============================================================
 * 三、服务与组件
 * ============================================================ */

/* 内核日志（arkrtos_log.c）。Shell 的 log 命令依赖它，关掉后该命令一起消失 */
#ifndef ARKRTOS_USE_LOG
#define ARKRTOS_USE_LOG                 1
#endif

/* 内核日志环（dmesg）：保留最近若干字节的格式化日志行，供 shell 的 dmesg
 * 命令事后回看。关掉整块不进二进制。容量见 ARKRTOS_LOG_RING_SIZE。 */
#ifndef ARKRTOS_USE_LOG_RING
#define ARKRTOS_USE_LOG_RING            1
#endif

/* 块设备层（arkrtos_blk.c）：设备注册表与文件系统之间的薄层 */
#ifndef ARKRTOS_USE_BLK
#define ARKRTOS_USE_BLK                 1
#endif

/* 文件系统门面 + littlefs（arkrtos_fs.c，SVC 0x1C）。依赖 ARKRTOS_USE_BLK */
#ifndef ARKRTOS_USE_FS
#define ARKRTOS_USE_FS                  1
#endif

/* Linux 风格路径命名空间（arkrtos_vfs.c + components/ark_vfs）：/ 用 ramfs、
 * /dev 是设备注册表的镜像、/mnt/<名字> 是持久卷。shell 的 mount/ls/cat
 * 与 App 的按路径访问共用这一层。关掉后门面本身还在（返回 NOSYS），
 * 但内核里不再有任何资源能按路径找到——所以实际上就是没有 VFS。
 * 依赖 ARKRTOS_USE_BLK：持久卷后端是把 arkrtos_blk 的一段窗口包成 ark_vfs
 * 的 backend，本构建不提供「无块设备的 VFS」这种变体。 */
#ifndef ARKRTOS_USE_VFS
#define ARKRTOS_USE_VFS                 1
#endif

/* VFS 的 littlefs 后端（arkrtos_vfs_lfs.c）：把 /mnt/<名字> 接到 arkrtos_fs。
 * 关掉后 /mnt 下仍可挂调用者自己实现的 fsdrv，只是内核不再自带持久卷桥 */
#ifndef ARKRTOS_USE_VFS_LFS
#define ARKRTOS_USE_VFS_LFS             1
#endif

/* VFS 的 FAT12/16/32 后端（components/ark_vfs/fsdrv/fat，读写）：默认关，
 * 新文件系统按需开；关掉时 arkrtos_vfs_mount_fat/format_fat 仍在但回 NOSYS。 */
#ifndef ARKRTOS_USE_VFS_FAT
#define ARKRTOS_USE_VFS_FAT             0
#endif

/* VFS 的 ext2 后端（components/ark_vfs/fsdrv/ext2，只读）：默认关；关掉时
 * arkrtos_vfs_mount_ext2 仍在但回 NOSYS。 */
#ifndef ARKRTOS_USE_VFS_EXT2
#define ARKRTOS_USE_VFS_EXT2            0
#endif

/* 内核状态虚拟文件系统 /proc（components/ark_vfs 的 procfs 端口驱动）：
 * 只读、扁平，把 version/uptime/meminfo/cpuinfo/tasks 暴露成 /proc/<name>。
 * 内容每次读取时现从内核生成，不占存储、不持缓冲；由 ark_vfs_port_init()
 * 以 ARK_MNT_RO 挂到 /proc。依赖 ARKRTOS_USE_VFS：它是命名空间里的一个挂载点。 */
#ifndef ARKRTOS_USE_PROCFS
#define ARKRTOS_USE_PROCFS              1
#endif

/* 内核 Shell 控制台（SVC 0x1A）。开关本身是 Kconfig 的 ARKRTOS_USE_SHELL，
 * 但代码侧（arkrtos_shell.c 的整文件门控）与历史约定用的是 SHELL_ENABLE
 * （原先定义在 config/arkrtos_partition.h，那只是分区头的历史遗留位置）。
 * 这里把它接成**同一个开关的别名**，不是第二个开关：一个 Kconfig 符号、
 * 一个值。命令行先定义 SHELL_ENABLE 时以命令行为准（先定义者赢）。
 * 实测：关掉这一档省 33184 B Flash / 14620 B RAM，是单块最大的选配。 */
#ifndef SHELL_ENABLE
#define SHELL_ENABLE                    ARKRTOS_USE_SHELL
#endif

/* 控制台登录（SEC-G01）：串口可达就能装/停/重启镜像，所以「谁能敲命令」
 * 本身是安全边界。这一档给控制台加一道登录：开档后每条命令都要先过门，
 * 只有 login / logout / help 在锁定期间放行。
 *
 * 凭据怎么来（没有任何默认口令）：
 *   密码不落设备，落设备的是 sha256(salt || password) 的 32 字节摘要与 16
 *   字节盐，写在一个不进仓库的头文件里（.gitignore 忽略
 *   *_shell_auth_local.h），构建时用 -DARKRTOS_SHELL_AUTH_LOCAL=1 引进来：
 *     #define ARKRTOS_SHELL_AUTH_SALT    { 0x.., ... }   (16 字节)
 *     #define ARKRTOS_SHELL_AUTH_DIGEST  { 0x.., ... }   (32 字节)
 *   开档却没给摘要就直接 #error —— 不给「开了但没人能登录」或「开了但有个
 *   通用默认口令」这两种假绿。
 *   摘要由 tools/shell_auth_cred.py 生成（同一份盐与口令，Python 侧算）。
 *
 * 诚实边界：
 *   - 口令在串口上明文传输（串口没有加密层），能被抓包嗅到；
 *   - 摘要与盐都在固件里，拿到固件的人可以离线爆破弱口令；
 *   - 它不是设备身份（那是 SEC-G13），也不能阻止整片刷写 Flash。
 *   它回答的是「串口敲命令的人是不是运维」。
 *
 * 连续失败 ARKRTOS_SHELL_AUTH_TRIES 次后锁定到底（复位才恢复），不做指数
 * 退避：串口是低速链，退避只会让暴力尝试更便宜。 */
#ifndef ARKRTOS_USE_SHELL_AUTH
#define ARKRTOS_USE_SHELL_AUTH          0
#endif
#ifndef ARKRTOS_SHELL_AUTH_TRIES
#define ARKRTOS_SHELL_AUTH_TRIES        5
#endif
#if defined(ARKRTOS_SHELL_AUTH_LOCAL)
#include "arkrtos_shell_auth_local.h"
#endif
#if (ARKRTOS_USE_SHELL_AUTH == 1)
#if (SHELL_ENABLE != 1)
#error "ARKRTOS_USE_SHELL_AUTH=1 requires the shell console (SHELL_ENABLE=1): there is nothing to log into"
#endif
#if !defined(ARKRTOS_SHELL_AUTH_SALT)
#error "ARKRTOS_USE_SHELL_AUTH=1 requires ARKRTOS_SHELL_AUTH_SALT (16 byte initialiser list)"
#endif
#if !defined(ARKRTOS_SHELL_AUTH_DIGEST)
#error "ARKRTOS_USE_SHELL_AUTH=1 requires ARKRTOS_SHELL_AUTH_DIGEST (32 byte initialiser list)"
#endif
#endif

/* Shell 开着但控制台那套常量（SHELL_DEV_NAME / SHELL_TASK_STACK_SIZE …）
 * 仍在 config/arkrtos_partition.h：那是板级资源，不是功能开关。 */

/* 小程序（arkrtos_mini.c）：把文件系统里的一份负载按需 load 进 RAM 执行，
 * 退出或停止即把整块 RAM 还回档位池。它复用 App 的镜像容器与 App SDK，
 * 但**不进镜像池、不占槽位**：每次运行现从文件系统读、现借一块 RAM、
 * 跑完即还——牺牲效率换「放上就能跑、不用安装」。
 * 依赖 ARKRTOS_USE_FS：镜像就放在文件系统里，没有文件系统就没有小程序。 */
#ifndef ARKRTOS_USE_MINIAPP
#define ARKRTOS_USE_MINIAPP             1
#endif

/* 同一时刻能跑几个小程序（编译期上限）。
 * 它同时受两个硬约束，两个都是结构性的，不是调参：
 *   1. 共享表里记账用的数组长度是 ARKRTOS_MINI_ARRAY_MAX（ABI 形状常量），
 *      本值必须 <= 它；
 *   2. 每个在跑的小程序要占一块代码块 + 一块 RAM 块，而 MPU 每任务只给
 *      两个区域（代码窗/数据窗），所以并发数不影响单任务，但会影响 RAM 池。
 * 运行期还能在这个上限内再收紧（shell: mini count <n>），不能放宽——
 * 「设了 8 却只跑 2 个」会是一句看不出来的谎话，所以设超范围直接报错。
 * 默认 2：够用来跑「一个干活 + 一个被观察」，静态开销也小（每项只是一组
 * 记账字段与一组状态）。 */
#ifndef ARKRTOS_MINI_MAX
#define ARKRTOS_MINI_MAX                2u
#endif

/* 小程序从哪个命名空间读镜像。
 *   0（默认）= arkrtos_fs（littlefs 卷）——与本开关引入之前逐字节一致。
 *   1        = VFS（任意已挂载命名空间，含板上编译器写产物的 /tmp ramfs）。
 * 为什么是一个开关而不是「两个都试」：两条读路径的前置条件不同（前者要卷已挂、
 * 后者要 VFS 就绪），失败原因也不同；「先试 A 失败再试 B」会把「A 上明明有文件
 * 但读坏了」变成「悄悄按 B 解释路径」，那是一种看不出来的错答案。
 * 打开前必须 ARKRTOS_USE_VFS=1（下面的依赖校验挡住了关错）。*/
#ifndef ARKRTOS_MINI_READ_VFS
#define ARKRTOS_MINI_READ_VFS           0
#endif

/* 可重定位镜像打包（L2）。
 *   0（默认）= kernelsrc/src/arkrtos_apppack.c 根本不进编译，体积与行为逐字节不变。
 *   1        = 编入「四遍差分」打包器：同一份 C 程序在四个标称基址上各编一遍
 *              （A 标称 / B 代码+Δ / C 数据+Δ / D 代码+2Δ、数据+Δ），由差分出
 *              重定位表，产出带表、可直接被 loader 装载的 .svcm 容器。
 * 为什么放在内核侧而不是编译器侧：差分只认「同一段字节在两个基址上的差别」，
 * 与 arkc 的 IR、后端、优化档全部无关；放在这里，PC 上的 tools/pack_app.py
 * 才有可能与板上跑的是同一份算法、逐字节对拍。当前唯一调用方是 arkc 组件的
 * `cc --pack`。本模块不读文件、不分配内存（缓冲由调用方给），因此不强制依赖 VFS。*/
#ifndef ARKRTOS_USE_APPPACK
#define ARKRTOS_USE_APPPACK             0
#endif

/* 小程序装载时，每读 ARKRTOS_MINI_YIELD_CHUNKS 个分块就放开一次调度器锁、
 * 再重新拿回，让更高优先级的任务（例如正在跑的控制回路）在两次分块读之间
 * 拿到 CPU。单次分块读（open/read/close 一整段）本身在锁内是原子的，所以
 * 放开锁不会让两个装载者交错读镜像；两次读之间也没有需要保护的中间状态。
 * 0 = 关闭：整段装载期间一直持锁，体积与行为与本开关引入之前完全一致。
 * 默认 1：每个分块让出一次——这是 mini run 期间控制回路不再被整段冻结的原因。*/
#ifndef ARKRTOS_MINI_YIELD_CHUNKS
#define ARKRTOS_MINI_YIELD_CHUNKS       1u
#endif

/* 任务热切换（A/B 双缓冲无缝升级的内核一侧）。
 *   0（默认）= 一整块代码不编进来，体积与行为与引入本开关之前逐字节一致。
 *   1        = 编入 arkrtos_task_swap_arm() / arkrtos_task_swap_take()：把一个
 *              正在跑的任务在「下一次 SVC 的硬件栈帧」上就地换到另一份镜像上
 *              ——PC 改成新入口、PSP 挪到新数据块（整块先拷过去）、MPU 窗口跟上。
 *              不重启任务、不经过调度器、不写 Flash、不碰文件系统。
 *
 * 为什么默认关：它改的是「异常返回落到哪里」这一个字。没有板上验证之前，
 * 任何默认档都不该带上这种能力。打开后小程序侧（mini swap）与 App 侧
 * （app swap）两条命令才出现。
 *
 * 边界（都是刻意的）：数据块整块按字节搬过去，所以新旧镜像的 RAM 块大小
 * 必须相同（数据布局一致）；用过 FPU 的任务其栈帧是扩展帧，这里直接拒绝
 * 而不是猜——换错一个字的代价是任务在错误地址上取指。 */
#ifndef ARKRTOS_USE_TASK_SWAP
#define ARKRTOS_USE_TASK_SWAP           0
#endif

/* 热切换失败后的自动回滚（见 arkrtos_swap_rollback.h）：判据用任务的
 * 心跳契约，不用自建定时器。依赖 TASK_SWAP（旧槽要还在）与 KERNEL_GUARD
 * （要有契约可判）。默认关：关掉后本模块编成空目标，换代行为与以前逐字节
 * 相同。 */
#ifndef ARKRTOS_USE_SWAP_ROLLBACK
#define ARKRTOS_USE_SWAP_ROLLBACK       0
#endif

#if (ARKRTOS_USE_SWAP_ROLLBACK == 1) && (ARKRTOS_USE_TASK_SWAP == 0)
#error "ARKRTOS_USE_SWAP_ROLLBACK=1 needs ARKRTOS_USE_TASK_SWAP=1: there is no swap to judge, and no old slot kept for the rollback. See docs: seamless upgrade / dual-buffer hot swap."
#endif

#if (ARKRTOS_USE_SWAP_ROLLBACK == 1) && (ARKRTOS_USE_KERNEL_GUARD == 0)
#error "ARKRTOS_USE_SWAP_ROLLBACK=1 needs ARKRTOS_USE_KERNEL_GUARD=1: the failure judge is the heartbeat contract. Without it there is nothing to judge a new image by, and rolling back on a guess would be worse than not rolling back at all."
#endif

/* 架构判定要用到核心编码（ARKRTOS_CPU_CORE_*）：本文件可能被单个 .c 直接
 * include，那时 arkrtos_arch.h 还没进来，未定义的宏在 #if 里是 0，会把
 * 每个档都判成「不支持」。arch.h 自带包含守卫、只依赖 types，重复包含无
 * 代价；板级头由 -include 强制先于一切，核心推导不会走错。 */
#include "arkrtos_arch.h"

/* T138：LA64 毫秒钟由自由运行的 64 位 rdtime 换算（arkrtos_port_get_time_ms），
 * 只有 LA64 端口实现；其它核心没有这个端口函数，开档一律编译期拒绝，
 * 而不是给一个链接不过或语义错的假答案。默认关时本段不生效。 */
#if (ARKRTOS_USE_RDTIME_MS == 1) && (ARKRTOS_ARCH_CORE != ARKRTOS_CPU_CORE_LA64)
#error "ARKRTOS_USE_RDTIME_MS=1 is implemented by the LA64 port only (arkrtos_port_get_time_ms); other cores keep the tick-based millisecond clock."
#endif

/* 三档有实现：Cortex-M 的 PSP 基本帧、RV32IMAC 的 mepc/mstatus 帧、
 * LA64 的 ERA/PRMD 帧。三者各自改自己那份帧，全部沉在 port 层
 * （arkrtos_port_swap_*），内核不出现架构分支。
 * RV64GC / LA32 的帧形状没有实现：在那里开档会改错寄存器，所以编译期
 * 拒绝，而不是给一个编得过但语义错的假答案。 */
#if (ARKRTOS_USE_TASK_SWAP == 1) && !(ARKRTOS_ARCH_IS_ARM) && \
    (ARKRTOS_ARCH_CORE != ARKRTOS_CPU_CORE_RV32IMAC) && \
    (ARKRTOS_ARCH_CORE != ARKRTOS_CPU_CORE_LA64)
#error "ARKRTOS_USE_TASK_SWAP=1 is implemented for Cortex-M, RV32IMAC (0x0201) and LA64 (0x0302) only: each one rewrites its own trap frame through the port layer. RV64GC / LA32 frames are not implemented; enabling it there would rewrite the wrong registers. See docs: cross-architecture mechanism matrix."
#endif


/* POSIX / Windows 兼容层（kernelsrc/sdk/posix）。关掉后 App 只能用
 * 原生 oslib，不能 include <pthread.h> 那一套 */
#ifndef ARKRTOS_USE_POSIX
#define ARKRTOS_USE_POSIX               1
#endif

/* POSIX 层把 malloc/free 映射到自己的堆 */
#ifndef ARKRTOS_POSIX_WRAP_STDLIB
#define ARKRTOS_POSIX_WRAP_STDLIB       0
#endif

/* lwIP TCP/IP 协议栈（components/lwip）+ 其 Ark RTOS 端口（port/）。
 * 打开后内核多出一个周期轮询任务，为 socket / select 兼容面提供回环网卡
 * （127.0.0.1/8，lwIP 2.1.3 内建）。第三方源码本身不带条件编译，本开关
 * 只门控 port/ 那一层：关掉即不编 port，socket 相关 SVC 返回 NOSYS。
 * 真实以太网网卡尚未接入——当前只能验证协议栈与 socket 语义，不能验证收发。
 * 体积不小（源码 2.5MB、静态 RAM 数十 KB），不是每个用户都要，
 * 所以默认关闭，由工程用 -D 显式开。 */
#ifndef ARKRTOS_USE_LWIP
#define ARKRTOS_USE_LWIP                0
#endif

/* 真实以太网网卡（板级驱动 + 一张由真实驱动供包的 lwIP netif）。
 * 打开后 lwIP 除了 127.0.0.1 的回环网卡之外，还多一张真网卡：帧从芯片
 * 进来、从芯片出去（ARP / ICMP / TCP 都走真以太网帧）。
 *
 * 目前只有一种实现：board/<b>/drvnet.c 的 virtio-net over PCI（QEMU
 * loongarch64 virt）。为什么它和 ARKRTOS_USE_LWIP 分开：协议栈是协议栈，
 * 网卡是网卡；关掉这一档时 lwIP 仍是一张回环网卡，一个字节都不变。
 *
 * 依赖**一套协议栈**：lwIP（`ARKRTOS_USE_LWIP=1`）或 ark_tcp
 * （`ARKRTOS_USE_ARK_TCP=1`），二者之一必须打开；两个都不开时下面的一致性
 * 检查会挡住。网卡与协议栈是两件事：这张驱动只认 `arkrtos_net_dev.h`
 * 四条契约，跟哪个栈消费它无关（2026-12-11 起 ark_tcp 也能挂上去）。
 *
 * 诚实边界：这是 QEMU 的虚拟网卡，不是真 PHY。它证明的是内核能驱动一张
 * 真的以太网控制器并把帧收发出去；PHY / MDIO / RMII 那条路仍欠账。 */
#ifndef ARKRTOS_USE_NET_VIRTIO
#define ARKRTOS_USE_NET_VIRTIO          0
#endif

/* ark_tcp 协议栈（components/ark_tcp，从 ark_tcp 仓库复制式同步）。
 *
 * 和 ARKRTOS_USE_LWIP 是并列的两套协议栈，不是一层包一层：ark_tcp 自己
 * 有 netif / pbuf / ARP / IP / TCP，接入点在 components/ark_tcp/
 * arkrtos_arktcp.{h,c}（net 任务 + `net` 命令）与 arkrtcp_glue.c（泵浦）。
 * 两者可以同时开（宿主门禁恰恰要两个档分别跑），但**接了真网卡时不许**：
 * 两个栈各有一个 net 任务去抽同一张卡的 rx 环，帧会被一方抢走，症状是
 * 两边都"偶尔丢包"。这条互斥写在下面的 `#error` 里，唯一的地方。
 *
 * 协议栈源码不带条件编译（第三方本来就没有），本开关门控的是接入层与
 * 组件目录是否参与构建：关档时镜像与开关引入前逐字节相同。
 *
 * 体积：源码 ~2.5MB、静态 RAM 数十 KB（pbuf 池 32x1536 + ram 池 24KB，
 * 都可在编译期用 ARKTCP_CFG_* 覆盖）。不是每个用户都要，默认关闭。 */
#ifndef ARKRTOS_USE_ARK_TCP
#define ARKRTOS_USE_ARK_TCP             0
#endif

/* 网卡开着就必须有协议栈。这里不是"顺手开一个开关"，而是把一条真实的
 * 依赖定死在唯一的地方：驱动的唯一消费者是 netif，单独打开网卡只会在链接
 * 期缺 netif_add / ethernet_input / arktcp_netif_add 一整串符号。反过来不
 * 成立（协议栈可以只有回环网卡），所以只在这一侧强制。
 *
 * 默认给 lwIP（历史行为不变），但**选了 ark_tcp 就不再强抬 lwIP**：那样会
 * 在 main() 里多挂一条 lwIP 服务任务，而 Makefile 只编了 arktcp 那半边，
 * 链接期缺 arkrtos_lwip_start。
 *
 * 为什么必须写在这里而不是让调用方同时给两个 -D：板级配置头是由
 * tools/kconfig/genboard.py 生成的，它对 ARKRTOS_USE_LWIP 用的是
 * #undef + #define 0（生成值必须压过命令行），而 -D 无论排在 -include
 * 前后都会被 gcc 提前处理，所以命令行 root 不掉它。ARKRTOS_USE_NET_VIRTIO
 * 是这一版新加的符号、板级头里没有它，于是它是这条依赖唯一可靠的入口。 */
#if ARKRTOS_USE_NET_VIRTIO && (ARKRTOS_USE_ARK_TCP == 0)
#undef  ARKRTOS_USE_LWIP
#define ARKRTOS_USE_LWIP                1
#endif

/* `net` shell 命令（stat / up）。与 ARKRTOS_USE_ARK_TCP 分开，是为了
 * "有协议栈、没命令"的构建（命令表由应用自己安排）。 */
#ifndef ARKRTOS_ARK_TCP_SHELL
#define ARKRTOS_ARK_TCP_SHELL           0
#endif

/* MDK trace 采集（components/mdk_trace，依赖 DWT/ITM 调试硬件） */
#ifndef ARKRTOS_USE_MDK_TRACE
#define ARKRTOS_USE_MDK_TRACE           1
#endif

/* 调度开销统计（ARKRTOS_USE_SCHED_STAT）的实现住在 arkrtos_trace.c 里，而且
 * 落在同一个 ARKRTOS_USE_MDK_TRACE 门内：计数器与 arkrtos_sched_stat_close()
 * 都在那块 #if 里，连计时的数据源 arkrtos_trace_last_cycles()（DWT CYCCNT，
 * 由 mdk_trace_init() 打开）也在里面。
 * 因此「统计」对「trace」是真依赖，不是可选组合：trace 关掉时统计没有任何
 * 数据源可读。这里派生一个「实际生效」的开关，所有实现与调用点都只看它，
 * 让「关 trace 的板子」照样能编译（features.h 规则 3），而不是链接期报
 * L6218E: Undefined symbol arkrtos_sched_stat_close。
 * 注意：trace 关掉时统计是静默无效的（和 arkrtos_trace_last_cycles 一样），
 * 所以 shell 的 stat 读数只在 ARKRTOS_USE_MDK_TRACE=1 的构建里才有意义。 */
#if (ARKRTOS_USE_SCHED_STAT == 1) && (ARKRTOS_USE_MDK_TRACE == 1)
#define ARKRTOS_SCHED_STAT_ENABLED      1
#else
#define ARKRTOS_SCHED_STAT_ENABLED      0
#endif

/* cm_backtrace 故障回溯（components/cm_backtrace，依赖 DWT/NVIC） */
#ifndef ARKRTOS_USE_CM_BACKTRACE
#define ARKRTOS_USE_CM_BACKTRACE        1
#endif

/* ============================================================
 * 四、可靠性与运维
 * ============================================================ */


/* 镜像数字签名（HMAC-SHA256）：安装时重算镜像的签名并与镜像头里的
 * signature[64] 比对，不一致直接拒绝安装。开这个开关必须提供一把 32 字节
 * 的预共享密钥 ARKRTOS_IMAGE_SIGN_KEY（32 个字节的初始化列表），否则编译期
 * 就报错，而不是等到安装时才发现「没有密钥」。
 * 这是一套**对称**方案：能读到设备里这把密钥的人就能签新镜像，所以它是
 * 「防篡改 + 认来源」，不是完整信任链——设备只持公钥的非对称方案才是，
 * 那不是这里实现的（详见 kernelsrc/include/arkrtos_sign.h）。
 * 默认关：需要密钥，不是每个用户都要。 */
#ifndef ARKRTOS_USE_IMAGE_SIGN
#define ARKRTOS_USE_IMAGE_SIGN          0
#endif
/* 密钥注入通道：32 字节初始化列表放在一个不进仓库的头文件里（.gitignore 忽略
 * *_sign_key_local.h），开关 ARKRTOS_SIGN_KEY_LOCAL=1 时把它包含进来：
 *   -DARKRTOS_USE_IMAGE_SIGN=1 -DARKRTOS_SIGN_KEY_LOCAL=1
 * 头文件里写一行： #define ARKRTOS_IMAGE_SIGN_KEY  { 0x.., ... }
 * 这里用无引号的开关，而不是 -DARKRTOS_SIGN_KEY_HEADER=\"xxx.h\"：Keil 的
 * Define 框里同一个字段放两个带引号的宏时，后面的 ARKRTOS_BOARD_CONFIG 会
 * 传不过去（实测 drvflash.c / arkrtos_port.c 因缺 HAL/CMSIS 头报 39 个
 * uint32_t/SCB 未定义错误）。
 * 不定义 ARKRTOS_SIGN_KEY_LOCAL 时本段完全不参与，默认档零变化。 */
#if defined(ARKRTOS_SIGN_KEY_LOCAL)
#include "arkrtos_sign_key_local.h"
#endif
/* 镜像签名的非对称档（SEC-G10）：设备只持 32 字节公钥，安装期用 Ed25519
 * 验一次签名，因此「能校验镜像的人」不再等于「能签发镜像的人」。
 *
 * 两个开关，必须同时给：
 *   ARKRTOS_USE_IMAGE_SIGN=1          —— 安装期校验这一步照样要开；
 *   ARKRTOS_USE_IMAGE_SIGN_ED25519=1   —— 把后端从 HMAC 换成 Ed25519；
 *   ARKRTOS_USE_ED25519=1             —— 验签原语本体（arkrtos_ed25519.c）。
 * 没有用 Kconfig 的 select 自动带出来，是因为这套生成器只认 depends；把依赖
 * 写成两个 #error，比悄悄按默认档少编一个文件、最后在链接期报未定义符号好读。
 *
 * 三种组合的后果写在这里，免得读代码的人自己推：
 *   - ED25519=1 而 IMAGE_SIGN=0：原语编进来但没人调用，装载器那条路径不变；
 *   - ED25519=1 而 USE_ED25519=0：链接期缺 arkrtos_ed25519_verify ⇒ 这里先 #error；
 *   - ED25519=1 与 EXEC_SIGN=1 同时开：exec/ld 的 tag 是对称 HMAC，这套档位
 *     下没有密钥可用，也没有「设备端签发」的能力 ⇒ 这里先 #error，不给出
 *     一个只在镜像路径生效、exec 路径静默失效的半套配置。
 *
 * 公钥注入通道与密钥同形：ARKRTOS_IMAGE_SIGN_PUBKEY 是 32 字节初始化列表，
 * 通常写在 *.h 里由 -D 引入；不提供公钥就在编译期报错，而不是等到安装时
 * 才发现「没有公钥」。
 * 默认关：关档时此文件不参与任何编译，默认镜像逐字节不变。 */
#ifndef ARKRTOS_USE_IMAGE_SIGN_ED25519
#define ARKRTOS_USE_IMAGE_SIGN_ED25519  0
#endif
#ifndef ARKRTOS_USE_ED25519
#define ARKRTOS_USE_ED25519             0
#endif
#if (ARKRTOS_USE_IMAGE_SIGN_ED25519 == 1) && (ARKRTOS_USE_IMAGE_SIGN != 1)
#error "ARKRTOS_USE_IMAGE_SIGN_ED25519=1 requires ARKRTOS_USE_IMAGE_SIGN=1"
#endif
#if (ARKRTOS_USE_IMAGE_SIGN_ED25519 == 1) && (ARKRTOS_USE_ED25519 != 1)
#error "ARKRTOS_USE_IMAGE_SIGN_ED25519=1 requires ARKRTOS_USE_ED25519=1 (the verifier)"
#endif
#if (ARKRTOS_USE_IMAGE_SIGN_ED25519 == 1) && (ARKRTOS_USE_EXEC_SIGN == 1)
#error "ARKRTOS_USE_EXEC_SIGN is HMAC-only; it cannot be combined with Ed25519 image signatures"
#endif
#if (ARKRTOS_USE_IMAGE_SIGN_ED25519 == 1) && !defined(ARKRTOS_IMAGE_SIGN_PUBKEY)
#error "ARKRTOS_USE_IMAGE_SIGN_ED25519=1 requires ARKRTOS_IMAGE_SIGN_PUBKEY (32 byte initialiser list)"
#endif
#if (ARKRTOS_USE_IMAGE_SIGN_ED25519 == 0) && (ARKRTOS_USE_IMAGE_SIGN == 1) && !defined(ARKRTOS_IMAGE_SIGN_KEY)
#error "ARKRTOS_USE_IMAGE_SIGN=1 requires ARKRTOS_IMAGE_SIGN_KEY (32 byte initialiser list)"
#endif

/* ELF 可执行文件与可下载模块的签名门（ARKRTOS_USE_EXEC_SIGN）。
 * 打开后 `exec` 与 `ld` 只接受「文件末尾追加 32 字节 HMAC tag」的输入，
 * 校验覆盖 tag 之前的全部字节（格式与理由见 kernelsrc/include/arkrtos_sign.h）。
 * 为什么单独一个开关而不是并进 IMAGE_SIGN：IMAGE_SIGN 管的是 App 安装/升级
 * 路径，已经打开它的板子不该因为我们多管了 exec/ld 而行为突变。
 * 默认关；关档时装载器里那几行不参与编译，体积与行为零变化。
 * 它依赖 IMAGE_SIGN（同一把预共享密钥、同一套 SHA-256/HMAC 实现）。 */
#ifndef ARKRTOS_USE_EXEC_SIGN
#define ARKRTOS_USE_EXEC_SIGN           0
#endif
#if (ARKRTOS_USE_EXEC_SIGN == 1) && (ARKRTOS_USE_IMAGE_SIGN != 1)
#error "ARKRTOS_USE_EXEC_SIGN=1 requires ARKRTOS_USE_IMAGE_SIGN=1 (same pre-shared key)"
#endif

/* 认领镜像时的复验（SEC-G09）。
 * 安装期验过签名不等于这份镜像永远是那份：Flash 会坏，池里那一份也可能被
 * 别的路径写。打开后 arkrtos_loader_accept() 不再只信 state 那一个字，而是
 * 把落盘形态反算回标称形态、走与安装期同一个校验入口：
 *   - 有签名档（IMAGE_SIGN=1，HMAC 或 Ed25519 都算）-> 重验签名；
 *   - 没有签名档 -> 退回 CRC 反算（能发现损坏，发现不了伪造）。
 * 代价是每次认领多扫一遍镜像；默认关，关档时那两个函数不参与编译，
 * 认领路径逐字节不变。
 * 为什么单独一个开关：它改变的是**运行期**行为（池里某份镜像可能因此被
 * 判成不可用），不该跟着安装期开关一起悄悄变。 */
#ifndef ARKRTOS_USE_IMAGE_ACCEPT_VERIFY
#define ARKRTOS_USE_IMAGE_ACCEPT_VERIFY 0
#endif

/* 信任根：把「镜像公钥从哪来」钉到板上（SEC-G12）。
 * 签名只能证明「这份镜像由某把私钥签的」，证明不了「那把私钥是该由它签的」。
 * 打开后 arkrtos_trust_boot() 在第一个镜像被认领之前跑一次：
 *   - 公钥来源优先板级 OTP 槽（arkrtos_port_trust_pubkey），退回落编译进来的
 *     ARKRTOS_IMAGE_SIGN_PUBKEY；
 *   - 把公钥摘要写进板级一次性槽（首次开机，TOFU 窗口）；
 *   - 之后每次开机比对摘要，不一致即锁存，认领路径拒绝任何镜像。
 * 只对非对称档有意义：HMAC 档的密钥是秘密，钉它的摘要不解决「密钥从哪来」。
 * 默认关；关档时 arkrtos_trust.c 编成空 TU，init/loader 里那几行不参与编译。
 * 边界见 kernelsrc/include/arkrtos_trust.h 文件头。 */
#ifndef ARKRTOS_USE_TRUST_ROOT
#define ARKRTOS_USE_TRUST_ROOT          0
#endif
#if (ARKRTOS_USE_TRUST_ROOT == 1) && (ARKRTOS_USE_IMAGE_SIGN_ED25519 != 1)
#error "ARKRTOS_USE_TRUST_ROOT=1 requires ARKRTOS_USE_IMAGE_SIGN_ED25519=1 (pin the public key, not a secret)"
#endif


/* 设备身份（SEC-G13）：把「这台设备是谁」变成一个可验证的短 ID + 挑战-应答。
 * 公开 ID = SHA256("ark-devid-v1" || uid) 的前 ARKRTOS_DEVICE_ID_LEN 字节，
 * 只用于命名与对账，本身不证明任何事；证明靠
 *   HMAC-SHA256(secret, "ark-devid-proof-v1" || challenge)。
 * uid 与 secret 都来自板级钩子（arkrtos_port_devid_uid/_secret），
 * 只有 OTP 来源才算可信身份；缺密钥时失败关闭（prove 返回 ERR_NOKEY，
 * 绝不返回全零 MAC）。默认关；关档时 arkrtos_devid.c 编成空 TU。
 * 边界（产线烧写、轮换、撤销）见 kernelsrc/include/arkrtos_devid.h 文件头。 */
#ifndef ARKRTOS_USE_DEVICE_ID
#define ARKRTOS_USE_DEVICE_ID           0
#endif
#ifndef ARKRTOS_DEVICE_ID_LEN
#define ARKRTOS_DEVICE_ID_LEN           16
#endif
#if (ARKRTOS_DEVICE_ID_LEN < 8) || (ARKRTOS_DEVICE_ID_LEN > 32)
#error "ARKRTOS_DEVICE_ID_LEN must be 8..32"
#endif

/* GDB 远程串行协议（RSP）目标侧代理（arkrtos_gdbstub.c）。
 * 只做只读勘验：m/M/X 读写内存、p/P/g/G 读写寄存器、qRcmd 监视命令；
 * 不做 c/s/vCont（没有可接管的执行流）与 Z0/z0（断点）。不支持的包回空包，
 * 绝不编 OK。无认证，只应挂在调试口上。默认关；关档时编成空 TU。
 * 边界见 kernelsrc/include/arkrtos_gdbstub.h 文件头。 */
#ifndef ARKRTOS_USE_GDBSTUB
#define ARKRTOS_USE_GDBSTUB             0
#endif

/* 跨复位崩溃日记（arkrtos_crash.c）：落在共享内存尾部的 .noinit 区 */
#ifndef ARKRTOS_USE_CRASH_LOG
#define ARKRTOS_USE_CRASH_LOG           1
#endif

/* App 崩溃时的硬件安全态（"遗言"）机制（arkrtos_hwsafe.c）。
 * 驱动可为某个设备注册一个"中和"回调，声明"它的所有者死掉时把它带回安全态"
 * （例如把电机 PWM 停掉、把继电器断开）；内核在设备被打开时按任务记一条所有权
 * 台账，任务死亡（自退、被杀、故障恢复）时由内核——而不是崩溃的 App——执行该回调。
 * 默认关：关掉时设备 open/close 与任务终止的路径与本机制引入前完全一致，
 * 体积与行为零变化。见 docs/App崩溃硬件安全与遗言机制.md。 */
#ifndef ARKRTOS_HW_SAFE
#define ARKRTOS_HW_SAFE                 0
#endif

/* 小程序「优雅退出」是否算计划内交接（无缝升级）。
 * 1（默认）= 小程序主任务正常 return 时，硬件安全态机制只摘台账、不驱动硬件——
 *            接手的新版本马上会重新 open 同一台设备，此刻把它打到安全态是抖动而非安全。
 * 0        = 与非小程序一致，正常退出也执行遗言/回调（硬件立刻回安全态）。
 * 只作用于『小程序主任务正常退出』这一条路径；崩溃 / 被强杀 / 故障恢复一律走完整中和。
 * 仅在 ARKRTOS_USE_MINIAPP=1 时有意义。见 docs/App崩溃硬件安全与遗言机制.md。 */
#ifndef ARKRTOS_MINI_EXIT_IS_HANDOVER
#define ARKRTOS_MINI_EXIT_IS_HANDOVER   1
#endif

/* 软总线（components/ark_softbus）：跨设备的事件/远程调用/数据平面总线。
 * 组件本体是 ark_softbus 源仓库的同步副本（tools/sync_ark_softbus.py），
 * 内核这一层只接板级三钩子 + 一条板内 loopback 链路 + 控制台命令 `bus`，
 * 见 kernelsrc/src/arkrtos_softbus.c 与 docs/软总线接入.md。
 * 默认关：关掉时不含任何总线代码，体积与行为零变化。
 * 打开时必须同时在工程侧给出 MCU 档 -DARK_BUS_* （清单与闸门见
 * kernelsrc/include/arkrtos_softbus.h 顶部），否则编译期 #error 而不是
 * 悄悄按默认档多占几 KB RAM。 */
#ifndef ARKRTOS_USE_SOFTBUS
#define ARKRTOS_USE_SOFTBUS             0
#endif

/* 心跳合同与看门狗监督（arkrtos_guard.c）。需要板级 ARKRTOS_WDG_ENABLE 才真咬人 */
#ifndef ARKRTOS_USE_KERNEL_GUARD
#define ARKRTOS_USE_KERNEL_GUARD        1
#endif

/* 结构自检（arkrtos_audit.c）：分区表 / 槽位 / 镜像头的一致性检查与审计记录。
 * 关掉后加载器仍会做最低限度的合法性判断，只是不再逐项记账 */
#ifndef ARKRTOS_USE_AUDIT
#define ARKRTOS_USE_AUDIT               1
#endif

/* 持久审计日志（arkrtos_audit_log.c，SEC-G05）：把「卷挂上了、镜像装上/被拒、
 * 镜像起了/退了、控制台口令错/被锁、App 配额被拒」按发生顺序写进卷上的定长
 * 记录环（32 字节头 + N 条 32 字节记录），复位后仍能读回来。
 * 默认关：关掉时该文件编成空目标（零符号），命令表与体积逐字节不变。
 * 依赖文件系统与已挂载的卷；路径是编译期常量，不接受运行期拼接。 */
#ifndef ARKRTOS_USE_AUDIT_LOG
#define ARKRTOS_USE_AUDIT_LOG           0
#endif

/* 环深（记录条数）。卷上占用 = 32 + N*32 字节（默认 64 条 = 2080 B）。
 * 环满后最旧的一条被覆盖：先覆盖、后记账，wrapped 置 1 而不是悄悄丢。 */
#ifndef ARKRTOS_AUDIT_LOG_RECORDS
#define ARKRTOS_AUDIT_LOG_RECORDS       64
#endif

/* 审计日志文件在卷上的绝对路径（ASCII，编译期常量）。 */
#ifndef ARKRTOS_AUDIT_LOG_PATH
#define ARKRTOS_AUDIT_LOG_PATH          "/audit.bin"
#endif

/* 回滚白名单（arkrtos_rollback.c，SEC-G11）：给「版本不许降」这条安装规则开
 * 一个显式、有界、留痕的例外——操作员指定一个已经装在池里的旧版本，安装路径
 * 才允许它把当前版本降回去。
 * 默认关：关掉时该文件编成空目标（零符号），装载器的放行钩子也不参与编译。
 * 条目只在 RAM：复位即失效是这套机制的安全前提，不是缺陷——持久条目等于
 * 一张永久的降级通行证。 */
#ifndef ARKRTOS_USE_ROLLBACK
#define ARKRTOS_USE_ROLLBACK            0
#endif

/* 白名单条目数（不同 (id, version, 内容) 的组合各占一条）。 */
#ifndef ARKRTOS_ROLLBACK_ENTRIES
#define ARKRTOS_ROLLBACK_ENTRIES        2
#endif

/* 每条默认授权几次放行（0 传给 arm 表示用这个值）。按「放行」消耗：
 * 装失败不退，方向是失败关闭。 */
#ifndef ARKRTOS_ROLLBACK_USES
#define ARKRTOS_ROLLBACK_USES           1
#endif

/* 开机与运行期自检（arkrtos_selftest.c，SEC-G14）：四类诊断 —— RAM 专用窗口的五种图案、CPU 的已知答案向量、只读镜像区间的 crc32 基线、OS 节拍与板级第二路计数器的交叉校验。
 * 默认关：关掉时该文件编成空目标（零符号），开机路径与 shell 命令表逐字节不变。开档也不会改变启动结果——诊断的职责是留下证据，要不要停机是产品策略。
 * 板级不实现钩子时对应项报 SKIP 而不是 PASS：在 IEC 61508 里「没测」与「测了通过」是两件事。
 */
#ifndef ARKRTOS_USE_SELFTEST
#define ARKRTOS_USE_SELFTEST            0
#endif

/* RAM 自检窗口大小（字节）。这块内存是本模块私有的 .bss，除自检外无人使用 ——
 * 运行期往别人的内存里写图案等于把诊断变成故障注入，所以有专用窗口这件事本身
 * 就是边界：整片 RAM 扫描只能在启动早期、还没人用内存时做，不在这里。
 */
#ifndef ARKRTOS_SELFTEST_RAM_BYTES
#define ARKRTOS_SELFTEST_RAM_BYTES      512
#endif

/* 时钟交叉校验的漂移容差（ppm）。判的是「两路读数还在同一个速率上」，
 * 不是晶振精度：节拍按整拍计，所以巡检间隔越短，量化抖动越大
 * （1 拍量化 / N 拍间隔 = 1e6/N ppm），间隔至少要有一百拍以上。
 */
#ifndef ARKRTOS_SELFTEST_CLOCK_PPM
#define ARKRTOS_SELFTEST_CLOCK_PPM      5000
#endif

/* 运行期巡检周期（毫秒）。0 = 不起定时器，只在开机和 shell 命令里跑。
 * 非零时开机建一个周期定时器跑 RAM / 只读区间 / 时钟三项（CPU 不重复跑）。
 */
#ifndef ARKRTOS_SELFTEST_PATROL_MS
#define ARKRTOS_SELFTEST_PATROL_MS      0
#endif

/* 故障注入与篡改监视（arkrtos_fi.c，SEC-G16 中软件能触到的那一半）：
 * 三个定点注入（内存池分配失败 / 线程创建失败 / 这一次节拍不前进）各自带
 * 预算、用满自动撤防；另有一段 crc32 基线监视（最多四段），发现「登记之后
 * 被改过」。默认关：关档编成空 TU，三个 hook 站点整段不参与编译。
 *
 * 边界：注入的是内核的「决定」，不是内存里的位翻转 —— 位翻转、电压/时钟
 * 毛刺属于硬件故障注入，本模块不声称覆盖；监视也发现不了「登记那一刻就已
 * 经被伪造」的内容，那需要签名链（SEC-G12/SEC-G09）。
 */
#ifndef ARKRTOS_USE_FAULT_INJECT
#define ARKRTOS_USE_FAULT_INJECT        0
#endif

/* C++ 运行期（arkrtos_cpp.c）：让「用 C++ 写应用」在不开异常、不开 RTTI 的
 * 前提下能真跑起来，补齐编译器要而内核一直没有的那几个符号。默认关：关档
 * 编成空 TU（nm 查不到已定义全局符号），链接与行为逐字节不变。
 *
 * 关的是「运行时符号」，不是「头文件」：公共头的 extern "C" 包裹是无条件的
 * （C 编译器看不到 __cplusplus，那几行对 C 构建零影响），所以任何工程都能
 * 用 C++ 编它的 TU；要真正 new / 全局对象构造，才需要打开这个开关。
 */
#ifndef ARKRTOS_USE_CPP
#define ARKRTOS_USE_CPP                 0
#endif

/* C++ 堆（字节）。0 = 不提供 operator new/delete（只给 __cxa_* 与 atexit），
 * >0 时在 .bss 里开一块静态 arena，首次适配 + 相邻空闲块合并。
 * 这是**静态**堆：不向内核内存池要内存，大小在链接期定死 —— 航空级要求
 * 「内存用多少在构建时就说得清」，运行期按需增长的内存是故障源。
 */
#ifndef ARKRTOS_CPP_HEAP_BYTES
#define ARKRTOS_CPP_HEAP_BYTES          0
#endif

/* __cxa_atexit 登记表容量（条）。0 = 不提供 __cxa_atexit（静态对象析构不登记）。
 * 每条 8 字节（函数指针 + 参数）。
 */
#ifndef ARKRTOS_CPP_ATEXIT_MAX
#define ARKRTOS_CPP_ATEXIT_MAX          16
#endif

/* 板端单元测试框架（arkrtos_utest.c）：用例自动注册 + 断言记账 + 汇总，
 * 对齐 RT-Thread utest / Zephyr ztest 的形态。关掉后框架与 shell 的 utest 命令都不参与编译，
 * 体积与行为零变化。自动注册需要构造函数支持（armclang/GCC）。 */
#ifndef ARKRTOS_USE_UTEST
#define ARKRTOS_USE_UTEST               1
#endif

/* Text editor component (kernelsrc/components/arkvim): the upstream arkvim
 * modal editor wired to the kernel VFS, plus the shell "vim" command.  Off by
 * default, and while it is 0 the sources are not compiled at all and the
 * command table is byte-for-byte what it was: the component cannot change
 * size or behaviour until somebody asks for it. */
#ifndef ARKRTOS_USE_ARKVIM
#define ARKRTOS_USE_ARKVIM              0
#endif

/* C compiler component (kernelsrc/components/arkc): arkc self-hosted on the
 * target, wired to the kernel VFS, plus the shell "cc" command.  Off by
 * default for the same reason as the editor: at 0 the sources are not
 * compiled and the command table does not change by a byte.  arkc needs
 * about 210 KB of RAM for its static arena/buffers, which the linker
 * script places in the NOLOAD .ark_buf section. */
#ifndef ARKRTOS_USE_ARKC
#define ARKRTOS_USE_ARKC                0
#endif

/* ark make component (kernelsrc/components/arkmake): a small project-file
 * builder that turns several .c files into one runnable image through the
 * same four-pass packer as "cc --pack".  Off by default like every other
 * component: at 0 the sources are not compiled and the command table is
 * byte-for-byte what it was. */
#ifndef ARKRTOS_USE_ARKMAKE
#define ARKRTOS_USE_ARKMAKE            0
#endif

/* External SDRAM on FMC SDRAM Bank1.  Off by default: at 0 no FMC register is
 * touched, nothing maps 0xC0000000 and the image is what it was.  The H743
 * board sets it to 1; the geometry and the two SDRAM partitions (.ark_buf for
 * the compiler arena, .extram for the ramfs file buffers) live in that board's
 * partition header, not here. */
#ifndef ARKRTOS_USE_SDRAM
#define ARKRTOS_USE_SDRAM               0
#endif
#ifndef ARKRTOS_SHELL_BOARD_CMDS
#define ARKRTOS_SHELL_BOARD_CMDS        0
#endif

/* 外置 QSPI NOR（W25Q64，8 MiB）：编入 board/<芯片>/drvqspi.c，注册块设备
 * `nor0`（bring-up 读 JEDEC ID，读到 0xEF4017 才算设备在），并带 `nor` 取证命令。
 * 默认 0：本文件不进编译、不碰 QUADSPI 时钟与引脚、不注册 nor0、命令表逐字节不变。
 * 读/写/擦走位敲（见该文件顶部：QUADSPI 的带地址命令在这块板上会时好时坏，
 * 失败后还会把外设留在 FIFO 有残留的状态）；QUADSPI 只留作取证入口。
 * 文件系统不是它的职责：卷由上层 arkrtos_fs 挂到 nor0 上（分区头 ARKRTOS_FS_*）。 */
#ifndef ARKRTOS_USE_QSPI
#define ARKRTOS_USE_QSPI                0
#endif

/* 开机就把 NOR 卷挂到 /mnt/nor（相当于板上的 fstab）。
 *
 * 为什么要它：工程文件放在 NOR 上，`cd /mnt/nor && make` 才是「Linux 体验」；
 * 每次上电先敲 `fs mount` + `mount /mnt/nor` 两条命令不是。
 *
 * 默认 0：不挂载、不打印、不碰 littlefs 与 VFS 的挂载路径——控制台的第一屏
 * 与命令表逐字节不变。板级构建把它跟 USE_QSPI 绑在一起（有 NOR 才有卷）。
 * 依赖：USE_QSPI=1（块设备 nor0）、USE_FS=1、USE_VFS=1、USE_VFS_LFS=1。 */
#ifndef ARKRTOS_AUTOMOUNT_NOR
#define ARKRTOS_AUTOMOUNT_NOR           0
#endif

/* 挂到哪里。写成一个宏是因为「板上有几个卷、各挂在哪」是布局问题，
 * 不该埋在代码里；改挂载点只改这里。 */
#ifndef ARKRTOS_AUTOMOUNT_NOR_POINT
#define ARKRTOS_AUTOMOUNT_NOR_POINT     "/mnt/nor"
#endif

/* On-board app runner: `app run <path>` takes a bare arkc-produced executable
 * out of the file system, drops it into the fixed window declared by the board
 * partition header (ARKRTOS_APPRUN_*) and starts it as an unprivileged task.
 * No image header, no relocation - the program is linked for that window.
 * Off by default: at 0 the source file compiles to nothing and the command
 * table is byte-for-byte what it was.  Needs the VFS to read the file. */
#ifndef ARKRTOS_USE_APPRUN
#define ARKRTOS_USE_APPRUN              0
#endif

/* 阶段 3c：产物烧回**片内 Flash** 并由内核引导器跳转执行。
 * `app flash write <path>` 把 /tmp 里的裸文件擦进 Flash 应用区
 * （分区头的 ARKRTOS_FLASHAPP_*），`app flash run` 校验向量表后起任务
 * 从 Flash 直接取指，`app flash info / erase` 查与擦。
 * 与 app run 的差别只有「代码从哪来」：那边从文件读进 RAM 窗口，这边代码
 * 本来就在 Flash 里；两块路径共用同一段数据窗口，所以同一个时刻只跑一个。
 * 默认 0：关掉时源文件编成空、命令表与镜像逐字节不变。需要 VFS 读文件
 * （写入那一步）与 APPRUN 的数据窗口（执行那一步）。 */
#ifndef ARKRTOS_USE_FLASHAPP
#define ARKRTOS_USE_FLASHAPP            0
#endif


/* ============================================================
 * 五、依赖校验
 * @brief 关错了开关要在这里报出来，而不是等到链接期一个 undefined symbol
 * ============================================================ */

#if ARKRTOS_USE_FS && !ARKRTOS_USE_BLK
#error "ARKRTOS_USE_FS=1 requires ARKRTOS_USE_BLK=1 (file system sits on the block layer)"
#endif

#if ARKRTOS_USE_MINIAPP && !ARKRTOS_USE_FS
#error "ARKRTOS_USE_MINIAPP=1 requires ARKRTOS_USE_FS=1 (a MiniApp is loaded from the file system)"
#endif

#if ARKRTOS_AUTOMOUNT_NOR && (!ARKRTOS_USE_QSPI || !ARKRTOS_USE_FS || !ARKRTOS_USE_VFS)
#error "ARKRTOS_AUTOMOUNT_NOR=1 requires ARKRTOS_USE_QSPI=1 (blk dev nor0), ARKRTOS_USE_FS=1 and ARKRTOS_USE_VFS=1"
#endif

#if ARKRTOS_AUTOMOUNT_NOR && !ARKRTOS_USE_VFS_LFS
#error "ARKRTOS_AUTOMOUNT_NOR=1 requires ARKRTOS_USE_VFS_LFS=1 (the littlefs -> ark_vfs bridge is what mounts a volume)"
#endif

#if ARKRTOS_MINI_READ_VFS && !ARKRTOS_USE_VFS
#error "ARKRTOS_MINI_READ_VFS=1 requires ARKRTOS_USE_VFS=1 (the image is read through the VFS namespace)"
#endif

#if ARKRTOS_USE_APPRUN && !ARKRTOS_USE_VFS
#error "ARKRTOS_USE_APPRUN=1 requires ARKRTOS_USE_VFS=1 (the program is read from the file system)"
#endif

#if ARKRTOS_USE_FLASHAPP && !ARKRTOS_USE_APPRUN
#error "ARKRTOS_USE_FLASHAPP=1 requires ARKRTOS_USE_APPRUN=1 (the data/stack window is the app-run window)"
#endif

#if ARKRTOS_USE_FLASHAPP && !ARKRTOS_USE_VFS
#error "ARKRTOS_USE_FLASHAPP=1 requires ARKRTOS_USE_VFS=1 (the image is read from the file system)"
#endif

/* 并发数要么是 1（退化成原来的单实例），要么必须落在共享表数组的容量内：
 * 开成 0 会让「一个小程序都跑不了」看起来像装载失败，开超了则会让记账
 * 写到数组外。两个都在编译期挡住。 */
#if ARKRTOS_USE_MINIAPP && ((ARKRTOS_MINI_MAX < 1u) || (ARKRTOS_MINI_MAX > 4u))
#error "ARKRTOS_MINI_MAX must be 1..4 (= ARKRTOS_MINI_ARRAY_MAX, the shared table array length)"
#endif

#if ARKRTOS_USE_VFS && !ARKRTOS_USE_BLK
#error "ARKRTOS_USE_VFS=1 requires ARKRTOS_USE_BLK=1 (the port wraps an arkrtos_blk window as the ark_vfs backend)"
#endif

#if ARKRTOS_USE_VFS_LFS && !ARKRTOS_USE_VFS
#error "ARKRTOS_USE_VFS_LFS=1 requires ARKRTOS_USE_VFS=1 (the bridge plugs into the VFS namespace)"
#endif

#if ARKRTOS_USE_VFS_LFS && !ARKRTOS_USE_FS
#error "ARKRTOS_USE_VFS_LFS=1 requires ARKRTOS_USE_FS=1 (the bridge drives the arkrtos_fs volume)"
#endif

#if ARKRTOS_USE_PROCFS && !ARKRTOS_USE_VFS
#error "ARKRTOS_USE_PROCFS=1 requires ARKRTOS_USE_VFS=1 (/proc is a mount inside the VFS namespace)"
#endif

#if ARKRTOS_USE_ARKVIM && !ARKRTOS_USE_VFS
#error "ARKRTOS_USE_ARKVIM=1 requires ARKRTOS_USE_VFS=1 (the editor opens files through the VFS namespace)"
#endif

#if ARKRTOS_USE_ARKC && !ARKRTOS_USE_VFS
#error "ARKRTOS_USE_ARKC=1 requires ARKRTOS_USE_VFS=1 (the compiler reads sources and writes output through the VFS namespace)"
#endif

/* ark make 没有自己的打包器：它调的是 arkc 的 cc_pack。两条分开的打包路
 * 迟早在板上打出不一样的镜像，而且只有一条被跑过，所以这里把依赖写成
 * 编译期错误，而不是运行期的一句"失败了"。 */
#if ARKRTOS_USE_ARKMAKE && !ARKRTOS_USE_APPPACK
#error "ARKRTOS_USE_ARKMAKE=1 requires ARKRTOS_USE_APPPACK=1 (make builds through the same four-pass packer as cc --pack)"
#endif

#if ARKRTOS_USE_ARKMAKE && !ARKRTOS_USE_ARKC
#error "ARKRTOS_USE_ARKMAKE=1 requires ARKRTOS_USE_ARKC=1 (the pack entry point lives in the compiler component)"
#endif

/* lwIP 端口层建在消息队列上（sys_arch.c 的邮箱就是 arkrtos_mq），
 * 关掉 ARKRTOS_USE_MQ 会让它到链接期才炸；这里先挡住。 */
#if ARKRTOS_USE_LWIP && !ARKRTOS_USE_MQ
#error "ARKRTOS_USE_LWIP=1 requires ARKRTOS_USE_MQ=1 (sys_arch.c maps lwIP mailboxes onto arkrtos_mq)"
#endif

/* 网卡驱动只认 `arkrtos_net_dev.h`，但没有协议栈就没有 netif 可接：单独
 * 打开会在链接期缺 netif_add / arktcp_netif_add 一群符号。两套栈任选一套。 */
#if ARKRTOS_USE_NET_VIRTIO && !ARKRTOS_USE_LWIP && !ARKRTOS_USE_ARK_TCP
#error "ARKRTOS_USE_NET_VIRTIO=1 requires a stack: ARKRTOS_USE_LWIP=1 or ARKRTOS_USE_ARK_TCP=1 (the driver only feeds a netif)"
#endif

/* 两栈同板互斥（仅当接了真网卡）：两个 net 任务各抽一次同一条 rx 环，帧会
 * 被一方抢走。没有网卡时两套栈各自只走回环，不算冲突，所以只在有网卡时挡。
 * 宿主门禁要的就是"两个档分别跑"，不冲突。—— 见 docs/ark_tcp协议栈接入.md §1。 */
#if ARKRTOS_USE_NET_VIRTIO && ARKRTOS_USE_LWIP && ARKRTOS_USE_ARK_TCP
#error "ARKRTOS_USE_LWIP=1 and ARKRTOS_USE_ARK_TCP=1 must not share one NIC (ARKRTOS_USE_NET_VIRTIO=1): two net tasks would drain the same rx ring. Pick one stack per board."
#endif

/* ---- 程序静态加密（.svcm / .arkvm 的信封格式）------------------------
 *
 * 打开后，MiniApp 与 ark_vm 的装载路径先把文件当信封打开；加密镜像在装载
 * 期原地解密进 RAM，用完即弃，文件系统里始终是密文。关闭时整段不编译，
 * 两条装载路径逐字回到原实现（零变化）。格式与威胁模型见
 * docs/程序加密存储与内存解密.md。 */

#ifndef ARKRTOS_USE_CRYPTO
#define ARKRTOS_USE_CRYPTO              0
#endif

/* 密钥槽数（1..8）。每个槽 32 B，放在 .bss。 */
#ifndef ARKRTOS_CRYPTO_KEY_SLOTS
#define ARKRTOS_CRYPTO_KEY_SLOTS        4
#endif

/* 1 = 拒绝明文镜像（没信封就当读失败）。默认 0：打开开关不连累老镜像。 */
#ifndef ARKRTOS_CRYPTO_REQUIRE_ENC
#define ARKRTOS_CRYPTO_REQUIRE_ENC      0
#endif

/* 1 = 允许运行时 `crypto key add` 注入密钥。默认 0：串口是明文，密钥别从
 * 串口进来；板上用 ARKRTOS_CRYPTO_DEFAULT_KEY_HEX 编进固件。 */
#ifndef ARKRTOS_CRYPTO_ALLOW_SHELL_KEY
#define ARKRTOS_CRYPTO_ALLOW_SHELL_KEY  0
#endif

/* `crypto` shell 命令是否注册（前提是 ARKRTOS_USE_CRYPTO=1 且 shell 开着）*/
#ifndef ARKRTOS_CRYPTO_SHELL
#define ARKRTOS_CRYPTO_SHELL            1
#endif

/* 默认密钥槽号（init 时把 DEFAULT_KEY_HEX 解析进这个槽）。 */
#ifndef ARKRTOS_CRYPTO_DEFAULT_KEY_ID
#define ARKRTOS_CRYPTO_DEFAULT_KEY_ID   0
#endif

#if (ARKRTOS_CRYPTO_KEY_SLOTS < 1) || (ARKRTOS_CRYPTO_KEY_SLOTS > 8)
#error "ARKRTOS_CRYPTO_KEY_SLOTS must be in 1..8"
#endif
#if (ARKRTOS_CRYPTO_DEFAULT_KEY_ID < 0) || (ARKRTOS_CRYPTO_DEFAULT_KEY_ID >= ARKRTOS_CRYPTO_KEY_SLOTS)
#error "ARKRTOS_CRYPTO_DEFAULT_KEY_ID must be a valid slot index (< ARKRTOS_CRYPTO_KEY_SLOTS)"
#endif
#if ARKRTOS_USE_CRYPTO && !ARKRTOS_USE_VFS
#error "ARKRTOS_USE_CRYPTO=1 requires ARKRTOS_USE_VFS=1 (encrypted images are read through the VFS namespace)"
#endif

#endif /* __ARKRTOS_FEATURES_H__ */
