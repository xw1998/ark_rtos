/**
* @file drvuart.c
* @brief QEMU `mps2-an386`（Cortex-M4）板级控制台设备：把 CMSDK APB UART0
*        注册成 ttyS0
* @details 为什么需要这一层：内核 Shell（ark_shell）不直接用板级打印函数，
*          它按「设备」打开控制台 —— 名字取 `SHELL_DEV_NAME`（默认 ttyS0），
*          收发都走 arkrtos_dev_read/write_internal。板级因此必须把 UART
*          注册进设备框架，否则 shell 起来只会报「打不开」。
*
*          收发**都是轮询**，与 RISC-V 那边的「中断收」刻意不同。三条理由
*          都是本档的事实，不是省事：
*            1) 本档的 Cortex-M4 移植层没有「外部 IRQ 公共入口」——向量表
*               只铺了 16 个内核异常（见 example/qemu_mps2_an386/start.S），
*               外部中断要新增一套 IRQ 序言/尾声（保存现场、返回后裁决切换），
*               那是移植层的能力，不属于板级驱动；
*            2) CMSDK UART 没有 FIFO（QEMU 模型同），中断收与轮询收能拿到的
*               字节数一样多，中断只多一层状态机；
*            3) LA32 参考目标（`board/qemu_loongarch32/drvuart.c`）在没有外部
*               中断控制器的前提下就是轮询收，两者是同一套判断，避免「换个
*               目标就换一套口径」。
*          shell 任务的轮询周期是 SHELL_TASK_PERIOD_MS（2 ms），115200 8N1
*          一个字节 87 us；人手敲键盘（≤20 字符/秒）不会丢字节。**批量灌入**
*          会丢——这是本档的已知边界，写在这里而不是假装没有。
*
* @note 复位：本档没有已描述的复位设备（Cortex-M 的 AIRCR.SYSRESETREQ
*       在 QEMU mps2 上不建模），所以复位由 arkrtos_hal 的板级钩子决定；
*       本文件不提供 arkrtos_board_reboot —— 它不在契约里。
* @author xw
*/

#include "arkrtos_features.h"
#include "arkrtos_board.h"

#if (SHELL_ENABLE == 1)

#include "arkrtos_config.h"
#include "arkrtos_dev.h"
#include "arkrtos_partition.h"      /* SHELL_DEV_NAME */
#include "mps2_an386.h"

/* CMSDK APB UART 寄存器（与 arkrtos_board.c 的控制台同一组偏移口径） */
#define UART_BASE           (MPS2_UART0_BASE)
#define UART_REG(off)       (*(volatile uint32 *)(UART_BASE + (uint32)(off)))

#define UART_DATA           0x00u
#define UART_STATE          0x04u
#define UART_STATE_RXFULL   0x2u

typedef struct
{
    arkrtos_dev_hdr_t hdr;
    uint8             opened;
    uint32            baud;
} mps2_uart_dev_t;

static mps2_uart_dev_t s_uart_dev;

static arkrtos_dev_hdr_t *uart_drv_open(uint32 dev_id, uint32 param)
{
    (void)dev_id;

    s_uart_dev.hdr.block_size = sizeof(mps2_uart_dev_t);
    s_uart_dev.baud           = param;
    s_uart_dev.opened         = 1u;

    /* 打开的语义是「可以用」，不是「重新初始化硬件」：控制台从复位起
     * 就在跑（arkrtos_board_console_init），重复初始化会把已经收到的字节
     * 连同 CTRL 里的使能位一起抹掉。 */
    return &s_uart_dev.hdr;
}

static int32 uart_drv_close(arkrtos_dev_hdr_t *p)
{
    if((p == 0) || (p->block_size != sizeof(mps2_uart_dev_t)))
    {
        return ARKRTOS_DEV_ERR_HANDLE;
    }

    s_uart_dev.opened = 0u;

    return 0;
}

/* 非阻塞：RXFULL 就取一个（CMSDK 无 FIFO），空就返回 0。
 * platform_uart_recv() 依赖这个契约（返回 0 = 这次没有，不是错误）。 */
static int32 uart_drv_read(arkrtos_dev_hdr_t *p, uint8 *pdata, int32 len)
{
    int32 n = 0;

    if((p == 0) || (p->block_size != sizeof(mps2_uart_dev_t)))
    {
        return ARKRTOS_DEV_ERR_HANDLE;
    }
    if((pdata == 0) || (len <= 0))
    {
        return 0;
    }

    while((n < len) && ((UART_REG(UART_STATE) & UART_STATE_RXFULL) != 0u))
    {
        pdata[n] = (uint8)(UART_REG(UART_DATA) & 0xFFu);
        n++;
    }

    return n;
}

static int32 uart_drv_write(arkrtos_dev_hdr_t *p, uint8 *pdata, int32 len)
{
    int32 i;

    if((p == 0) || (p->block_size != sizeof(mps2_uart_dev_t)))
    {
        return ARKRTOS_DEV_ERR_HANDLE;
    }
    if((pdata == 0) || (len <= 0))
    {
        return 0;
    }

    for(i = 0; i < len; i++)
    {
        arkrtos_board_putc((char)pdata[i]);
    }

    return len;
}

static int32 uart_drv_ctrl(arkrtos_dev_hdr_t *p, uint32 code, uint32 value)
{
    (void)code;
    (void)value;

    if((p == 0) || (p->block_size != sizeof(mps2_uart_dev_t)))
    {
        return ARKRTOS_DEV_ERR_HANDLE;
    }

    /* BAUDDIV 在板级初始化里按 25 MHz / 115200 定死了；QEMU 不据此限速，
     * 真实板上它是编译期常量。写它返回 -1：这里没有「改成功了」这回事。 */
    return ARKRTOS_DEV_ERR_NOIMPL;
}

static arkrtos_dev_drv_t s_uart_drv =
{
    uart_drv_open,
    uart_drv_close,
    uart_drv_read,
    uart_drv_write,
    uart_drv_ctrl
};

int32 arkrtos_board_uart_dev_register(void)
{
    return arkrtos_dev_register(SHELL_DEV_NAME, &s_uart_drv, 1u);
}

#else  /* SHELL_ENABLE == 0：没有 shell 就不注册控制台设备，整份驱动不参与编译 */

/* 空 TU 不是合法 C：留一个无害声明。板级 arkrtos_dev_board_init() 在这
 * 一档也不调用注册（同一开关），所以不是「注册了但没实现」。 */
typedef int mps2_uart_disabled_tu;

#endif /* SHELL_ENABLE */
