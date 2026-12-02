/**
* @file arkrtos_arkvm.c
* @brief ark_vm 在 Ark RTOS 上的端口 + 实例管理 + shell 命令
* @details 结构（与 MiniApp 同构，但执行体不同）：
*
*             shell 任务               VM 任务（内核任务，非特权由 Kconfig 决定）
*             ----------               --------------------------------------
*             vm run <path>  ──读文件──>  装载 .arkvm → 逐片 arkvm_run(4096)
*             实例表 slot.state=RUN      每片返回后由节拍抢占，shell 照常可用
*             vm kill  ──halt_image──>   任务被硬停；slot 由 kill 侧清
*
*          arena / 栈 / 镜像缓冲全是静态内存：这套端口的意义是"没有堆也能跑"，
*          板上 RAM 不够就把 ARKRTOS_ARKVM_ARENA_BYTES 调小或直接关档。
*
*          隔离边界（必须写清楚，免得被当成硬件沙箱）：guest 只能碰 arena 里的
*          base_va..base_va+size；越界由 core 的边界检查报 load-oob/store-oob。
*          解释器自身没有内存错误时，guest 摸不到内核；有内存错误时，它和内核
*          在同一个地址空间里 —— 所以这是逻辑沙箱，不是 MMU/MPU 级隔离。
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
#include "arkvm_amalgam.h"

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
    int32  task_id;
    uint32 exit_code;
    uint8  faulted;
    uint8  boot_argc;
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
    (void)ctx; (void)sub; (void)args;
    if(out != 0) { *out = 0u; }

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
    (void)ctx; (void)insns_done;
#if (ARKRTOS_USE_LINUX_SCHED == 1)
    arkrtos_task_yield_internal();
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

static int32 arkvm_start(const char *path, int argc, char **argv)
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
    slot->task_id   = 0;
    slot->faulted   = 0u;
    slot->exit_code = 0u;
    slot->image_len = 0u;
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

    rc = arkrtos_vfs_read_file(slot->path, g_arkvm_image,
                               (uint32)ARKRTOS_ARKVM_IMAGE_MAX, &n);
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
    slot->state   = ARKVM_ST_FREE;
    slot->task_id = 0;
    arkrtos_spin_unlock_irqrestore(&g_arkvm_lock, irq);
    return 0;
}

/* ---------------------------------------------------------------- shell */

static int arkvm_cmd_run(int argc, char *argv[])
{
    static char path[ARKVM_PATH_MAX];

    if(argc < 3)
    {
        ARKRTOS_CONSOLE_PRINTF("usage: vm run <path.arkvm> [args...]\n");
        return 1;
    }
    if(arkvm_resolve(argv[2], path, (uint32)sizeof(path)) != 0)
    {
        ARKRTOS_CONSOLE_PRINTF("vm run: %s: path too long\n", argv[2]);
        return 1;
    }
    return (arkvm_start(path, argc - 2, &argv[2]) == 0) ? 0 : 1;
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
    ARKRTOS_CONSOLE_PRINTF("  %s: task %d insns=%lu loads=%lu stores=%lu ecalls=%lu traps=%lu\n",
                           slot->path, (int)slot->task_id,
                           (unsigned long)slot->vm.st.insns,
                           (unsigned long)slot->vm.st.loads,
                           (unsigned long)slot->vm.st.stores,
                           (unsigned long)slot->vm.st.ecalls,
                           (unsigned long)slot->vm.st.traps);
    return 0;
}

int arkrtos_arkvm_shell_cmd(int argc, char *argv[])
{
    if(argc < 2)
    {
        ARKRTOS_CONSOLE_PRINTF("usage: vm run <path> [args] | vm list | vm kill [n] | vm stat\n");
        return 1;
    }
    if(arkvm_str_eq(argv[1], "run"))  { return arkvm_cmd_run(argc, argv); }
    if(arkvm_str_eq(argv[1], "list")) { return arkvm_cmd_list(); }
    if(arkvm_str_eq(argv[1], "kill")) { return arkvm_cmd_kill(argc, argv); }
    if(arkvm_str_eq(argv[1], "stat")) { return arkvm_cmd_stat(); }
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
