/**
* @file arkrtos_fs.c
* @brief littlefs port + Ark RTOS file system facade - see arkrtos_fs.h
* @details Structure of this file:
*            1) the three board callbacks littlefs needs (read/prog/erase),
*               each one a translation from "block + offset" into a call on a
*               registered arkrtos_blk device;
*            2) mount/unmount/format, which build the lfs_config from the
*               device's own numbers instead of hard-coded constants;
*            3) the thin file API used by the shell.
*
*          There is no caching layer of our own anywhere: littlefs already
*          caches, and a second cache would only add a way for the two to
*          disagree. One erase unit = one littlefs block, so a "block erase"
*          is exactly one device erase.
*
* @author xw
* @date 2026.09.21
*/

#include <stdint.h>   /* uintptr_t: see cfg->context below */

#include "arkrtos_fs.h"
#if (ARKRTOS_USE_AUDIT_LOG == 1)
#include "arkrtos_audit_log.h"
#endif
#include "arkrtos_blk.h"
#include "arkrtos_hal.h"           /* ARKRTOS_ENTER_CRITICAL / arkrtos_port_cpu_id */
#include "arkrtos_task.h"          /* arkrtos_kernel_get_time(): 写路径盖 mtime */
#include "arkrtos_smp_symmetric.h" /* ARKRTOS_SMP_KERNEL_LOCK：内核门面串行化 */
#include "arkrtos_layout.h"    /* 默认卷三元组：布局层给，本模块不 include 分区头 */

#include "lfs.h"
#include "lfs_arkrtos_config.h"   /* asserts the LFS_NO_* build switches */
#include "arkrtos_config.h"    /* feature gates: ARKRTOS_USE_FS */

#if (ARKRTOS_USE_MINIAPP == 1)
#include "arkrtos_mini.h"      /* 卷挂上后的自启钩子（见 fs_mount_with） */
#endif
/* Error codes of our own. Anything at or below -1000 belongs to Ark RTOS, and
 * anything above it is a value littlefs returned as-is - that split is what
 * lets a reader tell "the file system said this" from "the facade said this"
 * without looking anything up. Do NOT dress our own conditions in littlefs
 * numbers: a "-1" claiming to be LFS_ERR_IO would be read as a device error,
 * while the real LFS_ERR_IO is -5. */
/* Kept outside the gate on purpose: the stubbed branch answers with the same
 * code the real one would, so a caller cannot tell the two apart by number. */
#define ARKRTOS_FS_ERR_ARGS        (-1001)
#define ARKRTOS_FS_ERR_NO_DEV      (-1002)
#define ARKRTOS_FS_ERR_NO_VOLUME   (-1003)
#define ARKRTOS_FS_ERR_MOUNTED     (-1004)
#define ARKRTOS_FS_ERR_NOT_MOUNTED (-1005)
#define ARKRTOS_FS_ERR_BLOCK       (-1006)
#define ARKRTOS_FS_ERR_SHORT       (-1007)
#define ARKRTOS_FS_ERR_BUSY        (-1008)

#if ARKRTOS_USE_FS

/* ============================================================
 * Volume + static buffers
 *
 * All of this is .bss: littlefs is built with LFS_NO_MALLOC, so every buffer
 * it uses has to exist before it is mounted.
 * ============================================================ */
#define ARKRTOS_FS_LOOKAHEAD_SIZE  (16u)
/* T134：MMU 平台板级头可以把这个上限放宽（QEMU LA64 取 64）——git 的松散
 * 对象文件名是 38 位十六进制串，32 字节（31 字符）上限直接回 ENAMETOOLONG。
 * 未定义时仍是 32，单片机档不变。 */
#ifndef ARKRTOS_FS_NAME_MAX
#define ARKRTOS_FS_NAME_MAX        (32u)
#endif
/* T134：MMU 平台卷扩到 16 MiB 后，单文件上限随之从 8 MiB 放到 16 MiB。
 * 8 MiB 上限会把 8.8 MB 的 python3.14 二进制挡在 fs put 的第 8 MiB 处
 * （littlefs 回短写 → ARKRTOS_FS_ERR_SHORT -1007）。这里只放宽门限，
 * 真实容量仍由 littlefs 卷大小决定，放不下时照常短写报错。 */
#define ARKRTOS_FS_FILE_MAX        (16u * 1024u * 1024u)
#define ARKRTOS_FS_ATTR_MAX        (64u)
/* Per-entry metadata attribute (permission bits + mtime), same layout as the
 * standalone littlefs driver in ark_vfs: type 0x41, 8 bytes =
 * magic(2) + mode(2, little endian) + mtime(4, little endian).  No attribute
 * on an entry means default permissions and mtime 0. */
#define ARKRTOS_FS_ATTR_META       (0x41u)
#define ARKRTOS_FS_META_LEN        (8u)
#define ARKRTOS_FS_META_MAGIC0     (0x4Du)   /* 'M' */
#define ARKRTOS_FS_META_MAGIC1     (0x56u)   /* 'V' */
#define ARKRTOS_FS_PERM_MASK       (0x0FFFu)
#define ARKRTOS_FS_DEFAULT_FILE_PERM (0x01A4u)  /* 0644 */
#define ARKRTOS_FS_DEFAULT_DIR_PERM  (0x01EDu)  /* 0755 */
#define ARKRTOS_FS_BLOCK_CYCLES    (500)   /* wear levelling period, in erases */


/* Values of g_fs.stream_mode */
#define ARKRTOS_FS_STREAM_NONE     (0u)
#define ARKRTOS_FS_STREAM_READ     (1u)
#define ARKRTOS_FS_STREAM_WRITE    (2u)

static struct
{
    const arkrtos_blk_dev_t *dev;
    uint32                 offset;
    uint32                 size;
    uint32                 block_size;
    uint32                 block_count;

    lfs_t                  lfs;
    struct lfs_config      cfg;

    /* read and prog caches must be distinct: littlefs keeps both live at
     * once (it reads a block while building the next one to program), so
     * sharing one buffer would corrupt the block being written. */
    uint8                  read_cache[ARKRTOS_FS_CACHE_SIZE];
    uint8                  prog_cache[ARKRTOS_FS_CACHE_SIZE];
    uint8                  lookahead[ARKRTOS_FS_LOOKAHEAD_SIZE];
    /* 一次性访问（read_file / write_file / read_at / write_at / truncate）
     * 自己的缓存。与下面流式访问的那一份**必须分开**：一份缓存在两种访问
     * 之间共享，等于把「别人正在读写」惩罚成「我这次访问失败」——SMP 上
     * 一个核往卷里写文件，另一个核读同一个卷就拿到 BUSY，execve 于是间歇
     * 回 -ENOENT（实测 execve 间歇 -ENOENT）。 */
    uint8                  oneshot_cache[ARKRTOS_FS_CACHE_SIZE];
    /* 流式访问（open_read/open_write）自己的缓存。 */
    uint8                  stream_cache[ARKRTOS_FS_CACHE_SIZE];

    uint8                  mounted;
    /* 本核最近一次错误。门面的返回值只有 0/FAIL 两种，具体原因靠这个槽；
     * 两个核各写各的，否则 A 核刚失败、B 核一次成功就把 A 的原因冲掉了。 */
    int32                  last_error[ARKRTOS_CPU_NUM];

    /* Streaming file (arkrtos_fs_open_read / arkrtos_fs_open_write): littlefs
     * needs the object to stay alive between calls, and the facade allows
     * one stream at a time. */
    lfs_file_t             stream;
    /* The per-file config has to outlive fs_stream_open(): littlefs keeps the
     * pointer (file->cfg) and reads cfg->attr_count again inside
     * lfs_file_close -> lfs_file_sync_. A stack local there left the pointer
     * dangling, so the close read whatever the FS task stack held next and
     * built a corrupt LFS_FROM_USERATTRS tag (bit31 set, attrs NULL), which
     * faulted in lfs_dir_commitattr. Keep it beside the stream so both live
     * exactly as long as the stream does. */
    struct lfs_file_config stream_cfg;
    uint8                  stream_mode;
    /* 流正对着哪个文件。只有「动同一个文件」的入口才需要让路（见
     * fs_path_is_streamed）：别的文件与这条流无关，不该被牵连。 */
    char                   stream_path[ARKRTOS_FS_PATH_MAX + 1u];
} g_fs;

/* 两个卷内绝对路径是否同一个名字（本文件不用 libc 的 strcmp：
 * 内核不带字符串库，且这里只需要"相等/不等"）。 */
static uint8 fs_same_path(const char *a, const char *b)
{
    uint32 i = 0u;

    if((a == 0) || (b == 0))
    {
        return 0u;
    }

    while((a[i] != '\0') && (a[i] == b[i]))
    {
        i++;
    }

    return (a[i] == b[i]) ? 1u : 0u;
}

/* 该路径上是否正开着一个流。
 *
 * 让路的范围必须精确到**同一个文件**：改长度、删掉、改名会让流手里的
 * 描述块变成半真状态（它记着旧的块链），所以拒；而读别的文件、写别的
 * 文件与这条流毫无关系，多核上更不该被它连坐——那正是 execve 间歇
 * -ENOENT 的来源（另一个核在写无关文件，读却被判 BUSY）。 */
static uint8 fs_path_is_streamed(const char *path)
{
    if(g_fs.stream_mode == ARKRTOS_FS_STREAM_NONE)
    {
        return 0u;
    }

    return fs_same_path(g_fs.stream_path, path);
}

/* 本核编号（越界收敛到 0：宿主用例的端口层桩恒返回 0）。 */
static uint32 fs_cpu(void)
{
    uint32 c = arkrtos_port_cpu_id();

    return (c < (uint32)ARKRTOS_CPU_NUM) ? c : 0u;
}

/* 本核的错误槽。读侧（arkrtos_fs_last_error 及其兄弟）与写侧必须同一个口径，
 * 否则错误原因会被另一颗核改掉。 */
#define FS_ERR   (g_fs.last_error[fs_cpu()])

/* ------------------------------------------------------------
 * 门面串行化
 *
 * littlefs 不是线程安全的，门面里的 lfs_t 与两份缓存都是**唯一**的全局状态。
 * 单核时代靠「内核里不切任务」隐式成立；对接多核后，内核任务（示例里的
 * 模块演示）可以在一颗核上调门面，而另一颗核正在系统调用里读同一个卷，
 * 两边同时进 littlefs 就会互相踩。这里用内核入口那把大锁 + 关中断把整段
 * 门面调用收成不可分的：先关本核中断（持锁期间本核不得切走），再拿 BKL
 * （另一颗核进不来）。与 syscall 入口的既有纪律一致：BKL 只允许在关中断
 * 的上下文里拿，持锁期间不睡眠、不阻塞（块设备是同步口）。
 *
 * 回退口径：宏 ARKRTOS_FS_NO_LOCK=1 时锁不参与构建，供宿主用例（单线程、
 * 没有端口层）使用，语义不变。
 * ------------------------------------------------------------ */
#if defined(ARKRTOS_FS_NO_LOCK) && (ARKRTOS_FS_NO_LOCK == 1)
static uint32 fs_enter(void) { return 0u; }
static void   fs_exit(uint32 irq) { (void)irq; }
#else
static uint32 fs_enter(void)
{
    uint32 irq = ARKRTOS_ENTER_CRITICAL();

    ARKRTOS_SMP_KERNEL_LOCK();
    return irq;
}

static void fs_exit(uint32 irq)
{
    ARKRTOS_SMP_KERNEL_UNLOCK();
    ARKRTOS_EXIT_CRITICAL(irq);
}
#endif

/* Forward declaration: unmount drops a stream before it forgets the
 * volume, and the streaming block is written further down this file. */
static int32 fs_stream_close(void);

int32 arkrtos_fs_last_error(void)
{
    return FS_ERR;
}

uint8 arkrtos_fs_last_is_noent(void)
{
    return (FS_ERR == LFS_ERR_NOENT) ? 1u : 0u;
}

uint8 arkrtos_fs_last_is_nospc(void)
{
    return (FS_ERR == LFS_ERR_NOSPC) ? 1u : 0u;
}

uint8 arkrtos_fs_err_is_unformatted(int32 lfs_err)
{
    /* Two numbers, one meaning: littlefs could not find a superblock it
     * recognises.  CORRUPT is "the first blocks do not look like littlefs"
     * (blank NOR reads as 0xFF, another file system reads as its own magic);
     * INVAL is "these bytes cannot be a volume" (a superblock whose geometry
     * does not match this block size).  Both mean the caller has to decide to
     * format - the mount path itself never writes. */
    return ((lfs_err == LFS_ERR_CORRUPT) || (lfs_err == LFS_ERR_INVAL)) ? 1u : 0u;
}

const char *arkrtos_fs_error_name(int32 e)
{
    /* Names come from the enum in lfs.h, never from a numbering of our own:
     * littlefs uses the POSIX errno values (LFS_ERR_CORRUPT is -84, not -2),
     * so a hand-written table would have confidently renamed every error the
     * day a value moved. */
    switch(e)
    {
        case 0:                       return "ok";
        case LFS_ERR_IO:              return "LFS_ERR_IO";
        case LFS_ERR_CORRUPT:         return "LFS_ERR_CORRUPT";
        case LFS_ERR_NOENT:           return "LFS_ERR_NOENT";
        case LFS_ERR_EXIST:           return "LFS_ERR_EXIST";
        case LFS_ERR_NOTDIR:          return "LFS_ERR_NOTDIR";
        case LFS_ERR_ISDIR:           return "LFS_ERR_ISDIR";
        case LFS_ERR_NOTEMPTY:        return "LFS_ERR_NOTEMPTY";
        case LFS_ERR_BADF:            return "LFS_ERR_BADF";
        case LFS_ERR_FBIG:            return "LFS_ERR_FBIG";
        case LFS_ERR_INVAL:           return "LFS_ERR_INVAL";
        case LFS_ERR_NOSPC:           return "LFS_ERR_NOSPC";
        case LFS_ERR_NOMEM:           return "LFS_ERR_NOMEM";
        case LFS_ERR_NOATTR:          return "LFS_ERR_NOATTR";
        case LFS_ERR_NAMETOOLONG:     return "LFS_ERR_NAMETOOLONG";

        /* Ark RTOS's own, see the block at the top of this file */
        case ARKRTOS_FS_ERR_ARGS:        return "Ark RTOS: bad arguments or volume geometry";
        case ARKRTOS_FS_ERR_NO_DEV:      return "Ark RTOS: no such block device";
        case ARKRTOS_FS_ERR_NO_VOLUME:   return "Ark RTOS: no volume in this board layout";
        case ARKRTOS_FS_ERR_MOUNTED:     return "Ark RTOS: a volume is already mounted";
        case ARKRTOS_FS_ERR_NOT_MOUNTED: return "Ark RTOS: nothing is mounted";
        case ARKRTOS_FS_ERR_BLOCK:       return "Ark RTOS: the block device refused it";
        case ARKRTOS_FS_ERR_SHORT:       return "Ark RTOS: short read/write";
        case ARKRTOS_FS_ERR_BUSY:        return "Ark RTOS: a file stream is already open";

        default:                      return "unknown";
    }
}

/* ============================================================
 * Board callbacks
 *
 * Note what is NOT here: no retry loop. A failing block read means the SPI
 * bus or the chip is in trouble, and littlefs handles it by reporting the
 * error upward. Retrying inside the callback would hide exactly the signal
 * the caller needs.
 * ============================================================ */
static int fs_block_read(const struct lfs_config *c, lfs_block_t block,
                         lfs_off_t off, void *buffer, lfs_size_t size)
{
    uint32 addr;

    (void)c;

    if(block >= g_fs.block_count)
    {
        FS_ERR = ARKRTOS_FS_ERR_BLOCK;
        return LFS_ERR_IO;
    }

    addr = g_fs.offset + ((uint32)block * g_fs.block_size) + (uint32)off;

    if(arkrtos_blk_read(g_fs.dev, addr, (uint8 *)buffer, (uint32)size) != 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_BLOCK;
        return LFS_ERR_IO;
    }

    return 0;
}

static int fs_block_prog(const struct lfs_config *c, lfs_block_t block,
                         lfs_off_t off, const void *buffer, lfs_size_t size)
{
    uint32 addr;

    (void)c;

    if(block >= g_fs.block_count)
    {
        FS_ERR = ARKRTOS_FS_ERR_BLOCK;
        return LFS_ERR_IO;
    }

    addr = g_fs.offset + ((uint32)block * g_fs.block_size) + (uint32)off;

    /* The target range has already been erased by littlefs; arkrtos_blk_write
     * cannot check that, so a programming failure here means the device
     * refused (range, timeout) and is reported as-is. */
    if(arkrtos_blk_write(g_fs.dev, addr, (const uint8 *)buffer, (uint32)size) != 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_BLOCK;
        return LFS_ERR_IO;
    }

    return 0;
}

static int fs_block_erase(const struct lfs_config *c, lfs_block_t block)
{
    uint32 addr;

    (void)c;

    if(block >= g_fs.block_count)
    {
        FS_ERR = ARKRTOS_FS_ERR_BLOCK;
        return LFS_ERR_IO;
    }

    addr = g_fs.offset + ((uint32)block * g_fs.block_size);

    if(arkrtos_blk_erase(g_fs.dev, addr, g_fs.block_size) != 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_BLOCK;
        return LFS_ERR_IO;
    }

    return 0;
}

/* littlefs calls cfg->sync unconditionally from lfs_bd_sync(), so this hook
 * must never be NULL: a NULL here becomes a tail call to address 0 and raises
 * UsageFault (INVSTATE). The NOR sits on a blocking SPI link, so a completed
 * program is already on the medium and there is nothing left to flush. */
static int fs_block_sync(const struct lfs_config *c)
{
    (void)c;
    return 0;
}

/* ============================================================
 * Volume setup
 *
 * Fills g_fs.cfg from the device itself. Nothing about the medium is
 * hard-coded: block size comes from the device's erase unit, block count from
 * its capacity. A board with a bigger NOR or a different internal sector size
 * needs no change here.
 * ============================================================ */
static int32 fs_build_config(const char *dev_name, uint32 offset, uint32 size,
                             struct lfs_config *cfg,
                             uint8 *read_cache, uint8 *prog_cache,
                             uint8 *lookahead)
{
    const arkrtos_blk_dev_t *dev = arkrtos_blk_find(dev_name);
    uint32 dev_size;

    if(dev == 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_NO_DEV;   /* no block device with that name */
        return ARKRTOS_FS_FAIL;
    }

    if(arkrtos_blk_init(dev) != 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_BLOCK;
        return ARKRTOS_FS_FAIL;
    }

    dev_size = arkrtos_blk_size(dev);

    if(size == 0u)
    {
        size = dev_size - offset;
    }

    if((dev->erase_unit == 0u) || (size < dev->erase_unit) ||
       ((offset % dev->erase_unit) != 0u) || ((size % dev->erase_unit) != 0u) ||
       ((offset + size) > dev_size))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;   /* volume does not fit the device */
        return ARKRTOS_FS_FAIL;
    }

    cfg->context         = (void *)(uintptr_t)dev;
    cfg->read            = fs_block_read;
    cfg->prog            = fs_block_prog;
    cfg->erase           = fs_block_erase;
    cfg->sync            = fs_block_sync;           /* must not be NULL, see fs_block_sync */
    cfg->read_size       = 16u;                     /* one SPI transaction */
    cfg->prog_size       = (dev->erase_unit >= 256u) ? 256u : dev->erase_unit;
    cfg->block_size      = dev->erase_unit;
    cfg->block_count     = size / dev->erase_unit;
    cfg->block_cycles    = ARKRTOS_FS_BLOCK_CYCLES;
    cfg->cache_size      = ARKRTOS_FS_CACHE_SIZE;
    cfg->lookahead_size  = ARKRTOS_FS_LOOKAHEAD_SIZE;
    cfg->read_buffer     = read_cache;
    cfg->prog_buffer     = prog_cache;
    cfg->lookahead_buffer = lookahead;
    cfg->name_max        = ARKRTOS_FS_NAME_MAX;
    cfg->file_max        = ARKRTOS_FS_FILE_MAX;
    cfg->attr_max        = ARKRTOS_FS_ATTR_MAX;

    /* littlefs requires the counts to be usable; refuse here rather than
     * letting it fail later with a less obvious error. */
    if((cfg->block_count < 3u) ||
       ((cfg->cache_size % cfg->prog_size) != 0) ||
       (cfg->prog_size > cfg->block_size))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;   /* geometry littlefs cannot use */
        return ARKRTOS_FS_FAIL;
    }

    g_fs.dev         = dev;
    g_fs.offset      = offset;
    g_fs.size        = size;
    g_fs.block_size  = cfg->block_size;
    g_fs.block_count = cfg->block_count;

    return 0;
}

/* ============================================================
 * Mount / unmount / format
 * ============================================================ */
static int32 fs_mount_with(struct lfs_config *cfg)
{
    int err;

    err = lfs_mount(&g_fs.lfs, cfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    g_fs.mounted = 1u;
    FS_ERR = 0;

#if (ARKRTOS_USE_AUDIT_LOG == 1)
    /* One record per successful mount. It lives here rather than in the
     * caller because mount is the only place that knows the volume is up;
     * every other path to a volume goes through this function. The call is
     * one-way at the source level (fs -> audit), and it is compiled out when
     * the switch is off, so the FS never depends on the trail existing. */
    (void)arkrtos_audit_log_record(ARKRTOS_AUDIT_EV_ROOT_MOUNT, 0u, 0u);
#endif

#if (ARKRTOS_USE_MINIAPP == 1) && (ARKRTOS_MINI_READ_VFS == 0)
    /* 卷可用了——这是小程序唯一能起来的时刻：它的代码就放在这个卷里，而内核
     * 不去猜哪个设备上有文件系统（那是板级知识，挂载由上层发起）。所以把
     * 「挂上」当作「可以自启了」的信号：谁把它挂上，自启就在那一刻被带上。
     * 本次开机只做一次；没有清单文件就安静地什么都不做。
     *
     * 只在「按卷根路径读镜像」的构建里放在这里（ARKRTOS_MINI_READ_VFS==0）。
     * VFS 构建不能在这里自启：清单里写的是 `mini run` 那条写法（如
     * /mnt/nor/hello/hello.svcm），而它要靠挂载点解析；本函数是被
     * arkrtos_vfs_mount_volume() 调进来的，此刻 ark_vfs_mount() 还没执行，
     * 名字解不开、每一条都会以 -18 失败。那一支的自启挂在挂载点建好之后
     * （见 arkrtos_vfs.c 末尾）。 */
    (void)arkrtos_mini_boot_autostart();
#endif

    return 0;
}

static int32 fs_impl_mount(const char *dev, uint32 offset, uint32 size)
{
    if(dev == 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    /* Mounting on top of a live mount would lose the old lfs_t and leak its
     * state; require an explicit unmount so the caller's intent is clear. */
    if(g_fs.mounted != 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_MOUNTED;   /* unmount first */
        return ARKRTOS_FS_FAIL;
    }

    if(fs_build_config(dev, offset, size, &g_fs.cfg,
                       g_fs.read_cache, g_fs.prog_cache,
                       g_fs.lookahead) != 0)
    {
        return ARKRTOS_FS_FAIL;
    }

    return fs_mount_with(&g_fs.cfg);
}

static int32 fs_impl_mount_default(void)
{
    /* Where the board's default volume lives is a layout fact, not a file
     * system fact: ask the layout layer for the (dev, offset, size) triple and
     * stay ignorant of the rest of the memory map. "This board has no volume"
     * comes back as a non-zero answer there, still decided by the
     * preprocessor, so no image carries a mount attempt against a device the
     * board never registered (AC5 #111-D, and it would read as "a volume that
     * failed to mount"). */
    const char *dev  = 0;
    uint32      base = 0u;
    uint32      size = 0u;

    if(arkrtos_layout_default_volume(&dev, &base, &size) != 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_NO_VOLUME;
        return ARKRTOS_FS_FAIL;
    }

    return fs_impl_mount(dev, base, size);
}

static int32 fs_impl_unmount(void)
{
    int err;

    if(g_fs.mounted == 0u)
    {
        return 0;
    }

    /* An open stream describes blocks this unmount is about to forget.
     * Drop it first: refusing here would strand a caller that has no way
     * left to close it. */
    (void)fs_stream_close();

    err = lfs_unmount(&g_fs.lfs);

    if(err != 0)
    {
        FS_ERR = err;   /* report what littlefs said, not "failed" */
        return ARKRTOS_FS_FAIL;
    }

    g_fs.mounted = 0u;

    return 0;
}

uint8 arkrtos_fs_mounted(void)
{
    return g_fs.mounted;
}

int32 arkrtos_fs_volume(const char **dev, uint32 *offset, uint32 *size)
{
    if(g_fs.mounted == 0u)
    {
        return ARKRTOS_FS_FAIL;      /* nothing up: there is no geometry to report */
    }
    /* g_fs.dev is the device object, not its name: report the registry key
     * a caller can compare against the name it asked for. */
    if(dev != 0)    { *dev    = (g_fs.dev != 0) ? g_fs.dev->name : 0; }
    if(offset != 0) { *offset = g_fs.offset; }
    if(size != 0)   { *size   = g_fs.size; }
    return 0;
}

static int32 fs_impl_format(const char *dev, uint32 offset, uint32 size)
{
    struct lfs_config fmt_cfg;
    lfs_t              fmt_lfs;
    int                err;

    if(dev == 0)
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    /* Formatting a mounted volume would leave the mounted lfs_t describing
     * blocks that no longer exist; unmount first. */
    if(g_fs.mounted != 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_MOUNTED;   /* unmount first */
        return ARKRTOS_FS_FAIL;
    }

    /* Safe to reuse the mount buffers: formatting is refused while a volume
     * is mounted, so nothing else is holding them. */
    if(fs_build_config(dev, offset, size, &fmt_cfg,
                       g_fs.read_cache, g_fs.prog_cache,
                       g_fs.lookahead) != 0)
    {
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_format(&fmt_lfs, &fmt_cfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    /* A freshly formatted volume is what the caller almost always wants to
     * use next, so mount it - through the normal path, which keeps the
     * g_fs state consistent whether or not this call fails. */
    return fs_impl_mount(dev, offset, size);
}

/* ============================================================
 * File API
 * ============================================================ */
static int32 fs_check_path(const char *path)
{
    if((path == 0) || (path[0] != '/'))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

static int32 fs_impl_stat(uint32 *total, uint32 *used)
{
    lfs_ssize_t blocks;

    if(g_fs.mounted == 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_NOT_MOUNTED;
        return ARKRTOS_FS_FAIL;
    }

    blocks = lfs_fs_size(&g_fs.lfs);

    if(blocks < 0)
    {
        FS_ERR = (int32)blocks;
        return ARKRTOS_FS_FAIL;
    }

    if(total != 0)
    {
        *total = g_fs.block_count * g_fs.block_size;
    }

    if(used != 0)
    {
        *used = (uint32)blocks * g_fs.block_size;
    }

    return 0;
}

/**
 * @brief Size and type of one entry (file or directory).
 * @param path   absolute path inside the mounted volume
 * @param size   receives the size in bytes, 0 for a directory (may be NULL)
 * @param is_dir receives 1 for a directory, 0 for a file (may be NULL)
 * @return 0 on success, -1 on failure (nothing mounted, bad path, not found)
 */
static int32 fs_impl_stat_path(const char *path, uint32 *size, uint32 *is_dir)
{
    struct lfs_info info;
    int             err;

    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_stat(&g_fs.lfs, path, &info);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    if(size != 0)
    {
        *size = (uint32)info.size;
    }

    if(is_dir != 0)
    {
        *is_dir = (info.type == LFS_TYPE_DIR) ? 1u : 0u;
    }

    return 0;
}

/* Read the metadata attribute of @p path.  Absent/malformed -> default perm
 * (by entry type) and mtime 0.  Returns 0/-1 (only lfs_stat failure fails). */
static int32 fs_meta_load(const char *path, uint16 *perm, uint32 *mtime)
{
    struct lfs_info info;
    uint8           v[ARKRTOS_FS_META_LEN];
    lfs_ssize_t     n;
    int             err;

    err = lfs_stat(&g_fs.lfs, path, &info);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    *perm  = (uint16)((info.type == LFS_TYPE_DIR) ? ARKRTOS_FS_DEFAULT_DIR_PERM
                                                  : ARKRTOS_FS_DEFAULT_FILE_PERM);
    *mtime = 0u;

    n = lfs_getattr(&g_fs.lfs, path, (uint8)ARKRTOS_FS_ATTR_META, v,
                    (lfs_size_t)ARKRTOS_FS_META_LEN);

    if((n == (lfs_ssize_t)ARKRTOS_FS_META_LEN) &&
       (v[0] == ARKRTOS_FS_META_MAGIC0) && (v[1] == ARKRTOS_FS_META_MAGIC1))
    {
        *perm  = (uint16)((uint16)v[2] | ((uint16)v[3] << 8));
        *mtime = (uint32)v[4] | ((uint32)v[5] << 8) |
                 ((uint32)v[6] << 16) | ((uint32)v[7] << 24);
    }

    return 0;
}

/* Write the metadata attribute of @p path (create if absent). */
static int32 fs_meta_store(const char *path, uint16 perm, uint32 mtime)
{
    uint8 v[ARKRTOS_FS_META_LEN];
    int   err;

    v[0] = ARKRTOS_FS_META_MAGIC0;
    v[1] = ARKRTOS_FS_META_MAGIC1;
    v[2] = (uint8)(perm & 0xFFu);
    v[3] = (uint8)((perm >> 8) & 0xFFu);
    v[4] = (uint8)(mtime & 0xFFu);
    v[5] = (uint8)((mtime >> 8) & 0xFFu);
    v[6] = (uint8)((mtime >> 16) & 0xFFu);
    v[7] = (uint8)((mtime >> 24) & 0xFFu);

    err = lfs_setattr(&g_fs.lfs, path, (uint8)ARKRTOS_FS_ATTR_META, v,
                      (lfs_size_t)ARKRTOS_FS_META_LEN);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

/* 写路径盖 mtime（T133）：新建/改写后的文件时间戳取当前开机秒数。
 * gzip 1.12 对 mtime == 0 报 "file timestamp out of range for gzip format"
 * 并退 2（WSL 上实测只有 0 会触发），所以看到未盖章的 0 时至少从 1 起。
 * 尽力而为：盖章失败（例如卸载过程中）不改变写操作本身的成功返回，
 * 本核错误槽也恢复原值，不把一次成功写污染成一个说不清的失败原因。 */
static void fs_touch_mtime(const char *path)
{
    uint16 p = 0u;
    uint32 m = 0u;
    uint32 s;
    int32  saved_err;

    if((g_fs.mounted == 0u) || (path == 0))
    {
        return;
    }
    saved_err = FS_ERR;
    if(fs_meta_load(path, &p, &m) == 0)
    {
        s = arkrtos_kernel_get_time() / 1000u;
        if(s == 0u)
        {
            s = 1u;
        }
        (void)fs_meta_store(path, p, s);
    }
    FS_ERR = saved_err;
}

static int32 fs_impl_stat_meta(const char *path, uint32 *perm, uint32 *mtime)
{
    uint16 p = 0u;
    uint32 m = 0u;

    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    if(fs_meta_load(path, &p, &m) != 0)
    {
        return ARKRTOS_FS_FAIL;
    }

    if(perm != 0)
    {
        *perm = (uint32)p & ARKRTOS_FS_PERM_MASK;
    }

    if(mtime != 0)
    {
        *mtime = m;
    }

    return 0;
}

static int32 fs_impl_chmod(const char *path, uint32 perm)
{
    uint16 p = 0u;
    uint32 m = 0u;

    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    if(fs_meta_load(path, &p, &m) != 0)
    {
        return ARKRTOS_FS_FAIL;
    }

    /* Keep the stored mtime; only the permission bits change.  The attribute
     * magic marks presence, so mode 0000 is stored and read back as 0000. */
    p = (uint16)(perm & ARKRTOS_FS_PERM_MASK);
    return fs_meta_store(path, p, m);
}

static int32 fs_impl_utimes(const char *path, uint32 mtime_sec)
{
    uint16 p = 0u;
    uint32 m = 0u;

    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    if(fs_meta_load(path, &p, &m) != 0)
    {
        return ARKRTOS_FS_FAIL;
    }

    /* Keep the permission bits (defaults are already in p when absent). */
    return fs_meta_store(path, p, mtime_sec);
}

static int32 fs_impl_write_file(const char *path, const uint8 *data, uint32 len)
{
    struct lfs_file_config fcfg;
    lfs_file_t              file;
    int                     err;

    if((g_fs.mounted == 0u) || (data == 0) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    /* 整文件写会建/截这个文件：它正被一条流打开时，流手里的块链就废了。 */
    if(fs_path_is_streamed(path) != 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_BUSY;
        return ARKRTOS_FS_FAIL;
    }

    fcfg.buffer     = g_fs.oneshot_cache;
    fcfg.attrs      = 0;
    fcfg.attr_count = 0;

    err = lfs_file_opencfg(&g_fs.lfs, &file, path,
                           LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    if(lfs_file_write(&g_fs.lfs, &file, data, len) != (lfs_ssize_t)len)
    {
        FS_ERR = ARKRTOS_FS_ERR_SHORT;   /* short write */
        (void)lfs_file_close(&g_fs.lfs, &file);
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_file_close(&g_fs.lfs, &file);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    fs_touch_mtime(path);
    return 0;
}

static int32 fs_impl_read_file(const char *path, uint8 *buf, uint32 max, uint32 *out_len)
{
    struct lfs_file_config fcfg;
    lfs_file_t              file;
    lfs_ssize_t             n;
    int                     err;

    if((g_fs.mounted == 0u) || (buf == 0) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    fcfg.buffer     = g_fs.oneshot_cache;
    fcfg.attrs      = 0;
    fcfg.attr_count = 0;

    err = lfs_file_opencfg(&g_fs.lfs, &file, path, LFS_O_RDONLY, &fcfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    n = lfs_file_read(&g_fs.lfs, &file, buf, max);

    if(n < 0)
    {
        FS_ERR = (int32)n;
        (void)lfs_file_close(&g_fs.lfs, &file);
        return ARKRTOS_FS_FAIL;
    }

    if(out_len != 0)
    {
        *out_len = (uint32)n;
    }

    err = lfs_file_close(&g_fs.lfs, &file);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

/* ============================================================
 * Streaming file access
 *
 * A .svcapp image is far larger than the shell's 512-byte scratch, and
 * staging one in kernel RAM would cost more than the kernel has to spare. So
 * one file stays open across calls and the caller drives it in chunks.
 *
 * One stream at a time, on purpose: littlefs is single threaded and the
 * facade owns exactly one file cache. A second stream would either share that
 * cache (corrupting the first) or grow the RAM budget, and no caller in the
 * kernel needs two at once.
 * ============================================================ */
static int32 fs_stream_close(void)
{
    int   err;
    uint8 was_write;

    if(g_fs.stream_mode == ARKRTOS_FS_STREAM_NONE)
    {
        return 0;
    }

    was_write = (g_fs.stream_mode == ARKRTOS_FS_STREAM_WRITE) ? 1u : 0u;
    err = lfs_file_close(&g_fs.lfs, &g_fs.stream);
    if((err == 0) && (was_write != 0u))
    {
        /* 写流盖 mtime 必须在清空 stream_path 之前、关闭之后（属性提交需要
         * 文件已落盘）。读流不动 mtime。 */
        fs_touch_mtime(g_fs.stream_path);
    }
    g_fs.stream_mode = ARKRTOS_FS_STREAM_NONE;
    g_fs.stream_path[0] = '\0';

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

/* Shared body of open_read / open_write: only the littlefs flags differ. */
static int32 fs_stream_open(const char *path, uint32 mode, uint32 flags)
{
    struct lfs_file_config *fcfg = &g_fs.stream_cfg;
    int err;

    /* Every failure path must set last_error: the VFS bridge reads it to
     * tell "parent directory missing" (NOENT) apart from a real backend
     * error, and a stale value left behind here would make that
     * judgement lie. */
    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    if(g_fs.stream_mode != ARKRTOS_FS_STREAM_NONE)
    {
        FS_ERR = ARKRTOS_FS_ERR_BUSY;   /* close the other one first */
        return ARKRTOS_FS_FAIL;
    }

    fcfg->buffer     = g_fs.stream_cache;
    fcfg->attrs      = 0;
    fcfg->attr_count = 0;

    err = lfs_file_opencfg(&g_fs.lfs, &g_fs.stream, path, (int)flags, fcfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    {
        uint32 i = 0u;

        while((path[i] != '\0') && (i < (uint32)ARKRTOS_FS_PATH_MAX))
        {
            g_fs.stream_path[i] = path[i];
            i++;
        }
        g_fs.stream_path[i] = '\0';
    }

    g_fs.stream_mode = (uint8)mode;
    return 0;
}

static int32 fs_impl_open_read(const char *path)
{
    return fs_stream_open(path, ARKRTOS_FS_STREAM_READ, LFS_O_RDONLY);
}

static int32 fs_impl_read_next(uint8 *buf, uint32 max)
{
    lfs_ssize_t n;

    if((g_fs.stream_mode != ARKRTOS_FS_STREAM_READ) || (buf == 0) || (max == 0u))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    n = lfs_file_read(&g_fs.lfs, &g_fs.stream, buf, max);

    if(n < 0)
    {
        FS_ERR = (int32)n;   /* pass littlefs's own code through */
        return ARKRTOS_FS_FAIL;
    }

    return (int32)n;
}

static int32 fs_impl_close_read(void)
{
    if(g_fs.stream_mode != ARKRTOS_FS_STREAM_READ)
    {
        return 0;
    }

    return fs_stream_close();
}

static int32 fs_impl_open_write(const char *path)
{
    return fs_stream_open(path, ARKRTOS_FS_STREAM_WRITE,
                          LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
}

static int32 fs_impl_write_next(const uint8 *buf, uint32 len)
{
    if((g_fs.stream_mode != ARKRTOS_FS_STREAM_WRITE) || (buf == 0))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    if(lfs_file_write(&g_fs.lfs, &g_fs.stream, buf, len) != (lfs_ssize_t)len)
    {
        FS_ERR = ARKRTOS_FS_ERR_SHORT;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

static int32 fs_impl_close_write(void)
{
    if(g_fs.stream_mode != ARKRTOS_FS_STREAM_WRITE)
    {
        return 0;
    }

    return fs_stream_close();
}

static int32 fs_impl_truncate(const char *path, uint32 size)
{
    struct lfs_file_config fcfg;
    lfs_file_t              file;
    int                     err;

    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    /* 改这个文件的长度会让正打开着它的流记错位置，只拒同一个文件。 */
    if(fs_path_is_streamed(path) != 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_BUSY;
        return ARKRTOS_FS_FAIL;
    }

    fcfg.buffer     = g_fs.oneshot_cache;
    fcfg.attrs      = 0;
    fcfg.attr_count = 0;

    /* Open read/write, but **neither** LFS_O_TRUNC nor LFS_O_CREAT: the
     * length is set below, and an open that already empties the file would
     * turn "shorten to n" into "delete the content" the moment
     * lfs_file_truncate failed. Creating one is not this call's business
     * either - truncate() on a missing name is ENOENT, never "make an empty
     * file". */
    err = lfs_file_opencfg(&g_fs.lfs, &file, path, LFS_O_RDWR, &fcfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_file_truncate(&g_fs.lfs, &file, (lfs_off_t)size);

    if(err != 0)
    {
        FS_ERR = err;
        (void)lfs_file_close(&g_fs.lfs, &file);
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_file_close(&g_fs.lfs, &file);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    fs_touch_mtime(path);
    return 0;
}

static int32 fs_impl_remove(const char *path)
{
    int err;

    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    /* 删掉一个正被流打开的文件：流关闭时会把块链写回去，等于把刚删的
     * 条目复活。只拒同一个文件。 */
    if(fs_path_is_streamed(path) != 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_BUSY;
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_remove(&g_fs.lfs, path);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

static int32 fs_impl_mkdir(const char *path)
{
    int err;

    if((g_fs.mounted == 0u) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_mkdir(&g_fs.lfs, path);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

/* ============================================================
 * Random access, rename, name listing
 *
 * The facade above is deliberately whole-object (write_file / read_file) or
 * single-stream (open_read / read_next).  Three things an installer needs
 * cannot be expressed with those: reading a slice of an image, moving a file
 * without staging it, and learning the names in a directory from an App -
 * arkrtos_fs_list hands out a callback, i.e. a way to run App code from the
 * kernel, so list_names fills a caller buffer instead.
 * ============================================================ */
static int32 fs_impl_read_at(const char *path, uint8 *buf, uint32 len, uint32 off,
                      uint32 *out_len)
{
    struct lfs_file_config fcfg;
    lfs_file_t              file;
    lfs_soff_t              pos;
    lfs_ssize_t             n;
    int                     err;

    if((g_fs.mounted == 0u) || (buf == 0) || (fs_check_path(path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    fcfg.buffer     = g_fs.oneshot_cache;
    fcfg.attrs      = 0;
    fcfg.attr_count = 0;

    err = lfs_file_opencfg(&g_fs.lfs, &file, path, LFS_O_RDONLY, &fcfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    pos = lfs_file_seek(&g_fs.lfs, &file, (lfs_soff_t)off, LFS_SEEK_SET);

    if(pos < 0)
    {
        FS_ERR = (int32)pos;
        (void)lfs_file_close(&g_fs.lfs, &file);
        return ARKRTOS_FS_FAIL;
    }

    n = lfs_file_read(&g_fs.lfs, &file, buf, (lfs_size_t)len);

    if(n < 0)
    {
        FS_ERR = (int32)n;
        (void)lfs_file_close(&g_fs.lfs, &file);
        return ARKRTOS_FS_FAIL;
    }

    if(out_len != 0)
    {
        *out_len = (uint32)n;
    }

    err = lfs_file_close(&g_fs.lfs, &file);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

static int32 fs_impl_write_at(const char *path, const uint8 *buf, uint32 len, uint32 off)
{
    struct lfs_file_config fcfg;
    lfs_file_t              file;
    lfs_soff_t              pos;
    int                     err;

    /* "Nothing is mounted" and "you passed rubbish" are different answers: a
     * caller retrying against a volume that is not up yet would loop forever
     * on a code that says its own arguments are wrong. */
    if(g_fs.mounted == 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_NOT_MOUNTED;
        return ARKRTOS_FS_FAIL;
    }

    if((buf == 0) || (len == 0u) || (fs_check_path(path) != 0))
    {
        FS_ERR = ARKRTOS_FS_ERR_ARGS;
        return ARKRTOS_FS_FAIL;
    }

    /* 改同一个文件的字节会让流手里的块链与长度对不上：只拒同一个文件，
     * 写别的文件不受影响。 */
    if(fs_path_is_streamed(path) != 0u)
    {
        FS_ERR = ARKRTOS_FS_ERR_BUSY;
        return ARKRTOS_FS_FAIL;
    }

    fcfg.buffer     = g_fs.oneshot_cache;
    fcfg.attrs      = 0;
    fcfg.attr_count = 0;

    /* O_RDWR without O_TRUNC: the whole point is to keep the other records. */
    err = lfs_file_opencfg(&g_fs.lfs, &file, path,
                           LFS_O_RDWR | LFS_O_CREAT, &fcfg);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    pos = lfs_file_seek(&g_fs.lfs, &file, (lfs_soff_t)off, LFS_SEEK_SET);

    if(pos < 0)
    {
        FS_ERR = (int32)pos;
        (void)lfs_file_close(&g_fs.lfs, &file);
        return ARKRTOS_FS_FAIL;
    }

    /* The write count is the only trustworthy report: this littlefs build has
     * no lfs_file_error() (it was added in 2.6 and removed again), so a short
     * write is reported as our own SHORT rather than borrowed from littlefs. */
    if(lfs_file_write(&g_fs.lfs, &file, buf, (lfs_size_t)len) != (lfs_ssize_t)len)
    {
        FS_ERR = ARKRTOS_FS_ERR_SHORT;
        (void)lfs_file_close(&g_fs.lfs, &file);
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_file_close(&g_fs.lfs, &file);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    fs_touch_mtime(path);
    return 0;
}

static int32 fs_impl_rename(const char *old_path, const char *new_path)
{
    int err;

    if((g_fs.mounted == 0u) || (fs_check_path(old_path) != 0) ||
       (fs_check_path(new_path) != 0))
    {
        return ARKRTOS_FS_FAIL;
    }

    /* 改名会把流脚下的名字换掉，改名到流上则会顶掉它。 */
    if((fs_path_is_streamed(old_path) != 0u) ||
       (fs_path_is_streamed(new_path) != 0u))
    {
        FS_ERR = ARKRTOS_FS_ERR_BUSY;
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_rename(&g_fs.lfs, old_path, new_path);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}

static int32 fs_impl_list_names(const char *dir, char *out, uint32 out_size,
                         uint32 *count)
{
    lfs_dir_t     ditem;
    struct lfs_info info;
    int           err;
    uint32        used = 0u;
    uint32        n    = 0u;

    if((g_fs.mounted == 0u) || (out == 0) || (out_size < 2u))
    {
        FS_ERR = ARKRTOS_FS_ERR_NOT_MOUNTED;
        return ARKRTOS_FS_FAIL;
    }

    if(dir == 0)
    {
        dir = "/";
    }

    if(fs_check_path(dir) != 0)
    {
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_dir_open(&g_fs.lfs, &ditem, dir);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    for(;;)
    {
        uint32 i;
        uint32 start = used;

        err = lfs_dir_read(&g_fs.lfs, &ditem, &info);

        if(err < 0)
        {
            FS_ERR = err;
            (void)lfs_dir_close(&g_fs.lfs, &ditem);
            return ARKRTOS_FS_FAIL;
        }

        if(err == 0)
        {
            break;      /* end of directory */
        }

        /* Copy the name, then the separator, always keeping room for the
         * terminator.  An entry that does not fit whole is not counted, so
         * count means "entries actually present in out". */
        for(i = 0u; (info.name[i] != 0) && (used + 1u < out_size); i++)
        {
            out[used++] = info.name[i];
        }

        if((info.name[i] == 0) && (used + 1u < out_size))
        {
            out[used++] = '\n';
            n++;
        }
        else
        {
            used = start;
            break;
        }
    }

    err = lfs_dir_close(&g_fs.lfs, &ditem);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    out[used] = 0;

    if(count != 0)
    {
        *count = n;
    }

    return 0;
}
static int32 fs_impl_list(const char *dir, arkrtos_fs_list_cb_t cb, void *arg)
{
    lfs_dir_t ditem;
    struct lfs_info info;
    int err;

    if((g_fs.mounted == 0u) || (cb == 0))
    {
        FS_ERR = ARKRTOS_FS_ERR_NOT_MOUNTED;
        return ARKRTOS_FS_FAIL;
    }

    if(dir == 0)
    {
        dir = "/";
    }

    if(fs_check_path(dir) != 0)
    {
        return ARKRTOS_FS_FAIL;
    }

    err = lfs_dir_open(&g_fs.lfs, &ditem, dir);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    for(;;)
    {
        err = lfs_dir_read(&g_fs.lfs, &ditem, &info);

        if(err < 0)
        {
            FS_ERR = err;
            (void)lfs_dir_close(&g_fs.lfs, &ditem);
            return ARKRTOS_FS_FAIL;
        }

        if(err == 0)
        {
            break;      /* end of directory */
        }

        if(cb(info.name, (uint32)info.size,
              (info.type == LFS_TYPE_DIR) ? 1u : 0u, arg) != 0)
        {
            break;      /* caller asked to stop - not an error */
        }
    }

    err = lfs_dir_close(&g_fs.lfs, &ditem);

    if(err != 0)
    {
        FS_ERR = err;
        return ARKRTOS_FS_FAIL;
    }

    return 0;
}


/* ============================================================
 * 公开入口：门面串行化 + 转发
 *
 * 每个入口都在「关本核中断 + 跨核内核锁」里跑完整个 littlefs 操作。
 * 锁在实现里不取：实现之间互相调用时不必重复上锁，也不会因为某个
 * 提前返回的分支把锁带走。
 * ============================================================ */
int32 arkrtos_fs_mount(const char *dev, uint32 offset, uint32 size)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_mount(dev, offset, size);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_mount_default(void)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_mount_default();

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_unmount(void)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_unmount();

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_format(const char *dev, uint32 offset, uint32 size)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_format(dev, offset, size);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_stat(uint32 *total, uint32 *used)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_stat(total, used);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_stat_path(const char *path, uint32 *size, uint32 *is_dir)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_stat_path(path, size, is_dir);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_stat_meta(const char *path, uint32 *perm, uint32 *mtime)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_stat_meta(path, perm, mtime);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_chmod(const char *path, uint32 perm)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_chmod(path, perm);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_utimes(const char *path, uint32 mtime_sec)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_utimes(path, mtime_sec);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_write_file(const char *path, const uint8 *data, uint32 len)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_write_file(path, data, len);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_read_file(const char *path, uint8 *buf, uint32 max, uint32 *out_len)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_read_file(path, buf, max, out_len);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_open_read(const char *path)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_open_read(path);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_read_next(uint8 *buf, uint32 max)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_read_next(buf, max);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_close_read(void)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_close_read();

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_open_write(const char *path)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_open_write(path);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_write_next(const uint8 *buf, uint32 len)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_write_next(buf, len);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_close_write(void)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_close_write();

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_truncate(const char *path, uint32 size)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_truncate(path, size);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_remove(const char *path)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_remove(path);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_mkdir(const char *path)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_mkdir(path);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_read_at(const char *path, uint8 *buf, uint32 len, uint32 off,
                      uint32 *out_len)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_read_at(path, buf, len, off, out_len);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_write_at(const char *path, const uint8 *buf, uint32 len, uint32 off)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_write_at(path, buf, len, off);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_rename(const char *old_path, const char *new_path)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_rename(old_path, new_path);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_list_names(const char *dir, char *out, uint32 out_size,
                           uint32 *count)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_list_names(dir, out, out_size, count);

    fs_exit(irq);
    return rc;
}

int32 arkrtos_fs_list(const char *dir, arkrtos_fs_list_cb_t cb, void *arg)
{
    uint32 irq = fs_enter();
    int32  rc  = fs_impl_list(dir, cb, arg);

    fs_exit(irq);
    return rc;
}

#else   /* ARKRTOS_USE_FS == 0 */
/* File system facade compiled out.  Every entry point answers "nothing is
 * mounted" - a caller must not be able to tell this apart from a board that
 * simply has no volume, because that is exactly what it is: there is no
 * storage here.  That is why mounting, listing and reading all fail rather
 * than returning empty success. */

int32 arkrtos_fs_mount(const char *dev, uint32 offset, uint32 size)
{
    (void)dev;
    (void)offset;
    (void)size;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_mount_default(void)
{
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_unmount(void)
{
    return 0;       /* nothing is mounted, so dropping it is a no-op */
}

uint8 arkrtos_fs_mounted(void)
{
    return 0u;
}

int32 arkrtos_fs_volume(const char **dev, uint32 *offset, uint32 *size)
{
    (void)dev;
    (void)offset;
    (void)size;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_format(const char *dev, uint32 offset, uint32 size)
{
    (void)dev;
    (void)offset;
    (void)size;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_stat(uint32 *total, uint32 *used)
{
    (void)total;
    (void)used;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_stat_path(const char *path, uint32 *size, uint32 *is_dir)
{
    (void)path;
    (void)size;
    (void)is_dir;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_stat_meta(const char *path, uint32 *perm, uint32 *mtime)
{
    (void)path;
    (void)perm;
    (void)mtime;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_chmod(const char *path, uint32 perm)
{
    (void)path;
    (void)perm;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_utimes(const char *path, uint32 mtime_sec)
{
    (void)path;
    (void)mtime_sec;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_write_file(const char *path, const uint8 *data, uint32 len)
{
    (void)path;
    (void)data;
    (void)len;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_truncate(const char *path, uint32 size)
{
    (void)path;
    (void)size;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_read_file(const char *path, uint8 *buf, uint32 max, uint32 *out_len)
{
    (void)path;
    (void)buf;
    (void)max;
    (void)out_len;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_open_read(const char *path)
{
    (void)path;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_read_next(uint8 *buf, uint32 max)
{
    (void)buf;
    (void)max;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_close_read(void)
{
    return 0;       /* no stream is open */
}

int32 arkrtos_fs_open_write(const char *path)
{
    (void)path;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_write_next(const uint8 *buf, uint32 len)
{
    (void)buf;
    (void)len;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_close_write(void)
{
    return 0;       /* no stream is open */
}

int32 arkrtos_fs_remove(const char *path)
{
    (void)path;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_mkdir(const char *path)
{
    (void)path;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_list(const char *dir, arkrtos_fs_list_cb_t cb, void *arg)
{
    (void)dir;
    (void)cb;
    (void)arg;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_read_at(const char *path, uint8 *buf, uint32 len, uint32 off,
                       uint32 *out_len)
{
    (void)path;
    (void)buf;
    (void)len;
    (void)off;
    (void)out_len;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_write_at(const char *path, const uint8 *buf, uint32 len, uint32 off)
{
    (void)path;
    (void)buf;
    (void)len;
    (void)off;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_rename(const char *old_path, const char *new_path)
{
    (void)old_path;
    (void)new_path;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_list_names(const char *dir, char *out, uint32 out_size,
                          uint32 *count)
{
    (void)dir;
    (void)out;
    (void)out_size;
    (void)count;
    return ARKRTOS_FS_FAIL;
}

int32 arkrtos_fs_last_error(void)
{
    return ARKRTOS_FS_ERR_NOT_MOUNTED;
}

uint8 arkrtos_fs_last_is_noent(void)
{
    return 0u;   /* no volume, so nothing is ever merely "absent" */
}

uint8 arkrtos_fs_last_is_nospc(void)
{
    return 0u;   /* no file system at all (ARKRTOS_USE_FS = 0) */
}

uint8 arkrtos_fs_err_is_unformatted(int32 lfs_err)
{
    (void)lfs_err;
    return 0u;   /* no file system in this build (ARKRTOS_USE_FS = 0) */
}

const char *arkrtos_fs_error_name(int32 lfs_err)
{
    (void)lfs_err;
    return "Ark RTOS: nothing is mounted";
}
#endif /* ARKRTOS_USE_FS */
