/**
* @file drvtmp105.c
* @brief Linux 驱动源码级移植：TI TMP105 温度传感器（i2c 客户端侧，tmp105 子集）
* @details 这份驱动按 Linux `drivers/hwmon/tmp105.c` 的写法组织：
*          `struct i2c_driver` + `probe()` + `i2c_check_functionality()` +
*          `i2c_smbus_read_word_swapped()` / `i2c_smbus_write_word_swapped()` +
*          sysfs 属性 + `module_i2c_driver()`。寄存器口径（TMP105 数据手册）：
*
*            PTR   0x00  指针寄存器（温度）
*            CONF  0x01  配置（本驱动只读，不改分辨率/关断位）
*            T_LOW 0x02  下限（12 位，左对齐）
*            T_HIGH 0x03 上限（12 位，左对齐）
*
*          温度格式：16 位**按 byte-swapped 读**（SMBus 读字是"低字节先"，而
*          TMP105 在线上是"高字节先"），高 12 位有效、补码，LSB = 0.0625 ℃。
*          换算沿用 Linux 的 `(raw * 1000) >> 4`（算术右移，负数向下取整）。
*
*          **与 Linux 的差异（有意）**：
*            - 没有 hwmon 类（`hwmon_device_register_with_info` / `sensor_device`
*              / `SENSOR_DEVICE_ATTR`）。本档 RTOS 没有 device class 与
*              属性索引机制，所以改用已验证的 sysfs 属性表，属性名保持
*              Linux 用户态看到的那三个：`temp1_input` / `temp1_max` /
*              `temp1_min`（值单位 millidegree，与 hwmon 同口径）。用户态
*              `cat` / `echo` 的用法不变，变的只是"挂在哪个目录下"。
*            - 不做 alert 引脚、不做 update_interval、不做 `CONF` 的
*              分辨率/关断写。这些都要中断或定时器配合；本档演示的是
*              "客户端驱动经 SMBus 助手真的读到了传感器寄存器"。
*            - probe 里只读不写：读写阈值由用户态显式 `echo`，不替用户改
*              传感器配置（Linux 的 probe 会按 OF 属性设阈值，本档没有 OF
*              属性通道，见 σ 里的边界说明）。
*
*          为什么在 board/ 而不是 kernelsrc/src/：`ti,tmp105` 是挂在 I2C 上的
*          具体器件，不是内核核心能力；换板子时这份驱动跟着板子走。
*/
#include "arkrtos_ldrv.h"

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/sysfs.h>
#include <linux/module.h>

#define TMP105_REG_PTR      0x00u
#define TMP105_REG_CONF     0x01u
#define TMP105_REG_T_LOW    0x02u
#define TMP105_REG_T_HIGH   0x03u

/* 12 位补码范围换算成 millidegree 的上下界（Linux tmp105 同口径）。 */
#define TMP105_MIN_MILLI    (-128000)
#define TMP105_MAX_MILLI    127937

struct tmp105_data {
    struct i2c_client *client;
    s16                temperature;   /* 原始 12 位左对齐补码 */
    s16                t_low;
    s16                t_high;
};

/* 从客户端缓存重读三只寄存器。失败时保持上一次的读数（Linux 的
 * `tmp105_read()` 也是"读失败就不更新"）。 */
static int tmp105_read(struct tmp105_data *d)
{
    s32 val;

    val = i2c_smbus_read_word_swapped(d->client, TMP105_REG_PTR);
    if (val < 0) {
        return (int)val;
    }
    d->temperature = (s16)val;

    val = i2c_smbus_read_word_swapped(d->client, TMP105_REG_T_LOW);
    if (val < 0) {
        return (int)val;
    }
    d->t_low = (s16)val;

    val = i2c_smbus_read_word_swapped(d->client, TMP105_REG_T_HIGH);
    if (val < 0) {
        return (int)val;
    }
    d->t_high = (s16)val;
    return 0;
}

/* 极简有符号十进制解析：目标侧没有 libc 的 strtol。接受前导空格、一个
 * 可选正负号、至少一位数字，之后只能是空格/换行/结束（`echo 12 > ...`
 * 会带来一个行尾换行）。成功写 *out 并回 0，否则 -EINVAL。 */
static int tmp105_parse_long(const char *buf, long *out)
{
    long v = 0;
    int neg = 0;
    int digits = 0;

    if (!buf || !out) {
        return -EINVAL;
    }
    while (*buf == ' ' || *buf == '\t') {
        buf++;
    }
    if (*buf == '-' || *buf == '+') {
        neg = (*buf == '-');
        buf++;
    }
    while (*buf >= '0' && *buf <= '9') {
        v = (v * 10) + (long)(*buf - '0');
        if (v > 2147483647L) {
            return -EINVAL;
        }
        digits++;
        buf++;
    }
    if (digits == 0) {
        return -EINVAL;
    }
    while (*buf == ' ' || *buf == '\t' || *buf == '\n' || *buf == '\r') {
        buf++;
    }
    if (*buf != '\0') {
        return -EINVAL;
    }
    *out = neg ? -v : v;
    return 0;
}

/* millidegree -> 12 位左对齐补码。寄存器是**左对齐**的：bit15..4 才是
 * 0.0625 ℃ 刻度、bit3..0 恒 0，所以 1 ℃ = 256 个原始计数。 */
static s16 tmp105_milli_to_raw(long milli)
{
    long raw = (milli * 256L) / 1000L;

    if (raw > 32767L) {
        raw = 32767L;
    }
    if (raw < -32768L) {
        raw = -32768L;
    }
    return (s16)raw;
}

/* raw -> millidegree：raw/256 ℃ 再乘 1000。算术右移对负数向下取整，
 * -1 个计数 -> -4 millidegree，与 Linux hwmon 的口径一致（不出现"负零"）。 */
static int32 tmp105_raw_to_milli(s16 raw)
{
    return (int32)(((int32)raw * 1000) >> 8);
}

/* 三个属性的 show/store 共用：`index` 0=温度 1=上限 2=下限。 */
static ssize_t tmp105_show(int index, struct device *dev, char *buf)
{
    struct tmp105_data *d = dev_get_drvdata(dev);
    s16 raw;

    if (!d) {
        return -ENODEV;
    }
    if (index == 0) {
        raw = d->temperature;
    } else if (index == 1) {
        raw = d->t_high;
    } else {
        raw = d->t_low;
    }
    return (ssize_t)sysfs_emit(buf, "%d\n", (int)tmp105_raw_to_milli(raw));
}

static ssize_t tmp105_store(int index, struct device *dev,
                            const char *buf, size_t count)
{
    struct tmp105_data *d = dev_get_drvdata(dev);
    long milli;
    u8 reg;
    s16 raw;
    s32 rc;

    if (!d) {
        return -ENODEV;
    }
    if (tmp105_parse_long(buf, &milli) != 0) {
        return -EINVAL;
    }
    if (milli < TMP105_MIN_MILLI || milli > TMP105_MAX_MILLI) {
        return -EINVAL;
    }
    raw = tmp105_milli_to_raw(milli);
    reg = (index == 1) ? (u8)TMP105_REG_T_HIGH : (u8)TMP105_REG_T_LOW;
    rc = i2c_smbus_write_word_swapped(d->client, reg, (u16)raw);
    if (rc < 0) {
        return (ssize_t)rc;
    }
    /* 写成功才更新缓存：用户态读回的就是刚写下去的值。 */
    if (index == 1) {
        d->t_high = raw;
    } else {
        d->t_low = raw;
    }
    return (ssize_t)count;
}

static ssize_t temp1_input_show(struct device *dev,
                                struct device_attribute *attr, char *buf)
{
    (void)attr;
    return tmp105_show(0, dev, buf);
}

static ssize_t temp1_max_show(struct device *dev,
                              struct device_attribute *attr, char *buf)
{
    (void)attr;
    return tmp105_show(1, dev, buf);
}

static ssize_t temp1_max_store(struct device *dev,
                               struct device_attribute *attr,
                               const char *buf, size_t count)
{
    (void)attr;
    return tmp105_store(1, dev, buf, count);
}

static ssize_t temp1_min_show(struct device *dev,
                              struct device_attribute *attr, char *buf)
{
    (void)attr;
    return tmp105_show(2, dev, buf);
}

static ssize_t temp1_min_store(struct device *dev,
                               struct device_attribute *attr,
                               const char *buf, size_t count)
{
    (void)attr;
    return tmp105_store(2, dev, buf, count);
}

/* 属性名与 Linux hwmon 的公开名字一致（temp1_input / temp1_max / temp1_min），
 * 组名留空，所以拿到的是裸名字、没有 "hwmon." 前缀。 */
static DEVICE_ATTR_RO(temp1_input);
static DEVICE_ATTR_RW(temp1_max);
static DEVICE_ATTR_RW(temp1_min);

static struct attribute *tmp105_attrs[] = {
    &dev_attr_temp1_input.attr,
    &dev_attr_temp1_max.attr,
    &dev_attr_temp1_min.attr,
    (struct attribute *)0,
};

static const struct attribute_group tmp105_group = {
    .attrs = tmp105_attrs,
};

static int tmp105_probe(struct i2c_client *client)
{
    struct tmp105_data *d;
    int rc;

    if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_WORD_DATA)) {
        dev_err(&client->dev, "smbus word data not supported\n");
        return -EOPNOTSUPP;
    }
    /* 驱动私有数据放静态池（客户端本身也是静态池里的，见 i2c.h）。 */
    {
        static struct tmp105_data s_tmp105_pool[ARK_LDRV_I2C_CLIENT_MAX];
        static u32 s_tmp105_used;
        u32 i;

        d = (struct tmp105_data *)0;
        for (i = 0u; i < ARK_LDRV_I2C_CLIENT_MAX; i++) {
            if (s_tmp105_pool[i].client == (struct i2c_client *)0) {
                d = &s_tmp105_pool[i];
                break;
            }
        }
        (void)s_tmp105_used;
        if (!d) {
            return -ENOMEM;
        }
        d->client = client;
        d->temperature = 0;
        d->t_low = 0;
        d->t_high = 0;
    }
    i2c_set_clientdata(client, d);

    rc = tmp105_read(d);
    if (rc != 0) {
        dev_err(&client->dev, "read registers failed rc=%d\n", rc);
        i2c_set_clientdata(client, (void *)0);
        d->client = (struct i2c_client *)0;
        return rc;
    }

    rc = sysfs_create_group(&client->dev, &tmp105_group);
    if (rc != 0) {
        dev_err(&client->dev, "sysfs_create_group failed rc=%d\n", rc);
        i2c_set_clientdata(client, (void *)0);
        d->client = (struct i2c_client *)0;
        return rc;
    }
    dev_info(&client->dev, "tmp105 at 0x%02x\n", (unsigned)client->addr);
    return 0;
}

static int tmp105_remove(struct i2c_client *client)
{
    struct tmp105_data *d = i2c_get_clientdata(client);

    sysfs_remove_group(&client->dev, &tmp105_group);
    if (d) {
        i2c_set_clientdata(client, (void *)0);
        d->client = (struct i2c_client *)0;
    }
    return 0;
}

static const struct i2c_device_id tmp105_id[] = {
    { "tmp105", 0 },
    { /* sentinel */ }
};
MODULE_DEVICE_TABLE(i2c, tmp105_id);

static const struct of_device_id tmp105_dt_ids[] = {
    { .compatible = "ti,tmp105" },
    { /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, tmp105_dt_ids);

static struct i2c_driver tmp105_driver = {
    .probe = tmp105_probe,
    .remove = tmp105_remove,
    .name = "tmp105",
    .of_match_table = tmp105_dt_ids,
    .id_table = tmp105_id,
};

module_i2c_driver(tmp105_driver);

#endif /* ARKRTOS_USE_LINUX_DRV */
