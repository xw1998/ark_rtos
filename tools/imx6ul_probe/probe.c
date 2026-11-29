/* 最小 Cortex-A7 探针：不开 MMU、不配时钟、不依赖任何库，直接写 i.MX6UL UART1 的
   UTXD(0x02020040) 打三行字。

   目的只有一个：证明本机 QEMU 的 `-M mcimx6ul-evk` 能起 Cortex-A7、能出串口、
   指令集与工具链（arm-none-eabi-gcc -mcpu=cortex-a7 -marm）是对的。
   这不是 Ark 的 port，也不是驱动——它只回答「载体是否可用」。

   为什么不轮询 USR1/USR2：QEMU 的 imx 串口模型不置位 TXDC 之类的状态位，
   轮询会永远自旋。写 UTXD 之后给一段空循环，对打印这种低速输出足够稳。 */
#define UART1_BASE 0x02020000u
#define UTXD (*(volatile unsigned int *)(UART1_BASE + 0x40u))
#define UCR1 (*(volatile unsigned int *)(UART1_BASE + 0x80u))
#define UCR2 (*(volatile unsigned int *)(UART1_BASE + 0x84u))
#define UCR3 (*(volatile unsigned int *)(UART1_BASE + 0x88u))

static void putc_(char c)
{
    volatile unsigned int i;
    UTXD = (unsigned int)(unsigned char)c;
    for (i = 0; i < 2000u; i++) { }
}

static void puts_(const char *s)
{
    while (*s) {
        putc_(*s++);
    }
}

static void putu_(unsigned int v)
{
    char b[11];
    int n = 0;
    if (v == 0u) {
        putc_('0');
        return;
    }
    while (v != 0u && n < 10) {
        b[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n != 0) {
        putc_(b[--n]);
    }
}

void _start(void)
{
    UCR1 = 0u;
    UCR2 = 0x0027u;
    UCR3 = 0x0700u;
    puts_("hello from mcimx6ul-evk cortex-a7\n");
    puts_("probe: uart1=0x02020000 sp=0x9ff00000\n");
    putu_(0x600D1234u);
    putc_('\n');
    for (;;) { }
}
