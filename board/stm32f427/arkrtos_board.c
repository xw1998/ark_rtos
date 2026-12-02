/**
* @brief Ark RTOS 板级移植层 - STM32F427
* @details 实现 port 层要求板级提供的基础配置：
*          - FPU 使能（CPACR + FPCCR）
*          - NVIC 优先级分组与内核异常优先级
*          - 板载设备注册（ttyS0 / led0 / led1）
*          - CPU 异常向量与系统节拍入口
*          其余 CPU 相关实现全部在 port/arm/cortex-m4/，
*          board/ 只承担芯片相关的差异。
* @author xw
* @date 2026.05.03
*/

#include "stm32f4xx.h"
#include "stm32f4xx_hal.h"   /* HAL_IncTick(): 板级补 HAL 毫秒时基 */
#include "arkrtos_hal.h"
#include "arkrtos_dev.h"
#include "arkrtos_task.h"
#include "arkrtos_config.h"
#include "drvled.h"
#include "drvuart.h"
#include "drvblk.h"
#include "arkrtos_log.h"
#include "arkrtos_fault.h"
#include "arkrtos_trace.h"
#if ARKRTOS_HW_SAFE
#include "arkrtos_hwsafe.h"
#endif

/* ============================================================
 * 裸打印 - 上下文切换路径专用（[STKOVF] 等）
 * @details 溢出/故障发生在切换路径上，那里不能拿日志锁（arkrtos_log 要
 *          互斥、还可能触发调度），所以 arkrtos_task.c 直接 extern 这三个
 *          函数，由板级用轮询寄存器实现。三条纪律：
 *          - 只碰 UART 寄存器，不分配、不加锁、不打日志；
 *          - 串口还没上电（CR1.UE 未置位）时静默返回，不往没初始化的外设
 *            里写数据；
 *          - 等 TXE 带自旋上限，外设异常时不会把 CPU 卡死在故障路径上。
 * ============================================================ */
#define ARK_BOARD_RAW_UART USART1

void arkrtos_board_putc(char c)
{
    uint32 guard = 0u;

    if((ARK_BOARD_RAW_UART->CR1 & USART_CR1_UE) == 0u)
    {
        return;
    }

    while(((ARK_BOARD_RAW_UART->SR & USART_SR_TXE) == 0u) && (guard < 200000u))
    {
        guard++;
    }

    /* 就绪判定与写入必须原子：两个写者都可能看到「发送保持寄存器空」，
     * 后写者会把前者还没移出的字符覆盖掉 —— 这就是被抢占时丢字的根因。
     * 窗口只有一条 store，关中断的开销可忽略（同 imx6ull_100ask 板级）。 */
    {
        uint32 irq_state = arkrtos_port_enter_critical();
        ARK_BOARD_RAW_UART->DR = (uint32)(uint8)c;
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
    /* 契约见 arkrtos_hal.h：0x 前缀 + 定宽 8 位小写十六进制。
     * 与 printf 的 %08x 同形，多一个 0x —— 串口读数里地址/掩码必须与
     * 十进制一眼可分。（历史：imx6ull_100ask / qemu_mps2_an386 曾是不带
     * 0x 的大写，LA64/LA32/RV32 是带 0x 的小写，STM32 三块板没有实现。） */
    static const char hex[] = "0123456789abcdef";
    int32 shift;

    arkrtos_board_puts("0x");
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
    SCB->CPACR |= (3UL << 20) | (3UL << 22);
    FPU->FPCCR = FPU_FPCCR_ASPEN_Msk;

    /* Bring the instrumentation component up with the board, not
     * from a shell command: the boot segment is exactly the part
     * a reset-class problem cannot be reproduced without.
     * The ring is static (see config/mdk_trace_config.h), init only
     * clears cursors and enables the cycle counter - no allocation.
     */
    arkrtos_trace_init();
}

/* ============================================================
 * 中断优先级初始化 - 实现 port 层板级接口
 * ============================================================ */
void arkrtos_port_irq_init(void)
{
    NVIC_SetPriorityGrouping(0);
    NVIC_SetPriority(PendSV_IRQn,  0xFF);
    NVIC_SetPriority(SysTick_IRQn, 0x00);
    NVIC_SetPriority(SVCall_IRQn,  0x01);

    /* 使能 MemManage/BusFault/UsageFault：
     * Cortex-M 复位后这三个异常默认关闭，不使能的话 MPU 越权、非法访问、
     * 未定义指令一律升级成 HardFault，故障类型无法区分，
     * stm32f4xx_it.c 里的对应处理函数也永远不会被调用。 */
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk |
                  SCB_SHCSR_BUSFAULTENA_Msk |
                  SCB_SHCSR_USGFAULTENA_Msk;
}


/* ============================================================
 * 空闲任务 MPU 配置 - 实现 port 层板级接口
 * ============================================================ */
void arkrtos_port_set_idle_mpu(uint32 task_func, uint32 stack_addr, uint32 stack_size)
{
    #if (ARKRTOS_USE_MPU == 1)
    arkrtos_port_mpu_set_region(task_func, 0x1000, stack_addr, stack_size);
    #else
    (void)task_func;
    (void)stack_addr;
    (void)stack_size;
    #endif
}

/* ============================================================
 * 板载设备注册
 * ============================================================ */
extern arkrtos_dev_drv_t usart_drv;
extern arkrtos_dev_drv_t led_drv;

void arkrtos_dev_board_init(void)
{
    /* Three on-board LEDs are all registered: "led0" = red, "led1" = green,
     * "led2" = blue. Each name maps to one logical LED id, so an App can
     * open several of them at once and tell them apart by name. */
    arkrtos_dev_register("led0",  &led_drv, LED_ID_RED);
    arkrtos_dev_register("led1", &led_drv, LED_ID_GREEN);
    arkrtos_dev_register("led2", &led_drv, LED_ID_BLUE);
    arkrtos_dev_register("ttyS0", &usart_drv, 0);

#if ARKRTOS_HW_SAFE
    /* Declare the safe state of each LED-backed device: when an owner dies,
     * force it off. Same callback for all three - they share led_drv. */
    (void)arkrtos_hwsafe_register("led0", led_drv_safe);
    (void)arkrtos_hwsafe_register("led1", led_drv_safe);
    (void)arkrtos_hwsafe_register("led2", led_drv_safe);
#endif

    /* Block devices are registered here, but not brought up: the descriptors
     * are static and arkrtos_blk_init() runs on first use. main() has HAL and
     * the clocks up by the time arkrtos_kernel_module_init() reaches this, so
     * an eager SPI bring-up would also work - deferring just keeps a board
     * without a fitted NOR from paying for one. */
    if(arkrtos_board_blk_init() != 0)
    {
        ARKRTOS_LOGE("BOARD", "block device registration failed");
    }
}

/* ============================================================
 * 内核异常与节拍向量
 * @brief Cortex-M 核内异常向量的板级接线
 *          硬故障/内存管理/总线/用法异常统一交内核故障处理，
 *          节拍中断交内核 tick 处理，并同步推进 HAL 毫秒基准。
 * ============================================================ */
void SysTick_Handler(void)
{
    /* HAL 的毫秒基准必须跟着内核节拍一起走。
     * CubeMX 生成的那个 SysTick_Handler（内含 HAL_IncTick()）已在
     * stm32f4xx_it.c 里用 #if 0 整体屏蔽，全工程再无第二处调用 ——
     * HAL_GetTick() 永远返回 0，任何用 HAL_Delay() 的驱动都会死等。
     * 内核节拍周期是 ARKRTOS_TICK_PERIOD_US（本板 500us，即 2kHz），
     * 而 HAL 时基是 1ms（1kHz），所以每 2 个内核节拍补一次 HAL_IncTick()。 */
    #if ((1000 % ARKRTOS_TICK_PERIOD_US) != 0)
    #error "ARKRTOS_TICK_PERIOD_US 必须能整除 1000us，否则无法按整毫秒为 HAL 时基补 tick"
    #endif

    if((arkrtos_kernel_get_tick() % (1000u / ARKRTOS_TICK_PERIOD_US)) == 0u)
    {
        HAL_IncTick();
    }

    arkrtos_kernel_tick_handler();
}

/* ============================================================
 * 异常向量入口
 * @brief 进 C 处理体之前，先把异常现场交给 trace
 * @details 要采的是 EXC_RETURN（LR）、MSP、PSP，而且必须在任何 C 语句之前
 *          完成。Keil ARMCC 5（AC5）在 C 里根本读不到 LR：它的内联汇编不
 *          接受 lr/r14 作操作数，把变量绑到 "lr" 又会被编译器静默换成普通
 *          寄存器（实测生成 STR r0，而不是 MOV r0, lr）—— 那样记下来的栈和
 *          PC 全是编的。所以这几个入口用嵌入汇编函数写：此刻 lr 真的就是
 *          EXC_RETURN。AC6/armclang 走 ARKRTOS_TRACE_FAULT_CAPTURE() 宏。
 *          PUSH/POP 里带上 r0-r3、r4、lr 是为了对齐栈并保住异常返回用的
 *          lr；处理体逻辑一字未改，只是改了名字。
 * ============================================================ */
void arkrtos_board_hardfault_body(void);
void arkrtos_board_memmanage_body(void);
void arkrtos_board_busfault_body(void);
void arkrtos_board_usgfault_body(void);

/* AC5 的内联汇编向量直接 IMPORT/BL mdk_trace_fault_capture：这个符号只有
 * MDK_TRACE 编入时才存在。开关关掉时必须退回下面的 C 版本（那时
 * ARKRTOS_TRACE_FAULT_CAPTURE() 是空宏），否则关档构建链接期报
 * L6218E: Undefined symbol mdk_trace_fault_capture。 */
#if defined(__CC_ARM) && !defined(__clang__) && (ARKRTOS_USE_MDK_TRACE == 1)

__asm void HardFault_Handler(void)
{
    IMPORT mdk_trace_fault_capture
    IMPORT arkrtos_board_hardfault_body
    PUSH   {r0-r3, r4, lr}
    MOV    r0, lr
    MRS    r1, MSP
    MRS    r2, PSP
    BL     mdk_trace_fault_capture
    POP    {r0-r3, r4, lr}
    B      arkrtos_board_hardfault_body
}

__asm void MemManage_Handler(void)
{
    IMPORT mdk_trace_fault_capture
    IMPORT arkrtos_board_memmanage_body
    PUSH   {r0-r3, r4, lr}
    MOV    r0, lr
    MRS    r1, MSP
    MRS    r2, PSP
    BL     mdk_trace_fault_capture
    POP    {r0-r3, r4, lr}
    B      arkrtos_board_memmanage_body
}

__asm void BusFault_Handler(void)
{
    IMPORT mdk_trace_fault_capture
    IMPORT arkrtos_board_busfault_body
    PUSH   {r0-r3, r4, lr}
    MOV    r0, lr
    MRS    r1, MSP
    MRS    r2, PSP
    BL     mdk_trace_fault_capture
    POP    {r0-r3, r4, lr}
    B      arkrtos_board_busfault_body
}

__asm void UsageFault_Handler(void)
{
    IMPORT mdk_trace_fault_capture
    IMPORT arkrtos_board_usgfault_body
    PUSH   {r0-r3, r4, lr}
    MOV    r0, lr
    MRS    r1, MSP
    MRS    r2, PSP
    BL     mdk_trace_fault_capture
    POP    {r0-r3, r4, lr}
    B      arkrtos_board_usgfault_body
}

#else

void HardFault_Handler(void)
{
    ARKRTOS_TRACE_FAULT_CAPTURE();
    arkrtos_board_hardfault_body();
}

void MemManage_Handler(void)
{
    ARKRTOS_TRACE_FAULT_CAPTURE();
    arkrtos_board_memmanage_body();
}

void BusFault_Handler(void)
{
    ARKRTOS_TRACE_FAULT_CAPTURE();
    arkrtos_board_busfault_body();
}

void UsageFault_Handler(void)
{
    ARKRTOS_TRACE_FAULT_CAPTURE();
    arkrtos_board_usgfault_body();
}

#endif /* __CC_ARM && ARKRTOS_USE_MDK_TRACE */

void arkrtos_board_hardfault_body(void)
{
    volatile uint32 hfsr  = SCB->HFSR;
    volatile uint32 cfsr  = SCB->CFSR;
    volatile uint32 mmfar = SCB->MMFAR;
    volatile uint32 bfar  = SCB->BFAR;
    unsigned long sp;

    (void)hfsr; (void)cfsr; (void)mmfar; (void)bfar;

    /* 必须交给内核故障处理：任务级恢复（重建栈帧重启该任务），
     * 连续故障达到 APP_CRASH_RESTART_MAX 时由 arkrtos_loader_on_fault() 禁用该 App。
     * 此前这里直接 while(1)，导致上述围栏在真实硬件上永远不会执行。 */
    sp = arkrtos_hardfault_handler();

    if(sp != 0u)
    {
        /* 内核已选出可运行任务并返回其栈指针：直接恢复并异常返回（本函数不返回） */
        arkrtos_port_resume_task(sp);
    }

    while(1) { }
}

/* ============================================================
 * 其余 CPU 异常向量
 * @brief 统一交给内核故障处理（见 arkrtos_cpu_fault_handler）
 * @details stm32f4xx_it.c 中 CubeMX 生成的同名函数已在源码内用 #if 0 屏蔽。
 *          这些向量的处理逻辑与本文件 HardFault_Handler 一致：
 *          内核返回可恢复的任务栈指针时，直接恢复该任务上下文并异常返回；
 *          返回 0（内核/中断上下文故障）时落回 while(1)，停机等调试器接管。
 * ============================================================ */
void arkrtos_board_memmanage_body(void)
{
    unsigned long sp = arkrtos_cpu_fault_handler(ARKRTOS_FAULT_MEMFAULT);

    if(sp != 0u)
    {
        /* 同上：故障恢复路径不依赖 PendSV，直接恢复目标任务上下文 */
        arkrtos_port_resume_task(sp);
    }

    while(1) { }
}

void arkrtos_board_busfault_body(void)
{
    unsigned long sp = arkrtos_cpu_fault_handler(ARKRTOS_FAULT_BUSFAULT);

    if(sp != 0u)
    {
        /* 同上：故障恢复路径不依赖 PendSV，直接恢复目标任务上下文 */
        arkrtos_port_resume_task(sp);
    }

    while(1) { }
}

void arkrtos_board_usgfault_body(void)
{
    unsigned long sp = arkrtos_cpu_fault_handler(ARKRTOS_FAULT_USGFAULT);

    if(sp != 0u)
    {
        /* 同上：故障恢复路径不依赖 PendSV，直接恢复目标任务上下文 */
        arkrtos_port_resume_task(sp);
    }

    while(1) { }
}
