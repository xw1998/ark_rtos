/**
* @file linux/debugfs.h
* @brief Linux 驱动 shim：debugfs 调试项登记与读写派发（自研）
* @details debugfs 是内核里**给调试用**的那棵树的接口：驱动把内部计数、开关、
*          状态挂进去，用户态 `cat` / `echo` 改它。它比 sysfs 宽松（没有
*          "一个文件一个值"的稳定 ABI 约束），所以驱动侧最常见的写法就是
*          `debugfs_create_u32("count", 0644, dir, &drv->count)` 这一族。
*
*          本层没有文件系统，也没有 `struct file_operations`（驱动要自己实现
*          一个 `seq_file` 才能挂自定义文件，那已经不是"最常用的一小撮"），
*          所以只做**登记 + 按名读写派发**这一半：
*
*            - 全局定长表（8 格），`parent == NULL` 是根；名字是完整路径
*              （`dir/name`），父必须已经是一个目录，否则 `-ENOTDIR`；
*            - 名字上限 47 字节（含层级分隔符）；装不下 **NULL + 计数**，不截断
*              （截断会让两个调试项撞成一个，比失败危险）；
*            - `debugfs_create_u8/u16/u32/u64` 十进制、`debugfs_create_x8/x16/
*              x32/x64` 按各自位宽补零的十六进制、`debugfs_create_bool` 读
*              `Y\n`/`N\n`、写吃 `y/Y/1/n/N/0`；
*            - 一次写不了半个值：解析失败 `-EINVAL` 且**原值不动**；
*            - `debugfs_remove()` 递归摘掉以该名字为前缀的所有项（Linux 的
*              `debugfs_remove()` 就是递归的），`debugfs_remove_recursive()`
*              同义且容忍 NULL；
*            - 读目录 `-EISDIR`、写目录 `-EISDIR`、名字不存在 `-ENOENT`，
*              与 Linux 的 errno 语义一致；
*            - 失败计数留在 `arkrtos_ldrv_debugfs_stats()` 里（重名、表满、名字
*              超长、父不是目录、外来源指针），门禁按这些读数对账。
*
*          **明确不做**：`/sys/kernel/debug` 文件系统本身、`debugfs_create_file`
*          （自定义 `file_operations`/`seq_file`）、`debugfs_create_blob`、
*          `debugfs_create_regset32`、`debugfs_create_devm_seqfile`、
*          `debugfs_create_str`、`debugfs_lookup`。
*/
#ifndef _LINUX_DEBUGFS_H
#define _LINUX_DEBUGFS_H

#include <linux/types.h>

struct dentry;
struct device;

/* 表深与名字上限。名字是完整路径（含 `父/`），所以 47 字节要同时装下层级。 */
#define ARK_DEBUGFS_MAX      24
#define ARK_DEBUGFS_NAME_MAX 48

/* 不透明句柄：驱动只持有指针、判 NULL，不解引用（与 Linux 的 dentry 同情）。
 * 实际布局在 arkrtos_ldrv.c 里，值是 `struct ldrv_debugfs_entry *`。 */
struct dentry;

/* 目录：`parent == NULL` 建在根上。失败回 NULL（Linux 也回 NULL/错误指针，
 * 驱动侧本来就是 `if (!d)`）。 */
struct dentry *debugfs_create_dir(const char *name, struct dentry *parent);

/* 值文件：`value` 指向驱动自己的变量（本层只存指针，不复制）。 */
struct dentry *debugfs_create_u8 (const char *name, u16 mode,
                                  struct dentry *parent, u8  *value);
struct dentry *debugfs_create_u16(const char *name, u16 mode,
                                  struct dentry *parent, u16 *value);
struct dentry *debugfs_create_u32(const char *name, u16 mode,
                                  struct dentry *parent, u32 *value);
struct dentry *debugfs_create_u64(const char *name, u16 mode,
                                  struct dentry *parent, u64 *value);
struct dentry *debugfs_create_x8 (const char *name, u16 mode,
                                  struct dentry *parent, u8  *value);
struct dentry *debugfs_create_x16(const char *name, u16 mode,
                                  struct dentry *parent, u16 *value);
struct dentry *debugfs_create_x32(const char *name, u16 mode,
                                  struct dentry *parent, u32 *value);
struct dentry *debugfs_create_x64(const char *name, u16 mode,
                                  struct dentry *parent, u64 *value);
/* Linux 的布尔读 `Y\n`/`N\n`，写吃 `y/Y/1/n/N/0`。 */
struct dentry *debugfs_create_bool(const char *name, u16 mode,
                                   struct dentry *parent, bool *value);

/* 摘除。目录会连带子项（Linux 的 debugfs_remove 就是递归的）。NULL 容忍。 */
void debugfs_remove(struct dentry *dentry);
void debugfs_remove_recursive(struct dentry *dentry);

#endif /* _LINUX_DEBUGFS_H */
