/**
* @file linux/spi.h
* @brief Linux 驱动 shim：SPI 总线框架（自研）
* @details 让**按 Linux 写的 SPI 驱动**（`spi_driver` + `probe()` +
*          `spi_write_then_read()` / `spi_sync()`）能在 Ark 上原样编译。分工与
*          Linux 一致：总线框架（控制器表、设备表、驱动匹配、消息泵、CS 与
*          速率/位宽校验）在本层；**控制器**（寄存器、FIFO、时钟分频、中断）
*          是板级 —— 板级填一个 `struct spi_controller` +
*          `transfer_one()`（可选 `set_cs()` / `setup()`），然后
*          `spi_register_controller()`。
*
*          有意差异（全部是"本层没有这个机制"，不是语义偷懒）：
*            1) 没有 `struct list_head`：消息里的传输段用**定长指针数组**
*               （`ARK_LDRV_SPI_XFER_MAX` 段）。驱动只经 `spi_message_init()` /
*               `spi_message_add_tail()` 组装，这两条在两种表示下语义相同；
*               直接摸 `msg->transfers` 的驱动（极少）移植不了，这是明说的边界。
*            2) 没有异步路径：`spi_async()` 是 `spi_sync()` 的同义（本层没有
*               工作队列与 `spi_controller` 的消息线程），`complete` 回调不会
*               被调用 —— 拿它当"发完通知"的驱动要改成同步。
*            3) 没有 `spi_controller` 的 `prepare_message` / `unprepare_message`、
*               没有 `spi_master` 改名史（只用 5.x 之后的 `spi_controller`）、
*               没有 `spi_board_info` 的平台数据通道。
*            4) 没有设备树实例化：客户端由板级用 `spi_new_device()` 显式建。
*            5) 没有 `spi_bus_lock()` / `spi_bus_unlock()`：一次只跑一条消息，
*               重入直接 `-EBUSY`。
*            6) 没有 DMA 自动下发：`transfer_one()` 由控制器自己决定走 PIO 还是
*               DMA（板级责任）。
*            7) `xfer->delay_usecs` 由本层用 `arkrtos_port_delay_us()` 执行
*               （Linux 有 `spi_transfer_delay_exec()` 的 usleep 分支；本层没有
*               `usleep_range`，直接调端口层的忙等）。
*
*          速率与位宽口径（与 Linux 同序）：`spi_setup()` 校验一次
*          「模式位 ⊆ 控制器 mode_bits」「位宽 ⊆ bits_per_word_mask」
*          「min/max_speed_hz 区间」，之后的每条传输再校验：
*          `speed_hz` 不得超过控制器 `max_speed_hz`、不得低于 `min_speed_hz`。
*          **本层不做静默钳位** —— 让一笔按 50 MHz 写的传输悄悄跑在 1 MHz 上
*          是航空级系统不能接受的"看起来成功"。
*/
#ifndef _LINUX_SPI_H
#define _LINUX_SPI_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/of.h>
#include <linux/module.h>

/* 传输段数组上限：Linux 用链表，本层用定长数组。8 段覆盖真实驱动的绝大多数
 * 用法（寄存器地址 + 数据是一段/两段；`spi_nor` 的页写最多两段）。超了由
 * `spi_message_add_tail()` 回 -ENOSPC，不静默丢段。 */
#ifndef ARK_LDRV_SPI_XFER_MAX
#define ARK_LDRV_SPI_XFER_MAX 8
#endif

/* mode 位（与 Linux 同值）。 */
#define SPI_CPHA        0x01u   /* 时钟相位 */
#define SPI_CPOL        0x02u   /* 时钟极性 */
#define SPI_MODE_0      (0u | 0u)
#define SPI_MODE_1      (0u | SPI_CPHA)
#define SPI_MODE_2      (SPI_CPOL | 0u)
#define SPI_MODE_3      (SPI_CPOL | SPI_CPHA)
#define SPI_MODE_X_MASK (SPI_CPOL | SPI_CPHA)
#define SPI_CS_HIGH     0x04u   /* 片选高有效 */
#define SPI_LSB_FIRST   0x08u   /* 低位先发 */
#define SPI_3WIRE       0x10u   /* 单向线（SI/SO 共用） */
#define SPI_LOOP        0x20u   /* 回环自测 */
#define SPI_NO_CS       0x40u   /* 不用片选 */
#define SPI_READY       0x80u   /* 从机多一根 ready 线 */

/* 位宽掩码：`bits_per_word_mask` 的第 n 位置 1 表示支持 n 位字。 */
#define SPI_BPW_MASK(bits)  (1u << ((bits) - 1u))
#define SPI_BPW_RANGE_MASK(min_bits, max_bits) \
    (((max_bits) >= 32u) ? 0xFFFFFFFFu \
                         : (((1u << (max_bits)) - 1u) & ~((1u << ((min_bits) - 1u)) - 1u)))

struct spi_controller;
struct spi_device;

/* 一段传输：`tx_buf` 与 `rx_buf` 至少一个非空（全双工时两个都非空，长度相同）。
 * `len` 是**字节数**（不是字数）；`bits_per_word` 为 0 表示用设备的默认值。 */
struct spi_transfer {
    const void *tx_buf;
    void       *rx_buf;
    unsigned    len;
    u32         speed_hz;       /* 0 = 用设备值 */
    u16         delay_usecs;    /* 这段之后等多久（忙等） */
    u8          bits_per_word;  /* 0 = 用设备值 */
    u8          cs_change;      /* 这段之后是否翻转片选（只有控制器有 set_cs 才生效） */
};

/* 一条消息 = 有序的若干传输段 + 状态字。`actual_length` 是**已经完成**的字节
 * 数（控制器失败时它如实停在中途，Linux 同口径）。 */
struct spi_message {
    struct spi_controller *ctlr;
    struct spi_device     *spi;
    struct spi_transfer   *transfers[ARK_LDRV_SPI_XFER_MAX];
    unsigned               n;
    unsigned               actual_length;
    int                    status;      /* 0 = 全部成功；否则负 errno */
    void                  *context;     /* 本层不消费，留给驱动记自己的东西 */
};

/* 控制器侧契约：
 *   `setup()`        设备参数变更时调一次（可为 NULL）；
 *   `set_cs()`       片选电平（可为 NULL：那时片选由 transfer_one 自己管）；
 *   `transfer_one()` 推进**一段**传输。返回 0 继续下一段、1 表示"消息到此
 *                    为止"（Linux 同义：`spi_controller->transfer_one` 回 1
 *                    会停止泵并且不算错误）、负 errno 是失败。
 * 三者都可以为 NULL，但 `transfer_one` 为 NULL 时控制器登记不上
 * （`-EOPNOTSUPP`）—— 一个不能传数据的总线是假的总线。 */
struct spi_controller {
    struct device dev;              /* dev.of_node 供驱动按 compatible 匹配 */
    const char   *name;             /* 读数用的短名（Linux 没有这个字段） */
    u32           bus_num;          /* 总线号，板级给；重复即 -EBUSY */
    u32           num_chipselect;   /* > 0；chip_select 必须小于它 */
    u32           mode_bits;        /* 支持的 mode 位；0 = 按"全支持"处理 */
    u32           bits_per_word_mask; /* 0 = 8 位；否则按位掩码 */
    u32           min_speed_hz;
    u32           max_speed_hz;
    int  (*setup)(struct spi_device *spi);
    int  (*set_cs)(struct spi_device *spi, bool enable);
    int  (*transfer_one)(struct spi_controller *ctlr, struct spi_device *spi,
                         struct spi_transfer *xfer);
    void         *controller_data;  /* 控制器私有（本层不看） */
    u32           registered;       /* 由 spi_register_controller() 置位 */
};

/* 一个片选上的从设备。`mode` / `bits_per_word` / `max_speed_hz` 是"期望值"，
 * `spi_setup()` 会把它们校验到控制器的能力范围内。 */
struct spi_device {
    struct spi_controller *controller;
    u32                    chip_select;
    u32                    max_speed_hz;
    u16                    mode;
    u8                     bits_per_word;
    int                    irq;         /* 有中断线的从设备（本档驱动不一定用） */
    char                   modalias[32];
    struct device          dev;         /* dev.driver_data = 驱动私有；devres 挂这里 */
    struct spi_driver     *driver;      /* 由总线填（本层没有 dev->driver） */
    u32                    registered;
};

struct spi_device_id {
    char          name[32];
    unsigned long driver_data;
};

struct spi_driver {
    int  (*probe)(struct spi_device *spi);
    int  (*remove)(struct spi_device *spi);
    const char                 *name;
    const struct of_device_id  *of_match_table;
    const struct spi_device_id *id_table;
};

/* 板级建客户端用的描述（对齐 Linux `struct spi_board_info` 的子集）。 */
struct spi_board_info {
    const char               *modalias;     /* = 驱动的 name / id_table 名 */
    u32                       max_speed_hz;
    u16                       bus_num;
    u16                       chip_select;
    u16                       mode;
    int                       irq;
    const struct device_node *of_node;
};

#define SPI_BOARD_INFO(dev_type, cs) \
    .modalias = (dev_type), .chip_select = (cs)

/* 控制器登记/注销。`spi_register_controller()` 要求 name/bus_num/
 * num_chipselect/transfer_one 齐全，总线号唯一（不做自动分配：定长表里自动
 * 分配会让读数随调用顺序变，门禁没法逐行对账），表满回 -ENOSPC。
 * `spi_unregister_controller()` 在该总线上还挂着设备时回 -EBUSY
 * （先 `spi_unregister_device()`），成功回 0。 */
int  spi_register_controller(struct spi_controller *ctlr);
int  spi_unregister_controller(struct spi_controller *ctlr);

/* 驱动登记/注销：登记成功立刻认领已存在的设备（Linux 同：驱动晚于设备是常态）。 */
int  spi_register_driver(struct spi_driver *drv);
void spi_unregister_driver(struct spi_driver *drv);

/* 按总线号取控制器（Linux 的 `spi_busnum_to_master()`）：板级/演示拿
 * `struct spi_controller *` 的通道；不存在回 NULL（不自动建总线）。 */
struct spi_controller *spi_busnum_to_master(u16 bus_num);

/* 设备登记：`spi_new_device()` = 校验 + 建对象 + `spi_add_device()`（setup 与
 * 驱动 probe）；失败回 NULL 并置 `arkrtos_ldrv_last_error()`。片选号越界、
 * 总线不存在、模态名非法、同名同片选重复都拒。 */
struct spi_device *spi_new_device(struct spi_controller *ctlr,
                                  const struct spi_board_info *info);
void spi_unregister_device(struct spi_device *spi);

/* 参数变更：按控制器能力校验 mode / bits_per_word / max_speed_hz，然后调
 * `ctlr->setup()`（有的话）。 */
int spi_setup(struct spi_device *spi);

/* 消息泵。`spi_sync()` 返回 `msg->status`（0 或负 errno）；`spi_async()` 同义
 * （见文件头差异 2）。`spi_message_add_tail()` 回 0 或 -ENOSPC。 */
void spi_message_init(struct spi_message *msg);
int  spi_message_add_tail(struct spi_transfer *xfer, struct spi_message *msg);
int  spi_sync(struct spi_device *spi, struct spi_message *msg);
int  spi_async(struct spi_device *spi, struct spi_message *msg);

/* 常用快捷方式：返回值与 Linux 同口径（成功 0 / 出错负 errno；读类函数回
 * 实际读到的字节数）。`spi_write_then_read()` 走两段消息，**不复制**缓冲区。 */
int spi_write(struct spi_device *spi, const void *buf, size_t len);
int spi_read(struct spi_device *spi, void *buf, size_t len);
int spi_write_then_read(struct spi_device *spi,
                        const void *txbuf, unsigned n_tx,
                        void *rxbuf, unsigned n_rx);

/* Linux 的 `spi_w8r8` / `spi_w8r16`：写一个字节、读一个 8/16 位值。 */
static inline int spi_w8r8(struct spi_device *spi, u8 cmd)
{
    u8 buf[2];
    int rc = spi_write_then_read(spi, &cmd, 1u, buf, 1u);

    return (rc < 0) ? rc : (int)buf[0];
}

static inline int spi_w8r16(struct spi_device *spi, u8 cmd)
{
    u8 buf[2];
    int rc = spi_write_then_read(spi, &cmd, 1u, buf, 2u);

    /* 与 Linux 同：SPI 上的 16 位寄存器是**大端**（高字节先出）。 */
    return (rc < 0) ? rc : (((int)buf[0] << 8) | (int)buf[1]);
}

static inline void *spi_get_drvdata(const struct spi_device *spi)
{
    return spi ? dev_get_drvdata(&spi->dev) : (void *)0;
}

static inline void spi_set_drvdata(struct spi_device *spi, void *data)
{
    if (spi) {
        dev_set_drvdata(&spi->dev, data);
    }
}

/* 驱动文件末尾这一行在 Linux 里代替 module_init。与 module_platform_driver
 * 同口径：展开成一个具名注册函数，由内核初始化表显式调用。 */
#define module_spi_driver(__drv) \
    int arkrtos_ldrv_module_##__drv(void) { return spi_register_driver(&(__drv)); }

#endif /* _LINUX_SPI_H */
