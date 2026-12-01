/**
* @file linux/i2c.h
* @brief Linux 驱动 shim：I2C 总线框架（自研）
* @details 让**按 Linux 写的 I2C 驱动**（`i2c_driver` + `probe()` +
*          `i2c_transfer()` / `i2c_smbus_*`）能在 Ark 上原样编译。分工与 Linux
*          一致：总线框架（适配器/客户端表、驱动匹配、传输派发、SMBus 助手）
*          在本层；**控制器**（寄存器、时序、中断）是板级 —— 板级填一个
*          `struct i2c_adapter` + `struct i2c_algorithm.master_xfer`，然后
*          `i2c_add_adapter()`。
*
*          有意差异（全部是"本层没有这个机制"，不是语义偷懒）：
*            1) 没有 `i2c_board_info.platform_data` 与 `i2c_new_client_device()`
*               的"设备树延迟填充"：客户端由板级用 `i2c_new_device()` 显式建；
*            2) 没有 `i2c_algorithm.smbus_xfer` 与 `reg_slave`：SMBus 一律由本层
*               用普通 `master_xfer` 拼消息实现，控制器只需实现 master_xfer；
*            3) 没有 `i2c_new_dummy_device()` / `i2c_new_ancillary_device()` /
*               复用器（mux）与 `i2c_atr`；
*            4) 没有 `i2c_lock_bus()` / 总线恢复（`i2c_recover_bus()`）：总线是
*               独占的，一次只跑一笔传输，重入直接 `-EBUSY`；
*            5) `i2c_driver.address_list` / `i2c_client.flags` 的 10 位地址
*               （`I2C_M_TEN`）不支持：7 位地址以外一律 `-EOPNOTSUPP`；
*            6) 没有 `i2c_smbus_xfer()` 的协议族全表：只实现驱动真正用到的那
*               几个（byte / byte_data / word_data / block? 不：本层只做
*               byte / byte_data / word_data 及其 swapped 变体）。
*
*          传输语义（与 Linux 同口径）：`i2c_transfer()` 成功返回**已传消息数**，
*          失败返回负 errno；控制器允许在 `master_xfer()` 里对 `msg[i].flags`
*          的 `I2C_M_RD` 做组合传输（读寄存器 = 写 1 字节 + 重复起始 + 读 N
*          字节，`i2c_smbus_read_*` 就是这么拼的）。`buf` 由调用方提供，本层
*          不复制、不映射。
*/
#ifndef _LINUX_I2C_H
#define _LINUX_I2C_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/of.h>
#include <linux/module.h>

/* 7 位地址口径：0x00..0x07 与 0x78..0x7F 是保留段（Linux 同样拒绝）。
 * 板级建客户端时按这条判，越界回 -EINVAL 而不是让它上总线。 */
#define I2C_MIN_ADDR        0x08u
#define I2C_MAX_ADDR        0x77u

/* msg.flags：只有读标志与"不再发送 STOP"在本层有意义（组合传输由控制器按
 * 消息序列自己决定何时发 STOP，见板级 master_xfer 的注释）。 */
#define I2C_M_RD            0x0001u
#define I2C_M_TEN           0x0010u     /* 不支持：出现即 -EOPNOTSUPP */
#define I2C_M_STOP          0x8000u

/* functionality 位：控制器自报能力。本层只用 `I2C_FUNC_I2C` 判"能不能跑普通
 * 消息"，其余位原样透传给驱动（驱动的 `i2c_check_functionality()`）。 */
#define I2C_FUNC_I2C                    0x00000001u
#define I2C_FUNC_SMBUS_BYTE             0x00000004u
#define I2C_FUNC_SMBUS_BYTE_DATA        0x00000008u
#define I2C_FUNC_SMBUS_WORD_DATA        0x00000010u

struct i2c_adapter;
struct i2c_client;

struct i2c_msg {
    u16  addr;      /* 7 位从机地址（不含 R/W 位） */
    u16  flags;     /* I2C_M_RD 等 */
    u16  len;       /* 字节数，必须 > 0 */
    u8  *buf;
};

/* 控制器侧契约：`master_xfer()` 返回已传消息数（= num 表示全部成功），
 * 失败返回负 errno（Linux 同口径；返回 0 也是失败，本层按 -EIO 记）。
 * `functionality()` 可为 NULL（按 0 报，驱动侧 i2c_check_functionality 会拒）。 */
struct i2c_algorithm {
    int  (*master_xfer)(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
    u32  (*functionality)(struct i2c_adapter *adap);
};

struct i2c_adapter {
    const char               *name;
    struct device             dev;
    const struct i2c_algorithm *algo;
    u32                       nr;        /* 总线号，板级给；i2c_add_adapter 校验唯一 */
    void                     *algo_data; /* 控制器私有（本层不看） */
    u32                       registered;/* 由 i2c_add_adapter() 置位 */
};

struct i2c_client {
    u16                       addr;
    char                      name[20];
    struct i2c_adapter       *adapter;
    struct device             dev;      /* dev.driver_data = 驱动私有；devres 也挂这里 */
    struct i2c_driver        *driver;    /* 由总线填：本层没有 dev->driver，单独记一份 */
    u32                       registered;
};

struct i2c_device_id {
    char          name[20];
    unsigned long driver_data;
};

struct i2c_driver {
    int  (*probe)(struct i2c_client *client);
    int  (*remove)(struct i2c_client *client);
    const char                 *name;
    const struct of_device_id  *of_match_table;
    const struct i2c_device_id *id_table;
};

/* 板级建客户端用的描述（对齐 Linux 的 `struct i2c_board_info` 子集）。
 * `of_node` 用于 `of_match_table` 匹配；填 NULL 时退回按名字匹配。 */
struct i2c_board_info {
    u16                       addr;
    u16                       flags;
    const char               *type;      /* = 驱动的 name / id_table 名 */
    const struct device_node *of_node;
};

#define I2C_BOARD_INFO(dev_type, dev_addr) \
    .type = (dev_type), .addr = (dev_addr)

/* 适配器（控制器）登记。`i2c_add_adapter()` 用板级给的 `nr`（不做自动分配：
 * 定长表里自动分配会让读数随调用顺序变化，门禁没法逐行对账）；
 * `i2c_add_numbered_adapter()` 是 Linux 的别名。`i2c_del_adapter()` 在该总线
 * 上还挂着客户端时回 `-EBUSY`（先 i2c_unregister_device()）。 */
int  i2c_add_adapter(struct i2c_adapter *adap);
int  i2c_add_numbered_adapter(struct i2c_adapter *adap);
void i2c_del_adapter(struct i2c_adapter *adap);

/* 按总线号取已登记的适配器；不存在返回 NULL。**不做引用计数**：本层适配器的
 * 生命周期归板级（板级在 `arkrtos_ldrv_register_builtin_drivers()` 之后不会再
 * 注销它），所以没有 `i2c_put_adapter()`，也没有 `-ENODEV` 以外的错误。 */
struct i2c_adapter *i2c_get_adapter(int nr);

/* 驱动登记/注销。登记成功后立刻尝试认领已存在的客户端（Linux 同：驱动晚于
 * 设备是常态）。`i2c_add_driver()` 是 Linux 的宏形态。 */
int  i2c_register_driver(struct i2c_driver *drv);
void i2c_del_driver(struct i2c_driver *drv);
#define i2c_add_driver(drv) i2c_register_driver(drv)

/* 客户端（从设备）登记/注销。`i2c_new_device()` 地址同总线重复回 NULL 并置
 * `ENODEV`（Linux 回 NULL，errno 由调用方按需读）；总线不存在同样回 NULL。 */
struct i2c_client *i2c_new_device(struct i2c_adapter *adap,
                                  const struct i2c_board_info *info);
void i2c_unregister_device(struct i2c_client *client);

/* 传输。`num <= 0`、空指针、len == 0、地址越界、`I2C_M_TEN` 都是参数错误；
 * 适配器没登记 / 没有 master_xfer 也在此拒绝（-ENODEV / -EOPNOTSUPP）。 */
int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
int i2c_master_send(const struct i2c_client *client, const char *buf, int count);
int i2c_master_recv(const struct i2c_client *client, char *buf, int count);

/* SMBus 助手：全部用 `i2c_transfer()` 拼消息实现（控制器不需要 smbus_xfer）。 */
s32 i2c_smbus_read_byte(const struct i2c_client *client);
s32 i2c_smbus_write_byte(const struct i2c_client *client, u8 value);
s32 i2c_smbus_read_byte_data(const struct i2c_client *client, u8 command);
s32 i2c_smbus_write_byte_data(const struct i2c_client *client, u8 command, u8 value);
s32 i2c_smbus_read_word_data(const struct i2c_client *client, u8 command);
s32 i2c_smbus_write_word_data(const struct i2c_client *client, u8 command, u16 value);
/* swapped 变体：Linux 同义（读回来的 16 位按大端解释，SMBus 线上是小端）。 */
s32 i2c_smbus_read_word_swapped(const struct i2c_client *client, u8 command);
s32 i2c_smbus_write_word_swapped(const struct i2c_client *client, u8 command, u16 value);

static inline void *i2c_get_clientdata(const struct i2c_client *client)
{
    return client ? dev_get_drvdata(&client->dev) : (void *)0;
}

static inline void i2c_set_clientdata(struct i2c_client *client, void *data)
{
    if (client) {
        dev_set_drvdata(&client->dev, data);
    }
}

static inline int i2c_check_functionality(struct i2c_adapter *adap, u32 func)
{
    return (adap && adap->algo && adap->algo->functionality)
           ? ((adap->algo->functionality(adap) & func) == func) : 0;
}

/* 驱动文件末尾这一行在 Linux 里代替 module_init。与 module_platform_driver
 * 同口径：展开成一个具名注册函数，由内核初始化表显式调用。 */
#define module_i2c_driver(__drv) \
    int arkrtos_ldrv_module_##__drv(void) { return i2c_register_driver(&(__drv)); }

#endif /* _LINUX_I2C_H */
