/**
* @file arkrtos_arkvm.c
* @brief ark_vm 在 Ark RTOS 上的端口 + 实例管理 + shell 命令
* @details 结构（与 MiniApp 同构，但执行体不同）：
*
*             shell 任务               VM 任务（内核任务，非特权由 Kconfig 决定）
*             ----------               --------------------------------------
*             vm run [--linux] <path>
*                            ──读文件──>  装载 .arkvm → 逐片 arkvm_run(4096)
*             实例表 slot.state=RUN      每片返回后由节拍抢占，shell 照常可用
*             vm kill  ──halt_image──>   任务被硬停；slot 由 kill 侧清
*
*          arena / 栈 / 镜像缓冲全是静态内存：这套端口的意义是"没有堆也能跑"，
*          板上 RAM 不够就把 ARKRTOS_ARKVM_ARENA_BYTES 调小或直接关档。
*
*          隔离边界（两层，都要写清楚）：guest 只能碰 arena 里的
*          base_va..base_va+size，越界由 core 的边界检查报 load-oob/store-oob
*          （语义层）；同时 arena 是静态数组，落在本任务的内存窗口里，打开
*          ARKRTOS_USE_MPU（或 USE_PAGING）后由 MPU/PMP/TLB 把这层圈起来，
*          解释器自己出内存错误时越界访问触发 fault，被 trap 收敛成 trap 码，
*          不会穿透内核（硬件层）。两层都在，不是"只靠解释器"。
*
*          零改动纪律：整个文件包在 ARKRTOS_USE_ARKVM=1 里，关档时是空 TU。
* @author xw
*/
#include "arkrtos_features.h"

#if (ARKRTOS_USE_ARKVM == 1)

#include "arkrtos_arkvm.h"
#include "arkrtos_config.h"
#include "arkrtos_shell.h"
#include "arkrtos_task.h"
#include "arkrtos_cfg.h"
#include "arkrtos_log.h"
#include "arkrtos_vfs.h"
#include "arkrtos_loader.h"
#include "arkrtos_spin.h"
#if (ARKRTOS_USE_CRYPTO == 1)
#include "arkrtos_crypto.h"
#endif
#include "arkvm_amalgam.h"
#include "arkrtos_arkvm_sync.h"   /* 来源版本（由 tools/sync_arkvm.py 生成） */

/* ---------------------------------------------------------------- 容量 */

#ifndef ARKRTOS_ARKVM_ARENA_BYTES
#define ARKRTOS_ARKVM_ARENA_BYTES       20480u   /* 每实例 arena 字节数 */
#endif
#ifndef ARKRTOS_ARKVM_STACK_BYTES
#define ARKRTOS_ARKVM_STACK_BYTES       3072u    /* VM 宿主任务栈 */
#endif
#ifndef ARKRTOS_ARKVM_IMAGE_MAX
#define ARKRTOS_ARKVM_IMAGE_MAX         24576u   /* .arkvm 装载缓冲上限 */
#endif
#ifndef ARKRTOS_ARKVM_TASK_PRIORITY
#define ARKRTOS_ARKVM_TASK_PRIORITY     20u      /* 低于 shell(14)：死循环也不锁控制台 */
#endif
#ifndef ARKRTOS_ARKVM_SLICE
#define ARKRTOS_ARKVM_SLICE             4096u    /* 每片指令数 */
#endif
#ifndef ARKRTOS_ARKVM_MAX
#define ARKRTOS_ARKVM_MAX               1u       /* 并发实例数 */
#endif

#define ARKVM_PATH_MAX                  96u

/* 状态：FREE 可被 run 占用；LOAD/RUN 期间 vm kill 只对 RUN 有意义 */
enum {
    ARKVM_ST_FREE = 0,
    ARKVM_ST_LOAD,
    ARKVM_ST_RUN
};

#define ARKVM_ARG_MAX    8u
#define ARKVM_ARG_BYTES  128u

typedef struct {
    uint8  state;
    uint8  index;              /* arena / 栈数组下标 */
    int16  svc_inst;           /* M3 服务中枢里的实例号；-1 = 未挂接 */
    int32  task_id;
    uint32 exit_code;
    uint8  faulted;
    uint8  boot_argc;
    uint8  abi;                /* ARKVM_ABI_ARKVM（默认）/ ARKVM_ABI_LINUX */
    uint16 boot_off[ARKVM_ARG_MAX + 2u];
    char   path[ARKVM_PATH_MAX];
    char   boot_buf[ARKVM_ARG_BYTES];
    arkvm_vm vm;
    uint32 image_len;          /* ELF 字节数（装载缓冲里，装载后不再用） */
} arkrtos_arkvm_slot_t;

static arkrtos_arkvm_slot_t g_arkvm_slot[ARKRTOS_ARKVM_MAX];
static arkrtos_spinlock_t   g_arkvm_lock = ARKRTOS_SPINLOCK_INIT;
static uint8  g_arkvm_arena[ARKRTOS_ARKVM_MAX][ARKRTOS_ARKVM_ARENA_BYTES];
static uint32 g_arkvm_stack[ARKRTOS_ARKVM_MAX][ARKRTOS_ARKVM_STACK_BYTES / 4u];
static uint8  g_arkvm_image[ARKRTOS_ARKVM_IMAGE_MAX];

#if (ARKRTOS_USE_CRYPTO == 1)
/* 加密 .arkvm：先按信封读 48B 头，密文按 inner_len 分块解密进 g_arkvm_image，
 * 读完校 tag。明文 .arkvm 仍走原整份读的路径（crypto_open 返回 enc=0）。 */
static int32 arkvm_crypto_reader(void *rd_ctx, const char *path,
                                 uint8 *buf, uint32 len, uint32 off)
{
    uint32 got = 0u;
    int32  rc;

    (void)rd_ctx;
    rc = arkrtos_vfs_read_at(path, buf, len, off, &got);
    if((rc != 0) || (got != len))
    {
        return -1;
    }
    return 0;
}

/* 返回 0 时 *p_n 已填。crypto 失败时内部打明细、返回 -1；明文回落到原路径。 */
static int32 arkvm_read_image(const char *path, uint8 *buf, uint32 cap, uint32 *p_n)
{
    arkrtos_crypto_ctx_t ctx;
    uint32 inner_len = 0u;
    uint8  enc = 0u;
    uint32 n = 0u;
    int32  rc;

    rc = arkrtos_crypto_open(&ctx, path, arkvm_crypto_reader, 0, &inner_len, &enc);
    if(rc == ARKRTOS_CRYPTO_OK)
    {
        if(enc != 0u)
        {
            if(inner_len > cap)
            {
                arkrtos_crypto_close(&ctx);
                ARKRTOS_CONSOLE_PRINTF("[VM] crypto: image too large (%lu > %lu)\n",
                                       (unsigned long)inner_len, (unsigned long)cap);
                return -1;
            }
            rc = arkrtos_crypto_read(&ctx, buf, inner_len, 0u);
            if(rc == ARKRTOS_CRYPTO_OK)
            {
                rc = arkrtos_crypto_verify(&ctx);
            }
            arkrtos_crypto_close(&ctx);
            if(rc != ARKRTOS_CRYPTO_OK)
            {
                ARKRTOS_CONSOLE_PRINTF("[VM] crypto: verify failed rc=%d\n", (int)rc);
                return -1;
            }
            *p_n = inner_len;
            return 0;
        }
        /* enc==0：明文镜像，关掉上下文，下面走原整份读 */
        arkrtos_crypto_close(&ctx);
    }
    else if(rc == ARKRTOS_CRYPTO_ERR_PLAIN)
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] crypto: plaintext image refused (REQUIRE_ENC)\n");
        return -1;
    }
    else if(rc != ARKRTOS_CRYPTO_ERR_FORMAT)
    {
        /* 不是信封也不像明文头：可能是文件不存在/读失败的回声，统一报错。 */
        ARKRTOS_CONSOLE_PRINTF("[VM] crypto: open failed rc=%d\n", (int)rc);
        return -1;
    }

    rc = arkrtos_vfs_read_file(path, buf, cap, &n);
    if(rc != 0)
    {
        return rc;
    }
    *p_n = n;
    return 0;
}
#endif /* ARKRTOS_USE_CRYPTO */
static uint8  g_arkvm_busy;             /* 装载串行闸门：一次只装一个 */

/* ---------------------------------------------------------------- 小工具 */

static int arkvm_str_eq(const char *a, const char *b)
{
    while((*a != '\0') && (*a == *b)) { a++; b++; }
    return (*a == *b) ? 1 : 0;
}

static uint32 arkvm_str_len(const char *s, uint32 cap)
{
    uint32 n = 0u;
    while((n < cap) && (s[n] != '\0')) { n++; }
    return n;
}

/* shell 侧路径解析（相对路径按 cwd 解开），失败返回 -1 */
static int arkvm_resolve(const char *in, char *out, uint32 cap)
{
#if (ARKRTOS_USE_VFS == 1)
    if(arkrtos_shell_resolve_path(in, out, cap) != 0)
    {
        return -1;
    }
    return 0;
#else
    uint32 n = arkvm_str_len(in, cap - 1u);
    uint32 i;
    if(n >= cap) { return -1; }
    for(i = 0u; i <= n; i++) { out[i] = in[i]; }
    return 0;
#endif
}

static arkrtos_arkvm_slot_t *arkvm_by_task(int32 task_id)
{
    uint32 i;
    for(i = 0u; i < ARKRTOS_ARKVM_MAX; i++)
    {
        if((g_arkvm_slot[i].state != ARKVM_ST_FREE) && (g_arkvm_slot[i].task_id == task_id))
        {
            return &g_arkvm_slot[i];
        }
    }
    return 0;
}

static arkrtos_arkvm_slot_t *arkvm_running_slot(void)
{
    uint32 i;
    for(i = 0u; i < ARKRTOS_ARKVM_MAX; i++)
    {
        if(g_arkvm_slot[i].state == ARKVM_ST_RUN)
        {
            return &g_arkvm_slot[i];
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- 服务中枢（M3） */

/* 号段 0x10..0x2F 与 0x30 的服务（event/sync/mq/timer/mempool/fs/net）全部由
 * arkvm_svc 中枢实现，本文件只提供两样东西：时间基准，和文件系统回调。
 *
 * 为什么用中枢而不是直接映射到内核 sem/mq：中枢是**服务实现**，内核是**执行载体**。
 * 映射到内核对象需要为每个服务对象写一遍 glue，而语义（谁算等待者、超时怎么算、
 * 句柄代数怎么维护）仍要自己保证；用中枢则同一份实现同时服务 PC/裸机/RTOS，
 * ABI 用例一致。等内核原语成熟，替换的是这 20 行回调，不是一百处调用点。
 *
 * fs 回调映射到 arkrtos_vfs_app_*（带 seek/stat 的那一套），只读：
 * M3 的端口不给 guest 写权限，写一律 -EROFS。 */

/* ark_vfs 的错误码不是 Linux errno（它的 -1 是 NOENT、-2 是 INVAL），
 * 必须显式翻译——直接把 ark_vfs 的负数透给 guest，应用会按 Linux 语义
 * 把"文件不存在"读成"参数非法"。值冻结在 components/ark_vfs/include/ark_vfs.h，
 * 改那边必须同步改这里（arkrtos_vfs.h 有意不 include 它）。 */
#define ARKV_FS_OK           (0)
#define ARKV_FS_NOENT        (-1)
#define ARKV_FS_INVAL        (-2)
#define ARKV_FS_FULL         (-3)
#define ARKV_FS_BADF         (-4)
#define ARKV_FS_ISDIR        (-5)
#define ARKV_FS_NOTDIR       (-6)
#define ARKV_FS_EXIST        (-7)
#define ARKV_FS_NOTEMPTY     (-8)
#define ARKV_FS_ROFS         (-9)
#define ARKV_FS_NOSPC        (-10)
#define ARKV_FS_IO           (-11)
#define ARKV_FS_NOSYS        (-12)
#define ARKV_FS_NAMETOOLONG  (-13)
#define ARKV_FS_LOOP         (-14)
#define ARKV_FS_BUSY         (-15)

static arkvm_i32 arkvm_fs_err(int32 rc)
{
    switch(rc)
    {
    case ARKV_FS_OK:          return 0;
    case ARKV_FS_NOENT:       return ARKVM_ENOENT;
    case ARKV_FS_INVAL:       return ARKVM_EINVAL;
    case ARKV_FS_FULL:        return ARKVM_ENOMEM;
    case ARKV_FS_BADF:        return ARKVM_EBADF;
    case ARKV_FS_ISDIR:       return ARKVM_EISDIR;
    case ARKV_FS_NOTDIR:      return ARKVM_ENOTDIR;
    case ARKV_FS_EXIST:       return ARKVM_EEXIST;
    case ARKV_FS_NOTEMPTY:    return ARKVM_ENOTEMPTY;
    case ARKV_FS_ROFS:        return ARKVM_EROFS;
    case ARKV_FS_NOSPC:       return ARKVM_ENOSPC;
    case ARKV_FS_IO:          return ARKVM_EIO;
    case ARKV_FS_NOSYS:       return ARKVM_ENOSYS;
    case ARKV_FS_NAMETOOLONG: return ARKVM_ENAMETOOLONG;
    case ARKV_FS_LOOP:        return ARKVM_EINVAL;
    case ARKV_FS_BUSY:        return ARKVM_EBUSY;
    default:                  return ARKVM_EIO;
    }
}

static arkvm_i32 arkvm_fs_open(void *ctx, const char *path, arkvm_u32 flags, arkvm_u32 mode)
{
    int32 h;
    (void)ctx; (void)mode;
    if((flags & (ARKVM_O_WRONLY | ARKVM_O_RDWR | ARKVM_O_CREAT | ARKVM_O_TRUNC |
                 ARKVM_O_APPEND)) != 0u)
    {
        return ARKVM_EROFS;          /* 只读挂载：不给 guest 写的能力 */
    }
    h = arkrtos_vfs_app_open(path, (uint32)ARKRTOS_VFS_O_RDONLY);
    if(h < 0) { return arkvm_fs_err(h); }
    return (arkvm_i32)h;
}

static arkvm_i32 arkvm_fs_read(void *ctx, arkvm_i32 fd, void *buf, arkvm_u32 len)
{
    int32 n;
    (void)ctx;
    n = arkrtos_vfs_app_read(fd, (uint8 *)buf, len);
    if(n < 0) { return arkvm_fs_err(n); }
    return (arkvm_i32)n;
}

static arkvm_i32 arkvm_fs_close(void *ctx, arkvm_i32 fd)
{
    int32 rc;
    (void)ctx;
    rc = arkrtos_vfs_app_close(fd);
    return (rc < 0) ? arkvm_fs_err(rc) : 0;
}

static arkvm_i32 arkvm_fs_seek(void *ctx, arkvm_i32 fd, arkvm_i32 off, arkvm_u32 whence,
                               arkvm_u32 *pos)
{
    int32 r;
    (void)ctx;
    r = arkrtos_vfs_app_seek(fd, off, whence);
    if(r < 0) { return arkvm_fs_err(r); }
    if(pos != 0) { *pos = (arkvm_u32)r; }
    return 0;
}

static arkvm_i32 arkvm_fs_stat(void *ctx, const char *path, arkvm_stat_t *st)
{
    uint32 size = 0u;
    uint32 mode = 0u;
    int32 rc;
    (void)ctx;
    rc = arkrtos_vfs_app_stat(path, &size, &mode);
    if(rc < 0) { return arkvm_fs_err(rc); }
    if(st != 0)
    {
        /* 只翻译两位：guest 的 stat.mode 只有"目录"与"只读"两个定义，
         * 权限位留空（M3 不做权限模型）。 */
        st->mode  = ((mode & ARKRTOS_VFS_S_IFMT) == ARKRTOS_VFS_S_IFDIR)
                    ? ARKVM_STAT_DIR : 0u;
        st->size  = size;
        st->mtime = 0u;
    }
    return 0;
}

static arkvm_i32 arkvm_fs_unlink(void *ctx, const char *path)
{
    int32 rc;
    (void)ctx;
    rc = arkrtos_vfs_app_unlink(path);
    return (rc < 0) ? arkvm_fs_err(rc) : 0;
}

static arkvm_i32 arkvm_fs_mkdir(void *ctx, const char *path)
{
    int32 rc;
    (void)ctx;
    rc = arkrtos_vfs_app_mkdir(path);
    return (rc < 0) ? arkvm_fs_err(rc) : 0;
}

/* 时间基准：服务的超时判定要一个单调微秒。这里用内核节拍换算
 * （500 µs / tick），与 guest 的 clock_us 同源——两处不同源会让
 * "等了 2 ms 却报超时"这种问题极难查。 */
static arkvm_u32 arkvm_svc_now(void *ctx)
{
    (void)ctx;
    return (arkvm_u32)((arkvm_u64)arkrtos_kernel_tick *
                       (arkvm_u64)ARKRTOS_TICK_PERIOD_US);
}

/* 网络：本构建不接协议栈。回调留空 = 中枢对 net 号段一律回 -ENOSYS，
 * 应用据此降级（这就是"能力探测"该看到的样子）。
 * fs_write 留空：中枢在调它之前就用 EROFS 拦掉了写请求，填了也用不到。 */
static const arkvm_svc_host_t g_arkvm_svc_host = {
    0,                                        /* ctx */
    arkvm_fs_open,                            /* fs_open */
    arkvm_fs_read,                            /* fs_read */
    0,                                        /* fs_write（只读挂载） */
    arkvm_fs_close,                           /* fs_close */
    arkvm_fs_seek,                            /* fs_seek */
    arkvm_fs_stat,                            /* fs_stat */
    arkvm_fs_unlink,                          /* fs_unlink */
    arkvm_fs_mkdir,                           /* fs_mkdir */
    0, 0, 0, 0, 0, 0, 0, 0,                   /* net_*：本构建无协议栈 */
    arkvm_svc_now                             /* now_us */
};

static arkvm_svc_t g_arkvm_svc;
static uint8 g_arkvm_svc_ready;

static void arkvm_svc_lazy_init(void)
{
    if(g_arkvm_svc_ready == 0u)
    {
        if(arkvm_svc_init(&g_arkvm_svc, &g_arkvm_svc_host) == 0)
        {
            g_arkvm_svc_ready = 1u;
        }
    }
}

/* ---------------------------------------------------------------- 端口 */

/* 控制台写：guest 给的是"字节 + 长度"，内核出口要 NUL 结尾。
 * 分块拷进一个内核静态缓冲，保留 '\n'（板级出口会把 '\n' 展开成 "\r\n"）。 */
static arkvm_i32 arkvm_console(void *ctx, arkvm_u32 fd, const arkvm_u8 *buf, arkvm_u32 len)
{
    static char line[160];
    arkvm_u32 done = 0u;
    (void)ctx;
    (void)fd;

    while(done < len)
    {
        arkvm_u32 n = len - done;
        arkvm_u32 i;
        if(n > (arkvm_u32)(sizeof(line) - 1u))
        {
            n = (arkvm_u32)(sizeof(line) - 1u);
        }
        for(i = 0u; i < n; i++) { line[i] = (char)buf[done + i]; }
        line[n] = '\0';
        (void)arkrtos_console_puts(line);
        done += n;
    }
    return (arkvm_i32)len;
}

static arkvm_i32 arkvm_svc(void *ctx, arkvm_u32 nr, arkvm_u32 sub,
                           const arkvm_word_t *args, arkvm_u32 *out)
{
    arkrtos_arkvm_slot_t *slot = (arkrtos_arkvm_slot_t *)ctx;

    if(out != 0) { *out = 0u; }

    /* 0x10..0x2F 与 0x30：标准服务，交给中枢。实例号在挂接时分配，
     * 对象与 fd 都记在这个实例名下，跨实例传句柄必然 -EINVAL。 */
    if(arkvm_svc_owns(nr))
    {
        if((slot == 0) || (slot->svc_inst < 0) || (g_arkvm_svc_ready == 0u))
        {
            return ARKVM_ENOSYS;
        }
        return arkvm_svc_call(&g_arkvm_svc, (int)slot->svc_inst, nr, sub, args, out);
    }

    switch(nr)
    {
    case ARKVM_SYS_LOG: {
        const char *tag = (const char *)args[1];
        const char *msg = (const char *)args[2];
        ARKRTOS_CONSOLE_PRINTF("[vm] %s: %s\n", (tag != 0) ? tag : "?",
                               (msg != 0) ? msg : "?");
        return 0;
    }
    case ARKVM_SYS_SLEEP_US: {
        uint32 us = (uint32)args[0];
        uint32 ms = (us + 999u) / 1000u;
        arkrtos_task_wait_internal(ms);
        return 0;
    }
    case ARKVM_SYS_YIELD:
        /* 分片之间本来就让出 CPU（见 vm_task 的循环），这里不再多要一次；
         * 忙让出会把同优先级的其它任务拖成抖动源。 */
        return 0;
    default:
        /* 宿主段（0x10..0x3F）暂时没有服务：明确回 ENOSYS，让应用按能力
         * 探测降级，而不是"调通但做错事"。 */
        return ARKVM_ENOSYS;
    }
}

static void arkvm_yield(void *ctx, arkvm_u32 insns_done)
{
    arkrtos_arkvm_slot_t *slot = (arkrtos_arkvm_slot_t *)ctx;
    (void)insns_done;

    /* core 的让出有两个来路：分片末尾一次（正常），以及服务回 -EAGAIN
     * 后退 pc 的那一次（阻塞等待）。两者必须分开处理：
     *   - 分片末尾：内核节拍本来就会抢占，额外让出只会把同优先级任务
     *     拖成抖动源（M2 的读数就是这么定的口径），所以什么都不做。
     *   - 阻塞等待：必须真的把 CPU 交出去，否则 VM 任务在 ecall 上自旋，
     *     idle 计数不涨、CPU 空转，也就谈不上"真阻塞"。
     * 判据是 vm.blocked：core 在退 pc 前把它置 1。 */
    if((slot != 0) && (slot->vm.blocked != 0u))
    {
        arkrtos_task_wait_internal(1u);   /* 睡 1 ms：超时判定的粒度就是节拍 */
    }
#if (ARKRTOS_USE_LINUX_SCHED == 1)
    else
    {
        arkrtos_task_yield_internal();
    }
#endif
}

static arkvm_u64 arkvm_time_us(void *ctx)
{
    (void)ctx;
    return (arkvm_u64)arkrtos_kernel_tick * (arkvm_u64)ARKRTOS_TICK_PERIOD_US;
}

static void arkvm_fault_cb(void *ctx, const arkvm_fault_t *f)
{
    arkrtos_arkvm_slot_t *slot = (arkrtos_arkvm_slot_t *)ctx;
    if(slot != 0) { slot->faulted = 1u; }
    /* 格式与 host 端口保持一致：pc / inst / addr / insns 四个数最好用，
     * 少一个就要回去翻镜像。 */
    ARKRTOS_CONSOLE_PRINTF("[VM] pc=0x%08lX inst=0x%08lX fault=%s addr=0x%08lX insns=%lu\n",
                           (unsigned long)f->pc, (unsigned long)f->inst,
                           arkvm_fault_name(f->code), (unsigned long)f->addr,
                           (unsigned long)f->insns);
}

static arkvm_u32 arkvm_rng(void *ctx)
{
    (void)ctx;
    return (arkvm_u32)(arkrtos_kernel_tick * 1664525u) + 1013904223u;
}

static const arkvm_port_t g_arkvm_port = {
    0,
    arkvm_svc,
    arkvm_console,
    arkvm_yield,
    arkvm_time_us,
    arkvm_fault_cb,
    arkvm_rng
};

/* ---------------------------------------------------------------- VM 任务 */

/* 任务入口：文件读取与容器校验已经在 shell 侧完成（读了文件、校验了头、
 * 把 ELF 挪到了装载缓冲开头）。这里只负责装进 arena 并跑到底。
 *
 * 装载失败也必须走到退出路径 —— 内核不承认"入口返回"是正常结束，
 * 直接 return 会让 PC 掉进不确定的地方。 */
static void arkvm_task(void)
{
    arkrtos_arkvm_slot_t *slot;
    arkvm_boot_t boot;
    char *argv[ARKVM_ARG_MAX + 1u];
    uint32 i;
    int r = -1;

    slot = arkvm_by_task(arkrtos_current_task_id);
    if(slot == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] no slot for task %d\n", (int)arkrtos_current_task_id);
        arkrtos_task_kill_internal();
        return;
    }

    /* 参数在装载时就拷进 slot（argv 只在 shell 命令返回前有效，而 VM 任务
     * 可能下一次调度才跑），这里只把偏移翻译成指针。 */
    for(i = 0u; i < (uint32)slot->boot_argc; i++)
    {
        argv[i] = &slot->boot_buf[slot->boot_off[i]];
    }
    argv[slot->boot_argc] = 0;

    boot.argc       = (int)slot->boot_argc;
    boot.argv       = (slot->boot_argc != 0u) ? (const char *const *)argv : 0;
    boot.abi        = (arkvm_u32)slot->abi;
    boot.stack_size = 0u;
    boot.guard_size = 0u;
    boot.wx_strict  = 0u;
    boot.base_va    = 0u;

    if(arkvm_init(&slot->vm, &g_arkvm_port, slot,
                  g_arkvm_arena[slot->index],
                  (arkvm_u32)ARKRTOS_ARKVM_ARENA_BYTES) != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] arena %lu B too small\n",
                               (unsigned long)ARKRTOS_ARKVM_ARENA_BYTES);
    }
    else
    {
        /* 服务实例与 VM 一一对应：对象归属、fd 表、等待登记都记在实例上。
         * 挂接失败（中枢实例表满）不阻止运行 —— 只是服务号段回 ENOSYS，
         * 应用按能力探测降级，而不是整个实例跑不起来。 */
        arkvm_svc_lazy_init();
        slot->svc_inst = (g_arkvm_svc_ready != 0u)
                         ? (int16)arkvm_svc_attach(&g_arkvm_svc, &slot->vm) : -1;
        if(slot->svc_inst < 0)
        {
            ARKRTOS_CONSOLE_PRINTF("[VM] no service instance; svc calls -> ENOSYS\n");
            slot->svc_inst = -1;
        }

        r = arkvm_load_elf(&slot->vm, g_arkvm_image, slot->image_len, &boot);
        if(r != 0)
        {
            ARKRTOS_CONSOLE_PRINTF("[VM] load failed rc=%d\n", (int)r);
            slot->faulted = 1u;
        }
    }

    while(r == 0)
    {
        r = arkvm_run(&slot->vm, ARKRTOS_ARKVM_SLICE);
    }

    slot->exit_code = slot->vm.exit_code;

    /* 退出摘要：`vm stat` 只有实例还活着时才能读，而 svc_demo 这类演示跑完
     * 就退出，操作者往往来不及敲。把同一组读数在收尾处再打一行，读法与
     * `vm stat` 完全一致（blocks=服务回过几次 EAGAIN，wakes=等到资源的次数），
     * 只是补上"跑完之后的现场"。 */
    ARKRTOS_CONSOLE_PRINTF("[VM] stat abi=%s insns=%lu ecalls=%lu traps=%lu "
                           "blocks=%lu wakes=%lu\n",
                           (slot->abi == (uint8)ARKVM_ABI_LINUX) ? "linux" : "arkvm",
                           (unsigned long)slot->vm.st.insns,
                           (unsigned long)slot->vm.st.ecalls,
                           (unsigned long)slot->vm.st.traps,
                           (unsigned long)slot->vm.st.blocks,
                           (unsigned long)slot->vm.st.wakes);

    if((r == ARKVM_EXIT) && (slot->faulted == 0u))
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] exit %lu\n", (unsigned long)slot->exit_code);
    }
    else if((r == ARKVM_EXIT) && (slot->faulted != 0u))
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] faulted, exit code %lu ignored\n",
                               (unsigned long)slot->exit_code);
    }
    else
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] stopped rc=%d\n", (int)r);
    }

    /* 摘掉服务实例：关闭它打开的文件、撤销等待登记，对象不跨实例残留。 */
    if((slot->svc_inst >= 0) && (g_arkvm_svc_ready != 0u))
    {
        arkvm_svc_detach(&g_arkvm_svc, (int)slot->svc_inst);
    }
    slot->svc_inst = -1;

    /* 自己归还槽位再退出：kill 侧看不到这次 teardown，所以两边都要清。 */
    {
        uint32 irq;
        arkrtos_spin_lock_irqsave(&g_arkvm_lock, &irq);
        slot->state   = ARKVM_ST_FREE;
        slot->task_id = 0;
        slot->image_len = 0u;
        g_arkvm_busy  = 0u;
        arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
    }
    arkrtos_task_kill_internal();
}

/* ---------------------------------------------------------------- 运行/停止 */

static int32 arkvm_start(const char *path, uint32 abi, int argc, char **argv)
{
    arkrtos_arkvm_slot_t *slot = 0;
    uint32 irq;
    uint32 i;
    uint32 elf_off = 0u;
    uint32 n = 0u;
    uint32 need = 0u;
    int32 rc;
    int32 task_id;
    uint8 idx = 0u;

    if(path == 0) { return -1; }

    arkrtos_spin_lock_irqsave(&g_arkvm_lock, &irq);
    if(g_arkvm_busy != 0u)
    {
        arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
        ARKRTOS_CONSOLE_PRINTF("[VM] another image is loading\n");
        return -1;
    }
    for(i = 0u; i < ARKRTOS_ARKVM_MAX; i++)
    {
        if(g_arkvm_slot[i].state == ARKVM_ST_FREE) { slot = &g_arkvm_slot[i]; idx = (uint8)i; break; }
    }
    if(slot == 0)
    {
        arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
        ARKRTOS_CONSOLE_PRINTF("[VM] all %u instances busy\n", (unsigned)ARKRTOS_ARKVM_MAX);
        return -1;
    }
    g_arkvm_busy = 1u;
    slot->state     = ARKVM_ST_LOAD;
    slot->index     = idx;
    slot->svc_inst  = -1;
    slot->task_id   = 0;
    slot->faulted   = 0u;
    slot->exit_code = 0u;
    slot->image_len = 0u;
    slot->abi       = (uint8)abi;
    for(i = 0u; (i + 1u < ARKVM_PATH_MAX) && (path[i] != '\0'); i++)
    {
        slot->path[i] = path[i];
    }
    slot->path[i] = '\0';

    /* argv 拷进 slot：argv[0] 保持用户敲的路径（与 Linux 的 argv[0] 语义一致，
     * 应用看到的不是解开后的绝对路径）。串总长超过 ARKVM_ARG_BYTES 就拒绝，
     * 不截断——截断后的参数会让应用读到半个字符串，比报错难查得多。 */
    {
        uint32 nentry = (uint32)argc + 1u;   /* 程序名 + 每个参数 */
        uint32 k;

        if(nentry > (ARKVM_ARG_MAX + 1u))
        {
            arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
            g_arkvm_busy = 0u;
            slot->state = ARKVM_ST_FREE;
            ARKRTOS_CONSOLE_PRINTF("[VM] too many args (max %u)\n", (unsigned)ARKVM_ARG_MAX);
            return -1;
        }
        slot->boot_argc = (uint8)nentry;
        need = 0u;
        for(i = 0u; i < nentry; i++)
        {
            const char *src = (i == 0u) ? path : argv[i - 1u];
            uint32 len = arkvm_str_len(src, ARKVM_ARG_BYTES);
            if((need + len + 1u) > (uint32)ARKVM_ARG_BYTES)
            {
                arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
                g_arkvm_busy = 0u;
                slot->state = ARKVM_ST_FREE;
                ARKRTOS_CONSOLE_PRINTF("[VM] argv too long (max %u B)\n",
                                       (unsigned)ARKVM_ARG_BYTES);
                return -1;
            }
            slot->boot_off[i] = (uint16)need;
            for(k = 0u; k < len; k++) { slot->boot_buf[need + k] = src[k]; }
            slot->boot_buf[need + len] = '\0';
            need += len + 1u;
        }
        /* 终止项：argv[n] = NULL，所以这里放一个空串供指针取址用；
         * 任务入口会把它翻成 argv 数组的最后一格。 */
        if(need < (uint32)ARKVM_ARG_BYTES) { slot->boot_buf[need] = '\0'; }
        slot->boot_off[nentry] = (uint16)need;
    }

    arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);

#if (ARKRTOS_USE_CRYPTO == 1)
    rc = arkvm_read_image(slot->path, g_arkvm_image,
                          (uint32)ARKRTOS_ARKVM_IMAGE_MAX, &n);
#else
    rc = arkrtos_vfs_read_file(slot->path, g_arkvm_image,
                               (uint32)ARKRTOS_ARKVM_IMAGE_MAX, &n);
#endif
    if(rc != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] read: %s rc=%d\n", slot->path, (int)rc);
        goto fail;
    }

    rc = arkvm_pack_check(g_arkvm_image, n, &elf_off);
    if(rc != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] not a valid .arkvm (rc=%d, %lu B)\n",
                               (int)rc, (unsigned long)n);
        goto fail;
    }

    /* 把 ELF 挪到缓冲开头（容器头对 core 没用）。装载缓冲只有一份，
     * g_arkvm_busy 保证这一刻没有第二个装载在改它。 */
    slot->image_len = n - elf_off;
    if(slot->image_len == 0u)
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] empty payload\n");
        goto fail;
    }
    for(i = 0u; i < slot->image_len; i++)
    {
        g_arkvm_image[i] = g_arkvm_image[elf_off + i];
    }

    task_id = arkrtos_task_register(arkvm_task,
                                    &g_arkvm_stack[idx][0],
                                    (uint32)ARKRTOS_ARKVM_STACK_BYTES,
                                    (uint8)ARKRTOS_ARKVM_TASK_PRIORITY, 0u);
    if(task_id <= 0)
    {
        ARKRTOS_CONSOLE_PRINTF("[VM] no task slot (rc=%d)\n", (int)task_id);
        goto fail;
    }

    arkrtos_spin_lock_irqsave(&g_arkvm_lock, &irq);
    slot->task_id = task_id;
    slot->state   = ARKVM_ST_RUN;
    g_arkvm_busy  = 0u;
    arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);

    ARKRTOS_CONSOLE_PRINTF("[VM] running %s as task %d, %lu B image, %lu B arena\n",
                           slot->path, (int)task_id,
                           (unsigned long)slot->image_len,
                           (unsigned long)ARKRTOS_ARKVM_ARENA_BYTES);
    return 0;

fail:
    arkrtos_spin_lock_irqsave(&g_arkvm_lock, &irq);
    slot->state     = ARKVM_ST_FREE;
    slot->task_id   = 0;
    slot->image_len = 0u;
    g_arkvm_busy    = 0u;
    arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
    return -1;
}

static int32 arkvm_stop(arkrtos_arkvm_slot_t *slot)
{
    uint32 irq;
    int32 task_id = slot->task_id;

    if(task_id <= 0) { return -1; }
    arkrtos_loader_halt_image((uint32)task_id);

    arkrtos_spin_lock_irqsave(&g_arkvm_lock, &irq);
    slot->state    = ARKVM_ST_FREE;
    slot->task_id  = 0;
    slot->svc_inst = -1;
    arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
    return 0;
}

/* ---------------------------------------------------------------- shell */

static int arkvm_cmd_run(int argc, char *argv[])
{
    static char path[ARKVM_PATH_MAX];
    uint32 abi = ARKVM_ABI_ARKVM;
    int i = 2;

    /* 选项只允许出现在路径之前，用 "--" 收尾；第一个非选项就是路径，
     * 之后的全部原样当应用参数（应用自己的 -x 不会被这里吃掉）。 */
    while((i < argc) && (argv[i][0] == '-'))
    {
        if(arkvm_str_eq(argv[i], "--linux"))
        {
#if ARKVM_NO_LINUX
            /* 裁档构建（-DARKVM_NO_LINUX=1）里 Linux 号表根本没编进来，核心
             * 会把这种镜像判成 IMG_ERR_PARAM。在这里先拦住，是因为「读完整份
             * 镜像再报参数错」会让人以为是文件坏了；真正的原因是这份固件不带
             * Linux 人格。要跑 --linux 就换成不裁档的构建。 */
            ARKRTOS_CONSOLE_PRINTF("vm run: --linux not available in this build"
                                   " (ARKVM_NO_LINUX=1)\n");
            return 1;
#else
            abi = ARKVM_ABI_LINUX;
            i++;
            continue;
#endif
        }
        if(arkvm_str_eq(argv[i], "--"))
        {
            i++;
            break;
        }
        ARKRTOS_CONSOLE_PRINTF("vm run: unknown option '%s'\n", argv[i]);
        return 1;
    }
    if(i >= argc)
    {
        ARKRTOS_CONSOLE_PRINTF("usage: vm run [--linux] <path.arkvm> [args...]\n");
        return 1;
    }
    if(arkvm_resolve(argv[i], path, (uint32)sizeof(path)) != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("vm run: %s: path too long\n", argv[i]);
        return 1;
    }
    return (arkvm_start(path, abi, argc - i, &argv[i]) == 0) ? 0 : 1;
}

/**
* @brief `vm info`：这层解释器是从哪份 ark_vm 来的、装的是什么 ABI
* @details 版本与 commit 由 tools/sync_arkvm.py 写进 arkrtos_arkvm_sync.h，
*          这里只读——手工维护那串数字必然过期（softbus 已出过一次假版本号）。
*          guest ABI 与镜像自述的 abi 不是一回事：前者是解释器能执行的容器
*          格式号，后者是运行期人格（arkvm / linux）。
*/
static int arkvm_cmd_info(void)
{
    ARKRTOS_CONSOLE_PRINTF("ark_vm %s (%s%s) guest-abi=%d\n",
                           ARKRTOS_ARKVM_VERSION,
                           ARKRTOS_ARKVM_COMMIT,
                           (ARKRTOS_ARKVM_DIRTY != 0) ? "+dirty" : "",
                           (int)ARKRTOS_ARKVM_ABI_VERSION);
    ARKRTOS_CONSOLE_PRINTF("  arena=%lu B stack=%lu B slots=%u image-max=%lu B\n",
                           (unsigned long)ARKRTOS_ARKVM_ARENA_BYTES,
                           (unsigned long)ARKRTOS_ARKVM_STACK_BYTES,
                           (unsigned)ARKRTOS_ARKVM_MAX,
                           (unsigned long)ARKRTOS_ARKVM_IMAGE_MAX);
    /* 人格位图：这一份固件的解释器能执行哪几种容器自述 ABI。裁档时
     * --linux 会被拒装，所以必须在这里看见 off，而不是靠试跑才发现。 */
    ARKRTOS_CONSOLE_PRINTF("  personalities: arkvm=on linux=%s\n",
                           (ARKVM_NO_LINUX != 0) ? "off (trimmed)" : "on");
    return 0;
}

static int arkvm_cmd_list(void)
{
    uint32 i;
    uint32 n = 0u;

    for(i = 0u; i < ARKRTOS_ARKVM_MAX; i++)
    {
        arkrtos_arkvm_slot_t *slot = &g_arkvm_slot[i];
        if(slot->state == ARKVM_ST_FREE) { continue; }
        ARKRTOS_CONSOLE_PRINTF("  [%lu] %-6s task %d  %s\n",
                               (unsigned long)i,
                               (slot->state == ARKVM_ST_RUN) ? "run" : "load",
                               (int)slot->task_id, slot->path);
        n++;
    }
    if(n == 0u)
    {
        ARKRTOS_CONSOLE_PRINTF("  no VM instance running (limit %u)\n",
                               (unsigned)ARKRTOS_ARKVM_MAX);
    }
    return 0;
}

static int arkvm_cmd_kill(int argc, char *argv[])
{
    uint32 want = 0u;
    uint32 i;
    int matched = 0;

    if(argc < 3) { want = 0u; }
    else
    {
        /* 接受两种写法：实例编号（0 起，同 vm list 的 [n]）或任务号。
         * 先按编号找，找不到再按任务号找——两者都不中才报错。 */
        for(i = 0u; argv[2][i] != '\0'; i++)
        {
            if((argv[2][i] < '0') || (argv[2][i] > '9')) { want = 0xFFFFFFFFu; break; }
            want = want * 10u + (uint32)(argv[2][i] - '0');
        }
    }

    for(i = 0u; i < ARKRTOS_ARKVM_MAX; i++)
    {
        arkrtos_arkvm_slot_t *slot = &g_arkvm_slot[i];
        if(slot->state == ARKVM_ST_FREE) { continue; }
        if((argc < 3) || (want == i) || ((want != 0xFFFFFFFFu) && ((int32)want == slot->task_id)))
        {
            matched = 1;
            if(arkvm_stop(slot) == 0)
            {
                ARKRTOS_CONSOLE_PRINTF("vm: stopped [%lu]\n", (unsigned long)i);
            }
            if(argc >= 3) { break; }
        }
    }
    if(matched == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("vm kill: no such instance\n");
        return 1;
    }
    return 0;
}

static int arkvm_cmd_stat(void)
{
    arkrtos_arkvm_slot_t *slot = arkvm_running_slot();
    if(slot == 0)
    {
        ARKRTOS_CONSOLE_PRINTF("vm stat: nothing running\n");
        return 1;
    }
    /* blocks/wakes 是 M3 阻塞语义的两个读数：blocks = 服务回过几次 EAGAIN
     * （每次都让出过 CPU），wakes = 其中最终等到资源的次数。
     * 前者涨而后者不涨 = 一直在等；两者都涨 = 真的等到过。 */
    ARKRTOS_CONSOLE_PRINTF("  %s: task %d abi=%s insns=%lu loads=%lu stores=%lu "
                           "ecalls=%lu traps=%lu blocks=%lu wakes=%lu\n",
                           slot->path, (int)slot->task_id,
                           (slot->abi == (uint8)ARKVM_ABI_LINUX) ? "linux" : "arkvm",
                           (unsigned long)slot->vm.st.insns,
                           (unsigned long)slot->vm.st.loads,
                           (unsigned long)slot->vm.st.stores,
                           (unsigned long)slot->vm.st.ecalls,
                           (unsigned long)slot->vm.st.traps,
                           (unsigned long)slot->vm.st.blocks,
                           (unsigned long)slot->vm.st.wakes);
    return 0;
}

int arkrtos_arkvm_shell_cmd(int argc, char *argv[])
{
    if(argc < 2)
    {
        ARKRTOS_CONSOLE_PRINTF("usage: vm run [--linux] <path> [args] | vm list "
                               "| vm kill [n] | vm stat | vm info\n");
        return 1;
    }
    if(arkvm_str_eq(argv[1], "run"))  { return arkvm_cmd_run(argc, argv); }
    if(arkvm_str_eq(argv[1], "list")) { return arkvm_cmd_list(); }
    if(arkvm_str_eq(argv[1], "kill")) { return arkvm_cmd_kill(argc, argv); }
    if(arkvm_str_eq(argv[1], "stat")) { return arkvm_cmd_stat(); }
    if(arkvm_str_eq(argv[1], "info")) { return arkvm_cmd_info(); }
    ARKRTOS_CONSOLE_PRINTF("vm: unknown subcommand '%s'\n", argv[1]);
    return 1;
}

uint32 arkrtos_arkvm_running(void)
{
    uint32 i;
    uint32 n = 0u;
    for(i = 0u; i < ARKRTOS_ARKVM_MAX; i++)
    {
        if(g_arkvm_slot[i].state == ARKVM_ST_RUN) { n++; }
    }
    return n;
}

#endif /* ARKRTOS_USE_ARKVM */
