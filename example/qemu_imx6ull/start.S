/* Ark RTOS - ARM Cortex-A7 复位入口与异常向量表（i.MX6UL / mcimx6ul-evk）
 * -----------------------------------------------------------------------------
 * 与 Cortex-M 的两处根本差别，写在这里免得下次再踩：
 *   1. A-profile 的向量表不是「从 0x0 取初始 SP/PC」，而是由 VBAR 指向的
 *      8 条分支指令（每条 4 字节，共 32 字节），CPU 复位后仍处在 SVC 模式、
 *      SP 由软件自己装（QEMU 传的是 0，一 push 就写 0xFFFFFFF8 触发 Data Abort）；
 *   2. 中断返回用 `rfeia sp!` 而不是 `bx lr`：返回前要同时恢复 CPSR。
 *
 * `srsdb sp!, #0x13` 的语义：把**当前（IRQ）模式**的 LR 与 SPSR 存到 SVC 模式
 * 的栈上，随后切到 SVC 模式，退出时 `rfeia sp!` 一次把 PC 与 CPSR 都还原——
 * 这是 A-profile 上「不丢任何寄存器地进出 IRQ」的标准写法。
 * ----------------------------------------------------------------------------- */

    .arm
    .syntax unified

/* ============================ 异常向量表 ============================ */
    .section .text.start, "ax", %progbits
    .align 5                       /* VBAR 要求 32 字节对齐 */
    .global _vectors
_vectors:
    b   _reset                     /* 0x00 Reset                   */
    b   _undef                     /* 0x04 Undefined Instruction   */
    b   _svc                       /* 0x08 Supervisor Call         */
    b   _pabt                      /* 0x0C Prefetch Abort          */
    b   _dabt                      /* 0x10 Data Abort              */
    b   _hang                      /* 0x14 Reserved                */
    b   _irq                       /* 0x18 IRQ                     */
    b   _fiq                       /* 0x1C FIQ                     */
    .size _vectors, . - _vectors

/* ============================ 复位入口 ============================ */
    .global _reset
    .type   _reset, %function
_reset:
    /* 栈：链接脚本在 DDR 顶端留了 __stack_top，向低地址生长 */
    ldr sp, =__stack_top

    /* 装向量表（VBAR），必须在任何可能出异常的事情之前 */
    ldr r0, =_vectors
    mcr p15, 0, r0, c12, c0, 0
    isb

    /* 清 .bss */
    ldr r1, =__bss_start
    ldr r2, =__bss_end
    mov r3, #0
1:  cmp r1, r2
    strlo r3, [r1], #4
    blo 1b

    /* 跑构造函数表（.init_array；本档没有用例自注册，循环走 0 次） */
    ldr r4, =__init_array_start
    ldr r5, =__init_array_end
2:  cmp r4, r5
    bhs 3f
    ldr r6, [r4], #4
    cmp r6, #0
    beq 2b
    blx r6
    b   2b
3:
    bl  main

_hang:
    b   _hang

/* ============================ 异常处理 ============================ */
/* 标记值就是四个字符，读串口时一眼能认出是哪一类异常 */
_undef:
    ldr r0, =0x554E4446            /* 'UNDF' */
    b   _fault_common
_pabt:
    ldr r0, =0x50414254            /* 'PABT' */
    b   _fault_common
_dabt:
    ldr r0, =0x44414254            /* 'DABT' */
    b   _fault_common
_fault_common:
    /* 异常模式下没有可用的栈：切回 SVC 再打印（SVC 栈在复位时已装好） */
    cps #0x13
    bl  a7_fault
    b   _hang

_svc:
    /* M1 阶段没有 SVC 语义（内核系统调用还没接）：给一个明确的标记而不是
     * 静默死循环，好把「谁发了 SVC」和「SVC 没实现」区分开。 */
    ldr r0, =0x53564321            /* 'SVC!' */
    b   _fault_common

/* IRQ 与 FIQ 共用同一段入口：GICv2 在安全世界上把 group0 送 nFIQ、把 group1
 * 送 nIRQ，而 QEMU 的 A7MPCore 模型把 group0 直接送到 nIRQ；本内核只用
 * group0（见 arkrtos_a7_platform.c 的 a7_gic_init），把两条向量接到同一处，
 * 两种载体就都是「进异常 → 取 IAR → 分发 → EOI → 返回」。
 *
 * FIQ 比 IRQ 多一件事：FIQ 模式自带的 r8-r12 是**影子寄存器**，所以切回 SVC
 * 之后看到的是被打断上下文的真实 r8-r12；本入口不碰 r8-r11（AAPCS 下 C 函数
 * 自己保），r12 属于调用者保存寄存器、这里显式压栈。 */
_irq:
_fiq:
    sub lr, lr, #4                 /* 返回地址 = 被打断指令 */
    srsdb sp!, #0x13               /* LR 与 SPSR → SVC 栈 */
    cpsid if
    cps #0x13
    push {r0-r3, r12, lr}
    bl  a7_irq_dispatch
    pop {r0-r3, r12, lr}
    rfeia sp!                      /* 恢复 PC 与 CPSR（含 I/F 位） */

    .end
