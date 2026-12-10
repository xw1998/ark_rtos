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
#if ARKVM_TRACE
    /* 有轨迹回调才宣称支持轨迹：没有它 CAP_TRACE 是空头支票，guest 读 vminfo 会信。
       反之 ARKVM_TRACE=0 档整块不编，flags 与 M5 收口完全一致。 */
    if (port != 0 && port->trace != 0) {
        vm->flags |= ARKVM_CAP_TRACE;
    }
#endif
    vm->running = 0u;
    vm->strict_align = 0u;
    vm->wx_strict = 0u;
    vm->abi = ARKVM_ABI_ARKVM;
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
    vm->blocked = 0u;
    vm->mmap_top = 0u;
    for (i = 0; i < LX_NOSYS_SLOTS; i++) {
        vm->lx_nosys_nr[i] = 0u;
        vm->lx_nosys_cnt[i] = 0u;
    }
    vm->lx_nosys_total = 0u;
    vm->lx_resv = 0u;
}

int arkvm_step(arkvm_vm *vm)
{
    /* 实现在 exec.c；这里只做入口校验，保持 ABI 稳定 */
    return arkvm_step_impl(vm);
}

int arkvm_run(arkvm_vm *vm, arkvm_u32 slice_insns)
{
    arkvm_u32 n;
    int rc;

    if (vm == 0 || !vm->running) {
        return ARKVM_ERR;
    }
    if (slice_insns == 0u) {
        return ARKVM_OK;
    }
    vm->st.slices++;
    (void)n;
    rc = arkvm_run_burst(vm, slice_insns);
    if (rc != ARKVM_OK) {
        if (rc == ARKVM_TRAP) {
            arkvm_report_fault(vm);
        }
        return rc;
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
* @brief RV32I 取指-译码-执行：41 条指令的语义全集 + M5 热路径改造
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
*
*          M5 改造（判据 docs/M5-判据冻结.md，读数 docs/体积与性能基线.md）：
*          1) **热循环本地化 + 偏移空间**：循环内不再每步算 `pc - base_va`，改成
*             维护一个 `off`（= pc 相对 arena 起点的偏移），pc 只在对外可见的
*             现场（陷阱、服务、退出）才写回。insns / loads / stores 三个计数器
*             与 arena 指针同样取进局部变量。计数口径与优化前逐位相同
*             （`traps` 仍是"先计数后判陷阱"）。
*          2) **取指快窗口**：`fhi` 是"这个窗口内取指一定安全"的上界，`fok` 是
*             独立的开关位。二者成立时直接 `ld4a(ar + off)`，否则退回
*             `arkvm_fetch`（陷阱口径与 mem.c 一字不差）。
*             坑：一开始想用"`fhi = 0xFFFFFFFF` 表示永不命中"，但判据是
*             `off <= fhi` —— 哨兵方向反了，结果是**永远命中**，三种本该走慢
*             路径的情况（非 4 对齐起点、`wx_strict` 档、栈红区压到最低地址）
*             全部被绕过单测才抓到。所以禁用超窗口只能用独立布尔位，不能用
*             窗口值本身表达。
*          3) **按需译码**：`RD/RS1/RS2/F3/F7` 都是一次移位+掩码，改成就地取用，
*             不再每步预先拆出 6 个局部变量（省的是寄存器压力与几条冗余指令）。
*          4) **对齐整字访存**：仅在 `strict_align == 0` 且地址 4 对齐时走
*             `ld4a/st4a`（宿主上的普通整字读写），其余仍按字节；边界与红区
*             判定次序、陷阱码与 mem.c 完全一致。`ARKVM_NO_ALIGN4` 可整档关回。
*          5) **超指令（融合）**：`lui`/`addi` 之后紧跟"用同一寄存器做基址"的
*             `lw`/`sw` 合成一次分派。融合时 insns 加 2、两条覆盖命中都记、
*             陷阱归第二条。`ARKVM_NO_FUSE` 可整档关回。
*          6) **`addi` 快速路径**：`op == 0x13 && f3 == 0`（最热的一条算术）
*             在进 40 路跳转表之前就地完成，省掉整张表的比较链。
*
*          实测被否掉的三项（读数见 docs/体积与性能基线.md §M5，均按交替 A/B）：
*          computed-goto 线程化分派 0.998×、后继条件分支就地融合 0.992×、
*          `-O3` 0.976× —— 都退回原样，不留"也许有用"的死代码。
*
*          纪律：快路径只允许"更快地做同一件事"；一旦某个检查不成立，一律退回
*          mem.c / exec 慢路径，让陷阱码与出错现场跟优化前一致。
*
*          M5b（判据 docs/M5b-判据冻结.md）：`ARKVM_TRACE=1` 档在"解码完成、执行之前"
*          调一次 port->trace。回调指针在分片入口取一次，循环里只剩一次判空；
*          `ARKVM_TRACE=0` 档整块不编，与 M5 收口的热循环逐字节相同。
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

/* ---------------------------------------------------------------- 内存搬运 */

static inline arkvm_u32 ld4p(const arkvm_u8 *p)
{
    return (arkvm_u32)p[0] | ((arkvm_u32)p[1] << 8) |
           ((arkvm_u32)p[2] << 16) | ((arkvm_u32)p[3] << 24);
}

static inline void st4p(arkvm_u8 *p, arkvm_u32 v)
{
    p[0] = (arkvm_u8)(v & 0xFFu);
    p[1] = (arkvm_u8)((v >> 8) & 0xFFu);
    p[2] = (arkvm_u8)((v >> 16) & 0xFFu);
    p[3] = (arkvm_u8)((v >> 24) & 0xFFu);
}

/*
 * 对齐整字访问：地址满足 4 字节对齐且宿主是小端时，交给编译器的整字搬运
 * （x86/ARM 上是单条 mov/ldr），省掉 ld4p/st4p 的 4 次字节访问。
 * 语义不变：调用点必须自己保证 4 字节对齐（未对齐时仍走 ld4p/st4p）。
 * 大端宿主没有对应指令语义优势，直接退回逐字节版本。
 */
#if defined(__GNUC__) && defined(__BYTE_ORDER__) && \
    (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) && !defined(ARKVM_NO_ALIGN4)
static inline arkvm_u32 ld4a(const arkvm_u8 *p)
{
    arkvm_u32 v;
    __builtin_memcpy(&v, p, sizeof v);
    return v;
}

static inline void st4a(arkvm_u8 *p, arkvm_u32 v)
{
    __builtin_memcpy(p, &v, sizeof v);
}
#else
static inline arkvm_u32 ld4a(const arkvm_u8 *p) { return ld4p(p); }
static inline void st4a(arkvm_u8 *p, arkvm_u32 v) { st4p(p, v); }
#endif

/* ---------------------------------------------------------------- 保留集 */

/*
 * 保留集失效（RV32A，M4c 欠账 D 关闭）：规范允许"同 hart 的普通存储不使保留
 * 失效"，但那样 `lr.w [p]` 之后写同一地址、再 `sc.w [p]` 仍会成功 —— 多 hart /
 * 多实例下这是错的语义。这里在每次 guest 存储时清掉与目标地址相同的保留
 * （更保守，规范允许 sc.w 伪失败）。sc.w 自己的存储不会走到这里：它在调用前
 * 已把保留清了。
 *
 * `ARKVM_NO_ATOMIC` 档没有 lr/sc，整块不编，默认档之外零代价。
 */
static inline void resv_clear(arkvm_vm *vm, arkvm_u32 addr)
{
#if defined(ARKVM_NO_ATOMIC)
    (void)vm;
    (void)addr;
#else
    /* lx_resv 存的是"地址 + 1"，0 表示无保留；addr 回绕到 0 时不会误清 */
    if (vm->lx_resv != 0u && (arkvm_u32)(addr + 1u) == vm->lx_resv) {
        vm->lx_resv = 0u;
    }
#endif
}

/* ---------------------------------------------------------------- 慢路径 */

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
    resv_clear(vm, addr);
    return arkvm_mem_write(vm, addr, len, b);
}

#if !defined(ARKVM_NO_COMPRESSED)

/* ---------------------------------------------------------------- RVC 解压 */

/*
 * 16 位压缩指令 → 等价的 32 位指令（M4c）。
 *
 * 纪律：解压只做"换一种写法表达同一条指令"，不引入任何新语义。产物一律落在
 * RV32IM 既有的 opcode/funct 分支上，因此 exec 里不需要"压缩专用"执行路径 ——
 * 解压完就当普通 32 位指令跑，陷阱码、访存检查、计数器口径全部复用。
 *
 * 编码按规范的象限（inst[1:0]）与 funct3（inst[15:13]）逐格展开。本档没实现的
 * （F/D 浮点、RV32 下的保留编码、C.EBREAK）返回 0，由调用点报 ILLEGAL ——
 * 不猜近似语义，也不把不认识的编码当 nop 滑过去。
 */
static arkvm_u32 c_i(arkvm_u32 op, arkvm_u32 rd, arkvm_u32 f3, arkvm_u32 rs1, arkvm_u32 imm)
{
    return ((imm & 0xFFFu) << 20) | ((rs1 & 31u) << 15) | ((f3 & 7u) << 12) |
           ((rd & 31u) << 7) | (op & 0x7Fu);
}

static arkvm_u32 c_r(arkvm_u32 op, arkvm_u32 rd, arkvm_u32 f3, arkvm_u32 rs1,
                     arkvm_u32 rs2, arkvm_u32 f7)
{
    return ((f7 & 0x7Fu) << 25) | ((rs2 & 31u) << 20) | ((rs1 & 31u) << 15) |
           ((f3 & 7u) << 12) | ((rd & 31u) << 7) | (op & 0x7Fu);
}

static arkvm_u32 c_s(arkvm_u32 op, arkvm_u32 f3, arkvm_u32 rs1, arkvm_u32 rs2, arkvm_u32 imm)
{
    return (((imm >> 5) & 0x7Fu) << 25) | ((rs2 & 31u) << 20) | ((rs1 & 31u) << 15) |
           ((f3 & 7u) << 12) | ((imm & 0x1Fu) << 7) | (op & 0x7Fu);
}

static arkvm_u32 c_b(arkvm_u32 f3, arkvm_u32 rs1, arkvm_u32 rs2, arkvm_u32 imm)
{
    arkvm_u32 v = imm & 0x1FFFu;
    return (((v >> 12) & 1u) << 31) | (((v >> 5) & 0x3Fu) << 25) | ((rs2 & 31u) << 20) |
           ((rs1 & 31u) << 15) | ((f3 & 7u) << 12) | (((v >> 1) & 0xFu) << 8) |
           (((v >> 11) & 1u) << 7) | 0x63u;
}

static arkvm_u32 c_j(arkvm_u32 rd, arkvm_u32 imm)
{
    arkvm_u32 v = imm & 0x1FFFFFu;
    return (((v >> 20) & 1u) << 31) | (((v >> 1) & 0x3FFu) << 21) |
           (((v >> 11) & 1u) << 20) | (((v >> 12) & 0xFFu) << 12) |
           ((rd & 31u) << 7) | 0x6Fu;
}

/* C.J / C.JAL 的 12 位立即数（bit0 恒 0） */
static arkvm_u32 c_imm_j(arkvm_u32 h)
{
    arkvm_u32 v = (((h >> 12) & 1u) << 11) | (((h >> 11) & 1u) << 4) |
                  (((h >> 9) & 3u) << 8) | (((h >> 8) & 1u) << 10) |
                  (((h >> 7) & 1u) << 6) | (((h >> 6) & 1u) << 7) |
                  (((h >> 3) & 7u) << 1) | (((h >> 2) & 1u) << 5);
    return sext(v, 12);
}

/* C.BEQZ / C.BNEZ 的 9 位立即数 */
static arkvm_u32 c_imm_b(arkvm_u32 h)
{
    arkvm_u32 v = (((h >> 12) & 1u) << 8) | (((h >> 10) & 3u) << 3) |
                  (((h >> 5) & 3u) << 6) | (((h >> 3) & 3u) << 1) |
                  (((h >> 2) & 1u) << 5);
    return sext(v, 9);
}

/* C.ADDI / C.LI / C.ANDI / C.LUI 共用的 6 位有符号立即数 */
static arkvm_u32 c_imm6(arkvm_u32 h)
{
    return sext((((h >> 12) & 1u) << 5) | ((h >> 2) & 0x1Fu), 6);
}

/**
* @brief 16 位压缩指令解压成 32 位；返回 0 表示非法/本档未实现
* @param h 低 16 位是指令字（高位随便，函数只看低 16 位）
*/
arkvm_u32 arkvm_decompress16(arkvm_u32 h)
{
    arkvm_u32 q = h & 3u;
    arkvm_u32 f3 = (h >> 13) & 7u;
    arkvm_u32 rd = (h >> 7) & 31u;
    arkvm_u32 rdp = ((h >> 2) & 7u) + 8u;
    arkvm_u32 rs1p = ((h >> 7) & 7u) + 8u;

    h &= 0xFFFFu;

    if (q == 0u) {
        /* 象限 0：压栈型（rd' / rs1' 只到 x8..x15），无浮点档 */
        switch (f3) {
        case 0u: {              /* C.ADDI4SPN：nzuimm = 0 是保留编码 */
            arkvm_u32 u = (((h >> 11) & 3u) << 4) | (((h >> 7) & 0xFu) << 6) |
                          (((h >> 6) & 1u) << 2) | (((h >> 5) & 1u) << 3);
            if (u == 0u) {
                return 0u;
            }
            return c_i(0x13u, rdp, 0u, 2u, u);
        }
        case 2u: {              /* C.LW */
            arkvm_u32 u = (((h >> 10) & 7u) << 3) | (((h >> 6) & 1u) << 2) |
                          (((h >> 5) & 1u) << 6);
            return c_i(0x03u, rdp, 2u, rs1p, u);
        }
        case 6u: {              /* C.SW */
            arkvm_u32 u = (((h >> 10) & 7u) << 3) | (((h >> 6) & 1u) << 2) |
                          (((h >> 5) & 1u) << 6);
            return c_s(0x23u, 2u, rs1p, rdp, u);
        }
        default:                /* C.FLD/C.FLW/C.FSD/C.FSW 与保留编码 */
            return 0u;
        }
    }

    if (q == 1u) {
        switch (f3) {
        case 0u:                /* C.NOP / C.ADDI */
            return c_i(0x13u, rd, 0u, rd, c_imm6(h));
        case 1u:                /* C.JAL（RV32） */
            return c_j(1u, c_imm_j(h));
        case 2u:                /* C.LI */
            return c_i(0x13u, rd, 0u, 0u, c_imm6(h));
        case 3u:
            if (rd == 2u) {     /* C.ADDI16SP */
                arkvm_u32 v = (((h >> 12) & 1u) << 9) | (((h >> 6) & 1u) << 4) |
                              (((h >> 5) & 1u) << 6) | (((h >> 3) & 3u) << 7) |
                              (((h >> 2) & 1u) << 5);
                if (v == 0u) {
                    return 0u;
                }
                return c_i(0x13u, 2u, 0u, 2u, sext(v, 10));
            }
            {                   /* C.LUI：nzimm = 0 是保留编码 */
                arkvm_u32 v = (((h >> 12) & 1u) << 5) | ((h >> 2) & 0x1Fu);
                if (v == 0u) {
                    return 0u;
                }
                return ((sext(v, 6) & 0xFFFFFu) << 12) | ((rd & 31u) << 7) | 0x37u;
            }
        case 4u: {
            /* 象限 1 的 funct3=100 按 inst[11:10] 分两组：
               00/01/10 = C.SRLI/C.SRAI/C.ANDI（rd' 在 inst[9:7]，
               inst[4:2] 是 shamt / imm[4:0]）；
               11       = C.SUB/C.XOR/C.OR/C.AND（bit12 必须为 0，
               opsel 在 inst[6:5]，rs2' 在 inst[4:2]；bit12=1 是 RV64 档）。
               注意不要用 rdp：rdp 取的是 inst[4:2]，那是象限 0 的位段。 */
            arkvm_u32 f2 = (h >> 10) & 3u;
            if (f2 == 3u) {
                arkvm_u32 f2b = (h >> 5) & 3u;
                arkvm_u32 rs2p = ((h >> 2) & 7u) + 8u;
                if (((h >> 12) & 1u) != 0u) {
                    return 0u;          /* bit12=1 是 RV64 的 C.SUBW/C.ADDW 档 */
                }
                if (f2b == 0u) {        /* C.SUB */
                    return c_r(0x33u, rs1p, 0u, rs1p, rs2p, 0x20u);
                }
                return c_r(0x33u, rs1p, (f2b == 1u) ? 4u : (f2b == 2u) ? 6u : 7u,
                           rs1p, rs2p, 0u);
            }
            if (f2 == 2u) {             /* C.ANDI */
                return c_i(0x13u, rs1p, 7u, rs1p, c_imm6(h));
            }
            if (((h >> 12) & 1u) != 0u) {
                return 0u;              /* RV32 下 shamt[5]=1 是保留 */
            }
            return c_r(0x13u, rs1p, 5u, rs1p, (h >> 2) & 31u,
                       (f2 == 0u) ? 0x00u : 0x20u);   /* C.SRLI / C.SRAI */
        }
        case 5u:                /* C.J */
            return c_j(0u, c_imm_j(h));
        case 6u:                /* C.BEQZ */
            return c_b(0u, rs1p, 0u, c_imm_b(h));
        default:                /* C.BNEZ */
            return c_b(1u, rs1p, 0u, c_imm_b(h));
        }
    }

    if (q == 2u) {
        switch (f3) {
        case 0u:                /* C.SLLI */
            if (((h >> 12) & 1u) != 0u) {
                return 0u;
            }
            return c_r(0x13u, rd, 1u, rd, (h >> 2) & 31u, 0u);
        case 2u: {              /* C.LWSP */
            arkvm_u32 u = (((h >> 12) & 1u) << 5) | (((h >> 4) & 7u) << 2) |
                          (((h >> 2) & 3u) << 6);
            if (rd == 0u) {
                return 0u;
            }
            return c_i(0x03u, rd, 2u, 2u, u);
        }
        case 4u: {
            arkvm_u32 rs2 = (h >> 2) & 31u;
            if (((h >> 12) & 1u) == 0u) {
                if (rs2 == 0u) {
                    if (rd == 0u) {
                        return 0u;
                    }
                    return c_i(0x67u, 0u, 0u, rd, 0u);      /* C.JR */
                }
                return c_r(0x33u, rd, 0u, 0u, rs2, 0u);    /* C.MV */
            }
            if (rs2 == 0u) {
                if (rd == 0u) {
                    return 0u;                             /* C.EBREAK：不做 */
                }
                return c_i(0x67u, 1u, 0u, rd, 0u);         /* C.JALR */
            }
            return c_r(0x33u, rd, 0u, rd, rs2, 0u);        /* C.ADD */
        }
        case 6u: {              /* C.SWSP */
            arkvm_u32 u = (((h >> 9) & 0xFu) << 2) | (((h >> 7) & 3u) << 6);
            return c_s(0x23u, 2u, 2u, (h >> 2) & 31u, u);
        }
        default:                /* C.FLDSP/C.FLWSP/C.FSDSP/C.FSWSP */
            return 0u;
        }
    }

    return 0u;                  /* 象限 3 不存在 */
}

#endif /* !ARKVM_NO_COMPRESSED：关档时整块解压表不进镜像 */

/* ---------------------------------------------------------------- 热循环 */

/**
* @brief 连续执行 n 条指令
* @details 循环体是本文件唯一的热点。
*
*          **偏移空间**：循环里只有 `off = 当前指令的虚拟地址 - base_va`，
*          不再每步维护 `pc`。取指、访存、跳转目标全部在偏移空间比较与寻址
*          （arena 基址固定 4 对齐，见 `ARKVM_DEFAULT_BASE`），`pc` 只在陷阱、
*          服务、`auipc`、`jal/jalr` 写返回地址这类真正需要虚拟地址的地方用
*          `PC()` 现算。这样每条指令少一次 `pc - bva`、少一次 `pc = next`。
*
*          计数器（insns/loads/stores）留寄存器，只在"要调用会读它们的外部函数"
*          （陷阱、服务、慢路径）之前写回 vm；`traps` 不进本地，直接写 vm。
*/
int arkvm_run_burst(arkvm_vm *vm, arkvm_u32 n)
{
    arkvm_u32 *g = vm->gpr;
    arkvm_u8 *ar = vm->arena;
    const arkvm_u32 bva = vm->base_va;                  /* 恒 4 对齐 */
    const arkvm_u32 sz = vm->size;
    const arkvm_u32 glo = vm->guard_lo - bva;           /* 红区窗口（偏移空间） */
    const arkvm_u32 gspan = (vm->guard_hi > vm->guard_lo)
                                ? (vm->guard_hi - vm->guard_lo) : 0u;
    const arkvm_u32 wx = vm->wx_strict;
    const arkvm_u32 sa = vm->strict_align;
    arkvm_u32 off = vm->pc - bva;
    /*
     * 取指快窗口：把"在界 + 不在栈红区 + 可执行"这三件事在 burst 入口算成一个
     * 区间 [0, fhi]，循环里只剩一次无符号比较。红区把窗口从上方截断（红区之上
     * 的偏移一律走 arkvm_fetch 慢路径）；wx_strict 档同样整体退回慢路径，安全优先。
     * 起始 pc 不是 4 的倍数时窗口也作废，让 arkvm_fetch 去报 MISALIGN_FETCH。
     */
    const arkvm_u32 fhi_lim = vm->size - 4u;
    const arkvm_u32 early_off = vm->pc - vm->base_va;
    arkvm_u32 fhi;
    arkvm_u32 fok = 1u;               /* 0 = 快窗口整体禁用（只走 arkvm_fetch） */
    arkvm_u32 cnt = vm->st.insns;
    arkvm_u32 lds = vm->st.loads;
    arkvm_u32 sts = vm->st.stores;
    arkvm_u32 k;
#if ARKVM_TRACE
    /* 轨迹回调只在本片入口取一次：循环里是一条"指针非空则调用"的判空，
       TRACE=0 档整块不编（默认档热循环逐字节不变，见 M5b 判据 T6）。 */
    void (*const trac)(void *, const arkvm_trace_rec_t *) =
        ((vm->flags & ARKVM_CAP_TRACE) != 0u && vm->port != 0
         && vm->port->trace != 0) ? vm->port->trace : 0;
#endif

    fhi = fhi_lim;
    if (gspan != 0u) {
        if (glo < 4u) {
            fok = 0u;                 /* 红区压到最低地址：整窗作废 */
            fhi = 0u;
        } else if ((glo - 4u) < fhi) {
            fhi = glo - 4u;           /* 红区之上不可取指：窗口上沿截断 */
        }
    }
    if (wx != 0u || (early_off & (ARKVM_FETCH_ALIGN - 1u)) != 0u) {
        fok = 0u;                     /* 必须走 arkvm_fetch 才能报出正确陷阱 */
        fhi = 0u;
    }

#define RD  ((inst >> 7) & 0x1Fu)
#define RS1 ((inst >> 15) & 0x1Fu)
#define RS2 ((inst >> 20) & 0x1Fu)
#define F3  ((inst >> 12) & 0x7u)
#define F7  ((inst >> 25) & 0x7Fu)
#define PC() (bva + off)
#define IN_RANGE(t, len) ((arkvm_u32)(t) <= (sz - (len)))
#define IN_GUARD(t, len)                                                        \
    (gspan != 0u && (((arkvm_u32)((t) - glo) < gspan) ||                        \
                     ((arkvm_u32)(glo - (t)) < (len))))

/*
 * LD4/ST4：偏移 4 字节对齐时走单次整字访问（x86/ARM 一条指令），否则退回
 * 逐字节版本。语义完全相同，只是把 ld4p/st4p 的 4 次字节访问收成 1 次。
 */
#define LD4(o) ((((arkvm_u32)(o) & 3u) == 0u) ? ld4a(ar + (o)) : ld4p(ar + (o)))
#define ST4(o, v)                                                               \
    do {                                                                        \
        if (((arkvm_u32)(o) & 3u) == 0u) {                                       \
            st4a(ar + (o), (v));                                                \
        } else {                                                                \
            st4p(ar + (o), (v));                                                \
        }                                                                       \
    } while (0)

#define VM_SYNC()                                                               \
    do {                                                                        \
        vm->pc = bva + off;                                                     \
        vm->st.insns = cnt;                                                     \
        vm->st.loads = lds;                                                     \
        vm->st.stores = sts;                                                    \
    } while (0)

#define VM_RELOAD()                                                             \
    do {                                                                        \
        off = vm->pc - bva;                                                     \
        cnt = vm->st.insns;                                                     \
        lds = vm->st.loads;                                                     \
        sts = vm->st.stores;                                                    \
    } while (0)

/*
 * 轨迹发射（M5b）：一条记录 = 一条指令。超指令融合会一口气执行两条，
 * 所以融合路径要再补一条，否则"轨迹条数 == insns"这条判据（T2）过不去
 * —— musl hello 就是这么抓出来的：191 条指令只有 190 条记录。
 */
#if ARKVM_TRACE
#define TRACE_EMIT(pc_off, inst_v, seq_v, len_v)                                \
    do {                                                                        \
        if (trac != 0) {                                                        \
            arkvm_trace_rec_t rec_;                                             \
            rec_.pc = bva + (pc_off);                                           \
            rec_.inst = (inst_v);                                               \
            rec_.seq = (seq_v);                                                 \
            rec_.len = (arkvm_u8)(len_v);                                       \
            rec_.pad[0] = 0u;                                                   \
            rec_.pad[1] = 0u;                                                   \
            rec_.pad[2] = 0u;                                                   \
            trac(vm->port_ctx, &rec_);                                          \
        }                                                                       \
    } while (0)
#else
#define TRACE_EMIT(pc_off, inst_v, seq_v, len_v) do { } while (0)
#endif

/*
 * 超指令：base 是第一条（lui/addi）算出的值，rd1 是它写的寄存器。
 * 命中则执行两条、off += 8 并 continue；未命中什么也不做。
 * 陷阱归第二条：把 fault.inst 置成 i2、vm->pc 置成下一条再走慢路径。
 */
#ifdef ARKVM_NO_FUSE
#define TRY_FUSE(base, rd1) do { } while (0)
#else
#define TRY_FUSE(base, rd1)                                                     \
    do {                                                                        \
        if (ilen == 4u && (off & 3u) == 0u && fok != 0u &&                     \
            (off + 4u) <= fhi) {                                               \
            arkvm_u32 i2 = ld4a(ar + (off + 4u));                               \
            arkvm_u32 op2 = i2 & 0x7Fu;                                         \
            if ((i2 & 3u) == 3u && (op2 == 0x03u || op2 == 0x23u) &&            \
                ((i2 >> 12) & 0x7u) == 2u &&                                    \
                ((i2 >> 15) & 0x1Fu) == (rd1)) {                                \
                arkvm_u32 rd2 = (i2 >> 7) & 0x1Fu;                              \
                arkvm_u32 a2;                                                   \
                if (op2 == 0x03u) {                                             \
                    if (rd2 != 0u) {                                            \
                        a2 = ((base) + sext(i2 >> 20, 12)) - bva;               \
                        TRACE_EMIT(off + 4u, i2, cnt, 4u);                      \
                        cnt++;                                                  \
                        arkvm_hit(vm, INS_LW);                                  \
                        if (!sa && IN_RANGE(a2, 4u) && !IN_GUARD(a2, 4u)) {     \
                            g[rd2] = LD4(a2);                                   \
                            lds++;                                              \
                        } else {                                                \
                            VM_SYNC();                                          \
                            vm->fault.inst = i2;                                \
                            vm->pc = bva + off + 4u;                            \
                            if (load_u(vm, bva + a2, 4u, 0, &val) != 0) {       \
                                return ARKVM_TRAP;                              \
                            }                                                   \
                            lds = vm->st.loads;                                 \
                            g[rd2] = val;                                       \
                        }                                                       \
                        off += 8u;                                              \
                        fused = 1u;                                             \
                    }                                                           \
                } else {                                                        \
                    arkvm_u32 v2 = g[(i2 >> 20) & 0x1Fu];                       \
                    a2 = ((base) + imm_s(i2)) - bva;                            \
                    TRACE_EMIT(off + 4u, i2, cnt, 4u);                          \
                    cnt++;                                                      \
                    arkvm_hit(vm, INS_SW);                                      \
                    if (!sa && IN_RANGE(a2, 4u) && !IN_GUARD(a2, 4u)) {         \
                        resv_clear(vm, bva + a2);                               \
                        ST4(a2, v2);                                            \
                        sts++;                                                  \
                    } else {                                                    \
                        VM_SYNC();                                              \
                        vm->fault.inst = i2;                                    \
                        vm->pc = bva + off + 4u;                                \
                        if (store_u(vm, bva + a2, 4u, v2) != 0) {               \
                            return ARKVM_TRAP;                                  \
                        }                                                       \
                        sts = vm->st.stores;                                    \
                    }                                                           \
                    off += 8u;                                                  \
                    fused = 1u;                                                 \
                }                                                               \
            }                                                                   \
        }                                                                       \
    } while (0)
#endif

    for (k = 0; k < n; k++) {
        arkvm_u32 inst, op, imm, noff, tmp, val;
        arkvm_u32 ilen;
        arkvm_u32 fused = 0u;

        /* ---- 取指：快路径直接拼装，任一检查不成立走 arkvm_fetch（陷阱口径唯一） */
        if (fok != 0u && off <= fhi) {
            /* fhi 已经保证 off+4 在界内；2 模 4 的起点只能用逐字节版本 */
            inst = ((off & 3u) == 0u) ? ld4a(ar + off) : ld4p(ar + off);
        } else {
            VM_SYNC();
            if (arkvm_fetch(vm, &inst, &ilen) != 0) {
                vm->fault.inst = 0u;   /* 取指失败：没有指令字可留 */
                return ARKVM_TRAP;
            }
        }
#if defined(ARKVM_NO_COMPRESSED)
        if ((inst & 3u) != 3u) {
            VM_SYNC();
            vm->fault.inst = inst;
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL_NOCOMPRESSED, PC());
        }
        ilen = 4u;
#else
        ilen = 4u;
        if ((inst & 3u) != 3u) {
            arkvm_u32 d = arkvm_decompress16(inst);
            if (d == 0u) {
                /* 非法/未实现的压缩编码：仍报 ILLEGAL，fault.inst 保留 16 位原文 */
                VM_SYNC();
                vm->fault.inst = inst & 0xFFFFu;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            inst = d;
            ilen = 2u;
        }
#endif

        op = inst & 0x7Fu;
        noff = off + ilen;
        TRACE_EMIT(off, inst, cnt, ilen);   /* 解码后、执行前；默认档是空语句 */
        cnt++;                      /* 陷阱也算"已执行到这条"：与优化前口径相同 */

        if (op == 0x13u && ((inst >> 12) & 7u) == 0u) {   /* ADDI rd, rs1, imm */
            if (RD != 0u) {
                g[RD] = g[RS1] + (arkvm_u32)sext(inst >> 20, 12u);
            }
            arkvm_hit(vm, INS_ADDI);
            off = noff;
            continue;
        }

        switch (op) {
        case 0x37: /* LUI */
            tmp = imm_u(inst);
            if (RD != 0u) {
                g[RD] = tmp;
                arkvm_hit(vm, INS_LUI);
                TRY_FUSE(tmp, RD);
                if (fused != 0u) {
                    continue;
                }
            }
            break;

        case 0x17: /* AUIPC */
            if (RD != 0u) {
                g[RD] = PC() + imm_u(inst);
            }
            arkvm_hit(vm, INS_AUIPC);
            break;

        case 0x6F: /* JAL */
            imm = imm_j(inst);
            tmp = off + imm;
            if ((tmp & (ARKVM_FETCH_ALIGN - 1u)) != 0u) {
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, bva + tmp);
            }
            if (RD != 0u) {
                g[RD] = bva + noff;
            }
            noff = tmp;
            arkvm_hit(vm, INS_JAL);
            break;

        case 0x67: /* JALR */
            if (F3 != 0u) {
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            imm = imm_i(inst);
            tmp = (g[RS1] + imm) & ~1u;
            if ((tmp & (ARKVM_FETCH_ALIGN - 1u)) != 0u) {
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, tmp);
            }
            if (RD != 0u) {
                g[RD] = bva + noff;
            }
            noff = tmp - bva;
            arkvm_hit(vm, INS_JALR);
            break;

        case 0x63: /* BRANCH */
            imm = imm_b(inst);
            switch (F3) {
            case 0u: tmp = (g[RS1] == g[RS2]); arkvm_hit(vm, INS_BEQ); break;
            case 1u: tmp = (g[RS1] != g[RS2]); arkvm_hit(vm, INS_BNE); break;
            case 4u: tmp = ((arkvm_i32)g[RS1] < (arkvm_i32)g[RS2]); arkvm_hit(vm, INS_BLT); break;
            case 5u: tmp = ((arkvm_i32)g[RS1] >= (arkvm_i32)g[RS2]); arkvm_hit(vm, INS_BGE); break;
            case 6u: tmp = (g[RS1] < g[RS2]); arkvm_hit(vm, INS_BLTU); break;
            case 7u: tmp = (g[RS1] >= g[RS2]); arkvm_hit(vm, INS_BGEU); break;
            default:
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            if (tmp) {
                tmp = off + imm;
                if ((tmp & (ARKVM_FETCH_ALIGN - 1u)) != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, bva + tmp);
                }
                noff = tmp;
            }
            break;

        case 0x03: { /* LOAD */
            arkvm_u32 toff;

            imm = imm_i(inst);
            toff = (g[RS1] + imm) - bva;
            switch (F3) {
            case 0u: /* LB */
                if (!sa && IN_RANGE(toff, 4u) && !IN_GUARD(toff, 4u)) {
                    val = sext(LD4(toff), 8u);
                    lds++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (load_u(vm, bva + toff, 1u, 1, &val) != 0) { return ARKVM_TRAP; }
                    lds = vm->st.loads;
                }
                if (RD != 0u) { g[RD] = val; }
                arkvm_hit(vm, INS_LB);
                break;
            case 1u: /* LH */
                if (!sa && IN_RANGE(toff, 4u) && !IN_GUARD(toff, 4u)) {
                    val = sext(LD4(toff), 16u);
                    lds++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (load_u(vm, bva + toff, 2u, 1, &val) != 0) { return ARKVM_TRAP; }
                    lds = vm->st.loads;
                }
                if (RD != 0u) { g[RD] = val; }
                arkvm_hit(vm, INS_LH);
                break;
            case 2u: /* LW */
                if (!sa && IN_RANGE(toff, 4u) && !IN_GUARD(toff, 4u)) {
                    val = LD4(toff);
                    lds++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (load_u(vm, bva + toff, 4u, 0, &val) != 0) { return ARKVM_TRAP; }
                    lds = vm->st.loads;
                }
                if (RD != 0u) { g[RD] = val; }
                arkvm_hit(vm, INS_LW);
                break;
            case 4u: /* LBU */
                if (!sa && IN_RANGE(toff, 4u) && !IN_GUARD(toff, 4u)) {
                    val = LD4(toff) & 0xFFu;
                    lds++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (load_u(vm, bva + toff, 1u, 0, &val) != 0) { return ARKVM_TRAP; }
                    lds = vm->st.loads;
                }
                if (RD != 0u) { g[RD] = val; }
                arkvm_hit(vm, INS_LBU);
                break;
            case 5u: /* LHU */
                if (!sa && IN_RANGE(toff, 4u) && !IN_GUARD(toff, 4u)) {
                    val = LD4(toff) & 0xFFFFu;
                    lds++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (load_u(vm, bva + toff, 2u, 0, &val) != 0) { return ARKVM_TRAP; }
                    lds = vm->st.loads;
                }
                if (RD != 0u) { g[RD] = val; }
                arkvm_hit(vm, INS_LHU);
                break;
            default:
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            break;
        }

        case 0x23: { /* STORE */
            arkvm_u32 toff;

            imm = imm_s(inst);
            toff = (g[RS1] + imm) - bva;
            switch (F3) {
            case 0u: /* SB */
                if (!sa && IN_RANGE(toff, 1u) && !IN_GUARD(toff, 1u)) {
                    resv_clear(vm, bva + toff);
                    ar[toff] = (arkvm_u8)(g[RS2] & 0xFFu);
                    sts++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (store_u(vm, bva + toff, 1u, g[RS2] & 0xFFu) != 0) { return ARKVM_TRAP; }
                    sts = vm->st.stores;
                }
                arkvm_hit(vm, INS_SB);
                break;
            case 1u: /* SH */
                if (!sa && IN_RANGE(toff, 2u) && !IN_GUARD(toff, 2u)) {
                    arkvm_u8 *q = (arkvm_u8 *)(ar + toff);
                    arkvm_u32 v2 = g[RS2];
                    resv_clear(vm, bva + toff);
                    q[0] = (arkvm_u8)(v2 & 0xFFu);
                    q[1] = (arkvm_u8)((v2 >> 8) & 0xFFu);
                    sts++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (store_u(vm, bva + toff, 2u, g[RS2] & 0xFFFFu) != 0) { return ARKVM_TRAP; }
                    sts = vm->st.stores;
                }
                arkvm_hit(vm, INS_SH);
                break;
            case 2u: /* SW */
                if (!sa && IN_RANGE(toff, 4u) && !IN_GUARD(toff, 4u)) {
                    resv_clear(vm, bva + toff);
                    ST4(toff, g[RS2]);
                    sts++;
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    if (store_u(vm, bva + toff, 4u, g[RS2]) != 0) { return ARKVM_TRAP; }
                    sts = vm->st.stores;
                }
                arkvm_hit(vm, INS_SW);
                break;
            default:
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            break;
        }

        case 0x13: /* OP-IMM */
            imm = imm_i(inst);
            switch (F3) {
            case 0u: /* ADDI */
                tmp = g[RS1] + imm;
                if (RD != 0u) {
                    g[RD] = tmp;
                    arkvm_hit(vm, INS_ADDI);
                    TRY_FUSE(tmp, RD);
                    if (fused != 0u) {
                        continue;
                    }
                }
                break;
            case 2u: if (RD != 0u) { g[RD] = ((arkvm_i32)g[RS1] < (arkvm_i32)imm) ? 1u : 0u; } arkvm_hit(vm, INS_SLTI); break;
            case 3u: if (RD != 0u) { g[RD] = (g[RS1] < imm) ? 1u : 0u; } arkvm_hit(vm, INS_SLTIU); break;
            case 4u: if (RD != 0u) { g[RD] = g[RS1] ^ imm; } arkvm_hit(vm, INS_XORI); break;
            case 6u: if (RD != 0u) { g[RD] = g[RS1] | imm; } arkvm_hit(vm, INS_ORI); break;
            case 7u: if (RD != 0u) { g[RD] = g[RS1] & imm; } arkvm_hit(vm, INS_ANDI); break;
            case 1u: /* SLLI */
                if (F7 != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (RD != 0u) { g[RD] = g[RS1] << (imm & 0x1Fu); }
                arkvm_hit(vm, INS_SLLI);
                break;
            case 5u:
                if (F7 == 0u) {
                    if (RD != 0u) { g[RD] = g[RS1] >> (imm & 0x1Fu); }
                    arkvm_hit(vm, INS_SRLI);
                } else if (F7 == 0x20u) {
                    if (RD != 0u) { g[RD] = (arkvm_u32)((arkvm_i32)g[RS1] >> (imm & 0x1Fu)); }
                    arkvm_hit(vm, INS_SRAI);
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                break;
            default:
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            break;

        case 0x33: /* OP */
            if (F7 == 0x01u) { /* M 扩展（M4c）：真 musl 二进制里乘法/除法是硬件指令 */
                arkvm_u32 a1 = g[RS1];
                arkvm_u32 b1 = g[RS2];
                switch (F3) {
                case 0u:            /* MUL：低 32 位 */
                    tmp = (arkvm_u32)((arkvm_u64)a1 * (arkvm_u64)b1);
                    arkvm_hit(vm, INS_MUL);
                    break;
                case 1u:            /* MULH：有符号×有符号的高 32 位 */
                    tmp = (arkvm_u32)(((arkvm_u64)(arkvm_i64)(arkvm_i32)a1 *
                                       (arkvm_u64)(arkvm_i64)(arkvm_i32)b1) >> 32);
                    arkvm_hit(vm, INS_MULH);
                    break;
                case 2u:            /* MULHSU：有符号×无符号 */
                    tmp = (arkvm_u32)(((arkvm_u64)(arkvm_i64)(arkvm_i32)a1 *
                                       (arkvm_u64)b1) >> 32);
                    arkvm_hit(vm, INS_MULHSU);
                    break;
                case 3u:            /* MULHU：无符号×无符号 */
                    tmp = (arkvm_u32)(((arkvm_u64)a1 * (arkvm_u64)b1) >> 32);
                    arkvm_hit(vm, INS_MULHU);
                    break;
                case 4u:            /* DIV：除零商 -1；INT_MIN/-1 商 INT_MIN（不触发 UB） */
                {
                    arkvm_i32 x = (arkvm_i32)a1;
                    arkvm_i32 y = (arkvm_i32)b1;
                    if (y == 0) {
                        tmp = 0xFFFFFFFFu;
                    } else if (x == (arkvm_i32)(-2147483647 - 1) && y == -1) {
                        tmp = 0x80000000u;
                    } else {
                        tmp = (arkvm_u32)(x / y);
                    }
                    arkvm_hit(vm, INS_DIV);
                    break;
                }
                case 5u:            /* DIVU */
                    tmp = (b1 == 0u) ? 0xFFFFFFFFu : (a1 / b1);
                    arkvm_hit(vm, INS_DIVU);
                    break;
                case 6u:            /* REM：除零余 = 被除数 */
                {
                    arkvm_i32 x = (arkvm_i32)a1;
                    arkvm_i32 y = (arkvm_i32)b1;
                    if (y == 0) {
                        tmp = a1;
                    } else if (x == (arkvm_i32)(-2147483647 - 1) && y == -1) {
                        tmp = 0u;
                    } else {
                        tmp = (arkvm_u32)(x % y);
                    }
                    arkvm_hit(vm, INS_REM);
                    break;
                }
                default:            /* REMU：除零余 = 被除数 */
                    tmp = (b1 == 0u) ? a1 : (a1 % b1);
                    arkvm_hit(vm, INS_REMU);
                    break;
                }
                if (RD != 0u) {
                    g[RD] = tmp;
                }
                break;
            }
            switch (F3) {
            case 0u:
                if (F7 == 0u) {
                    if (RD != 0u) { g[RD] = g[RS1] + g[RS2]; }
                    arkvm_hit(vm, INS_ADD);
                } else if (F7 == 0x20u) {
                    if (RD != 0u) { g[RD] = g[RS1] - g[RS2]; }
                    arkvm_hit(vm, INS_SUB);
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                break;
            case 1u:
                if (F7 != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (RD != 0u) { g[RD] = g[RS1] << (g[RS2] & 0x1Fu); }
                arkvm_hit(vm, INS_SLL);
                break;
            case 2u:
                if (F7 != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (RD != 0u) { g[RD] = ((arkvm_i32)g[RS1] < (arkvm_i32)g[RS2]) ? 1u : 0u; }
                arkvm_hit(vm, INS_SLT);
                break;
            case 3u:
                if (F7 != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (RD != 0u) { g[RD] = (g[RS1] < g[RS2]) ? 1u : 0u; }
                arkvm_hit(vm, INS_SLTU);
                break;
            case 4u:
                if (F7 != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (RD != 0u) { g[RD] = g[RS1] ^ g[RS2]; }
                arkvm_hit(vm, INS_XOR);
                break;
            case 5u:
                if (F7 == 0u) {
                    if (RD != 0u) { g[RD] = g[RS1] >> (g[RS2] & 0x1Fu); }
                    arkvm_hit(vm, INS_SRL);
                } else if (F7 == 0x20u) {
                    if (RD != 0u) { g[RD] = (arkvm_u32)((arkvm_i32)g[RS1] >> (g[RS2] & 0x1Fu)); }
                    arkvm_hit(vm, INS_SRA);
                } else {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                break;
            case 6u:
                if (F7 != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (RD != 0u) { g[RD] = g[RS1] | g[RS2]; }
                arkvm_hit(vm, INS_OR);
                break;
            case 7u:
                if (F7 != 0u) {
                    VM_SYNC();
                    vm->fault.inst = inst;
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (RD != 0u) { g[RD] = g[RS1] & g[RS2]; }
                arkvm_hit(vm, INS_AND);
                break;
            default:
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            break;

        case 0x2F: { /* AMO（A 扩展，M4c）：lr.w / sc.w / 9 条 amo*.w */
#if defined(ARKVM_NO_ATOMIC)
            VM_SYNC();
            vm->fault.inst = inst;
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
#else
            arkvm_u32 f5 = (inst >> 27) & 0x1Fu;
            arkvm_u32 addr = g[RS1];
            arkvm_u32 old;

            /* 只有 .W（RV32 下字宽唯一）；aq/rl 两位在单 hart 下没有可观测效果 */
            /* 合法 funct5：0x00/0x04/0x08/0x0C/0x10/0x14/0x18/0x1C（amo*.w，
               低 2 位恒 0）+ 0x01（amoswap）+ 0x02（lr）+ 0x03（sc） */
            if (F3 != 2u || f5 > 0x1Cu ||
                ((f5 & 3u) != 0u && f5 != 0x01u && f5 != 0x02u && f5 != 0x03u)) {
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            VM_SYNC();
            vm->fault.inst = inst;
            if (f5 == 0x02u) {                  /* LR.W：rs2 必须为 0 */
                if (RS2 != 0u) {
                    return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
                }
                if (load_u(vm, addr, 4u, 0, &old) != 0) {
                    return ARKVM_TRAP;
                }
                lds = vm->st.loads;
                vm->lx_resv = addr + 1u;        /* 存"地址 + 1"：0 = 无保留 */
                if (RD != 0u) {
                    g[RD] = old;
                }
                arkvm_hit(vm, INS_LR);
                break;
            }
            if (f5 == 0x03u) {                  /* SC.W：无保留则失败且不写内存 */
                arkvm_u32 ok = (vm->lx_resv == addr + 1u) ? 0u : 1u;
                vm->lx_resv = 0u;
                if (ok == 0u) {
                    if (store_u(vm, addr, 4u, g[RS2]) != 0) {
                        return ARKVM_TRAP;
                    }
                    sts = vm->st.stores;
                }
                if (RD != 0u) {
                    g[RD] = ok;
                }
                arkvm_hit(vm, INS_SC);
                break;
            }
            {
                arkvm_u32 src, nv;

                if (load_u(vm, addr, 4u, 0, &old) != 0) {
                    return ARKVM_TRAP;
                }
                lds = vm->st.loads;
                src = g[RS2];
                switch (f5) {
                case 0x00u: nv = old + src; break;                                /* AMOADD.W */
                case 0x01u: nv = src; break;                                      /* AMOSWAP.W */
                case 0x04u: nv = old ^ src; break;                                /* AMOXOR.W */
                case 0x08u: nv = old | src; break;                                /* AMOOR.W */
                case 0x0Cu: nv = old & src; break;                                /* AMOAND.W */
                case 0x10u: nv = ((arkvm_i32)old < (arkvm_i32)src) ? old : src; break; /* AMOMIN.W */
                case 0x14u: nv = ((arkvm_i32)old > (arkvm_i32)src) ? old : src; break; /* AMOMAX.W */
                case 0x18u: nv = (old < src) ? old : src; break;                  /* AMOMINU.W */
                default:    nv = (old > src) ? old : src; break;                  /* AMOMAXU.W */
                }
                if (store_u(vm, addr, 4u, nv) != 0) {
                    return ARKVM_TRAP;
                }
                sts = vm->st.stores;
                if (RD != 0u) {
                    g[RD] = old;
                }
                arkvm_hit(vm, INS_AMO);
                break;
            }
#endif
        }

        case 0x0F: /* MISC-MEM */
            if (F3 == 0u) {
                arkvm_hit(vm, INS_FENCE);
            } else if (F3 == 1u) {
                arkvm_hit(vm, INS_FENCE_I);
            } else {
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
            }
            break;

        case 0x73: { /* SYSTEM */
            int rc;

            imm = inst >> 20;
            if (imm == 0u) {
                arkvm_hit(vm, INS_ECALL);
                off = noff;
                VM_SYNC();
                rc = arkvm_syscall(vm);
                if (rc != ARKVM_OK) {
                    return rc;
                }
                /* 服务可能改 pc（EAGAIN 回退 4 字节）与计数：以服务后的值为准 */
                VM_RELOAD();
                continue;
            }
            if (imm == 1u) {
                arkvm_hit(vm, INS_EBREAK);
                VM_SYNC();
                vm->fault.inst = inst;
                return (int)arkvm_trap(vm, ARKVM_FAULT_EBREAK, PC());
            }
            VM_SYNC();
            vm->fault.inst = inst;
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
        }

        default:
            VM_SYNC();
            vm->fault.inst = inst;
            return (int)arkvm_trap(vm, ARKVM_FAULT_ILLEGAL, PC());
        }

        off = noff;
    }

    VM_SYNC();
    return ARKVM_OK;

#undef PC
#undef RD
#undef RS1
#undef RS2
#undef F3
#undef F7
#undef IN_RANGE
#undef IN_GUARD
#undef VM_SYNC
#undef VM_RELOAD
#undef TRY_FUSE
#undef LD4
#undef ST4
}

/* ---------------------------------------------------------------- 单步入口 */

int arkvm_step_impl(arkvm_vm *vm)
{
    if (!vm->running) {
        return ARKVM_ERR;
    }
    return arkvm_run_burst(vm, 1);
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
*          3) 取指按 C 扩展的两档长度来读：低 2 位不是 0b11 就是 16 位指令，
*             只读 2 字节、只要 2 字节在界内；32 位指令允许落在 2 模 4 地址上
*             （RVC 规范允许 16 位对齐的 32 位指令，riscv-tests 的 rvc.S 就是这么考的）。
*             `ARKVM_NO_COMPRESSED` 档回到"只收 4 对齐的 4 字节指令"。
*          4) 栈红区是 arena 内部的一段"洞"：任何访问落在 [guard_lo, guard_hi)
*             都报 STACK_OVERFLOW，而不是 LOAD_OOB——诊断要能一眼分辨"栈溢出"
*             和"野指针"，否则两类缺陷会被同一句日志吞掉。
*          5) 取指额外做 W^X 检查（wx_strict 档）：pc 必须落在某个 PT_LOAD
*             可执行段里，防止数据区被当代码跑。
* @author xw
*/

/* ---------------------------------------------------------------- 内部 */

/* 判定函数挪到 arkvm_internal.h 的 arkvm_range_ok / arkvm_in_guard：
 * exec.c 的取指/访存快路径必须与这里逐字同口径，只能有一份实现。 */

void *arkvm_guest_ptr(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 len)
{
    if (!arkvm_range_ok(vm, va, len) || arkvm_in_guard(vm, va, len)) {
        return 0;
    }
    return (void *)(vm->arena + (va - vm->base_va));
}

/* ---------------------------------------------------------------- 读 */

int arkvm_mem_read(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len, void *dst)
{
    arkvm_u8 *p;

    vm->st.loads++;
    if (arkvm_in_guard(vm, addr, len)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_STACK_OVERFLOW, addr);
    }
    if (!arkvm_range_ok(vm, addr, len)) {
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
    if (arkvm_in_guard(vm, addr, len)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_STACK_OVERFLOW, addr);
    }
    if (!arkvm_range_ok(vm, addr, len)) {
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

int arkvm_fetch(arkvm_vm *vm, arkvm_u32 *out, arkvm_u32 *len)
{
    arkvm_u32 i, n;

    /* 对齐：C 扩展下只要求 2 字节对齐；关掉 C 时仍是 4（见 ARKVM_FETCH_ALIGN） */
    if ((vm->pc & (ARKVM_FETCH_ALIGN - 1u)) != 0u) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_MISALIGN_FETCH, vm->pc);
    }
    if (!arkvm_range_ok(vm, vm->pc, 2u)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_FETCH_OOB, vm->pc);
    }
    if (arkvm_in_guard(vm, vm->pc, 2u)) {
        return (int)arkvm_trap(vm, ARKVM_FAULT_STACK_OVERFLOW, vm->pc);
    }
#if defined(ARKVM_NO_COMPRESSED)
    n = 4u;
#else
    {
        arkvm_u32 h;
        const arkvm_u8 *q = vm->arena + (vm->pc - vm->base_va);
        h = (arkvm_u32)q[0] | ((arkvm_u32)q[1] << 8);
        /* inst[1:0] != 0b11 = 16 位指令；否则是 32 位（可能跨 2 模 4 地址） */
        n = ((h & 3u) == 3u) ? 4u : 2u;
    }
#endif
    if (n == 4u) {
        if (!arkvm_range_ok(vm, vm->pc, 4u)) {
            return (int)arkvm_trap(vm, ARKVM_FAULT_FETCH_OOB, vm->pc);
        }
        if (arkvm_in_guard(vm, vm->pc, 4u)) {
            return (int)arkvm_trap(vm, ARKVM_FAULT_STACK_OVERFLOW, vm->pc);
        }
    }
    if (vm->wx_strict) {
        int ok = 0;
        for (i = 0; i < vm->exec_seg_count; i++) {
            if (vm->pc >= vm->exec_seg[i].lo && vm->pc + n <= vm->exec_seg[i].hi) {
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
        if (n == 2u) {
            *out = (arkvm_u32)p[0] | ((arkvm_u32)p[1] << 8);
        } else {
            *out = (arkvm_u32)p[0] | ((arkvm_u32)p[1] << 8) |
                   ((arkvm_u32)p[2] << 16) | ((arkvm_u32)p[3] << 24);
        }
    }
    *len = n;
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

#if !ARKVM_NO_LINUX
    if (vm->abi == ARKVM_ABI_LINUX) {
        return arkvm_linux_syscall(vm);
    }
#endif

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
        for (k = 0; k < sizeof(vm->name) && vm->name[k] != 0u; k++) {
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

    if (rc == ARKVM_EAGAIN) {
        /* 服务说"现在拿不到"：pc 退回这条 ecall，让出一次，下次再来。
         * guest 看不到 EAGAIN——这是与宿主调度解耦的关键：阻塞语义在 core，
         * 服务实现只描述"这一瞬间能不能满足"，不描述"怎么等"。 */
        vm->pc -= 4u;
        vm->st.blocks++;
        vm->blocked = 1u;
        if (vm->port != 0 && vm->port->yield != 0) {
            vm->st.yields++;
            vm->port->yield(vm->port_ctx, vm->st.insns);
        }
        return ARKVM_OK;
    }
    if (vm->blocked != 0u) {
        vm->blocked = 0u;
        vm->st.wakes++;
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
*              sp → [argc][argv0..argvN-1][0][envp 0][auxv...][AT_RANDOM][字符串...]
*          默认 ABI 不摆 auxv（argv/envp 之后的第一个字就是 0，与 M0 逐字节一致）。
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

/* 错误码只有一份定义（arkvm.h 的 arkvm_image_err_t），这里用短名转接，
   免得两处枚举漂移。 */
#define IMG_ERR_PARAM   ARKVM_IMG_ERR_PARAM
#define IMG_ERR_FORMAT  ARKVM_IMG_ERR_FORMAT
#define IMG_ERR_CLASS   ARKVM_IMG_ERR_CLASS
#define IMG_ERR_FLAGS   ARKVM_IMG_ERR_FLAGS
#define IMG_ERR_SEG     ARKVM_IMG_ERR_SEG
#define IMG_ERR_ENTRY   ARKVM_IMG_ERR_ENTRY
#define IMG_ERR_INTERP  ARKVM_IMG_ERR_INTERP
#define IMG_ERR_SIZE    ARKVM_IMG_ERR_SIZE
#define IMG_ERR_STACK   ARKVM_IMG_ERR_STACK
#define IMG_ERR_IO      ARKVM_IMG_ERR_IO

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

/** @brief 写一条 auxv 键值对（u32 type + u32 val，rv32 口径） */
static void wr_pair(arkvm_u8 *p, arkvm_u32 k, arkvm_u32 v)
{
    wr32(p, k);
    wr32(p + 4u, v);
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

/* Linux 人格 auxv 条目数（13 条 + AT_NULL） */
#define LXA_PAIRS 14u

/**
* @brief 往 guest 栈上摆 argv/envp，Linux 人格再加 auxv
* @note auxv 是 musl 启动期的硬依赖：缺它时 musl 会把 argv 之后的栈顶残留当
*       auxv 读（实测第一批读数就撞 load-oob，pc=0x111f2）。AT_PHDR 直接指向
*       已装进 arena 的程序头表（它在第一个 PT_LOAD 里），不额外复制；
*       AT_RANDOM 只给 16 个 0——__init_ssp 只要求这段可读。
*       phdr_va 为 0 表示没找到覆盖程序头表的 PT_LOAD，此时 musl 视为无 phdr。
*/
static int build_stack(arkvm_vm *vm, const arkvm_boot_t *boot,
                       arkvm_u32 phdr_va, arkvm_u32 phnum, arkvm_u32 phentsize)
{
    arkvm_u32 sp = vm->stack_top;
    arkvm_u32 addrs[16];
    arkvm_u32 n = 0;
    arkvm_u32 i, len, need;
    arkvm_u32 linux = (vm->abi == ARKVM_ABI_LINUX) ? 1u : 0u;
    arkvm_u32 rand_va = 0u, auxv_va = 0u;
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
    /* 需要 n+3 个字：argc、argv[n]、argv 终止 0、envp 终止 0。
       少算一个会让最后一个字写进最长/最低那串参数的首字节（曾实测
       argv 最后一个参数变成空串，且是否复现取决于栈指针对齐）。
       Linux 人格再往上要 16 B（AT_RANDOM）+ LXA_PAIRS 对 auxv。 */
    need = (n + 3u) * 4u;
    if (linux != 0u) {
        need += 16u + LXA_PAIRS * 8u;
    }
    if (sp <= vm->guard_hi + 64u || need >= sp - vm->guard_hi) {
        return IMG_ERR_STACK;
    }
    if (linux != 0u) {
        /* 地址从低到高：[argc][argv][0][envp 0][auxv][AT_RANDOM 16 B][字符串] */
        sp -= 16u;
        rand_va = sp;
        for (i = 0; i < 16u; i++) {
            vm->arena[sp - vm->base_va + i] = 0u;
        }
        sp -= LXA_PAIRS * 8u;
        auxv_va = sp;
    }
    sp -= (n + 3u) * 4u;
    /* sp: [argc][argv0..argvN-1][0][envp0=0][auxv...] */
    wr32(vm->arena + (sp - vm->base_va), n);
    for (i = 0; i < n; i++) {
        wr32(vm->arena + (sp - vm->base_va) + 4u + i * 4u, addrs[i]);
    }
    wr32(vm->arena + (sp - vm->base_va) + 4u + n * 4u, 0u);
    wr32(vm->arena + (sp - vm->base_va) + 8u + n * 4u, 0u);

    if (linux != 0u) {
        arkvm_u8 *ap = vm->arena + (auxv_va - vm->base_va);
        wr_pair(ap +   0u,  6u, 4096u);      /* AT_PAGESZ */
        wr_pair(ap +   8u,  3u, phdr_va);    /* AT_PHDR */
        wr_pair(ap +  16u,  5u, phnum);      /* AT_PHNUM */
        wr_pair(ap +  24u,  4u, phentsize);  /* AT_PHENT */
        wr_pair(ap +  32u,  9u, vm->pc);     /* AT_ENTRY */
        wr_pair(ap +  40u,  7u, 0u);         /* AT_BASE（无解释器） */
        wr_pair(ap +  48u, 16u, 0u);         /* AT_HWCAP */
        wr_pair(ap +  56u, 11u, 0u);         /* AT_UID */
        wr_pair(ap +  64u, 12u, 0u);         /* AT_EUID */
        wr_pair(ap +  72u, 13u, 0u);         /* AT_GID */
        wr_pair(ap +  80u, 14u, 0u);         /* AT_EGID */
        wr_pair(ap +  88u, 23u, 0u);         /* AT_SECURE */
        wr_pair(ap +  96u, 25u, rand_va);    /* AT_RANDOM */
        wr_pair(ap + 104u,  0u, 0u);         /* AT_NULL */
    }

    vm->gpr[ARKVM_REG_SP] = sp;
    vm->gpr[ARKVM_REG_A0] = n;
    vm->gpr[ARKVM_REG_A1] = sp + 4u;
    return 0;
}

/* ---------------------------------------------------------------- ELF */

/* 分块读窗口：装载期的所有文件字节都经这一个尺寸的缓冲进来。
   64 B 是"读请求上限"，不是"存储扇区"——底层 VFS 可以自己攒成大块读；
   取小值是为了让栈占用与请求长度都可控（判据 S2）。 */
#define IMG_CHUNK 64u

/** @brief 装载字节的来源：整块内存（旧路径）或分块回调（新路径） */
typedef struct img_src {
    const arkvm_u8 *base;    /* 非空 = 整块在内存 */
    arkvm_u32 total;         /* 映像总字节数 */
    arkvm_read_fn rd;
    void *ctx;
} img_src;

/** @brief 从源里读 [off, off+n)；越界或回调失败返回非 0 */
static int src_read(const img_src *s, arkvm_u32 off, void *dst, arkvm_u32 n)
{
    arkvm_u8 *d = (arkvm_u8 *)dst;
    arkvm_u32 i;

    if (off > s->total || n > s->total - off) {
        return -1;
    }
    if (s->base != 0) {
        for (i = 0; i < n; i++) {
            d[i] = s->base[off + i];
        }
        return 0;
    }
    return (s->rd(s->ctx, off, dst, n) == 0) ? 0 : -1;
}

/* ---------------------------------------------------------------- RVC 一致性 */

#if !defined(ARKVM_NO_COMPRESSED)
/**
* @brief 线性扫描一段可执行字节，判断里面是否真的有 16 位（压缩）指令
* @details RISC-V 的 16/32 位编码是自描述的（低 2 位 = 11 即 32 位），
*          所以从段首按长度线性走一遍就能得到确定的结论；解压器不认识的
*          16 位编码（如 `.p2align` 补的 0x0000）按填充跳过，不算压缩指令。
*          分块版：每轮只取 ≤ IMG_CHUNK 字节，遇到 32 位指令跨块就退回到
*          这条指令的起点重读（最多退 62 字节，摊到整段上仍是线性）。
* @return 1 含压缩指令 / 0 不含 / -1 读失败
*/
static int scan_compressed(const img_src *s, arkvm_u32 off, arkvm_u32 size,
                           arkvm_u32 start)
{
    arkvm_u8 buf[IMG_CHUNK];
    arkvm_u32 i = start & ~1u;      /* 指令边界永远是 2 字节对齐 */

    while (i + 2u <= size) {
        arkvm_u32 chunk = size - i;
        arkvm_u32 j = 0u;

        if (chunk > IMG_CHUNK) {
            chunk = IMG_CHUNK;
        }
        if (src_read(s, off + i, buf, chunk) != 0) {
            return -1;
        }
        while (j + 2u <= chunk) {
            arkvm_u32 h = le16(buf + j);
            if ((h & 3u) == 3u) {
                if (j + 4u > chunk) {
                    break;          /* 32 位指令跨块：退回去，下一轮重读 */
                }
                j += 4u;            /* 32 位指令 */
                continue;
            }
            if (h == 0u) {
                j += 2u;            /* 对齐填充（RVC 保留编码） */
                continue;
            }
            if (arkvm_decompress16(h) != 0u) {
                return 1;           /* 真的是一条可执行的 16 位指令 */
            }
            return 0;               /* 非法编码：已离开代码区 */
        }
        if (j == 0u) {
            return 0;               /* 末尾不足 4 B，当作代码区结束 */
        }
        i += j;
    }
    return 0;
}

/* e_flags 的 RVC 位核验（M4c 欠账 D 关闭）。
   优先用节表里带 SHF_EXECINSTR 的 PROGBITS 节 —— 那是"这一段确定是指令"的
   权威声明，能避开同一 PT_LOAD 里混进来的 .rodata；二进制被剥掉节表时退回
   "从入口沿着所在 PT_LOAD 线性解码"，并用 scan_compressed 在走出代码区
   后自然停下。返回 1 = 真的含压缩指令，0 = 不含，-1 = 读失败。 */
#define EI_SHT_PROGBITS   1u
#define EI_SHF_EXECINSTR  0x4u

static int elf_has_compressed_src(const img_src *s, const arkvm_u8 *eh,
                                  arkvm_u32 entry, arkvm_u32 phoff,
                                  arkvm_u32 phentsize, arkvm_u32 phnum)
{
    arkvm_u32 shoff = le32(eh + 32);
    arkvm_u32 shentsize = le16(eh + 46);
    arkvm_u32 shnum = le16(eh + 48);
    arkvm_u8 sh[40];
    arkvm_u8 ph[ELF_PHDR_SIZE];
    arkvm_u32 k;

    if (shoff != 0u && shnum != 0u && shentsize >= 40u &&
        shoff <= s->total && shnum * shentsize <= s->total - shoff) {
        for (k = 0; k < shnum; k++) {
            arkvm_u32 sh_type, sh_flags, sh_off, sh_size;
            if (src_read(s, shoff + k * shentsize, sh, 40u) != 0) {
                return -1;
            }
            sh_type = le32(sh + 4);
            sh_flags = le32(sh + 8);
            sh_off = le32(sh + 16);
            sh_size = le32(sh + 20);
            if (sh_type != EI_SHT_PROGBITS || (sh_flags & EI_SHF_EXECINSTR) == 0u ||
                sh_size == 0u || sh_off > s->total || sh_size > s->total - sh_off) {
                continue;
            }
            {
                int r = scan_compressed(s, sh_off, sh_size, 0u);
                if (r != 0) {
                    return r;
                }
            }
        }
        return 0;
    }

    /* 没有节表：只看入口所在的 PT_LOAD，从入口开始解码 */
    for (k = 0; k < phnum; k++) {
        arkvm_u32 off, vaddr, filesz;
        if (src_read(s, phoff + k * phentsize, ph, ELF_PHDR_SIZE) != 0) {
            return -1;
        }
        off = le32(ph + 4);
        vaddr = le32(ph + 8);
        filesz = le32(ph + 16);
        if ((le32(ph + 24) & PF_X) == 0u || filesz == 0u ||
            off > s->total || filesz > s->total - off) {
            continue;
        }
        if (entry >= vaddr && entry < vaddr + filesz) {
            return scan_compressed(s, off, filesz, entry - vaddr);
        }
    }
    return 0;
}
#endif

/**
* @brief 装载主体：所有映像字节都经 img_src 拿，不假设整块在内存
* @details 两遍法不变：第一遍只校验（含 RVC 一致性），第二遍才真写。
*          中途读失败会留下 `running == 0` 的未装载状态，不会"半个程序"跑起来。
*/
static int load_elf_src(arkvm_vm *vm, img_src *s, const arkvm_boot_t *boot)
{
    arkvm_u8 eh[ELF_EHDR_SIZE];
    arkvm_u8 ph[ELF_PHDR_SIZE];
    arkvm_u32 phoff, phentsize, phnum, entry, entry_flag, phdr_va = 0u;
    arkvm_u32 i, k;
    arkvm_u32 end = 0u;
    arkvm_u32 stack_size, guard_size;
    int rc;

    if (src_read(s, 0u, eh, ELF_EHDR_SIZE) != 0) {
        return IMG_ERR_IO;
    }
    if (le32(eh) != 0x464C457Fu) {               /* \x7fELF */
        return IMG_ERR_FORMAT;
    }
    if (eh[4] != 1u || eh[5] != 1u || eh[6] != 1u) {  /* ELFCLASS32 / LE / ver1 */
        return IMG_ERR_CLASS;
    }
    if (le16(eh + 16) != ELF_E_TYPE_EXEC || le16(eh + 18) != ELF_E_MACH_RV) {
        return IMG_ERR_CLASS;
    }
    entry_flag = le32(eh + 36);
    /* e_flags[2:1] 是浮点 ABI、[0] 是 RVC（M4c）。本 VM 认这三种声明：
       压缩指令由解压前端兑现，浮点 ABI 位只是调用约定声明（没有 FPU，
       F/D 指令本身仍 ILLEGAL），所以三位置位都不该拒；只拒不认识的高位，
       否则将来工具链加一位就整盘装载失败。 */
    if ((entry_flag & ~0x7u) != 0u) {
        return IMG_ERR_FLAGS;
    }

    entry = le32(eh + 24);
    phoff = le32(eh + 28);
    phentsize = le16(eh + 42);
    phnum = le16(eh + 44);
    if (phentsize != ELF_PHDR_SIZE || phnum == 0u || phnum > 16u) {
        return IMG_ERR_FORMAT;
    }
    if (phoff > s->total || phnum * ELF_PHDR_SIZE > s->total - phoff) {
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
#if ARKVM_NO_LINUX
    /* 裁剪档：人格不可用。装载期直接拒，比"当 arkvm ABI 跑错"安全得多。 */
    if (boot != 0 && boot->abi == ARKVM_ABI_LINUX) {
        return IMG_ERR_PARAM;
    }
    vm->abi = ARKVM_ABI_ARKVM;
#else
    vm->abi = (boot != 0 && boot->abi == ARKVM_ABI_LINUX) ? ARKVM_ABI_LINUX : ARKVM_ABI_ARKVM;
    if (vm->abi == ARKVM_ABI_LINUX) {
        /* 从堆顶切 64 B 给 stat 取数当暂存窗口。切完之后 heap_limit 就是窗口
           起始地址本身，所以不再单独存一个 lx_scratch_va 字段（RAM 紧）。 */
        vm->heap_limit = (vm->heap_limit - 64u) & ~15u;
        vm->mmap_top = vm->heap_limit;
    }
#endif /* ARKVM_NO_LINUX */

    /* 第一遍：只校验 */
    for (i = 0; i < phnum; i++) {
        arkvm_u32 type, off, vaddr, filesz, memsz, wend;

        if (src_read(s, phoff + i * ELF_PHDR_SIZE, ph, ELF_PHDR_SIZE) != 0) {
            return IMG_ERR_IO;
        }
        type = le32(ph);
        off = le32(ph + 4);
        vaddr = le32(ph + 8);
        filesz = le32(ph + 16);
        memsz = le32(ph + 20);

        if (type == PT_INTERP) {
            return IMG_ERR_INTERP;
        }
        if (type != PT_LOAD) {
            continue;
        }
        /* Linux 人格的 AT_PHDR：程序头表通常就落在第一个 R 段里，直接指过去，
           不另复制（省 RAM，也让"表在段里"这件事和真实布局一致） */
        if (phdr_va == 0u && phoff >= off && (phoff - off) < filesz) {
            arkvm_u32 cand = vaddr + (phoff - off);
            if (cand >= vm->base_va && cand - vm->base_va < vm->size) {
                phdr_va = cand;
            }
        }
        /* memsz == 0：链接器在 .data 为空时仍会吐一个空 PT_LOAD（vaddr 常是 0）。
           它不占任何 guest 地址，跳过校验，否则"没有全局变量的应用"一律 IMG_SEG。 */
        if (memsz == 0u) {
            continue;
        }
        if (filesz > memsz || off > s->total || filesz > s->total - off) {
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
#if !defined(ARKVM_NO_COMPRESSED)
    /* 声明"无压缩"却含 16 位指令 → 装载期拒绝。声明即契约：别处可能按
       RV32I 处理这个映像，运行时才报 illegal 太晚。 */
    if ((entry_flag & 0x1u) == 0u) {
        int rv = elf_has_compressed_src(s, eh, entry, phoff, phentsize, phnum);
        if (rv < 0) {
            return IMG_ERR_IO;
        }
        if (rv != 0) {
            return IMG_ERR_FLAGS;
        }
    }
#endif
    if (entry < vm->base_va || (entry & (ARKVM_FETCH_ALIGN - 1u)) != 0u ||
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

    /* 堆起点按 8 对齐：ilp32 的 malloc 直接返回 sbrk 指针，
       4 对齐会让 double / 64 位量错位（且不同工具链的段尾不同，
       golden 会随工具链漂移）。 */
    vm->heap_start = (end + 7u) & ~7u;
    if (vm->heap_start < vm->base_va) {
        vm->heap_start = vm->base_va;
    }
    if (vm->heap_start >= vm->guard_lo) {
        return IMG_ERR_SIZE;
    }
    vm->brk = vm->heap_start;

    /* 第二遍：真写（先清 bss，再按 64 B 分块拷 filesz） */
    for (i = 0; i < phnum; i++) {
        arkvm_u32 off, vaddr, filesz, memsz, j;
        arkvm_u8 *dst;
        arkvm_u8 buf[IMG_CHUNK];

        if (src_read(s, phoff + i * ELF_PHDR_SIZE, ph, ELF_PHDR_SIZE) != 0) {
            return IMG_ERR_IO;
        }
        off = le32(ph + 4);
        vaddr = le32(ph + 8);
        filesz = le32(ph + 16);
        memsz = le32(ph + 20);
        if (le32(ph) != PT_LOAD || memsz == 0u) {
            continue;
        }
        dst = vm->arena + (vaddr - vm->base_va);
        for (j = 0; j < memsz; j++) {
            dst[j] = 0u;
        }
        for (j = 0; j < filesz; j += IMG_CHUNK) {
            arkvm_u32 n = filesz - j;
            if (n > IMG_CHUNK) {
                n = IMG_CHUNK;
            }
            if (src_read(s, off + j, buf, n) != 0) {
                return IMG_ERR_IO;
            }
            for (k = 0; k < n; k++) {
                dst[j + k] = buf[k];
            }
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

    rc = build_stack(vm, boot, phdr_va, phnum, phentsize);
    if (rc != 0) {
        vm->running = 0u;
        return rc;
    }
    return 0;
}

int arkvm_load_elf(arkvm_vm *vm, const void *elfp, arkvm_u32 len, const arkvm_boot_t *boot)
{
    img_src s;

    if (vm == 0 || elfp == 0 || len < ELF_EHDR_SIZE) {
        return IMG_ERR_PARAM;
    }
    s.base = (const arkvm_u8 *)elfp;
    s.total = len;
    s.rd = 0;
    s.ctx = 0;
    return load_elf_src(vm, &s, boot);
}

int arkvm_load_elf_stream(arkvm_vm *vm, arkvm_u32 total_len,
                          arkvm_read_fn rd, void *ctx, const arkvm_boot_t *boot)
{
    img_src s;

    if (vm == 0 || rd == 0 || total_len < ELF_EHDR_SIZE) {
        return IMG_ERR_PARAM;
    }
    s.base = 0;
    s.total = total_len;
    s.rd = rd;
    s.ctx = ctx;
    return load_elf_src(vm, &s, boot);
}

/* ---------------------------------------------------------------- .arkvm 容器 */

#define ARKV_MAGIC  0x564B5241u   /* 'A''R''K''V' 小端 */
#define ARKV_HDR_CRC_OFF 60u      /* 头部自校验字段偏移 */
#define ARKV_HDR_MIN     128u     /* 头部最小长度（字段只用到前 28 B） */

/** @brief CRC-32 的增量步进（与 arkvm_crc32 同一多项式，供分段计算用） */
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

/** @brief 对源的 [off, off+n) 做增量 CRC；crc 传入初值/接续值。成功 0，读失败 -1 */
static int crc_src(const img_src *s, arkvm_u32 off, arkvm_u32 n, arkvm_u32 *crc)
{
    arkvm_u8 buf[IMG_CHUNK];
    arkvm_u32 done = 0u;

    while (done < n) {
        arkvm_u32 k = n - done;
        if (k > IMG_CHUNK) {
            k = IMG_CHUNK;
        }
        if (src_read(s, off + done, buf, k) != 0) {
            return -1;
        }
        *crc = crc32_step(*crc, buf, k);
        done += k;
    }
    return 0;
}

/**
* @brief 容器校验主体（整块与流式共用，判据 S5 靠"同一份实现"保证一致）
* @details 头部自校验覆盖 hdr_len 个字节（其中 hdr_crc 字段按 0 参与），
*          载荷 CRC 覆盖 hdr_len 之后的 elf_len 个字节；两者都分块算，
*          所以校验不需要把映像放进 RAM。
*/
static int pack_check_src(const img_src *s, arkvm_u32 *elf_off)
{
    arkvm_u8 hdr[ARKV_HDR_MIN];
    arkvm_u32 elf_len, crc, arch, abi_min, ram_kb, hdr_len, done;
    static const arkvm_u8 zero4[4] = { 0u, 0u, 0u, 0u };

    if (s->total < ARKV_HDR_MIN) {
        return IMG_ERR_PARAM;
    }
    /* 头也只能按 IMG_CHUNK 读：判据 S2 说的是"core 任何一次请求 ≤ 64 B"，
       128 字节的头部不是例外（两轮 64 B 拿到的字节完全相同）。 */
    for (done = 0u; done < ARKV_HDR_MIN; done += IMG_CHUNK) {
        if (src_read(s, done, hdr + done, IMG_CHUNK) != 0) {
            return IMG_ERR_IO;
        }
    }
    if (le32(hdr) != ARKV_MAGIC || le16(hdr + 4) != 1u) {
        return IMG_ERR_FORMAT;
    }
    hdr_len = le16(hdr + 6);
    if (hdr_len < ARKV_HDR_MIN || hdr_len > s->total) {
        return IMG_ERR_FORMAT;
    }
    /* 头部自校验：hdr_crc 字段本身按 0 参与计算，覆盖整个 hdr_len。
       有了它，头部任何一个字节被改（含 name/保留区）都会在装载前被拒；
       只靠"逐字段范围检查"是挡不住 ram_kb 改成另一个合法值的。 */
    crc = 0xFFFFFFFFu;
    if (crc_src(s, 0u, ARKV_HDR_CRC_OFF, &crc) != 0) {
        return IMG_ERR_IO;
    }
    crc = crc32_step(crc, zero4, 4u);
    if (crc_src(s, ARKV_HDR_CRC_OFF + 4u,
                hdr_len - ARKV_HDR_CRC_OFF - 4u, &crc) != 0) {
        return IMG_ERR_IO;
    }
    if (~crc != le32(hdr + ARKV_HDR_CRC_OFF)) {
        return IMG_ERR_FORMAT;
    }
    elf_len = le32(hdr + 8);
    if (elf_len == 0u || elf_len > s->total - hdr_len) {
        return IMG_ERR_SIZE;
    }
    crc = 0xFFFFFFFFu;
    if (crc_src(s, hdr_len, elf_len, &crc) != 0) {
        return IMG_ERR_IO;
    }
    if (~crc != le32(hdr + 12)) {
        return IMG_ERR_FORMAT;
    }
    arch = le32(hdr + 16);
    abi_min = le32(hdr + 20);
    if (arch != ARKVM_ARCH_RV32I && arch != ARKVM_ARCH_RV32IM) {
        return IMG_ERR_FLAGS;
    }
    if (abi_min > ARKVM_ABI_VERSION) {
        return IMG_ERR_FLAGS;
    }
    /* ram_kb：应用声明的最低 RAM 需求（KB）。0 = 未声明。
       合理性区间 4 KB..4 MB —— 低于 4 KB 装不下任何带栈的映像，
       高于 4 MB 已经超出本 VM 的 arena 设计目标，两者都按"头部损坏"拒。 */
    ram_kb = le32(hdr + 24);
    if (ram_kb != 0u && (ram_kb < 4u || ram_kb > 4096u)) {
        return IMG_ERR_FLAGS;
    }
    if (elf_off != 0) {
        *elf_off = hdr_len;
    }
    return 0;
}

int arkvm_pack_check(const void *imgp, arkvm_u32 len, arkvm_u32 *elf_off)
{
    img_src s;

    if (imgp == 0) {
        return IMG_ERR_PARAM;
    }
    s.base = (const arkvm_u8 *)imgp;
    s.total = len;
    s.rd = 0;
    s.ctx = 0;
    return pack_check_src(&s, elf_off);
}

int arkvm_pack_check_stream(arkvm_u32 total_len, arkvm_read_fn rd, void *ctx,
                            arkvm_u32 *elf_off)
{
    img_src s;

    if (rd == 0) {
        return IMG_ERR_PARAM;
    }
    s.base = 0;
    s.total = total_len;
    s.rd = rd;
    s.ctx = ctx;
    return pack_check_src(&s, elf_off);
}

/* ===== core/linux_abi.c ===== */
/**
* @file linux_abi.c
* @brief rv32 Linux 人格：把 a7 = Linux 号 的 ecall 接到 core 与 svc hub 上
* @details 三条纪律（与 syscall.c 同源，但多一条"人格隔离"）
*
*          1) 人格是装载期属性，不是每条 ecall 的判别式。`vm->abi` 一次性定好，
*             默认 ABI 的路径逐字节不变——已经装机的映像不该因为多了个 Linux
*             号表就换解释方式。
*          2) 号不认识就 -ENOSYS 并记账，不陷阱。Linux 的口径本来就是"没有这个
*             调用"，用错误码表达比崩掉更接近原语义，也让"真二进制到底想要什么"
*             变成可测量的应收（vm stat 里的 unsupported 表）。
*          3) 指针先校验：所有入参缓冲都用 arkvm_guest_ptr() 换宿主指针，
*             越界回 -EFAULT，绝不把 guest 地址直接交给 port。
*
*          stat 的取数走"内核暂存窗口"：svc 的 FS_STAT 只会往 guest 地址写，
*          所以 Linux 人格在装载期从堆顶切出 64 字节专供 core 自己用，
*          先取回 16 字节的 arkvm_stat_t，再翻译成 rv32 的 80 字节 struct stat。
*          这块窗口只在 Linux 人格下存在，默认 ABI 的 heap_limit 一个字节都不动。
* @author xw
*/

#if !ARKVM_NO_LINUX

#define LX_SCRATCH_BYTES  64u

/* ---------------------------------------------------------------- 入参/出参 */

static arkvm_u32 a_of(const arkvm_vm *vm, arkvm_u32 i)
{
    return vm->gpr[ARKVM_REG_A0 + i];
}

static void ret(arkvm_vm *vm, arkvm_i32 v)
{
    vm->gpr[ARKVM_REG_A0] = (arkvm_u32)v;
}

static void *gp(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 len)
{
    return arkvm_guest_ptr(vm, va, len);
}

static arkvm_i32 rd_u32(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 *out)
{
    void *p = gp(vm, va, 4u);
    if (p == 0) {
        return -LX_EFAULT;
    }
    *out = (arkvm_u32)((const arkvm_u8 *)p)[0] |
           ((arkvm_u32)((const arkvm_u8 *)p)[1] << 8) |
           ((arkvm_u32)((const arkvm_u8 *)p)[2] << 16) |
           ((arkvm_u32)((const arkvm_u8 *)p)[3] << 24);
    return 0;
}

static arkvm_i32 wr_u32(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 v)
{
    arkvm_u8 *p = (arkvm_u8 *)gp(vm, va, 4u);
    if (p == 0) {
        return -LX_EFAULT;
    }
    p[0] = (arkvm_u8)(v & 0xFFu);
    p[1] = (arkvm_u8)((v >> 8) & 0xFFu);
    p[2] = (arkvm_u8)((v >> 16) & 0xFFu);
    p[3] = (arkvm_u8)((v >> 24) & 0xFFu);
    return 0;
}

static arkvm_i32 wr_u64(arkvm_vm *vm, arkvm_u32 va, arkvm_u64 v)
{
    arkvm_i32 rc = wr_u32(vm, va, (arkvm_u32)v);
    if (rc != 0) {
        return rc;
    }
    return wr_u32(vm, va + 4u, (arkvm_u32)(v >> 32));
}

/** @brief 取 guest 字符串（限长，返回宿主指针；不合法返回 0） */
static const char *cstr(arkvm_vm *vm, arkvm_u32 va, arkvm_u32 max)
{
    arkvm_u32 n;
    const arkvm_u8 *p = (const arkvm_u8 *)gp(vm, va, 1u);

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

/* ---------------------------------------------------------------- svc 转发 */

static arkvm_i32 svc(arkvm_vm *vm, arkvm_u32 nr, arkvm_u32 sub,
                     arkvm_word_t a0, arkvm_word_t a1, arkvm_word_t a2,
                     arkvm_word_t a3, arkvm_word_t a4, arkvm_u32 *out)
{
    arkvm_word_t args[6];
    args[0] = a0;
    args[1] = a1;
    args[2] = a2;
    args[3] = a3;
    args[4] = a4;
    args[5] = 0;
    if (vm->port == 0 || vm->port->svc == 0) {
        return -LX_ENOSYS;
    }
    return vm->port->svc(vm->port_ctx, nr, sub, args, out);
}

static arkvm_i32 fs(arkvm_vm *vm, arkvm_u32 op,
                    arkvm_word_t a0, arkvm_word_t a1, arkvm_word_t a2, arkvm_u32 *out)
{
    return svc(vm, ARKVM_SYS_FS, op, a0, a1, a2, 0, 0, out);
}

static arkvm_u64 now_us(arkvm_vm *vm)
{
    if (vm->port == 0 || vm->port->time_us == 0) {
        return 0u;
    }
    return vm->port->time_us(vm->port_ctx);
}

/** @brief 64 位除以 32 位，返回商（饱和到 32 位），可选带回余数
 *  @details core 在板上是 -nostdlib 链接，`u64 / u32` 会拉 __aeabi_uldivmod
 *          进镜像（ARM 档实测过）。时间换算只需要这一个除法，手写移位减法
 *          就够了，且不引入任何库依赖。商超过 32 位时饱和在 0xFFFFFFFF ——
 *          时间换算里那已经是 71 分钟以上，不该出现在 sec 字段。 */
static arkvm_u32 lx_divmod_u64(arkvm_u64 v, arkvm_u32 d, arkvm_u32 *rem)
{
    arkvm_u64 r = 0u;
    arkvm_u32 q = 0u;
    arkvm_u32 half[2];
    arkvm_u32 k;
    int i;

    /* 只做"常量移位 + 加减比较"：`v >> 32` 是常量移位，不会拉 __lshrdi3；
       逐位减法只取 32 位半字的位。这样 -O2/-Os 都不引入编译器运行库符号，
       -nostdlib 且不链 libgcc 的板上（比如 Ark RTOS 的 rv32 档）也能直接编。 */
    half[0] = (arkvm_u32)(v >> 32);
    half[1] = (arkvm_u32)v;
    for (k = 0u; k < 2u; k++) {
        arkvm_u32 h = half[k];
        for (i = 31; i >= 0; i--) {
            r = (r << 1) | (arkvm_u64)((h >> (arkvm_u32)i) & 1u);
            if (r >= (arkvm_u64)d) {
                r -= (arkvm_u64)d;
                if (k == 1u) {
                    q |= ((arkvm_u32)1u << (arkvm_u32)i);
                }
            }
        }
    }
    if (rem != 0) {
        *rem = (arkvm_u32)r;
    }
    return q;
}

/* ---------------------------------------------------------------- 未支持号记账 */

static void note_nosys(arkvm_vm *vm, arkvm_u32 nr)
{
    arkvm_u32 i;

    vm->lx_nosys_total++;
    for (i = 0; i < LX_NOSYS_SLOTS; i++) {
        if (vm->lx_nosys_cnt[i] != 0u && (arkvm_u32)vm->lx_nosys_nr[i] == nr) {
            if (vm->lx_nosys_cnt[i] != 0xFFFFu) {
                vm->lx_nosys_cnt[i]++;
            }
            return;
        }
    }
    /* 槽位是 RAM：只留第一次出现的几个号，多出来的只进 total。
       判据 ③ 的探针只用 3 个号，4 个槽够；真要看全量得自己打点。 */
    for (i = 0; i < LX_NOSYS_SLOTS; i++) {
        if (vm->lx_nosys_cnt[i] == 0u) {
            vm->lx_nosys_nr[i] = (arkvm_u16)nr;
            vm->lx_nosys_cnt[i] = 1u;
            return;
        }
    }
}

/* ---------------------------------------------------------------- stat 翻译 */

static arkvm_i32 stat_to_linux(arkvm_vm *vm, const arkvm_stat_t *st, arkvm_u32 out_va)
{
    arkvm_u8 *p = (arkvm_u8 *)gp(vm, out_va, LX_ST_SIZE_BYTES);
    arkvm_u32 mode;

    if (p == 0) {
        return -LX_EFAULT;
    }
    {
        arkvm_u32 i;
        for (i = 0; i < LX_ST_SIZE_BYTES; i++) {
            p[i] = 0u;
        }
    }
    /* mode：目录 vs 普通文件；权限位按只读位给 0555 / 0444（VFS 写一律 EROFS） */
    if ((st->mode & ARKVM_STAT_DIR) != 0u) {
        mode = LX_S_IFDIR | 0755u;
    } else if ((st->mode & ARKVM_STAT_RDONLY) != 0u) {
        mode = LX_S_IFREG | 0444u;
    } else {
        mode = LX_S_IFREG | 0644u;
    }
    (void)wr_u32(vm, out_va + LX_ST_DEV, 1u);
    (void)wr_u32(vm, out_va + LX_ST_INO, 0x100u + (arkvm_u32)st->size);
    (void)wr_u32(vm, out_va + LX_ST_MODE, mode);
    (void)wr_u32(vm, out_va + LX_ST_NLINK, (st->mode & ARKVM_STAT_DIR) != 0u ? 2u : 1u);
    (void)wr_u32(vm, out_va + LX_ST_UID, 0u);
    (void)wr_u32(vm, out_va + LX_ST_GID, 0u);
    (void)wr_u32(vm, out_va + LX_ST_SIZE, st->size);
    (void)wr_u32(vm, out_va + LX_ST_BLKSIZE, 4096u);
    (void)wr_u32(vm, out_va + LX_ST_BLOCKS, (st->size + 511u) / 512u);
    (void)wr_u32(vm, out_va + LX_ST_ATIME, st->mtime);
    (void)wr_u32(vm, out_va + LX_ST_MTIME, st->mtime);
    (void)wr_u32(vm, out_va + LX_ST_CTIME, st->mtime);
    return 0;
}

/* 从暂存区（heap_limit）读回 arkvm_stat_t。STAT 与 FSTAT 共用同一条路径，
   保证两者写出的 Linux stat 结构逐字节一致。 */
static arkvm_i32 stat_from_scratch(arkvm_vm *vm, arkvm_stat_t *st)
{
    const arkvm_u8 *sc = (const arkvm_u8 *)gp(vm, vm->heap_limit, sizeof(arkvm_stat_t));
    if (sc == 0) {
        return -LX_EFAULT;
    }
    st->mode = (arkvm_u32)sc[0] | ((arkvm_u32)sc[1] << 8) |
               ((arkvm_u32)sc[2] << 16) | ((arkvm_u32)sc[3] << 24);
    st->size = (arkvm_u32)sc[4] | ((arkvm_u32)sc[5] << 8) |
               ((arkvm_u32)sc[6] << 16) | ((arkvm_u32)sc[7] << 24);
    st->mtime = (arkvm_u32)sc[8] | ((arkvm_u32)sc[9] << 8) |
                ((arkvm_u32)sc[10] << 16) | ((arkvm_u32)sc[11] << 24);
    st->reserved = 0u;
    return 0;
}

static arkvm_i32 do_stat(arkvm_vm *vm, arkvm_u32 path_va, arkvm_u32 out_va)
{
    arkvm_u32 out = 0;
    arkvm_i32 rc;
    arkvm_stat_t st;

    rc = fs(vm, ARKVM_FS_STAT, (arkvm_word_t)path_va, (arkvm_word_t)vm->heap_limit, 0, &out);
    if (rc < 0) {
        return rc;
    }
    rc = stat_from_scratch(vm, &st);
    if (rc < 0) {
        return rc;
    }
    return stat_to_linux(vm, &st, out_va);
}

/* fstat：fd 交给 FS_FSTAT，由中枢把 guest fd 映射成宿主 fd 后取状态。 */
static arkvm_i32 do_fstat(arkvm_vm *vm, arkvm_u32 gfd, arkvm_u32 out_va)
{
    arkvm_u32 out = 0;
    arkvm_i32 rc;
    arkvm_stat_t st;

    rc = fs(vm, ARKVM_FS_FSTAT, (arkvm_word_t)gfd, (arkvm_word_t)vm->heap_limit, 0, &out);
    if (rc < 0) {
        return rc;
    }
    rc = stat_from_scratch(vm, &st);
    if (rc < 0) {
        return rc;
    }
    return stat_to_linux(vm, &st, out_va);
}

/* ---------------------------------------------------------------- 内存 */

static arkvm_i32 do_brk(arkvm_vm *vm, arkvm_u32 addr)
{
    if (addr == 0u) {
        return (arkvm_i32)vm->brk;
    }
    if (addr < vm->heap_start || addr > vm->heap_limit) {
        /* Linux 语义：失败时返回当前 brk，而不是 -ENOMEM */
        return (arkvm_i32)vm->brk;
    }
    vm->brk = addr;
    return (arkvm_i32)vm->brk;
}

static arkvm_i32 do_mmap(arkvm_vm *vm, arkvm_u32 addr, arkvm_u32 len,
                         arkvm_u32 prot, arkvm_u32 flags)
{
    arkvm_u32 want = (len + 4095u) & ~4095u;
    arkvm_u32 at;
    arkvm_u8 *p;
    arkvm_u32 i;

    (void)prot;
    if ((flags & LX_MAP_ANONYMOUS) == 0u) {
        return -LX_ENODEV;      /* 带 fd 的映射：本档不做 */
    }
    if (want == 0u || want > vm->size) {
        return -LX_ENOMEM;
    }
    if ((flags & LX_MAP_FIXED) != 0u) {
        at = addr & ~4095u;
        if (at < vm->base_va || at > vm->heap_limit ||
            (arkvm_u32)(at - vm->base_va) > vm->size - want) {
            return -LX_EINVAL;
        }
        if (at + want > vm->stack_top) {
            return -LX_EINVAL;
        }
        p = (arkvm_u8 *)gp(vm, at, want);
        if (p == 0) {
            return -LX_EINVAL;
        }
        for (i = 0; i < want; i++) {
            p[i] = 0u;
        }
        return (arkvm_i32)at;
    }
    if (vm->mmap_top < vm->brk + want || vm->mmap_top - want < vm->brk) {
        return -LX_ENOMEM;
    }
    at = (vm->mmap_top - want) & ~4095u;
    if (at < vm->brk) {
        return -LX_ENOMEM;
    }
    p = (arkvm_u8 *)gp(vm, at, want);
    if (p == 0) {
        return -LX_ENOMEM;
    }
    for (i = 0; i < want; i++) {
        p[i] = 0u;
    }
    vm->mmap_top = at;
    return (arkvm_i32)at;
}

/* ---------------------------------------------------------------- 主分发 */

int arkvm_linux_syscall(arkvm_vm *vm)
{
    arkvm_u32 nr = vm->gpr[ARKVM_REG_A7];
    arkvm_u32 a0 = a_of(vm, 0);
    arkvm_u32 a1 = a_of(vm, 1);
    arkvm_u32 a2 = a_of(vm, 2);
    arkvm_u32 a3 = a_of(vm, 3);
    arkvm_u32 out = 0;
    arkvm_i32 rc;

    vm->st.ecalls++;

    switch (nr) {
    case LX_NR_EXIT:
    case LX_NR_EXIT_GROUP:
        vm->exit_code = a0 & 0xFFu;
        vm->running = 0;
        return ARKVM_EXIT;

    case LX_NR_WRITE: {
        void *p = gp(vm, a1, a2);
        if (a2 != 0u && p == 0) {
            rc = -LX_EFAULT;
            break;
        }
        if (a0 == 1u || a0 == 2u) {
            if (vm->port == 0 || vm->port->console_write == 0) {
                rc = -LX_ENOSYS;
                break;
            }
            rc = vm->port->console_write(vm->port_ctx, a0, (const arkvm_u8 *)p, a2);
        } else {
            rc = fs(vm, ARKVM_FS_WRITE, a0, a1, a2, &out);
            if (rc == 0) {
                rc = (arkvm_i32)out;
            }
        }
        break;
    }

    case LX_NR_READ: {
        if (a1 != 0u && gp(vm, a1, a2) == 0) {
            rc = -LX_EFAULT;
            break;
        }
        if (a0 == 0u) {
            void *p = gp(vm, a1, a2);
            arkvm_word_t args[6];
            args[0] = a0;
            args[1] = (arkvm_word_t)p;
            args[2] = a2;
            args[3] = 0;
            args[4] = 0;
            args[5] = 0;
            if (vm->port == 0 || vm->port->svc == 0) {
                rc = -LX_ENOSYS;
                break;
            }
            rc = vm->port->svc(vm->port_ctx, ARKVM_SYS_READ, 0, args, &out);
            if (rc == 0) {
                rc = (arkvm_i32)out;
            }
        } else {
            rc = fs(vm, ARKVM_FS_READ, a0, a1, a2, &out);
            if (rc == 0) {
                rc = (arkvm_i32)out;
            }
        }
        break;
    }

    case LX_NR_OPENAT: {
        arkvm_u32 lflags = 0u;
        const char *path = cstr(vm, a1, ARKVM_PATH_MAX + 1u);
        if (path == 0) {
            rc = -LX_EFAULT;
            break;
        }
        if ((arkvm_i32)a0 != LX_AT_FDCWD && (a0 & a1) != 0u) {
            /* 非 AT_FDCWD 的 dirfd：本档没有 fd→目录的能力 */
            rc = -LX_ENOSYS;
            break;
        }
        if ((a2 & LX_O_WRONLY) != 0u && (a2 & LX_O_RDWR) == 0u) {
            lflags |= ARKVM_O_WRONLY;
        } else if ((a2 & LX_O_RDWR) != 0u) {
            lflags |= ARKVM_O_RDWR;
        }
        if ((a2 & LX_O_CREAT) != 0u) {
            lflags |= ARKVM_O_CREAT;
        }
        if ((a2 & LX_O_TRUNC) != 0u) {
            lflags |= ARKVM_O_TRUNC;
        }
        if ((a2 & LX_O_APPEND) != 0u) {
            lflags |= ARKVM_O_APPEND;
        }
        rc = fs(vm, ARKVM_FS_OPEN, a1, lflags, a3 & 0x1FFu, &out);
        if (rc == 0) {
            rc = (arkvm_i32)out;
        }
        break;
    }

    case LX_NR_CLOSE:
        rc = fs(vm, ARKVM_FS_CLOSE, a0, 0, 0, &out);
        break;

    case LX_NR_LSEEK:
        rc = fs(vm, ARKVM_FS_SEEK, a0, a1, a2, &out);
        if (rc == 0) {
            rc = (arkvm_i32)out;
        }
        break;

    case LX_NR_WRITEV: {
        arkvm_u32 cnt = a2;
        arkvm_u32 i;
        arkvm_i32 total = 0;
        if (cnt > LX_IOV_MAX || gp(vm, a1, cnt * LX_IOV_SIZE) == 0) {
            rc = -LX_EINVAL;
            break;
        }
        rc = 0;
        for (i = 0; i < cnt; i++) {
            arkvm_u32 base, len;
            if (rd_u32(vm, a1 + i * LX_IOV_SIZE, &base) != 0 ||
                rd_u32(vm, a1 + i * LX_IOV_SIZE + 4u, &len) != 0) {
                rc = -LX_EFAULT;
                break;
            }
            if (len == 0u) {
                continue;
            }
            if ((arkvm_u32)total + len > LX_IOV_TOTAL_MAX) {
                break;      /* docs §2：单次总长上限 4 KB */
            }
            if (a0 == 1u || a0 == 2u) {
                void *p = gp(vm, base, len);
                if (p == 0) {
                    rc = -LX_EFAULT;
                    break;
                }
                {
                    arkvm_i32 n = vm->port->console_write(vm->port_ctx, a0,
                                                          (const arkvm_u8 *)p, len);
                    if (n < 0) {
                        rc = n;
                        break;
                    }
                    total += n;
                }
            } else {
                /* svc 的 FS_WRITE/FS_READ 把"实际字节数"作为返回值给出（out 不用），
                   这里必须累加返回值：曾经写成累加 out，writev/readv 恒返回 0。 */
                arkvm_i32 n = fs(vm, ARKVM_FS_WRITE, a0, base, len, &out);
                if (n < 0) {
                    rc = n;
                    break;
                }
                total += n;
                if (n < (arkvm_i32)len) {
                    break;
                }
            }
        }
        if (rc == 0) {
            rc = total;
        }
        break;
    }

    case LX_NR_READV: {
        arkvm_u32 cnt = a2;
        arkvm_u32 i;
        arkvm_i32 total = 0;
        if (cnt > LX_IOV_MAX || gp(vm, a1, cnt * LX_IOV_SIZE) == 0) {
            rc = -LX_EINVAL;
            break;
        }
        rc = 0;
        for (i = 0; i < cnt; i++) {
            arkvm_u32 base, len;
            if (rd_u32(vm, a1 + i * LX_IOV_SIZE, &base) != 0 ||
                rd_u32(vm, a1 + i * LX_IOV_SIZE + 4u, &len) != 0) {
                rc = -LX_EFAULT;
                break;
            }
            if (len == 0u) {
                continue;
            }
            if ((arkvm_u32)total + len > LX_IOV_TOTAL_MAX) {
                break;      /* docs §2：单次总长上限 4 KB */
            }
            if (a0 == 0u) {
                break;      /* stdin 在 PC 端口就是 EOF */
            }
            {
                arkvm_i32 n = fs(vm, ARKVM_FS_READ, a0, base, len, &out);
                if (n < 0) {
                    rc = n;
                    break;
                }
                total += n;
                if (n < (arkvm_i32)len) {
                    break;
                }
            }
        }
        if (rc == 0) {
            rc = total;
        }
        break;
    }

    case LX_NR_NEWFSTATAT:
        rc = do_stat(vm, a1, a2);
        break;

    case LX_NR_FSTAT: {
        if (a0 < 3u) {
            /* 标准流：字符设备。fd >= 3 没有 fd→路径的能力，见 docs §2 说明 */
            arkvm_stat_t st;
            if (gp(vm, a1, LX_ST_SIZE_BYTES) == 0) {
                rc = -LX_EFAULT;
                break;
            }
            st.mode = 0u;
            st.size = 0u;
            st.mtime = 0u;
            st.reserved = 0u;
            rc = stat_to_linux(vm, &st, a1);
            if (rc == 0) {
                (void)wr_u32(vm, a1 + LX_ST_MODE, LX_S_IFCHR | 0620u);
                (void)wr_u32(vm, a1 + LX_ST_INO, 0u);
            }
        } else {
            rc = do_fstat(vm, (arkvm_u32)a0, (arkvm_u32)a1);
        }
        break;
    }

    case LX_NR_BRK:
        rc = do_brk(vm, a0);
        break;

    case LX_NR_MMAP:
        rc = do_mmap(vm, a0, a1, a2, a3);
        break;

    case LX_NR_MUNMAP: {
        arkvm_u32 len = (a1 + 4095u) & ~4095u;
        if (a0 < vm->base_va || len == 0u ||
            (arkvm_u32)(a0 - vm->base_va) > vm->size ||
            (arkvm_u32)(a0 - vm->base_va) + len > vm->size) {
            rc = -LX_EINVAL;
        } else {
            rc = 0;     /* 记账式释放：不回收，见 docs §4 */
        }
        break;
    }

    case LX_NR_MPROTECT: {
        arkvm_u32 len = (a1 + 4095u) & ~4095u;
        if (a0 < vm->base_va || len == 0u ||
            (arkvm_u32)(a0 - vm->base_va) > vm->size ||
            (arkvm_u32)(a0 - vm->base_va) + len > vm->size) {
            rc = -LX_ENOMEM;
        } else {
            rc = 0;     /* 解释器层不做页级保护，假成功（docs §4 已登记）；
                           真正的越界隔离由宿主 MPU/PMP 窗口提供 */
        }
        break;
    }

    case LX_NR_CLOCK_GETTIME: {
        arkvm_u64 us = now_us(vm);
        if (a0 == LX_CLOCK_REALTIME) {
            rc = -LX_ENOSYS;        /* 无墙上时钟，不编造（与 Ark RTOS 同口径） */
            break;
        }
        if (a0 != LX_CLOCK_MONOTONIC && a0 != LX_CLOCK_MONOTONIC_RAW &&
            a0 != LX_CLOCK_BOOTTIME) {
            rc = -LX_EINVAL;
            break;
        }
        {
            arkvm_u32 rem = 0u;
            arkvm_u32 sec = lx_divmod_u64(us, 1000000u, &rem);
            rc = wr_u32(vm, a1, sec);
            if (rc == 0) {
                rc = wr_u32(vm, a1 + 4u, rem * 1000u);
            }
        }
        break;
    }

    case LX_NR_GETTIMEOFDAY: {
        arkvm_u64 us = now_us(vm);
        {
            arkvm_u32 usec = 0u;
            arkvm_u32 sec = lx_divmod_u64(us, 1000000u, &usec);
            rc = wr_u32(vm, a0, sec);
            if (rc == 0) {
                rc = wr_u32(vm, a0 + 4u, usec);
            }
        }
        break;
    }

    case LX_NR_NANOSLEEP: {
        arkvm_u32 sec = 0, nsec = 0;
        arkvm_u64 us;
        if (rd_u32(vm, a0, &sec) != 0 || rd_u32(vm, a0 + 4u, &nsec) != 0) {
            rc = -LX_EFAULT;
            break;
        }
        if (nsec >= 1000000000u) {
            rc = -LX_EINVAL;
            break;
        }
        us = (arkvm_u64)sec * 1000000u + (arkvm_u64)lx_divmod_u64((arkvm_u64)nsec, 1000u, 0);
        if (us > 0xFFFFFFFFu) {
            us = 0xFFFFFFFFu;
        }
        rc = svc(vm, ARKVM_SYS_SLEEP_US, 0, (arkvm_word_t)us, 0, 0, 0, 0, &out);
        if (rc == 0 && a1 != 0u) {
            (void)wr_u32(vm, a1, 0u);
            (void)wr_u32(vm, a1 + 4u, 0u);
        }
        break;
    }

    case LX_NR_SCHED_YIELD:
        rc = svc(vm, ARKVM_SYS_YIELD, 0, 0, 0, 0, 0, 0, &out);
        break;

    case LX_NR_UNAME: {
        arkvm_u8 *p = (arkvm_u8 *)gp(vm, a0, LX_UTS_SIZE);
        static const char *const f[6] = {
            "Linux", "arkvm", "6.0.0-arkvm", "#1 ark_vm", "riscv32", "(none)"
        };
        arkvm_u32 i, k;
        if (p == 0) {
            rc = -LX_EFAULT;
            break;
        }
        for (i = 0; i < LX_UTS_SIZE; i++) {
            p[i] = 0u;
        }
        for (i = 0; i < 6u; i++) {
            for (k = 0; f[i][k] != '\0' && k + 1u < LX_UTS_LEN; k++) {
                p[i * LX_UTS_LEN + k] = (arkvm_u8)f[i][k];
            }
        }
        rc = 0;
        break;
    }

    case LX_NR_GETCWD: {
        arkvm_u8 *p = (arkvm_u8 *)gp(vm, a0, a1);
        arkvm_u32 out = 0;
        arkvm_i32 g;
        if (p == 0) {
            rc = -LX_EFAULT;
            break;
        }
        if (a1 < 2u) {
            rc = -LX_ERANGE;
            break;
        }
        /* 先问宿主：宿主没给（-ENOSYS）才退回固定的 "/"（保留旧行为，
           让不实现 fs_getcwd 的端口仍能跑通基本的 getcwd 用例）。 */
        g = fs(vm, ARKVM_FS_GETCWD, a0, a1, 0, &out);
        if (g == 0) {
            rc = (arkvm_i32)out;            /* Linux 口径：长度含结尾 0 */
        } else if (g == -LX_ENOSYS) {
            p[0] = (arkvm_u8)'/';
            p[1] = 0u;
            rc = 2;
        } else {
            rc = g;
        }
        break;
    }

    case LX_NR_GETPID:
    case LX_NR_GETTID:
    case LX_NR_GETEUID:
    case LX_NR_GETEGID:
        rc = 1;
        break;
    case LX_NR_GETPPID:
        rc = 0;
        break;
    case LX_NR_GETUID:
    case LX_NR_GETGID:
        rc = 0;
        break;

    case LX_NR_SET_TID_ADDRESS:
        rc = 1;
        break;

    case LX_NR_RT_SIGACTION:
    case LX_NR_RT_SIGPROCMASK:
        rc = 0;     /* 假成功：无信号投递（docs §3） */
        break;

    case LX_NR_RISCV_FLUSH_ICACHE:
        rc = 0;
        break;

    case LX_NR_PRLIMIT64: {
        if (a3 != 0u) {
            arkvm_u64 lim = (a1 == LX_RLIMIT_STACK) ? (arkvm_u64)vm->stack_size : 0x40000000u;
            rc = wr_u64(vm, a3, lim);
            if (rc == 0) {
                rc = wr_u64(vm, a3 + 8u, lim);
            }
            break;
        }
        rc = 0;
        break;
    }

    case LX_NR_GETRANDOM: {
        arkvm_u8 *p = (arkvm_u8 *)gp(vm, a0, a1);
        arkvm_u32 i;
        arkvm_u32 s;
        if (a1 != 0u && p == 0) {
            rc = -LX_EFAULT;
            break;
        }
        if (vm->port != 0 && vm->port->rng != 0) {
            for (i = 0; i + 4u <= a1; i += 4u) {
                arkvm_i32 r = (arkvm_i32)vm->port->rng(vm->port_ctx);
                p[i] = (arkvm_u8)(r & 0xFF);
                p[i + 1u] = (arkvm_u8)((r >> 8) & 0xFF);
                p[i + 2u] = (arkvm_u8)((r >> 16) & 0xFF);
                p[i + 3u] = (arkvm_u8)((r >> 24) & 0xFF);
            }
            rc = (arkvm_i32)a1;
            break;
        }
        s = (arkvm_u32)(now_us(vm) ^ 0x9E3779B9u);
        if (s == 0u) {
            s = 0x1234567u;
        }
        for (i = 0; i < a1; i++) {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            p[i] = (arkvm_u8)(s & 0xFFu);
        }
        rc = (arkvm_i32)a1;
        break;
    }

    case LX_NR_IOCTL: {
        if (a1 == LX_TIOCGWINSZ) {
            arkvm_u8 *p = (arkvm_u8 *)gp(vm, a2, LX_WINSIZE_SIZE);
            if (p == 0) {
                rc = -LX_EFAULT;
                break;
            }
            (void)wr_u32(vm, a2, 24u);
            (void)wr_u32(vm, a2 + 4u, 80u);
            rc = 0;
            break;
        }
        if (a1 == LX_FIONBIO) {
            rc = 0;
            break;
        }
        rc = -LX_ENOTTY;
        break;
    }

    case LX_NR_FCNTL: {
        switch (a1) {
        case 0u:            /* F_DUPFD */
        case 2u:            /* F_SETFD */
        case 4u:            /* F_SETFL */
            rc = 0;
            break;
        case 1u:            /* F_GETFD */
        case 3u:            /* F_GETFL */
            rc = 0;
            break;
        default:
            rc = -LX_EINVAL;
            break;
        }
        break;
    }

    case LX_NR_MKDIRAT:
        rc = fs(vm, ARKVM_FS_MKDIR, a1, 0, 0, &out);
        break;

    case LX_NR_UNLINKAT: {
        arkvm_u32 lflags = 0u;
        (void)lflags;
        rc = fs(vm, ARKVM_FS_UNLINK, a1, 0, 0, &out);
        break;
    }

    default:
        note_nosys(vm, nr);
        rc = -LX_ENOSYS;
        break;
    }

    if (rc == ARKVM_EAGAIN) {
        /* Linux 人格不开阻塞协议：服务说"稍后"就照实回 -EAGAIN */
        rc = -LX_EAGAIN;
    }
    ret(vm, rc);
    return ARKVM_OK;
}

#endif /* !ARKVM_NO_LINUX */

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

/* ===== svc/arkvm_svc.c ===== */
/**
* @file arkvm_svc.c
* @brief 可移植服务中枢实现（event / sync / mq / timer / mempool / fs / net）
* @details 三条实现纪律
*
*          1) **不阻塞**：拿不到资源就回 -ARKVM_EAGAIN，由 core 退 pc + 让出后重试。
*             这样这里没有一行和调度器耦合的代码，裸机/RTOS/PC 同源。
*             超时用"进入等待时记下的绝对到期时刻"判定，重试时判一次即可。
*          2) **句柄带代数**：句柄 = 代数<<8 | 槽位。对象销毁后代数 +1，
*             老句柄再用必然 -EINVAL——这比"复用了同一个槽位，老句柄操作到新对象"
*             安全，也让负对照用例能写死"销毁后再调用必须失败"。
*          3) **指针先校验**：guest 指针一律 arkvm_guest_ptr()，路径先拷进栈上
*             96 字节缓冲再交给 host 回调——绝不把 guest 指针递给文件系统。
*
* @author xw
*/

/* ---------------------------------------------------------------- 小工具 */

static void zero_mem(void *p, arkvm_u32 n)
{
    arkvm_u8 *d = (arkvm_u8 *)p;
    arkvm_u32 i;
    for (i = 0; i < n; i++) {
        d[i] = 0u;
    }
}

static void copy_mem(void *dst, const void *src, arkvm_u32 n)
{
    arkvm_u8 *d = (arkvm_u8 *)dst;
    const arkvm_u8 *s = (const arkvm_u8 *)src;
    arkvm_u32 i;
    for (i = 0; i < n; i++) {
        d[i] = s[i];
    }
}

static arkvm_u32 svc_now(arkvm_svc_t *s)
{
    if (s->host.now_us != 0) {
        return s->host.now_us(s->host.ctx);
    }
    s->now_us += 1000u;
    return s->now_us;
}

static int inst_ok(const arkvm_svc_t *s, int inst)
{
    return inst >= 0 && inst < ARKVM_SVC_MAX_INST && s->inst[inst].used;
}

/** @brief 当前实例在等某个对象时是否已到期；到期返回 1 并清登记 */
static int wait_expired(arkvm_svc_t *s, int inst, arkvm_u32 handle, arkvm_u32 now)
{
    if (s->inst[inst].wait_handle != handle) {
        return 0;
    }
    if (s->inst[inst].wait_deadline == 0u) {
        return 0;
    }
    if ((arkvm_i32)(now - s->inst[inst].wait_deadline) < 0) {
        return 0;
    }
    s->inst[inst].wait_handle = 0u;
    s->inst[inst].wait_deadline = 0u;
    return 1;
}

/**
* @brief 进入一次等待
* @param o 正在等的对象（可为 0）；超时/拒绝时顺手把它上面的等待者位清掉，
*          否则"等过一次超时"会在对象上留下永久 waiters 位，销毁永远 -EBUSY
* @return -EAGAIN（稍后重试）或 -ETIMEDOUT（本次到期）或 -EBUSY（timeout=0）
*/
static arkvm_i32 wait_enter(arkvm_svc_t *s, int inst, arkvm_svc_obj_t *o,
                            arkvm_u32 handle, arkvm_u32 timeout_us)
{
    arkvm_u32 now = svc_now(s);

    if (timeout_us == ARKVM_TIMEOUT_NONE) {
        if (o != 0) {
            o->waiters &= ~(1u << (arkvm_u32)inst);
        }
        return ARKVM_EBUSY;      /* 不等待：明确拒绝，避免 core 无休止重试 */
    }
    if (wait_expired(s, inst, handle, now)) {
        if (o != 0) {
            o->waiters &= ~(1u << (arkvm_u32)inst);
        }
        return ARKVM_ETIMEDOUT;
    }
    if (s->inst[inst].wait_handle != handle) {
        s->inst[inst].wait_handle = handle;
        s->inst[inst].wait_deadline = (timeout_us == ARKVM_TIMEOUT_FOREVER)
                                        ? 0u : (now + timeout_us);
    }
    return ARKVM_EAGAIN;
}

/** @brief 本次调用成功：撤掉等待登记 */
static void wait_done(arkvm_svc_t *s, int inst)
{
    s->inst[inst].wait_handle = 0u;
    s->inst[inst].wait_deadline = 0u;
}

/* ---------------------------------------------------------------- 对象 */

static arkvm_u32 handle_make(arkvm_u32 idx, arkvm_u32 gen)
{
    return (gen << 8) | (idx & ARKVM_HANDLE_INDEX_MASK);
}

static arkvm_svc_obj_t *obj_get(arkvm_svc_t *s, arkvm_u32 h)
{
    arkvm_u32 idx;
    arkvm_svc_obj_t *o;

    if (h == 0u) {
        return 0;
    }
    idx = ARKVM_HANDLE_INDEX(h);
    if (idx >= ARKVM_SVC_MAX_OBJECTS) {
        return 0;
    }
    o = &s->objs[idx];
    if (o->kind == ARKVM_OBJ_FREE || o->gen != ARKVM_HANDLE_GEN(h)) {
        return 0;
    }
    return o;
}

static arkvm_u32 obj_new(arkvm_svc_t *s, arkvm_u32 kind)
{
    arkvm_u32 i;

    for (i = 0; i < ARKVM_SVC_MAX_OBJECTS; i++) {
        arkvm_svc_obj_t *o = &s->objs[i];
        if (o->kind == ARKVM_OBJ_FREE) {
            arkvm_u32 gen = (arkvm_u32)o->gen + 1u;
            zero_mem(o, sizeof(*o));
            o->gen = (arkvm_u16)(gen & 0xFFFFu);
            if (o->gen == 0u) {
                o->gen = 1u;
            }
            o->kind = (arkvm_u16)kind;
            return handle_make(i, o->gen);
        }
    }
    return ARKVM_HANDLE_NONE;
}

static void obj_free(arkvm_svc_obj_t *o)
{
    arkvm_u32 gen = (arkvm_u32)o->gen + 1u;
    zero_mem(o, sizeof(*o));
    o->gen = (arkvm_u16)(gen & 0xFFFFu);
    if (o->gen == 0u) {
        o->gen = 1u;
    }
    o->kind = ARKVM_OBJ_FREE;
}

static arkvm_u32 popcount32(arkvm_u32 v)
{
    arkvm_u32 n = 0;
    while (v != 0u) {
        n += (v & 1u);
        v >>= 1;
    }
    return n;
}

/**
* @brief 取 guest 路径：拷进 host 缓冲（NUL 结尾）
* @return 1 成功；0 超长（-ENAMETOOLONG）；-1 指针非法（-EFAULT）
*/
static int guest_path(arkvm_vm *vm, arkvm_u32 va, char *dst, arkvm_u32 cap)
{
    arkvm_u32 i;
    arkvm_u8 *p = (arkvm_u8 *)arkvm_guest_ptr(vm, va, 1u);

    if (p == 0) {
        return -1;
    }
    for (i = 0; i + 1u < cap; i++) {
        if ((arkvm_u32)(va - vm->base_va) + i >= vm->size) {
            return -1;
        }
        if (p[i] == 0u) {
            dst[i] = 0;
            return 1;
        }
        dst[i] = (char)p[i];
    }
    return 0;   /* 超过 cap-1：-ENAMETOOLONG */
}

/** @brief guest_path 的返回值 → errno */
static arkvm_i32 path_err(int pr)
{
    return pr < 0 ? ARKVM_EFAULT : ARKVM_ENAMETOOLONG;
}

/* ---------------------------------------------------------------- event */

static arkvm_i32 ev_call(arkvm_svc_t *s, int inst, arkvm_u32 sub,
                         const arkvm_word_t *a, arkvm_u32 *out)
{
    arkvm_svc_obj_t *o;

    switch (sub) {
    case ARKVM_EVENT_CREATE: {
        arkvm_u32 h = obj_new(s, ARKVM_OBJ_EVENT);
        if (h == ARKVM_HANDLE_NONE) {
            return ARKVM_ENOMEM;
        }
        o = obj_get(s, h);
        o->manual_clear = (arkvm_u8)((a[0] & ARKVM_EVENT_F_MANUAL_CLEAR) != 0u);
        *out = h;
        return 0;
    }
    case ARKVM_EVENT_DESTROY:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0) {
            return ARKVM_EINVAL;
        }
        if (o->waiters != 0u) {
            return ARKVM_EBUSY;
        }
        obj_free(o);
        return 0;

    case ARKVM_EVENT_SET:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0) {
            return ARKVM_EINVAL;
        }
        o->bits |= (arkvm_u32)a[1];
        wait_done(s, inst);       /* 置位方也可能在等：不特殊处理，语义上无影响 */
        return 0;

    case ARKVM_EVENT_CLEAR:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0) {
            return ARKVM_EINVAL;
        }
        o->bits &= ~(arkvm_u32)a[1];
        return 0;

    case ARKVM_EVENT_GET:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0) {
            return ARKVM_EINVAL;
        }
        *out = o->bits;
        return 0;

    case ARKVM_EVENT_WAIT: {
        arkvm_u32 want = (arkvm_u32)a[1];
        arkvm_u32 mode = (arkvm_u32)a[2];
        arkvm_u32 got;
        arkvm_i32 rc;

        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || want == 0u || mode > ARKVM_EVENT_ALL) {
            return ARKVM_EINVAL;
        }
        got = o->bits & want;
        if ((mode == ARKVM_EVENT_ANY && got != 0u) ||
            (mode == ARKVM_EVENT_ALL && got == want)) {
            *out = o->bits;
            if (!o->manual_clear) {
                o->bits &= ~want;
            }
            o->waiters &= ~(1u << (arkvm_u32)inst);
            wait_done(s, inst);
            return 0;
        }
        o->waiters |= (1u << (arkvm_u32)inst);
        rc = wait_enter(s, inst, o, (arkvm_u32)a[0], (arkvm_u32)a[3]);
        return rc;
    }
    default:
        return ARKVM_ENOSYS;
    }
}

/* ---------------------------------------------------------------- sync */


/**
* @brief 互斥量获取：成功 0；自己持有 -EDEADLK；被占 -EAGAIN/-ETIMEDOUT/-EBUSY
* @note 不实现递归锁：同一实例重复 lock 一律 -EDEADLK，避免"忘了 unlock"
*       被静默吃掉（那类缺陷在板上表现为随机卡死，最难查）。
*/
static arkvm_i32 mutex_lock_common(arkvm_svc_t *s, int inst, arkvm_u32 h,
                                   arkvm_u32 timeout_us, int try_only)
{
    arkvm_svc_obj_t *o = obj_get(s, h);

    if (o == 0 || o->kind != ARKVM_OBJ_MUTEX) {
        return ARKVM_EINVAL;
    }
    if (o->owner == (arkvm_u32)inst + 1u) {
        return ARKVM_EDEADLK;
    }
    if (o->owner == 0u) {
        o->owner = (arkvm_u32)inst + 1u;
        o->waiters &= ~(1u << (arkvm_u32)inst);
        wait_done(s, inst);
        return 0;
    }
    if (try_only) {
        return ARKVM_EBUSY;
    }
    o->waiters |= (1u << (arkvm_u32)inst);
    return wait_enter(s, inst, o, h, timeout_us);
}

static arkvm_i32 sync_call(arkvm_svc_t *s, int inst, arkvm_u32 sub,
                           const arkvm_word_t *a, arkvm_u32 *out)
{
    arkvm_svc_obj_t *o;

    switch (sub) {
    case ARKVM_SYNC_SEM_CREATE: {
        arkvm_u32 init = (arkvm_u32)a[0];
        arkvm_u32 max = (arkvm_u32)a[1];
        arkvm_u32 h;
        if (max != 0u && init > max) {
            return ARKVM_EINVAL;
        }
        h = obj_new(s, ARKVM_OBJ_SEM);
        if (h == ARKVM_HANDLE_NONE) {
            return ARKVM_ENOMEM;
        }
        o = obj_get(s, h);
        o->count = init;
        o->cap = max;
        *out = h;
        return 0;
    }
    case ARKVM_SYNC_SEM_WAIT:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_SEM) {
            return ARKVM_EINVAL;
        }
        if (o->count > 0u) {
            o->count--;
            o->waiters &= ~(1u << (arkvm_u32)inst);
            wait_done(s, inst);
            *out = o->count;
            return 0;
        }
        o->waiters |= (1u << (arkvm_u32)inst);
        return wait_enter(s, inst, o, (arkvm_u32)a[0], (arkvm_u32)a[1]);

    case ARKVM_SYNC_SEM_POST:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_SEM) {
            return ARKVM_EINVAL;
        }
        if (o->cap != 0u && o->count >= o->cap) {
            return ARKVM_ERANGE;
        }
        o->count++;
        *out = o->count;
        return 0;

    case ARKVM_SYNC_SEM_GET:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_SEM) {
            return ARKVM_EINVAL;
        }
        *out = o->count;
        return 0;

    case ARKVM_SYNC_MUTEX_CREATE: {
        arkvm_u32 h = obj_new(s, ARKVM_OBJ_MUTEX);
        if (h == ARKVM_HANDLE_NONE) {
            return ARKVM_ENOMEM;
        }
        *out = h;
        return 0;
    }
    case ARKVM_SYNC_MUTEX_LOCK:
        return mutex_lock_common(s, inst, (arkvm_u32)a[0], (arkvm_u32)a[1], 0);

    case ARKVM_SYNC_MUTEX_TRYLOCK:
        return mutex_lock_common(s, inst, (arkvm_u32)a[0], 0u, 1);

    case ARKVM_SYNC_MUTEX_UNLOCK:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_MUTEX) {
            return ARKVM_EINVAL;
        }
        if (o->owner != (arkvm_u32)inst + 1u) {
            return ARKVM_EPERM;
        }
        o->owner = 0u;
        o->waiters &= ~(1u << (arkvm_u32)inst);
        return 0;

    case ARKVM_SYNC_COND_CREATE: {
        arkvm_u32 h = obj_new(s, ARKVM_OBJ_COND);
        if (h == ARKVM_HANDLE_NONE) {
            return ARKVM_ENOMEM;
        }
        *out = h;
        return 0;
    }
    case ARKVM_SYNC_COND_WAIT: {
        arkvm_svc_obj_t *c = obj_get(s, (arkvm_u32)a[0]);
        arkvm_svc_obj_t *m = obj_get(s, (arkvm_u32)a[1]);
        if (c == 0 || c->kind != ARKVM_OBJ_COND || m == 0 || m->kind != ARKVM_OBJ_MUTEX) {
            return ARKVM_EINVAL;
        }
        if (c->count > 0u) {
            /* 已有唤醒令牌：消费一个，再重新拿锁 */
            c->count--;
            c->waiters &= ~(1u << (arkvm_u32)inst);
            if (m->owner == 0u) {
                m->owner = (arkvm_u32)inst + 1u;
                wait_done(s, inst);
                return 0;
            }
            if (m->owner == (arkvm_u32)inst + 1u) {
                return ARKVM_EDEADLK;
            }
            m->waiters |= (1u << (arkvm_u32)inst);
            return wait_enter(s, inst, m, (arkvm_u32)a[1], (arkvm_u32)a[2]);
        }
        /* 重试路径（core 退 pc 再来）此时锁已经在上一次被自己放掉，
         * 所以"必须持锁"只对第一次进入成立：位图里已有自己就跳过检查。 */
        if ((c->waiters & (1u << (arkvm_u32)inst)) == 0u) {
            if (m->owner != (arkvm_u32)inst + 1u) {
                return ARKVM_EPERM;   /* 等条件变量必须先持锁 */
            }
            m->owner = 0u;            /* 释放互斥量，进入等待 */
            c->waiters |= (1u << (arkvm_u32)inst);
        }
        return wait_enter(s, inst, c, (arkvm_u32)a[0], (arkvm_u32)a[2]);
    }
    case ARKVM_SYNC_COND_SIGNAL:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_COND) {
            return ARKVM_EINVAL;
        }
        if (o->waiters != 0u) {
            arkvm_u32 bit = o->waiters & (0u - o->waiters);   /* 最低位一个等待者 */
            o->waiters &= ~bit;
            o->count++;                                        /* 记一个令牌给它 */
        }
        return 0;

    case ARKVM_SYNC_COND_BCAST:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_COND) {
            return ARKVM_EINVAL;
        }
        o->count += popcount32(o->waiters);
        o->waiters = 0u;
        return 0;

    case ARKVM_SYNC_DESTROY:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0) {
            return ARKVM_EINVAL;
        }
        if (o->waiters != 0u) {
            return ARKVM_EBUSY;
        }
        if (o->kind == ARKVM_OBJ_MUTEX && o->owner != 0u) {
            return ARKVM_EBUSY;
        }
        if (o->kind == ARKVM_OBJ_SEM && o->count > 0u) {
            /* 计数还有：允许销毁，语义上等价于"丢弃未消费的唤醒" */
        }
        obj_free(o);
        return 0;

    default:
        return ARKVM_ENOSYS;
    }
}

/* ---------------------------------------------------------------- mq */

static arkvm_i32 mq_call(arkvm_svc_t *s, int inst, arkvm_u32 sub,
                         const arkvm_word_t *a, arkvm_u32 *out)
{
    arkvm_svc_obj_t *o;

    switch (sub) {
    case ARKVM_MQ_CREATE: {
        arkvm_u32 cap = (arkvm_u32)a[0];
        arkvm_u32 esz = (arkvm_u32)a[1];
        arkvm_u32 h;
        if (cap == 0u || esz == 0u || cap > 0xFFFFu) {
            return ARKVM_EINVAL;
        }
        if (cap * esz > ARKVM_SVC_MQ_BYTES || esz > ARKVM_SVC_MQ_BYTES) {
            return ARKVM_ENOMEM;      /* 中枢静态缓冲放不下这么大的队列 */
        }
        h = obj_new(s, ARKVM_OBJ_MQ);
        if (h == ARKVM_HANDLE_NONE) {
            return ARKVM_ENOMEM;
        }
        o = obj_get(s, h);
        o->cap = cap;
        o->esz = esz;
        *out = h;
        return 0;
    }
    case ARKVM_MQ_SEND: {
        arkvm_vm *vm = s->inst[inst].vm;
        arkvm_u8 *p = (arkvm_u8 *)arkvm_guest_ptr(vm, (arkvm_u32)a[1], 1u);
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_MQ) {
            return ARKVM_EINVAL;
        }
        if (p == 0 || arkvm_guest_ptr(vm, (arkvm_u32)a[1], o->esz) == 0) {
            return ARKVM_EFAULT;
        }
        if (o->count < o->cap) {
            copy_mem(&o->buf[o->tail * o->esz], p, o->esz);
            o->tail = (o->tail + 1u) % o->cap;
            o->count++;
            o->waiters &= ~(1u << (arkvm_u32)inst);
            wait_done(s, inst);
            *out = o->count;
            return 0;
        }
        o->waiters |= (1u << (arkvm_u32)inst);
        return wait_enter(s, inst, o, (arkvm_u32)a[0], (arkvm_u32)a[2]);
    }
    case ARKVM_MQ_RECV: {
        arkvm_vm *vm = s->inst[inst].vm;
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_MQ) {
            return ARKVM_EINVAL;
        }
        if (arkvm_guest_ptr(vm, (arkvm_u32)a[1], o->esz) == 0) {
            return ARKVM_EFAULT;
        }
        if (o->count > 0u) {
            copy_mem(arkvm_guest_ptr(vm, (arkvm_u32)a[1], o->esz),
                     &o->buf[o->head * o->esz], o->esz);
            o->head = (o->head + 1u) % o->cap;
            o->count--;
            o->waiters &= ~(1u << (arkvm_u32)inst);
            wait_done(s, inst);
            *out = o->count;
            return 0;
        }
        o->waiters |= (1u << (arkvm_u32)inst);
        return wait_enter(s, inst, o, (arkvm_u32)a[0], (arkvm_u32)a[2]);
    }
    case ARKVM_MQ_COUNT:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_MQ) {
            return ARKVM_EINVAL;
        }
        *out = o->count;
        return 0;

    case ARKVM_MQ_DESTROY:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_MQ) {
            return ARKVM_EINVAL;
        }
        if (o->count != 0u || o->waiters != 0u) {
            return ARKVM_EBUSY;
        }
        obj_free(o);
        return 0;

    default:
        return ARKVM_ENOSYS;
    }
}

/* ---------------------------------------------------------------- timer */

static arkvm_i32 timer_call(arkvm_svc_t *s, int inst, arkvm_u32 sub,
                            const arkvm_word_t *a, arkvm_u32 *out)
{
    arkvm_svc_obj_t *o;
    arkvm_u32 now = svc_now(s);

    switch (sub) {
    case ARKVM_TIMER_CREATE: {
        arkvm_u32 period = (arkvm_u32)a[0];
        arkvm_u32 h;
        if (period == 0u) {
            return ARKVM_EINVAL;
        }
        h = obj_new(s, ARKVM_OBJ_TIMER);
        if (h == ARKVM_HANDLE_NONE) {
            return ARKVM_ENOMEM;
        }
        o = obj_get(s, h);
        o->period_us = period;
        o->reload = (arkvm_u8)(a[1] != 0u);
        *out = h;
        return 0;
    }
    case ARKVM_TIMER_START:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_TIMER) {
            return ARKVM_EINVAL;
        }
        o->armed = 1u;
        o->expire_us = now + o->period_us;
        wait_done(s, inst);
        return 0;

    case ARKVM_TIMER_STOP:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_TIMER) {
            return ARKVM_EINVAL;
        }
        if (o->armed != 0u && (arkvm_i32)(o->expire_us - now) > 0) {
            *out = o->expire_us - now;
        } else {
            *out = 0u;
        }
        o->armed = 0u;
        return 0;

    case ARKVM_TIMER_WAIT:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_TIMER) {
            return ARKVM_EINVAL;
        }
        if (o->armed == 0u) {
            return ARKVM_EINVAL;
        }
        if ((arkvm_i32)(now - o->expire_us) >= 0) {
            if (o->reload != 0u) {
                o->expire_us += o->period_us;
                if ((arkvm_i32)(now - o->expire_us) >= 0) {
                    o->expire_us = now + o->period_us;   /* 落后太多：重新对齐 */
                }
            } else {
                o->armed = 0u;
            }
            o->waiters &= ~(1u << (arkvm_u32)inst);
            wait_done(s, inst);
            return 0;
        }
        o->waiters |= (1u << (arkvm_u32)inst);
        return wait_enter(s, inst, o, (arkvm_u32)a[0], (arkvm_u32)a[1]);

    case ARKVM_TIMER_DESTROY:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_TIMER) {
            return ARKVM_EINVAL;
        }
        if (o->waiters != 0u) {
            return ARKVM_EBUSY;
        }
        obj_free(o);
        return 0;

    default:
        return ARKVM_ENOSYS;
    }
}

/* ---------------------------------------------------------------- mempool */

static arkvm_i32 pool_call(arkvm_svc_t *s, int inst, arkvm_u32 sub,
                           const arkvm_word_t *a, arkvm_u32 *out)
{
    arkvm_svc_obj_t *o;

    switch (sub) {
    case ARKVM_MEMPOOL_CREATE: {
        arkvm_vm *vm = s->inst[inst].vm;
        arkvm_u32 va = (arkvm_u32)a[0];
        arkvm_u32 len = (arkvm_u32)a[1];
        arkvm_u32 bsz = (arkvm_u32)a[2];
        arkvm_u32 blocks;
        arkvm_u32 h;

        if (bsz < 8u || (bsz & 3u) != 0u) {
            return ARKVM_EINVAL;          /* 块大小必须 4 字节对齐且不小于 8 */
        }
        if (len < bsz || arkvm_guest_ptr(vm, va, len) == 0) {
            return ARKVM_EFAULT;          /* 区域必须整段落在 arena 内 */
        }
        blocks = len / bsz;
        if (blocks > ARKVM_SVC_POOL_BLOCKS) {
            return ARKVM_ENOMEM;          /* 位图放不下 */
        }
        h = obj_new(s, ARKVM_OBJ_POOL);
        if (h == ARKVM_HANDLE_NONE) {
            return ARKVM_ENOMEM;
        }
        o = obj_get(s, h);
        o->va = va;
        o->len = len;
        o->esz = bsz;
        o->cap = blocks;
        *out = h;
        return 0;
    }
    case ARKVM_MEMPOOL_ALLOC: {
        arkvm_u32 i;
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_POOL) {
            return ARKVM_EINVAL;
        }
        for (i = 0; i < o->cap; i++) {
            arkvm_u32 w = i >> 5;
            arkvm_u32 b = 1u << (i & 31u);
            if ((o->map[w] & b) == 0u) {
                o->map[w] |= b;
                o->count++;
                *out = o->va + i * o->esz;
                return 0;
            }
        }
        return ARKVM_ENOMEM;
    }
    case ARKVM_MEMPOOL_FREE: {
        arkvm_u32 va = (arkvm_u32)a[1];
        arkvm_u32 off;
        arkvm_u32 i;
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_POOL) {
            return ARKVM_EINVAL;
        }
        if (va < o->va) {
            return ARKVM_EINVAL;
        }
        off = va - o->va;
        i = off / o->esz;
        if ((off % o->esz) != 0u || i >= o->cap) {
            return ARKVM_EINVAL;
        }
        if ((o->map[i >> 5] & (1u << (i & 31u))) == 0u) {
            return ARKVM_EINVAL;          /* 重复释放：负对照要能看见 */
        }
        o->map[i >> 5] &= ~(1u << (i & 31u));
        o->count--;
        return 0;
    }
    case ARKVM_MEMPOOL_STAT:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_POOL) {
            return ARKVM_EINVAL;
        }
        *out = (o->cap - o->count) | (o->cap << 16);
        return 0;

    case ARKVM_MEMPOOL_DESTROY:
        o = obj_get(s, (arkvm_u32)a[0]);
        if (o == 0 || o->kind != ARKVM_OBJ_POOL) {
            return ARKVM_EINVAL;
        }
        if (o->count != 0u) {
            return ARKVM_EBUSY;           /* 还有块没还：销毁会造出悬空指针 */
        }
        obj_free(o);
        return 0;

    default:
        return ARKVM_ENOSYS;
    }
}

/* ---------------------------------------------------------------- fs */

static int fd_alloc(arkvm_svc_t *s, int inst, arkvm_i32 hfd, arkvm_u8 kind)
{
    arkvm_u32 i;
    for (i = 0; i < ARKVM_SVC_MAX_FD; i++) {
        if (s->inst[inst].fd[i] < 0) {
            s->inst[inst].fd[i] = hfd;
            s->inst[inst].fd_kind[i] = kind;
            return (int)(i + 3u);        /* 0..2 留给标准输入输出 */
        }
    }
    return -1;
}

static arkvm_i32 fd_lookup(arkvm_svc_t *s, int inst, arkvm_u32 gfd, arkvm_u8 kind)
{
    arkvm_u32 i;
    if (gfd < 3u) {
        return ARKVM_EBADF;
    }
    i = gfd - 3u;
    if (i >= ARKVM_SVC_MAX_FD || s->inst[inst].fd[i] < 0 ||
        s->inst[inst].fd_kind[i] != kind) {
        return ARKVM_EBADF;
    }
    return s->inst[inst].fd[i];
}

static void fd_release(arkvm_svc_t *s, int inst, arkvm_u32 gfd)
{
    arkvm_u32 i = gfd - 3u;
    if (i < ARKVM_SVC_MAX_FD) {
        s->inst[inst].fd[i] = -1;
        s->inst[inst].fd_kind[i] = 0u;
    }
}

static arkvm_i32 fs_call(arkvm_svc_t *s, int inst, arkvm_u32 sub,
                         const arkvm_word_t *a, arkvm_u32 *out)
{
    arkvm_vm *vm = s->inst[inst].vm;
    const arkvm_svc_host_t *h = &s->host;

    switch (sub) {
    case ARKVM_FS_OPEN: {
        char path[ARKVM_PATH_MAX + 1];
        arkvm_i32 hfd;
        int gfd;
        if (h->fs_open == 0) {
            return ARKVM_ENOSYS;
        }
        {
            int pr = guest_path(vm, (arkvm_u32)a[0], path, sizeof(path));
            if (pr != 1) {
                return path_err(pr);
            }
        }
        hfd = h->fs_open(h->ctx, path, (arkvm_u32)a[1], (arkvm_u32)a[2]);
        if (hfd < 0) {
            return hfd;
        }
        gfd = fd_alloc(s, inst, hfd, 1u);
        if (gfd < 0) {
            (void)h->fs_close(h->ctx, hfd);
            return ARKVM_ENOMEM;
        }
        *out = (arkvm_u32)gfd;
        return 0;
    }
    case ARKVM_FS_READ: {
        arkvm_u32 len = (arkvm_u32)a[2];
        void *p;
        arkvm_i32 hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 1u);
        if (h->fs_read == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        p = arkvm_guest_ptr(vm, (arkvm_u32)a[1], len);
        if (p == 0 && len != 0u) {
            return ARKVM_EFAULT;
        }
        return h->fs_read(h->ctx, hfd, p, len);
    }
    case ARKVM_FS_WRITE: {
        arkvm_u32 len = (arkvm_u32)a[2];
        void *p;
        arkvm_i32 hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 1u);
        if (h->fs_write == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        p = arkvm_guest_ptr(vm, (arkvm_u32)a[1], len);
        if (p == 0 && len != 0u) {
            return ARKVM_EFAULT;
        }
        return h->fs_write(h->ctx, hfd, p, len);
    }
    case ARKVM_FS_CLOSE: {
        arkvm_i32 hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 1u);
        if (h->fs_close == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        fd_release(s, inst, (arkvm_u32)a[0]);
        return h->fs_close(h->ctx, hfd);
    }
    case ARKVM_FS_SEEK: {
        arkvm_i32 hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 1u);
        arkvm_u32 pos = 0u;
        arkvm_i32 rc;
        if (h->fs_seek == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        rc = h->fs_seek(h->ctx, hfd, (arkvm_i32)a[1], (arkvm_u32)a[2], &pos);
        if (rc < 0) {
            return rc;
        }
        *out = pos;
        return 0;
    }
    case ARKVM_FS_STAT: {
        char path[ARKVM_PATH_MAX + 1];
        arkvm_stat_t st;
        arkvm_stat_t *dst;
        if (h->fs_stat == 0) {
            return ARKVM_ENOSYS;
        }
        {
            int pr = guest_path(vm, (arkvm_u32)a[0], path, sizeof(path));
            if (pr != 1) {
                return path_err(pr);
            }
        }
        dst = (arkvm_stat_t *)arkvm_guest_ptr(vm, (arkvm_u32)a[1], sizeof(st));
        if (dst == 0) {
            return ARKVM_EFAULT;
        }
        zero_mem(&st, sizeof(st));
        {
            arkvm_i32 rc = h->fs_stat(h->ctx, path, &st);
            if (rc < 0) {
                return rc;
            }
        }
        zero_mem(dst, sizeof(st));
        copy_mem(dst, &st, sizeof(st));
        return 0;
    }
    case ARKVM_FS_UNLINK: {
        char path[ARKVM_PATH_MAX + 1];
        if (h->fs_unlink == 0) {
            return ARKVM_ENOSYS;
        }
        {
            int pr = guest_path(vm, (arkvm_u32)a[0], path, sizeof(path));
            if (pr != 1) {
                return path_err(pr);
            }
        }
        return h->fs_unlink(h->ctx, path);
    }
    case ARKVM_FS_GETCWD: {
        char cwd[ARKVM_PATH_MAX + 1];
        arkvm_u8 *dst;
        arkvm_i32 n;
        if (h->fs_getcwd == 0) {
            return ARKVM_ENOSYS;
        }
        n = h->fs_getcwd(h->ctx, cwd, (arkvm_u32)sizeof(cwd));
        if (n < 0) {
            return n;
        }
        /* n 含结尾 0；n <= 0 或超出宿主/guest 缓冲都按 -ERANGE 处理 */
        if (n == 0 || (arkvm_u32)n > (arkvm_u32)a[1] ||
            (arkvm_u32)n > (arkvm_u32)sizeof(cwd)) {
            return ARKVM_ERANGE;
        }
        dst = (arkvm_u8 *)arkvm_guest_ptr(vm, (arkvm_u32)a[0], (arkvm_u32)n);
        if (dst == 0) {
            return ARKVM_EFAULT;
        }
        copy_mem(dst, cwd, (arkvm_u32)n);
        return n;
    }
    case ARKVM_FS_FSTAT: {
        arkvm_stat_t st;
        arkvm_stat_t *dst;
        arkvm_i32 hfd;
        if (h->fs_fstat == 0) {
            return ARKVM_ENOSYS;
        }
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 1u);
        if (hfd < 0) {
            return ARKVM_EBADF;
        }
        dst = (arkvm_stat_t *)arkvm_guest_ptr(vm, (arkvm_u32)a[1], (arkvm_u32)sizeof(st));
        if (dst == 0) {
            return ARKVM_EFAULT;
        }
        zero_mem(&st, sizeof(st));
        {
            arkvm_i32 rc = h->fs_fstat(h->ctx, hfd, &st);
            if (rc < 0) {
                return rc;
            }
        }
        zero_mem(dst, sizeof(st));
        copy_mem(dst, &st, sizeof(st));
        return 0;
    }
    case ARKVM_FS_MKDIR: {
        char path[ARKVM_PATH_MAX + 1];
        if (h->fs_mkdir == 0) {
            return ARKVM_ENOSYS;
        }
        {
            int pr = guest_path(vm, (arkvm_u32)a[0], path, sizeof(path));
            if (pr != 1) {
                return path_err(pr);
            }
        }
        return h->fs_mkdir(h->ctx, path);
    }
    case ARKVM_FS_RMDIR: {
        char path[ARKVM_PATH_MAX + 1];
        if (h->fs_rmdir == 0) {
            return ARKVM_ENOSYS;
        }
        {
            int pr = guest_path(vm, (arkvm_u32)a[0], path, sizeof(path));
            if (pr != 1) {
                return path_err(pr);
            }
        }
        return h->fs_rmdir(h->ctx, path);
    }
    case ARKVM_FS_RENAME: {
        char src[ARKVM_PATH_MAX + 1];
        char dst[ARKVM_PATH_MAX + 1];
        if (h->fs_rename == 0) {
            return ARKVM_ENOSYS;
        }
        {
            int pr = guest_path(vm, (arkvm_u32)a[0], src, sizeof(src));
            if (pr != 1) {
                return path_err(pr);
            }
            pr = guest_path(vm, (arkvm_u32)a[1], dst, sizeof(dst));
            if (pr != 1) {
                return path_err(pr);
            }
        }
        return h->fs_rename(h->ctx, src, dst);
    }
    default:
        return ARKVM_ENOSYS;
    }
}

/* ---------------------------------------------------------------- net */

static arkvm_i32 net_call(arkvm_svc_t *s, int inst, arkvm_u32 sub,
                          const arkvm_word_t *a, arkvm_u32 *out)
{
    arkvm_vm *vm = s->inst[inst].vm;
    const arkvm_svc_host_t *h = &s->host;
    arkvm_i32 hfd;

    switch (sub) {
    case ARKVM_NET_SOCKET: {
        int gfd;
        if (h->net_socket == 0) {
            return ARKVM_ENOSYS;
        }
        if ((arkvm_u32)a[0] != ARKVM_AF_INET) {
            return ARKVM_EAFNOSUPPORT;   /* M3 只做 IPv4 */
        }
        hfd = h->net_socket(h->ctx, (arkvm_u32)a[0], (arkvm_u32)a[1], (arkvm_u32)a[2]);
        if (hfd < 0) {
            return hfd;
        }
        gfd = fd_alloc(s, inst, hfd, 2u);
        if (gfd < 0) {
            (void)h->net_close(h->ctx, hfd);
            return ARKVM_ENOMEM;
        }
        *out = (arkvm_u32)gfd;
        return 0;
    }
    case ARKVM_NET_CONNECT: {
        arkvm_sockaddr_t *sa;
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 2u);
        if (h->net_connect == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        sa = (arkvm_sockaddr_t *)arkvm_guest_ptr(vm, (arkvm_u32)a[1], sizeof(*sa));
        if (sa == 0) {
            return ARKVM_EFAULT;
        }
        if (sa->family != ARKVM_AF_INET) {
            return ARKVM_EAFNOSUPPORT;
        }
        return h->net_connect(h->ctx, hfd, sa);
    }
    case ARKVM_NET_SEND: {
        arkvm_u32 len = (arkvm_u32)a[2];
        void *p;
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 2u);
        if (h->net_send == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        p = arkvm_guest_ptr(vm, (arkvm_u32)a[1], len);
        if (p == 0 && len != 0u) {
            return ARKVM_EFAULT;
        }
        return h->net_send(h->ctx, hfd, p, len, (arkvm_u32)a[3]);
    }
    case ARKVM_NET_RECV: {
        arkvm_u32 len = (arkvm_u32)a[2];
        void *p;
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 2u);
        if (h->net_recv == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        p = arkvm_guest_ptr(vm, (arkvm_u32)a[1], len);
        if (p == 0 && len != 0u) {
            return ARKVM_EFAULT;
        }
        return h->net_recv(h->ctx, hfd, p, len, (arkvm_u32)a[3]);
    }
    case ARKVM_NET_CLOSE:
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 2u);
        if (h->net_close == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        fd_release(s, inst, (arkvm_u32)a[0]);
        return h->net_close(h->ctx, hfd);

    case ARKVM_NET_BIND: {
        arkvm_sockaddr_t *sa;
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 2u);
        if (h->net_bind == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        sa = (arkvm_sockaddr_t *)arkvm_guest_ptr(vm, (arkvm_u32)a[1], sizeof(*sa));
        if (sa == 0) {
            return ARKVM_EFAULT;
        }
        return h->net_bind(h->ctx, hfd, sa);
    }
    case ARKVM_NET_LISTEN:
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 2u);
        if (h->net_listen == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        return h->net_listen(h->ctx, hfd, (arkvm_u32)a[1]);

    case ARKVM_NET_ACCEPT: {
        arkvm_sockaddr_t *sa = 0;
        arkvm_i32 nfd;
        int gfd;
        hfd = fd_lookup(s, inst, (arkvm_u32)a[0], 2u);
        if (h->net_accept == 0) {
            return ARKVM_ENOSYS;
        }
        if (hfd < 0) {
            return hfd;
        }
        if ((arkvm_u32)a[1] != 0u) {
            sa = (arkvm_sockaddr_t *)arkvm_guest_ptr(vm, (arkvm_u32)a[1], sizeof(*sa));
            if (sa == 0) {
                return ARKVM_EFAULT;
            }
        }
        nfd = h->net_accept(h->ctx, hfd, sa);
        if (nfd < 0) {
            return nfd;
        }
        gfd = fd_alloc(s, inst, nfd, 2u);
        if (gfd < 0) {
            (void)h->net_close(h->ctx, nfd);
            return ARKVM_ENOMEM;
        }
        *out = (arkvm_u32)gfd;
        return 0;
    }
    default:
        return ARKVM_ENOSYS;
    }
}

/* ---------------------------------------------------------------- 对外 */

int arkvm_svc_owns(arkvm_u32 nr)
{
    /* 标准号段是 0x10..0x2F 加上单号 0x30（net）；0x31..0x3F 留给厂商 */
    if (nr >= ARKVM_SYS_EVENT && nr <= ARKVM_SYS_STD_LAST) {
        return 1;
    }
    return nr == ARKVM_SYS_NET;
}

int arkvm_svc_init(arkvm_svc_t *s, const arkvm_svc_host_t *host)
{
    arkvm_u32 i;
    if (s == 0) {
        return -1;
    }
    zero_mem(s, sizeof(*s));
    if (host != 0) {
        s->host = *host;
    }
    for (i = 0; i < ARKVM_SVC_MAX_INST; i++) {
        arkvm_u32 k;
        for (k = 0; k < ARKVM_SVC_MAX_FD; k++) {
            s->inst[i].fd[k] = -1;
        }
    }
    return 0;
}

int arkvm_svc_attach(arkvm_svc_t *s, arkvm_vm *vm)
{
    arkvm_u32 i;
    if (s == 0 || vm == 0) {
        return ARKVM_ENOMEM;
    }
    for (i = 0; i < ARKVM_SVC_MAX_INST; i++) {
        if (!s->inst[i].used) {
            arkvm_u32 k;
            s->inst[i].used = 1u;
            s->inst[i].vm = vm;
            s->inst[i].wait_handle = 0u;
            s->inst[i].wait_deadline = 0u;
            for (k = 0; k < ARKVM_SVC_MAX_FD; k++) {
                s->inst[i].fd[k] = -1;
                s->inst[i].fd_kind[k] = 0u;
            }
            return (int)i;
        }
    }
    return ARKVM_ENOMEM;
}

void arkvm_svc_detach(arkvm_svc_t *s, int inst)
{
    arkvm_u32 i;
    if (!inst_ok(s, inst)) {
        return;
    }
    for (i = 0; i < ARKVM_SVC_MAX_FD; i++) {
        if (s->inst[inst].fd[i] >= 0) {
            if (s->inst[inst].fd_kind[i] == 1u && s->host.fs_close != 0) {
                (void)s->host.fs_close(s->host.ctx, s->inst[inst].fd[i]);
            } else if (s->inst[inst].fd_kind[i] == 2u && s->host.net_close != 0) {
                (void)s->host.net_close(s->host.ctx, s->inst[inst].fd[i]);
            }
            s->inst[inst].fd[i] = -1;
            s->inst[inst].fd_kind[i] = 0u;
        }
    }
    /* 撤销所有以本实例为持有者/等待者的登记，避免对象表里留下悬空位 */
    for (i = 0; i < ARKVM_SVC_MAX_OBJECTS; i++) {
        arkvm_svc_obj_t *o = &s->objs[i];
        if (o->kind != ARKVM_OBJ_FREE) {
            o->waiters &= ~(1u << (arkvm_u32)inst);
            if (o->kind == ARKVM_OBJ_MUTEX && o->owner == (arkvm_u32)inst + 1u) {
                o->owner = 0u;
            }
        }
    }
    s->inst[inst].used = 0u;
    s->inst[inst].vm = 0;
    s->inst[inst].wait_handle = 0u;
    s->inst[inst].wait_deadline = 0u;
}

void arkvm_svc_tick(arkvm_svc_t *s, arkvm_u32 now_us)
{
    if (s == 0) {
        return;
    }
    if (now_us != 0u) {
        s->now_us = now_us;
    }
}

arkvm_i32 arkvm_svc_call(arkvm_svc_t *s, int inst, arkvm_u32 nr, arkvm_u32 sub,
                         const arkvm_word_t *a, arkvm_u32 *out)
{
    if (s == 0 || a == 0 || out == 0 || !inst_ok(s, inst)) {
        return ARKVM_EINVAL;
    }
    *out = 0u;
    switch (nr) {
    case ARKVM_SYS_EVENT:   return ev_call(s, inst, sub, a, out);
    case ARKVM_SYS_SYNC:    return sync_call(s, inst, sub, a, out);
    case ARKVM_SYS_MQ:      return mq_call(s, inst, sub, a, out);
    case ARKVM_SYS_TIMER:   return timer_call(s, inst, sub, a, out);
    case ARKVM_SYS_MEMPOOL: return pool_call(s, inst, sub, a, out);
    case ARKVM_SYS_FS:      return fs_call(s, inst, sub, a, out);
    case ARKVM_SYS_NET:     return net_call(s, inst, sub, a, out);
    default:
        return ARKVM_ENOSYS;
    }
}

/* ===== core/arkvm_libc.c ===== */
/**
* @file arkvm_libc.c
* @brief core 的 freestanding 存储原语：让 core 在 -nostdlib 环境里也不缺符号
* @details 编译器会把"逐字节拷贝/清零"的循环识别成 memcpy/memset 调用（ARM 的
*          -Os 上确实发生：svc 的 copy_mem/zero_mem 被折成 memcpy）。core 的
*          定位是"能被任何宿主直接收录"，所以这里自带一份最小实现。
*
*          放到 libarkvm 里是安全的：静态库成员只在真正有未解析引用时才被
*          拉进来，宿主机上 glibc 自带的那份仍然优先（链接顺序决定），不会
*          和 libc 打架。注意 GCC 在 -O2 下确实会把 memcpy 自己的字节循环
*          折成对 memcpy 的尾调用（无限递归，宿主上表现为跑不动），所以
*          每个函数都挂了 no-tree-loop-distribute-patterns。
*
*          并进 core 单文件产物（dist/arkvm_amalgam.c）时若你的工程另外编了
*          一份 string.c，用 -DARKVM_LIBC_SKIP_MEM=1 编本文件/产物避免重复定义。
*
*          都是 byte 级实现：正确性优先，速度靠调用点（core 热路径自己用
*          整字访问，不走这里）。
*
*          参数类型必须是 size_t：在 64 位宿主上 `unsigned long` 是 64 位、
*          `size_t` 是 `unsigned long long`，与 GCC 内建声明冲突
*          （-Werror=builtin-declaration-mismatch）。size_t 来自 <stddef.h>，
*          arkvm.h 已经包含它，仍然零 libc 依赖。
*
* @author xw
*/

/* 这四个名字本身是库函数的实现。开了优化后 GCC 会把"按字节搬/清零"的循环
   识别成 memcpy/memset 惯用式并发出同名调用，尾调用优化后函数调用自己
   （-O2 下死循环）。sdk/string.c 已经踩过这个坑，这里用同一道属性兜底。 */
#if !defined(ARKVM_LIBC_SKIP_MEM)

#if defined(__GNUC__)
#define ARKVM_NO_LOOP_PATTERN \
    __attribute__((optimize("no-tree-loop-distribute-patterns")))
#else
#define ARKVM_NO_LOOP_PATTERN
#endif

ARKVM_NO_LOOP_PATTERN
void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;
    for (i = 0; i < n; i++) {
        d[i] = s[i];
    }
    return dst;
}

ARKVM_NO_LOOP_PATTERN
void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;
    if (d == s || n == 0u) {
        return dst;
    }
    if (d < s) {
        for (i = 0; i < n; i++) {
            d[i] = s[i];
        }
    } else {
        for (i = n; i > 0u; i--) {
            d[i - 1u] = s[i - 1u];
        }
    }
    return dst;
}

ARKVM_NO_LOOP_PATTERN
void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    size_t i;
    for (i = 0; i < n; i++) {
        d[i] = (unsigned char)c;
    }
    return dst;
}

ARKVM_NO_LOOP_PATTERN
int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    size_t i;
    for (i = 0; i < n; i++) {
        if (x[i] != y[i]) {
            return (int)x[i] - (int)y[i];
        }
    }
    return 0;
}

#endif /* !ARKVM_LIBC_SKIP_MEM */
