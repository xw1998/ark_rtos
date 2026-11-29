/* i.MX6UL 上电后 QEMU 把 SP 留在 0：C 函数一 push 就写 0xFFFFFFF8 触发 Data Abort
   （ESR 0x9600007f / DFSR 0x808），而 0x0 处的异常向量表是全零，于是落到
   IFAR 0x18000 死循环。所以进 C 之前必须先给栈。RAM 顶 0xA0000000，取 0x9FF00000。 */
    .arm
    .section .text.start, "ax"
    .global _reset
_reset:
    ldr sp, =0x9FF00000
    bl  _start
1:  b   1b
