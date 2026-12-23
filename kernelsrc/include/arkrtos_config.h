/**
* @brief Ark RTOS 内核集中配置文件
* @details 借鉴 RT-Thread 的 rtconfig.h 思路，把内核所有可裁剪、可调参数集中在此管理。
*          板级配置可通过 ARKRTOS_BOARD_CONFIG 宏指向的头文件覆盖这里的默认值。
*          覆盖规则：本文件里**所有可裁剪开关与可调参数**都必须用 #ifndef 包住，
*          否则板级配置重定义时会报宏重定义，等于覆盖不了；
*          由这些参数派生出来的宏（如 ARKRTOS_MS_TO_TICK）不包，它不是配置项。
* @note 本文件不包含任何芯片相关头文件，也不直接操作任何硬件寄存器。
*/

#ifndef __ARKRTOS_CONFIG_H__
#define __ARKRTOS_CONFIG_H__

/* ============================================================
 * 板级配置优先加载
 * @brief 板级配置可覆盖 ARKRTOS_CPU_ARCH / ARKRTOS_ARCH_CORE、主频、
 *        内存地址等参数，因此必须在架构派生与默认值之前加载。
 *        通过编译选项 -DARKRTOS_BOARD_CONFIG=<chip_header.h> 指定。
 * ============================================================ */
#ifdef ARKRTOS_BOARD_CONFIG
#include ARKRTOS_BOARD_CONFIG
#endif

/* ============================================================
 * Partition / capacity policy: single source of truth
 * @brief Task table size and slot counts live in
 *        config/arkrtos_partition.h together with the Flash/RAM layout,
 *        so a capacity change can never disagree with the layout.
 *        Do not define ARKRTOS_TASK_MAX_NUM here anymore.
 * ============================================================ */
#include "arkrtos_partition.h"




#ifndef ARKRTOS_STACK_FILL_PATTERN
#define ARKRTOS_STACK_FILL_PATTERN  (0xcdcdcdcd)
#endif

#include "arkrtos_arch.h"

/* ============================================================
 * 功能选配表（feature gates）
 * @brief 所有"这次构建要哪些功能"的 ARKRTOS_USE_* 开关都集中在
 *        arkrtos_features.h；本文件只保留能力兜底（FPU/MPU/PRIV）
 *        与数值参数。板级覆盖已经在上面 ARKRTOS_BOARD_CONFIG 里发生，
 *        所以 features.h 里的 #ifndef 默认值可以被板级改写。
 * ============================================================ */
#include "arkrtos_features.h"

/* ============================================================
 * CPU 架构选择（架构抽象层）
 * @brief 架构族 / 具体核心 / 能力宏统一由 arkrtos_arch.h 提供，
 *        本文件只负责据此派生内核功能开关的默认值。
 *        选择方式（二选一，板级配置或编译选项均可）：
 *          1) ARKRTOS_ARCH_CORE = ARKRTOS_CPU_CORE_xxx（推荐，支持 ARM/RISC-V/LoongArch）
 *          2) ARKRTOS_CPU_ARCH  = 0/1/2（兼容旧工程，仅 Cortex-M3/M4/M7）
 *        新架构实现放在 kernelsrc/port/<族>/<核心>/，详见 port/README.md
 * ============================================================ */

/* ============================================================
 * FPU 浮点单元使能
 * @brief 是否启用浮点单元，影响上下文切换时是否保存浮点寄存器。
 *        需与目标 CPU 实际硬件一致；M4F/M7 有 FPU，M3 无 FPU。
 * ============================================================ */
#ifndef ARKRTOS_USE_FPU
#define ARKRTOS_USE_FPU             ARKRTOS_ARCH_HAS_FPU
#endif

/* ============================================================
 * LoongArch LSX 向量寄存器上下文（U-19）
 * @brief 打开后 trap 帧在 FPR 区之后再追加 32 个 128 位向量寄存器
 *        （$vr0..$vr31，528 + 16*i -> $vr{i}，共 512 字节，帧长
 *        528 -> 1040），并在启动时置 EUEN.SXE = 1。默认 0：帧长、
 *        镜像与行为与打开前逐字节相同。
 *        只在 LoongArch 上有意义（其它架构没有任何指令读这个宏）。
 *        LASX（$xr0..$xr31）由 ARKRTOS_USE_LASX 单独控制，默认 0：
 *        关档下不置 EUEN.ASXE，用到 LASX 的代码落 Ecode=13 INE 这个显式
 *        故障（不是跨任务静默算错）。
 *        依赖 ARKRTOS_USE_FPU=1（向量区挂在 FPR 区之后）。
 * ============================================================ */
#ifndef ARKRTOS_USE_LSX
#define ARKRTOS_USE_LSX             0
#endif

#if (ARKRTOS_USE_LSX == 1) && (ARKRTOS_USE_FPU == 0)
/* 向量区挂在 FPR 区之后，且 EUEN 是同一张 CSR：没有 FPU 就没有地方放
 * 512 字节向量区，静默降级会变成「开了 SXE 却不保存」的跨任务算错。 */
#error "ARKRTOS_USE_LSX=1 需要 ARKRTOS_USE_FPU=1（向量区挂在 FPR 区之后）"
#endif

/* ============================================================
 * LoongArch LASX 向量寄存器上下文（256 位）
 * @brief 打开后 trap 帧在 LSX 区之后再追加 32 个 256 位向量寄存器
 *        （$xr0..$xr31，槽区落在 1040..2079，起点按 32 字节对齐取 1040
 *        或 1056，共 1024 字节；帧长 1040 -> 2080），并在启动时置
 *        EUEN.ASXE = 1（bit2）。默认 0：关档下帧长、镜像与行为与打开前
 *        逐字节相同，且 ASXE 保持 0，真实 LASX 指令落 Ecode=13 INE。
 *        依赖 ARKRTOS_USE_LSX=1（LASX 区挂在 LSX 区之后，帧布局同一条链；
 *        没有 LSX 区就没有「LSX 档帧长 1040」这个基准）。
 * ============================================================ */
#ifndef ARKRTOS_USE_LASX
#define ARKRTOS_USE_LASX            0
#endif

#if (ARKRTOS_USE_LASX == 1) && (ARKRTOS_USE_LSX == 0)
#error "ARKRTOS_USE_LASX=1 需要 ARKRTOS_USE_LSX=1（LASX 区挂在 LSX 区之后）"
#endif

/* ============================================================
 * MPU 内存保护单元使能
 * @brief 是否启用 MPU，实现任务间 ROM/RAM 空间隔离。
 *        需与目标 CPU 实际硬件一致；启用后每次切换会重配 MPU 区域。
 * ============================================================ */
#ifndef ARKRTOS_USE_MPU
#define ARKRTOS_USE_MPU             ARKRTOS_ARCH_HAS_MPU
#endif

/* ============================================================
 * 特权级分离使能
 * @note 依赖 MPU；未启用 MPU 时特权分离无意义，自动关闭。
 * ============================================================ */
#ifndef ARKRTOS_USE_PRIV
#if (ARKRTOS_USE_MPU == 1)
#define ARKRTOS_USE_PRIV            1
#else
#define ARKRTOS_USE_PRIV            0
#endif
#endif

/* ============================================================
 * 隔离后端一致性守卫
 * @details 两个后端只能选一个：窗口（USE_MPU）或页表（USE_PAGING）。
 *          这里不做自动降级：任何矛盾配置都在编译期报错，避免出现
 *          「说是分页保护、实际连 MPU 都没开」的假安全。
 * ============================================================ */
#if (ARKRTOS_USE_PAGING == 1)
#if (ARKRTOS_ARCH_HAS_PAGING_HW != 1)
#error "ARKRTOS_USE_PAGING=1 但本核心没有页表/TLB（见 arkrtos_arch.h 的 HAS_PAGING_HW）"
#endif
#if (ARKRTOS_USE_MPU == 1)
#error "ARKRTOS_USE_PAGING=1 与 ARKRTOS_USE_MPU=1 互斥：同一时刻只能有一个隔离后端"
#endif
#if (ARKRTOS_USE_PRIV != 1)
#error "ARKRTOS_USE_PAGING=1 需要 ARKRTOS_USE_PRIV=1：页表隔离靠特权级（PLV/U 态）落地"
#endif
#endif

/* ============================================================
 * MPU peripheral windows (only used when ARKRTOS_USE_MPU == 1)
 * @details Unprivileged tasks may reach peripheral registers only through
 *          these two windows. 0 = window disabled by default; the real
 *          ranges are chip characteristics and come from the board config,
 *          the kernel does not know any peripheral address.
 *          ARKRTOS_MPU_PERIPH_RW: 1 = unprivileged read/write, 0 = readonly.
 * ============================================================ */
#ifndef ARKRTOS_MPU_PERIPH_BASE
#define ARKRTOS_MPU_PERIPH_BASE     (0u)
#endif
#ifndef ARKRTOS_MPU_PERIPH_SIZE
#define ARKRTOS_MPU_PERIPH_SIZE     (0u)
#endif
#ifndef ARKRTOS_MPU_PERIPH2_BASE
#define ARKRTOS_MPU_PERIPH2_BASE    (0u)
#endif
#ifndef ARKRTOS_MPU_PERIPH2_SIZE
#define ARKRTOS_MPU_PERIPH2_SIZE    (0u)
#endif
#ifndef ARKRTOS_MPU_PERIPH_RW
#define ARKRTOS_MPU_PERIPH_RW       (0)
#endif

/* External RAM window (SDRAM on FMC).  A board that has it declares base and
 * size in its partition header (H743: CHIP_SDRAM_*), so the address still comes
 * from exactly one place.  Size 0 = no external RAM = the region is skipped and
 * the task contexts are exactly what they were. */
#ifndef ARKRTOS_MPU_EXTRAM_BASE
#define ARKRTOS_MPU_EXTRAM_BASE     (0u)
#endif
#ifndef ARKRTOS_MPU_EXTRAM_SIZE
#define ARKRTOS_MPU_EXTRAM_SIZE     (0u)
#endif

/* ============================================================
 * 任务与调度相关参数
 * ============================================================ */
/* Task capacity moved to config/arkrtos_partition.h:
 *   ARKRTOS_TASK_MAX_NUM        total task-table slots (static TCB array)
 *   ARKRTOS_TASK_TABLE_RAM_MAX  static TCB table RAM budget, fixed in bytes
 * Edit them there only; the partition header is included above. */
#ifndef ARKRTOS_TICK_PERIOD_US
#define ARKRTOS_TICK_PERIOD_US      (500)
#endif
#ifndef ARKRTOS_EVENT_NUM
#define ARKRTOS_EVENT_NUM           (10)
#endif
#ifndef ARKRTOS_MAX_EVENT_WAITERS
#define ARKRTOS_MAX_EVENT_WAITERS   (4)
#endif

/* 32 位事件集（ARKRTOS_USE_ESET=1 时才编进来）的对象表容量：
 *   ARKRTOS_ESET_NUM          事件集对象数
 *   ARKRTOS_MAX_ESET_WAITERS  每个事件集同时可挂的等待者数
 * 表是静态的，关掉开关时不占 RAM。 */
#ifndef ARKRTOS_ESET_NUM
#define ARKRTOS_ESET_NUM            (8)
#endif
#ifndef ARKRTOS_MAX_ESET_WAITERS
#define ARKRTOS_MAX_ESET_WAITERS    (4)
#endif
/* 多对象就绪探测（ARKRTOS_USE_WAITMULTI=1 才编进来）：一次最多探几个句柄。
 * 结果掩码是 32 位，所以上限 32。 */
#ifndef ARKRTOS_WAITMULTI_MAX_OBJS
#define ARKRTOS_WAITMULTI_MAX_OBJS  (16)
#endif

/* 信号量、互斥锁及其等待者数量 */
/* Semaphore table capacity.  The table is kernel wide, so size it to the
 *   sum of every concurrent user, not to one user's peak.
 *   The POSIX layer alone takes 2 per live pthread (start gate + done)
 *   plus 1 per sem_t, so two Apps each with 2 threads already need 10-12.
 *   8 was the original number and it made pthread_create fail with
 *   ENOMEM as soon as a second App ran: the table filled up long before
 *   any code was wrong.  A driver that also takes a semaphore shares the
 *   same table, hence the headroom. */
#ifndef ARKRTOS_SEM_NUM
#define ARKRTOS_SEM_NUM             (24)
#endif
#ifndef ARKRTOS_MTX_NUM
#define ARKRTOS_MTX_NUM             (8)
#endif
#ifndef ARKRTOS_MAX_SYNC_WAITERS
#define ARKRTOS_MAX_SYNC_WAITERS    (4)
#endif

/* 每个对象的等待者槽位数：由 ARKRTOS_USE_WAIT_UNBOUNDED 派生，派生宏不
 * 用 #ifndef 包（它不是配置项本身，配置项是上面那个开关）。 */
#if (ARKRTOS_USE_WAIT_UNBOUNDED == 1)
#define ARKRTOS_WQ_SLOTS            (ARKRTOS_TASK_MAX_NUM)
#else
#define ARKRTOS_WQ_SLOTS            (ARKRTOS_MAX_SYNC_WAITERS)
#endif

/* SMP 骨架（ARKRTOS_USE_SMP=1 才编进来）的核数。1 = 单核，骨架不产生任何
 * 代码。打开后每核一份 arkrtos_smp_cpu_t 状态块，在线核用 uint32 掩码记账，
 * 所以上限 8：再大掩码就不够，且 8 核以内人工对账还做得动。 */
#ifndef ARKRTOS_CPU_NUM
#define ARKRTOS_CPU_NUM             (1)
#endif
#if (ARKRTOS_CPU_NUM < 1) || (ARKRTOS_CPU_NUM > 8)
#error "ARKRTOS_CPU_NUM must be within 1..8 (online mask is a uint32, and more cores cannot be verified by hand)."
#endif

/* 调度分核（ARKRTOS_USE_SMP_SCHED）的两条依赖。开关本身定义在
 * arkrtos_features.h（那里也在本文件第 49 行被包含），这里才看得到
 * ARKRTOS_CPU_NUM，所以 #error 放这里而不是那边。 */
#if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_USE_SMP != 1)
#error "ARKRTOS_USE_SMP_SCHED requires ARKRTOS_USE_SMP=1: per-core state and secondary start are its foundation."
#endif
#if (ARKRTOS_USE_SMP_SCHED == 1) && (ARKRTOS_CPU_NUM < 2)
#error "ARKRTOS_USE_SMP_SCHED requires ARKRTOS_CPU_NUM >= 2: there is no secondary core to schedule onto."
#endif

/* AMP 自动负载均衡（ARKRTOS_USE_SMP_BALANCE）依赖上一档：没有每核运行队列
 * 就没有可迁的地方；没有次核就没有目标。两条都在这里拦，因为只有这里
 * 看得到 ARKRTOS_CPU_NUM。 */
#if (ARKRTOS_USE_SMP_BALANCE == 1) && (ARKRTOS_USE_SMP_SCHED != 1)
#error "ARKRTOS_USE_SMP_BALANCE requires ARKRTOS_USE_SMP_SCHED=1: the policy moves tasks into a per-core queue that only that module owns."
#endif
#if (ARKRTOS_USE_SMP_BALANCE == 1) && (ARKRTOS_CPU_NUM < 2)
#error "ARKRTOS_USE_SMP_BALANCE requires ARKRTOS_CPU_NUM >= 2: there is no secondary core to balance onto."
#endif

/* 跨核 exit_group 强杀（ARKRTOS_USE_LINUX_SMP_KILL）依赖三件事：
 *   1) 线程档（ARKRTOS_USE_LINUX_THREAD）—— 没有线程组就没有"同组其它任务"；
 *   2) SMP 地基（每核状态 + 核号）与调度分核（每核运行队列 + 归属）；
 *   3) 至少两颗核 —— 单核下"别的核正在跑"这个前提不存在。
 * 四条都在这里拦，因为只有本文件看得到 ARKRTOS_CPU_NUM。 */
#if (ARKRTOS_USE_LINUX_SMP_KILL == 1) && (ARKRTOS_USE_LINUX_THREAD != 1)
#error "ARKRTOS_USE_LINUX_SMP_KILL requires ARKRTOS_USE_LINUX_THREAD=1: only a thread group has other tasks to kill."
#endif
#if (ARKRTOS_USE_LINUX_SMP_KILL == 1) && (ARKRTOS_USE_SMP_SCHED != 1)
#error "ARKRTOS_USE_LINUX_SMP_KILL requires ARKRTOS_USE_SMP_SCHED=1: per-core ownership is what the quiesce protocol reads."
#endif
#if (ARKRTOS_USE_LINUX_SMP_KILL == 1) && (ARKRTOS_CPU_NUM < 2)
#error "ARKRTOS_USE_LINUX_SMP_KILL requires ARKRTOS_CPU_NUM >= 2: with one core no victim is ever on another core."
#endif

/* 对称调度（ARKRTOS_USE_SMP_SYMMETRIC）的四条依赖：
 *   1) SMP 地基（每核状态 + 核号 + IPI）；2) 调度分核（复用次核帧切换与
 *   窗口安装）；3) 自旋锁（BKL 就是一把跨核自旋锁；关掉 SPINLOCK 后它退化
 *   成"只关中断"，在第二个核上完全不互斥）；4) 至少两颗核。
 * 四条都在这里拦，因为只有本文件看得到 ARKRTOS_CPU_NUM。 */
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1) && (ARKRTOS_USE_SMP != 1)
#error "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_SMP=1: it is built on per-core state and the IPI path."
#endif
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1) && (ARKRTOS_USE_SMP_SCHED != 1)
#error "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_SMP_SCHED=1: it reuses the secondary frame switch and window install."
#endif
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1) && (ARKRTOS_USE_SPINLOCK != 1)
#error "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_SPINLOCK=1: the kernel lock must be a real cross-core CAS lock."
#endif
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1) && (ARKRTOS_CPU_NUM < 2)
#error "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_CPU_NUM >= 2: with one core there is no second kernel entry."
#endif
/* 第五条：特权级必须打开。BKL 只在**异常入口**上拿；非特权（PLV3）任务
 * 进内核只能发 SVC，必然经过入口；特权任务直接调内核 API，那道锁盖不到
 * 它们。所以对称档只让非特权任务上多核，特权任务硬钉 CPU0（见
 * arkrtos_smp_sym_priv_pinned）。关掉 PRIV 后**所有**任务都是 PLV0，
 * 没有一个能被安全地放到次核上 —— 那种镜像里对称档只能退化成「全钉
 * CPU0」，不如在这里拦住，免得交付一个名不副实的开关。 */
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1) && (ARKRTOS_USE_PRIV != 1)
#error "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_PRIV=1: without user mode every task is a kernel-mode task and the BKL covers none of them."
#endif

/* 跨核 TLB 失效回执（ARKRTOS_USE_SMP_TLB_SD）依赖 IPI 与第二颗核：
 * 没有目标核就没有回执的对象，没有 IPI 就没有通知通路。 */
#if (ARKRTOS_USE_SMP_TLB_SD == 1) && (ARKRTOS_USE_SMP != 1)
#error "ARKRTOS_USE_SMP_TLB_SD requires ARKRTOS_USE_SMP=1: the ack protocol runs on the IPI path."
#endif
#if (ARKRTOS_USE_SMP_TLB_SD == 1) && (ARKRTOS_CPU_NUM < 2)
#error "ARKRTOS_USE_SMP_TLB_SD requires ARKRTOS_CPU_NUM >= 2: with one core there is nothing to invalidate elsewhere."
#endif

/* Linux 驱动 shim 的 request_irq 一族挂在内核中断账本上（arkrtos_irq.c）。
 * 没有账本时它只能返回 -ENOSYS —— 那是「接口在、语义不在」，不算实现，
 * 所以在这里拦成编译错误，而不是留到链接期或运行期才发现。 */
/* 宿主用例（ARKRTOS_APP_IRQ_HOST_TEST）在 PC 上验账本状态机，没有页表 /
 * 特权级硬件，所以这四条前提检查只在真实构建里生效；用例侧用桩顶替
 * paging / upcall 两个依赖。 */
#ifndef ARKRTOS_APP_IRQ_HOST_TEST
#if (ARKRTOS_USE_APP_IRQ == 1) && (ARKRTOS_USE_IRQ != 1)
#error "ARKRTOS_USE_APP_IRQ=1 requires ARKRTOS_USE_IRQ=1: the App handler has to hang on the kernel interrupt ledger."
#endif
#if (ARKRTOS_USE_APP_IRQ == 1) && (ARKRTOS_USE_PRIV != 1)
#error "ARKRTOS_USE_APP_IRQ=1 requires ARKRTOS_USE_PRIV=1: 'unprivileged App' has to be a real privilege level."
#endif
#if (ARKRTOS_USE_APP_IRQ == 1) && (ARKRTOS_USE_PAGING != 1)
#error "ARKRTOS_USE_APP_IRQ=1 requires ARKRTOS_USE_PAGING=1: delivery runs through the SEC-G08 upcall window, which only paging builds have."
#endif
#if (ARKRTOS_USE_APP_IRQ == 1) && \
    !((ARKRTOS_USE_PAGING_PAGES == 1) && (ARKRTOS_USE_ELF == 1))
#error "ARKRTOS_USE_APP_IRQ=1 requires ARKRTOS_USE_PAGING_PAGES=1 and ARKRTOS_USE_ELF=1: the SEC-G08 isolated upcall (ARKRTOS_USE_USHELL_ISO) must be built in."
#endif
#endif /* ARKRTOS_APP_IRQ_HOST_TEST */
#if (ARKRTOS_USE_LINUX_DRV == 1) && (ARKRTOS_USE_IRQ != 1)
#error "ARKRTOS_USE_LINUX_DRV=1 requires ARKRTOS_USE_IRQ=1: request_irq needs the kernel interrupt ledger, and -ENOSYS is not 'implemented'."
#endif

/* Linux 驱动层导出的 /sys 是命名空间里的一个挂载点：属性/值表在内核核心
 * （LINUX_DRV），挂载点只能在 VFS 里（VFS）。缺任何一个都不成立，所以
 * 在这里拦成编译错误，而不是让 /sys 静默不存在。 */
#if (ARKRTOS_USE_LDRVFS == 1) && (ARKRTOS_USE_LINUX_DRV != 1)
#error "ARKRTOS_USE_LDRVFS=1 requires ARKRTOS_USE_LINUX_DRV=1: there is no sysfs/debugfs table to export."
#endif
#if (ARKRTOS_USE_LDRVFS == 1) && (ARKRTOS_USE_VFS != 1)
#error "ARKRTOS_USE_LDRVFS=1 requires ARKRTOS_USE_VFS=1: /sys is a mount point, and mount points live in the namespace."
#endif

#define ARKRTOS_MS_TO_TICK(ms)      ((ms) * 1000 / ARKRTOS_TICK_PERIOD_US)

/* ============================================================
 * 设备框架最大设备数
 * ============================================================ */
#ifndef ARKRTOS_DEV_MAX_NUM
#define ARKRTOS_DEV_MAX_NUM         (8)
#endif

#ifndef ARKRTOS_MEMPOOL_NUM
#define ARKRTOS_MEMPOOL_NUM         (4)
#endif

#ifndef ARKRTOS_MQ_NUM
#define ARKRTOS_MQ_NUM              (8)
#endif

/* 条件变量：与互斥量配对使用（等待时原子释放锁，醒来重新获取）。数量与
 * 其它同步对象同级，够一组典型的“生产者 / 消费者”任务用。 */
#ifndef ARKRTOS_COND_NUM
#define ARKRTOS_COND_NUM            (8)
#endif
#ifndef ARKRTOS_MQ_DEPTH
#define ARKRTOS_MQ_DEPTH            (8)
#endif
#ifndef ARKRTOS_MQ_MSG_WORDS
#define ARKRTOS_MQ_MSG_WORDS        (4)
#endif

/* 流缓冲 / 消息缓冲（SVC 0x1F）。对象表与缓冲都静态驻留：
 * 一个对象固定占 ARKRTOS_SBUF_BUF_SIZE 字节，没有动态内存。
 * ARKRTOS_SBUF_NUM * ARKRTOS_SBUF_BUF_SIZE 就是这块表的全部 RAM 代价
 * （默认档关着时不占）。 */
#ifndef ARKRTOS_SBUF_NUM
#define ARKRTOS_SBUF_NUM            (4)
#endif
#ifndef ARKRTOS_SBUF_BUF_SIZE
#define ARKRTOS_SBUF_BUF_SIZE       (256)
#endif
/* 消息缓冲的长度头字节数。4 字节够装下整块缓冲的长度，且天然 4 字节对齐。 */
#ifndef ARKRTOS_MBUF_HDR_BYTES
#define ARKRTOS_MBUF_HDR_BYTES      (4)
#endif

#ifndef ARKRTOS_TIMER_NUM
#define ARKRTOS_TIMER_NUM           (8)
#endif
#ifndef ARKRTOS_TIMER_TASK_PRI
#define ARKRTOS_TIMER_TASK_PRI      (200)
#endif
#ifndef ARKRTOS_TIMER_TASK_STACK_WORDS
#define ARKRTOS_TIMER_TASK_STACK_WORDS  (96)
#endif

#ifndef ARKRTOS_FAULT_RECORD_NUM
#define ARKRTOS_FAULT_RECORD_NUM    (8)
#endif

/* ============================================================
 * 调度参数（开关本身在 arkrtos_features.h）
 * ============================================================ */

/* 同优先级时间片长度（节拍数）。
 * 同优先级任务连续运行满该节拍数后让出队首，由同优先级的下一个任务接手；
 * 0 = 不轮转（同优先级内始终由最早就绪的那个运行）。
 * 500us 节拍下 10 拍 = 5ms。抢占与片长无关：更高优先级任务就绪立即抢占。 */
#ifndef ARKRTOS_TIME_SLICE_TICKS
#define ARKRTOS_TIME_SLICE_TICKS       (10)
#endif




/* ============================================================
 * 栈底标志值（栈溢出检测开关在 arkrtos_features.h）
 * ============================================================ */
#ifndef ARKRTOS_STACK_END_FLAG
#define ARKRTOS_STACK_END_FLAG      (0xed01)
#endif

/* ============================================================
 * 启动/idle 上下文栈的警戒带（字节）
 * @brief 陷阱链是在被打断者的栈上跑的（eentry 先建帧并直接调 la_trap_c，
 *        换到静态陷阱栈发生在它返回之后），所以启动/idle 上下文同样会被
 *        节拍链踩穿。底部这一段当作警戒带：历史最低水位进到带里就算
 *        「余量不足」，报一次（见 arkrtos_task.h 的
 *        arkrtos_stack_guard_watch_context）。只在
 *        ARKRTOS_USE_STACK_GUARD == 1 时才编入。
 * ============================================================ */
#ifndef ARKRTOS_STACK_GUARD_CTX_MARGIN
#define ARKRTOS_STACK_GUARD_CTX_MARGIN  (64u)
#endif

/* ============================================================
 * 共享内存配置
 * @brief 默认值，通常由板级配置文件 board/arkrtos_board_config.h
 *        根据具体芯片的内存布局覆盖。
 * ============================================================ */
/* 注：ARKRTOS_SHARE_MEM_ADDR / ARKRTOS_SHARE_MEM_SIZE 已删除。
 * 共享内存位置由 config/arkrtos_partition.h 的 SHARE_RAM_BASE / SHARE_RAM_SIZE 决定，
 * 内核与用户态都只从运行期分区表读取，不再有编译期地址宏。 */

/* The system clock is not a compile-time macro any more.  The only
 * source is CMSIS SystemCoreClock, set by the board clock init, and
 * arkrtos_port_get_system_clock() returns exactly that.  The old
 * ARKRTOS_SYSTEM_CLOCK_HZ was a dead macro - nothing in the kernel read
 * it - and its value did not match the silicon (168 MHz declared,
 * 96 MHz measured on the F427 board).  Removed on purpose. */

/* ============================================================
 * 板级配置文件挂载点
 * @brief 已移至本文件开头（架构选择之前）加载，
 *        以便板级配置能覆盖 ARKRTOS_ARCH_CORE 并参与能力派生。
 * ============================================================ */

#endif
