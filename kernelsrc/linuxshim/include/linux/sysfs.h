/**
* @file linux/sysfs.h
* @brief Linux 驱动 shim：sysfs 属性登记与 show/store 派发（自研）
* @details 驱动的 `sysfs_create_group()` / `DEVICE_ATTR_RW()` 是**自描述接口**：
*          驱动把「哪个值叫什么、谁能读、谁能写」写成静态表，用户态 `cat` /
*          `echo` 就拿到它。本层没有 VFS，也没有 `/sys` 文件系统，所以这里
*          只做「登记 + 按名派发」这一半：
*
*            - 属性表挂在 `struct device` 上（定长 8 格），同名冲突、表满、
*              `-EINVAL` 都按 Linux 的 errno 语义回；
*            - 分组名带前缀（`name.attr`），`sysfs_create_group()` 失败时
*              整组回卷（Linux 的 `internal_create_group()` 就是这么做的，
*              否则 probe 失败会留下半个接口）；
*            - `show`/`store` 由本层的 `arkrtos_ldrv_sysfs_read/write()`
*              按名字调（那就是 `cat`/`echo` 在本层的替身），读只读属性、
*              写只写属性按 mode 判 `-EACCES`（Linux 是 VFS 的 open 判的）；
*            - 属性没有 show/store 时 `-EIO`（Linux 的 `dev_attr_show/store`
*              同口径），名字不存在时 `-ENOENT`；
*            - `sysfs_emit()` / `sysfs_emit_at()` 写入调用者的 4 KiB 页并按
*              Linux 的边界截断，`sysfs_streq()` 容忍一个行尾换行。
*
*          **明确不做**：`/sys` 文件系统本身、inode/目录项、`poll()`、
*          `bin_attribute`（固件下载类大块属性）、属性组的 `is_visible()`
*          回调（按条件隐藏单个属性）。
*/
#ifndef _LINUX_SYSFS_H
#define _LINUX_SYSFS_H

#include <linux/types.h>
#include <linux/errno.h>
#include <linux/kernel.h>

struct device;
struct device_attribute;

/* sysfs show 回调拿到的页大小（Linux 的 PAGESIZE）：`sysfs_emit()` 不越界，
 * 调用方也必须给这么大的缓冲。 */
#define ARK_SYSFS_PAGE_SIZE 4096u

/* Linux 的 `struct attribute` 只有「名字 + 权限位」：属性的**值**不在里面，
 * 取值靠 device_attribute 的 show/store 回调。本层照抄这个分工 —— 登记表
 * 里存的是指向驱动静态表的指针，不复制回调。 */
struct attribute {
    const char *name;
    u16         mode;
};

struct attribute_group {
    const char *name;                /* 非空时属性名带 "name." 前缀 */
    /* 以 NULL 结尾的属性指针数组。类型取 `struct attribute * const *`（与
     * Linux 5.x 同口径）：驱动照抄 `static struct attribute *foo_attrs[]`
     * 再 `.attrs = foo_attrs` 时不需要强转 —— C 的限定符提升在这里是合法的
     * 一层，再深一层就会把 const 骗过去，所以只到这一层。 */
    struct attribute * const *attrs;
};

typedef ssize_t (*ldrv_attr_show_fn)(struct device *dev,
                                     struct device_attribute *attr, char *buf);
typedef ssize_t (*ldrv_attr_store_fn)(struct device *dev,
                                      struct device_attribute *attr,
                                      const char *buf, size_t count);

struct device_attribute {
    struct attribute attr;
    ldrv_attr_show_fn  show;
    ldrv_attr_store_fn store;
};

/* `DEVICE_ATTR()` 族：Linux 用它们生成 `dev_attr_<name>` 全局对象，驱动再
 * 把它们塞进 `attribute_group` 或 `device_create_file()`。名字前的 `_` 只是
 * 宏内部约定的占位，展开后就是 `<name>_show` / `<name>_store`。 */
#define __ATTR(_name, _mode, _show, _store) {          \
    .attr = { .name = #_name, .mode = _mode },         \
    .show = _show,                                     \
    .store = _store,                                   \
}

#define DEVICE_ATTR(_name, _mode, _show, _store) \
    struct device_attribute dev_attr_##_name = __ATTR(_name, _mode, _show, _store)

#define DEVICE_ATTR_RO(_name) \
    DEVICE_ATTR(_name, 0444, _name##_show, (ldrv_attr_store_fn)0)
#define DEVICE_ATTR_WO(_name) \
    DEVICE_ATTR(_name, 0200, (ldrv_attr_show_fn)0, _name##_store)
#define DEVICE_ATTR_RW(_name) \
    DEVICE_ATTR(_name, 0644, _name##_show, _name##_store)

/* 把一组属性声明成一个 attribute_group（Linux 的标准写法）。 */
#define ATTRIBUTE_GROUPS(_name)                                       \
    static const struct attribute_group _name##_group = {             \
        .attrs = _name##_attrs,                                       \
    }

static inline struct device_attribute *to_dev_attr(const struct attribute *a)
{
    return container_of(a, struct device_attribute, attr);
}

/* 登记/摘除单个属性。`attr` 指向驱动静态定义的那份（`&dev_attr_x.attr`）。 */
int  sysfs_create_file(struct device *dev, const struct attribute *attr);
void sysfs_remove_file(struct device *dev, const struct attribute *attr);

/* 属性组：`grp->name` 非空时属性名是 "name.attr"；建组中途失败会把**本组
 * 已经建好的**属性全部摘掉再返回错误（不留半个接口）。 */
int  sysfs_create_group(struct device *dev, const struct attribute_group *grp);
void sysfs_remove_group(struct device *dev, const struct attribute_group *grp);

/* NULL 结尾的组数组：逐个建，任何一个失败就回卷前面建好的（Linux 同口径）。 */
int  sysfs_create_groups(struct device *dev,
                         const struct attribute_group **groups);
void sysfs_remove_groups(struct device *dev,
                         const struct attribute_group **groups);

/* 设备级的两个别名：Linux 里就是 sysfs_create_file/remove_file 的包装。 */
int  device_create_file(struct device *dev, const struct device_attribute *attr);
void device_remove_file(struct device *dev, const struct device_attribute *attr);
int  device_add_groups(struct device *dev,
                       const struct attribute_group **groups);
void device_remove_groups(struct device *dev,
                          const struct attribute_group **groups);

/* devm 版：组登记进设备的 devres，卸载时自动摘（`release_all()` 里排在
 * 中断与内存之前 —— 属性回调用的是驱动自己的数据，必须先断开用户态入口）。 */
int devm_device_add_group(struct device *dev, const struct attribute_group *grp);
int devm_device_add_groups(struct device *dev,
                           const struct attribute_group **groups);
void devm_device_remove_group(struct device *dev,
                              const struct attribute_group *grp);
void devm_device_remove_groups(struct device *dev,
                               const struct attribute_group **groups);

/* 写进调用者的 4 KiB 页（Linux 的 sysfs show 回调该用的写法）。返回写入的
 * 字节数（不含结尾 NUL），超过一页的部分被截断 —— 截断是**可见的**：返回值
 * 恒 < 4096，调用方按返回值算内容长度。 */
int sysfs_emit(char *buf, const char *fmt, ...);
/* 在页内偏移 at 处继续写；at 越界回 0（Linux 用 WARN 报这个编程错误）。 */
int sysfs_emit_at(char *buf, int at, const char *fmt, ...);

/* 属性值比较：忽略 s2 的**一个**行尾 '\n'（`echo 1 > /sys/...` 会带换行）。 */
bool sysfs_streq(const char *s1, const char *s2);

#endif /* _LINUX_SYSFS_H */
