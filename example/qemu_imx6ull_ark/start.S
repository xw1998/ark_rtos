/* Ark RTOS - QEMU `mcimx6ul-evk`（Cortex-A7）复位入口
 * -----------------------------------------------------------------------------
 * 与 Cortex-M 的两处根本差别：
 *   1. A-profile 复位后处在 **SVC 模式**，SP 由软件自己装（QEMU 传 0，一 push
 *      就写 0xFFFFFFF8 触发 Data Abort）；
 *   2. 向量表由 VBAR 指向（8 条分支指令），不是「从 0x0 取初始 SP/PC」。
 *      这里在复位最前面装一次 VBAR：`arkrtos_port_irq_init()` 之后还会再装
 *      一次（同一个符号），但两次之间若真出异常，第一次装的那份能让它落到
 *      port 的 trap 入口而不是 0 地址。
 *
 * 向量表本体在 `kernelsrc/port/arm/cortex-a7/arkrtos_context.S` 的 a7_vectors。
 * 本文件只做「复位 → 清 BSS → 跑构造函数 → main」。
 *
 * 本文件由 gcc 预处理（.S 大写后缀），所以能用 #include 与 #if。
 * ----------------------------------------------------------------------------- */

    .syntax unified
    .arch   armv7-a
    .arm

    .section .text.start, "ax", %progbits
    .align  4
    .global _reset
    .type   _reset, %function
_reset:
    /* 栈：链接脚本在 RAM 顶端留了 __stack_top，向低地址生长。 */
    ldr     sp, =__stack_top

    /* 装 VBAR（CP15 c12 c0 0），再 ISB 让流水线看见新向量表。 */
    ldr     r0, =a7_vectors
    mcr     p15, 0, r0, c12, c0, 0
    isb

    /* 清 .bss（16 字节对齐，按字清零即可）。 */
    ldr     r1, =__bss_start
    ldr     r2, =__bss_end
    mov     r3, #0
1:  cmp     r1, r2
    strlo   r3, [r1], #4
    blo     1b

    /* 跑构造函数表（.init_array；本档没有用例自注册，循环走 0 次）。
     * 游标放 r4/r5：blx 会改 r0-r3 与 r12，r4-r11 由被调方保存。 */
    ldr     r4, =__init_array_start
    ldr     r5, =__init_array_end
2:  cmp     r4, r5
    bhs     3f
    ldr     r6, [r4], #4
    cmp     r6, #0
    beq     2b
    blx     r6
    b       2b
3:
    bl      main

4:  b       4b
    .size   _reset, . - _reset

    .end
