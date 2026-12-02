/* ---------------------------------------------------------------------------
 * ark_vm core 单文件合并产物 —— 由 tools/amalgamate.py 生成，请勿手工编辑。
 * 源码真源在 ark_vm 仓库的 core/ 与 include/，改那边，然后重跑：
 *     python tools/amalgamate.py
 * 门禁会跑 --check，产物与源码不同步即红。
 * ------------------------------------------------------------------------- */

#include "arkvm_amalgam.h"

/* ===== core/vm.c ===== */
/**
* @file vm.c
* @brief 实例生命周期与主循环（分片执行）
* @details 分片是本 VM 与宿主调度的唯一耦合点：core 跑满预算就返回，
*          "要不要让出"由宿主决定。这样同一个 core 在裸机（不准让出）、
*          RTOS（delay 0）、PC（随时可让）上都不需要改。
*
*          默认分片 4096 条：在 Cortex-M4@84MHz 上约 1~3 ms，跟一个 tick
*          同量级；太小则宿主开销吃掉吞吐，太大则交互响应变钝。
* @author xw
*/

#define ARKVM_MIN_ARENA      4096u

int arkvm_init(arkvm_vm *vm, const arkvm_port_t *port, void *port_ctx,
               void *arena, arkvm_u32 size)
{
    arkvm_u8 *p = (arkvm_u8 *)arena;
    arkvm_u32 i;

    if (vm == 0 || arena == 0 || size < ARKVM_MIN_ARENA) {
        return ARKVM_ERR;
    }
    for (i = 0; i < sizeof(*vm); i++) {
        ((arkvm_u8 *)vm)[i] = 0u;
    }
    vm->arena = p;
    vm->size = size;
    vm->base_va = ARKVM_DEFAULT_BASE;
    vm->heap_start = vm->base_va;
    vm->brk = vm->base_va;
    vm->heap_limit = vm->base_va;
    vm->stack_top = vm->base_va + size;
    vm->port = port;
    vm->port_ctx = port_ctx;
    vm->arch = ARKVM_ARCH_RV32I;
    vm->flags = ARKVM_CAP_MISALIGNED;
    vm->running = 0u;
    vm->strict_align = 0u;
    vm->wx_strict = 0u;
    return 0;
}

void arkvm_reset(arkvm_vm *vm)
{
    arkvm_u32 i;

    if (vm == 0) {
        return;
    }
    for (i = 0; i < 32; i++) {
        vm->gpr[i] = 0u;
    }
    for (i = 0; i < sizeof(vm->fault); i++) {
        ((arkvm_u8 *)&vm->fault)[i] = 0u;
    }
    for (i = 0; i < sizeof(vm->st); i++) {
        ((arkvm_u8 *)&vm->st)[i] = 0u;
    }
    vm->pc = 0u;
    vm->brk = vm->heap_start;
    vm->heap_limit = vm->guard_lo;
    vm->exec_seg_count = 0u;
    vm->exit_code = 0u;
    vm->image_size = 0u;
    vm->image_end = 0u;
    vm->slice = 0u;
    vm->running = 0u;
}

int arkvm_step(arkvm_vm *vm)
{
    /* 实现在 exec.c；这里只做入口校验，保持 ABI 稳定 */
    return arkvm_step_impl(vm);
}

int arkvm_run(arkvm_vm *vm, arkvm_u32 slice_insns)
{
    arkvm_u32 n;

    if (vm == 0 || !vm->running) {
        return ARKVM_ERR;
    }
    if (slice_insns == 0u) {
        return ARKVM_OK;
    }
    vm->st.slices++;
    for (n = 0; n < slice_insns; n++) {
        int rc = arkvm_step_impl(vm);
        if (rc != ARKVM_OK) {
            if (rc == ARKVM_TRAP) {
                arkvm_report_fault(vm);
            }
            return rc;
        }
    }
    if (vm->port != 0 && vm->port->yield != 0) {
        vm->st.yields++;
        vm->port->yield(vm->port_ctx, vm->st.insns);
    }
    return ARKVM_OK;
}

/* ===== core/exec.c ===== */
/**
* @file exec.c
* @brief RV32I 取指-译码-执行：41 条指令的语义全集
* @details 语义纪律（与 docs/指令语义与陷阱表.md 一一对应）
*
*          * 全程无符号算术：C 的有符号溢出是 UB，优化器会据此删分支。
*            需要"有符号"的地方只在比较与除法处显式转 int32。
*          * 移位量取低 5 位；`<<`/`>>` 的右操作数永远 < 32。
*          * 除零：商 -1、余 = 被除数；INT_MIN / -1 溢出：商 INT_MIN、余 0。
*          * jalr 目标清 bit0；jal/jalr/branch 目标不对齐 4 立即陷阱。
*          * lui/auipc 只用高 20 位；auipc 的基址是本条指令的 pc（不是 pc+4）。
*          * sw/sh/sb 只写对应字节数（mem_write 按 len 搬运）。
*          * fence / fence.i 是 no-op：gcc 的正常序言会发它们，误报非法指令会让
*            每个函数都崩。
*          * 未知 opcode / 非法 funct 组合一律 ILLEGAL，并保留指令字供反汇编定位。
* @author xw
*/

/* ---------------------------------------------------------------- 立即数 */

static inline arkvm_u32 sext(arkvm_u32 v, unsigned bits)
{
    return (arkvm_u32)((arkvm_i32)(v << (32u - bits)) >> (32u - bits));
}

static inline arkvm_u32 imm_i(arkvm_u32 i) { return sext(i >> 20, 12); }

static inline arkvm_u32 imm_s(arkvm_u32 i)
{
    return sext(((i >> 25) << 5) | ((i >> 7) & 0x1Fu), 12);
}

static inline arkvm_u32 imm_b(arkvm_u32 i)
{
    arkvm_u32 v = (((i >> 31) & 1u) << 12) | (((i >> 7) & 1u) << 11) |
                  (((i >> 25) & 0x3Fu) << 5) | (((i >> 8) & 0xFu) << 1);
    return sext(v, 13);
}

static inline arkvm_u32 imm_u(arkvm_u32 i) { return i & 0xFFFFF000u; }

static inline arkvm_u32 imm_j(arkvm_u32 i)
{
    arkvm_u32 v = (((i >> 31) & 1u) << 20) | (((i >> 12) & 0xFFu) << 12) |
                  (((i >> 20) & 1u) << 11) | (((i >> 21) & 0x3FFu) << 1);
    return sext(v, 21);
}

/* ---------------------------------------------------------------- 访存辅助 */

static int load_u(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, int sign, arkvm_u32 *out)
{
    arkvm_u8 b[4];
    arkvm_u32 v;
    int rc = arkvm_mem_read(vm, addr, len, b);
    if (rc != 0) {
        return rc;
    }
    v = (arkvm_u32)b[0];
    if (len > 1u) {
        v |= (arkvm_u32)b[1] << 8;
    }
    if (len > 2u) {
        v |= (arkvm_u32)b[2] << 16;
        v |= (arkvm_u32)b[3] << 24;
    }
    if (sign) {
        v = sext(v, len * 8u);
    }
    *out = v;
    return 0;
}

static int store_u(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, arkvm_u32 val)
{
    arkvm_u8 b[4];
    b[0] = (arkvm_u8)(val & 0xFFu);
    b[1] = (arkvm_u8)((val >> 8) & 0xFFu);
    b[2] = (arkvm_u8)((val >> 16) & 0xFFu);
    b[3] = (arkvm_u8)((val >> 24) & 0xFFu);
    return arkvm_mem_write(vm, addr, len, b);
}

/* ---------------------------------------------------------------- 单步 */

int arkvm_step_impl(arkvm_vm *vm)
{
    arkvm_u32 inst, op, rd, rs1, rs2, f3, f7, imm, next, tmp;

    if (!vm->running) {
        return ARKVM_ERR;
    }
    if (arkvm_fetch(vm, &inst) != 0) {
        vm->fault.inst = 0u;   /* 取指就失败：没有指令字可留 */
        return ARKVM_TRAP;
    }
    vm->fault.inst = inst;

    if ((inst & 3u) != 3u) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL_NOCOMPRESSED, vm->pc);
    }

    vm->st.insns++;
    op = inst & 0x7Fu;
    rd = (inst >> 7) & 0x1Fu;
    f3 = (inst >> 12) & 0x7u;
    rs1 = (inst >> 15) & 0x1Fu;
    rs2 = (inst >> 20) & 0x1Fu;
    f7 = (inst >> 25) & 0x7Fu;
    next = vm->pc + 4u;

    switch (op) {
    case 0x37: /* LUI */
        vm->gpr[rd] = imm_u(inst);
        arkvm_hit(vm, INS_LUI);
        break;

    case 0x17: /* AUIPC */
        vm->gpr[rd] = vm->pc + imm_u(inst);
        arkvm_hit(vm, INS_AUIPC);
        break;

    case 0x6F: /* JAL */
        imm = imm_j(inst);
        tmp = vm->pc + imm;
        if ((tmp & 3u) != 0u) {
            return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, tmp);
        }
        vm->gpr[rd] = next;
        next = tmp;
        arkvm_hit(vm, INS_JAL);
        break;

    case 0x67: /* JALR */
        if (f3 != 0u) {
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
        }
        imm = imm_i(inst);
        tmp = (vm->gpr[rs1] + imm) & ~1u;
        if ((tmp & 3u) != 0u) {
            return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, tmp);
        }
        vm->gpr[rd] = next;
        next = tmp;
        arkvm_hit(vm, INS_JALR);
        break;

    case 0x63: /* BRANCH */
        imm = imm_b(inst);
        switch (f3) {
        case 0u: tmp = (vm->gpr[rs1] == vm->gpr[rs2]); arkvm_hit(vm, INS_BEQ); break;
        case 1u: tmp = (vm->gpr[rs1] != vm->gpr[rs2]); arkvm_hit(vm, INS_BNE); break;
        case 4u: tmp = ((arkvm_i32)vm->gpr[rs1] < (arkvm_i32)vm->gpr[rs2]); arkvm_hit(vm, INS_BLT); break;
        case 5u: tmp = ((arkvm_i32)vm->gpr[rs1] >= (arkvm_i32)vm->gpr[rs2]); arkvm_hit(vm, INS_BGE); break;
        case 6u: tmp = (vm->gpr[rs1] < vm->gpr[rs2]); arkvm_hit(vm, INS_BLTU); break;
        case 7u: tmp = (vm->gpr[rs1] >= vm->gpr[rs2]); arkvm_hit(vm, INS_BGEU); break;
        default:
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
        }
        if (tmp) {
            tmp = vm->pc + imm;
            if ((tmp & 3u) != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, tmp);
            }
            next = tmp;
        }
        break;

    case 0x03: /* LOAD */
        imm = imm_i(inst);
        tmp = vm->gpr[rs1] + imm;
        switch (f3) {
        case 0u: if (load_u(vm, tmp, 1u, 1, &tmp) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_LB); break;
        case 1u: if (load_u(vm, tmp, 2u, 1, &tmp) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_LH); break;
        case 2u: if (load_u(vm, tmp, 4u, 0, &tmp) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_LW); break;
        case 4u: if (load_u(vm, tmp, 1u, 0, &tmp) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_LBU); break;
        case 5u: if (load_u(vm, tmp, 2u, 0, &tmp) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_LHU); break;
        default:
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
        }
        vm->gpr[rd] = tmp;
        break;

    case 0x23: /* STORE */
        imm = imm_s(inst);
        tmp = vm->gpr[rs1] + imm;
        switch (f3) {
        case 0u: if (store_u(vm, tmp, 1u, vm->gpr[rs2]) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_SB); break;
        case 1u: if (store_u(vm, tmp, 2u, vm->gpr[rs2]) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_SH); break;
        case 2u: if (store_u(vm, tmp, 4u, vm->gpr[rs2]) != 0) return ARKVM_TRAP; arkvm_hit(vm, INS_SW); break;
        default:
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
        }
        break;

    case 0x13: /* OP-IMM */
        imm = imm_i(inst);
        switch (f3) {
        case 0u: vm->gpr[rd] = vm->gpr[rs1] + imm; arkvm_hit(vm, INS_ADDI); break;
        case 2u: vm->gpr[rd] = ((arkvm_i32)vm->gpr[rs1] < (arkvm_i32)imm) ? 1u : 0u; arkvm_hit(vm, INS_SLTI); break;
        case 3u: vm->gpr[rd] = (vm->gpr[rs1] < imm) ? 1u : 0u; arkvm_hit(vm, INS_SLTIU); break;
        case 4u: vm->gpr[rd] = vm->gpr[rs1] ^ imm; arkvm_hit(vm, INS_XORI); break;
        case 6u: vm->gpr[rd] = vm->gpr[rs1] | imm; arkvm_hit(vm, INS_ORI); break;
        case 7u: vm->gpr[rd] = vm->gpr[rs1] & imm; arkvm_hit(vm, INS_ANDI); break;
        case 1u: /* SLLI */
            if (f7 != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            vm->gpr[rd] = vm->gpr[rs1] << (imm & 0x1Fu);
            arkvm_hit(vm, INS_SLLI);
            break;
        case 5u:
            if (f7 == 0u) {
                vm->gpr[rd] = vm->gpr[rs1] >> (imm & 0x1Fu);
                arkvm_hit(vm, INS_SRLI);
            } else if (f7 == 0x20u) {
                vm->gpr[rd] = (arkvm_u32)((arkvm_i32)vm->gpr[rs1] >> (imm & 0x1Fu));
                arkvm_hit(vm, INS_SRAI);
            } else {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            break;
        default:
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
        }
        break;

    case 0x33: /* OP */
        switch (f3) {
        case 0u:
            if (f7 == 0u) {
                vm->gpr[rd] = vm->gpr[rs1] + vm->gpr[rs2];
                arkvm_hit(vm, INS_ADD);
            } else if (f7 == 0x20u) {
                vm->gpr[rd] = vm->gpr[rs1] - vm->gpr[rs2];
                arkvm_hit(vm, INS_SUB);
            } else {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            break;
        case 1u:
            if (f7 != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            vm->gpr[rd] = vm->gpr[rs1] << (vm->gpr[rs2] & 0x1Fu);
            arkvm_hit(vm, INS_SLL);
            break;
        case 2u:
            if (f7 != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            vm->gpr[rd] = ((arkvm_i32)vm->gpr[rs1] < (arkvm_i32)vm->gpr[rs2]) ? 1u : 0u;
            arkvm_hit(vm, INS_SLT);
            break;
        case 3u:
            if (f7 != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            vm->gpr[rd] = (vm->gpr[rs1] < vm->gpr[rs2]) ? 1u : 0u;
            arkvm_hit(vm, INS_SLTU);
            break;
        case 4u:
            if (f7 != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            vm->gpr[rd] = vm->gpr[rs1] ^ vm->gpr[rs2];
            arkvm_hit(vm, INS_XOR);
            break;
        case 5u:
            if (f7 == 0u) {
                vm->gpr[rd] = vm->gpr[rs1] >> (vm->gpr[rs2] & 0x1Fu);
                arkvm_hit(vm, INS_SRL);
            } else if (f7 == 0x20u) {
                vm->gpr[rd] = (arkvm_u32)((arkvm_i32)vm->gpr[rs1] >> (vm->gpr[rs2] & 0x1Fu));
                arkvm_hit(vm, INS_SRA);
            } else {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            break;
        case 6u:
            if (f7 != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            vm->gpr[rd] = vm->gpr[rs1] | vm->gpr[rs2];
            arkvm_hit(vm, INS_OR);
            break;
        case 7u:
            if (f7 != 0u) {
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
            }
            vm->gpr[rd] = vm->gpr[rs1] & vm->gpr[rs2];
            arkvm_hit(vm, INS_AND);
            break;
        default:
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
        }
        break;

    case 0x0F: /* MISC-MEM */
        if (f3 == 0u) {
            arkvm_hit(vm, INS_FENCE);
        } else if (f3 == 1u) {
            arkvm_hit(vm, INS_FENCE_I);
        } else {
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
        }
        break;

    case 0x73: /* SYSTEM */
        imm = inst >> 20;
        if (imm == 0u) {
            arkvm_hit(vm, INS_ECALL);
            vm->pc = next;
            return arkvm_syscall(vm);
        }
        if (imm == 1u) {
            arkvm_hit(vm, INS_EBREAK);
            return (int)arkvm_trap(vm, ARKVM_FAULT_EBREAK, vm->pc);
        }
        return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);

    default:
        return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, vm->pc);
    }

    vm->pc = next;
    vm->gpr[0] = 0u;   /* x0 恒 0：任何 rd==0 的写在这里被抹掉 */
    return ARKVM_OK;
}

/* ===== core/mem.c ===== */
/**
* @file mem.c
* @brief guest 访存：唯一的三个入口（读/写/取指），全部做边界检查
* @details 设计要点
*
*          1) 边界判断只用一次无符号减法：
*                 (addr - base_va) > size - len
*             这样 addr 低到回绕、addr+len 溢出的情况都被同一句覆盖，
*             不会出现"首地址在内、末尾越界"的半通路径。
*          2) 非对齐访存在这里用字节拆装（RISC-V 允许实现支持非对齐）；
*             strict_align 档改成报陷阱，用于负对照。
*          3) 栈红区是 arena 内部的一段"洞"：任何访问落在 [guard_lo, guard_hi)
*             都报 STACK_OVERFLOW，而不是 LOAD_OOB——诊断要能一眼分辨"栈溢出"
*             和"野指针"，否则两类缺陷会被同一句日志吞掉。
*          4) 取指额外做 W^X 检查（wx_strict 档）：pc 必须落在某个 PT_LOAD
*             可执行段里，防止数据区被当代码跑。
* @author xw
*/

/* ---------------------------------------------------------------- 内部 */

static inline int range_ok(const arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len)
{
    if (len > vm->size) {
        return 0;
    }
    return (arkvm_u32)(addr - vm->base_va) <= (vm->size - len);
}

static inline int in_guard(const arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len)
{
    if (vm->guard_hi <= vm->guard_lo) {
        return 0;
    }
    /* [addr, addr+len) 与 [lo, hi) 相交 ⇔ addr < hi && addr+len > lo
     * 两个比较都写成无符号减法，addr/lo 相差极大时不会因回绕给出假相交。 */
    return (arkvm_u32)(addr - vm->guard_lo) < (vm->guard_hi - vm->guard_lo) ||
           (arkvm_u32)(vm->guard_lo - addr) < len;
}

void *arkvm_guest_ptr(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 len)
{
    if (!range_ok(vm, va, len) || in_guard(vm, va, len)) {
        return 0;
    }
    return (void *)(vm->arena + (va - vm->base_va));
}

/* ---------------------------------------------------------------- 读 */

int arkvm_mem_read(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, void *dst)
{
    arkvm_u8 *p;

    vm->st.loads++;
    if (in_guard(vm, addr, len)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_STACK_OVERFLOW, addr);
    }
    if (!range_ok(vm, addr, len)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_LOAD_OOB, addr);
    }
    if (vm->strict_align && (addr & (len - 1u)) != 0u) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_LOAD, addr);
    }

    /* 小端宿主：按字节搬即天然正确，对齐与否走同一条路（M5 再按宽度优化） */
    p = vm->arena + (addr - vm->base_va);
    {
        arkvm_u8 *d = (arkvm_u8 *)dst;
        arkvm_u32 i;
        for (i = 0; i < len; i++) {
            d[i] = p[i];
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- 写 */

int arkvm_mem_write(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, const void *src)
{
    arkvm_u8 *p;
    const arkvm_u8 *s = (const arkvm_u8 *)src;
    arkvm_u32 i;

    vm->st.stores++;
    if (in_guard(vm, addr, len)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_STACK_OVERFLOW, addr);
    }
    if (!range_ok(vm, addr, len)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_STORE_OOB, addr);
    }
    if (vm->strict_align && (addr & (len - 1u)) != 0u) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_STORE, addr);
    }

    p = vm->arena + (addr - vm->base_va);
    for (i = 0; i < len; i++) {
        p[i] = s[i];
    }
    return 0;
}

/* ---------------------------------------------------------------- 取指 */

int arkvm_fetch(arkvm_vm *vm, arkvm_u32 *out)
{
    arkvm_u32 i;

    if ((vm->pc & 3u) != 0u) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, vm->pc);
    }
    if (!range_ok(vm, vm->pc, 4u)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_FETCH_OOB, vm->pc);
    }
    if (in_guard(vm, vm->pc, 4u)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_STACK_OVERFLOW, vm->pc);
    }
    if (vm->wx_strict) {
        int ok = 0;
        for (i = 0; i < vm->exec_seg_count; i++) {
            if (vm->pc >= vm->exec_seg[i].lo && vm->pc + 4u <= vm->exec_seg[i].hi) {
                ok = 1;
                break;
            }
        }
        if (!ok) {
            return (int)arkvm_trap(vm, ARKVM_FAULT_FETCH_OOB, vm->pc);
        }
    }
    {
        const arkvm_u8 *p = vm->arena + (vm->pc - vm->base_va);
        *out = (arkvm_u32)p[0] | ((arkvm_u32)p[1] << 8) |
               ((arkvm_u32)p[2] << 16) | ((arkvm_u32)p[3] << 24);
    }
    return 0;
}

/* ---------------------------------------------------------------- 工具 */

arkvm_u32 arkvm_crc32(const void *buf, arkvm_u32 len)
{
    const arkvm_u8 *p = (const arkvm_u8 *)buf;
    arkvm_u32 crc = 0xFFFFFFFFu;
    arkvm_u32 i, b;

    for (i = 0; i < len; i++) {
        crc ^= p[i];
        for (b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (arkvm_u32)(-(arkvm_i32)(crc & 1u)));
        }
    }
    return ~crc;
}

arkvm_u32 arkvm_strnlen_local(const char *s, arkvm_u32 max)
{
    arkvm_u32 n = 0;
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

/* ===== core/syscall.c ===== */
/**
* @file syscall.c
* @brief ecall 分发：arkvm ABI（a7=服务号，a6=子命令，a0..a5=参数）
* @details 三条纪律
*
*          1) 指针先校验再翻译。核心服务（write/read/log）由 core 用
*             arkvm_guest_ptr() 换成宿主直指针后交给 port；core 从不把
*             guest 地址直接交给宿主。
*          2) 宿主自定义段（0x10..0x3F）原样转发 guest 值——那一段的指针语义
*             是 port 自己定的，port 用 arkvm_guest_ptr() 自己校验。文档里写死
*             这条，避免两侧都以为自己校验过。
*          3) 错误码统一「0 成功 / 负 errno」；服务号不存在回 -ENOSYS，
*             不陷阱——应用可以用能力探测（发一次看返回值）来降级，
*             这比"跑一半崩掉"对跨板兼容更有价值。
* @author xw
*/

/* ---------------------------------------------------------------- 辅助 */

static arkvm_i32 port_svc(arkvm_vm *vm, arkvm_u32 nr, arkvm_u32 sub,
                          const arkvm_word_t *args, arkvm_u32 *out)
{
    if (vm->port == 0 || vm->port->svc == 0) {
        return ARKVM_ENOSYS;
    }
    return vm->port->svc(vm->port_ctx, nr, sub, args, out);
}

static int copy_out(arkvm_vm *vm, arkvm_u32 va, const void *src, arkvm_u32 len)
{
    void *p = arkvm_guest_ptr(vm, va, len);
    if (p == 0) {
        return 0;
    }
    {
        const arkvm_u8 *s = (const arkvm_u8 *)src;
        arkvm_u8 *d = (arkvm_u8 *)p;
        arkvm_u32 i;
        for (i = 0; i < len; i++) {
            d[i] = s[i];
        }
    }
    return 1;
}

/** @brief 取 guest C 字符串（限长）；失败返回 0 */
static const char *guest_cstr(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 max)
{
    arkvm_u32 n;
    arkvm_u8 *p;

    if (max == 0u) {
        return 0;
    }
    p = (arkvm_u8 *)arkvm_guest_ptr(vm, va, 1u);
    if (p == 0) {
        return 0;
    }
    for (n = 0; n < max; n++) {
        if ((arkvm_u32)(va - vm->base_va) + n >= vm->size) {
            return 0;
        }
        if (p[n] == 0u) {
            return (const char *)p;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- 分发 */

int arkvm_syscall(arkvm_vm *vm)
{
    arkvm_u32 nr = vm->gpr[ARKVM_REG_A7];
    arkvm_u32 sub = vm->gpr[ARKVM_REG_A6];
    arkvm_u32 a[6];
    arkvm_u32 out = 0;
    arkvm_i32 rc;
    int i;

    vm->st.ecalls++;
    for (i = 0; i < 6; i++) {
        a[i] = vm->gpr[ARKVM_REG_A0 + (arkvm_u32)i];
    }

    switch (nr) {
    case ARKVM_SYS_EXIT:
        vm->exit_code = a[0] & 0xFFu;
        vm->running = 0;
        return ARKVM_EXIT;

    case ARKVM_SYS_WRITE: {
        void *p = arkvm_guest_ptr(vm, a[1], a[2]);
        if (a[2] != 0u && p == 0) {
            rc = ARKVM_EFAULT;
            break;
        }
        if (a[0] != 1u && a[0] != 2u) {
            rc = ARKVM_EBADF;
            break;
        }
        if (vm->port == 0 || vm->port->console_write == 0) {
            rc = ARKVM_ENOSYS;
            break;
        }
        rc = vm->port->console_write(vm->port_ctx, a[0], (const arkvm_u8 *)p, a[2]);
        break;
    }

    case ARKVM_SYS_READ: {
        void *p = arkvm_guest_ptr(vm, a[1], a[2]);
        arkvm_word_t hargs[6];
        if (a[2] != 0u && p == 0) {
            rc = ARKVM_EFAULT;
            break;
        }
        hargs[0] = a[0];
        hargs[1] = (arkvm_word_t)p;   /* port 收到的已经是宿主指针 */
        hargs[2] = a[2];
        rc = port_svc(vm, nr, sub, hargs, &out);
        break;
    }

    case ARKVM_SYS_SBRK: {
        arkvm_u32 delta = a[0];
        arkvm_u32 nb;
        if ((arkvm_i32)delta >= 0) {
            nb = vm->brk + delta;
            if (nb < vm->brk || nb > vm->heap_limit) {
                rc = ARKVM_ENOMEM;
                break;
            }
        } else {
            arkvm_u32 back = 0u - delta;
            if (back > vm->brk - vm->heap_start) {
                rc = ARKVM_ENOMEM;
                break;
            }
            nb = vm->brk - back;
        }
        out = vm->brk;
        vm->brk = nb;
        rc = 0;
        break;
    }

    case ARKVM_SYS_CLOCK_US: {
        arkvm_u64 t;
        if (vm->port == 0 || vm->port->time_us == 0) {
            rc = ARKVM_ENOSYS;
            break;
        }
        t = vm->port->time_us(vm->port_ctx);
        out = (arkvm_u32)(t >> 32);
        rc = (arkvm_i32)(arkvm_u32)t;
        break;
    }

    case ARKVM_SYS_LOG: {
        const char *tag = guest_cstr(vm, a[1], 32u);
        const char *msg = guest_cstr(vm, a[2], 512u);
        arkvm_word_t hargs[6];
        if (tag == 0 || msg == 0) {
            rc = ARKVM_EFAULT;
            break;
        }
        hargs[0] = a[0];
        hargs[1] = (arkvm_word_t)tag;
        hargs[2] = (arkvm_word_t)msg;
        rc = port_svc(vm, nr, sub, hargs, &out);
        break;
    }

    case ARKVM_SYS_VMINFO: {
        arkvm_vminfo_t info;
        arkvm_u32 want = sizeof(info);
        arkvm_u32 n = a[1] < want ? a[1] : want;
        arkvm_u32 k;
        for (k = 0; k < sizeof(info); k++) {
            ((arkvm_u8 *)&info)[k] = 0u;
        }
        info.magic = ARKVM_VMINFO_MAGIC;
        info.abi = ARKVM_ABI_VERSION;
        info.arch = vm->arch;
        info.flags = vm->flags;
        info.arena_size = vm->size;
        info.image_size = vm->image_size;
        info.stack_size = vm->stack_size;
        info.insn_count = vm->st.insns;
        for (k = 0; k < 24u && vm->name[k] != 0u; k++) {
            info.name[k] = (char)vm->name[k];
        }
        if (n != 0u && copy_out(vm, a[0], &info, n) == 0) {
            rc = ARKVM_EFAULT;
            break;
        }
        rc = (arkvm_i32)want;
        break;
    }

    case ARKVM_SYS_SLEEP_US:
    case ARKVM_SYS_YIELD: {
        arkvm_word_t hargs[6];
        for (i = 0; i < 6; i++) {
            hargs[i] = (arkvm_word_t)a[i];
        }
        rc = port_svc(vm, nr, sub, hargs, &out);
        break;
    }

    default:
        if (nr >= ARKVM_SYS_HOST_BASE && nr <= ARKVM_SYS_HOST_LAST) {
            /* 宿主段：参数原样转发（指针语义由 port 定义，port 自己校验） */
            arkvm_word_t wargs[6];
            for (i = 0; i < 6; i++) {
                wargs[i] = (arkvm_word_t)a[i];
            }
            rc = port_svc(vm, nr, sub, wargs, &out);
        } else {
            rc = ARKVM_ENOSYS;
        }
        break;
    }

    vm->gpr[ARKVM_REG_A0] = (arkvm_u32)rc;
    vm->gpr[ARKVM_REG_A1] = out;
    vm->gpr[0] = 0u;
    return ARKVM_OK;
}

/* ===== core/image.c ===== */
/**
* @file image.c
* @brief ELF32(RISC-V) 装载、栈与 argv 构造、.arkvm 容器头校验
* @details 两遍法：先把所有 PT_LOAD 校验完（要么全装、要么一个字节都不写），
*          第二遍才真写。窗口里可能还留着上一次的残段——半装进去的程序
*          比装不上更危险（它会跑，但跑的是两份代码拼起来的东西）。
*
*          栈按 Linux 约定构造：
*              sp → [argc][argv0..argvN-1][0][envp 0][字符串...]
*          crt0 只需读 a0/a1 就能拿到 argc/argv，与既有 Ark RTOS ELF 档同源。
*
*          栈底与堆顶之间留红区（默认 1 KB）：堆增长被 heap_limit 挡住，
*          栈溢出落进红区报 STACK_OVERFLOW，而不是悄悄踩坏别的段。
* @author xw
*/

#define ELF_EHDR_SIZE   52u
#define ELF_PHDR_SIZE   32u
#define ELF_E_TYPE_EXEC 2u
#define ELF_E_MACH_RV   243u
#define PT_LOAD         1u
#define PT_INTERP       3u
#define PF_X            1u

enum arkvm_image_err {
    IMG_ERR_PARAM = -1,
    IMG_ERR_FORMAT = -2,
    IMG_ERR_CLASS = -3,
    IMG_ERR_FLAGS = -4,
    IMG_ERR_SEG = -5,
    IMG_ERR_ENTRY = -6,
    IMG_ERR_INTERP = -7,
    IMG_ERR_SIZE = -8,
    IMG_ERR_STACK = -9
};

static arkvm_u32 le32(const arkvm_u8 *p)
{
    return (arkvm_u32)p[0] | ((arkvm_u32)p[1] << 8) |
           ((arkvm_u32)p[2] << 16) | ((arkvm_u32)p[3] << 24);
}

static arkvm_u32 le16(const arkvm_u8 *p)
{
    return (arkvm_u32)p[0] | ((arkvm_u32)p[1] << 8);
}

static void wr32(arkvm_u8 *p, arkvm_u32 v)
{
    p[0] = (arkvm_u8)(v & 0xFFu);
    p[1] = (arkvm_u8)((v >> 8) & 0xFFu);
    p[2] = (arkvm_u8)((v >> 16) & 0xFFu);
    p[3] = (arkvm_u8)((v >> 24) & 0xFFu);
}

static void set_name(arkvm_vm *vm, const char *path)
{
    const char *base = path;
    const char *p;
    arkvm_u32 i;

    for (p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    for (i = 0; i < sizeof(vm->name) - 1u && base[i] != '\0'; i++) {
        vm->name[i] = (arkvm_u8)base[i];
    }
    vm->name[i] = 0u;
}

/* ---------------------------------------------------------------- 栈 */

static int build_stack(arkvm_vm *vm, const arkvm_boot_t *boot)
{
    arkvm_u32 sp = vm->stack_top;
    arkvm_u32 addrs[16];
    arkvm_u32 n = 0;
    arkvm_u32 i, len;
    arkvm_u8 *node;

    if (vm->guard_hi + 256u >= sp) {
        return IMG_ERR_STACK;
    }
    if (boot != 0 && boot->argc > 0) {
        n = (arkvm_u32)boot->argc;
        if (n > 16u) {
            n = 16u;
        }
    }
    if (n == 0u) {
        /* 没有参数也给一个 argv[0]（"app"），crt0 不必写特例 */
        n = 1u;
    }

    /* 字符串从栈顶往下摆 */
    for (i = 0; i < n; i++) {
        const char *s = (boot != 0 && boot->argv != 0 && i < (arkvm_u32)boot->argc) ?
                        boot->argv[i] : "app";
        len = arkvm_strnlen_local(s, 960u);
        if (len + 1u > sp - vm->guard_hi) {
            return IMG_ERR_STACK;
        }
        sp -= len + 1u;
        node = vm->arena + (sp - vm->base_va);
        {
            arkvm_u32 k;
            for (k = 0; k < len; k++) {
                node[k] = (arkvm_u8)s[k];
            }
            node[len] = 0u;
        }
        addrs[i] = sp;
    }

    /* 对齐到 8，摆 argv 数组与 envp */
    sp &= ~7u;
    if (sp <= vm->guard_hi + 64u) {
        return IMG_ERR_STACK;
    }
    /* 需要 n+3 个字：argc、argv[n]、argv 终止 0、envp 终止 0。
       少算一个会让最后一个字写进最长/最低那串参数的首字节（曾实测
       argv 最后一个参数变成空串，且是否复现取决于栈指针对齐）。 */
    if ((n + 3u) * 4u >= sp - vm->guard_hi) {
        return IMG_ERR_STACK;
    }
    sp -= (n + 3u) * 4u;
    /* sp: [argc][argv0..argvN-1][0][envp0=0] */
    wr32(vm->arena + (sp - vm->base_va), n);
    for (i = 0; i < n; i++) {
        wr32(vm->arena + (sp - vm->base_va) + 4u + i * 4u, addrs[i]);
    }
    wr32(vm->arena + (sp - vm->base_va) + 4u + n * 4u, 0u);
    wr32(vm->arena + (sp - vm->base_va) + 8u + n * 4u, 0u);

    vm->gpr[ARKVM_REG_SP] = sp;
    vm->gpr[ARKVM_REG_A0] = n;
    vm->gpr[ARKVM_REG_A1] = sp + 4u;
    return 0;
}

/* ---------------------------------------------------------------- ELF */

int arkvm_load_elf(arkvm_vm *vm, const void *elfp, arkvm_u32 len, const arkvm_boot_t *boot)
{
    const arkvm_u8 *elf = (const arkvm_u8 *)elfp;
    arkvm_u32 phoff, phentsize, phnum, entry, entry_flag;
    arkvm_u32 i, k;
    arkvm_u32 end = 0;
    arkvm_u32 stack_size, guard_size;
    int rc;

    if (vm == 0 || elf == 0 || len < ELF_EHDR_SIZE) {
        return IMG_ERR_PARAM;
    }
    if (le32(elf) != 0x464C457Fu) {              /* \x7fELF */
        return IMG_ERR_FORMAT;
    }
    if (elf[4] != 1u || elf[5] != 1u || elf[6] != 1u) {  /* ELFCLASS32 / LE / ver1 */
        return IMG_ERR_CLASS;
    }
    if (le16(elf + 16) != ELF_E_TYPE_EXEC || le16(elf + 18) != ELF_E_MACH_RV) {
        return IMG_ERR_CLASS;
    }
    entry_flag = le32(elf + 36);
    if ((entry_flag & 0x7u) != 0u) {   /* RVC=1、float ABI 非 0 都拒 */
        return IMG_ERR_FLAGS;
    }

    entry = le32(elf + 24);
    phoff = le32(elf + 28);
    phentsize = le16(elf + 42);
    phnum = le16(elf + 44);
    if (phentsize != ELF_PHDR_SIZE || phnum == 0u || phnum > 16u) {
        return IMG_ERR_FORMAT;
    }
    if (phoff > len || phnum * ELF_PHDR_SIZE > len - phoff) {
        return IMG_ERR_FORMAT;
    }

    arkvm_reset(vm);
    /* base_va 必须先定，后面所有边界与栈顶都按它算 */
    vm->base_va = (boot != 0 && boot->base_va != 0u) ? boot->base_va : ARKVM_DEFAULT_BASE;
    if ((vm->base_va & 3u) != 0u || vm->base_va > 0xFFFFFFFFu - vm->size) {
        return IMG_ERR_PARAM;
    }
    stack_size = (boot != 0 && boot->stack_size != 0u) ? boot->stack_size : 8192u;
    guard_size = (boot != 0 && boot->guard_size != 0u) ? boot->guard_size : 1024u;
    stack_size = (stack_size + 15u) & ~15u;
    guard_size = (guard_size + 15u) & ~15u;
    if (stack_size + guard_size + 1024u >= vm->size) {
        return IMG_ERR_STACK;
    }
    vm->stack_size = stack_size;
    vm->stack_top = (vm->base_va + vm->size) & ~15u;
    vm->guard_hi = vm->stack_top - stack_size;
    vm->guard_lo = vm->guard_hi - guard_size;
    vm->heap_start = vm->base_va;
    vm->heap_limit = vm->guard_lo;
    vm->wx_strict = (boot != 0 && boot->wx_strict != 0u) ? 1u : 0u;

    /* 第一遍：只校验 */
    for (i = 0; i < phnum; i++) {
        const arkvm_u8 *ph = elf + phoff + i * ELF_PHDR_SIZE;
        arkvm_u32 type = le32(ph);
        arkvm_u32 off = le32(ph + 4);
        arkvm_u32 vaddr = le32(ph + 8);
        arkvm_u32 filesz = le32(ph + 16);
        arkvm_u32 memsz = le32(ph + 20);
        arkvm_u32 wend;

        if (type == PT_INTERP) {
            return IMG_ERR_INTERP;
        }
        if (type != PT_LOAD) {
            continue;
        }
        /* memsz == 0：链接器在 .data 为空时仍会吐一个空 PT_LOAD（vaddr 常是 0）。
           它不占任何 guest 地址，跳过校验，否则"没有全局变量的应用"一律 IMG_SEG。 */
        if (memsz == 0u) {
            continue;
        }
        if (filesz > memsz || off > len || filesz > len - off) {
            return IMG_ERR_FORMAT;
        }
        if (vaddr < vm->base_va || memsz > vm->size) {
            return IMG_ERR_SEG;
        }
        if ((arkvm_u32)(vaddr - vm->base_va) > vm->size - memsz) {
            return IMG_ERR_SEG;
        }
        wend = vaddr + memsz;
        if (wend > vm->guard_lo) {
            return IMG_ERR_SEG;
        }
        if (wend > end) {
            end = wend;
        }
        if ((le32(ph + 24) & PF_X) != 0u) {
            if (vm->exec_seg_count >= ARKVM_MAX_EXEC_SEG) {
                return IMG_ERR_SEG;
            }
            vm->exec_seg[vm->exec_seg_count].lo = vaddr;
            vm->exec_seg[vm->exec_seg_count].hi = wend;
            vm->exec_seg_count++;
        }
    }
    if (entry < vm->base_va || (entry & 3u) != 0u ||
        (arkvm_u32)(entry - vm->base_va) >= vm->size) {
        return IMG_ERR_ENTRY;
    }
    if (vm->wx_strict) {
        int ok = 0;
        for (k = 0; k < vm->exec_seg_count; k++) {
            if (entry >= vm->exec_seg[k].lo && entry < vm->exec_seg[k].hi) {
                ok = 1;
            }
        }
        if (!ok) {
            return IMG_ERR_ENTRY;
        }
    }

    vm->heap_start = (end + 3u) & ~3u;
    if (vm->heap_start < vm->base_va) {
        vm->heap_start = vm->base_va;
    }
    if (vm->heap_start >= vm->guard_lo) {
        return IMG_ERR_SIZE;
    }
    vm->brk = vm->heap_start;

    /* 第二遍：真写（先清 bss，再拷 filesz） */
    for (i = 0; i < phnum; i++) {
        const arkvm_u8 *ph = elf + phoff + i * ELF_PHDR_SIZE;
        arkvm_u32 off = le32(ph + 4);
        arkvm_u32 vaddr = le32(ph + 8);
        arkvm_u32 filesz = le32(ph + 16);
        arkvm_u32 memsz = le32(ph + 20);
        arkvm_u8 *dst;
        arkvm_u32 j;

        if (le32(ph) != PT_LOAD || memsz == 0u) {
            continue;
        }
        dst = vm->arena + (vaddr - vm->base_va);
        for (j = 0; j < memsz; j++) {
            dst[j] = 0u;
        }
        for (j = 0; j < filesz; j++) {
            dst[j] = elf[off + j];
        }
    }

    vm->image_end = end;
    vm->image_size = end - vm->base_va;
    vm->pc = entry;
    vm->running = 1u;
    vm->gpr[0] = 0u;
    if (boot != 0 && boot->argc > 0 && boot->argv != 0) {
        set_name(vm, boot->argv[0]);
    } else {
        set_name(vm, "app");
    }

    rc = build_stack(vm, boot);
    if (rc != 0) {
        vm->running = 0u;
        return rc;
    }
    return 0;
}

/* ---------------------------------------------------------------- .arkvm 容器 */

#define ARKV_MAGIC  0x564B5241u   /* 'A''R''K''V' 小端 */
#define ARKV_HDR_CRC_OFF 60u      /* 头部自校验字段偏移 */

/** @brief CRC-32 的增量步进（与 arkvm_crc32 同一多项式，供分段计算头部用） */
static arkvm_u32 crc32_step(arkvm_u32 crc, const arkvm_u8 *p, arkvm_u32 n)
{
    arkvm_u32 i, b;

    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (b = 0; b < 8u; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (arkvm_u32)(-(arkvm_i32)(crc & 1u)));
        }
    }
    return crc;
}

int arkvm_pack_check(const void *imgp, arkvm_u32 len, arkvm_u32 *elf_off)
{
    const arkvm_u8 *img = (const arkvm_u8 *)imgp;
    arkvm_u32 elf_len, crc, arch, abi_min, ram_kb, hdr_len;

    if (img == 0 || len < 128u) {
        return IMG_ERR_PARAM;
    }
    if (le32(img) != ARKV_MAGIC || le16(img + 4) != 1u) {
        return IMG_ERR_FORMAT;
    }
    hdr_len = le16(img + 6);
    if (hdr_len < 128u || hdr_len > len) {
        return IMG_ERR_FORMAT;
    }
    /* 头部自校验：hdr_crc 字段本身按 0 参与计算，覆盖整个 hdr_len。
       有了它，头部任何一个字节被改（含 name/保留区）都会在装载前被拒；
       只靠"逐字段范围检查"是挡不住 ram_kb 改成另一个合法值的。 */
    {
        static const arkvm_u8 zero4[4] = { 0u, 0u, 0u, 0u };
        arkvm_u32 crc = 0xFFFFFFFFu;
        crc = crc32_step(crc, img, ARKV_HDR_CRC_OFF);
        crc = crc32_step(crc, zero4, 4u);
        crc = crc32_step(crc, img + ARKV_HDR_CRC_OFF + 4u,
                         hdr_len - ARKV_HDR_CRC_OFF - 4u);
        if (~crc != le32(img + ARKV_HDR_CRC_OFF)) {
            return IMG_ERR_FORMAT;
        }
    }
    elf_len = le32(img + 8);
    if (elf_len == 0u || elf_len > len - hdr_len) {
        return IMG_ERR_SIZE;
    }
    crc = le32(img + 12);
    if (arkvm_crc32(img + hdr_len, elf_len) != crc) {
        return IMG_ERR_FORMAT;
    }
    arch = le32(img + 16);
    abi_min = le32(img + 20);
    if (arch != ARKVM_ARCH_RV32I && arch != ARKVM_ARCH_RV32IM) {
        return IMG_ERR_FLAGS;
    }
    if (abi_min > ARKVM_ABI_VERSION) {
        return IMG_ERR_FLAGS;
    }
    /* ram_kb：应用声明的最低 RAM 需求（KB）。0 = 未声明。
       合理性区间 4 KB..4 MB —— 低于 4 KB 装不下任何带栈的映像，
       高于 4 MB 已经超出本 VM 的 arena 设计目标，两者都按"头部损坏"拒。 */
    ram_kb = le32(img + 24);
    if (ram_kb != 0u && (ram_kb < 4u || ram_kb > 4096u)) {
        return IMG_ERR_FLAGS;
    }
    if (elf_off != 0) {
        *elf_off = hdr_len;
    }
    return 0;
}

/* ===== core/trap.c ===== */
/**
* @file trap.c
* @brief 陷阱命名与遗言：把 vm->fault 变成宿主能读懂的一行
* @details 现场快照在报陷阱时才拷（hot path 上只写 4 个字），
*          因为陷阱是终点，多花 128 字节拷贝不影响任何性能读数。
* @author xw
*/

const char *arkvm_fault_name(arkvm_u32 code)
{
    switch (code) {
    case ARKVM_FAULT_NONE: return "none";
    case ARKVM_FAULT_ILLEGAL: return "illegal";
    case ARKVM_FAULT_ILLEGAL_NOCOMPRESSED: return "illegal-nocompressed";
    case ARKVM_FAULT_MISALIGN_FETCH: return "misalign-fetch";
    case ARKVM_FAULT_MISALIGN_LOAD: return "misalign-load";
    case ARKVM_FAULT_MISALIGN_STORE: return "misalign-store";
    case ARKVM_FAULT_FETCH_OOB: return "fetch-oob";
    case ARKVM_FAULT_LOAD_OOB: return "load-oob";
    case ARKVM_FAULT_STORE_OOB: return "store-oob";
    case ARKVM_FAULT_ECALL_BAD: return "ecall-bad";
    case ARKVM_FAULT_STACK_OVERFLOW: return "stack-overflow";
    case ARKVM_FAULT_EBREAK: return "ebreak";
    case ARKVM_FAULT_HOST_ERROR: return "host-error";
    default: return "unknown";
    }
}

void arkvm_report_fault(arkvm_vm *vm)
{
    int i;

    vm->fault.snapshot_valid = 1u;
    for (i = 0; i < 32; i++) {
        vm->fault.gpr[i] = vm->gpr[i];
    }
    if (vm->port != 0 && vm->port->fault != 0) {
        vm->port->fault(vm->port_ctx, &vm->fault);
    }
}
