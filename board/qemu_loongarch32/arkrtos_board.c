/**
* @file arkrtos_board.c
 * @brief Ark RTOS 板级实现 - 通用 LoongArch32 参考目标（单核）
* @details 这一份板级只做三件事：
*          1) 把 ns16550a UART 配成 8N1 并给出轮询输出；
*          2) 覆盖 port 层的弱板级钩子（开机横幅、致命异常报告）；
*          3) 提供 Flash / 看门狗的空桩 —— 注意是「明确返回失败」的空桩，
*             不是假装成功的桩：QEMU 上没有片内 Flash，也没有 IWDG，
*             声称擦写成功会让上层以为它真写进去了。
*
* @note 异常入口（EENTRY）与 CRMD.IE 的配置留在 port 层的默认实现里：
*       它是 LoongArch 架构的固定动作，不是板级知识。
 * @warning **本板级在模拟器上跑过，但没有在真实硬件上跑过**：地址映射照搬
 *          LoongArch virt 的约定（UART ns16550a @0x1FE001E0），而自建的
 *          `qemu-system-loongarch32`（机器 `ls3a5k32`）恰好也用 0x1FE001E0，
 *          所以串口/定时器路径已实跑（节拍、Shell、存储栈都有读数）。
 *          QEMU 不建模总线时序与外部中断延迟，外设时序结论仍不能当坚硬证据。
 *          换真实芯片时重新标定地址与频率。
* @author xw
*/

#include "arkrtos_hal.h"
#include "arkrtos_config.h"
#include "arkrtos_trace.h"
#include "arkrtos_board.h"

#ifdef ARKRTOS_BOARD_CONFIG
#include ARKRTOS_BOARD_CONFIG
#endif

/* ============================================================
 * ns16550a（轮询）
 * @details 与 16550 的寄存器布局一致：偏移 0 = RBR/THR，5 = LSR。
 *          该布局在 la64 的 QEMU virt 上实测可用（LSR bit5 正常置起）；
 *          LA32 目标上没有任何实测，换真实芯片需复核。
 * ============================================================ */
#define UART_BASE           (ARKRTOS_QEMU_UART_BASE)
#define UART_REG(i)         (*(volatile uint8 *)(UART_BASE + (uint32)(i)))

#define UART_RBR            0u   /* 读：接收缓冲；写同一地址 = THR（发送） */
#define UART_IER            1u   /* 中断使能（本板不用中断收）             */
#define UART_FCR            2u   /* 写：FIFO 控制                          */
#define UART_LCR            3u   /* 线路控制（位宽/校验/停止位）           */
#define UART_MCR            4u   /* MODEM 控制                             */
#define UART_LSR            5u   /* 线路状态：bit5=THRE 发送保持寄存器空    */

#define UART_LCR_8N1        0x03u
#define UART_FCR_ENABLE     0x01u
/* FCR[7:6] 接收触发档位：0=1 字节、3=14 字节。QEMU 的 16550 用
 * "num <= itl ? itl - num : 1" 决定一次推多少字节，只写 0x01 时 itl=1，
 * 轮询收每轮只能拿到 1 字节（实测控制台约 300 B/s，870 KB 要走 80 分钟）。
 * 档位拉到 14 后同一份数据缩到几分钟；真 16550 上也是标准用法。 */
#define UART_FCR_ITL_14     0xC0u
#define UART_FCR_INIT       (UART_FCR_ENABLE | UART_FCR_ITL_14)
#define UART_LSR_THRE       0x20u

void arkrtos_board_console_init(void)
{
    UART_REG(UART_IER) = 0x00u;                 /* 全部关掉：输出走轮询，不收中断 */
    UART_REG(UART_LCR) = UART_LCR_8N1;
    UART_REG(UART_FCR) = UART_FCR_INIT;         /* 打开 FIFO，接收触发档位 14 字节 */
    UART_REG(UART_MCR) = 0x03u;                 /* DTR | RTS */
}

void arkrtos_board_putc(char c)
{
    /* 等发送保持寄存器空。QEMU 的 16550 永远会空出来，这个循环不会挂死；
     * 真实芯片上若外设没上电，这里会卡住 —— 那正是要暴露的问题。 */
    while((UART_REG(UART_LSR) & UART_LSR_THRE) == 0u)
    {
    }

    if(c == '\n')
    {
        uint32 irq_state = arkrtos_port_enter_critical();
        UART_REG(UART_RBR) = (uint8)'\r';
        arkrtos_port_exit_critical(irq_state);
        while((UART_REG(UART_LSR) & UART_LSR_THRE) == 0u)
        {
        }
    }

    /* 就绪判定与写入必须原子：两个写者都可能看到「发送保持寄存器空」，
     * 后写者会把前者还没移出的字符覆盖掉 —— 这就是被抢占时丢字的根因。
     * 窗口只有一条 store，关中断的开销可忽略（同 imx6ull_100ask 板级）。 */
    {
        uint32 irq_state = arkrtos_port_enter_critical();
        UART_REG(UART_RBR) = (uint8)c;
        arkrtos_port_exit_critical(irq_state);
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
    char buf[11];
    uint32 i = 0u;

    if(value == 0u)
    {
        arkrtos_board_putc('0');
        return;
    }

    while((value != 0u) && (i < 10u))
    {
        buf[i] = (char)('0' + (value % 10u));
        value /= 10u;
        i++;
    }

    while(i > 0u)
    {
        i--;
        arkrtos_board_putc(buf[i]);
    }
}

void arkrtos_board_puthex(uint32 value)
{
    static const char hex[] = "0123456789abcdef";
    int32 shift;

    arkrtos_board_puts("0x");
    for(shift = 28; shift >= 0; shift -= 4)
    {
        arkrtos_board_putc(hex[(value >> (uint32)shift) & 0xFu]);
    }
}

/* ============================================================
 * 板级初始化（覆盖 port 层的弱实现）
 * ============================================================ */
void arkrtos_port_board_init(void)
{
    arkrtos_board_console_init();

    arkrtos_board_puts("\n[Ark RTOS] board: qemu_loongarch32 (generic la32, 1 core)\n");
    arkrtos_board_puts("[Ark RTOS] arch=");
    arkrtos_board_puts(ARKRTOS_ARCH_NAME);
    arkrtos_board_puts(" uart=");
    arkrtos_board_puthex(ARKRTOS_QEMU_UART_BASE);
    arkrtos_board_puts(" timer=");
    arkrtos_board_putu(ARKRTOS_PORT_TIMER_HZ);
    arkrtos_board_puts("Hz rdtime=");
    arkrtos_board_putu(ARKRTOS_PORT_RDTIME_HZ);
    arkrtos_board_puts("Hz\n");

    /* 追踪随板起来（开关关掉时是空函数）。 */
    arkrtos_trace_init();
}

/* ============================================================
 * 设备注册（覆盖内核期望的板级钩子）
 * @details 打开 SHELL 后，控制台必须出现在设备表里：ark_shell 按设备名
 *          （SHELL_DEV_NAME = ttyS0）打开，不直接调用板级打印函数。
 *          注册失败要打出来，不能被吞掉 —— 否则 shell 只会报"打不开"，
 *          而根因在板级。没有 LED / 按键 / Flash 控制器，这些不注册。
 * @note 已在 `qemu-system-loongarch32`（`ls3a5k32`）上跑过：Shell 能按 ttyS0
 *       打开控制台，`version` / `info` / `task` / `stack check` 均有输出。
 * ============================================================ */
void arkrtos_dev_board_init(void)
{
    if(arkrtos_board_uart_dev_register() != 0)
    {
        arkrtos_board_puts("[board] dev register ttyS0 FAILED\n");
    }
}

/* ============================================================
 * 致命异常报告（覆盖 port 层的弱实现）
 * @details 打三个最关键的读数：ESTAT（Ecode + IS）、ERA（出错 PC）、
 *          BADV 不读（QEMU 对本移植用到的异常都会填，但 badi 也可能为 0，
 *          读出来反而误导）。然后停机。不尝试恢复：bring-up 阶段一次
 *          异常就是一次真缺陷，掩盖它比停下来更糟。
* ============================================================ */
void arkrtos_port_fatal_report(uint32 code)
{
    uint32 era;
    uint32 crmd;
    uint32 ecode;

    (void)code;

    __asm__ volatile("csrrd %0, 0x6" : "=r"(era)  : : "memory");
    __asm__ volatile("csrrd %0, 0x0" : "=r"(crmd) : : "memory");

    /* code 传进来的是 ESTAT 原值（中断源）或 Ecode 已清零的值；
     * 这里重新读一次 ESTAT 打全，避免两处口径不一致。 */
    __asm__ volatile("csrrd %0, 0x5" : "=r"(ecode) : : "memory");

    arkrtos_board_puts("\n[Ark RTOS] FATAL: estat=");
    arkrtos_board_puthex(ecode);
    arkrtos_board_puts(" ecode=");
    arkrtos_board_puthex((ecode >> 16) & 0x3Fu);
    arkrtos_board_puts(" era=");
    arkrtos_board_puthex(era);
    arkrtos_board_puts(" crmd=");
    arkrtos_board_puthex(crmd);
    arkrtos_board_puts("\n[Ark RTOS] halted.\n");
}
