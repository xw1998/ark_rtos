/**
* @file arkrtos_context.S
* @brief Ark RTOS Cortex-A7（ARMv7-A，A32 状态）异常入口与上下文切换
* @details 与 Cortex-M / RISC-V / LoongArch 三份 port 的 arkrtos_context.S
*          承担同样的三件事：异常/系统调用入口、任务切换、恢复一个已保存
*          的上下文。A-profile 与 M-profile 的差别全部落在本文件里：
*
*          1) **没有 PendSV**。A-profile 的异常入口是 8 条固定向量（VBAR），
*             没有「置挂起位、异常返回后再进一次异常」的机制。所以：
*               - 任务上下文里的切换请求由 arkrtos_port_switch_task_inline
*                 **就地完成**：在调用者栈上构造一份与异常帧同格式的帧，
*                 调 C 半段决定切给谁，再按返回帧 rfeia；
*               - 异常内部的切换请求只置 s_switch_pending，由 a7_trap_c()
*                 的出口结算（与 LoongArch64 同一手法）。
*             两条路径共用同一套恢复代码，帧格式只有一种。
*
*          2) **进入异常会切模式**。SVC / IRQ / FIQ / 中断向量各自有自己的
*             栈指针 bank，所以入口第一件事是用 SRSDB 把「返回地址 + 被
*             打断现场的 CPSR」压到 **SVC 模式**的栈上，再用 `cps #0x13`
*             切到 SVC 模式。之后所有压栈都落在 SVC 栈上，退出时 rfeia
*             一次回到被打断的模式与地址。
*
*          3) **r8-r12 只在 FIQ 模式里是银行寄存器**（A-profile 的
*             FIQ bank）。本文件在 `cps #0x13` 之后才 push r0-r12，所以
*             从 SVC / IRQ / 未定义 / 中止进来的都是**被打断上下文**的
*             r8-r12。**已知边界**：从 FIQ 进来时，被打断现场的 r8-r12 在
*             FIQ bank 里，本文件保存的是 SVC bank 的那一份 —— 也就是说
*             「FIQ 打断用户代码且该代码正用 r8-r12」这一情形不被支持
*             （本 port 不用 FIQ：GIC group0 在 QEMU 上按 nIRQ 送）。
*
*          4) **返回地址的修正（fixlr）按异常类分别取值**：ARMv7-A32 在进入
*             同步异常时把 LR 记成「首选返回地址 + 4」—— 对取指/数据中止，
*             它是「出错指令 + 8」（首选返回地址已越过出错指令 4 字节）；对
*             IRQ/FIQ/UNDEF/RESERVED，它是「被打断指令 + 4」。因此要得到
*             「出错/被打断那条指令」，UNDEF/PABT/RESERVED/IRQ/FIQ 都要减 4，
*             只有 DABT 减 8。SVC 例外：同模式手工构造帧，LR 已经是「下一条」，
*             不减（fixlr=0，配 arkrtos_port_svc_restart() 的 PC-=4 自洽）。
*             **历史坑**：本 port 曾把 IRQ 也按 0 处理，于是每次节拍的 rfeia
*             都把 PC 送回「被打断指令 + 4」，跳过了被中断指令的下一条 ——
*             表现为一段大 memcpy 在 64K 处被截断、关中断即正常（证据链见
*             docs/QEMU模拟器验证与移植.md §26）。
*
*          5) **User 模式需要两个栈**。A-profile 的 r13 按模式分 bank：
*             User 的 r13_usr 与 SVC 的 r13_svc 是两个物理寄存器。任务
*             跑在 User 模式时，异常帧落在 r13_svc 上；返回 User 之前必须
*             把该任务的用户 sp 装回 r13_usr。r13_usr 是**一个** bank，
*             不随任务走，所以用户 sp 必须逐任务保存在帧里 —— 这就是下方
*             帧布局里的「用户 sp 槽」（字 13）。
*
*          栈帧（72 字节 = 18 个字，8 字节对齐；与
*          arkrtos_port_stack_init() 造的帧逐字段相同）：
*
*              字偏移  内容                         字偏移  内容
*              0       r0                           9       r9
*              1       r1                           10      r10
*              2       r2                           11      r11
*              3       r3                           12      r12
*              4       r4                           13      用户 sp（仅当被打断
*              5       r5                                   现场是 User/System，
*              6       r6                                   否则为 0）
*              7       r7                           14      被打断上下文的 lr
*              8       r8                           15      保留 / 首入魔数
*                                                         16      PC（返回地址）
*                                                         17      CPSR
*
*          为什么 PC/CPSR 放在**最高**两个字：SRSDB 把 LR 与 SPSR 写在
*          「目标模式 sp - 8 / - 4」，正好落在 16/17 两个槽上；随后
*          `sub sp, sp, #64` + `stmia` 填低 13 个字，再补 13/14/15。
*          两段之间没有空隙，所以 C 半段拿到的指针就是帧基址，出口在
*          「基址 + 64」处取 PC/CPSR，正是旧版 `add sp, sp, #56; rfeia`
*          的同一口径（64 = 72 - 8，rfeia 自身再回写 +8）。
*
*          **已知识别不了的边界**（不得当成「已经支持」）：
*            - 无 VFP/NEON 现场保存（板级把 ARKRTOS_USE_FPU 压成 0）；
*            - 无 MMU 按任务分页：用户任务与内核共享同一张恒等映射，
*              隔离只有「特权级」这一层，没有地址空间隔离；
*            - 故障恢复只覆盖 User 上下文：未定义/中止若来自内核上下文一律进
*              致命分支（打印现场后 wfi），只有 User 帧且任务 is_priv==0 时
*              才由 arkrtos_port.c 的 a7_user_fault_recover() 重启该任务
*              （开关 ARKRTOS_USE_A7_USER_FAULT，默认 0；见 QEMU 移植文档 §18）；
*            - 用户栈与内核帧**共用一个生长区**：内核帧压在任务栈顶，
*              用户 sp 从帧基址往下长。用户代码向上越界（写自己 sp 之上）
*              就能压到内核帧 —— 这条要靠 MMU 页权限才堵得住，登记为欠账。
*              内核一侧不会踩进用户栈：异常入口进 C 之前把 sp 换到**该任务
*              自己**的异常栈（a7_trap_stack_cur；每任务 4 KB，池子与选择
*              逻辑在 arkrtos_port.c，见文件末尾注释）。
*
* @note 本文件由 GCC 预处理（.S 大写后缀），板级宏在汇编里也可见。
* @author xw
*/

    .syntax unified
    .arch   armv7-a
    .arm

/* 异常种类编码（与 arkrtos_port.c 的 A7_TRAP_* 一一对应） */
#define A7_TRAP_UNDEF       1
#define A7_TRAP_SVC         2
#define A7_TRAP_PABT        3
#define A7_TRAP_DABT        4
#define A7_TRAP_IRQ         5
#define A7_TRAP_FIQ         6
#define A7_TRAP_RESERVED    7
#define A7_TRAP_RESET       8

/* 帧内字节偏移（与 arkrtos_port.c 的 A7_FR_* 同一套，改一处必须改两处） */
#define A7_OFF_USP          52      /* 字 13 */
#define A7_OFF_LR           56      /* 字 14 */
#define A7_OFF_PAD          60      /* 字 15 */
#define A7_OFF_PC           64      /* 字 16 */
#define A7_OFF_CPSR         68      /* 字 17 */
#define A7_FRAME_BYTES      72

/* ============================================================
 * 向量表（VBAR 指向这里；8 条，每条 4 字节的 b）
 * ============================================================ */
    .section .text.a7_vectors, "ax", %progbits
    .align  5
    .global a7_vectors
    .type   a7_vectors, %object
a7_vectors:
    b       a7_reset_trap          /* 0x00 复位（由 start.S 接管，这里只留一条） */
    b       a7_undef_trap          /* 0x04 未定义指令 */
    b       a7_svc_trap            /* 0x08 管理调用（Ark 的系统调用入口） */
    b       a7_pabt_trap           /* 0x0C 取指中止 */
    b       a7_dabt_trap           /* 0x10 数据中止 */
    b       a7_reserved_trap       /* 0x14 保留 */
    b       a7_irq_trap            /* 0x18 IRQ */
    b       a7_fiq_trap            /* 0x1C FIQ */
    .size   a7_vectors, . - a7_vectors

/* ============================================================
 * 公共出口：按帧里的 CPSR 决定「回 User 还是回 SVC」
 * @details 进入时 sp = 帧基址，r0-r12 已由调用方 ldmia 还原。
 *          1) CPSR 模式位 == User(0x10) → 先把字 13 的用户 sp 装回
 *             r13_usr（System 模式与 User 共用 r13，所以借道 System 写）：
 *             `cps #0x1F; mov sp, rX; cps #0x13`。r13_svc 在借道期间
 *             不受影响（bank 各自独立）。
 *          2) 两种情形都从「基址 + 64」rfeia：那里是 PC / CPSR，rfeia
 *             自身把 sp 再抬 8 字节。
 *          返回 SVC 时 sp 落在基址 + 72；返回 User 时 r13_svc 也落在
 *          基址 + 72，于是下一次异常在同一位置重建帧，栈不漂移。
 * ============================================================ */
    .macro A7_EXIT
    /* **r0 只能当临时寄存器用到 ldmia 之前**（踩出来的）：早期版本由调用方
     * 先 `ldmia sp, {r0-r12}` 再进本宏，宏里用 r3 判模式位，结果把刚恢复
     * 的 r3 覆盖成 0x13 —— 任务换回来时 r3 里是「SVC 模式号」而不是它自己
     * 的值，下一处把 r3 当地址用的指令就跳到数据区（实测 UNDEF pc 落在
     * arkrtos_ready_head，被打断现场的 r3=0x00000013）。
     * 现在把恢复 r0-r12 这一步收进本宏、放在模式判定与 r13_usr 安装之后：
     * 前面所有临时寄存器用法都会被 ldmia 覆盖掉，恢复出来的现场是干净的。 */
    ldr     r0, [sp, #A7_OFF_CPSR]
    and     r0, r0, #0x1F
    cmp     r0, #0x10
    cmpne   r0, #0x1F
    bne     9f
    /* User/System 现场：r13 与 **r14** 都是 banked 寄存器，必须在 System
     * 模式下装回去。早先只装了 r13，`ldr lr,[sp,#A7_OFF_LR]` 在 SVC 模式下
     * 写的是 r14_svc —— 用户态的 lr 一个字节都没变，仍留着上一次 SVC 之前
     * 的残值。对普通代码无害（lr 是 caller-saved，编译器自己会存），但信号
     * 返回**就是靠 lr 回到 restorer**：实测 handler 的 `pop {pc}` 跳进了
     * 0x0a（上一轮 lr 里的信号号 10），`rt_sigreturn` 从未执行，任务随即
     * 取指中止。这里改成一并装 r14（借道 System 模式，与入口读 r13/r14
     * 的手法对称）。 */
    ldr     r0, [sp, #A7_OFF_USP]
    ldr     r1, [sp, #A7_OFF_LR]
    cps     #0x1F
    mov     sp, r0
    mov     lr, r1
    cps     #0x13
    b       8f
9:
    /* 内核现场：留在 SVC 模式，lr 就是 r14_svc（被打断的内核 lr）。 */
    ldr     lr, [sp, #A7_OFF_LR]
8:
    ldmia   sp, {r0-r12}
    add     sp, sp, #64
    rfeia   sp!
    .endm

/* ============================================================
 * 入口 1：跨模式入口（IRQ / FIQ / UNDEF / ABT / RESERVED）
 * @param name   入口符号
 * @param kind   异常种类
 * @param fixlr  要把 LR 回退多少字节才是「出错的那条指令」：ARMv7 A32 的
 *               同步异常在进入时把 LR 记成「首选返回地址 + 4」，唯一的例外是
 *               数据中止记的是 +8。所以：
 *                 UNDEF/PABT/RESERVED → 4，DABT → 8，IRQ/FIQ → 4（LR=被打断
 *                 指令+4，减 4 才对得上）；SVC/RESET → 0（同模式手工构造）
 *               （帧里的 PC 只用于取证与重启，不从它续跑，但取证的地址必须
 *               是真正出错那条，否则会把人引到 +4 的下一条指令上去）。
 *
 * **为什么要分两种**：SRSDB 的目标模式若与当前模式相同，ARM 架构规定
 * 行为不可判定。跨模式（IRQ/FIQ/UND/ABT）用 SRSDB 是它被设计出来的
 * 用法；SVC 与复位本来就是 SVC 模式，必须显式构造（见入口 2）。
 * QEMU 9.2 实测：同模式 SRSDB 会把 LR/SPSR 写进 sp-8/sp-4 但**不回写
 * sp**，帧基址整体高 8 字节，PC/CPSR 落进 r12/lr 槽 → 返回垃圾地址。
 *
 * **用户现场的捕获**：被打断的 CPSR 若显示 User/System（0x10/0x1F），
 * 说明被打断的是用户代码，它的 sp/lr 在 User bank 里；借道 System 模式
 * （与 User 共用 r13/r14）读出来存进字 13/14。此时 r0-r12 已经落栈，
 * 可以安全地当临时寄存器用。
 * ============================================================ */
    .macro A7_TRAP_XMODE name, kind, fixlr
    .section .text.a7_trap, "ax", %progbits
    .align  2
    .global \name
    .type   \name, %function
\name:
    .if \fixlr
    sub     lr, lr, #\fixlr
    .endif
    /* LR + SPSR 压进 **SVC 模式**的栈（跨模式可判定），sp_svc -= 8。 */
    srsdb   sp!, #0x13
    /* 切到 SVC：此后 r13 是任务的栈。 */
    cps     #0x13
    /* 关中断必须在切到 SVC 之后：CPSID 改的是当前模式 CPSR 的 I/F 位。 */
    cpsid   if
    /* 帧的低 13 个字：r0-r12（r0/r1 此后可当临时用）。 */
    sub     sp, sp, #64
    stmia   sp, {r0-r12}
    /* 字 15 = 保留，必须显式清零：它与 LOCAL 入口、切换路径共用同一个
     * 「帧形状」判定（port 侧用 A7_BOOT_MAGIC 区分首入帧），留着上一轮的
     * 脏值会让判定串档。 */
    mov     r0, #0
    str     r0, [sp, #A7_OFF_PAD]

    ldr     r2, [sp, #A7_OFF_CPSR]      /* 被打断的 CPSR（SRS 已写好） */
    and     r3, r2, #0x1F
    cmp     r3, #0x10
    cmpne   r3, #0x1F
    beq     1f
    /* 内核现场：字 13 = 0，字 14 = lr（SVC bank 的 lr 就是被打断的 lr）。 */
    mov     r3, #0
    str     r3, [sp, #A7_OFF_USP]
    str     lr, [sp, #A7_OFF_LR]
    b       2f
1:
    /* 用户现场：借道 System 读 r13/r14（= User 的 sp/lr）。 */
    cps     #0x1F
    mov     r0, sp
    mov     r1, lr
    cps     #0x13
    str     r0, [sp, #A7_OFF_USP]
    str     r1, [sp, #A7_OFF_LR]
2:
    mov     r0, sp
    mov     r1, #\kind
    ldr     r2, =a7_trap_stack_cur      /* 该任务自己的异常栈（C 侧维护） */
    ldr     sp, [r2]
    bl      a7_trap_c
    mov     sp, r0
    A7_EXIT
    .size   \name, . - \name
    .endm

/* ============================================================
 * 入口 2：同模式入口（SVC / 复位）
 * @details SVC 可能从 User 模式来（用户任务发系统调用），也可能从 SVC
 *          来（内核自己发 SVC）。两种情况都已在 SVC 模式，帧基址 = 进入
 *          时的 sp - 72；被打断的 sp/lr 仍按 CPSR 的模式位决定要不要
 *          从 System bank 取。
 * ============================================================ */
    .macro A7_TRAP_LOCAL name, kind, fixlr
    .section .text.a7_trap, "ax", %progbits
    .align  2
    .global \name
    .type   \name, %function
\name:
    cpsid   if
    .if \fixlr
    sub     lr, lr, #\fixlr
    .endif
    sub     sp, sp, #A7_FRAME_BYTES
    stmia   sp, {r0-r12}
    add     r2, sp, #A7_OFF_PC
    str     lr, [r2]                    /* 字 16 = PC（同步异常返回点） */
    mrs     r3, spsr
    add     r2, sp, #A7_OFF_CPSR
    str     r3, [r2]                    /* 字 17 = 被打断的 CPSR */
    mov     r2, #0
    add     r1, sp, #A7_OFF_PAD
    str     r2, [r1]                    /* 字 15 = 保留 */

    and     r3, r3, #0x1F
    cmp     r3, #0x10
    cmpne   r3, #0x1F
    beq     1f
    mov     r3, #0
    str     r3, [sp, #A7_OFF_USP]
    str     lr, [sp, #A7_OFF_LR]
    b       2f
1:
    cps     #0x1F
    mov     r0, sp
    mov     r1, lr
    cps     #0x13
    str     r0, [sp, #A7_OFF_USP]
    str     r1, [sp, #A7_OFF_LR]
2:
    mov     r0, sp
    mov     r1, #\kind
    ldr     r2, =a7_trap_stack_cur      /* 该任务自己的异常栈（C 侧维护） */
    ldr     sp, [r2]
    bl      a7_trap_c
    mov     sp, r0
    A7_EXIT
    .size   \name, . - \name
    .endm

    /* 哪些走 SRSDB、哪些走显式构造，判据是「进入时的模式是不是 SVC」：
     *   - 未定义指令 → UND 模式；预取/数据中止 → ABT 模式；IRQ → IRQ 模式；
     *     FIQ → FIQ 模式：**都不是 SVC**，SRSDB 跨模式可判定；
     *   - SVC / 复位 → 本来就是 SVC 模式，SRSDB 同模式不可判定，显式构造。 */
    A7_TRAP_XMODE a7_undef_trap,    A7_TRAP_UNDEF,    4
    A7_TRAP_LOCAL a7_svc_trap,      A7_TRAP_SVC,      0
    A7_TRAP_XMODE a7_pabt_trap,     A7_TRAP_PABT,     4
    A7_TRAP_XMODE a7_dabt_trap,     A7_TRAP_DABT,     8
    A7_TRAP_XMODE a7_reserved_trap, A7_TRAP_RESERVED, 4
    A7_TRAP_XMODE a7_irq_trap,      A7_TRAP_IRQ,      4
    A7_TRAP_XMODE a7_fiq_trap,      A7_TRAP_FIQ,      4
    A7_TRAP_LOCAL a7_reset_trap,    A7_TRAP_RESET,    0

/* 首次进入用户态不再需要专用 trampoline（2026-11-29 删）：
 *
 * 早先这里有一个 a7_user_bootstrap，靠「进入时 sp == 帧基址 + 72」这个
 * 隐含约定算出 r13_usr。故障回收路径的帧是 stack_init() 就地重建的，
 * 该约定并不总成立，`sub ip, sp, #72` 于是把 r13_usr 装成垃圾（实测 0），
 * 任务以 User 态从 entry 起跑、第一条 push 就写 0xFFFFFFF8 数据中止，
 * 再被回收、再崩，无限重启。
 *
 * 现在首入只改帧（字 13 = 用户栈顶、CPSR 模式位 = User，见
 * arkrtos_port.c 的 a7_first_entry_fixup），降权与装 r13_usr 全部交给
 * A7_EXIT 里那条「回 User」的分支 —— 与普通的「从 SVC 返回用户任务」
 * 用同一段代码，不额外依赖任何寄存器约定。
 */
/* ============================================================
 * 任务上下文里的「就地切换」
 * @details 调用者是 arkrtos_port_switch_task()（C）。这里构造一份与异常
 *          入口同格式的帧：13 个通用寄存器 + 用户 sp 槽 + 返回地址 +
 *          当前 CPSR，然后调 C 半段 a7_switch_inline() 决定切给谁，最后
 *          按返回的帧 rfeia。
 *          本路径只在 SVC 上下文里被调用（s_in_trap != 0 时改为挂起），
 *          所以「被打断的现场」一定是内核现场：字 13 = 0。
 * ============================================================ */
    .section .text.a7_switch, "ax", %progbits
    .align  2
    .global arkrtos_port_switch_task_inline
    .type arkrtos_port_switch_task_inline, %function
arkrtos_port_switch_task_inline:
    /* **CPSID 必须是第一条指令**（踩出来的，见 docs/QEMU模拟器验证 §16.3）：
     * 只要建帧窗口里放进哪怕一条 IRQ，就可能出现下面这条必然损坏的序列——
     *   sub sp,#N（帧只预留、还没填）→ IRQ 到来 → 异常入口在**同一地址**
     *   建了自己的帧 → 异常出口里调度器决定切走 → 被保存的「idle 上下文」
     *   其实是「就地切换的半成品」。等 idle 再被调度回来，入口会从这条
     *   PC 继续执行 stmia，把寄存器写到栈顶**外面**，压穿到相邻任务的
     *   栈底。
     * 关中断后再建帧，整段（含 bl a7_switch_inline）不会被任何异常插进来。
     *
     * 原 CPSR 不能在这里用 `mrs` 现取：`mrs rX, cpsr` 会破坏一个还在帧外
     * 的活动寄存器，而 CPSID 之后读到的 I/F 已经变了。改由 C 半段
     * （arkrtos_port_switch_task）在调用前把原 CPSR 存进
     * arkrtos_a7_switch_cpsr，这里直接读内存 —— 关中断之后读是安全的。 */
    cpsid   if
    sub     sp, sp, #A7_FRAME_BYTES
    stmia   sp, {r0-r12}          /* 原 r0-r12；r2/r3 此后可当临时用 */
    ldr     r2, =arkrtos_a7_switch_cpsr
    ldr     r2, [r2]              /* 原 CPSR：含 I/F，必须原样交回 rfeia */
    mov     r3, #0
    str     r3, [sp, #A7_OFF_USP] /* 字 13 = 0（内核现场） */
    str     lr, [sp, #A7_OFF_LR]  /* 字 14 = 被打断上下文的 lr */
    str     r3, [sp, #A7_OFF_PAD] /* 字 15 = 保留 */
    str     lr, [sp, #A7_OFF_PC]  /* 字 16 = PC（返回地址） */
    str     r2, [sp, #A7_OFF_CPSR]/* 字 17 = CPSR */

    mov     r0, sp
    bl      a7_switch_inline
    mov     sp, r0

    A7_EXIT
    .size   arkrtos_port_switch_task_inline, . - arkrtos_port_switch_task_inline

/* ============================================================
 * 恢复一份已保存的上下文（故障恢复 / 首次进入用）
 * @param stack_ptr 帧基址（r0）
 * ============================================================ */
    .section .text.a7_resume, "ax", %progbits
    .align  2
    .global arkrtos_port_resume_task
    .type   arkrtos_port_resume_task, %function
arkrtos_port_resume_task:
    mov     sp, r0
    A7_EXIT
    .size   arkrtos_port_resume_task, . - arkrtos_port_resume_task

/* ============================================================
 * 异常处理用的 C 段栈：**每任务一块**（存储与选择逻辑在 arkrtos_port.c）
 * @details **为什么需要专用栈**（踩出来的）：异常帧建在任务栈顶，帧基址
 *          以下的空间在 User 任务里正是**用户栈**的生长区。若 a7_trap_c()
 *          直接接着帧基址往下压自己的 C 帧（SVC 服务、中断分发、调度都是
 *          几百字节），就会把用户任务已经压栈的局部变量与返回地址逐个覆盖
 *          掉，异常返回后用户代码跳到垃圾地址（实测 UNDEF，pc 落在别的
 *          栈区里）。所以异常入口在建好帧之后把 sp 换到专用栈再进 C，C
 *          返回帧指针后再换回来（A7_EXIT 需要 sp = 帧基址）。
 *
 *          **为什么逐任务而不是全局一块**（2026-11-30 改）：全局单块会把
 *          「不可重入」从一条实现假设变成一条**跨任务**的隐含约束 —— 只要
 *          某条路径允许「任务 A 的异常 C 段被切到任务 B」（故障回收里
 *           arkrtos_sched_activate() 就是这种），B 的异常帧就会压在 A 还在
 *          用的那块 C 栈上，把 A 的返回地址冲掉。逐任务给栈后，这条约束
 *          退化成「同一任务不重入」，而入口第一件事是 `cpsid if`，整个 C 段
 *          不可能再被 IRQ/FIQ 打断 —— 单核下天然成立。
 *
 *          入口只做 `ldr r2, =a7_trap_stack_cur; ldr sp, [r2]`：指针由
 *          arkrtos_port.c 的两条出口（a7_switch_inline / a7_trap_c）按
 *          「即将恢复的那个任务」同步，入口不做任何判断（此刻还没有可用
 *          的 C 栈，也读不了任务表）。
 * ============================================================ */

/* ============================================================
 * VFP/NEON 现场保存（ARKRTOS_USE_A7_FPU=1 时才有符号）
 * @details 为什么放在这里而不是 C：`vstmia`/`vmrs`/`vmsr` 在
 *          `-mfloat-abi=soft` 下编译器不生成、也不保证内联汇编被允许用
 *          （需要 -mfpu）；本文件由 GCC 预处理后交给汇编器，一行
 *          `.fpu vfpv4` 就让 mnemonics 可用，且**不改变任何 C 代码的
 *          浮点 ABI**（仍是 soft，浮点只从手写夹具进出）。
 *
 *          保存范围：s0-s31（32 字 = 128 字节）+ FPSCR（1 字）。d0-d15 与
 *          s0-s31 共用物理寄存器，所以 d 寄存器也被覆盖；d16-d31（NEON 的
 *          高 16 个双字寄存器）不在其中 —— 本档不用 NEON 数据通路，
 *          这条边界写在文档 §21 的「仍不构成」里。
 *
 *          每任务一块 33 字（见 arkrtos_port.c 的 s_fp_save），按 8 字节
 *          对齐：VSTM/VLDM 对 s 寄存器列表只要求字对齐，但 8 字节对齐不
 *          增加任何代价，也给将来存 d 寄存器留位。
 * ============================================================ */
#if (ARKRTOS_USE_A7_FPU == 1)

    .fpu    vfpv4
    .section .text.a7_fp, "ax", %progbits
    .align  3

/* void a7_fp_save(uint32 *p)：p[0..31] = s0..s31，p[32] = FPSCR */
    .global a7_fp_save
    .type   a7_fp_save, %function
a7_fp_save:
    vstmia  r0, {s0-s31}
    vmrs    r1, fpscr
    str     r1, [r0, #128]
    bx      lr
    .size   a7_fp_save, . - a7_fp_save

/* void a7_fp_restore(const uint32 *p)：与 a7_fp_save 逆向 */
    .global a7_fp_restore
    .type   a7_fp_restore, %function
a7_fp_restore:
    vldmia  r0, {s0-s31}
    ldr     r1, [r0, #128]
    vmsr    fpscr, r1
    bx      lr
    .size   a7_fp_restore, . - a7_fp_restore

/* void a7_fp_hw_init(void)：CPACR 放出 CP10/CP11，再置 FPEXC.EN
 * @details 两步都必须做：CPACR 只授予「允许访问协处理器」，FPEXC.EN 才是
 *          VFP 单元的总开关；只做前一步时第一条 VFP 指令仍是 UNDEF。写
 *          CPACR 之后要 isb，否则后续指令可能按旧配置取指。 */
    .global a7_fp_hw_init
    .type   a7_fp_hw_init, %function
a7_fp_hw_init:
    mrc     p15, 0, r0, c1, c0, 2       /* CPACR */
    orr     r0, r0, #(0xFu << 20)       /* CP10/CP11：PL0+PL1 全访问 */
    mcr     p15, 0, r0, c1, c0, 2
    isb
    mov     r0, #0x40000000             /* FPEXC.EN */
    vmsr    fpexc, r0
    isb
    bx      lr
    .size   a7_fp_hw_init, . - a7_fp_hw_init

#endif /* ARKRTOS_USE_A7_FPU == 1 */

    .end
