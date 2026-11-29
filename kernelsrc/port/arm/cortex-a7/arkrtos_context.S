/**
* @file arkrtos_context.S
* @brief Ark RTOS Cortex-A7（ARMv7-A，A32 状态）异常入口与上下文切换
* @details 与 Cortex-M / RISC-V / LoongArch 三份 port 的 arkrtos_context.S
*          承担同样的三件事：异常/系统调用入口、任务切换、恢复一个已保存
*          的上下文。A-profile 与 M-profile 的差别只有下面四条，全部落在
*          本文件里，内核看不到：
*
*          1) **没有 PendSV**。A-profile 的异常入口是 8 条固定向量（VBAR），
*             没有「置挂起位、异常返回后再进一次异常」的机制，也没有
*             可编程优先级的软件中断（GIC 的 SGI 是给其他核/其他优先级用
*             的，单核上用它切换会把「谁打断谁」变得不可判定）。所以：
*               - 任务上下文里的切换请求由 arkrtos_port_switch_task_inline
*                 **就地完成**：在调用者栈上构造一份与异常帧同格式的帧，
*                 调 C 半段决定切给谁，再按返回帧 rfeia；
*               - 异常内部的切换请求只置 s_switch_pending，由 a7_trap_c()
*                 的出口结算（与 LoongArch64 同一手法）。
*             两条路径共用同一套恢复代码，帧格式只有一种。
*
*          2) **进入异常会切模式**。SVC / IRQ / FIQ / 中断向量各自有自己的
*             栈指针 bank，所以入口第一件事是用 SRSDB 把「返回地址 + 被
*             打断现场的 CPSR」压到 **SVC 模式**的栈上（SRS 的第二个操作数
*             指定目标 bank），再用 `cps #0x13` 切到 SVC 模式。之后所有
*             压栈都落在 SVC 栈上，退出时 rfeia 一次回到被打断的模式与
*             地址。
*
*          3) **r8-r12 只在 FIQ 模式里是银行寄存器**（A-profile 的
*             FIQ bank）。本文件在 `cps #0x13` 之后才 push r0-r12，所以
*             无论从 SVC / IRQ / 未定义 / 中止哪一种模式进来，压下的都是
*             **被打断上下文**的 r8-r12；被 FIQ 银行藏起来的那一份没人
*             看得见，也就不需要保存。这一条让 IRQ 与 FIQ 可以共用同一段
*             入口代码（真硅上 GIC group0 走 nFIQ，QEMU 的 A7MPCore 模型
*             把 group0 当 nIRQ 送 —— 两种载体行为必须一致）。
*
*          4) **返回地址的修正只对中止类异常成立**（ARM 状态：取指/数据
*             中止的 LR 指向「出错指令 + 8」，减 4 才是出错指令 + 4）。
*             IRQ / FIQ / SVC 的 LR 已经指向下一条指令，一个字都不许减。
*
*          栈帧（64 字节 = 16 个字，8 字节对齐；与
*          arkrtos_port_stack_init() 造的帧逐字段相同）：
*
*              字偏移  内容                         字偏移  内容
*              0       r0                           8       r8
*              1       r1                           9       r9
*              2       r2                           10      r10
*              3       r3                           11      r11
*              4       r4                           12      r12
*              5       r5                           13      lr（返回地址的备份）
*              6       r6                           14      PC（异常返回地址）
*              7       r7                           15      CPSR（被恢复的 PSR）
*
*          **入口的压栈顺序被拆成两段，是为了让 SRSDB 的 8 个字节正好落在
*          帧的最高两个字上**：SRSDB 先递减 8 并写入 [PC][CPSR]，随后
*          `sub sp, sp, #56` + `stmia` 把 14 个通用寄存器填进低 14 个字。
*          两段之间没有空隙，所以「C 半段拿到的指针」就是帧基址，rfeia
*          在出口处直接从基址 +56 取 PC。
*
*          **已知识别不了的边界**（不得当成「已经支持」）：
*            - 任务跑在 **SVC 模式**（特权态）。User 模式的 r13 是另一个
*              bank，本文件没有保存/切换它 —— 打开 ARKRTOS_USE_PRIV 之前
*              必须先补「每任务 SVC 栈 + 用户 sp 槽」这两件事；
*            - 没有 VFP/NEON 现场保存（板级把 ARKRTOS_USE_FPU 压成 0）；
*            - 没有故障恢复：未定义/中止一律进 a7_trap_c 的致命分支，
*              打印现场后 wfi，不假装能恢复。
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
 * 异常入口（两种，区别只在「怎么拿到 SVC 栈与被打断的 PC」）
 *
 * **为什么要分两种**：SRSDB 的目标模式若与当前模式相同，ARM 架构规定
 * 行为不可判定。本 port 的任务恒跑在 SVC 模式，所以 SVC / 未定义 / 中止
 * 这三类同步异常**都是从 SVC 模式进 SVC 模式**——用 SRSDB 会踩到那条
 * 不可判定路径。QEMU 9.2 的实测行为是：把 LR/SPSR 写进了 sp-8、sp-4，
 * 但**不回写 sp**，于是帧基址比预期高 8 字节，PC/CPSR 落进了 r12/lr 槽，
 * 出口 rfeia 从「基址 + 56/60」取到的是任务栈上的活动数据 → 返回垃圾
 * 地址（实测 pc=0x80202BD4、lr=&s_sem）。
 *
 * 所以按「进入时的模式是否就是 SVC」分两类：
 *   - **跨模式入口**（UNDEF 进 UND 模式、PABT/DABT 进 ABT 模式、IRQ 进
 *     IRQ 模式、FIQ 进 FIQ 模式）：用 SRSDB 把 lr/spsr 压进 SVC 栈，再
 *     `cps #0x13` 取任务的 sp。这正是 SRS 被设计出来的用法。
 *   - **同模式入口**（SVC、复位：本来就是 SVC 模式）：显式构造同样的
 *     64 字节帧，不碰 SRS。
 *
 * **这条分类是踩出来的**：最初把 UNDEF/PABT/DABT 也划进「同模式」，结果
 * 中止入口在自己的 ABT 模式里 `sub sp, sp, #64` —— 用的是**从未初始化过的
 * sp_abt**（QEMU 上是个垃圾地址），第一条 stm 就再次数据中止，形成
 * 「中止处理程序自己中止」的死循环（GDB 实测 sp=0xf7b8a8c0、PSR 模式 0x17）。
 *
 * 两种入口产出的帧**逐字节同构**（16 字：r0..r12 / lr / PC / CPSR），
 * 出口与 arkrtos_port_stack_init、arkrtos_port_resume_task 共用一套。
 * ============================================================ */

/* ------------------------------------------------------------
 * 跨模式入口：IRQ / FIQ
 * @param name   入口符号
 * @param kind   异常种类
 * ------------------------------------------------------------ */
    .macro A7_TRAP_XMODE name, kind, fixlr
    .section .text.a7_trap, "ax", %progbits
    .align  2
    .global \name
    .type   \name, %function
\name:
    .if \fixlr
    /* 中止类异常：LR = 出错指令 + 8（ARM 状态），减 4 得到「出错指令 + 4」，
     * 与 IRQ/SVC 的「下一条指令」同口径。必须在 SRSDB 之前做：SRSDB 存的
     * 是 lr_abt 的当前值。 */
    sub     lr, lr, #4
    .endif
    /* 把「返回地址 + 被打断现场的 CPSR」压进 **SVC 模式**的栈（跨模式，可判定）。 */
    srsdb   sp!, #0x13
    /* 切到 SVC 模式：此后 r13 是任务/内核的栈。 */
    cps     #0x13
    /* 关中断必须在切到 SVC 模式**之后**做：CPSID 改的是当前模式 CPSR 的
     * I/F 位，在 IRQ 模式里关掉不影响 SVC 模式的 CPSR。 */
    cpsid   if
    /* 帧的低 14 个字：r0-r12 + lr（SVC 银行里就是被打断任务的 lr）。 */
    sub     sp, sp, #56
    stmia   sp, {r0-r12, lr}
    mov     r0, sp
    mov     r1, #\kind
    bl      a7_trap_c
    mov     sp, r0
    ldmia   sp, {r0-r12, lr}
    add     sp, sp, #56
    rfeia   sp!
    .size   \name, . - \name
    .endm

/* ------------------------------------------------------------
 * 同模式入口：SVC / UNDEF / PABT / DABT / RESERVED / RESET
 * @param name   入口符号
 * @param kind   异常种类
 * @param fixlr  1 = 中止类，需要 sub lr, lr, #4
 * @details 显式压 64 字节帧。先关中断（CPSID 改的是当前 CPSR，此时仍在
 *          SVC 模式，改的就是任务回填用的那个 CPSR），框架建好之前不被
 *          抢占；被打断的 CPSR 从 SPSR 取，不受 CPSID 影响。
 * ------------------------------------------------------------ */
    .macro A7_TRAP_LOCAL name, kind, fixlr
    .section .text.a7_trap, "ax", %progbits
    .align  2
    .global \name
    .type   \name, %function
\name:
    cpsid   if
    .if \fixlr
    /* 中止类异常：LR = 出错指令 + 8（ARM 状态），减 4 得到「出错指令 + 4」，
     * 与 IRQ/SVC 的「下一条指令」同口径。 */
    sub     lr, lr, #4
    .endif
    /* 帧基址 = 进入时的 sp - 64。字 0..12 是 r0-r12（r2/r3 后面当临时用，
     * 此时已经存进帧里，出口 ldmia 会还原它们）。 */
    sub     sp, sp, #64
    stmia   sp, {r0-r12}
    add     r2, sp, #52
    str     lr, [r2]              /* 字 13 = 被打断上下文的 lr */
    add     r2, sp, #56
    str     lr, [r2]              /* 字 14 = PC（同步异常返回点就是 lr） */
    mrs     r3, spsr
    add     r2, sp, #60
    str     r3, [r2]              /* 字 15 = 被打断的 CPSR */
    mov     r0, sp
    mov     r1, #\kind
    bl      a7_trap_c
    mov     sp, r0
    ldmia   sp, {r0-r12, lr}
    add     sp, sp, #56
    rfeia   sp!
    .size   \name, . - \name
    .endm

    /* 哪些走 SRSDB、哪些走显式构造，判据是「进入时的模式是不是 SVC」：
     *   - 未定义指令 → UND 模式；预取/数据中止 → ABT 模式；IRQ → IRQ 模式；
     *     FIQ → FIQ 模式：**都不是 SVC**，SRSDB 跨模式可判定；
     *   - SVC / 复位 → 本来就是 SVC 模式，SRSDB 同模式不可判定，显式构造。 */
    A7_TRAP_XMODE a7_undef_trap,    A7_TRAP_UNDEF,    0
    A7_TRAP_LOCAL a7_svc_trap,      A7_TRAP_SVC,      0
    A7_TRAP_XMODE a7_pabt_trap,     A7_TRAP_PABT,     1
    A7_TRAP_XMODE a7_dabt_trap,     A7_TRAP_DABT,     1
    A7_TRAP_XMODE a7_reserved_trap, A7_TRAP_RESERVED, 0
    A7_TRAP_XMODE a7_irq_trap,      A7_TRAP_IRQ,      0
    A7_TRAP_XMODE a7_fiq_trap,      A7_TRAP_FIQ,      0
    A7_TRAP_LOCAL a7_reset_trap,    A7_TRAP_RESET,    0

/* ============================================================
 * 任务上下文里的「就地切换」
 * @details 调用者是 arkrtos_port_switch_task()（C）。这里构造一份与异常
 *          入口同格式的帧：14 个通用寄存器 + 返回地址 + 当前 CPSR，然后
 *          调 C 半段 a7_switch_inline() 决定切给谁，最后按返回的帧 rfeia。
 *          **注意**：本路径进入时不在异常里，CPSR 里的 I 位可能是「关」，
 *          恢复时按帧里的值走 —— 与 Cortex-M 的 PendSV 语义一致：切回来
 *          的代码紧接着会执行 arkrtos_port_exit_critical() 重新开中断。
 * ============================================================ */
    .section .text.a7_switch, "ax", %progbits
    .align  2
    .global arkrtos_port_switch_task_inline
    .type   arkrtos_port_switch_task_inline, %function
arkrtos_port_switch_task_inline:
    /* **CPSID 必须是第一条指令**（踩出来的，见 docs/QEMU模拟器验证 §16.3）：
     * 只要建帧窗口里放进哪怕一条 IRQ，就可能出现下面这条必然损坏的序列——
     *   sub sp,#64（帧只预留、还没填）→ IRQ 到来 → 异常入口在**同一地址**
     *   建了自己的帧 → 异常出口里调度器决定切走 → 被保存的「idle 上下文」
     *   其实是「就地切换的半成品」：PC 停在 stmia、sp 已被内核恢复成
     *   「帧基址 + 64」= 原 sp（任务栈顶之上）。等 idle 再被调度回来，
     *   入口会从这条 PC 继续执行 stmia，把 52 字节写到栈顶**外面**，
     *   压穿到相邻任务的栈底（实测把 s_stack_a 的栈底写花，随后任务 A
     *   在 putu 里 pop 出 0x18000 之类的野地址）。
     * 关中断后再建帧，整段（含 bl a7_switch_inline）不会被任何异常插进来。
     *
     * 原 CPSR 不能在这里用 `mrs` 现取：`mrs rX, cpsr` 会破坏一个还在帧外
     * 的活动寄存器，而 CPSID 之后读到的 I/F 已经变了。改由 C 半段
     * （arkrtos_port_switch_task）在调用前把原 CPSR 存进
     * arkrtos_a7_switch_cpsr，这里直接读内存 —— 关中断之后读是安全的。 */
    cpsid   if
    sub     sp, sp, #64
    stmia   sp, {r0-r12}          /* 原 r0-r12；r2/r3 此后可当临时用 */
    ldr     r2, =arkrtos_a7_switch_cpsr
    ldr     r2, [r2]              /* 原 CPSR：含 I/F，必须原样交回 rfeia */
    add     r3, sp, #52
    str     lr, [r3]              /* 字 13 = 被打断上下文的 lr */
    add     r3, sp, #56
    str     lr, [r3]              /* 字 14 = PC（返回地址） */
    add     r3, sp, #60
    str     r2, [r3]              /* 字 15 = CPSR */

    mov     r0, sp
    bl      a7_switch_inline
    mov     sp, r0

    ldmia   sp, {r0-r12, lr}
    add     sp, sp, #56
    rfeia   sp!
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
    ldmia   sp, {r0-r12, lr}
    add     sp, sp, #56
    rfeia   sp!
    .size   arkrtos_port_resume_task, . - arkrtos_port_resume_task

    .end
