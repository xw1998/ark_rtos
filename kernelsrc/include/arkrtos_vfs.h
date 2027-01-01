/**
* @file arkrtos_vfs.h
* @brief Ark RTOS 的 Linux 风格路径命名空间（基于 ark_vfs）
* @details 内核里原本只有「设备名」这一种名字（arkrtos_dev_open("uart0")）和
*          littlefs 的「卷内路径」这一种路径，两者互不相通。本模块把
*          ark_vfs 挂到内核上，让所有资源都落在同一棵目录树里：
*
*            /            易失便签区（ramfs，掉电即失，适合临时数据）
*            /dev         设备注册表的镜像，/dev/uart0 可直接按路径打开
*            /mnt/<名字>  持久卷（littlefs），由板级/命令显式挂载
*
*          路径语义与 Linux 一致：`//` 合并、`.` 去掉、`..` 按前面的段消化，
*          越过根的 `..` 报错而不是悄悄折回根。挂载点用最长前缀匹配，
*          所以 /mnt/nor 会遮住 / 覆盖的那一段。
*
*          【为什么不让内核到处直接 include ark_vfs.h】
*          ark_vfs 是外部组件、版本独立演进；内核只经本文件这一层门面使用
*          它。将来 ark_vfs 换了 API，改的是这一层，不是 shell、不是 App。
*
*          【与 arkrtos_fs 的关系】
*          arkrtos_fs 是「一个卷 + littlefs」的老门面，仍然可用；本模块把它
*          接成 /mnt 下的一个文件系统，不重写 littlefs、不复制它的缓存。
*          两者的限制也一并继承：arkrtos_fs 同时只允许一个写流，所以 /mnt
*          下的写入同一时刻只能有一路（第二个 open 写会拿到 ARK_E_BUSY）。
*
* @author xw
* @date 2026.09.22
*/
#ifndef ARKRTOS_VFS_H
#define ARKRTOS_VFS_H

#include "arkrtos_types.h"

/* 整个模块由 ARKRTOS_USE_VFS 开关（见 arkrtos_features.h）。关掉后本文件里的
 * 符号仍然存在，但全部返回 ARKRTOS_VFS_ENOSYS——所以调用方不需要跟着写
 * 条件编译，而「这个构建没有 VFS」与「你的路径不存在」也永远不会被混淆。 */

#ifdef __cplusplus
extern "C" {
#endif

/** 路径缓冲长度，含结尾 0。与 ark_vfs 的 ARK_VFS_PATH_MAX 必须一致。
 *  T134：板级头可以定义本宏（QEMU LA64 取 256，MMU 平台资源放开）；
 *  未定义时仍是 64，单片机档不变。 */
#ifndef ARKRTOS_VFS_PATH_MAX
#define ARKRTOS_VFS_PATH_MAX   (64u)
#endif

/**
* @brief 本构建未启用 ARKRTOS_USE_VFS 时，全部门面调用返回此码。
* @note  值与 ark_vfs 的 ARK_E_NOSYS 相同，arkrtos_vfs.c 里有一条静态断言
*        盯着这个等式（开启构建里会检查），所以两个数字不会走偏。
*        用法上和 ARK_E_NOSYS 一样：这是「本构建没这个功能」，不是
*        「你写的路径不存在」，报告时不要混为一谈。
*/
#define ARKRTOS_VFS_ENOSYS     (-12)

/**
* @brief 参数不合法（路径指针/长度/缓冲越出调用者自己的 RAM，或标志组合
*        本身矛盾）。值与 ark_vfs 的 ARK_E_INVAL 相同。
* @note  内核侧的参数校验失败必须回这个码，不能回 -1：-1 是 ARK_E_NOENT，
*        回 -1 会让 App 把「你的路径太长」读成「文件不存在」——那正是
*        「看似权威的错答案」。所以 11..18 各分支的校验失败一律用它。
*/
#define ARKRTOS_VFS_EINVAL     (-2)

/* 门面自身的少数几个 -1 返回（历史遗留）。注意本文件上面两个码是门面契约
 * （ENOSYS / EINVAL），这三个名字只描述门面自己的失败，**值不得单独修改**
 * ——把 -1 改成 -2 会让调用方把「没初始化」读成「路径非法」。 */
#define ARKRTOS_VFS_ERR_DISABLED (-1)   /* ARKRTOS_USE_VFS=0：本构建没有 VFS */
#define ARKRTOS_VFS_ERR_PARAM    (-1)   /* 输出缓冲/源指针为空，或拷贝放不下 */
#define ARKRTOS_VFS_ERR_STATE    (-1)   /* 参数为空 或 VFS 尚未初始化 */
#define ARKRTOS_VFS_ERR_RANGE    (-1)   /* 挂载点下标越界 */

/**
* @brief 挂载点的一行信息，用于 shell 的 mount 命令
* @note  fs/source 两个指针指向只读常量，调用者不得释放或改写。
*/
typedef struct
{
    char        target[ARKRTOS_VFS_PATH_MAX];   /**< 规范化后的挂载点，如 "/dev" */
    const char *fs;                           /**< 文件系统名，如 "devfs"     */
    const char *source;                       /**< 来源名，如 "nor0"，可为 NULL */
    uint8       ro;                           /**< 1=只读                    */
} arkrtos_vfs_mount_info_t;

/** @brief 一个目录项／一个节点的元数据，字段含义与 POSIX struct stat 对齐。
* @note  uid/gid 是数字。这里没有用户数据库，所以不去把 0 翻译成 "root"——
*        那会是一个看着权威、却查无此人的答案。mtime 为 0 表示该文件系统
*        不存时间，不是「1970-01-01」。
*/
typedef struct
{
    uint32 mode;    /**< ARKRTOS_VFS_S_IF* 类型位 | ARKRTOS_VFS_S_I* 权限位 */
    uint32 size;    /**< 字节数；目录为 0                              */
    uint32 mtime;   /**< 秒；0 = 不存时间                              */
    uint32 uid;
    uint32 gid;
} arkrtos_vfs_stat_t;

/** @brief 目录列举回调，返回 0 继续、-1 停止 */
typedef int (*arkrtos_vfs_list_cb_t)(const char *name,
                                   const arkrtos_vfs_stat_t *st, void *arg);

/**
* @brief 启用 VFS：装钩子、挂 / 与 /dev。
* @return 0=成功；负值为 ark_vfs 错误码（见 arkrtos_vfs_error_name）
* @note  幂等：重复调用不会重复挂载。卷（/mnt/...）不在这里挂——哪块设备
*        上放着文件系统是板级知识，内核不该猜。
*/
int32 arkrtos_vfs_init(void);

/** @brief 1=arkrtos_vfs_init() 已经成功过 */
uint8 arkrtos_vfs_ready(void);

/**
* @brief 把一块设备窗口作为持久卷挂到 target，并同时挂上 littlefs。
* @param dev    已注册的块设备名，如 "nor0"
* @param offset 卷在设备内的起始字节
* @param size   卷长度，0=到设备末尾
* @param target 挂载点，如 "/mnt/nor"
* @return 0=成功；ARK_E_INVAL 参数/窗口非法；ARK_E_NOENT 设备不存在；
*         ARK_E_IO 设备起不来；ARK_E_EXIST 该点已挂或已有卷占用；
*         ARK_E_NOSYS 本构建未启用文件系统或 littlefs 桥（见 arkrtos_features.h）
* @note  必须先 arkrtos_vfs_init()。卷格式不对（未 format）会返回 ARK_E_IO：
*        挂载不格式化，这是有意的——格式化是破坏性动作，得有人明确下令。
*/
int32 arkrtos_vfs_mount_volume(const char *dev, uint32 offset, uint32 size,
                             const char *target);

/**
* @brief 把一块设备窗口作为 FAT（12/16/32）卷挂到 target。
* @param dev    已注册的块设备名
* @param offset 卷在设备内的起始字节
* @param size   卷长度，0=到设备末尾
* @param target 挂载点，如 "/mnt/fat"
* @return 0=成功；ARK_E_INVAL 参数/窗口非法；ARK_E_NOENT 设备不存在；
*         ARK_E_IO 设备起不来或卷不是 FAT；ARK_E_EXIST 该点已挂或已有 FAT 卷占用；
*         ARK_E_BUSY 后端被占用；ARK_E_NOSYS 本构建未启用 VFS
* @note  必须先 arkrtos_vfs_init()。FAT 只有一个静态卷状态，同一时刻只挂一卷；
*        挂载不格式化：未格式化的窗口返回 ARK_E_IO（或 ARK_E_INVAL）。
*        该文件系统的 chmod/chown/utimes 无回调，返回 ARK_E_NOSYS。
*/
int32 arkrtos_vfs_mount_fat(const char *dev, uint32 offset, uint32 size,
                          const char *target);

/**
* @brief 把一块设备窗口作为只读 ext2 卷挂到 target。
* @return 同 arkrtos_vfs_mount_fat()；任何写/创建/删除返回 ARK_E_ROFS。
* @note  ext2 只读且只有一个静态卷状态；同样要求先 arkrtos_vfs_init()。
*/
int32 arkrtos_vfs_mount_ext2(const char *dev, uint32 offset, uint32 size,
                           const char *target);

/**
* @brief 把一块设备窗口格式化成 FAT 卷（破坏性；不留下挂载）。
* @param dev                  已注册的块设备名
* @param offset               卷窗口起始字节
* @param size                 卷窗口长度（0=到设备末尾），至少 64 个 512 B 扇区
* @param fat_type             0=按容量自动选，12/16/32=指定类型
* @param sectors_per_cluster  1/2/4/.../128，0 当作 1
* @return 0=成功；ARK_E_INVAL 参数/几何非法；ARK_E_NOENT 设备不存在；
*         ARK_E_IO 写入被后端拒绝；ARK_E_BUSY 已有 FAT 卷在挂载；
*         ARK_E_NOSYS 本构建未启用 VFS
*/
int32 arkrtos_vfs_format_fat(const char *dev, uint32 offset, uint32 size,
                           uint8 fat_type, uint8 sectors_per_cluster);

/** @brief 卸载 target 处的挂载点，并在它是持久卷时同步卸载 littlefs */
int32 arkrtos_vfs_umount(const char *target);

/**
* @brief 取第 idx 个挂载点信息。
* @return 0=成功，-1=越界
*/
int32 arkrtos_vfs_mount_info(uint32 idx, arkrtos_vfs_mount_info_t *out);

/** @brief 挂载点数量 */
int32 arkrtos_vfs_mount_count(void);

/** @brief 读整个文件；*out_len 收实际长度（可为 NULL）
 * @note  缓冲区必须装得下整个文件，否则报错而不是给你一半——
 *        要看大小不确定的文件（如 shell 的 cat）用下面三个流式入口。 */
int32 arkrtos_vfs_read_file(const char *path, uint8 *buf, uint32 max,
                          uint32 *out_len);

/**
* @brief 从指定偏移读一段字节（一次性开、读、关，不把句柄交给调用方）。
* @param path 路径；buf 目标缓冲；len 想读的字节数；off 文件内起始偏移
* @param out_len 收实际读到的字节数（== len 表示读满；< len 表示到文件尾）
* @return 0=成功（含「文件短于 off+len」这种正常情况）；负值为 ark_vfs 错误码
* @note  为什么需要它、而不是让调用方 open+seek+read：装载路径（mini）读的是
*        「镜像头 / 重定位表 / 负载分块」三段定长片段，用 read_file 读整个文件
*        会把一份大镜像整份塞进 RAM；自己拼 open+seek+read 又要在三个地方各自
*        记一遍「lseek 的返回值不能当新偏移用」（ramfs 回新偏移、littlefs 桥回 0）。
*        门面只回「读到多少字节」，短读是读数而不是错误。
* @note  线程/中断约束与 open_read 相同：同一时刻只能有一个读者拿着这份文件缓存，
*        调用方负责串行化（mini 在调度器锁内调用）。
*/
int32 arkrtos_vfs_read_at(const char *path, uint8 *buf, uint32 len, uint32 off,
                        uint32 *out_len);

/**
* @brief 取一个文件的字节数（等价于 stat 里的 size 字段）。
* @param path 路径；out_size 收字节数（失败时置 0）
* @return 0=成功；负值为 ark_vfs 错误码
* @note  为什么单独一个门面：装载器要判断「文件末尾 32 字节之外还有没有内容」，
*        需要文件总长，而 open+seek(END) 的返回值各后端约定不同（ramfs 回新
*        偏移、littlefs 桥回 0），拿它当长度会静默偏掉。这里只回 size，一个数。
*/
int32 arkrtos_vfs_size(const char *path, uint32 *out_size);

/**
* @brief 按路径只读打开一个文件。
* @return >=0 文件句柄；负值为 ark_vfs 错误码
* @note  只放出只读打开这一种：写清一色走 arkrtos_vfs_write_file()，
*        多一个半成品标志集只会让人以为那几种组合都试过了。
*        句柄用 arkrtos_vfs_close() 归还，不要跨挂载卸载一直拿着。
*/
int32 arkrtos_vfs_open_read(const char *path);

/**
* @brief 从当前偏移读取。
* @return >0 实际读到的字节数；0 文件尾；负值为 ark_vfs 错误码
*/
int32 arkrtos_vfs_read(int32 fd, uint8 *buf, uint32 len);

/** @brief 归还句柄；负值为 ark_vfs 错误码 */
int32 arkrtos_vfs_close(int32 fd);

/** @brief 写整个文件（创建或截断）
 * @return 0=成功；负值为 ark_vfs 错误码。**成功时不返回字节数**：
 *         实现走 ark_vfs_write_all()，它的返回值是 ARK_VFS_OK(0)，
 *         不是长度；拿 rc 跟 len 比会把写成功的文件判成失败。
 *         容量不够这类短写由底层返回负码，不会给你“写了一半=成功”。 */
int32 arkrtos_vfs_write_file(const char *path, const uint8 *buf, uint32 len);

/**
* @brief 按偏移写一段字节（无句柄，一次性解析路径、写、返回）。
* @param path 路径；buf 源缓冲；len 要写的字节数；off 文件内起始偏移
* @param out_len 收实际写入的字节数（短写时 < len，可为 NULL）
* @return 0=成功；负值为 ark_vfs 错误码（ARK_E_NOENT 文件不存在、
*         ARK_E_ISDIR、ARK_E_ROFS 只读挂载、ARK_E_NOSPC 装不下）
* @note  为什么需要它：littlefs 桥的写句柄打开即截断且只能顺序写，
*        不能拿它承担 pwrite 这类随机写；门面直接走 ark_vfs_write_at()，
*        对实现 write_at 回调的后端不截断、跨 EOF 补零、单次调用即提交。
*        文件必须已经存在（与 POSIX pwrite 一致，不在这里创建）。
*/
int32 arkrtos_vfs_write_at(const char *path, const uint8 *buf, uint32 len,
                         uint32 off, uint32 *out_len);

/** @brief 删除一个文件 */
int32 arkrtos_vfs_remove(const char *path);

/**
* @brief 改访问权限位（只用 mode 的 ARKRTOS_VFS_S_PERM 部分）。
* @return 0=成功；负值为 ark_vfs 错误码。文件系统没有 chmod 回调时回
*         ARK_E_NOSYS（-12）——「这个卷不支持」而不是「改好了」。
*/
int32 arkrtos_vfs_chmod(const char *path, uint32 mode);

/**
* @brief 改属主（数字 uid/gid，这里没有用户数据库）。
* @return 0=成功；负值为 ark_vfs 错误码。文件系统没有 chown 回调时，
*         uid/gid 为 0 或 -1 按单身份内核作 no-op 成功，其它属主回
*         ARK_E_PERM（-17）；有回调的后端照旧交给回调。
*/
int32 arkrtos_vfs_chown(const char *path, uint32 uid, uint32 gid);

/** @brief 列一层目录 */
int32 arkrtos_vfs_list(const char *dir, arkrtos_vfs_list_cb_t cb, void *arg);

/**
* @brief 把 ark_vfs 错误码翻成短符号名，用于报告。
* @note  报告里必须同时打印数字：符号只是附加说明，不能代替设备/文件系统
*        自己给出的原因。
*/
const char *arkrtos_vfs_error_name(int32 rc);

/* ============================================================
 * App 面：带句柄的流式打开（POSIX 的 open / read / write / close）
 *
 * 上面那组是「内核自己用」的入口：要么一次吞掉整个文件，要么拿一个裸的
 * ark_vfs fd。POSIX 程序要的是 open → read/write × N → close，句柄必须在
 * 调用之间活着。
 *
 * 句柄号不直接放 ark_vfs 的 fd 号，而是内核自己发的 token：
 *   1) 归属：token 只对打开它的任务有效，别的任务猜到号码也只会拿到 BADF；
 *   2) 回收：任务退出/崩溃时按任务号把它的句柄全部关掉——ark_vfs 的 fd 表
 *      全机器只有 ARK_VFS_MAX_FDS 张，被一个死掉的 App 占着就是别人打不开
 *      文件。
 * 这两件事是这张表存在的全部理由，所以句柄一律经 arkrtos_vfs_app_* 使用，
 * 不要拿它去调上面那些裸 fd 的入口。
 * ============================================================ */

/** @brief open 标志。数值是 Ark RTOS 自己的，arkrtos_vfs.c 里逐位映射到
 *         ark_vfs 的 ARK_O_*——App 不 include ark_vfs 的头，所以上游的值
 *         不能当 ABI 用。 */
#define ARKRTOS_VFS_O_RDONLY     (0x0000u)
#define ARKRTOS_VFS_O_WRONLY     (0x0001u)
#define ARKRTOS_VFS_O_RDWR       (0x0002u)
#define ARKRTOS_VFS_O_ACCMODE    (0x0003u)
#define ARKRTOS_VFS_O_CREAT      (0x0004u)
#define ARKRTOS_VFS_O_TRUNC      (0x0008u)
#define ARKRTOS_VFS_O_APPEND     (0x0010u)
#define ARKRTOS_VFS_O_DIRECTORY  (0x0020u)

/** @brief stat 的文件类型位，与 POSIX 的 S_IFMT 同形，映射到 ARK_S_IF*。 */
#define ARKRTOS_VFS_S_IFIFO      (0x1000u)
#define ARKRTOS_VFS_S_IFCHR      (0x2000u)
#define ARKRTOS_VFS_S_IFDIR      (0x4000u)
#define ARKRTOS_VFS_S_IFBLK      (0x6000u)
#define ARKRTOS_VFS_S_IFREG      (0x8000u)
#define ARKRTOS_VFS_S_IFLNK      (0xA000u)
#define ARKRTOS_VFS_S_IFSOCK     (0xC000u)
#define ARKRTOS_VFS_S_IFMT       (0xF000u)

/** @brief 权限位，布局与 POSIX 的 rwx 三元组一致，数值与 ark_vfs 的
 *         ARK_S_I* 相同（arkrtos_vfs.c 里有静态断言盯着这个等式）。
 *         类型位在 ARKRTOS_VFS_S_PERM 之上，两者可分别用 S_IFMT / S_PERM
 *         取出。设备节点（/dev 下）按惯例是 0666，普通文件 0644、目录 0755。 */
#define ARKRTOS_VFS_S_IRUSR      (0x0100u)
#define ARKRTOS_VFS_S_IWUSR      (0x0080u)
#define ARKRTOS_VFS_S_IXUSR      (0x0040u)
#define ARKRTOS_VFS_S_IRGRP      (0x0020u)
#define ARKRTOS_VFS_S_IWGRP      (0x0010u)
#define ARKRTOS_VFS_S_IXGRP      (0x0008u)
#define ARKRTOS_VFS_S_IROTH      (0x0004u)
#define ARKRTOS_VFS_S_IWOTH      (0x0002u)
#define ARKRTOS_VFS_S_IXOTH      (0x0001u)
#define ARKRTOS_VFS_S_IRWXU      (0x01C0u)
#define ARKRTOS_VFS_S_IRWXG      (0x0038u)
#define ARKRTOS_VFS_S_IRWXO      (0x0007u)
#define ARKRTOS_VFS_S_PERM       (0x0FFFu)

/** @brief seek 起点，与 POSIX 的 SEEK_* 同值 */
#define ARKRTOS_VFS_SEEK_SET     (0u)
#define ARKRTOS_VFS_SEEK_CUR     (1u)
#define ARKRTOS_VFS_SEEK_END     (2u)

/** @brief 句柄号的高位标志：句柄 = 标志 | (序号 << 8) | 槽号。
 *         序号 1..255（0 留给「从没用过」），槽号 < 256；槽被回收后重新
 *         发出去时序号加一，所以旧号码在新持有者那里一律 BADF。
 *         与设备句柄的 ARKRTOS_DEV_HANDLE_FLAG 不同值，两者不会互相误认。 */
#define ARKRTOS_VFS_HANDLE_FLAG  (0x01300000)

/** @brief 同时打开的 VFS 句柄数。注意底层 ark_vfs 的 fd 表全机器只有
 *         ARK_VFS_MAX_FDS 张，与内核自身（shell 的 cat/ls 等）共用，
 *         所以打满时 open 回 ARK_E_FULL(-3) 而不是静默成功。 */
#define ARKRTOS_VFS_HANDLE_MAX   (8u)

/**
* @brief 按路径打开一个文件或目录。
* @param path  命名空间路径，绝对路径（"/mnt/nor/a.txt"、"/dev/uart0"、"/tmp"）
* @param flags ARKRTOS_VFS_O_* 的组合
* @return 0 以上是句柄；负值为 ark_vfs 错误码
* @note  带 ARKRTOS_VFS_O_DIRECTORY 时打开的是目录（用于 readdir）。
*        目录只能只读打开。
*/
int32 arkrtos_vfs_app_open(const char *path, uint32 flags);

/** @brief 从当前偏移读。返回值 = 读到的字节数，0 = 文件尾，负值 = 错误 */
int32 arkrtos_vfs_app_read(int32 handle, uint8 *buf, uint32 len);

/** @brief 从当前偏移写。返回值 = 写入的字节数，负值 = 错误 */
int32 arkrtos_vfs_app_write(int32 handle, const uint8 *buf, uint32 len);

/**
* @brief 移动读写偏移。whence 用 ARKRTOS_VFS_SEEK_*。
* @return 新的绝对偏移（>= 0）；负值为错误码，且失败时偏移不动。
* @note  返回的是内核自己记账的位置，不是下层文件系统的返回值——
*        ramfs 与 littlefs 桥对 seek 的返回约定不一样（前者回新偏移、
*        后者回 0），直接用下层的会让 lseek 在某个卷上静默回错值。
*        允许 seek 越过文件尾（POSIX 语义）；能不能写在那里由下层决定。
*        越界或非法的移动由下层拒绝，此时位置保持不变。
*/
int32 arkrtos_vfs_app_seek(int32 handle, int32 off, uint32 whence);

/**
* @brief 取目录里的下一条。
* @param name  输出名字的缓冲区（不含路径，只一层）
* @param mode  收文件类型位（可 NULL）
* @param size  收文件大小（可 NULL）
* @return 0 = 取到一条；1 = 目录已列完（不是错误，POSIX 的 readdir 在这里回 NULL）；
*         负值 = 错误
*/
int32 arkrtos_vfs_app_readdir(int32 handle, char *name, uint32 cap,
                           uint32 *mode, uint32 *size);

/** @brief 归还句柄。目录句柄与文件句柄走同一个入口 */
int32 arkrtos_vfs_app_close(int32 handle);

/** @brief 按路径取类型与大小（不打开）。mode 收 ARKRTOS_VFS_S_IF* 类型位
 *         **加上** S_I* 权限位——chmod 之后 stat 必须看得见，只回类型位
 *         会让 `ls -l` 把每个文件都印成 `----------`。
 * @note  只要大小和类型的老调用方可以继续用它，按位与 S_IFMT 即可。 */
int32 arkrtos_vfs_app_stat(const char *path, uint32 *size, uint32 *mode);

/** @brief 文件系统几何（statfs/fstatfs 用）。
 * @note  bfree 恒为 0：本层没有卷级空闲块会计，如实报 0 而不是编一个
 *        「空闲=总量」。blocks 由挂载后端容量按 bsize 归一得到，后端没有
 *        容量（be==NULL）时为 0。type 由文件系统名映射。 */
typedef struct
{
    uint32 bsize;       /**< 块大小            */
    uint32 blocks;      /**< 卷内块总数        */
    uint32 bfree;       /**< 空闲块数（恒 0）  */
    uint32 namelen;     /**< 文件名最大长度    */
    uint32 type;        /**< 文件系统 magic    */
} arkrtos_vfs_space_t;

/** @brief 取 @p path 所在挂载的文件系统几何。
 * @return 0=成功；负值为 ark_vfs 错误码（路径不在任何挂载之下为 -ENOENT）。 */
int32 arkrtos_vfs_app_statfs(const char *path, arkrtos_vfs_space_t *out);

/**
* @brief 一个路径的完整元数据，字段与 POSIX stat 对齐（缺 atime/ctime）。
* @note  mtime 的口径是「开机以来的秒数」，不是墙钟：本机没有 RTC 也没有
*        epoch，能排序两次改动，说不出它们发生在什么时候。0 表示「这个
*        文件系统不存时间」，不是「1970-01-01」。
*        ino 是核心按路径算出的 inode 身份（与 linux_abi 的 st_ino 同值）：
*        同一 inode 的硬链接报同一个数；符号链接自己的 lstat 报自己的数。
*/
typedef struct
{
    uint32 mode;    /**< ARKRTOS_VFS_S_IF* 类型位 | S_I* 权限位 */
    uint32 size;    /**< 字节数；目录为 0                        */
    uint32 uid;     /**< 数字属主                               */
    uint32 gid;     /**< 数字属组                               */
    uint32 mtime;   /**< 秒；0 = 不存时间                        */
    unsigned long long ino; /**< inode 身份；0 = 无路径身份（匿名对象） */
    uint32 rdev;    /**< 设备号（IFCHR/IFBLK 有意义，其余 0）   */
    uint32 nlink;   /**< 硬链接数（目录至少 2）                 */
} arkrtos_vfs_app_meta_t;

/**
* @brief 按路径取完整元数据（不打开），末级符号链接会被跟随。
* @return 0=成功；ARK_E_INVAL 参数非法或 VFS 未初始化；ARK_E_NOENT 不存在；
*         其余为下层错误码
* @note  与 app_stat 是同一份数据的两种宽度：那个只要大小/类型，这个连
*        权限位、属主、时间、inode、硬链接数一起给。实现上 app_stat 就是
*        它的薄封装。
*/
int32 arkrtos_vfs_app_stat_meta(const char *path, arkrtos_vfs_app_meta_t *out);

/**
* @brief 同 app_stat_meta，但**不跟随**末级符号链接（lstat 语义）。
* @note  对符号链接本身，mode 报 ARKRTOS_VFS_S_IFLNK，size 是链接文本长度；
*        硬链接别名仍报共享 inode 的元数据（硬链接是同一个 inode）。
*/
int32 arkrtos_vfs_app_lstat_meta(const char *path, arkrtos_vfs_app_meta_t *out);

/**
* @brief 取一个路径条目的 inode 号（lstat 语义，不跟随末级符号链接）。
* @param out_ino 输出；失败时置 0
* @return 0=成功；负值为 ark_vfs 错误码
* @note  getdents64 的 d_ino 用它：同一 inode 的硬链接 d_ino 相同，符号链接
*        报链接自己的 inode。
*/
int32 arkrtos_vfs_app_ino_of(const char *path, unsigned long long *out_ino);

/**
* @brief 读一个符号链接的文本（readlink 的内核侧）。
* @param buf    输出缓冲（不加结尾 0，与 readlink(2) 同义）
* @param cap    缓冲长度
* @param out_len 收链接文本的完整长度（可 NULL）；截断时它仍报全长
* @return 0=成功；ARK_E_INVAL 不是符号链接或参数非法；ARK_E_NOENT 不存在；
*         其余为下层错误码
*/
int32 arkrtos_vfs_app_readlink(const char *path, char *buf, uint32 cap,
                             uint32 *out_len);

/**
* @brief 建一个符号链接（symlink 的内核侧）。
* @param target   链接文本（原样保存，不要求存在）
* @param linkpath 新链接的路径
* @return 0=成功；ARK_E_EXIST 名字已占用（含悬空链接）；ARK_E_NOENT 父目录
*         不存在；ARK_E_NOTDIR 父路径不是目录；ARK_E_ROFS；ARK_E_FULL 表满；
*         ARK_E_NOSYS 本构建裁掉了特殊节点
*/
int32 arkrtos_vfs_app_symlink(const char *target, const char *linkpath);

/**
* @brief 建一个硬链接（link 的内核侧）。
* @param old_path 已有文件
* @param new_path 新名字
* @param follow   非 0 时跟随 old_path 的末级符号链接（linkat 的
*                 AT_SYMLINK_FOLLOW），0 时链接符号链接本身
* @return 0=成功；ARK_E_XDEV 跨挂载点；ARK_E_PERM 源是目录；ARK_E_EXIST
*         新名字已占用；其余为下层错误码
*/
int32 arkrtos_vfs_app_link(const char *old_path, const char *new_path, uint32 follow);

/**
* @brief 建一个特殊节点（mknod 的内核侧）：FIFO、字符设备或块设备。
* @param mode 类型位（IFIFO/IFCHR/IFBLK）+ 权限位
* @param rdev 设备号（仅 IFCHR/IFBLK 有意义）
* @return 0=成功；ARK_E_INVAL 类型位不是这三种；ARK_E_EXIST；ARK_E_NOENT；
*         ARK_E_ROFS；ARK_E_FULL；ARK_E_NOSYS 本构建裁掉了特殊节点
* @note  核心只保存节点元数据；真正打开/读写设备或 FIFO 是 port 层的事。
*/
int32 arkrtos_vfs_app_mknod(const char *path, uint32 mode, uint32 rdev);

/**
* @brief 改一个路径的访问权限位（POSIX chmod 的内核侧）。
* @param mode 只用 ARKRTOS_VFS_S_PERM 那 12 位，类型位由文件系统自己给
* @return 0=成功；ARK_E_NOENT 不存在；ARK_E_ROFS 只读挂载；
*         ARK_E_NOSYS 该文件系统不存权限位（littlefs、devfs、procfs）
* @note  不做权限检查：VFS 没有「当前用户」，所以谁调谁就是 root。
*        这一点写在已知限制里，不假装有属主语义。
*/
int32 arkrtos_vfs_app_chmod(const char *path, uint32 mode);

/**
* @brief 改一个路径的属主（数字 uid/gid）。
* @return 0=成功；ARK_E_NOENT；ARK_E_ROFS；ARK_E_NOSYS 该文件系统不存属主；
*         ARK_E_INVAL 数值超出该文件系统能存的宽度（ramfs 只存 1 字节）
*/
int32 arkrtos_vfs_app_chown(const char *path, uint32 uid, uint32 gid);

/**
* @brief 同 app_chown，但不跟随末级符号链接（lchown 语义）。
* @note  对符号链接本身生效；对普通文件/硬链接别名与 app_chown 等价。
*/
int32 arkrtos_vfs_app_lchown(const char *path, uint32 uid, uint32 gid);

/**
* @brief 改一个路径的修改时间（POSIX utimensat 的内核侧）。
* @param mtime_sec 秒；调用方给的时钟域原样存下（ABI 层用开机秒数）
* @return 0=成功；ARK_E_NOENT；ARK_E_ROFS；ARK_E_NOSYS 该文件系统不存时间
* @note  只有 mtime：VFS 没有 atime/ctime，硬造两个永远同步变化的列只会让
*        stat 看起来更丰富而不更可信。
*/
int32 arkrtos_vfs_app_utimes(const char *path, uint32 mtime_sec);

/**
* @brief 同 app_utimes，但不跟随末级符号链接（lutimes 语义）。
* @note  对符号链接本身生效；对普通文件/硬链接别名与 app_utimes 等价。
*/
int32 arkrtos_vfs_app_lutimes(const char *path, uint32 mtime_sec);

/** @brief 删除一个文件（目录不可用这个入口删） */
int32 arkrtos_vfs_app_unlink(const char *path);

/**
* @brief 创建一个命名 socket 节点（AF_UNIX 的 bind 落盘点）。
* @param path 归一化前也可，交由 ark_vfs 归一化
* @return 0=成功；ARK_E_EXIST 已被文件/目录/socket 占用；
*         ARK_E_NOENT 父目录不存在；ARK_E_NOTDIR 父路径不是目录；
*         ARK_E_ROFS 只读挂载；ARK_E_FULL socket 表已满；
*         编译裁掉 socket 节点时返回 ARKRTOS_VFS_ENOSYS
* @note  节点由 ark_vfs 核心自己保存，所有挂载点通用；stat/readdir 报
*        ARKRTOS_VFS_S_IFSOCK，open 报 ARK_E_NXIO。
*/
int32 arkrtos_vfs_app_sock_bind(const char *path);

/**
* @brief 删除一个命名 socket 节点（AF_UNIX 的 unlink 落盘点）。
* @return 0=成功；ARK_E_NOENT 该路径没有 socket 节点；ARK_E_ROFS；
*         编译裁掉时返回 ARKRTOS_VFS_ENOSYS
*/
int32 arkrtos_vfs_app_sock_release(const char *path);

/**
* @brief 在命名空间里建一个目录（只一层，父目录必须已存在）
* @return 0=成功；负值为 ark_vfs 错误码
*/
int32 arkrtos_vfs_app_mkdir(const char *path);

/**
* @brief 删除一个空目录（非空时报 ARK_E_NOTEMPTY）
* @note  不能删文件：那是 arkrtos_vfs_app_unlink 的事。
*/
int32 arkrtos_vfs_app_rmdir(const char *path);

/**
* @brief 重命名/移动（同一挂载点内）
* @return 跨挂载点的重命名会被拒绝（ARK_E_NOSYS），不会悄悄做成一次拷贝
*/
int32 arkrtos_vfs_app_rename(const char *old_path, const char *new_path);

/**
* @brief 改一个已打开文件的长度（POSIX 的 ftruncate）。
* @param size 新长度；变小丢尾部，变大用 0 填充
* @return 0=成功；ARK_E_ISDIR / ARK_E_ROFS / ARK_E_NOSPC / ARK_E_NOSYS
*         或下层错误码
* @note  只改长度，不删条目：长度 0 的文件还在。日志、环形缓冲这类
*        「用过就清空」的用法靠它，不必 unlink 再 create。
*        偏移不动（POSIX）：落在新长度之外不算错，下一次读就是文件尾。
*        写流打开着的文件不支持（那个驱动一边顺写一边改长度会产出
*        半真半假的状态），会报 ARK_E_NOSYS 而不是近似一个答案。
*/
int32 arkrtos_vfs_app_truncate(int32 handle, uint32 size);

/**
* @brief 按路径改长度（POSIX 的 truncate）。
* @return 0=成功；名字不存在时 ARK_E_NOENT（**绝不**顺手建一个空文件）；
*         目录 ARK_E_ISDIR；只读挂载 ARK_E_ROFS；文件系统不支持 ARK_E_NOSYS
*/
int32 arkrtos_vfs_app_truncate_path(const char *path, uint32 size);

/**
* @brief 问这个路径所在的挂载点是否可写（只读挂载 -> ARK_E_ROFS）。
* @return 0=可写；ARK_E_ROFS 只读挂载；ARK_E_NOENT 没有挂载点覆盖该路径；
*         其余为 ark_vfs 错误码
* @note  只看挂载标志，不看文件是否存在（调用方自己 stat）。ABI 层的
*        open 写意图与 access(W_OK) 用它把「只读卷」与「文件不存在」分开报。
*/
int32 arkrtos_vfs_app_writable(const char *path);

/**
* @brief 关掉 task_id 名下全部句柄。任务退出/崩溃路径调用。
* @note  必须在任务还被标记为有效时调用（表里靠任务号比对），且对没有
*        句柄的任务是无副作用的空操作。
*/
void arkrtos_vfs_app_task_exit(uint32 task_id);

#ifdef __cplusplus
}
#endif

#endif /* ARKRTOS_VFS_H */
