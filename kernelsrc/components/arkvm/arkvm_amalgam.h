/* ---------------------------------------------------------------------------
 * ark_vm core 单文件合并产物 —— 由 tools/amalgamate.py 生成，请勿手工编辑。
 * 源码真源在 ark_vm 仓库的 core/ 与 include/，改那边，然后重跑：
 *     python tools/amalgamate.py
 * 门禁会跑 --check，产物与源码不同步即红。
 * ------------------------------------------------------------------------- */

#ifndef ARKVM_AMALGAM_H
#define ARKVM_AMALGAM_H

#include <stdint.h>
#include <stddef.h>

/* ===== include/arkvm_abi.h ===== */
/**
* @file arkvm_abi.h
* @brief ark_vm guest 系统调用 ABI：唯一真源（core / port / SDK 三侧共用）
* @details 冻结口径
*
*          调用约定（ilp32）：
*              a7 = 服务号（arkvm_sys_t）
*              a6 = 子命令号（同一服务的不同操作；目前 0）
*              a0..a5 = 参数（指针是 guest 虚拟地址）
*              返回：a0 = 0 或负 errno（Linux 号段，见下），a1 = 附加输出
*
*          为什么是 a6/a7 而不是 a0 做子命令：a0..a5 六个参数槽一个都不能少
*          （write 就要 fd/ptr/len 三个，fs 类要五个），子命令必须另占一个寄存器。
*
*          版本纪律：号只增不改。给一个号换了语义 = ABI 破坏，
*          已装机的应用二进制会在新内核上"调通但做错事"。
*
* @note 本文件不依赖任何头文件，SDK 侧用 -nostdinc 也能编。
* @author xw
*/
#ifndef ARKVM_ABI_H
#define ARKVM_ABI_H

/** @brief ABI 版本，写进 .arkvm 映像头；装载器拒绝高于自身的版本 */
#define ARKVM_ABI_VERSION       1u

/* ---------------------------------------------------------------- 寄存器约定 */

#define ARKVM_REG_ZERO          0u
#define ARKVM_REG_SP            2u
#define ARKVM_REG_A0            10u
#define ARKVM_REG_A1            11u
#define ARKVM_REG_A6            16u   /* 子命令 */
#define ARKVM_REG_A7            17u   /* 服务号 */

/* ---------------------------------------------------------------- 服务号 */

/** @brief 退出：a0 = 退出码（低 8 位），不返回 */
#define ARKVM_SYS_EXIT          0x00u
/** @brief 写：a0 = fd（1=stdout, 2=stderr），a1 = buf, a2 = len；返回写入字节数 */
#define ARKVM_SYS_WRITE         0x01u
/** @brief 读：a0 = fd（0=stdin），a1 = buf, a2 = len；返回读到字节数 */
#define ARKVM_SYS_READ          0x02u
/** @brief 堆增长：a0 = 有符号增量；返回旧 break（失败 -ENOMEM） */
#define ARKVM_SYS_SBRK          0x03u
/** @brief 单调时钟：返回微秒，a0/a1 拼 64 位（低/高） */
#define ARKVM_SYS_CLOCK_US      0x04u
/** @brief 睡眠：a0 = 微秒；宿主可真阻塞；返回 0 */
#define ARKVM_SYS_SLEEP_US      0x05u
/** @brief 让出：返回 0 */
#define ARKVM_SYS_YIELD         0x06u
/** @brief 日志：a0 = level, a1 = tag(字符串指针), a2 = msg(字符串指针) */
#define ARKVM_SYS_LOG           0x07u
/** @brief 虚拟机信息：a0 = 输出缓冲指针, a1 = 缓冲长度；返回结构体字节数 */
#define ARKVM_SYS_VMINFO        0x08u

/** @brief 宿主自定义段起点：0x10 起的服务号由 port 解释，core 只做指针校验与转发 */
#define ARKVM_SYS_HOST_BASE     0x10u
/** @brief 宿主自定义段终点（含） */
#define ARKVM_SYS_HOST_LAST     0x3Fu

/* ---------------------------------------------------------------- 日志等级 */

#define ARKVM_LOG_ERROR         0u
#define ARKVM_LOG_WARN          1u
#define ARKVM_LOG_INFO          2u
#define ARKVM_LOG_DEBUG         3u

/* ---------------------------------------------------------------- errno（Linux 号段） */

#define ARKVM_EPERM             (-1)
#define ARKVM_ENOENT            (-2)
#define ARKVM_EIO               (-5)
#define ARKVM_EBADF             (-9)
#define ARKVM_ENOMEM            (-12)
#define ARKVM_EFAULT            (-14)
#define ARKVM_EINVAL            (-22)
#define ARKVM_ERANGE            (-34)
#define ARKVM_ENOSYS            (-38)

/* ---------------------------------------------------------------- vminfo */

/** @brief 'A''V''R''M' 小端 */
#define ARKVM_VMINFO_MAGIC      0x4D525641u

/** @brief 架构标记（同时用于 .arkvm 映像头的 arch 字段） */
#define ARKVM_ARCH_RV32I        1u
#define ARKVM_ARCH_RV32IM       2u

/** @brief 能力位（vminfo.flags） */
#define ARKVM_CAP_M            (1u << 0)   /**< 支持 M 扩展 */
#define ARKVM_CAP_WX_STRICT    (1u << 1)   /**< 取指限定在可执行段 */
#define ARKVM_CAP_MISALIGNED   (1u << 2)   /**< 支持非对齐访存 */
#define ARKVM_CAP_TRACE        (1u << 3)   /**< 支持指令轨迹 */

/**
* @brief 传给 guest 的只读信息块（ARKVM_SYS_VMINFO）
* @note 全部小端、自然对齐；新增字段只能追加在 name 之后，
*       且用 abi 版本号区分——guest 按 a1 传入自己的缓冲长度，短了就只写前缀。
*/
typedef struct arkvm_vminfo {
    unsigned int  magic;
    unsigned int  abi;          /**< ARKVM_ABI_VERSION */
    unsigned int  arch;         /**< ARKVM_ARCH_* */
    unsigned int  flags;        /**< ARKVM_CAP_* */
    unsigned int  arena_size;
    unsigned int  image_size;
    unsigned int  stack_size;
    unsigned int  insn_count;
    char          name[24];
} arkvm_vminfo_t;

#endif /* ARKVM_ABI_H */

/* ===== core/arkvm.h ===== */
/**
* @file arkvm.h
* @brief ark_vm core 公共接口：实例、端口、装载、执行、陷阱
* @details core 是纯 C99：不 include 任何 libc 头（除 <stdint.h>/<stddef.h> 的类型），
*          不做 malloc，不 printf，不依赖宿主字节序（只接受小端宿主，配置期由
*          ARKVM_HOST_BIG_ENDIAN 检测拒绝）。
*
*          典型用法：
*              static arkvm_vm vm;                              // 静态分配，无 malloc
*              static unsigned char arena[64 * 1024];
*              arkvm_init(&vm, &port, ctx, arena, sizeof arena);
*              arkvm_load_elf(&vm, elf, elf_len, &boot);
*              while (arkvm_run(&vm, 4096) == ARKVM_OK) { ... }  // 每片 4096 条
*
* @author xw
*/
#ifndef ARKVM_H
#define ARKVM_H


#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------- 基本类型 */

typedef uint8_t  arkvm_u8;
typedef int8_t   arkvm_i8;
typedef uint16_t arkvm_u16;
typedef int16_t  arkvm_i16;
typedef uint32_t arkvm_u32;
typedef int32_t  arkvm_i32;
typedef uint64_t arkvm_u64;
/** @brief 宿主侧字宽：= 指针宽度（port 的 svc 参数用它，避免 64 位宿主截断指针） */
typedef uintptr_t arkvm_word_t;

/* ---------------------------------------------------------------- 返回值 */

/** @brief 一片跑完、仍有预算（继续调用 arkvm_run 即可） */
#define ARKVM_OK        0
/** @brief guest 调了 exit（退出码在 vm->exit_code） */
#define ARKVM_EXIT      1
/** @brief guest 触发陷阱（详情在 vm->fault）；实例不可继续运行 */
#define ARKVM_TRAP      2
/** @brief 参数/状态错误（宿主用法错，不是 guest 错） */
#define ARKVM_ERR       (-1)

/* ---------------------------------------------------------------- 陷阱码 */

enum arkvm_fault_code {
    ARKVM_FAULT_NONE = 0,
    ARKVM_FAULT_ILLEGAL = 1,             /**< 未知 opcode / 非法 funct 组合 */
    ARKVM_FAULT_ILLEGAL_NOCOMPRESSED = 2,/**< inst[1:0] != 0b11：本 VM 不收 C 扩展 */
    ARKVM_FAULT_MISALIGN_FETCH = 3,      /**< pc % 4 != 0 */
    ARKVM_FAULT_MISALIGN_LOAD = 4,       /**< 严格对齐档下非对齐读 */
    ARKVM_FAULT_MISALIGN_STORE = 5,      /**< 严格对齐档下非对齐写 */
    ARKVM_FAULT_FETCH_OOB = 6,           /**< 取指越出 arena 或越出可执行段（W^X 档） */
    ARKVM_FAULT_LOAD_OOB = 7,            /**< 读越界（含空指针） */
    ARKVM_FAULT_STORE_OOB = 8,           /**< 写越界 */
    ARKVM_FAULT_ECALL_BAD = 9,           /**< 服务号不存在 / 参数校验失败 */
    ARKVM_FAULT_STACK_OVERFLOW = 10,     /**< 访问落入栈红区 */
    ARKVM_FAULT_EBREAK = 11,             /**< ebreak */
    ARKVM_FAULT_HOST_ERROR = 13          /**< port 返回不可归一的错误 */
};

/** @brief 陷阱现场：诊断用，不含宿主指针 */
typedef struct arkvm_fault {
    arkvm_u32 code;          /**< arkvm_fault_code */
    arkvm_u32 pc;            /**< 出错指令地址 */
    arkvm_u32 inst;          /**< 指令字（取指失败时为 0） */
    arkvm_u32 addr;          /**< 出错访存地址（非访存类陷阱为 0） */
    arkvm_u32 insns;         /**< 截至出错已执行指令数 */
    arkvm_u8  snapshot_valid;
    arkvm_u32 gpr[32];
} arkvm_fault_t;

/** @brief 统计（M0 起常开；M5 起按 ARKVM_STATS 编译开关裁掉逐指令计数） */
typedef struct arkvm_stats {
    arkvm_u32 insns;         /**< 已执行指令数（跨分片累计） */
    arkvm_u32 loads;
    arkvm_u32 stores;
    arkvm_u32 ecalls;
    arkvm_u32 traps;
    arkvm_u32 yields;        /**< port->yield 调用次数 */
    arkvm_u32 slices;        /**< arkvm_run 被调用次数 */
} arkvm_stats_t;

/* ---------------------------------------------------------------- 端口 */

/**
* @brief 宿主端口：core 只经这 6 个回调触碰外界
* @note 指针参数是**已校验过的宿主直指针**（arena + offset），port 可以就地读，
*       但不得保存到本次调用之后（guest 可能随后改写那块内存）。
*/
typedef struct arkvm_port {
    void *ctx;
    /** 服务：nr = 0x10..0x3F（宿主段）或 core 转发的标准服务；返回 0/负 errno */
    arkvm_i32 (*svc)(void *ctx, arkvm_u32 nr, arkvm_u32 sub,
                     const arkvm_word_t *args, arkvm_u32 *out);
    /** 控制台写：fd 1/2；返回写入字节数或负 errno */
    arkvm_i32 (*console_write)(void *ctx, arkvm_u32 fd, const arkvm_u8 *buf, arkvm_u32 len);
    /** 每分片一次：让出 CPU / 喂狗 / 检查预算 */
    void (*yield)(void *ctx, arkvm_u32 insns_done);
    /** 单调微秒；可为 NULL（此时 clock_us 返回 -ENOSYS） */
    arkvm_u64 (*time_us)(void *ctx);
    /** 陷阱：打印遗言；返回后实例结束（core 不再执行 guest） */
    void (*fault)(void *ctx, const arkvm_fault_t *f);
    /** 随机数（可空） */
    arkvm_u32 (*rng)(void *ctx);
} arkvm_port_t;

/* ---------------------------------------------------------------- 可执行段（W^X） */

#define ARKVM_MAX_EXEC_SEG  8

typedef struct arkvm_exec_seg {
    arkvm_u32 lo;
    arkvm_u32 hi;   /* 不含 */
} arkvm_exec_seg_t;

/* ---------------------------------------------------------------- 实例 */

/** @brief 逐指令覆盖计数用：41 条（RV32I 全家桶，fence.i 单列） */
#define ARKVM_INS_COUNT 41

/**
* @brief 逐指令命中计数（仅覆盖门禁用）
* @note 默认 0：板上不需要这 164 B，也不该为它付每步一次自增。
*       门禁与单测在编译时加 -DARKVM_COVERAGE=1（见 Makefile）。
*/
#ifndef ARKVM_COVERAGE
#define ARKVM_COVERAGE 0
#endif

typedef struct arkvm_vm {
    /* 架构状态 */
    arkvm_u32 gpr[32];
    arkvm_u32 pc;

    /* 内存 */
    arkvm_u8 *arena;          /**< 宿主侧基址 */
    arkvm_u32 base_va;        /**< guest 视图中 arena 的起始地址 */
    arkvm_u32 size;           /**< arena 字节数（>= 4096） */
    arkvm_u32 heap_start;     /**< 堆起点（guest VA） */
    arkvm_u32 brk;            /**< 当前堆顶（guest VA） */
    arkvm_u32 heap_limit;     /**< 堆上限（= 栈红区底） */
    arkvm_u32 guard_lo;       /**< 栈红区 [lo, hi)：访问即 STACK_OVERFLOW */
    arkvm_u32 guard_hi;
    arkvm_u32 stack_top;
    arkvm_u32 stack_size;
    arkvm_u32 image_end;

    arkvm_exec_seg_t exec_seg[ARKVM_MAX_EXEC_SEG];
    arkvm_u32 exec_seg_count;

    /* 宿主 */
    const arkvm_port_t *port;
    void *port_ctx;

    /* 运行状态 */
    arkvm_u32 slice;          /**< 本片剩余预算 */
    arkvm_u32 exit_code;
    arkvm_fault_t fault;
    arkvm_stats_t st;
#if ARKVM_COVERAGE
    arkvm_u32 hit[ARKVM_INS_COUNT];   /**< 逐指令执行次数（覆盖门禁用，默认不编入） */
#endif

    /* 配置 */
    arkvm_u32 arch;           /**< ARKVM_ARCH_* */
    arkvm_u32 flags;          /**< ARKVM_CAP_* 的运行时集合 */
    arkvm_u8  name[24];
    arkvm_u32 image_size;
    arkvm_u8  running;
    arkvm_u8  wx_strict;
    arkvm_u8  strict_align;   /**< 1 = 非对齐访存报陷阱（默认 0：软件模拟） */
} arkvm_vm;

/**
* @brief 装载参数
* @note argc/argv 是**宿主字符串**；core 把它们拷进 guest 栈并构造 argv 数组。
*/
typedef struct arkvm_boot {
    int argc;
    const char *const *argv;
    arkvm_u32 stack_size;     /**< 0 = 默认 8192 */
    arkvm_u32 guard_size;     /**< 0 = 默认 1024 */
    arkvm_u32 wx_strict;      /**< 1 = 取指必须落在 PT_LOAD 可执行段 */
    arkvm_u32 base_va;        /**< arena 起始 guest VA；0 = 默认 0x00010000
                                   （跑 riscv-tests 这类链接在 0x80000000 的映像时用） */
} arkvm_boot_t;

/* ---------------------------------------------------------------- 接口 */

/** @brief 初始化实例（不装载映像）。成功 0，参数非法 ARKVM_ERR */
int arkvm_init(arkvm_vm *vm, const arkvm_port_t *port, void *port_ctx,
               void *arena, arkvm_u32 size);

/** @brief 重置到"未装载"状态（保留 arena 与 port） */
void arkvm_reset(arkvm_vm *vm);

/**
* @brief 装载 ELF32(RISC-V) 并按 Linux 约定构造栈
* @return 0 成功；负值为装载错误（见 arkvm_image_err_t）
*/
int arkvm_load_elf(arkvm_vm *vm, const void *elf, arkvm_u32 len, const arkvm_boot_t *boot);

/** @brief 校验 .arkvm 容器头（不含签名策略）。成功 0，失败负值 */
int arkvm_pack_check(const void *img, arkvm_u32 len, arkvm_u32 *elf_off);

/** @brief 执行至多 slice_insns 条指令：ARKVM_OK / EXIT / TRAP / ERR */
int arkvm_run(arkvm_vm *vm, arkvm_u32 slice_insns);

/** @brief 单步（调试/单测）：同上，但只执行一条 */
int arkvm_step(arkvm_vm *vm);

/** @brief 陷阱码名字（"illegal" 等），用于日志 */
const char *arkvm_fault_name(arkvm_u32 code);

/** @brief 标准的"陷阱 → 遗言"流程：填快照并调 port->fault */
void arkvm_report_fault(arkvm_vm *vm);

/** @brief guest VA → 宿主指针（越界返回 NULL）；len 必须整段有效 */
void *arkvm_guest_ptr(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 len);

#ifdef __cplusplus
}
#endif

#endif /* ARKVM_H */

/* ===== core/arkvm_internal.h ===== */
/**
* @file arkvm_internal.h
* @brief core 内部接口：访存原语、陷阱设置、逐指令编号、CRC32
* @details 四个 .c 共用；不对外暴露。
* @author xw
*/
#ifndef ARKVM_INTERNAL_H
#define ARKVM_INTERNAL_H


/** @brief arena 默认起始 guest VA（与 Ark RTOS 用户态 ELF 档一致） */
#define ARKVM_DEFAULT_BASE   0x00010000u

/* ---------------------------------------------------------------- 逐指令编号（覆盖门禁） */

enum arkvm_ins_id {
    INS_LUI = 0, INS_AUIPC, INS_JAL, INS_JALR,
    INS_BEQ, INS_BNE, INS_BLT, INS_BGE, INS_BLTU, INS_BGEU,
    INS_LB, INS_LH, INS_LW, INS_LBU, INS_LHU,
    INS_SB, INS_SH, INS_SW,
    INS_ADDI, INS_SLTI, INS_SLTIU, INS_XORI, INS_ORI, INS_ANDI,
    INS_SLLI, INS_SRLI, INS_SRAI,
    INS_ADD, INS_SUB, INS_SLL, INS_SLT, INS_SLTU, INS_XOR, INS_SRL, INS_SRA, INS_OR, INS_AND,
    INS_FENCE, INS_FENCE_I, INS_ECALL, INS_EBREAK
};

/** @brief 给某条指令记一次命中（覆盖门禁用；关掉时是空操作，不产生代码） */
static inline void arkvm_hit(arkvm_vm *vm, arkvm_u32 id)
{
#if ARKVM_COVERAGE
    vm->hit[id]++;
#else
    (void)vm;
    (void)id;
#endif
}

/* ---------------------------------------------------------------- 陷阱 */

/** @brief 记录一次陷阱（快照在 arkvm_report_fault 时填，省 hot path） */
static inline arkvm_u32 arkvm_trap(arkvm_vm *vm, arkvm_u32 code, arkvm_u32 addr)
{
    vm->fault.code = code;
    vm->fault.addr = addr;
    /* inst 由 exec 在取指成功后填好，这里不动它：反汇编要的是出错那条指令 */
    vm->fault.pc = vm->pc;
    vm->fault.insns = vm->st.insns;
    vm->st.traps++;
    vm->running = 0;
    return ARKVM_TRAP;
}

/* ---------------------------------------------------------------- 访存 */

/** @brief 读 len(1/2/4) 字节到 dst；成功 0，失败已设陷阱返回 ARKVM_TRAP */
int arkvm_mem_read(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, void *dst);
/** @brief 写 len(1/2/4) 字节；同上 */
int arkvm_mem_write(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, const void *src);
/** @brief 取指（4 字节；处理对齐、可执行段检查） */
int arkvm_fetch(arkvm_vm *vm, arkvm_u32 *out);

/* ---------------------------------------------------------------- 服务 */

/** @brief 单步执行本体（exec.c）；对外入口是 arkvm_step（vm.c） */
int arkvm_step_impl(arkvm_vm *vm);

/** @brief ecall 分发；返回 ARKVM_OK / EXIT / TRAP */
int arkvm_syscall(arkvm_vm *vm);

/* ---------------------------------------------------------------- 工具 */

arkvm_u32 arkvm_crc32(const void *buf, arkvm_u32 len);
arkvm_u32 arkvm_strnlen_local(const char *s, arkvm_u32 max);

#endif /* ARKVM_INTERNAL_H */

#endif /* ARKVM_AMALGAM_H */
