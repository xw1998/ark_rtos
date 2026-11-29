/**
* @brief Ark RTOS 架构抽象层 - 架构族 / 核心描述与派生能力宏
* @details 本文件是内核与具体指令集之间的第一层抽象：
*          1) 用「架构族 + 具体核心」两级描述目标 CPU，取代单一 ARKRTOS_CPU_ARCH 数值
*          2) 由核心派生出能力宏（FPU / MPU / 特权级 / SVC 号位宽等），
*             内核据此决定功能开关与数据结构，而非直接判断芯片型号
*          3) 定义架构相关的公共数据类型（MPU 上下文）
*
*          【新增架构的步骤】
*          1. 在本文件增加架构族与核心宏，并补全能力派生分支
*          2. 在 kernelsrc/port/<族>/<核心>/ 下实现 arkrtos_hal.h 声明的全部接口
*          3. 上下文切换汇编、系统调用号提取、MPU 写入是三个架构强相关点
*          详见 kernelsrc/port/README.md
*
* @note 本文件不得包含任何芯片头文件，不得直接操作寄存器。
*/

#ifndef __ARKRTOS_ARCH_H__
#define __ARKRTOS_ARCH_H__

#include "arkrtos_types.h"

/* ============================================================
 * 架构族
 * @brief 指令集族，决定系统调用机制、特权模型、内存保护的总体形态
 * ============================================================ */
#define ARKRTOS_ARCH_FAMILY_ARM        (1)    /* ARM Cortex-M 系列          */
#define ARKRTOS_ARCH_FAMILY_RISCV      (2)    /* RISC-V（RV32/RV64）        */
#define ARKRTOS_ARCH_FAMILY_LOONGARCH  (3)    /* 龙芯 LoongArch（LA32/LA64）*/

/* ============================================================
 * 具体核心
 * @brief 编码规则：高位字节为架构族，低位标识具体核心
 * ============================================================ */
#define ARKRTOS_CPU_CORE_CORTEX_M3     (0x0101)
#define ARKRTOS_CPU_CORE_CORTEX_M4     (0x0102)
#define ARKRTOS_CPU_CORE_CORTEX_M7     (0x0103)
#define ARKRTOS_CPU_CORE_CORTEX_A7     (0x0104)   /* ARMv7-A（A-profile：SVC/MMU/FIQ）*/

#define ARKRTOS_CPU_CORE_RV32IMAC      (0x0201)   /* 32 位 RISC-V，机器/用户模式 */
#define ARKRTOS_CPU_CORE_RV64GC        (0x0202)   /* 64 位 RISC-V                 */

#define ARKRTOS_CPU_CORE_LA32          (0x0301)   /* 32 位 LoongArch              */
#define ARKRTOS_CPU_CORE_LA64          (0x0302)   /* 64 位 LoongArch              */

/* ============================================================
 * 兼容旧版配置：ARKRTOS_CPU_ARCH 取值
 * @brief 历史工程与板级配置使用 0/1/2 选择 Cortex-M 核心，
 *        此处保留原语义，映射到上面的核心编码。
 *        新工程可直接定义 ARKRTOS_ARCH_CORE 进行选择。
 * ============================================================ */
#define ARKRTOS_ARCH_CORTEX_M3         (0)
#define ARKRTOS_ARCH_CORTEX_M4         (1)
#define ARKRTOS_ARCH_CORTEX_M7         (2)

#ifndef ARKRTOS_CPU_ARCH
#define ARKRTOS_CPU_ARCH               ARKRTOS_ARCH_CORTEX_M4
#endif

/* ============================================================
 * 目标核心推导
 * @brief 优先使用 ARKRTOS_ARCH_CORE；未定义时按旧版 ARKRTOS_CPU_ARCH 推导
 * ============================================================ */
#ifndef ARKRTOS_ARCH_CORE
#if (ARKRTOS_CPU_ARCH == ARKRTOS_ARCH_CORTEX_M3)
#define ARKRTOS_ARCH_CORE              ARKRTOS_CPU_CORE_CORTEX_M3
#elif (ARKRTOS_CPU_ARCH == ARKRTOS_ARCH_CORTEX_M4)
#define ARKRTOS_ARCH_CORE              ARKRTOS_CPU_CORE_CORTEX_M4
#elif (ARKRTOS_CPU_ARCH == ARKRTOS_ARCH_CORTEX_M7)
#define ARKRTOS_ARCH_CORE              ARKRTOS_CPU_CORE_CORTEX_M7
#else
#error "ARKRTOS_CPU_ARCH 取值非法（仅支持 0/1/2），或请直接定义 ARKRTOS_ARCH_CORE"
#endif
#endif

/* ============================================================
 * 架构族推导
 * ============================================================ */
#define ARKRTOS_ARCH_FAMILY_OF(core)   ((core) >> 8)

#ifndef ARKRTOS_ARCH_FAMILY
#define ARKRTOS_ARCH_FAMILY            ARKRTOS_ARCH_FAMILY_OF(ARKRTOS_ARCH_CORE)
#endif

#define ARKRTOS_ARCH_IS_ARM            (ARKRTOS_ARCH_FAMILY == ARKRTOS_ARCH_FAMILY_ARM)
#define ARKRTOS_ARCH_IS_RISCV          (ARKRTOS_ARCH_FAMILY == ARKRTOS_ARCH_FAMILY_RISCV)
#define ARKRTOS_ARCH_IS_LOONGARCH      (ARKRTOS_ARCH_FAMILY == ARKRTOS_ARCH_FAMILY_LOONGARCH)

#if (ARKRTOS_ARCH_IS_ARM)
#define ARKRTOS_ARCH_NAME              "arm"
#define ARKRTOS_ARCH_LITTLE_ENDIAN     (1)
#elif (ARKRTOS_ARCH_IS_RISCV)
#define ARKRTOS_ARCH_NAME              "riscv"
#define ARKRTOS_ARCH_LITTLE_ENDIAN     (1)
#elif (ARKRTOS_ARCH_IS_LOONGARCH)
#define ARKRTOS_ARCH_NAME              "loongarch"
#define ARKRTOS_ARCH_LITTLE_ENDIAN     (1)
#else
#error "未知架构族，请在 arkrtos_arch.h 中补充"
#endif

/* ============================================================
 * 能力派生
 * @brief 内核通过下列宏决定功能开关的默认值，
 *        板级配置仍可显式覆盖（#undef 后重新定义）。
 * ============================================================ */
#if (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_CORTEX_M3)
#define ARKRTOS_ARCH_HAS_FPU           (0)
#define ARKRTOS_ARCH_HAS_MPU           (1)
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (0)     /* ARMv7-M 无页表，隔离由 MPU 提供 */
#define ARKRTOS_ARCH_HAS_PAGING_HW     (0)     /* 硬件能力：ARMv7-M 无 TLB/页表 */
#define ARKRTOS_ARCH_SVC_NUM_BITS      (8)     /* SVC 指令携带 8 位立即数 */
#elif (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_CORTEX_M4)
#define ARKRTOS_ARCH_HAS_FPU           (1)
#define ARKRTOS_ARCH_HAS_MPU           (1)
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (0)     /* ARMv7-M 无页表，隔离由 MPU 提供 */
#define ARKRTOS_ARCH_HAS_PAGING_HW     (0)     /* 硬件能力：ARMv7-M 无 TLB/页表 */
#define ARKRTOS_ARCH_SVC_NUM_BITS      (8)
#elif (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_CORTEX_M7)
#define ARKRTOS_ARCH_HAS_FPU           (1)
#define ARKRTOS_ARCH_HAS_MPU           (1)
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (0)     /* ARMv7-M 无页表，隔离由 MPU 提供 */
#define ARKRTOS_ARCH_HAS_PAGING_HW     (0)     /* 硬件能力：ARMv7-M 无 TLB/页表 */
#define ARKRTOS_ARCH_SVC_NUM_BITS      (8)
#elif (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_CORTEX_A7)
/* A-profile 与 M-profile 的差别必须在这里说清，否则内核会按 M 的模型派生
 * 出「有 MPU、没有页表」的错误能力组合：
 *   - 内存保护是 MMU 页表 + 特权级，不是 MPU 窗口（HAS_MPU=0）；
 *   - 硬件有 TLB/页表（HAS_PAGING_HW=1），但本 port 的静态恒等映射还不是
 *     按任务隔离的分页后端（HAS_PAGING=0，登记为欠账）；
 *   - SVC 指令的立即数在 A32 编码里是 24 位，但内核现行的两级分发
 *     （模块号 + 参数 0 里放子命令）只用得到低 8 位，且与 M 家族保持同一
 *     口径（arkrtos_def.h 的模块号 <= 0xFF），所以这里报 8；
 *   - VFP/NEON 的上下文保存尚未实现，板级把 ARKRTOS_USE_FPU 显式压成 0。 */
#define ARKRTOS_ARCH_HAS_FPU           (1)
#define ARKRTOS_ARCH_HAS_MPU           (0)
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (0)
#define ARKRTOS_ARCH_HAS_PAGING_HW     (1)
#define ARKRTOS_ARCH_SVC_NUM_BITS      (8)
#elif (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_RV32IMAC)
#define ARKRTOS_ARCH_HAS_FPU           (0)
#define ARKRTOS_ARCH_HAS_MPU           (1)     /* 由 PMP 提供物理内存保护 */
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (0)     /* 本 port 不用分页，隔离由 PMP 窗口提供 */
#define ARKRTOS_ARCH_HAS_PAGING_HW     (0)     /* RV32IMAC 属 MCU 档，无 MMU */
#define ARKRTOS_ARCH_SVC_NUM_BITS      (-1)    /* ecall 无立即数，号由寄存器传递 */
#elif (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_RV64GC)
#define ARKRTOS_ARCH_HAS_FPU           (1)
#define ARKRTOS_ARCH_HAS_MPU           (1)
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (0)     /* 本 port 尚未启用分页（登记为欠账） */
#define ARKRTOS_ARCH_HAS_PAGING_HW     (1)     /* RV64GC 标配 Sv39/Sv48：MMU 是硬件事实 */
#define ARKRTOS_ARCH_SVC_NUM_BITS      (-1)
#elif (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_LA32)
#define ARKRTOS_ARCH_HAS_FPU           (0)
#define ARKRTOS_ARCH_HAS_MPU           (1)     /* 由页表 / 地址窗口提供隔离 */
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (1)     /* LoongArch 自带 TLB/页表，隔离靠分页 + PLV */
#define ARKRTOS_ARCH_HAS_PAGING_HW     (1)
#define ARKRTOS_ARCH_SVC_NUM_BITS      (15)    /* syscall 指令携带 15 位 code */
#elif (ARKRTOS_ARCH_CORE == ARKRTOS_CPU_CORE_LA64)
#define ARKRTOS_ARCH_HAS_FPU           (1)
#define ARKRTOS_ARCH_HAS_MPU           (1)
#define ARKRTOS_ARCH_HAS_PRIV          (1)
#define ARKRTOS_ARCH_HAS_PAGING        (1)     /* LoongArch 自带 TLB/页表，隔离靠分页 + PLV */
#define ARKRTOS_ARCH_HAS_PAGING_HW     (1)
#define ARKRTOS_ARCH_SVC_NUM_BITS      (15)
#else
#error "未知 CPU 核心，请在 arkrtos_arch.h 中补充能力派生"
#endif

/* ARKRTOS_ARCH_HAS_PAGING_HW is the hardware fact: does this core have a
 * TLB / page table at all? It must never be read as "this build is protected
 * by paging". Whether the build uses paging is ARKRTOS_USE_PAGING (Kconfig,
 * default 0), and that is the only thing arkrtos_sec.c reads.
 * ARKRTOS_ARCH_HAS_PAGING keeps its historical meaning for existing code.
 */

/* 系统调用参数个数上限（a0~a3 / r0~r3），内核按此约定存取 */
#define ARKRTOS_ARCH_SVC_ARG_MAX       (4)

/* ============================================================
 * MPU 内存保护区域描述（架构无关的上下文容器）
 * @brief 内核 TCB 中按任务保存一份，任务切换时由 port 层写回硬件。
 *        不同架构只需约定这两组寄存器的语义：
 *        - region_base：区域基址 / 地址寄存器（ARM: RBAR，RISC-V: pmpaddr）
 *        - region_attr：区域属性 / 配置寄存器（ARM: RASR，RISC-V: pmpcfg）
 *        查表数量由 ARKRTOS_MPU_REGION_MAX 决定，可被板级配置覆盖。
 * ============================================================ */
#ifndef ARKRTOS_MPU_REGION_MAX
#define ARKRTOS_MPU_REGION_MAX         (8)
#endif

typedef struct {
    uint32 region_base[ARKRTOS_MPU_REGION_MAX];
    uint32 region_attr[ARKRTOS_MPU_REGION_MAX];
} arkrtos_arch_mpu_t;

/* Region index layout shared by the kernel (arkrtos_mpu.c) and every
 * port (arkrtos_port_mpu_*): one context slot per role, so a port can
 * name the region it needs without knowing which task it belongs to. */
#define ARKRTOS_MPU_RGN_CODE       (0u)   /* task code window (RO, executable) */
#define ARKRTOS_MPU_RGN_DATA       (1u)   /* task data/stack window (RW, XN) */
#define ARKRTOS_MPU_RGN_SHARE      (2u)   /* kernel shared RAM (partition table) */
#define ARKRTOS_MPU_RGN_PERIPH1    (3u)   /* peripheral window 1 (board configured) */
#define ARKRTOS_MPU_RGN_PERIPH2    (4u)   /* peripheral window 2 (board configured) */
#define ARKRTOS_MPU_RGN_EXTRAM     (5u)   /* external RAM (board configured, 0 = none) */

/* Memory attribute kind of one region (architecture independent).
 * arkrtos_mpu.c passes one of these to arkrtos_port_mpu_encode(), which maps it
 * to the local encoding. */
typedef enum {
    ARKRTOS_MPU_MEM_NONE = 0,     /* region disabled */
    ARKRTOS_MPU_MEM_ROM,          /* read-only, executable (task code) */
    ARKRTOS_MPU_MEM_RAM,          /* read/write, non-executable (data / stack) */
    ARKRTOS_MPU_MEM_RAMX,         /* read/write AND executable (MiniApp block only) */
    ARKRTOS_MPU_MEM_PERIPH_RO,    /* peripheral, unprivileged read-only */
    ARKRTOS_MPU_MEM_PERIPH_RW,    /* peripheral, unprivileged read/write */
    ARKRTOS_MPU_MEM_EXTRAM,       /* external RAM: read/write, XN, Normal NC */
    ARKRTOS_MPU_MEM_RAM_RO        /* shared RAM: PRIVILEGED read/write,
                                     unprivileged read-only, XN, normal memory.
                                     Exists because the kernel owns the writes
                                     (partition table / crash journal) while an
                                     unprivileged task only ever reads it.
                                     Ports that cannot express the split must say
                                     so instead of silently widening it (RV32 PMP:
                                     no privilege bit -> falls back to read/write,
                                     documented in docs/已知限制.md). */
} arkrtos_mpu_mem_t;

#endif

