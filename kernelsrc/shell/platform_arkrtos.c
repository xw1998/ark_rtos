/**
* @file platform_arkrtos.c
* @brief ark-shell 平台适配层：Ark RTOS 内核侧实现
* @details 实现 kernelsrc/shell/platform.h 声明的 9 个平台函数：
*          - 串口收发接到内核设备框架的 SHELL_DEV_NAME（默认 ttyS0，板级
*            注册见 board/stm32f427/arkrtos_board.c 的 usart_drv）；
*          - 毫秒时基接到内核 tick（arkrtos_kernel_get_time）；
*          - 复位走 Cortex-M 的 AIRCR.SYSRESETREQ，不依赖板级头文件，
*            内核侧因此不必包含任何 STM32 HAL 头。
*
*          ark-shell 本体（kernelsrc/shell/ark_shell/）保持上游原样，
*          平台差异全部收敛在本文件里。
*
*          UART 模式：板级 usart_drv 是「中断收 + 中断发」的固定实现，
*          没有 DMA 通道，所以 POLL/DMA 只记录状态、不改变硬件行为；
*          接口保留是为了与上游 platform.h 的契约一致。
*
* @note 本模块属于内核特权态代码，使用内核内部接口访问设备。
*/

#include "platform.h"
#include "ark_shell/ark_shell_eval.h"

#include <string.h>

#include "arkrtos_config.h"
#include "arkrtos_dev.h"
#include "arkrtos_log.h"
#include "arkrtos_task.h"
#include "arkrtos_partition.h"      /* SHELL_DEV_NAME / SHELL_DEV_ARG */
#include "arkrtos_shell.h"          /* arkrtos_shell_uart_handle / _open */

/* 复位入口归本地化时，特权制应用本机没有 AIRCR 这个寄存器；此时由板级提供
 * arkrtos_board_reboot()，并由板级配置定义 ARKRTOS_PLATFORM_REBOOT_PORT。 */
#if defined(ARKRTOS_PLATFORM_REBOOT_PORT)
#include "arkrtos_hal.h"        /* arkrtos_board_reboot 是 HAL 板级层契约 */
#endif

/* 发送忙等上限：中断发送在 TxFIFO 满时写不进去，等一小会儿再试。
 * 上限只用于防止串口彻底卡死时死循环，不是流量控制。 */
#define SHELL_TX_SPIN_LIMIT    (200000u)

/* Cortex-M 复位控制：AIRCR 写 0x05FA0004（VECTKEY + SYSRESETREQ）。
 * 直接按地址访问系统控制块，避免内核侧包含 CMSIS 头。 */
#define SHELL_AIRCR_ADDR       (0xE000ED0Cu)
#define SHELL_AIRCR_SYSRESET   (0x05FA0004u)

static int32       g_shell_uart = -1;
static uart_mode_t g_uart_mode  = UART_MODE_IRQ;

/* Nested hold state for platform_console_begin/end, so the pair can be
 * nested with the per call locking done by the send helpers. */
static uint32 g_console_hold_ok    = 0u;
static uint32 g_console_hold_depth = 0u;

/* While a shell pipeline stage or a '>' redirection is running, the
 * port diverts its console writes into the shell's capture buffer.
 * Kernel log output never passes through this file, so it is never
 * captured: the log keeps reaching the console inside a pipeline. */
static int shell_out_capture(const unsigned char *p, uint32 n)
{
    if(ark_shell_capture_active() == 0)
    {
        return 0;
    }

    return ark_shell_capture_put(p, n);
}

void platform_uart_init(uint32_t baudrate)
{
    char name[] = SHELL_DEV_NAME;

    if(g_shell_uart >= 0)
    {
        return;
    }

    g_shell_uart = arkrtos_dev_open_internal(name,
                                           (uint32)((baudrate != 0u) ? baudrate
                                                                     : (uint32)SHELL_DEV_ARG));
    g_uart_mode = UART_MODE_IRQ;
}

void platform_console_begin(void)
{
    if(g_console_hold_depth == 0u)
    {
        g_console_hold_ok = (uint32)arkrtos_console_lock();
    }
    g_console_hold_depth++;
}

void platform_console_end(void)
{
    if(g_console_hold_depth == 0u)
    {
        return;
    }

    g_console_hold_depth--;
    if((g_console_hold_depth == 0u) && (g_console_hold_ok != 0u))
    {
        arkrtos_console_unlock();
    }
}

/* 1 = the caller must take the lock itself; 0 = platform_console_begin()
 * already holds it, so taking it again would lock the caller out. */
static uint32 console_needs_lock(void)
{
    return (g_console_hold_depth == 0u) ? 1u : 0u;
}

void platform_uart_send(unsigned char byte)
{
    uint32 spin = 0u;
    int32  held = 0;

    if(g_shell_uart < 0)
    {
        return;
    }

    if(shell_out_capture(&byte, 1u) != 0)
    {
        return;
    }

    /* Single byte echo: only one byte can appear, but it still must
     * not land inside somebody else's line. */
    if(console_needs_lock() != 0u)
    {
        held = arkrtos_console_lock();
    }

    while((arkrtos_dev_write_internal(g_shell_uart, (uint8 *)&byte, 1) != 1) &&
          (spin < SHELL_TX_SPIN_LIMIT))
    {
        spin++;
    }

    if(held != 0)
    {
        arkrtos_console_unlock();
    }
}

void platform_uart_send_string(const char *str)
{
    int32 held = 0;

    if((str == 0) || (g_shell_uart < 0))
    {
        return;
    }

    if(shell_out_capture((const unsigned char *)str, (uint32)strlen(str)) != 0)
    {
        return;
    }

    /* 逐字节写：板级发送 FIFO 只有 128 字节，整串一次写会写不进去；
     * 逐字节写同时避免了在任务栈上开临时缓冲。 */
    /* One string = one output unit. */
    if(console_needs_lock() != 0u)
    {
        held = arkrtos_console_lock();
    }

    while(*str != '\0')
    {
        uint32 spin = 0u;
        uint8  byte = (uint8)*str;

        while((arkrtos_dev_write_internal(g_shell_uart, &byte, 1) != 1) &&
              (spin < SHELL_TX_SPIN_LIMIT))
        {
            spin++;
        }
        str++;
    }

    if(held != 0)
    {
        arkrtos_console_unlock();
    }
}

void platform_uart_send_buf(const unsigned char *buf, uint16_t len)
{
    uint16_t i;
    int32    held = 0;

    if((buf == 0) || (g_shell_uart < 0))
    {
        return;
    }

    if(shell_out_capture(buf, (uint32)len) != 0)
    {
        return;
    }

    if(console_needs_lock() != 0u)
    {
        held = arkrtos_console_lock();
    }

    for(i = 0u; i < len; i++)
    {
        uint32 spin = 0u;
        uint8  byte = buf[i];

        while((arkrtos_dev_write_internal(g_shell_uart, &byte, 1) != 1) &&
              (spin < SHELL_TX_SPIN_LIMIT))
        {
            spin++;
        }
    }

    if(held != 0)
    {
        arkrtos_console_unlock();
    }
}

int platform_uart_recv(void)
{
    uint8 b = 0u;

    if(g_shell_uart < 0)
    {
        return -1;
    }

    /* 板级读是「非阻塞取 FIFO」：有字节返回 1，空返回 0 */
    if(arkrtos_dev_read_internal(g_shell_uart, &b, 1) == 1)
    {
        return (int)b;
    }

    return -1;
}

uint32_t platform_tick_ms(void)
{
    return (uint32_t)arkrtos_kernel_get_time();
}

void platform_uart_set_mode(uart_mode_t mode)
{
    /* 板级驱动固定为中断收发，没有可切换的硬件路径；
     * 这里只更新记录值，保证 platform_uart_get_mode 自洽。 */
    g_uart_mode = mode;
}

uart_mode_t platform_uart_get_mode(void)
{
    return g_uart_mode;
}

void platform_cleanup(void)
{
    /* MCU 上无需恢复终端状态（PC 模拟专用接口） */
}

void platform_reboot(void)
{
#if defined(ARKRTOS_PLATFORM_REBOOT_PORT)
    /* 本平台没有 Cortex-M 的 AIRCR：0xE000ED0C 在 RV32/LA64 上没有映射，
     * 写它只会得到一个 store fault，而不是复位。
     * 所以复位交给板级实现（QEMU virt 上是 sifive_test 写 0x7777）。 */
    arkrtos_board_reboot();
#else
    /* Cortex-M 系统复位请求：AIRCR 写 VECTKEY(0x05FA) | SYSRESETREQ。
     * 无需关中断：复位控制器不看 PRIMASK，请求一旦写入即生效。
     * 这里不用内联汇编也不用 CMSIS，使本文件在 AC5 / AC6 / GCC 下都能编译。 */
    *(volatile uint32 *)SHELL_AIRCR_ADDR = SHELL_AIRCR_SYSRESET;
#endif

    /* 正常情况下核心应在数微秒内复位，执行不到这里；真到了就自旋等着 */
    for(;;)
    {
    }
}

int32 arkrtos_shell_uart_handle(void)
{
    return g_shell_uart;
}

int32 arkrtos_shell_uart_open(void)
{
    if(g_shell_uart < 0)
    {
        platform_uart_init((uint32_t)SHELL_DEV_ARG);
    }

    return g_shell_uart;
}
