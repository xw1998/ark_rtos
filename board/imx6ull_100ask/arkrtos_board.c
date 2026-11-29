/**
* @file arkrtos_board.c
* @brief Ark RTOS 板级实现 - QEMU `mcimx6ul-evk` / 100ask i.MX6ULL（Cortex-A7）
* @details 这一份板级只做三件事：
*          1) 把 i.MX6UL UART1 配成 8N1 并给出轮询输出；
*          2) 满足 port 层要求的板级钩子（board_init / dev_board_init）；
*          3) 声明本档没有片内 Flash 驱动（port 层的弱实现已经返回 -1，
*             这里不重复覆盖，避免「有两份 -1」的假象）。
*
*          QEMU 上没有片子 Flash、没有看门狗、也没有第二块板子，本档的功能
*          开关在 arkrtos_board_config.h 里全部关掉，所以这里没有它们的桩。
*
* @note 本档 ARKRTOS_USE_MPU = 0，arkrtos_port_set_idle_mpu() 由 port 层给出
*       明确空桩，不是「配了但没生效」。
* @author xw
*/

#include "arkrtos_hal.h"
#include "arkrtos_config.h"
#include "arkrtos_board.h"

/* ============================================================
 * i.MX6UL UART 寄存器（参考手册 55 章，UART1 基址见板级配置）
 * @details 偏移：
 *            UTXD   0x40  发送数据
 *            UCR1   0x80  控制 1
 *            UCR2   0x84  控制 2（TXE/RXE/SRST/WS/STOP）
 *            UCR3   0x88  控制 3
 *            USR1   0x94  状态 1（bit13 TDRE，发送就绪）
 *          QEMU 的 imx 串口模型**不置 TDRE**（与 §14.4 的实测一致），所以
 *          这里不轮询状态位，写 UTXD 之后给一段空循环；20 万字符以内实测
 *          无丢字。真硅上 TDRE 会置位，改成轮询是后续的事（当前档不含）。
 * ============================================================ */
#ifndef ARKRTOS_IMX6ULL_UART1_BASE
#define ARKRTOS_IMX6ULL_UART1_BASE   0x02020000u
#endif

#define UART_REG(off)       (*(volatile uint32 *)(ARKRTOS_IMX6ULL_UART1_BASE + (uint32)(off)))
#define UART_UTXD           0x40u
#define UART_UCR1           0x80u
#define UART_UCR2           0x84u
#define UART_UCR3           0x88u

/* UCR2 = 0x0027：SRST 不置；RXE|TXE|IRTS|WS(8 位)|STOP(1 位)（与平台层同值）。
 * UCR3 = 0x0700：RXDMUXSEL|ADNIMP|RXDMAEN，按参考手册常见初值。 */
#define UART_UCR2_VALUE     0x0027u
#define UART_UCR3_VALUE     0x0700u

void arkrtos_board_console_init(void)
{
    UART_REG(UART_UCR1) = 0u;
    UART_REG(UART_UCR2) = UART_UCR2_VALUE;
    UART_REG(UART_UCR3) = UART_UCR3_VALUE;
}

void arkrtos_board_putc(char c)
{
    volatile uint32 i;

    if(c == '\n')
    {
        arkrtos_board_putc('\r');
    }

    UART_REG(UART_UTXD) = (uint32)(uint8)c;

    /* 空循环代替 TDRE 轮询：见文件头说明。 */
    for(i = 0u; i < 2000u; i++)
    {
        /* 等发送移位完成 */
    }
}

void arkrtos_board_puts(const char *s)
{
    if(s == 0)
    {
        return;
    }

    while(*s != '\0')
    {
        arkrtos_board_putc(*s);
        s++;
    }
}

void arkrtos_board_putu(uint32 value)
{
    char buf[10];
    uint32 n = 0u;

    if(value == 0u)
    {
        arkrtos_board_putc('0');
        return;
    }

    while((value > 0u) && (n < sizeof(buf)))
    {
        buf[n] = (char)('0' + (value % 10u));
        value /= 10u;
        n++;
    }

    while(n > 0u)
    {
        n--;
        arkrtos_board_putc(buf[n]);
    }
}

void arkrtos_board_puthex(uint32 value)
{
    /* 定宽 8 位（与其它 QEMU 板级同一约定：不带 0x 前缀）。 */
    static const char hex[] = "0123456789ABCDEF";
    int32 shift;

    for(shift = 28; shift >= 0; shift -= 4)
    {
        arkrtos_board_putc(hex[(value >> (uint32)shift) & 0xFu]);
    }
}

/* ============================================================
 * 板级初始化 - 实现 port 层板级接口
 * ============================================================ */
void arkrtos_port_board_init(void)
{
    /* 本档 FPU 关（-mfloat-abi=soft），所以不碰 CPACR/FPEXC：
     * 打开 FPU 却不保存 S16-S31 的上下文切换会静默破坏任务帧。 */
    arkrtos_board_console_init();
}

/* ============================================================
 * 板载设备注册
 * @details 设备框架本身是内核必编的一部分（arkrtos_dev_module_init 无条件调用），
 *          但本档 ARKRTOS_USE_SHELL = 0、没有驱动需要命名，所以这里不登记
 *          任何设备。这是明确空桩，不是漏写。
 * ============================================================ */
void arkrtos_dev_board_init(void)
{
}
