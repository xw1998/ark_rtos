/**
* @brief Ark RTOS 任务调度与系统调用分发实现
* @details 实现任务调度器、上下文切换的 C 侧逻辑、SVC 系统调用分发，以及任务控制接口。
*          中断入口（SysTick_Handler/HardFault_Handler）在 board/ 中实现，
*          它们最终调用本文件的 arkrtos_kernel_tick_handler / arkrtos_hardfault_handler。
*          微秒级延时由 port 层 arkrtos_port_delay_us() 实现，依赖系统主频 SystemCoreClock。
* @author xw
* @date 2026.05.03
*/

#include "arkrtos_cfg.h"
#include "arkrtos_log.h"
#include "arkrtos_shell.h"
#include "arkrtos_task.h"
#include "arkrtos_guard.h"
#if (ARKRTOS_USE_SWAP_ROLLBACK == 1)
#include "arkrtos_swap_rollback.h"
#endif
#include "arkrtos_event.h"
#include "arkrtos_hal.h"
#include "arkrtos_dev.h"
#include "arkrtos_sync.h"
#include "arkrtos_def.h"
#include "arkrtos_config.h"
#include "arkrtos_mq.h"
#include "arkrtos_sbuf.h"
#include "arkrtos_mempool.h"
#include "arkrtos_trace.h"
#include "arkrtos_timer.h"
#include "arkrtos_tickless.h"
#include "arkrtos_rt.h"
#include "arkrtos_fault.h"
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
#include "arkrtos_smp_symmetric.h"   /* BKL 与每核"正在跑谁" */
#endif
#include "arkrtos_ptable.h"
#include "arkrtos_mpu.h"
#include "arkrtos_linux_abi.h"
#include "arkrtos_elf.h"            /* 退出码当场落进装载台账 */
#include "arkrtos_loader.h"
#include "arkrtos_kernel_check.h"   /* shared SVC pointer checks */
#include "arkrtos_fi.h"             /* 故障注入 hook（SEC-G16） */
#include "arkrtos_net.h"            /* SVC 0x1E network service */
#if (ARKRTOS_USE_SMP_SCHED == 1)
#include "arkrtos_smp_sched.h"     /* 调度分核：CPU0 侧回收与一致性跳过 */
#endif
#include "arkrtos_eset.h"           /* SVC 0x21 32-bit event set */
#include "arkrtos_waitmulti.h"      /* SVC 0x22 multi-object probe */
#if (ARKRTOS_USE_APP_IRQ == 1)
#include "arkrtos_irq.h"        /* SVC 0x24 App-registered interrupt */
#endif
#include "arkrtos_fs.h"    /* SVC 0x1C user file service */
#include "arkrtos_vfs.h"   /* SVC 0x1C sub 11..17: the VFS namespace face */
#if ARKRTOS_HW_SAFE
#include "arkrtos_hwsafe.h"   /* App-crash hardware safe-state ("will") mechanism */
#endif
#include "arkrtos_mini.h"   /* SVC 0x18 子命令：小程序装载/停止 */
#include "arkrtos_apprun.h"  /* 板上直跑：任务退出时还窗 */
#if (ARKRTOS_USE_FLASHAPP == 1)
#include "arkrtos_flashapp.h"  /* flash app: return the data window on task exit */
#endif
#include "arkrtos_partition.h"    /* 用户可见内存窗口（共享区/App RAM/驱动 RAM/固件区） */
#include "arkrtos_ushell_upcall.h"  /* SEC-G08：SVC 0x23 upcall 返回通道 */

/* ------------------------------------------------------------------
 * 用户指针校验（SVC 可信边界）
 * SVC 分发把用户寄存器里的值直接当指针解引用（参数块、消息缓冲区、
 * 设备名、定时器回调……），不做校验时用户态可借这些接口读写内核任意地址、
 * 或让内核在特权态执行任意函数。
 * 这里按“地址必须落在用户可见窗口内”做最低限度校验：
 *   RAM 窗口：SHARE / SLOT_RAM（镜像 RAM 池，可写缓冲区允许的范围）
 *   固件窗口：IMAGE_POOL（用户代码与只读常量所在）
 * 内核 RAM（任务表、内核栈）与内核 Flash 一律拒绝。
 * ------------------------------------------------------------------ */
static uint8 arkrtos_kernel_in_window(unsigned long start, unsigned long end,
                                     unsigned long base, unsigned long size)
{
    unsigned long limit = base + size;

    if(limit <= base)                   /* 分区宏异常时不要误放行 */
    {
        return 0u;
    }
    return ((start >= base) && (end <= limit)) ? 1u : 0u;
}

/* Set only while arkrtos_shell_ext_trampoline() runs an App callback; see the
 * trampoline in arkrtos_shell.c for the reasoning. */
uint32 arkrtos_kernel_ushell_active = 0;

static uint8 arkrtos_kernel_ptr_ram_ok(const void *p, uint32 len)
{
    unsigned long start = (unsigned long)p;
    unsigned long end   = start + (unsigned long)len;

    if(p == 0 || end < start)           /* 空指针或长度回绕 */
    {
        return 0u;
    }
    if(arkrtos_kernel_ushell_active != 0u)
    {
        /* An App shell callback is running on the kernel shell task stack, so
         * its buffers are in kernel RAM and match none of the user windows.
         * Accept them for the duration of the call, otherwise print / log /
         * queue services invoked from the callback would all be rejected. */
        return 1u;
    }
    if(arkrtos_kernel_in_window(start, end, SHARE_RAM_BASE, SHARE_RAM_SIZE) != 0u)
    {
        return 1u;
    }
    if(arkrtos_kernel_in_window(start, end, SLOT_RAM_BASE, SLOT_RAM_TOTAL) != 0u)
    {
        return 1u;
    }
#if (ARKRTOS_USE_ELF == 1)
    /* ELF 程序窗口也是"用户可见 RAM"：
     * 装载器把程序放在 SLOT_RAM 之外的用户页里（LA64 = 0x02000000 的 2 MB
     * PLV3 窗口），它的栈和 .data 就在那里。少了这一条，程序每次带参数块
     * 调 SVC 都会被判"指针非法"返回 -1——而这不是安全问题，是漏认了一块
     * 本来就属于用户的内存。窗口边界由板级给出，与装载器同一对宏，
     * 装载器往外写不了、这里也不会放进内核 RAM。 */
    if(arkrtos_kernel_in_window(start, end, ARKRTOS_ELF_WINDOW_BASE,
                                ARKRTOS_ELF_WINDOW_SIZE) != 0u)
    {
        return 1u;
    }
#endif
    return 0u;
}

static uint8 arkrtos_kernel_ptr_flash_ok(const void *p, uint32 len)
{
    unsigned long start = (unsigned long)p;
    unsigned long end   = start + (unsigned long)len;

    if(p == 0 || end < start)
    {
        return 0u;
    }
    if(arkrtos_kernel_ptr_ram_ok(p, len) != 0u)
    {
        return 1u;
    }
    if(arkrtos_kernel_in_window(start, end, IMAGE_POOL_BASE, IMAGE_POOL_SIZE) != 0u)
    {
        return 1u;
    }
    return 0u;
}

/* SVC 参数块（sub-cmd + 参数数组）必须位于用户可见 RAM */
uint8 arkrtos_kernel_svc_args_ok(const void *p, uint32 len)
{
    return arkrtos_kernel_ptr_ram_ok(p, len);
}

/* 消息缓冲区：字数必须在 [1, ARKRTOS_MQ_MSG_WORDS] 内，且整块位于用户可见 RAM */
static uint8 arkrtos_kernel_mq_buf_ok(const void *p, int32 len_words)
{
    if(len_words <= 0 || len_words > ARKRTOS_MQ_MSG_WORDS)
    {
        return 0u;
    }
    return arkrtos_kernel_ptr_ram_ok(p, (uint32)len_words * 4u);
}

/* 名字类参数（设备名/信号量名/互斥锁名/消息队列名/定时器名/事件名）：
 * 内核最多读 len 字节（含 NUL），字符串常量通常在用户固件区，
 * 因此按“RAM 窗口 + 用户固件窗口”判定。
 * len 必须按目标对象名字段的真实大小给出：事件名是 char[16]（最多读 15 字节），
 * 其余对象是 char[8]。统一按 8 校验会让事件名有 7 个字节落在校验窗口之外。 */
uint8 arkrtos_kernel_user_name_ok(const void *p, uint32 len)
{
    return arkrtos_kernel_ptr_flash_ok(p, len);
}

/* 定时器回调：必须落在调用者自身的固件区内。
 * 原判定只要求“不是内核 Flash”，于是某个 App 可以把回调指向驱动池或另一个
 * App 的槽位——等于借内核特权态去执行别人安装的代码。 */
static uint8 arkrtos_kernel_cb_own_region_ok(const void *p)
{
    arkrtos_task_t *p_tsk = arkrtos_task_get_current();
    unsigned long start;

    if(p == 0)
    {
        return 0u;
    }

    if((p_tsk != 0) && (p_tsk->rom_size != 0u))
    {
        start = (unsigned long)p;
        return ((start >= p_tsk->rom_start) &&
                (start < (p_tsk->rom_start + p_tsk->rom_size))) ? 1u : 0u;
    }

    /* 内核自身任务没有独立固件区（rom_size==0）：退回“用户可见代码区”判定 */
    return arkrtos_kernel_ptr_flash_ok(p, 2u);
}

/* 公开版：内核即将跳转执行的代码指针（回调 / 中断处理器入口）必须落在
 * 调用者自己的固件窗口内。复用上面那条判据，不让「窗口判断」在第二个
 * 地方被重写、然后慢慢和这里对不上。App 注册中断（SVC 0x24）用它挡
 * 「处理器指向内核 Flash / 别的 App 槽位」。 */
uint8 arkrtos_kernel_user_code_own_ok(const void *p)
{
    return arkrtos_kernel_cb_own_region_ok(p);
}

/* 设备读写缓冲区：长度必须为正，且整块落在用户可见 RAM 内。
 * 不校验时调用者能让内核向任意地址写入（dev_read）、
 * 或把任意地址的内容读出来送给外设（dev_write）。 */
/* Stack window handed to a user thread. The whole [base, base+size) range has
 * to sit inside the caller's own RAM window - the one the loader recorded for
 * this task - otherwise a thread could be given a stack that overlaps the
 * kernel stack or a neighbour App and quietly corrupt it.
 * arkrtos_kernel_ushell_active is honoured for the same reason it is honoured
 * everywhere else: an App shell callback runs on the kernel shell stack. */
static uint8 arkrtos_kernel_cb_own_ram_ok(const void *p, uint32 len)
{
    arkrtos_task_t *p_tsk = arkrtos_task_get_current();
    unsigned long start = (unsigned long)p;
    unsigned long end   = start + (unsigned long)len;

    if((p == 0) || (len == 0u) || (end < start))
    {
        return 0u;
    }
    if(p_tsk == 0)
    {
        return 0u;
    }
    if(arkrtos_kernel_ushell_active != 0u)
    {
        return 1u;
    }
    if(p_tsk->ram_size == 0u)
    {
        /* No user window was ever recorded for this task: nothing to donate. */
        return 0u;
    }
    return arkrtos_kernel_in_window(start, end, p_tsk->ram_start, p_tsk->ram_size);
}

uint8 arkrtos_kernel_dev_buf_ok(const void *p, int32 len)
{
    if(len <= 0)
    {
        return 0u;
    }
    return arkrtos_kernel_ptr_ram_ok(p, (uint32)len);
}

/* User read only buffer: the whole range sits either in the user visible RAM
 * or inside the caller's own firmware window. Used by the paths where the
 * kernel only READS the bytes (print / log / feed a device), so read only
 * string literals are legal and the feature matches its documented contract.
 * Paths where the kernel WRITES into the buffer (dev_read) must keep using
 * arkrtos_kernel_dev_buf_ok below. */
uint8 arkrtos_kernel_user_ro_ok(const void *p, uint32 len)
{
    const char *s = (const char *)p;

    if(len == 0u)
    {
        return 0u;
    }
    if(arkrtos_kernel_ptr_ram_ok(p, len) != 0u)
    {
        return 1u;
    }
    if(arkrtos_kernel_cb_own_region_ok(p) == 0u)
    {
        return 0u;
    }
    return arkrtos_kernel_cb_own_region_ok((const void *)&s[len - 1u]);
}

/* 驱动回调表：表本身位于用户可见 RAM，5 个回调指针必须落在用户代码区。
 * （这挡不住“用自己的代码提权”，但能挡住内核跳到内核 Flash 执行。） */
static uint8 arkrtos_kernel_dev_drv_ok(const arkrtos_dev_drv_t *drv)
{
    if(drv == 0)
    {
        return 0u;
    }
    if(arkrtos_kernel_ptr_ram_ok(drv, (uint32)sizeof(arkrtos_dev_drv_t)) == 0u)
    {
        return 0u;
    }
    if((drv->drv_open != 0) &&
       (arkrtos_kernel_ptr_flash_ok((const void *)drv->drv_open, 2u) == 0u))
    {
        return 0u;
    }
    if((drv->drv_close != 0) &&
       (arkrtos_kernel_ptr_flash_ok((const void *)drv->drv_close, 2u) == 0u))
    {
        return 0u;
    }
    if((drv->drv_read != 0) &&
       (arkrtos_kernel_ptr_flash_ok((const void *)drv->drv_read, 2u) == 0u))
    {
        return 0u;
    }
    if((drv->drv_write != 0) &&
       (arkrtos_kernel_ptr_flash_ok((const void *)drv->drv_write, 2u) == 0u))
    {
        return 0u;
    }
    if((drv->drv_ctrl != 0) &&
       (arkrtos_kernel_ptr_flash_ok((const void *)drv->drv_ctrl, 2u) == 0u))
    {
        return 0u;
    }
    return 1u;
}


int32 arkrtos_thread_create_internal(void (*entry)(void), uint32 *stack_bottom,
                                   uint32 stack_size, uint8 priority, uint32 period_ms)
{
    /* The entry point must be the caller's own code, never the kernel's and
     * never another App's image. */
    if(arkrtos_kernel_cb_own_region_ok((const void *)entry) == 0u)
    {
        return ARKRTOS_TASK_ERR_ENTRY;
    }
    /* The stack must be RAM the caller owns. */
    if(arkrtos_kernel_cb_own_ram_ok((const void *)stack_bottom, stack_size) == 0u)
    {
        return ARKRTOS_TASK_ERR_STACK;
    }
    /* 255 is the scheduler's "no candidate" sentinel, so a task carrying it
     * would never be picked. Refuse instead of silently clamping. */
    if(priority >= 255u)
    {
        return ARKRTOS_TASK_ERR_PRIORITY;
    }
#if (ARKRTOS_USE_FAULT_INJECT == 1)
    /* 定点注入：这一次创建按失败返回，槽位一个都不占 —— 用注入证明
     * "创建失败不泄漏资源"这条约定，而不是靠读代码相信它。 */
    if(arkrtos_fi_inject(ARKRTOS_FI_KIND_TASK) != 0u)
    {
        return 0;
    }
#endif
    {
        int32 tid = arkrtos_task_register(entry, stack_bottom, stack_size, priority, period_ms);

        /* A thread belongs to the task that created it: same code window,
         * same memory window, same privilege. Registration alone would leave
         * it with the kernel-task defaults - kernel flash plus the whole chip
         * RAM, privileged - which is the opposite of what an App thread may
         * have. The two checks above already proved that the entry point and
         * the stack live in the creator's own windows, so the inherited window
         * always contains them. */
        if((tid > 0) && (arkrtos_current_task_id > 0))
        {
            arkrtos_task_t *p_src = &arkrtos_task_table[arkrtos_current_task_id - 1];
            arkrtos_task_t *p_dst = &arkrtos_task_table[tid - 1];

            p_dst->rom_start = p_src->rom_start;
            p_dst->rom_size  = p_src->rom_size;
            p_dst->ram_start = p_src->ram_start;
            p_dst->ram_size  = p_src->ram_size;
            p_dst->is_priv   = p_src->is_priv;

            arkrtos_mpu_build_task(p_dst);
        }
        if(tid > 0)
        {
            /* Same 0-based slot numbering as the switch / wait events, so the
             * host resolves every one of them through arkrtos_task_table. */
            mdk_trace_arkrtos_task_create((uint32_t)(tid - 1), (uint32_t)(arkrtos_uptr_t)entry);
        }
        return tid;
    }
}

int32 arkrtos_thread_self_internal(void)
{
    return (arkrtos_current_task_id > 0) ? arkrtos_current_task_id : 0;
}

void arkrtos_thread_exit_internal(void)
{
    if(arkrtos_current_task_id > 0)
    {
        mdk_trace_arkrtos_task_exit((uint32_t)(arkrtos_current_task_id - 1));
    }
    /* Self kill: the scheduler drops the task and switches away for good. */
    arkrtos_task_kill_internal();
}

#if (ARKRTOS_USE_EXIT_CODE == 1)
/* U-8：带退出码的自杀。退出码先落进 TCB 再 kill。TCB 里的字段只是兜底：
 * 任务号会被复用，任何「事后按号回读」都可能读到后来者的码，所以这里当场
 * 回调装载台账（arkrtos_elf_note_task_exit）。回调是纯记账，不睡眠不调度，
 * 不会在切换路径上引入新的时序依赖。 */
void arkrtos_thread_exit_code_internal(int32 code)
{
    int32 id = arkrtos_current_task_id;

    if((id > 0) && (id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        arkrtos_task_table[id - 1].exit_code = code;
        arkrtos_task_table[id - 1].exit_code_set = 1u;
        /* 当场交给装载台账：任务号会被复用，等下一次轮询再按号去 TCB 读，
         * 读到的可能是占下这个号的后来者的码（见 arkrtos_elf.h）。 */
        arkrtos_elf_note_task_exit(id, code);
    }
    arkrtos_thread_exit_internal();
}

void arkrtos_thread_exit_signal_internal(int32 sig)
{
    int32 id = arkrtos_current_task_id;

    /* 先置标志，再走上面那条「记码 + 落账 + 退出」的路：note_task_exit 会
     * 从 TCB 读 exit_by_signal 一起记进装载台账，顺序反了就记不到。 */
    if((id > 0) && (id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        arkrtos_task_table[id - 1].exit_by_signal = 1u;
    }
    arkrtos_thread_exit_code_internal((int32)(128 + sig));
}

int32 arkrtos_task_exit_code(int32 task_id, int32 *p_code)
{
    if((task_id <= 0) || (task_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return 0;
    }
    if(arkrtos_task_table[task_id - 1].exit_code_set == 0u)
    {
        return 0;
    }
    if(p_code != 0)
    {
        *p_code = arkrtos_task_table[task_id - 1].exit_code;
    }
    return 1;
}
#endif /* ARKRTOS_USE_EXIT_CODE */

volatile uint32 arkrtos_interrupt_nest = 0;
uint32 arkrtos_kernel_tick = 0;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/* 每核一份"当前任务"，见 arkrtos_task.h 的说明。初值全是 0：CPU0 上 0 是
 * 空闲任务（与本文件的单核语义一致）；次核在跑第一个任务之前会被显式写成
 * -1（见 arkrtos_smp_symmetric.c 的 idle 初始化），不会把 0 误当成"正在
 * 跑 CPU0 的空闲任务"。 */
int32  arkrtos_current_task_id_cpu[ARKRTOS_CPU_NUM] = { 0 };
#else
int32  arkrtos_current_task_id = 0;
#endif
/* DIAG: number of times a self-killing task came back from
 * ARKRTOS_SWITCH_TASK() (i.e. the switch did not happen and the
 * task entry is about to return into nothing). 0 in healthy runs. */
volatile uint32 arkrtos_kill_ret_cnt = 0u;
#if (ARKRTOS_USE_SCHED_LOCK == 1)
/* 调度器锁嵌套计数：>0 表示**本核**禁止任务切换（arkrtos_sched_lock/unlock
 * 维护）。对称档每核一份，理由见 arkrtos_task.h 的说明（2026-12-08 根因）。 */
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
volatile uint32 arkrtos_sched_lock_nest_cpu[ARKRTOS_CPU_NUM] = { 0 };
#else
volatile uint32 arkrtos_sched_lock_nest = 0;
#endif
#endif

#if (ARKRTOS_USE_CPU_LOAD == 1)
uint16 arkrtos_cpu_load_counter = 0;
uint16 arkrtos_cpu_busy_ticks = 0;   /* busy ticks of the last 1024-tick window */
uint32 arkrtos_idle_ticks = 0;       /* cumulative ticks the idle task was on the CPU */
#endif

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/* 每核一份空闲任务的现场：两颗核可以同时各跑各的空闲任务，所以"空闲
 * 任务的栈指针"不能是一份全局变量。CPU0 仍然用 [0]。 */
static unsigned long arkrtos_idle_stack_ptr_cpu[ARKRTOS_CPU_NUM];
#define arkrtos_idle_stack_ptr  (arkrtos_idle_stack_ptr_cpu[arkrtos_port_cpu_id()])
#else
static unsigned long arkrtos_idle_stack_ptr = 0;
#endif

static void arkrtos_sched_tick_sweep(void);
#if (ARKRTOS_USE_SCHED_DEADLINE == 1)
static void arkrtos_dl_tick(void);
#endif
static void arkrtos_task_recover_mark(int32 task_id);
static void arkrtos_task_recover_pending(void);


#if ARKRTOS_SCHED_STAT_ENABLED
/* 统计符号定义在 arkrtos_trace.c（可观测性模块），这里只做本地声明 */
extern volatile uint32 arkrtos_sched_stat_n;
extern volatile uint32 arkrtos_sched_stat_sum;
extern volatile uint32 arkrtos_sched_stat_min;
extern volatile uint32 arkrtos_sched_stat_max;
extern void arkrtos_sched_stat_close(uint32 t0);
#define ARKRTOS_SCHED_STAT_BEGIN()   uint32 stat_t0__ = arkrtos_trace_last_cycles()
#define ARKRTOS_SCHED_STAT_END()     arkrtos_sched_stat_close(stat_t0__)
#else
#define ARKRTOS_SCHED_STAT_BEGIN()   do { } while(0)
#define ARKRTOS_SCHED_STAT_END()     do { } while(0)
#endif

#if (ARKRTOS_USE_ELF == 1)
/* T139：shell exec 30 s 窗口看门狗的节拍检查（定义在 arkrtos_task_wakeup_internal 之后）。 */
static void arkrtos_exec_watch_tick(void);
#endif

/* tickless：长节拍睡满之后，这一次中断要补发多拍。
 * 包装只做"这次该算几拍"的结账，节拍体原样留在 arkrtos_kernel_tick_body() 里；
 * 关闭 tickless 时两者合回一个函数，行为与体积都不变。 */
#if (ARKRTOS_USE_TICKLESS == 1)
static void arkrtos_kernel_tick_body(void);

/* 补发 n 拍：只跑节拍体，不再结账。
 * tickless 提前唤醒时用它把"过去"的整拍一次补上；不要在普通路径里
 * 拿它替代 tick_handler，否则结账就被绕过去了。 */
void arkrtos_kernel_tick_ticks(uint32 n)
{
    uint32 i;

    for(i = 0u; i < n; i++)
    {
        arkrtos_kernel_tick_body();
    }
}

void arkrtos_kernel_tick_handler(void)
{
    uint32 n = arkrtos_tickless_wake_ticks();

    arkrtos_kernel_tick_ticks((n == 0u) ? 1u : n);
}

static void arkrtos_kernel_tick_body(void)
#else
void arkrtos_kernel_tick_handler(void)
#endif
{
    #if (ARKRTOS_USE_RTSTAT == 1)
    arkrtos_rt_tick_enter();
    #endif
#if (ARKRTOS_USE_FAULT_INJECT == 1)
    /* 定点注入：这一次节拍照样跑完（守卫、定时器、调度都按这一拍结算），
     * 只有墙上的时间少走一拍。要发现它，得靠第二路时钟（selftest 的
     * clock 项）或外部观测 —— 这正是注入想证明的诊断覆盖。 */
    if(arkrtos_fi_inject(ARKRTOS_FI_KIND_TICK) == 0u)
    {
        arkrtos_kernel_tick++;
    }
#else
    arkrtos_kernel_tick++;
#endif

    /* Guard first: it records which task was on the CPU when this tick
     * fired, and every service period decides whether the watchdog gets
     * fed. Placed before the scheduler work so the evidence describes the
     * context that was preempted, not the one that is about to run. */
    arkrtos_guard_tick();
#if (ARKRTOS_USE_SWAP_ROLLBACK == 1)
    /* 换代判定紧跟在契约结算之后：这一拍刚记下的 miss 就是判据，早一拍读到的
     * 还是上一拍的数。判定只置标志，重启在任务上下文的 service() 里做。 */
    arkrtos_swap_rollback_tick();
#endif
    #if (ARKRTOS_USE_STACK_GUARD == 1)
    /* 启动/idle 上下文不是任务槽位，走不了 per-task 守卫；它同样在跑内核
     * 陷阱链（见 arkrtos_task.h 的 watch_context 注释），所以单独守。 */
    arkrtos_stack_guard_check_context();
    #endif
    #if (ARKRTOS_USE_CPU_LOAD == 1)
    /* sample the preempted context BEFORE switching tasks: count this tick */
    /* as busy only when a real task was on the CPU (idle = task id 0) */
    if(arkrtos_current_task_id > 0)
    {
        arkrtos_cpu_load_counter++;
    }
    else
    {
        arkrtos_idle_ticks++;
    }
    #endif
    #if (ARKRTOS_USE_TIMER == 1)
    /* 软定时器倒计时与到期唤醒（不在中断里执行用户回调） */
    arkrtos_timer_tick_handler();
    #endif

    /* 延时链到期处理：只处理链头已经到期的节点（通常是 0 个），
     * 不再全表扫倒计时。位置与原先等价：原先扫描发生在
     * arkrtos_timer_tick_handler() 之后（sched_next 由 PendSV 触发），
     * 现在紧接其后、切换之前，保证本拍超时唤醒的任务当拍就能被选中。 */
    #if (ARKRTOS_USE_SCHED_DEADLINE == 1)
    /* 预算结算放在延时到期与时间片之前：这一拍谁在跑，就扣谁的预算；
     * 扣光会被摘出就绪集，本拍末尾的切换决策自然把它换下去。 */
    arkrtos_dl_tick();
    #endif

#if (ARKRTOS_USE_ELF == 1)
    /* T139：shell exec 30 s 窗口看门狗——到点判定在节拍体里完成，不依赖
     * shell 任务被调度；放在延时到期与切换决策之前，本拍就能切到提权后
     * 的 shell。 */
    arkrtos_exec_watch_tick();
#endif

    arkrtos_sched_tick_sweep();

    #if (ARKRTOS_TIME_SLICE_TICKS > 0)
    /* 时间片：当前任务连续运行满 ARKRTOS_TIME_SLICE_TICKS 拍后让出同优先级队首。
     * 抢占不受片长影响：更高优先级任务就绪时位图直接给出它，本拍就切过去。 */
    if(arkrtos_current_task_id > 0)
    {
        arkrtos_task_t *p_cur = &arkrtos_task_table[arkrtos_current_task_id - 1];

        p_cur->slice_tick--;
        if(p_cur->slice_tick <= 0)
        {
            p_cur->slice_tick = (int32)ARKRTOS_TIME_SLICE_TICKS;
            arkrtos_ready_rotate(arkrtos_current_task_id - 1);
        }
    }
    #endif

    #if (ARKRTOS_USE_SMP_SCHED == 1)
    /* 调度分核：把次核这一拍已经交还的任务重新挂回 CPU0 就绪链。
     * 放在时间片结算之后、切换决策之前：本拍就能被选中，与唤醒同拍
     * 就绪的语义一致。没有待回收任务时只是一次常数判断。 */
    arkrtos_smp_sched_poll();
    #endif

    #if (ARKRTOS_USE_SCHED_LOCK == 1)
    if(arkrtos_sched_lock_nest == 0u)         /* 调度器锁定期间不触发任务切换 */
    #endif
    {
        #if (ARKRTOS_USE_FAST_TICK_SWITCH == 1)
        /* 只有确实要换任务时才拉 PendSV。没人要切换时也走一整趟异常往返纯属
         * 浪费（F427@96MHz 实测 841 cycles/拍，2kHz 节拍下约 1.7% CPU）。
         * arkrtos_sched_is_switching() 与 PendSV 用的是同一份判定
         * （都走 arkrtos_sched_next() 的 O(1) 就绪队列 + 调度锁检查），可重复调用。 */
        if(arkrtos_sched_is_switching() >= 0)
        {
            ARKRTOS_SWITCH_TASK();
        }
        #else
        ARKRTOS_SWITCH_TASK();
        #endif
    }

    #if (ARKRTOS_USE_CPU_LOAD == 1)
    /* close the window unconditionally so the snapshot stays periodic even */
    /* when the boundary tick happens to land on the idle task */
    if((arkrtos_kernel_tick & 0x3ff) == 0)
    {
        arkrtos_cpu_busy_ticks = arkrtos_cpu_load_counter;
        arkrtos_cpu_load_counter = 0;
    }
    #endif

    #if (ARKRTOS_USE_RTSTAT == 1)
    arkrtos_rt_tick_exit();
    #endif
}

/*
 * 参数块字宽守卫（U-18 剩余项，协议形状见 arkrtos_svc_abi.h）。
 *
 * 窄档（默认）：参数块仍是 32 位字数组，这一段整体不参与编译。
 * 宽档：块里每个字都是指针宽度，子命令字带 ARKRTOS_SVC_SUB_WORD 标记。
 * 宽档内核只认带标记的块 —— 窄档 App 的 32 位块若被按 8 字节解，读出来的
 * 每个参数都混进了下一个参数的高半截，是一组「看着合理」的错参数，那是
 * 最难查的一类错答案。
 *
 * 拒绝路径分两步：ok() 只回答「这块能不能按宽档解」；reject() 负责留诊断
 * 并终止调用任务。字宽不符是整档 ABI 不匹配，后面每一个 SVC 都会读错，
 * 所以不能只回 -1 让 App 在用户态死循环（那在串口上看起来就是"卡住"，
 * 和"内核没收到调用"长得一样）。终止之后 exec/wait 能观察到它结束、
 * 装载器台账能记一笔，失败是干净的。
 */
#if (ARKRTOS_SVC_WIDE_ARGS == 1)
uint8 arkrtos_kernel_svc_wide_ok(const void *p_blk)
{
    const arkrtos_svc_arg_t *p = (const arkrtos_svc_arg_t *)p_blk;

    if((arkrtos_kernel_user_ro_ok((const void *)p, (uint32)sizeof(arkrtos_svc_arg_t)) != 0u) &&
       (((unsigned long)p[0] & ARKRTOS_SVC_SUB_WORD) != 0u))
    {
        return 1u;
    }
    return 0u;
}

void arkrtos_kernel_svc_wide_reject(void)
{
    static uint32 s_warned = 0u;

    if(s_warned == 0u)
    {
        s_warned = 1u;
        ARKRTOS_LOGI("SVC", "wide-args kernel got a 32-bit param block; kernel "
                     "and app must be built with the same "
                     "ARKRTOS_USE_WIDE_SVC_ARGS");
    }
    ARKRTOS_LOGI("SVC", "wide-args ABI mismatch: task %d terminated "
                 "(it would read wrong arguments on every SVC)",
                 (int)arkrtos_current_task_id);
    if(arkrtos_current_task_id > 0)
    {
        /* 与 THREAD_SUB_KILL 同一条路径：置 INVALID、收尸、切走。 */
        arkrtos_task_kill_internal();
    }
}

#endif

/* ARKRTOS_SVC_EVENT_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_event_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    /* 先落到整数变量再转指针：直接对函数返回值强转指针会触发
     * -Wbad-function-cast（与 arkrtos_net.c 同一口径）。 */
    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_EVENT_SUB_CREATE:
            /* 事件名字段是 char[16]，校验窗口必须给到 16 字节 */
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 16u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_event_create_internal((char *)(arkrtos_uptr_t)p[1]));
            break;
        case ARKRTOS_EVENT_SUB_WAIT:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_event_wait_internal((int32)p[1], (int32)p[2]));
            break;
        case ARKRTOS_EVENT_SUB_SET:
            arkrtos_event_set_internal((int32)p[1]);
            break;
        default:
            break;
    }
}

#if (ARKRTOS_USE_ESET == 1)
/* ARKRTOS_SVC_ESET_CTRL: 32 位事件集。参数块固定 6 个字（24 字节）：
 *   p[0] 子命令；p[1] 句柄 / 名字指针；p[2] 掩码 / 指针；p[3] 选项；
 *   p[4] 结果指针；p[5] 超时（毫秒）。
 * 用户态的等待不在这里登记等待者：位是累加的，SVC 内只判条件并消费，
 * 未满足就返回 WOULDBLOCK 由用户态轮询，超时不需要回内核清账。 */
static void svc_eset_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    int32  r;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_ESET_SUB_CREATE:
            /* 事件集名字段是 char[16]，校验窗口必须给到 16 字节 */
            if(arkrtos_kernel_user_name_ok((const void *)p[1], 16u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_eset_create_internal((char *)p[1]));
            break;
        case ARKRTOS_ESET_SUB_WAIT:
            /* p[4] 是内核要写回的结果指针，绝不能落在内核 RAM/Flash 里 */
            if(arkrtos_kernel_user_ro_ok((const void *)p[4], 4u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            r = arkrtos_eset_wait_internal((int32)p[1], p[2], p[3],
                                           (uint32 *)p[4], (int32)p[5]);
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)r);
            break;
        case ARKRTOS_ESET_SUB_SET:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_eset_set_internal((int32)p[1], p[2]));
            break;
        case ARKRTOS_ESET_SUB_CLEAR:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_eset_clear_internal((int32)p[1], p[2]));
            break;
        case ARKRTOS_ESET_SUB_GET:
            if(arkrtos_kernel_user_ro_ok((const void *)p[2], 4u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_eset_get_internal((int32)p[1], (uint32 *)p[2]));
            break;
        case ARKRTOS_ESET_SUB_DELETE:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_eset_delete_internal((int32)p[1]));
            break;
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
    }
}
#endif

#if (ARKRTOS_USE_APP_IRQ == 1)
/* ARKRTOS_SVC_APP_IRQ: 未特权 App 注册中断。参数块固定 4 个字（16 字节，
 * 32 位口径；宽档按 ARKRTOS_SVC_ARG_BYTES 翻倍）：
 *   p[0] 子命令；p[1] 线号 / 结果指针；p[2] 处理器 VA；p[3] 参数。
 * 只有 PLV3 的调用者能注册：特权级证据来自 port 从 trap 帧读出的 PPLV，
 * 与 SEC-G08 的 upcall 返回同一条证据链。 */
static void svc_app_irq(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;
    uint32 plv;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_APP_IRQ_SUB_REGISTER:
            plv = arkrtos_port_svc_caller_plv(p_svc_ctx);
            ARKRTOS_SVC_RET(p_svc_ctx,
                (uint32)arkrtos_app_irq_register_internal(
                    (uint32)p[1],
                    (int (*)(int, void *))(arkrtos_uptr_t)p[2],
                    (void *)(arkrtos_uptr_t)p[3], plv));
            break;
        case ARKRTOS_APP_IRQ_SUB_UNREGISTER:
            ARKRTOS_SVC_RET(p_svc_ctx,
                (uint32)arkrtos_app_irq_unregister((uint32)p[1]));
            break;
        case ARKRTOS_APP_IRQ_SUB_STATS:
            /* p[1] 是内核要写回的结果指针：必须落在用户可见 RAM 内。 */
            if(arkrtos_kernel_user_ro_ok((const void *)p[1],
                    (uint32)sizeof(arkrtos_app_irq_stats_t)) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx,
                (uint32)arkrtos_app_irq_stats_get(
                    (arkrtos_app_irq_stats_t *)(arkrtos_uptr_t)p[1]));
            break;
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
    }
}
#endif

/* ARKRTOS_SVC_SYS_INFO: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_sys_info(void *p_svc_ctx)
{
    switch(ARKRTOS_SVC_ARG(p_svc_ctx, 0))
    {
        case ARKRTOS_SYS_SUB_TIME:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_kernel_get_time());
            break;
        #if (ARKRTOS_USE_CPU_LOAD == 1)
        case ARKRTOS_SYS_SUB_CPU_BUSY:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_kernel_get_cpu_busy_ticks());
            break;
        #endif
        case ARKRTOS_SYS_SUB_FAULT_COUNT:
            /* 故障记录条数 */
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_fault_record_count_internal());
            break;
        case ARKRTOS_SYS_SUB_FAULT_GET:
            /* 读取第 r1 条故障记录到 r2 指向的用户缓冲（3 个字） */
            {
                const arkrtos_fault_record_t *p_rec = arkrtos_fault_record_get((int32)ARKRTOS_SVC_ARG(p_svc_ctx, 1));
                unsigned long a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 2);
                uint32 *p_out = (uint32 *)a0;

                if((p_rec != 0) && (a0 != 0u))
                {
                    p_out[0] = p_rec->type;
                    p_out[1] = (uint32)p_rec->task_id;
                    p_out[2] = p_rec->tick;
                    ARKRTOS_SVC_RET(p_svc_ctx, 0);
                }
                else
                {
                    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                }
            }
            break;
        case ARKRTOS_SYS_SUB_POOL_FREE:
            /* Pool space still available for installing images. r1, when
             * non-zero, receives the longest free run so the caller can
             * tell one big hole from the same total split into pieces. */
            {
                uint32 pool_largest = 0u;
                uint32 pool_total = arkrtos_loader_pool_free(&pool_largest);
                unsigned long a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 1);
                uint32 *p_out = (uint32 *)a0;

                if(a0 != 0u)
                {
                    p_out[0] = pool_largest;
                }

                ARKRTOS_SVC_RET(p_svc_ctx, pool_total);
            }
            break;

        default:
            break;
    }
}

/* ARKRTOS_SVC_TASK_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_task_ctrl(void *p_svc_ctx)
{
    switch(ARKRTOS_SVC_ARG(p_svc_ctx, 0))
    {
        case ARKRTOS_TASK_SUB_WAIT:
            arkrtos_task_wait_internal(ARKRTOS_SVC_ARG(p_svc_ctx, 1));
            break;
        case ARKRTOS_TASK_SUB_WAIT_PERIOD:
            arkrtos_task_wait_period_internal();
            break;
        case ARKRTOS_TASK_SUB_DELAY:
            arkrtos_task_delay_internal(ARKRTOS_SVC_ARG(p_svc_ctx, 1));
            break;
        case ARKRTOS_TASK_SUB_KILL:
            arkrtos_task_kill_internal();
            break;
        case ARKRTOS_TASK_SUB_STATUS:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_task_status_get_internal((int32)ARKRTOS_SVC_ARG(p_svc_ctx, 1)));
            break;
        case ARKRTOS_TASK_SUB_RECOVER:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_task_recover((int32)ARKRTOS_SVC_ARG(p_svc_ctx, 1)));
            break;
        #if (ARKRTOS_USE_SCHED_LOCK == 1)
        case ARKRTOS_TASK_SUB_SCHED_LOCK:
            arkrtos_sched_lock_internal();
            break;
        case ARKRTOS_TASK_SUB_SCHED_UNLOCK:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sched_unlock_internal());
            break;
        case ARKRTOS_TASK_SUB_SCHED_LOCK_COUNT:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_sched_lock_count_internal());
            break;
        #endif
        #if (ARKRTOS_USE_STACK_USAGE == 1)
        case ARKRTOS_TASK_SUB_STACK_INFO:
            {
                unsigned long a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 2);
                uint32 *p_out = (uint32 *)a0;

                if(arkrtos_kernel_ptr_ram_ok((const void *)p_out, 12u) == 0u)
                {
                    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                    break;
                }
                /* r1=任务号，r2=用户缓冲区（3 个字：总字节/峰值已用/剩余） */
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_task_stack_info_internal(
                                  (int32)ARKRTOS_SVC_ARG(p_svc_ctx, 1),
                                  p_out));
            }
            break;
        #endif
        default:
            break;
    }
}

/* 宽 VA 诊断：DEV_IO 的参数块是 32 位字数组（协议形状见 arkrtos_svc_abi.h），
 * 块里的指针字段在窗口落于 4 GB 以上时会被 App 截断，于是这里的校验失败。
 * 历史上失败是静默的（只回 -1），表现成「程序跑了但一个字都没打印」——
 * 第一次拒绝时说一句，避免把协议边界的拒绝误读成内核丢了输出。 */
static void svc_dev_io_warn_once(const char *what)
{
    static uint32 s_warned = 0u;

    if(s_warned == 0u)
    {
        s_warned = 1u;
        ARKRTOS_LOGI("SVC", "dev_io %s: user pointer rejected (32-bit param block; "
                     "wide-VA app must use the Linux ABI for pointers)", what);
    }
}

/* ARKRTOS_SVC_DEV_IO: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_dev_io(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_DEV_SUB_OPEN:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                svc_dev_io_warn_once("open");
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_open_internal((char *)(arkrtos_uptr_t)p[1], p[2]));
            break;
        case ARKRTOS_DEV_SUB_READ:
            if(arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_read_internal((int32)p[1], (uint8 *)(arkrtos_uptr_t)p[2], (int32)p[3]));
            break;
        case ARKRTOS_DEV_SUB_WRITE:
            /* len > 0 : the kernel reads len bytes from the caller
             *           buffer, so the range must be user visible.
             * len <= 0: no payload is read; the value is a driver
             *           defined command (led: 0=off, <0=toggle) and
             *           must reach the driver like the internal
             *           arkrtos_dev_write_internal() path does. */
            if(((int32)p[3] > 0) &&
               (arkrtos_kernel_user_ro_ok((const void *)(arkrtos_uptr_t)p[2], (uint32)p[3]) == 0u))
            {
                svc_dev_io_warn_once("write");
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            if(((int32)p[3] > 0) && (arkrtos_console_is_handle((int32)p[1]) != 0))
            {
                /* Console: the whole buffer is one output unit, so a
                 * user mode write() can never be cut in half by a
                 * kernel log line. */
                ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_console_write((const uint8 *)(arkrtos_uptr_t)p[2], (uint32)p[3]));
            }
            else
            {
                ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_write_internal((int32)p[1], (uint8 *)(arkrtos_uptr_t)p[2], (int32)p[3]));
            }
            break;
        case ARKRTOS_DEV_SUB_CTRL:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_ctrl_internal((int32)p[1], p[2], p[3]));
            break;
        case ARKRTOS_DEV_SUB_CLOSE:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_close_internal((int32)p[1]));
            break;
        case ARKRTOS_DEV_SUB_SET_WILL:
            /* Declare the CURRENT task's "will" for a device it already
             * owns: on this task's death the kernel runs
             * drv_ctrl(obj, cmd, val) on it. The kernel refuses a will for
             * a device the caller does not hold - no ordering another
             * owner's hardware around. Kept OUTSIDE the #if on purpose:
             * with the feature not built it must answer "refused", never
             * fall through to the generic 0 (which reads as "accepted"). */
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
#if ARKRTOS_HW_SAFE
            ARKRTOS_SVC_RET(p_svc_ctx,
                (uint32)arkrtos_hwsafe_set_will((const char *)(arkrtos_uptr_t)p[1],
                                                arkrtos_current_task_id,
                                                (int32)p[2], (int32)p[3]));
#else
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
#endif
            break;
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, 0);
            break;
    }
}

/* ARKRTOS_SVC_DRV_MGR: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_drv_mgr(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_DRV_SUB_REGISTER:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u ||
               arkrtos_kernel_dev_drv_ok((const arkrtos_dev_drv_t *)(arkrtos_uptr_t)p[2]) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_register((char *)(arkrtos_uptr_t)p[1], (arkrtos_dev_drv_t *)(arkrtos_uptr_t)p[2], p[3]));
            break;
        case ARKRTOS_DRV_SUB_UNREGISTER:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_unregister((char *)(arkrtos_uptr_t)p[1]));
            break;
        case ARKRTOS_DRV_SUB_COUNT:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_dev_get_count());
            break;
#if ARKRTOS_HW_SAFE
        case ARKRTOS_DRV_SUB_HSAFE_REGISTER:
            /* Register a driver's hardware safe-state callback for a device
             * name. The pointer must land in the CALLER'S OWN image window:
             * a loaded image may only ask the kernel to run its own code,
             * never somebody else's. */
            if((arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u) ||
               (arkrtos_kernel_cb_own_region_ok((const void *)(arkrtos_uptr_t)p[2]) == 0u))
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx,
                (uint32)arkrtos_hwsafe_register((const char *)(arkrtos_uptr_t)p[1],
                                                (arkrtos_hwsafe_fn)(arkrtos_uptr_t)p[2]));
            break;
        case ARKRTOS_DRV_SUB_HSAFE_QUERY:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx,
                (uint32)arkrtos_hwsafe_registered((const char *)(arkrtos_uptr_t)p[1]));
            break;
        case ARKRTOS_DRV_SUB_HSAFE_UNREGISTER:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx,
                (uint32)arkrtos_hwsafe_unregister((const char *)(arkrtos_uptr_t)p[1]));
            break;
#endif /* ARKRTOS_HW_SAFE */
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
    }
}

/* ARKRTOS_SVC_SYNC_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_sync_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_SYNC_SUB_SEM_CREATE:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sem_create_internal((char *)(arkrtos_uptr_t)p[1], (int32)p[2]));
            break;
        case ARKRTOS_SYNC_SUB_SEM_WAIT:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sem_wait_internal((int32)p[1], (int32)p[2]));
            break;
        case ARKRTOS_SYNC_SUB_SEM_POST:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sem_post_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_SEM_DELETE:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sem_delete_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_MTX_CREATE:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mtx_create_internal((char *)(arkrtos_uptr_t)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_MTX_LOCK:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mtx_lock_internal((int32)p[1], (int32)p[2]));
            break;
        case ARKRTOS_SYNC_SUB_MTX_UNLOCK:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mtx_unlock_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_MTX_DELETE:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mtx_delete_internal((int32)p[1]));
            break;
#if (ARKRTOS_USE_MTX_RECURSIVE == 1)
        case ARKRTOS_SYNC_SUB_MTX_CREATE_RECURSIVE:
            if(arkrtos_kernel_user_name_ok((const void *)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mtx_create_recursive_internal((char *)p[1]));
            break;
#endif
        case ARKRTOS_SYNC_SUB_COND_CREATE:
            if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_create_internal((char *)(arkrtos_uptr_t)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_COND_WAIT:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_wait_internal((int32)p[1], (int32)p[2], (int32)p[3]));
            break;
        case ARKRTOS_SYNC_SUB_COND_SIGNAL:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_signal_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_COND_BROADCAST:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_broadcast_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_COND_DELETE:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_delete_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_COND_ENQUEUE:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_enqueue_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_COND_POLL:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_poll_internal((int32)p[1]));
            break;
        case ARKRTOS_SYNC_SUB_COND_ABORT:
            ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_cond_abort_internal((int32)p[1]));
            break;
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
    }
}

/* ============================================================
 * SVC 0x23：upcall 线程从桩里回来（SEC-G08 隔离执行）
 * @details 桩执行完 App 回调后发这一条系统调用，$a0 = 回调的返回值。
 *          只有 call() 亲手登记过的那一条任务号能对上；冒充者拿到
 *          ERR_CALLER，且内核一个字节的记账都不改（判据在 ret() 内）。
 *          正常路径由 ret() 终止该任务、切走，永远回不到这里 —— 所以
 *          下面写回 $a0 的那一句只服务「冒充者被拒」这一条分支。
 * ============================================================ */
#if (ARKRTOS_USE_USHELL_ISO == 1)
static void svc_ushell_ret(void *p_svc_ctx)
{
    int32 rc  = (int32)ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    /* 特权级证据在内核这一侧取：trap 帧保存的 PPLV 就是「这次 syscall
     * 从哪个 PLV 发出来的」，由 port 解帧，内核不认识帧布局。 */
    int32 ret = arkrtos_ushell_upcall_ret(rc,
                                          arkrtos_port_svc_caller_plv(p_svc_ctx));

    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ret);
}
#endif /* ARKRTOS_USE_USHELL_ISO */

#if (ARKRTOS_USE_WAITMULTI == 1)
/* ARKRTOS_SVC_WAITMULTI_CTRL: 多对象就绪探测。参数块固定 5 个字（20 字节）：
 *   p[0]=子命令  p[1]=句柄数组  p[2]=数量  p[3]=ANY/ALL  p[4]=结果掩码
 * 句柄数组由内核只读、掩码由内核只写，两个指针都必须先过用户内存校验。
 * 这里只做一次快照，不登记等待者也不阻塞：带超时的等待在 SDK 侧轮询完成。 */

static void svc_waitmulti_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    int32  r;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(20u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_WM_SUB_PROBE:
            if((p[2] == 0u) || (p[2] > (uint32)ARKRTOS_WAITMULTI_MAX_OBJS))
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            if(arkrtos_kernel_user_ro_ok((const void *)p[1], p[2] * 4u) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            if(arkrtos_kernel_dev_buf_ok((const void *)p[4], 4) == 0u)
            {
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
            }
            r = arkrtos_wm_probe_internal((const uint32 *)p[1], p[2], p[3], (uint32 *)p[4]);
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)r);
            break;
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
    }
}
#endif /* ARKRTOS_USE_WAITMULTI == 1 */
/* ARKRTOS_SVC_MQ_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_mq_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_MQ_SUB_CREATE:
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mq_create_internal((char *)(arkrtos_uptr_t)p[1]));
        break;
    case ARKRTOS_MQ_SUB_SEND:
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u ||
           arkrtos_kernel_mq_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mq_send_internal((int32)p[1], (uint32 *)(arkrtos_uptr_t)p[2], (int32)p[3], (int32)p[4]));
        break;
    case ARKRTOS_MQ_SUB_RECV:
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u ||
           arkrtos_kernel_mq_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mq_recv_internal((int32)p[1], (uint32 *)(arkrtos_uptr_t)p[2], (int32)p[3], (int32)p[4]));
        break;
    case ARKRTOS_MQ_SUB_DELETE:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mq_delete_internal((int32)p[1]));
        break;
    default:
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        break;
    }
}

/* ARKRTOS_SVC_SBUF_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_sbuf_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
#if (ARKRTOS_USE_SBUF == 1)
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_SBUF_SUB_CREATE:                       /* create(name) */
        if(arkrtos_kernel_user_name_ok((const void *)p[1], 8u) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_create_internal((char *)p[1]));
        break;
    case ARKRTOS_SBUF_SUB_SEND:                       /* sbuf send：内核只读调用者缓冲 */
        if(arkrtos_kernel_user_ro_ok((const void *)p[2], p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_send_internal((int32)p[1], (const void *)p[2],
                                                             (int32)p[3], (int32)p[4]));
        break;
    case ARKRTOS_SBUF_SUB_RECV:                       /* sbuf recv：内核往调用者缓冲写 */
        if(arkrtos_kernel_dev_buf_ok((const void *)p[2], (int32)p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_recv_internal((int32)p[1], (void *)p[2],
                                                             (int32)p[3], (int32)p[4]));
        break;
    case ARKRTOS_SBUF_SUB_SEND_ISR:                       /* sbuf send from isr */
        if(arkrtos_kernel_user_ro_ok((const void *)p[2], p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_send_from_isr_internal((int32)p[1],
                                                                      (const void *)p[2], (int32)p[3]));
        break;
    case ARKRTOS_SBUF_SUB_USED:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_used_internal((int32)p[1]));
        break;
    case ARKRTOS_SBUF_SUB_FREE:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_free_internal((int32)p[1]));
        break;
    case ARKRTOS_SBUF_SUB_RESET:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_reset_internal((int32)p[1]));
        break;
    case ARKRTOS_SBUF_SUB_DELETE:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_sbuf_delete_internal((int32)p[1]));
        break;
    case ARKRTOS_SBUF_SUB_MBUF_SEND:                       /* mbuf send */
        if(arkrtos_kernel_user_ro_ok((const void *)p[2], p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mbuf_send_internal((int32)p[1], (const void *)p[2],
                                                             (int32)p[3], (int32)p[4]));
        break;
    case ARKRTOS_SBUF_SUB_MBUF_RECV:                      /* mbuf recv */
        if(arkrtos_kernel_dev_buf_ok((const void *)p[2], (int32)p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mbuf_recv_internal((int32)p[1], (void *)p[2],
                                                             (int32)p[3], (int32)p[4]));
        break;
    case ARKRTOS_SBUF_SUB_MBUF_SEND_ISR:                      /* mbuf send from isr */
        if(arkrtos_kernel_user_ro_ok((const void *)p[2], p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mbuf_send_from_isr_internal((int32)p[1],
                                                                      (const void *)p[2], (int32)p[3]));
        break;
    case ARKRTOS_SBUF_SUB_MBUF_PEEK_LEN:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_mbuf_peek_len_internal((int32)p[1]));
        break;
    default:
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        break;
    }
#else
    /* 功能没编进来：如实拒绝，不要装作成功 */
    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
#endif
}

/* ARKRTOS_SVC_MEMPOOL_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_mempool_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
#if (ARKRTOS_USE_MEMPOOL == 1)
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_MPOOL_SUB_CREATE:                       /* create(name, pool, block_size, block_count) */
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_MEMPOOL_NAME_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        /* block_count 为 0 或乘积回绕一律拒绝：否则下面的长度校验会被绕过去 */
        if((p[3] == 0u) || (p[4] == 0u) || (p[4] > (0xFFFFFFFFu / p[3])))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        /* 池内存区必须整段落在本任务可见 RAM：不校验就等于让 App 借内核
         * 之手在任意地址（含内核 RAM）发块，那是提权不是分配。 */
        if(arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)(p[3] * p[4])) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_mempool_create_internal((char *)(arkrtos_uptr_t)p[1],
                                                (void *)(arkrtos_uptr_t)p[2], p[3], p[4]));
        break;
    case ARKRTOS_MPOOL_SUB_ALLOC:                       /* alloc(handle) */
    {
        void *p_blk = arkrtos_mempool_alloc_internal((int32)p[1]);
#if (ARKRTOS_SVC_WIDE_ARGS == 1)
        /* 宽档下池可能落在 4 GB 以上，而 SVC 返回值在 SDK 侧仍是 32 位；
         * 截断会给出一个看起来很像指针的错地址，所以宁可返回 0 并留一行日志。 */
        if(((unsigned long)p_blk >> 32) != 0u)
        {
            static uint32 s_warned = 0u;
            if(s_warned == 0u)
            {
                s_warned = 1u;
                ARKRTOS_LOGI("SVC", "mpool alloc returned a block above 4 GB; the SVC "
                             "return register carries 32 bits, so the call fails instead "
                             "of returning a truncated pointer");
            }
            p_blk = 0;
        }
#endif
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(unsigned long)p_blk);
        break;
    }
    case ARKRTOS_MPOOL_SUB_FREE:                       /* free(handle, ptr) */
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_mempool_free_internal((int32)p[1],
                                                (void *)(arkrtos_uptr_t)p[2]));
        break;
    case ARKRTOS_MPOOL_SUB_QUERY:                       /* query(handle, out) */
        if(arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2],
                                     (int32)sizeof(arkrtos_mempool_stat_t)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_mempool_query_internal((int32)p[1],
                                                (arkrtos_mempool_stat_t *)(void *)(arkrtos_uptr_t)p[2]));
        break;
    case ARKRTOS_MPOOL_SUB_DELETE:                       /* delete(handle) */
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_mempool_delete_internal((int32)p[1]));
        break;
    default:
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        break;
    }
#else
    /* 功能没编进来：如实拒绝，不要装作成功 */
    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
#endif
}

/* ARKRTOS_SVC_TIMER_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_timer_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_TIMER_SUB_CREATE:
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], 8u) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_timer_create_internal((char *)(arkrtos_uptr_t)p[1]));
        break;
    case ARKRTOS_TIMER_SUB_START:
        /* 回调会在内核特权态执行：回调必须落在调用者自己的固件区内，
         * 参数指针必须位于用户可见 RAM */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u ||
           arkrtos_kernel_cb_own_region_ok((const void *)(arkrtos_uptr_t)p[4]) == 0u ||
           ((p[5] != 0u) &&
            (arkrtos_kernel_ptr_ram_ok((const void *)(arkrtos_uptr_t)p[5], 1u) == 0u)))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_timer_start_internal((int32)p[1], p[2], (uint8)p[3],
                                                   (void (*)(void *))(arkrtos_uptr_t)p[4], (void *)(arkrtos_uptr_t)p[5]));
        break;
    case ARKRTOS_TIMER_SUB_STOP:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_timer_stop_internal((int32)p[1]));
        break;
    case ARKRTOS_TIMER_SUB_DELETE:
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_timer_delete_internal((int32)p[1]));
        break;
    default:
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        break;
    }
}

/* ARKRTOS_SVC_THREAD_CTRL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_thread_ctrl(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* Sub-command plus its arguments must sit in user visible RAM. The
     * entry point and the stack window get a second, stricter check down
     * in arkrtos_thread_create_internal(): they have to belong to the
     * caller, not merely to somebody's user window. */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
        case ARKRTOS_THREAD_SUB_CREATE:
            /* p[1]=entry p[2]=stack_bottom p[3]=stack_size
             * p[4]=priority p[5]=period_ms (0 = event driven) */
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_thread_create_internal(
                              (void (*)(void))(arkrtos_uptr_t)p[1], (uint32 *)(arkrtos_uptr_t)p[2],
                              p[3], (uint8)p[4], p[5]));
            break;
        case ARKRTOS_THREAD_SUB_SELF:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_thread_self_internal());
            break;
        case ARKRTOS_THREAD_SUB_EXIT:
            arkrtos_thread_exit_internal();
            break;
#if (ARKRTOS_USE_EXIT_CODE == 1)
        case ARKRTOS_THREAD_SUB_EXIT_CODE:
            /* U-8：p[1] = 退出码。参数块本身已由上面的 svc_args_ok 校验过。 */
            arkrtos_thread_exit_code_internal((int32)p[1]);
            break;
#endif
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
    }
}

/* ARKRTOS_SVC_LOG: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_log(void *p_svc_ctx)
{
    /* User log: r0=level, r1=tag, r2=msg. Both strings must sit in the
     * caller's own RAM or inside the caller's own firmware window (read
     * only string literals are the normal case); kernel RAM and kernel
     * flash stay rejected. */
    {
        unsigned long a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 1);
        unsigned long a1 = ARKRTOS_SVC_ARG(p_svc_ctx, 2);
        const char *tag = (const char *)a0;
        const char *msg = (const char *)a1;

        if((arkrtos_kernel_user_ro_ok(tag, 1u) == 0u) ||
           (arkrtos_kernel_user_ro_ok(msg, 1u) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            return;
        }

        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_log_svc(ARKRTOS_SVC_ARG(p_svc_ctx, 0), tag, msg));
    }
}

/* ARKRTOS_SVC_SHELL: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_shell(void *p_svc_ctx)
{
    /* User console service:
     *   p[0] = 1 register   (p[1] = arkrtos_ushell_cmd_t * in caller RAM)
     *   p[0] = 2 unregister (p[1] = name string)
     *   p[0] = 3 print      (p[1] = text string)
     * The descriptor lives in the caller's RAM and the handler must stay
     * inside the caller's own firmware window - the same policy the timer
     * callbacks use, so nobody can borrow shell privilege to run someone
     * else's code. */
    {
        unsigned long a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
        arkrtos_svc_arg_t *q = (arkrtos_svc_arg_t *)a0;
        SVC_WIDE_GUARD(p_svc_ctx, q);

        if(arkrtos_kernel_svc_args_ok(q, 16u) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            return;
        }

        switch(ARKRTOS_SVC_SUB_OF(q[0]))
        {
            case ARKRTOS_SHELL_SUB_REGISTER:
                {
                    const arkrtos_ushell_cmd_t *cmd = (const arkrtos_ushell_cmd_t *)(arkrtos_uptr_t)q[1];

                    if((arkrtos_kernel_ptr_ram_ok(cmd, (uint32)sizeof(arkrtos_ushell_cmd_t)) == 0u) ||
                       ((arkrtos_kernel_ptr_ram_ok(cmd->name, 1u) == 0u) &&
                        (arkrtos_kernel_cb_own_region_ok(cmd->name) == 0u)) ||
                       ((arkrtos_kernel_ptr_ram_ok(cmd->help, 1u) == 0u) &&
                        (arkrtos_kernel_cb_own_region_ok(cmd->help) == 0u)) ||
                       (arkrtos_kernel_cb_own_region_ok((const void *)cmd->func) == 0u))
                    {
                        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                        break;
                    }

                    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_shell_ext_register(cmd));
                }
                break;

            case ARKRTOS_SHELL_SUB_UNREGISTER:
                {
                    const char *name = (const char *)(arkrtos_uptr_t)q[1];

                    if(arkrtos_kernel_user_name_ok((const void *)name, 16u) == 0u)
                    {
                        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                        break;
                    }

                    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_shell_ext_unregister(name));
                }
                break;

            case ARKRTOS_SHELL_SUB_PRINT:
                {
                    const char *msg = (const char *)(arkrtos_uptr_t)q[1];
                    uint32 len;

                    if(arkrtos_kernel_user_ro_ok(msg, 1u) == 0u)
                    {
                        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                        break;
                    }

                    /* Bound the length here: the shell side copies into its
                     * own static buffer, so nothing is allocated on the
                     * caller's (shallow) task stack. */
                    for(len = 0u; len < 128u; len++)
                    {
                        if(msg[len] == '\0')
                        {
                            break;
                        }
                    }
                    if(len >= 128u)
                    {
                        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                        break;
                    }

                    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_shell_print_n(msg, len));
                }
                break;

            default:
                ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
                break;
        }
    }
}

/* ARKRTOS_SVC_HEARTBEAT: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_heartbeat(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    /* Heartbeat contract (SVC 0x1D).
     *   p[0] = 1  report in, and declare/replace the period in p[1] (ms)
     *             p[1] = 0 withdraws the contract
     * A period outside what the kernel can check is refused outright
     * (-1). It is not rounded to the nearest checkable value: the image
     * would then be watched against a promise it never made. */
    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(8u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    if(ARKRTOS_SVC_SUB_OF(p[0]) == ARKRTOS_HB_SUB_REPORT)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_guard_beat(arkrtos_current_task_id, p[1]));
    }
    else
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
    }
}

/* ARKRTOS_SVC_FILE_SYS: argument check + inner dispatch only; the dispatch table is SVC_Server. */
/* API NOTE: ARKRTOS_SVC_FILE_SYS 1 / 2 / 7: path plus caller buffer, content read and write.
 * Moved verbatim out of svc_fs_volume; the argument block has already been
 * bounds checked by the caller. */
static void svc_fs_vol_io(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    int32 fs_ret;

    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_FILE_SUB_WRITE:                 /* create / truncate and write */
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_FS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if((p[3] != 0u) &&
           (arkrtos_kernel_user_ro_ok((const void *)(arkrtos_uptr_t)p[2], p[3]) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        arkrtos_sched_lock_internal();
        fs_ret = arkrtos_fs_write_file((const char *)(arkrtos_uptr_t)p[1],
                                     (const uint8 *)(arkrtos_uptr_t)p[2], p[3]);
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;

    case ARKRTOS_FILE_SUB_READ:                 /* read into a caller buffer */
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_FS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if(arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        {
            uint32 got = 0u;

            arkrtos_sched_lock_internal();
            fs_ret = arkrtos_fs_read_file((const char *)(arkrtos_uptr_t)p[1],
                                        (uint8 *)(arkrtos_uptr_t)p[2], p[3], &got);
            arkrtos_sched_unlock_internal();
            ARKRTOS_SVC_RET(p_svc_ctx,
                          (uint32)((fs_ret == 0) ? (int32)got : fs_ret));
        }
        break;

    case ARKRTOS_FILE_SUB_READ_AT:                 /* read a slice: path, buf, len, off */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(20u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_FS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if(arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        {
            uint32 got = 0u;

            arkrtos_sched_lock_internal();
            fs_ret = arkrtos_fs_read_at((const char *)(arkrtos_uptr_t)p[1], (uint8 *)(arkrtos_uptr_t)p[2],
                                      p[3], p[4], &got);
            arkrtos_sched_unlock_internal();
            ARKRTOS_SVC_RET(p_svc_ctx,
                          (uint32)((fs_ret == 0) ? (int32)got : fs_ret));
        }
        break;
    }
}

/* API NOTE: ARKRTOS_SVC_FILE_SYS 4 / 10: callers hand in 4-byte out-params, no user memory
 * is read here.  Moved verbatim out of svc_fs_volume. */
static void svc_fs_vol_meta(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    int32 fs_ret;

    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_FILE_SUB_STAT:                 /* stat */
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_FS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if(((p[2] != 0u) &&
            (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], 4) == 0u)) ||
           ((p[3] != 0u) &&
            (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[3], 4) == 0u)))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        arkrtos_sched_lock_internal();
        fs_ret = arkrtos_fs_stat_path((const char *)(arkrtos_uptr_t)p[1],
                                     (uint32 *)(arkrtos_uptr_t)p[2], (uint32 *)(arkrtos_uptr_t)p[3]);
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;

    case ARKRTOS_FILE_SUB_INFO:                 /* volume capacity */
        if((arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[1], 4) == 0u) ||
           (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], 4) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        arkrtos_sched_lock_internal();
        fs_ret = arkrtos_fs_stat((uint32 *)(arkrtos_uptr_t)p[1], (uint32 *)(arkrtos_uptr_t)p[2]);
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;
    }
}

/* API NOTE: ARKRTOS_SVC_FILE_SYS 3 / 8 / 9: edits and enumeration over the volume-relative
 * namespace.  Moved verbatim out of svc_fs_volume. */
static void svc_fs_vol_tree(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    int32 fs_ret;

    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_FILE_SUB_REMOVE:                 /* remove */
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_FS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        arkrtos_sched_lock_internal();
        fs_ret = arkrtos_fs_remove((const char *)(arkrtos_uptr_t)p[1]);
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;

    case ARKRTOS_FILE_SUB_RENAME:                 /* rename: old, new */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(12u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if((arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_FS_PATH_MAX) == 0u) ||
           (arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[2], ARKRTOS_FS_PATH_MAX) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        arkrtos_sched_lock_internal();
        fs_ret = arkrtos_fs_rename((const char *)(arkrtos_uptr_t)p[1], (const char *)(arkrtos_uptr_t)p[2]);
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;

    case ARKRTOS_FILE_SUB_LIST:                /* list names: dir, buf, size, count out */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(20u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1], ARKRTOS_FS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        if((arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u) ||
           (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[4], 4) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        arkrtos_sched_lock_internal();
        fs_ret = arkrtos_fs_list_names((const char *)(arkrtos_uptr_t)p[1], (char *)(arkrtos_uptr_t)p[2],
                                     p[3], (uint32 *)(arkrtos_uptr_t)p[4]);
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;
    }
}

/* API NOTE: ARKRTOS_SVC_FILE_SYS 5 / 6: the default-volume pair (MOUNT is idempotent on
 * purpose, UNMOUNT is strict).  Moved verbatim out of svc_fs_volume. */
static void svc_fs_vol_mount(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    int32 fs_ret;

    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_FILE_SUB_MOUNT:                 /* make sure the default volume is up */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(4u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        arkrtos_sched_lock_internal();
        /* Idempotent on purpose: arkrtos_fs_mount() refuses to stack
         * on a live mount (that would drop the old lfs_t and leak its
         * state), and an App asking for the volume only means "I need
         * it up".  The shell keeps the strict mount/unmount pair. */
        fs_ret = (arkrtos_fs_mounted() != 0u) ? 0 : arkrtos_fs_mount_default();
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;

    case ARKRTOS_FILE_SUB_UNMOUNT:                 /* unmount */
        arkrtos_sched_lock_internal();
        fs_ret = arkrtos_fs_unmount();
        arkrtos_sched_unlock_internal();
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)fs_ret);
        break;
    }
}

/* ARKRTOS_SVC_FILE_SYS 1..10: volume-relative paths on the one mount.
 * Moved verbatim out of svc_file_sys; the argument block has already been
 * bounds checked by the caller.  Dispatch only: the bodies live in
 * svc_fs_vol_io / svc_fs_vol_meta / svc_fs_vol_tree / svc_fs_vol_mount. */
static void svc_fs_volume(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_FILE_SUB_WRITE:                 /* create / truncate and write */
    case ARKRTOS_FILE_SUB_READ:                  /* read into a caller buffer */
    case ARKRTOS_FILE_SUB_READ_AT:               /* read a slice: path, buf, len, off */
        svc_fs_vol_io(p_svc_ctx, p);
        break;

    case ARKRTOS_FILE_SUB_STAT:                  /* stat */
    case ARKRTOS_FILE_SUB_INFO:                  /* volume capacity */
        svc_fs_vol_meta(p_svc_ctx, p);
        break;

    case ARKRTOS_FILE_SUB_REMOVE:                /* remove */
    case ARKRTOS_FILE_SUB_RENAME:                /* rename: old, new */
    case ARKRTOS_FILE_SUB_LIST:                  /* list names: dir, buf, size, count out */
        svc_fs_vol_tree(p_svc_ctx, p);
        break;

    case ARKRTOS_FILE_SUB_MOUNT:                 /* make sure the default volume is up */
    case ARKRTOS_FILE_SUB_UNMOUNT:               /* unmount */
        svc_fs_vol_mount(p_svc_ctx, p);
        break;

    default:
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
        break;
    }
}

/* ARKRTOS_SVC_FILE_SYS 11..23: the VFS namespace (POSIX style).
 * Moved verbatim out of svc_file_sys, same rule as above. */
/* ARKRTOS_SVC_FILE_SYS 11..14: open / read / write / close on a handle.
 * Moved verbatim out of svc_fs_namespace, same rule as above. */
static void svc_fs_ns_io(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    /* No scheduler lock of our own here: ark_vfs takes the port lock
     * (which is arkrtos_sched_lock) around everything it does, and nesting
     * it would only make the unlock order something to get wrong. Path and
     * buffer checks stay on this side because only the kernel knows what
     * the caller may legally reach. */
    /* ---- 11..14: handle oriented; 15..23 below keep the same rule. */
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_PATH_SUB_OPEN:                /* open  path, flags -> handle */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(12u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1],
                                     ARKRTOS_VFS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_open((const char *)(arkrtos_uptr_t)p[1], p[2]));
        break;

    case ARKRTOS_PATH_SUB_READ:                /* read  handle, buf, len -> bytes */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_read((int32)p[1],
                                                 (uint8 *)(arkrtos_uptr_t)p[2], p[3]));
        break;

    case ARKRTOS_PATH_SUB_WRITE:                /* write handle, buf, len -> bytes */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if((p[3] != 0u) &&
           (arkrtos_kernel_user_ro_ok((const void *)(arkrtos_uptr_t)p[2], p[3]) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_write((int32)p[1],
                                                  (const uint8 *)(arkrtos_uptr_t)p[2], p[3]));
        break;

    case ARKRTOS_PATH_SUB_CLOSE:                /* close handle */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(8u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_close((int32)p[1]));
        break;

        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
    }
}

/* ARKRTOS_SVC_FILE_SYS 15..17: stat / seek / readdir.
 * Moved verbatim out of svc_fs_namespace. */
static void svc_fs_ns_meta(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_PATH_SUB_STAT:                /* stat path, size out, mode out */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1],
                                     ARKRTOS_VFS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(((p[2] != 0u) &&
            (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], 4) == 0u)) ||
           ((p[3] != 0u) &&
            (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[3], 4) == 0u)))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_stat((const char *)(arkrtos_uptr_t)p[1],
                                                 (uint32 *)(arkrtos_uptr_t)p[2],
                                                 (uint32 *)(arkrtos_uptr_t)p[3]));
        break;

    case ARKRTOS_PATH_SUB_SEEK:                /* seek handle, off, whence */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_seek((int32)p[1],
                                                 (int32)p[2], p[3]));
        break;

    case ARKRTOS_PATH_SUB_READDIR:                /* readdir handle, name, cap, mode, size */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(24u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if((p[3] == 0u) ||
           (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[2], (int32)p[3]) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(((p[4] != 0u) &&
            (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[4], 4) == 0u)) ||
           ((p[5] != 0u) &&
            (arkrtos_kernel_dev_buf_ok((const void *)(arkrtos_uptr_t)p[5], 4) == 0u)))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_readdir((int32)p[1],
                                                    (char *)(arkrtos_uptr_t)p[2], p[3],
                                                    (uint32 *)(arkrtos_uptr_t)p[4],
                                                    (uint32 *)(arkrtos_uptr_t)p[5]));
        break;

        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
    }
}

/* ARKRTOS_SVC_FILE_SYS 18..21: unlink / mkdir / rmdir / rename.
 * Moved verbatim out of svc_fs_namespace. */
static void svc_fs_ns_tree(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_PATH_SUB_UNLINK:                /* unlink path */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(8u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1],
                                     ARKRTOS_VFS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_unlink((const char *)(arkrtos_uptr_t)p[1]));
        break;

    case ARKRTOS_PATH_SUB_MKDIR:                /* mkdir path */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(8u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1],
                                     ARKRTOS_VFS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_mkdir((const char *)(arkrtos_uptr_t)p[1]));
        break;

    case ARKRTOS_PATH_SUB_RMDIR:                /* rmdir path */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(8u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1],
                                     ARKRTOS_VFS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_rmdir((const char *)(arkrtos_uptr_t)p[1]));
        break;

    case ARKRTOS_PATH_SUB_RENAME:                /* rename old, new */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(12u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if((arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1],
                                      ARKRTOS_VFS_PATH_MAX) == 0u) ||
           (arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[2],
                                      ARKRTOS_VFS_PATH_MAX) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_rename((const char *)(arkrtos_uptr_t)p[1],
                                                   (const char *)(arkrtos_uptr_t)p[2]));
        break;

        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
    }
}

/* ARKRTOS_SVC_FILE_SYS 22..23: truncate by path, truncate by handle.
 * Moved verbatim out of svc_fs_namespace. */
static void svc_fs_ns_size(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_PATH_SUB_TRUNCATE:                /* truncate path, size */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(12u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        if(arkrtos_kernel_user_name_ok((const void *)(arkrtos_uptr_t)p[1],
                                     ARKRTOS_VFS_PATH_MAX) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_truncate_path(
                          (const char *)(arkrtos_uptr_t)p[1], p[2]));
        break;

    case ARKRTOS_PATH_SUB_FTRUNCATE:                /* ftruncate handle, size */
        if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(12u)) == 0u)
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx,
                      (uint32)arkrtos_vfs_app_truncate((int32)p[1],
                                                     p[2]));
        break;
        default:
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
            break;
    }
}

/* ARKRTOS_SVC_FILE_SYS 11..23: the VFS namespace (POSIX style).
 * Moved verbatim out of svc_file_sys, same rule as above.
 * The 13 subcommands form four contiguous ranges, so the family is
 * chosen by boundary only; anything above 23 still lands on EINVAL. */
static void svc_fs_namespace(void *p_svc_ctx, arkrtos_svc_arg_t *p)
{
    if(ARKRTOS_SVC_SUB_OF(p[0]) <= ARKRTOS_PATH_SUB_CLOSE)
    {
        svc_fs_ns_io(p_svc_ctx, p);
        return;
    }
    if(ARKRTOS_SVC_SUB_OF(p[0]) <= ARKRTOS_PATH_SUB_READDIR)
    {
        svc_fs_ns_meta(p_svc_ctx, p);
        return;
    }
    if(ARKRTOS_SVC_SUB_OF(p[0]) <= ARKRTOS_PATH_SUB_RENAME)
    {
        svc_fs_ns_tree(p_svc_ctx, p);
        return;
    }
    if(ARKRTOS_SVC_SUB_OF(p[0]) <= ARKRTOS_PATH_SUB_FTRUNCATE)
    {
        svc_fs_ns_size(p_svc_ctx, p);
        return;
    }
    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)ARKRTOS_VFS_EINVAL);
}

/* ARKRTOS_SVC_FILE_SYS: argument check + dispatch only; the dispatch table
 * is SVC_Server. 1..10 and 11..23 are two different path models, so each
 * half lives in its own handler above. */
static void svc_file_sys(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    /* User file service (SVC 0x1C). Path based on purpose: the kernel
     * opens, moves the bytes and closes inside the call, so no handle
     * survives it and an App cannot reach into another one.
     *   p[0] = 1 write  (p[1] = path, p[2] = data, p[3] = len)
     *   p[0] = 2 read   (p[1] = path, p[2] = buf,  p[3] = max)
     *   p[0] = 3 remove (p[1] = path)
     *   p[0] = 4 stat   (p[1] = path, p[2] = size out, p[3] = is_dir out)
     *   p[0] = 5 info   (p[1] = total out, p[2] = used out)
     *   p[0] = 11..23 the VFS namespace (POSIX style open/read/write):
     *                  11 open    (p[1]=path, p[2]=flags)      -> handle
     *                  12 read    (p[1]=handle, p[2]=buf, p[3]=len)
     *                  13 write   (p[1]=handle, p[2]=buf, p[3]=len)
     *                  14 close   (p[1]=handle)
     *                  15 stat    (p[1]=path, p[2]=size out, p[3]=mode out)
     *                  16 seek    (p[1]=handle, p[2]=off, p[3]=whence)
     *                  17 readdir (p[1]=handle, p[2]=name, p[3]=cap,
     *                              p[4]=mode out, p[5]=size out)
     *                  18 unlink  (p[1]=path)
     *                  19 mkdir   (p[1]=path)
     *                  20 rmdir   (p[1]=path)
     *                  21 rename  (p[1]=old, p[2]=new)
     *                  22 truncate (p[1]=path, p[2]=size)
     *                  23 ftruncate(p[1]=handle, p[2]=size)
     *   The two groups keep different path models on purpose: 1..10 are
     *   volume relative (arkrtos_fs), 11..23 are namespace absolute
     *   ("/mnt/nor/a.txt", "/dev/uart0"). A handle from 11 is only valid
     *   for the task that opened it; see arkrtos_vfs.h.
     * One global mount with one set of static caches means two callers
     * must never be inside littlefs at the same time; the scheduler lock
     * keeps other tasks out without disabling interrupts (a NOR erase
     * takes milliseconds, an interrupt lock would be the wrong tool).
     * Mount / format stay with the shell and the kernel. */

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);

    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }

    /* Anything 11 or above goes to the namespace half, so an unknown
     * subcommand lands on its default and comes back EINVAL, as before. */
    if(ARKRTOS_SVC_SUB_OF(p[0]) <= ARKRTOS_FILE_SUB_LIST)
    {
        svc_fs_volume(p_svc_ctx, p);
    }
    else
    {
        svc_fs_namespace(p_svc_ctx, p);
    }
}

/* ARKRTOS_SVC_NET: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_net(void *p_svc_ctx)
{
    /* Network service (SVC 0x1E). Non-blocking by construction:
     * this handler only takes the request and answers EPENDING, a
     * normal kernel task runs the lwIP call in thread mode (an SVC
     * handler must never wait - PendSV cannot preempt SVC), and the
     * App side polls the same call until the reply arrives.
     * Argument block and every buffer are checked inside
     * arkrtos_net_svc(); see arkrtos_net.c for the whole contract. */
    ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_net_svc(p_svc_ctx));
}

/* ARKRTOS_SVC_APP_MGR: argument check + inner dispatch only; the dispatch table is SVC_Server. */
static void svc_app_mgr(void *p_svc_ctx)
{
    arkrtos_svc_arg_t *p;
    unsigned long a0;

    a0 = ARKRTOS_SVC_ARG(p_svc_ctx, 0);
    p  = (arkrtos_svc_arg_t *)a0;
    SVC_WIDE_GUARD(p_svc_ctx, p);
    /* 用户参数块必须先校验再解引用：内核 RAM / 内核 Flash 一律拒绝 */
    if(arkrtos_kernel_svc_args_ok(p, (uint32)ARKRTOS_SVC_ARG_BYTES(16u)) == 0u)
    {
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        return;
    }
    switch(ARKRTOS_SVC_SUB_OF(p[0]))
    {
    case ARKRTOS_APP_SUB_LOAD_DEV:     /* 从设备流式加载 App 镜像到空闲槽位 */
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_loader_load_dev((int32)p[1], p[2]));
        break;
    case ARKRTOS_APP_SUB_START:     /* 启动槽位中的 App */
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_loader_start(p[1]));
        break;
    case ARKRTOS_APP_SUB_STOP:     /* 停止槽位中的 App */
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_loader_stop(p[1]));
        break;
    case ARKRTOS_APP_SUB_STATUS:     /* 查询槽位状态 */
        ARKRTOS_SVC_RET(p_svc_ctx, arkrtos_loader_state(p[1]));
        break;
    case ARKRTOS_APP_SUB_DRIVER_LOAD:     /* 从设备安装驱动镜像到驱动区 */
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_loader_load_driver((int32)p[1], p[2]));
        break;
#if ARKRTOS_USE_MINIAPP
    case ARKRTOS_APP_SUB_MINI_RUN:     /* 从文件系统装载并运行一个小程序：p[1]=路径指针，p[2]=路径长度 */
        /* 长度要由调用方给出，并且 [ptr, ptr+len] 这一段（含结尾 NUL）
         * 都必须在调用者自己的窗口内：否则内核就在替它读越界的
         * 字符串。比只验一个指针字节更严，也不会因为字符串恰好
         * 贴在 App RAM 块尾就误拒。 */
        if((p[2] == 0u) || (p[2] >= ARKRTOS_FS_PATH_MAX) ||
           (arkrtos_kernel_user_ro_ok((const void *)p[1], p[2] + 1u) == 0u))
        {
            ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
            break;
        }
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_mini_run((const char *)p[1]));
        break;
    case ARKRTOS_APP_SUB_MINI_STOP:     /* 停止小程序并归还它的 RAM 块 */
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)arkrtos_mini_stop());
        break;
#endif /* ARKRTOS_USE_MINIAPP */
    default:
        ARKRTOS_SVC_RET(p_svc_ctx, (uint32)(-1));
        break;
    }
}

#if (ARKRTOS_USE_TASK_SWAP == 1)
/* ============================================================
 * 任务热切换（A/B 双缓冲无缝升级的内核一侧）
 *
 * 场景：任务的代码在 A 里跑着，B 已经装进第二个缓冲（小程序是第二对 RAM 块，
 * App 是第二个 Flash 槽）。要让它在**下一个系统调用点**就地换到 B 上：不重启
 * 任务、不进一次调度、不写 Flash、不碰文件系统。
 *
 * 做法只有四步，全部站在 SVC 的硬件栈帧上：
 *   1) 整块把旧数据块拷到新数据块（含栈与当前这一帧）；
 *   2) 在新块里把那一帧改写成「新镜像 main() 的第一行」——R0-R3/R12/LR 归零、
 *      PC 取新入口、xPSR 只留 Thumb 位；
 *   3) PSP 挪到新块里的同一个偏移：异常返回时硬件从 PSP 弹帧，于是直接落进新入口；
 *   4) TCB 的窗口与 MPU 上下文跟上，并**立刻**写进硬件（任务马上就要在新窗口里
 *      取指，晚一拍就是一次 MemManage）。
 * 旧栈上的调用链被放弃——新 main() 会自己建栈，所以拷的是整块而不是「已用部分」。
 *
 * 三条拒绝而不是猜的边界：新旧 RAM 块大小必须相同（整块搬运的前提）、
 * 目标任务不能还挂着同窗口的子线程（它们会指着被归还的旧块）、
 * 栈帧必须是基本帧（用过 FPU 的任务是扩展帧，[7] 不是 xPSR，改错一个字
 * 就是任务在错误地址上取指）。
 *
 * 同时只允许一次切换在路上：这不是省内存，而是「第三份缓冲」正是本机制
 * 要拒绝的东西——能排队第二份就等于承认需要三份。
 * ============================================================ */

typedef struct {
    int32  task_id;             /* 0 = 没有挂起的切换 */
    unsigned long new_rom_start;
    uint32 new_rom_size;
    unsigned long new_ram_start;
    uint32 new_ram_size;
    unsigned long new_entry;
} arkrtos_task_swap_t;

static arkrtos_task_swap_t g_task_swap;

int32 arkrtos_task_swap_pending(void)
{
    return g_task_swap.task_id;
}

/* 帧形状与大小的判据在端口层（arkrtos_port_swap_frame_bytes）：Cortex-M 看
 * CONTROL.FPCA 分基本帧 / FPU 扩展帧并用 xPSR 复核，RV32 看 mepc 对齐与
 * mstatus.MPP，LA64 看 ERA 对齐与 PRMD.PPLV。内核这里只说「这一帧能不能改、
 * 占多少字节」，不认识形状就拒绝。 */

int32 arkrtos_task_swap_arm(int32 task_id, unsigned long rom_start, uint32 rom_size,
                            unsigned long ram_start, uint32 ram_size,
                            unsigned long entry)
{
    arkrtos_task_t *p_task;
    int32 i;

    if((task_id <= 0) || (task_id > arkrtos_task_count))
    {
        return ARKRTOS_SWAP_ERR_PARAM;
    }
    if((rom_start == 0u) || (rom_size == 0u) || (ram_start == 0u) ||
       (ram_size == 0u) || (entry == 0u))
    {
        return ARKRTOS_SWAP_ERR_PARAM;
    }
    /* 块必须是 2 的幂且按自身对齐：MPU 一个 region 才能盖住整块，
     * 整块搬运也才有确定的边界。 */
    if(((ram_size & (ram_size - 1u)) != 0u) ||
       ((ram_start & (ram_size - 1u)) != 0u))
    {
        return ARKRTOS_SWAP_ERR_PARAM;
    }
    if(g_task_swap.task_id != 0)
    {
        return ARKRTOS_SWAP_ERR_BUSY;
    }

    p_task = &arkrtos_task_table[task_id - 1];
    if(p_task->status == ARKRTOS_TASK_INVALID)
    {
        return ARKRTOS_SWAP_ERR_PARAM;
    }
    /* 整块按字节搬过去，所以两块必须一样大。不同大小意味着数据布局不同，
     * 那种升级只能走「交接协议」那条路，不能在这里假装无缝。 */
    if(p_task->ram_size != ram_size)
    {
        return ARKRTOS_SWAP_ERR_LAYOUT;
    }

    /* 同窗口（同一份代码块）的其它任务会跟着旧块一起失效：小程序建的自建线程
     * 继承创建者的窗口。这种情形直接拒绝，不静默让它们跑在已归还的块上。 */
    for(i = 0; (i < arkrtos_task_count) && (i < ARKRTOS_TASK_MAX_NUM); i++)
    {
        if((i != (task_id - 1)) &&
           (arkrtos_task_table[i].status != ARKRTOS_TASK_INVALID) &&
           (arkrtos_task_table[i].rom_start != 0u) &&
           (arkrtos_task_table[i].rom_start == p_task->rom_start))
        {
            return ARKRTOS_SWAP_ERR_THREAD;
        }
    }

    g_task_swap.task_id       = task_id;
    g_task_swap.new_rom_start = rom_start;
    g_task_swap.new_rom_size  = rom_size;
    g_task_swap.new_ram_start = ram_start;
    g_task_swap.new_ram_size  = ram_size;
    g_task_swap.new_entry     = entry;

    return 0;
}

int32 arkrtos_task_swap_cancel(int32 task_id)
{
    if((g_task_swap.task_id == 0) ||
       ((task_id != 0) && (task_id != g_task_swap.task_id)))
    {
        return ARKRTOS_SWAP_ERR_PARAM;
    }

    g_task_swap.task_id = 0;
    return 0;
}

/* 返回值：0 = 没有针对这个任务的挂起项（调用方照常继续）；
 *         1 = 已切换（这一帧已经被改成新镜像的入口，本次 SVC 不再执行）；
 *         负值 = 已拒绝并撤掉挂起项（调用方负责把新缓冲还回去）。 */
int32 arkrtos_task_swap_take(void *p_exc_ctx, int32 task_id)
{
    uint32 *p_frame = (uint32 *)p_exc_ctx;
    arkrtos_task_t *p_task;
    uint32 old_ram;
    uint32 blk;
    uint32 off;
    uint32 *p_new;
    uint32 *p_old;
    uint32 i;
    uint32 avail;
    uint32 nbytes;

    if((g_task_swap.task_id == 0) || (task_id != g_task_swap.task_id) ||
       (p_frame == 0))
    {
        return 0;
    }

    p_task  = &arkrtos_task_table[task_id - 1];
    old_ram = p_task->ram_start;
    blk     = p_task->ram_size;

    if(blk != g_task_swap.new_ram_size)
    {
        g_task_swap.task_id = 0;
        return ARKRTOS_SWAP_ERR_LAYOUT;
    }

    /* 帧的形状和大小由端口层一次说清，因为这两件事本来就是同一件事：
     * Cortex-M 的基本帧 32 字节、FPU 扩展帧 104 字节，RV32IMAC / LA64 各是
     * 自己的一个常数。返回 0 = 这一帧本架构不认识（或放不下一帧）。
     * avail 是「帧指针到本块栈区末尾还剩多少字节」：端口层只在这个范围内
     * 认形状，不会为了认扩展帧去读块外的内存。 */
    avail = (((uint32)p_frame >= old_ram) && ((uint32)p_frame < (old_ram + blk)))
            ? ((old_ram + blk) - (uint32)p_frame) : 0u;
    nbytes = arkrtos_port_swap_frame_bytes(p_frame, avail);

    if(nbytes == 0u)
    {
        /* 落在旧块外面：这不是这个任务的 SVC（例如中断上下文里发的 SVC
         * 走的是 MSP）——等它自己再发一次，不在这里猜，也不撤挂起项。 */
        if(((uint32)p_frame < old_ram) || ((uint32)p_frame >= (old_ram + blk)))
        {
            return 0;
        }
        /* 落在这个任务的栈区里却认不出形状：真坏帧，撤掉挂起项让调用方
         * 把新缓冲还回去，别让它一直挂着。 */
        g_task_swap.task_id = 0;
        return ARKRTOS_SWAP_ERR_FRAME;
    }

    /* 帧必须整个落在旧块的栈区里，否则异常返回会从块外弹帧。 */
    if(((uint32)p_frame + nbytes) > (old_ram + blk))
    {
        return 0;
    }

    off   = (uint32)p_frame - old_ram;
    p_old = (uint32 *)(void *)old_ram;
    p_new = (uint32 *)(void *)(g_task_swap.new_ram_start + off);

    /* 1) 整块搬（含栈与当前帧）。此刻元数据一个字都还没改：任何一步失败
     *    都还停在旧镜像上，不是「一半新一半旧」。 */
    for(i = 0u; i < (blk >> 2); i++)
    {
        ((uint32 *)(void *)g_task_swap.new_ram_start)[i] = p_old[i];
    }

    /* 2) 把新块里这一帧改成「新镜像入口的第一行」。寄存器怎么摆是端口层
     *    的事（ARM 的 8 字基本帧 / RV32 的 mepc 帧 / LA64 的 ERA 帧各有
     *    各的改法），内核只说「从哪个入口继续跑」。 */
    arkrtos_port_swap_rewrite(p_new, g_task_swap.new_entry);

    /* 3) 让本次异常返回用新帧：ARM 挪 PSP；RISC-V / LoongArch 把新帧记在
     *    端口层，由各自的 trap C 出口换掉返回值。 */
    arkrtos_port_swap_activate(p_frame, p_new);

    /* 4) 窗口与 MPU 上下文跟上，并立刻写进硬件。 */
    p_task->rom_start = g_task_swap.new_rom_start;
    p_task->rom_size  = g_task_swap.new_rom_size;
    p_task->ram_start = g_task_swap.new_ram_start;
    p_task->ram_size  = g_task_swap.new_ram_size;
    p_task->stack_top = g_task_swap.new_ram_start + g_task_swap.new_ram_size;
    p_task->stack_bottom = (uint32 *)(void *)(p_task->stack_top - p_task->stack_size);
    p_task->entry = (void (*)(void))g_task_swap.new_entry;
    /* 恢复入口也指向新帧：RISC-V / LoongArch 的下一次切换是从 trap C 的
     * 返回值取帧的，这里同步一份，避免「切换落地」与「下一次切换」之间
     * TCB 里还指着旧块（旧块此刻马上就要被还回去）。 */
    p_task->stack_ptr = (unsigned long)p_new;
    #if (ARKRTOS_USE_STACK_USAGE == 1)
    p_task->stack_peak_low = p_task->stack_top;
    #endif
    arkrtos_mpu_build_task(p_task);
    arkrtos_mpu_set_app(p_task);

    g_task_swap.task_id = 0;

    ARKRTOS_LOGI("SWAP", "task %d now runs 0x%08X (rom 0x%08X, ram 0x%08X)",
               (int)task_id, (unsigned)g_task_swap.new_entry,
               (unsigned)p_task->rom_start, (unsigned)p_task->ram_start);

    return 1;
}

/* ---- 内核自检用的直连钩子 --------------------------------------------
 * swap 命令要验证的是「内核这四步 + 端口层帧改写」，不是小程序/App 装载器，
 * 所以它不能借用 mini/loader 那两个 take：它们各有一本在途账（槽位、缓冲
 * 归属），自检混进去会污染账本，也会被它们的槽位判定挡下。这里给自检一条
 * 直连路径：只有 swap 命令 arm 过之后这个钩子才认账，平时立即返回 0。
 * ------------------------------------------------------------------- */
static int32 g_swap_selftest_task  = 0;
static int32 g_swap_selftest_armed = 0;

void arkrtos_task_swap_selftest_arm(int32 task_id)
{
    g_swap_selftest_task  = task_id;
    g_swap_selftest_armed = 1;
}

int32 arkrtos_task_swap_selftest_take(void *p_exc_ctx)
{
    int32 rc;

    if((g_swap_selftest_armed == 0) ||
       (g_swap_selftest_task != arkrtos_current_task_id))
    {
        return 0;
    }

    rc = arkrtos_task_swap_take(p_exc_ctx, g_swap_selftest_task);

    /* 只有「这一帧真的被换掉了」才注销：arm 与 swap_arm 是两次调用，中间
     * 目标任务的 SVC 完全可能先到（它的优先级比 shell 高，一次 tick 就能
     * 被调度）。那种时候 swap_take 返回 0（挂起项还没立起来），如果在这里
     * 无条件注销，后面真正立起来的挂起项就再也没有钩子来接——实测表现为
     * 「v1 一直涨、v2 一直是 0」的 FAIL，而且只在某些时序下出现。
     * 负值是「已拒绝并清账」，那也是终局，同样注销。 */
    if(rc != 0)
    {
        g_swap_selftest_armed = 0;
    }
    return rc;
}
#endif /* ARKRTOS_USE_TASK_SWAP */

void SVC_Server(void *p_svc_ctx)
{
    arkrtos_trace_isr(ARKRTOS_TR_IRQ_SVC, ARKRTOS_TR_ISR_ENTER);
    uint32 svc_num = ARKRTOS_SVC_NUM(p_svc_ctx);

#if (ARKRTOS_USE_TASK_SWAP == 1)
    /* 内核自检（swap 命令）的落地钩子：排在 mini/loader 之前，让自检不经过
     * 那两个消费者、不碰它们的在途账本。不 arm 时立即返回 0。 */
    if(arkrtos_task_swap_selftest_take(p_svc_ctx) > 0)
    {
        arkrtos_trace_isr(ARKRTOS_TR_IRQ_SVC, ARKRTOS_TR_ISR_EXIT);
        return;
    }
    /* 热切换的落地钩子必须在「活体证据」之前：换成功之后这一帧已经是新镜像的
     * main()，本次系统调用不该再被记到旧镜像头上。两个消费者各查自己的在途账
     * （小程序 / App 槽位），内核那侧只挂一份，所以至多一个返回「已切换」；
     * 返回值 <0 的拒绝已经在各自的 take 里清账并打过日志，这里不重复报。 */
#if (ARKRTOS_USE_MINIAPP == 1)
    /* 小程序这条消费者只在编入小程序时才存在：arkrtos_mini.c 的整段实现挂在
     * ARKRTOS_USE_MINIAPP 之内，未编入时连符号都没有（不是空实现），所以
     * 这里必须与它同门——否则关掉小程序的板上会链接失败。 */
    if(arkrtos_mini_swap_take(p_svc_ctx, arkrtos_current_task_id) > 0)
    {
        arkrtos_trace_isr(ARKRTOS_TR_IRQ_SVC, ARKRTOS_TR_ISR_EXIT);
        return;
    }
#endif
    if(arkrtos_loader_swap_take(p_svc_ctx, arkrtos_current_task_id) > 0)
    {
        arkrtos_trace_isr(ARKRTOS_TR_IRQ_SVC, ARKRTOS_TR_ISR_EXIT);
        return;
    }
#endif

    /* Free liveness evidence: this task called into the kernel. */
    arkrtos_guard_svc(arkrtos_current_task_id);

#if (ARKRTOS_USE_SWAP_ROLLBACK == 1)
    /* 判定失败的执行点：这里已经是任务上下文（SVC 入口），可以停槽、重启
     * 旧槽、回收文件句柄。放在进内核的最前面，让被判定的镜像哪怕只发一次
     * 系统调用也能被换下去，而不是等它自己走到某个特定的调用上。 */
    arkrtos_swap_rollback_service();
#endif

#if (ARKRTOS_USE_LINUX_ABI == 1)
    /* Linux ABI 兼容层：号命中 Linux 表就按 Linux 语义处理（返回值已写回
     * a0）；不是 Linux 调用则原样落到下面 Ark 自己的号表。两个 ABI 的
     * 号放在哪里由 port 层判定，内核不感知寄存器布局。 */
    if(arkrtos_linux_abi_try(p_svc_ctx) != 0)
    {
        arkrtos_trace_isr(ARKRTOS_TR_IRQ_SVC, ARKRTOS_TR_ISR_EXIT);
        return;
    }
#endif

    /* Each handler keeps its case body verbatim; this switch is only the
     call-number -> entry mapping, so a new SVC adds one line here. */
    switch(svc_num)
    {
    case ARKRTOS_SVC_EVENT_CTRL:
        svc_event_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_SYS_INFO:
        svc_sys_info(p_svc_ctx);
        break;
    case ARKRTOS_SVC_TASK_CTRL:
        svc_task_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_DEV_IO:
        svc_dev_io(p_svc_ctx);
        break;
    case ARKRTOS_SVC_DRV_MGR:
        svc_drv_mgr(p_svc_ctx);
        break;
    case ARKRTOS_SVC_SYNC_CTRL:
        svc_sync_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_MQ_CTRL:
        svc_mq_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_SBUF_CTRL:
        svc_sbuf_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_MEMPOOL_CTRL:
        svc_mempool_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_TIMER_CTRL:
        svc_timer_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_THREAD_CTRL:
        svc_thread_ctrl(p_svc_ctx);
        break;
    case ARKRTOS_SVC_LOG:
        svc_log(p_svc_ctx);
        break;
    case ARKRTOS_SVC_SHELL:
        svc_shell(p_svc_ctx);
        break;
    case ARKRTOS_SVC_HEARTBEAT:
        svc_heartbeat(p_svc_ctx);
        break;
    case ARKRTOS_SVC_FILE_SYS:
        svc_file_sys(p_svc_ctx);
        break;
    case ARKRTOS_SVC_NET:
        svc_net(p_svc_ctx);
        break;
    #if (ARKRTOS_USE_ESET == 1)
    case ARKRTOS_SVC_ESET_CTRL:
        svc_eset_ctrl(p_svc_ctx);
        break;
    #endif
    #if (ARKRTOS_USE_WAITMULTI == 1)
    case ARKRTOS_SVC_WAITMULTI_CTRL:
        svc_waitmulti_ctrl(p_svc_ctx);
        break;
    #endif
    case ARKRTOS_SVC_APP_MGR:
        svc_app_mgr(p_svc_ctx);
        break;
    #if (ARKRTOS_USE_USHELL_ISO == 1)
    case ARKRTOS_SVC_USHELL_RET:
        svc_ushell_ret(p_svc_ctx);
        break;
    #endif
    #if (ARKRTOS_USE_APP_IRQ == 1)
    case ARKRTOS_SVC_APP_IRQ:
        svc_app_irq(p_svc_ctx);
        break;
    #endif
    default:
        break;
    }
    arkrtos_trace_isr(ARKRTOS_TR_IRQ_SVC, ARKRTOS_TR_ISR_EXIT);
}


/* ============================================================
 * CPU 异常统一处理入口
 * @brief HardFault / MemManage / BusFault / UsageFault 共用
 * @details 任务上下文中发生异常时做任务级恢复（重建栈帧重启该任务），
 *          连续故障达到 APP_CRASH_RESTART_MAX 的应用由 arkrtos_loader_on_fault()
 *          禁用，不再无限重启；内核/中断上下文异常则记录后停机等调试器接管。
 *          注意：CFSR/HFSR 保持不清，便于用调试器定位故障原因。
 * @return 可用于恢复的任务栈指针（非 0 时板级层调用 arkrtos_port_resume_task 完成恢复）；
 *         0 表示不可恢复，板级层应停机等待调试器。
 * ============================================================ */
unsigned long arkrtos_cpu_fault_handler(uint32 fault_type)
{
    if(arkrtos_current_task_id > 0)
    {
        int32 tid  = arkrtos_current_task_id;
        int32 next;

        #if ((ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_ELF == 1))
        /* T131：用户态（ELF 装载，is_priv == 0）任务按 Linux 语义终止，
         * 不重建栈帧重启 —— 重启会把 ld.so 入口重跑在已重定位的内存上，
         * 指针变成垃圾，接着把内核拖进 refill fatal。内核任务仍走原路径。 */
        if(arkrtos_task_table[tid - 1].is_priv == 0u)
        {
            return arkrtos_cpu_fault_kill_sig(fault_type, 11);
        }
        #endif

        arkrtos_fault_record(fault_type, tid);

        #if (ARKRTOS_USE_FAULT_RECOVER == 1)
        /* 未达连续故障上限：安排重启（重建栈帧）；
         * 达到上限：arkrtos_loader_on_fault 内部已置 INVALID 并清零 recover_pending，
         * 该 App 被禁用、不再重启。 */
        if(arkrtos_loader_on_fault(tid) == 1)
        {
            /* 已达连续故障上限、该 App 已被禁用：不重建栈帧，直接从调度中摘除。
             * 返回 -1 表示该任务不属于任何 App 槽位/驱动区（内核内置任务），
             * 仍按默认策略重启，不能当作“已禁用”处理。 */
        }
        else
        {
            arkrtos_task_recover_mark(tid);
        }
        #else
        arkrtos_ready_del(tid - 1);
        arkrtos_delay_disarm(tid - 1);
        arkrtos_task_table[tid - 1].status = ARKRTOS_TASK_INVALID;
        #endif

        /* 关键：故障路径不经 PendSV 切换。
         * HardFault 优先级(-1)高于 PendSV(0xFF)，故障处理程序活动期间 PendSV
         * 不会被服务；若只置 PendSV 就返回，PendSV 永远不会执行，故障任务会
         * 带着损坏现场继续运行（或落回向量末尾的 while(1)）——这正是此前
         * “连续崩溃达到上限即禁用”在真实硬件上从不生效的原因。
         * 这里直接选出下一个任务，把它的栈指针返回给板级层，
         * 由 arkrtos_port_resume_task() 完成“恢复寄存器 + 异常返回”，
         * 等价于 PendSV 切换的后半段。
         * old_psp 传 0：故障任务现场不再保存（它即将重建或被禁用）。 */
        next = arkrtos_sched_next() + 1;      /* recover_pending 在 sched_next 内部完成重建 */
        if(next < 0)
        {
            next = 0;                       /* 无就绪任务：退回空闲 */
        }

        return (unsigned long)arkrtos_sched_activate(next, 0u);
    }

    /* 内核/中断上下文异常：没有可重启的任务，记录后停机等待调试器接管 */
    arkrtos_fault_record(fault_type, 0);
    return 0u;
}

#if (ARKRTOS_USE_PAGING_MPROTECT == 1) || ((ARKRTOS_USE_PAGING == 1) && (ARKRTOS_USE_ELF == 1))
/**
* @brief 把「当前任务」直接摘掉并切走，不重启，按信号 sig 记账（T131）
* @param fault_type 故障类型（只用于记录）
* @param sig 终止该任务的信号号（Linux 语义：11=SIGSEGV、4=SIGILL、5=SIGTRAP）
* @return 可恢复的任务栈指针（非 0 时由板级层 resume_task 完成切换）；
*         0 表示没有可切换的任务，板级层应停机
* @details 与 arkrtos_cpu_fault_handler() 的差别只有一条，但这条决定一切：
*          **不调 arkrtos_task_recover_mark()**。故障若按「重启该任务」处理，
*          重启后第一条指令还是那次故障，于是无限重启（T131 实测：动态 ELF
*          程序在 ld.so 入口上重跑，指针变成垃圾，最后把内核拖进 refill
*          fatal）；按 Linux 的默认动作（SIGSEGV/SIGILL/SIGTRAP = 终止）摘掉
*          才对。fork 出来的子任务被摘掉后，父进程的 wait4 会照常收尸
*          （arkrtos_linux_abi_on_task_exit 就在这里调）。
*
*          收尾顺序与 arkrtos_task_kill_internal() 里那段一样，只是把
*          「自己切走」换成「返回下一个任务的栈指针」：本函数是在异常里调用的，
*          异常出口要靠返回的帧来 ertn，不能让 kill_internal 里那条
*          ARKRTOS_SWITCH_TASK() 在异常上下文中执行。
*          资源回收（互斥锁交接、VFS 句柄）刻意不在这里做：与
*          arkrtos_cpu_fault_handler() 的禁用分支同一取舍 —— 故障路径里不做
*          文件 I/O，句柄由 arkrtos_vfs_app_open() 在下次打开时回收。
*/
unsigned long arkrtos_cpu_fault_kill_sig(uint32 fault_type, int32 sig)
{
    if(arkrtos_current_task_id <= 0)
    {
        arkrtos_fault_record(fault_type, 0);
        return 0u;
    }

    {
        int32 tid  = arkrtos_current_task_id;
        int32 next;

        arkrtos_fault_record(fault_type, tid);

        ARKRTOS_DISABLE_IRQ();
        arkrtos_ready_del(tid - 1);
        arkrtos_delay_disarm(tid - 1);
        arkrtos_task_table[tid - 1].status = ARKRTOS_TASK_INVALID;
        ARKRTOS_ENABLE_IRQ();

        /* 先让 fork 记账收尾再选下一个任务：父进程被唤醒后第一件事就是读
         * 「子进程死了吗 / 退出码是什么」，读到的必须是终态。 */
        #if (ARKRTOS_USE_EXIT_CODE == 1)
        /* 这不是 exit(code)，是「被信号终止」：Linux 下写只读页收到的是
         * SIGSEGV，父进程 wait4 拿到的是 WIFSIGNALED 而不是 WIFEXITED。
         * 记成普通退出码会让 11 看起来像程序自己 exit(11)。 */
        arkrtos_task_table[tid - 1].exit_code      = sig;
        arkrtos_task_table[tid - 1].exit_by_signal = 1u;
        arkrtos_task_table[tid - 1].exit_code_set  = 1u;
        /* 故障摘任务同样要当场落账，理由同 arkrtos_thread_exit_code_internal()。 */
        arkrtos_elf_note_task_exit(tid, sig);
        #endif
        arkrtos_linux_abi_on_task_exit(tid);

        next = arkrtos_sched_next() + 1;
        if(next < 0)
        {
            next = 0;
        }

        return (unsigned long)arkrtos_sched_activate(next, 0u);
    }
}

/**
* @brief 摘掉当前任务并切走，不重启（U-22：mprotect 违规写的处置；信号固定 SIGSEGV）
* @param fault_type 故障类型（只用于记录）
* @return 可恢复的任务栈指针（非 0 时由板级层 resume_task 完成切换）；0 = 无可切换任务
*/
unsigned long arkrtos_cpu_fault_kill(uint32 fault_type)
{
    return arkrtos_cpu_fault_kill_sig(fault_type, 11);
}
#endif /* ARKRTOS_USE_PAGING_MPROTECT == 1 || (PAGING && ELF) */

unsigned long arkrtos_hardfault_handler(void)
{
    return arkrtos_cpu_fault_handler(ARKRTOS_FAULT_HARDFAULT);
}

/* 就绪位图自愈与调度决策探针的诊断变量定义在后面的「就绪队列」一节，
 * 调度入口处也要写它们，这里前向声明（同文件内的全局对象）。 */
extern volatile uint32 arkrtos_ready_heal_cnt;
extern volatile uint32 arkrtos_ready_heal_head;
extern volatile uint32 arkrtos_sched_stale_cnt;
extern volatile uint32 arkrtos_sched_stale_id;
extern volatile uint32 arkrtos_sched_stale_st;
extern volatile uint32 arkrtos_sched_probe_pos;

int32 arkrtos_sched_is_switching(void)
{
    int32 new_idx = arkrtos_sched_next() + 1;

    #if (ARKRTOS_USE_SCHED_LOCK == 1)
    /* 调度器锁定期间不切换任务；超时处理已在 arkrtos_sched_next 内完成 */
    if(arkrtos_sched_lock_nest != 0u)
    {
        return ARKRTOS_TASK_ERR_CONTEXT;
    }
    #endif

    if((new_idx < 0) || (new_idx > (int32)arkrtos_task_count))
    {
        /* 任务号越界：绝不能让上层拿它去索引任务表（越界读会读到介质数组，
         * 拿到 0xffffffff 当栈指针，随后在架构层以「访存非对齐」崩溃）。
         * 计数留证：这条分支真的被走到过，说明上游有脱钩还没修干净。 */
        arkrtos_sched_probe_pos += 0x10000u;
        return ARKRTOS_TASK_NONE;
    }
    if(new_idx == arkrtos_current_task_id)
    {
        return ARKRTOS_TASK_NONE;                          /* 还是它自己，不必拉 PendSV */
    }
    return new_idx;
}

/* 就绪位图自愈的诊断变量定义在后面的「就绪队列」一节，调度入口也要写它，
 * 这里前向声明（同文件内的全局对象）。 */
#if (ARKRTOS_USE_STACK_GUARD == 1)
/**
* @brief 校验一个任务的栈底保护字（0 基槽位）
* @return 1 = 保护字已被踩，0 = 正常或该任务未布防
* @details 判据是「栈底那一个字还是不是 ARKRTOS_STACK_END_FLAG_VAL」。
*          和「保存的 PSP 低于栈底」不是同一件事：陷阱帧、越界指针、
*          DMA 写穿都能让栈底被改写而保存下来的 PSP 仍在上方。
*          报一次就置 reported，避免每个节拍都往故障环里塞同一条记录；
*          布防位保持不清，这样切换路径仍会据此把任务摘除。
*/
int32 arkrtos_stack_guard_check(int32 slot)
{
    arkrtos_task_t *p_task;

    if((slot < 0) || (slot >= (int32)arkrtos_task_count))
    {
        return 0;
    }

    p_task = &arkrtos_task_table[slot];
    if((p_task->stack_bottom == 0) || (p_task->stack_guard_armed == 0u))
    {
        return 0;
    }
    if(p_task->stack_bottom[0] == (uint32)ARKRTOS_STACK_END_FLAG_VAL)
    {
        return 0;
    }

    if(p_task->stack_guard_reported == 0u)
    {
        char num[12];
        uint32 n = (uint32)(slot + 1);
        uint32 nd = 0u;

        p_task->stack_guard_reported = 1u;
        arkrtos_fault_record(ARKRTOS_FAULT_STACKOVF, slot + 1);

        while(n > 0u)
        {
            num[nd++] = (char)('0' + (n % 10u));
            n /= 10u;
        }

        (void)arkrtos_console_write((const uint8 *)"[STK] task ", 11u);
        while(nd > 0u)
        {
            nd--;
            (void)arkrtos_console_write((const uint8 *)&num[nd], 1u);
        }
        (void)arkrtos_console_write(
            (const uint8 *)": stack bottom flag overwritten\n", 32u);
    }

    return 1;
}

void arkrtos_stack_guard_check_current(void)
{
    if(arkrtos_current_task_id > 0)
    {
        (void)arkrtos_stack_guard_check(arkrtos_current_task_id - 1);
    }
}

/* ---------------- 启动/idle 上下文的栈守卫 ----------------
 * 这块栈不属于任何任务槽位，走不了 arkrtos_task_table；水位用「图案扫描」
 * 量：布防时把 [bottom, top) 填 ARKRTOS_STACK_FILL_PATTERN，之后「最低的
 * 非图案字」就是峰值水位。每拍只从已知水位往下探，代价 O(新增深度)，稳态
 * 通常 0 次比较。
 *
 * 为什么不用 arkrtos_idle_stack_ptr：它记的是**陷阱帧基址**（sp - 256），
 * 而 la_trap_c 与它下面整条链才是真正吃栈的部分 —— 实测 1 KB 的 idle 栈
 * 里，帧基址以上只有 256 B，链本身吃到 896 B。拿帧基址当水位会把整段用量
 * 读成「没用」，正好把要抓的那次溢出读没。 */
static uint32 s_ctx_guard_bottom = 0u;
static uint32 s_ctx_guard_top    = 0u;
static uint32 s_ctx_guard_low    = 0u;   /* 已知最低的「已写」字地址 */
static uint8  s_ctx_guard_armed  = 0u;
static uint8  s_ctx_guard_reported = 0u;

static void arkrtos_guard_putu(uint32 v)
{
    char num[12];
    uint32 nd = 0u;

    if(v == 0u)
    {
        (void)arkrtos_console_write((const uint8 *)"0", 1u);
        return;
    }
    while((v > 0u) && (nd < 11u))
    {
        num[nd++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while(nd > 0u)
    {
        nd--;
        (void)arkrtos_console_write((const uint8 *)&num[nd], 1u);
    }
}

void arkrtos_stack_guard_watch_context(uint32 stack_bottom, uint32 stack_size,
                                       uint32 stack_top)
{
    arkrtos_svc_arg_t *p;
    uint32 i;

    s_ctx_guard_armed    = 0u;
    s_ctx_guard_reported = 0u;
    s_ctx_guard_bottom   = 0u;
    s_ctx_guard_top      = 0u;
    s_ctx_guard_low      = 0u;

    /* 参数不成立就干脆不布防 —— 半截守卫比没有守卫更坏（它会给出「余量很
     * 足」的假读数）。 */
    /* 只要求「字对齐」：扫描与填图案都是按 32 位字做的。早先按 16 字节判定，
     * 结果 rv32 的 s_idle_stack 落在 0x...00c（4 字节对齐、非 16 对齐）时布防
     * 被静默拒绝，shell 连一行读数都不打——这比布防失败本身更难发现。 */
    if((stack_size < 256u) || ((stack_bottom & 0x3u) != 0u) ||
       ((stack_top & 0x3u) != 0u) || (stack_top <= stack_bottom) ||
       ((stack_top - stack_bottom) > stack_size))
    {
        return;
    }

    /* 只填 [bottom, top)：top 是调用方马上要送进 enter_idle 的栈指针，它以上
     * 没有属于这块栈的活帧；填整段会连调用者自己的活帧一起冲掉。 */
    p = (arkrtos_svc_arg_t *)(unsigned long)stack_bottom;
    for(i = 0u; i < ((stack_top - stack_bottom) / 4u); i++)
    {
        p[i] = (uint32)ARKRTOS_STACK_FILL_PATTERN;
    }

    s_ctx_guard_bottom = stack_bottom;
    s_ctx_guard_top    = stack_top;
    s_ctx_guard_low    = stack_top;
    s_ctx_guard_armed  = 1u;
}

void arkrtos_stack_guard_check_context(void)
{
    uint32 low;
    uint32 margin;

    if(s_ctx_guard_armed == 0u)
    {
        return;
    }

    /* 逐字找「最低的非图案字」。**不能**一碰到图案就停：实测 rv32 的陷阱帧
     * 顶部 8 字节就是没被写过的图案（0x801993f8/fc），从 top 往下走两步就撞上，
     * 于是 low 停在 top、used 报 0——既低报了用量，也会让真正触底时一声不响。
     * 全区间扫描的代价是每拍至多 stack_words 次 32 位读，1 KB 栈即 256 次。*/
    low = s_ctx_guard_low;
    {
        uint32 a = low;

        while(a > s_ctx_guard_bottom)
        {
            a -= 4u;
            if(((const uint32 *)(unsigned long)a)[0] !=
               (uint32)ARKRTOS_STACK_FILL_PATTERN)
            {
                low = a;
            }
        }
    }
    s_ctx_guard_low = low;

    margin = ((low > s_ctx_guard_bottom) ? (low - s_ctx_guard_bottom) : 0u);
    if((low > s_ctx_guard_bottom) &&
       (margin >= (uint32)ARKRTOS_STACK_GUARD_CTX_MARGIN))
    {
        return;
    }

    if(s_ctx_guard_reported == 0u)
    {
        s_ctx_guard_reported = 1u;
        arkrtos_fault_record(ARKRTOS_FAULT_STACKOVF, 0);

        (void)arkrtos_console_write((const uint8 *)"[STK] context stack ",
                                    (uint32)(sizeof("[STK] context stack ") - 1u));
        if(low <= s_ctx_guard_bottom)
        {
            (void)arkrtos_console_write((const uint8 *)"overflow",
                                        (uint32)(sizeof("overflow") - 1u));
        }
        else
        {
            (void)arkrtos_console_write((const uint8 *)"low margin",
                                        (uint32)(sizeof("low margin") - 1u));
        }
        (void)arkrtos_console_write((const uint8 *)" low=0x",
                                    (uint32)(sizeof(" low=0x") - 1u));
        {
            /* 十六进制打印：低 32 位足够（这块栈在 4 GB 内的普通 RAM 上） */
            static const char hex[] = "0123456789abcdef";
            int32 sh;
            for(sh = 28; sh >= 0; sh -= 4)
            {
                char c = hex[(low >> (uint32)sh) & 0xFu];
                (void)arkrtos_console_write((const uint8 *)&c, 1u);
            }
        }
        (void)arkrtos_console_write((const uint8 *)" margin=",
                                    (uint32)(sizeof(" margin=") - 1u));
        arkrtos_guard_putu(margin);
        (void)arkrtos_console_write((const uint8 *)"B\n",
                                    (uint32)(sizeof("B\n") - 1u));
    }
}

int32 arkrtos_stack_guard_context_info(uint32 out[4])
{
    if(s_ctx_guard_armed == 0u)
    {
        return -1;
    }

    out[0] = s_ctx_guard_bottom;
    out[1] = s_ctx_guard_top;
    out[2] = s_ctx_guard_low;
    out[3] = ((s_ctx_guard_low > s_ctx_guard_bottom)
              ? (s_ctx_guard_low - s_ctx_guard_bottom) : 0u);
    return 0;
}
#endif /* ARKRTOS_USE_STACK_GUARD */

unsigned long arkrtos_sched_activate(int32 new_task, unsigned long old_psp)
{
    int32 tid = arkrtos_current_task_id - 1;
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
    /* 换下的是谁：下面会把 current 改成 new_task，之后就拿不到旧号了。
     * 对称档要用它把"放掉几个嵌套层的锁"记到旧任务名下。 */
    int32 old_id = arkrtos_current_task_id;
#endif

    /* new_task == 0 表示切到空闲任务；1..task_count 是合法任务号。
     * 越界号一律拒绝（返回 0 = 不切换，调用方保持原帧），
     * 否则下面 tid = new_task - 1 会越界读写任务表与介质数组。 */
    if((new_task < 0) || (new_task > (int32)arkrtos_task_count))
    {
        arkrtos_ready_heal_cnt++;
        arkrtos_ready_heal_head = (uint32)new_task;
        return 0;
    }

    /* 目标状态闸门（2026-12-03）：切换号是「决定」的产物，而决定与真正
     * 切换之间若被异常/中断重排（本目标上的根因是 LA32 就地切换路径的关
     * 中断掩码写成了 1，只清 CRMD.PLV[0]，已修），这个号就已经过期：目标
     * 可能在此期间自行阻塞（status=WAIT）并被摘出就绪链。照旧强行置
     * RUNNING 会让它切出时变成 status=READY 且 ready_next=NIL 的孤儿 ——
     * 位图里早已没有它，从此再也调度不到，系统只剩 idle 与 shell 在跑
     * （2026-12-03 在 LA32 上 1 ms 加压复现；修后 16 lane × 60 s 零命中）。
     * 这里守住唯一合法前提：目标要么在就绪链上（READY），要么就是当前任务
     * （RUNNING）；否则拒绝本次切换（返回 0 = 调用方保持当前帧），由下一个
     * 节拍重新决策。计数恒为 0 是健康不变量；非 0 说明还有重排窗口，
     * 现场留在 arkrtos_sched_stale_* 里（非 static，可从 QEMU monitor 读）。
     * 与上面越界号的「拒绝但不切换」同一取舍：宁可晚一拍，不可把不可运行
     * 的任务推上 CPU。 */
    if((new_task > 0) && (new_task <= (int32)arkrtos_task_count))
    {
        uint32 nst = (uint32)arkrtos_task_table[new_task - 1].status;

        if((nst != (uint32)ARKRTOS_TASK_READY) && (nst != (uint32)ARKRTOS_TASK_RUNNING))
        {
            arkrtos_sched_stale_cnt++;
            arkrtos_sched_stale_id = (uint32)new_task;
            arkrtos_sched_stale_st = nst;
            return 0;
        }
    }

    ARKRTOS_SCHED_STAT_BEGIN();

    if(arkrtos_current_task_id == 0)
    {
        arkrtos_idle_stack_ptr = old_psp;
    }
    else if(old_psp != 0u)
    {
        /* old_psp == 0：故障恢复路径，调用方不保存故障任务现场
         * （该任务即将重建栈帧或被禁用），跳过 stack_ptr 回写与栈检查。 */
        arkrtos_task_table[tid].stack_ptr = old_psp;
        #if (ARKRTOS_USE_STACK_USAGE == 1)
        /* 记录历史最低栈指针（栈向低地址增长），用于峰值栈用量统计 */
        if(old_psp < arkrtos_task_table[tid].stack_peak_low)
        {
            arkrtos_task_table[tid].stack_peak_low = old_psp;
        }
        #endif


        if(arkrtos_task_table[tid].status == ARKRTOS_TASK_RUNNING)
        {
            #if (ARKRTOS_USE_STACK_GUARD == 1)
            /* 先查栈底保护字：它能在 PSP 还没掉到栈底以下时就把
             * 「帧/野指针写穿栈底」认出来。命中即摘除，和下面的
             * PSP 判据同一个去向（记录已在 check 里写过）。 */
            if(arkrtos_stack_guard_check(tid) != 0)
            {
                arkrtos_ready_del(tid);
                arkrtos_delay_disarm(tid);
                arkrtos_task_table[tid].status = ARKRTOS_TASK_INVALID;
            }
            else
            #endif
            #if (ARKRTOS_USE_STACK_CHECK == 1)
            /* 栈溢出检测：保存的 PSP 若已低于栈底地址，说明栈越界了。
             * 仅在 RUNNING 状态下检测，避免对 WAIT 任务误判（详见移植手册已知问题）。
             *
             * 两道前置判据，缺一不可（间歇签名的完整取证见 docs/QEMU模拟器移植与验证.md §5.34）：
             *   - stack_size == 0：栈界**未知**。clone(2) 只把栈顶交给内核
             *     （见 arkrtos_elf_thread 的注释），既没有栈底也没有长度。
             *     此时拿栈顶当栈底比，任何一次「RUNNING 期间被节拍抢占」都会
             *     被判成溢出并把线程静默摘除 —— 实测 fps 2000Hz 下 2.5% 命中，
             *     表现是配额段「活任务数」莫名少一个。
             *   - stack_bottom == 0：没有可比的栈底（同上，用 0 显式表示未知）。
             * 未知边界不判溢出：假装知道边界比不知道更危险。 */
            if((arkrtos_task_table[tid].stack_size != 0u) &&
               (arkrtos_task_table[tid].stack_bottom != 0) &&
               (old_psp < (unsigned long)arkrtos_task_table[tid].stack_bottom))
            {
                /* 记录到故障表：栈溢出属于「无声死亡」，不记的话，
                 * 任务表里只会多出一行 INVALID，控制台上没有任何线索。 */
                {
                    /* 这里在上下文切换路径上，不能走 ARKRTOS_LOGx（那套要
                     * 拿日志锁、可能触发调度）；用裸打印，单核下不会与别的
                     * 输出交错。只在这一条故障路上出现，常态零开销。
                     * 声明只有一份：arkrtos_hal.h 的板级控制台契约
                     * （门禁 hw-decoupling 钉住，本地再写一遍就会类型漂移）。 */
                    arkrtos_board_puts("[STKOVF] task ");
                    arkrtos_board_putu((unsigned int)(tid + 1));
#if (ARKRTOS_USE_LINUX_FORK == 1)
                    arkrtos_board_puts(" gen ");
                    arkrtos_board_putu((unsigned int)arkrtos_task_table[tid].generation);
#endif
                    arkrtos_board_puts(" psp ");
                    arkrtos_board_putu((unsigned int)old_psp);
                    arkrtos_board_puts(" bottom ");
                    arkrtos_board_putu((unsigned int)(unsigned long)arkrtos_task_table[tid].stack_bottom);
                    arkrtos_board_puts(" size ");
                    arkrtos_board_putu((unsigned int)arkrtos_task_table[tid].stack_size);
#if (ARKRTOS_USE_APP_QUOTA == 1)
                    arkrtos_board_puts(" owner ");
                    arkrtos_board_putu((unsigned int)arkrtos_task_table[tid].app_owner);
#endif
                    arkrtos_board_puts("\n");
                }
                arkrtos_fault_record(ARKRTOS_FAULT_STACKOVF, (int32)tid + 1);
                arkrtos_ready_del(tid);           /* 栈溢出：从就绪集中摘除 */
                arkrtos_delay_disarm(tid);
                arkrtos_task_table[tid].status = ARKRTOS_TASK_INVALID;
            }
            else
            #endif
            {
                arkrtos_task_table[tid].status = ARKRTOS_TASK_READY;
            }
        }
    }

    arkrtos_trace_switch(
        (uint8)((arkrtos_current_task_id > 0) ? (uint32)(arkrtos_current_task_id - 1) : (uint32)ARKRTOS_TR_ID_IDLE),
        (uint8)((new_task > 0) ? (uint32)(new_task - 1) : (uint32)ARKRTOS_TR_ID_IDLE));
    arkrtos_current_task_id = new_task;
    if(arkrtos_current_task_id > 0)
    {
        tid = arkrtos_current_task_id - 1;
        arkrtos_task_table[tid].touch_tick = arkrtos_kernel_tick;
        arkrtos_task_table[tid].status = ARKRTOS_TASK_RUNNING;
        arkrtos_mpu_set_app(&arkrtos_task_table[tid]);
        #if (ARKRTOS_USE_PRIV == 1)
        /* CONTROL is a CPU register, not part of the task frame, so the
         * incoming task's privilege has to be re-applied on every switch
         * exactly like the MPU regions are. This runs in Handler mode
         * (PendSV / fault path), which is what lets the kernel move in both
         * directions while unprivileged code cannot raise its own level. */
        arkrtos_port_set_thread_priv((uint32)arkrtos_task_table[tid].is_priv);
        #endif
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        /* 先登记"这个核在跑它"（还要在锁里做），再放锁并把深度记给旧任务。
         * 顺序不能反：放锁之后另一颗核立刻可能进内核，它读到的运行核登记
         * 必须是新的。 */
        arkrtos_smp_sym_set_running(arkrtos_port_cpu_id(), arkrtos_current_task_id);
        arkrtos_smp_sym_switch_out(old_id);
        /* 引导核第一次真的把任务推上 CPU：此刻次核才被允许参与调度。
         * 必须晚于 set_running——次序反了，次核会看到一个"全都没在跑"的
         * 登记表，把本核正要上的任务再选一遍。 */
        if(arkrtos_port_cpu_id() == 0u)
        {
            arkrtos_smp_sym_go();
        }
#endif
        ARKRTOS_SCHED_STAT_END();         /* sched_activate: task path */
        return arkrtos_task_table[tid].stack_ptr;
    }
    else
    {
        arkrtos_current_task_id = 0;

        /* A task switch rewrites every MPU region register, so the idle task
         * needs its own context restored here (captured at startup by the
         * board through arkrtos_port_set_idle_mpu()). */
        arkrtos_mpu_set_idle();
        #if (ARKRTOS_USE_PRIV == 1)
        arkrtos_port_set_thread_priv(1u);    /* the idle task is kernel code */
        #endif
#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        arkrtos_smp_sym_set_running(arkrtos_port_cpu_id(), 0);
        arkrtos_smp_sym_switch_out(old_id);
        if(arkrtos_port_cpu_id() == 0u)
        {
            arkrtos_smp_sym_go();
        }
#endif
        ARKRTOS_SCHED_STAT_END();         /* sched_activate: idle path */
        return arkrtos_idle_stack_ptr;
    }
}

/* ============================================================
 * O(1) 就绪队列与延时链
 *
 * 旧实现每做一次调度决策就全表扫一遍（选最高优先级）：
 *   选择 O(N)、同优先级轮转 O(N)、每拍倒计时 O(N)。
 * 这里换成两个链表 + 一张两级位图，把「选任务」「轮转」「倒计时」
 * 全部降到 O(1)。延时链的插入是 O(N)，但插入只发生在任务阻塞时，
 * 不在调度决策路径上（RT-Thread 的 rt_timer_start 同样是 O(N) 插入）。
 * ============================================================ */

/* 就绪位图：bit p = 优先级 p 上有就绪任务。
 * 优先级是 0..254 的 uint8（255 是保留哨兵，注册时已拒绝），
 * 所以用 8 个 32 位字 + 一个 8 位组位图，两级定位固定两步。 */
static uint32 arkrtos_ready_map[8];
static uint8  arkrtos_ready_group = 0u;

/* 每个优先级的就绪任务双向循环链表头（存任务下标；ARKRTOS_TASK_NIL=空桶） */
static uint8 arkrtos_ready_head[256];

/* 延时链：按 delay_tick 升序的双向链表，表头单独保存 */
static uint8 arkrtos_delay_head = ARKRTOS_TASK_NIL;

static uint32 arkrtos_ready_total = 0u;       /* 就绪链上的任务数（自检/调试用） */
static uint8  arkrtos_recover_cnt  = 0u;      /* 待恢复任务数：为 0 时整段跳过扫描 */

/*
 * 取 32 位最低置位位号（0..31），入参必须非 0。
 * 不用 CMSIS 的 __CLZ/__RBIT：内核源文件不依赖 CMSIS 头，
 * 这里用固定 5 步二分，步数与输入无关，仍是 O(1)。
 */
static uint8 arkrtos_lowbit32(uint32 v)
{
    uint8 n = 0u;

    if((v & 0x0000FFFFu) == 0u) { n = (uint8)(n + 16u); v >>= 16; }
    if((v & 0x000000FFu) == 0u) { n = (uint8)(n + 8u);  v >>= 8;  }
    if((v & 0x0000000Fu) == 0u) { n = (uint8)(n + 4u);  v >>= 4;  }
    if((v & 0x00000003u) == 0u) { n = (uint8)(n + 2u);  v >>= 2;  }
    if((v & 0x00000001u) == 0u) { n = (uint8)(n + 1u); }
    return n;
}

/* ------------------------------------------------------------
 * 就绪链表：入桶 / 出桶 / 取最优
 * 约定：调用方必须处在关中断的临界区内（内核里所有调用点都满足）。
 * ------------------------------------------------------------ */

static void arkrtos_ready_link(int32 idx, uint8 prio)
{
    uint8 h = arkrtos_ready_head[prio];
    uint8 i = (uint8)idx;

    if(h == ARKRTOS_TASK_NIL)
    {
        arkrtos_ready_head[prio] = i;
        arkrtos_task_table[idx].ready_next = i;
        arkrtos_task_table[idx].ready_prev = i;
    }
    else
    {
        uint8 tail = arkrtos_task_table[h].ready_prev;    /* 桶尾：新就绪者排在最后 */

        arkrtos_task_table[tail].ready_next = i;
        arkrtos_task_table[i].ready_prev = tail;
        arkrtos_task_table[i].ready_next = h;
        arkrtos_task_table[h].ready_prev = i;
    }

    arkrtos_ready_map[prio >> 5] |= (1u << (prio & 31u));
    arkrtos_ready_group |= (uint8)(1u << (prio >> 5));
    arkrtos_ready_total++;
}

static void arkrtos_ready_unlink(int32 idx, uint8 prio)
{
    uint8 i = (uint8)idx;
    uint8 n = arkrtos_task_table[idx].ready_next;
    uint8 p = arkrtos_task_table[idx].ready_prev;

    if(n == ARKRTOS_TASK_NIL)
    {
        return;                                 /* 本来就不在链上 */
    }

    if(n == i)
    {
        arkrtos_ready_head[prio] = ARKRTOS_TASK_NIL;
        arkrtos_ready_map[prio >> 5] &= ~(1u << (prio & 31u));
        if(arkrtos_ready_map[prio >> 5] == 0u)
        {
            arkrtos_ready_group &= (uint8)~(1u << (prio >> 5));
        }
    }
    else
    {
        arkrtos_task_table[n].ready_prev = p;
        arkrtos_task_table[p].ready_next = n;
        if(arkrtos_ready_head[prio] == i)
        {
            arkrtos_ready_head[prio] = n;
        }
    }

    arkrtos_task_table[idx].ready_next = ARKRTOS_TASK_NIL;
    arkrtos_task_table[idx].ready_prev = ARKRTOS_TASK_NIL;
    if(arkrtos_ready_total > 0u)
    {
        arkrtos_ready_total--;
    }
}

/* 位图自愈计数与现场快照（诊断用，非 static 以便从 QEMU monitor / nm 直接读）。
 * 位图只是 status 的索引：一旦「组有位、组内无位」或「位有、桶头为空」这种脱钩
 * 出现，旧实现会把 255（桶空哨兵）当成任务号返回，上层 +1 变成 256，
 * 再拿去索引任务表就是越界读——那正是 LoongArch64 上偶发 ADEM 的成因。
 * 这里不再返回哨兵，而是就地清掉脱钩的位，并把现场留下来。 */
volatile uint32 arkrtos_ready_heal_cnt  = 0u;
volatile uint32 arkrtos_ready_heal_g    = 0u;
volatile uint32 arkrtos_ready_heal_word = 0u;
volatile uint32 arkrtos_ready_heal_bit  = 0u;
volatile uint32 arkrtos_ready_heal_head = 0u;
volatile uint32 arkrtos_ready_heal_map[8];
volatile uint32 arkrtos_ready_heal_total = 0u;

/* 「过期切换号」拦截计数（见 arkrtos_sched_activate 内的目标状态闸门）。
 * 健康系统恒为 0。非 static 便于从 QEMU monitor / nm 直接读，
 * 与上面 ready_heal 一组同一取舍。 */
volatile uint32 arkrtos_sched_stale_cnt = 0u;
volatile uint32 arkrtos_sched_stale_id  = 0u;
volatile uint32 arkrtos_sched_stale_st  = 0u;

static void arkrtos_ready_heal(uint32 w, uint32 b, uint32 head)
{
    arkrtos_ready_heal_cnt++;
    arkrtos_ready_heal_g    = (uint32)arkrtos_ready_group;
    arkrtos_ready_heal_word = (b == 0xFFFFFFFFu) ? 0u : arkrtos_ready_map[w];
    arkrtos_ready_heal_bit  = b;
    arkrtos_ready_heal_head = head;
    arkrtos_ready_heal_total = arkrtos_ready_total;
    {
        uint32 i;

        for(i = 0u; i < 8u; i++)
        {
            arkrtos_ready_heal_map[i] = arkrtos_ready_map[i];
        }
    }
}

#if (ARKRTOS_USE_SCHED_DEADLINE == 1)
/* ------------------------------------------------------------
 * U-28：deadline 类（EDF 选择 + 固定周期补回的预算节流）
 *
 * 改这段之前先读三条不变量：
 *   1) 预算只按「真正占着 CPU 的拍」扣：节拍中断里 arkrtos_current_task_id
 *      指的就是被这一拍打断的那个任务，扣它就是扣「跑过的拍」。放在切换
 *      之前扣，跑在别的任务上时不会误扣。
 *   2) 节流 = 从就绪集摘下 + dl_throttled=1。摘下来之后位图里没有它，
 *      ready_top 不会再选中它；补回时再 ready_add 挂回去。不能改成
 *      「选中时跳过」——那样它会一直占着桶头，把同优先级的普通任务挡死。
 *   3) 周期边界就是绝对截止时刻：dl_abs_tick 每过一拍顺延一个周期，同时
 *      补满预算、解除节流。落后超过一个周期（系统已过载）时直接重新对齐，
 *      不补一串「历史预算」——那会把一次过载变成雪崩。
 *
 * 只有一条 deadline 任务时不节流（Linux 同型）：没有同类的竞争者，就没有
 * 需要它让出的对象，节流只会白扔预算。
 * ------------------------------------------------------------ */

/* ns -> 节拍，向上取整。1 ns 的预算不能被算成 0 拍（那等于设了没设）；
 * 向上取整是单调的，所以 runtime<=deadline<=period 换算后仍成立。 */
static uint32 arkrtos_dl_ns_to_tick(uint32 ns)
{
    uint32 tick_ns = (uint32)ARKRTOS_TICK_PERIOD_US * 1000u;

    return (uint32)((((unsigned long long)ns) + tick_ns - 1ull) / tick_ns);
}

/* 已用带宽（ns / s），skip 为要排除的任务下标（-1 = 不排除）。
 * 用 ns 原参数算，不用节拍反推：节拍是向上取整的，反推会把比值算偏，
 * 而准入是要给人看数的。 */
static unsigned long long arkrtos_dl_bw_except(int32 skip)
{
    int32 i;
    unsigned long long sum = 0ull;

    for(i = 0; i < (int32)arkrtos_task_count; i++)
    {
        const arkrtos_task_t *p = &arkrtos_task_table[i];

        if((i == skip) || (p->dl_active == 0u) || (p->status == ARKRTOS_TASK_INVALID))
        {
            continue;
        }
        sum += (((unsigned long long)p->dl_runtime_ns) * 1000000000ull) / p->dl_period_ns;
    }
    return sum;
}

unsigned long long arkrtos_task_dl_bw_ns(void)
{
    return arkrtos_dl_bw_except(-1);
}

/* 有几条活着的 deadline 任务（节流判定用） */
static uint32 arkrtos_dl_active_count(void)
{
    int32 i;
    uint32 n = 0u;

    for(i = 0; i < (int32)arkrtos_task_count; i++)
    {
        const arkrtos_task_t *p = &arkrtos_task_table[i];

        if((p->dl_active != 0u) && (p->status != ARKRTOS_TASK_INVALID))
        {
            n++;
        }
    }
    return n;
}

/* EDF 选择：绝对截止时刻最早者胜，同刻按任务号小者（下标小）。
 * 节流的、不在就绪态的一律跳过；次核任务不参与本核决策。 */
static int32 arkrtos_dl_top(void)
{
    int32 i;
    int32 best = ARKRTOS_TASK_NONE;

    for(i = 0; i < (int32)arkrtos_task_count; i++)
    {
        const arkrtos_task_t *p = &arkrtos_task_table[i];

        if((p->dl_active == 0u) || (p->dl_throttled != 0u))
        {
            continue;
        }
        if((p->status != ARKRTOS_TASK_READY) && (p->status != ARKRTOS_TASK_RUNNING))
        {
            continue;
        }
        #if (ARKRTOS_USE_SMP_SCHED == 1)
        if(arkrtos_smp_sched_owned_by_other(i) != 0u)
        {
            continue;
        }
        #endif
        if((best == ARKRTOS_TASK_NONE) ||
           ((int32)(p->dl_abs_tick - arkrtos_task_table[best].dl_abs_tick) < 0))
        {
            best = i;
        }
    }
    return best;
}

/* 每拍：先补回（周期边界），再扣当前任务一拍预算 */
static void arkrtos_dl_tick(void)
{
    int32 i;
    uint32 n;
    arkrtos_task_t *c;

    for(i = 0; i < (int32)arkrtos_task_count; i++)
    {
        arkrtos_task_t *p = &arkrtos_task_table[i];

        if(p->dl_active == 0u)
        {
            continue;
        }
        if((int32)(arkrtos_kernel_tick - p->dl_abs_tick) < 0)
        {
            continue;                           /* 还没到周期边界 */
        }

        p->dl_abs_tick += p->dl_period_tick;     /* 顺延一个周期 */
        if((int32)(p->dl_abs_tick - arkrtos_kernel_tick) <= 0)
        {
            /* 落后超过一个周期：系统已经过载，重新对齐而不是补历史 */
            p->dl_abs_tick = arkrtos_kernel_tick + p->dl_period_tick;
        }
        p->dl_budget_tick = p->dl_runtime_tick;
        if(p->dl_throttled != 0u)
        {
            p->dl_throttled = 0u;
            if((p->status == ARKRTOS_TASK_READY) || (p->status == ARKRTOS_TASK_RUNNING))
            {
                arkrtos_ready_add(i);
            }
        }
    }

    if(arkrtos_current_task_id <= 0)
    {
        return;                                 /* 空闲任务不扣任何人的预算 */
    }
    c = &arkrtos_task_table[arkrtos_current_task_id - 1];
    if((c->dl_active == 0u) || (c->dl_throttled != 0u))
    {
        return;
    }

    n = arkrtos_dl_active_count();
    if(n <= 1u)
    {
        /* 只有一条 deadline 任务：不节流（Linux 同型），但预算照记，
         * 免得后来加进第二条时它凭空多出一整轮。 */
        if(c->dl_budget_tick > 0u)
        {
            c->dl_budget_tick--;
        }
        return;
    }

    if(c->dl_budget_tick > 0u)
    {
        c->dl_budget_tick--;
    }
    if(c->dl_budget_tick == 0u)
    {
        c->dl_throttled = 1u;
        arkrtos_ready_del(arkrtos_current_task_id - 1);
    }
}

int32 arkrtos_task_dl_set(int32 task_id, uint32 runtime_ns, uint32 deadline_ns,
                          uint32 period_ns)
{
    arkrtos_task_t *p;
    unsigned long long used;
    unsigned long long want;
    uint32 rt;
    uint32 dl;
    uint32 pd;

    if((task_id <= 0) || (task_id > (int32)arkrtos_task_count))
    {
        return ARKRTOS_TASK_ERR_PARAM;
    }
    p = &arkrtos_task_table[task_id - 1];
    if(p->status == ARKRTOS_TASK_INVALID)
    {
        return ARKRTOS_TASK_ERR_PARAM;
    }
    /* 三条硬约束。runtime == 0 不是「不占 CPU」，那是「每周期 0 预算」——
     * 它会永远在第一个周期边界之后被节流，看起来像随机卡死。 */
    if((runtime_ns == 0u) || (period_ns == 0u) ||
       (runtime_ns > deadline_ns) || (deadline_ns > period_ns))
    {
        return ARKRTOS_TASK_ERR_PARAM;
    }

    rt = arkrtos_dl_ns_to_tick(runtime_ns);
    dl = arkrtos_dl_ns_to_tick(deadline_ns);
    pd = arkrtos_dl_ns_to_tick(period_ns);

    /* 准入：Σ(runtime/period) <= 95%（Linux 的默认 RT 带宽）。先把自己旧的
     * 那一份扣掉再判——否则同一任务原地改参数会被自己的旧带宽顶出去。 */
    ARKRTOS_DISABLE_IRQ();
    used = arkrtos_dl_bw_except((p->dl_active != 0u) ? (task_id - 1) : -1);
    want = (((unsigned long long)runtime_ns) * 1000000000ull) / period_ns;
    if((used + want) > 950000000ull)
    {
        ARKRTOS_ENABLE_IRQ();
        return ARKRTOS_TASK_ERR_BUSY;
    }

    p->dl_runtime_ns    = runtime_ns;
    p->dl_deadline_ns   = deadline_ns;
    p->dl_period_ns     = period_ns;
    p->dl_runtime_tick  = rt;
    p->dl_deadline_tick = dl;
    p->dl_period_tick   = pd;
    p->dl_budget_tick   = rt;
    p->dl_abs_tick      = arkrtos_kernel_tick + dl;
    p->dl_throttled     = 0u;
    p->dl_active        = 1u;
    if((p->status == ARKRTOS_TASK_READY) || (p->status == ARKRTOS_TASK_RUNNING))
    {
        arkrtos_ready_add(task_id - 1);          /* 幂等：上次被节流摘掉的挂回来 */
    }
    ARKRTOS_ENABLE_IRQ();
    return 0;
}

void arkrtos_task_dl_clear(int32 task_id)
{
    arkrtos_task_t *p;

    if((task_id <= 0) || (task_id > (int32)arkrtos_task_count))
    {
        return;
    }
    p = &arkrtos_task_table[task_id - 1];
    ARKRTOS_DISABLE_IRQ();
    if(p->dl_active != 0u)
    {
        p->dl_active        = 0u;
        p->dl_runtime_ns    = 0u;
        p->dl_deadline_ns   = 0u;
        p->dl_period_ns     = 0u;
        p->dl_runtime_tick  = 0u;
        p->dl_deadline_tick = 0u;
        p->dl_period_tick   = 0u;
        p->dl_abs_tick      = 0u;
        p->dl_budget_tick   = 0u;
        if(p->dl_throttled != 0u)
        {
            /* 节流中被撤类：必须挂回就绪集，否则它永远醒不过来。 */
            p->dl_throttled = 0u;
            if((p->status == ARKRTOS_TASK_READY) || (p->status == ARKRTOS_TASK_RUNNING))
            {
                arkrtos_ready_add(task_id - 1);
            }
        }
    }
    ARKRTOS_ENABLE_IRQ();
}

int32 arkrtos_task_dl_get(int32 task_id, uint32 *p_runtime_ns,
                          uint32 *p_deadline_ns, uint32 *p_period_ns)
{
    const arkrtos_task_t *p;

    if((task_id <= 0) || (task_id > (int32)arkrtos_task_count))
    {
        return 0;
    }
    p = &arkrtos_task_table[task_id - 1];
    if((p->dl_active == 0u) || (p->status == ARKRTOS_TASK_INVALID))
    {
        return 0;
    }
    if(p_runtime_ns != 0)
    {
        *p_runtime_ns = p->dl_runtime_ns;
    }
    if(p_deadline_ns != 0)
    {
        *p_deadline_ns = p->dl_deadline_ns;
    }
    if(p_period_ns != 0)
    {
        *p_period_ns = p->dl_period_ns;
    }
    return 1;
}
#endif /* ARKRTOS_USE_SCHED_DEADLINE */

#if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
/**
* @brief 对称档的就绪选择：跳过"正在别的核上跑"的任务
* @details 与 arkrtos_ready_top() 是同一条两级位图查找，只多两条判据：
*          1) 同优先级桶要沿环形链表走，找第一个不在别的核上跑的任务；
*            不能只看桶头——桶头很可能正是次核上跑着的那一个（status 仍是
*            RUNNING、仍挂在桶里，时间片轮转依赖这一点）。
*          2) 整个桶都被别的核占了就继续看下一个优先级，而不是返回它。
*
*          位图自愈的两条判据与 arkrtos_ready_top() 完全一致（组有位而组内
*          无位、位有而桶头为空/越界），这里不另立一套。
*/
static int32 arkrtos_sym_pick(void)
{
    /* 本函数**不改任何全局状态**（唯一的例外是真正检测到桶头损坏时的那次
     * 自愈）。"桶里这一拍没有本核能拿的任务"只表示本核要让出这一拍，不表示
     * 那些任务不存在 —— 把全局位图擦掉会让另一个核也选不到它们。
     *
     * 2026-12-07 的实测教训：上一版在"桶里都是别的核的任务"时清掉了
     * arkrtos_ready_map[w] 的位。加入"特权任务钉 CPU0"判据之后，次核每一拍
     * 都会发现"整个桶都不归我"，于是每拍把整张位图擦一遍，CPU0 随即再也选
     * 不到任何任务：整机停在 `[boot] paging on` 之后，连一次切换都没有
     * （串口上一条 [SYMDBG] 都不出）。改用本地副本后，选择过程对全局位图
     * 只读。 */
    uint32 lg   = (uint32)arkrtos_ready_group;
    uint32 lmap[8];
    uint32 j;
    uint32 cpu  = arkrtos_port_cpu_id();

    for(j = 0u; j < 8u; j++)
    {
        lmap[j] = arkrtos_ready_map[j];
    }

    for(;;)
    {
        uint32 w;
        uint32 mapw;
        uint32 b;
        uint8  prio;
        uint8  h;
        uint8  i;
        uint8  guard;

        if(lg == 0u)
        {
            return ARKRTOS_TASK_NONE;
        }

        w = (uint32)arkrtos_lowbit32(lg);
        mapw = lmap[w];

        if(mapw == 0u)
        {
            /* 组有位而组内无位 = 位图损坏，这一处确实要写回全局。 */
            arkrtos_ready_heal(w, 0xFFFFFFFFu, 0u);
            arkrtos_ready_group = (uint8)(arkrtos_ready_group & (uint8)~(1u << w));
            lg &= ~(1u << w);
            continue;
        }

        b = (uint32)arkrtos_lowbit32(mapw);
        prio = (uint8)((w << 5) | b);
        h = arkrtos_ready_head[prio];

        if((h == (uint8)ARKRTOS_TASK_NIL) || ((uint32)h >= (uint32)arkrtos_task_count))
        {
            /* 位有而桶头为空/越界 = 位图损坏，同样写回全局。 */
            arkrtos_ready_heal(w, b, (uint32)h);
            arkrtos_ready_map[w] &= ~(1u << b);
            if(arkrtos_ready_map[w] == 0u)
            {
                arkrtos_ready_group = (uint8)(arkrtos_ready_group & (uint8)~(1u << w));
            }
            lmap[w] &= ~(1u << b);
            if(lmap[w] == 0u)
            {
                lg &= ~(1u << w);
            }
            continue;
        }

        /* 沿本桶的环形链表找第一个"本核现在就能跑"的任务。guard 防的是链表
         * 被写坏成自环以外的形状时死循环：桶内任务数不会超过任务总数。 */
        i = h;
        for(guard = 0u; guard <= (uint8)arkrtos_task_count; guard++)
        {
            /* 三个条件同时成立才能拿：不在别的核上跑、本核被允许跑它、它不是
             * 被钉在 CPU0 的特权任务（见 arkrtos_smp_sym_priv_pinned：特权
             * 任务直接调内核 API，不经过持 BKL 的异常入口）。 */
            if((arkrtos_smp_sym_busy_elsewhere((int32)i) == 0) &&
               (arkrtos_smp_sym_cpu_allowed((int32)i, cpu) != 0))
            {
                return (int32)i;
            }

            i = arkrtos_task_table[i].ready_next;
            if((i == (uint8)ARKRTOS_TASK_NIL) || (i == h))
            {
                break;
            }
        }

        /* 本优先级这一拍没有本核能拿的任务：只在本地摘位，继续下一个优先级。 */
        lmap[w] &= ~(1u << b);
        if(lmap[w] == 0u)
        {
            lg &= ~(1u << w);
        }
    }
}
#else
/* 删除整段：默认档一个字节都不能变，所以连静态函数都不留。 */
#endif

int32 arkrtos_ready_top(void)
{
    uint32 g = (uint32)arkrtos_ready_group;
    uint32 w;
    uint32 b;
    uint32 h;
    uint32 round;

    /* 最多自愈 8 轮（组数上限）：每轮要么返回一个合法任务，要么清掉一个脱钩位。
     * 位图与桶是全空的正常情况走第一次循环的第一行直接返回。 */
    for(round = 0u; round < 8u; round++)
    {
        #if (ARKRTOS_USE_SCHED_DEADLINE == 1)
        /* deadline 类比所有固定优先级任务都高（Linux 同型）：有可跑的
         * deadline 任务就直接选它。节流的、非就绪的已在 dl_top 里跳过。 */
        {
            int32 d = arkrtos_dl_top();

            if(d != ARKRTOS_TASK_NONE)
            {
                return d;
            }
        }
        #endif

        if(g == 0u)
        {
            return ARKRTOS_TASK_NONE;
        }

        w = (uint32)arkrtos_lowbit32(g);                    /* 组号 0..7 */
        if(arkrtos_ready_map[w] == 0u)
        {
            /* 组位有、组内全 0：这一组没有任何优先级，直接清组位 */
            arkrtos_ready_heal(w, 0xFFFFFFFFu, 0u);
            arkrtos_ready_group = (uint8)(g & (uint8)~(1u << w));
            g = (uint32)arkrtos_ready_group;
            continue;
        }

        b = (uint32)arkrtos_lowbit32(arkrtos_ready_map[w]);   /* 组内位号 0..31 */
        h = (uint32)arkrtos_ready_head[(uint8)((w << 5) | b)];
        if((h == (uint32)ARKRTOS_TASK_NIL) || (h >= (uint32)arkrtos_task_count))
        {
            /* 位有、桶头为空或桶头越界：这个优先级没有可运行任务，清位 */
            arkrtos_ready_heal(w, b, h);
            arkrtos_ready_map[w] &= ~(1u << b);
            if(arkrtos_ready_map[w] == 0u)
            {
                arkrtos_ready_group = (uint8)(arkrtos_ready_group & (uint8)~(1u << w));
            }
            g = (uint32)arkrtos_ready_group;
            continue;
        }
        return (int32)h;
    }

    return ARKRTOS_TASK_NONE;
}

#if (ARKRTOS_USE_LINUX_SCHED == 1)
/* sched_yield(124)。运行中的任务本来就连在自己的就绪桶里（tick 的时间片
 * 轮转也依赖这一点），所以这里不需要先摘再挂，rotate 直接把它挪到队尾。
 * 桶里只有自己时 rotate 是空操作，随后的切换回到自己，与 Linux「让出但
 * 没人要跑就继续跑」一致。调度器锁定期间 SWITCH_TASK 只是挂起请求，
 * 解锁点会补偿，不需要在这里另做判断。 */
void arkrtos_task_yield_internal(void)
{
    if(arkrtos_current_task_id <= 0)
    {
        return;
    }
    arkrtos_ready_rotate(arkrtos_current_task_id - 1);
    ARKRTOS_SWITCH_TASK();
}
#endif

void arkrtos_ready_add(int32 idx)
{
    if((idx < 0) || (idx >= arkrtos_task_count))
    {
        return;
    }
    if(arkrtos_task_table[idx].ready_next != ARKRTOS_TASK_NIL)
    {
        return;                                 /* 已在就绪链上，幂等 */
    }
    arkrtos_ready_link(idx, arkrtos_task_table[idx].priority);
    arkrtos_delay_disarm(idx);                    /* 已可运行就不再需要到期唤醒 */
}

void arkrtos_ready_del(int32 idx)
{
    if((idx < 0) || (idx >= arkrtos_task_count))
    {
        return;
    }
    arkrtos_ready_unlink(idx, arkrtos_task_table[idx].priority);
}

void arkrtos_ready_reprio(int32 idx, uint8 old_prio)
{
    if((idx < 0) || (idx >= arkrtos_task_count))
    {
        return;
    }
    if(arkrtos_task_table[idx].ready_next == ARKRTOS_TASK_NIL)
    {
        return;                                 /* 不在就绪集：改 priority 即可 */
    }
    arkrtos_ready_unlink(idx, old_prio);
    arkrtos_ready_link(idx, arkrtos_task_table[idx].priority);
}

void arkrtos_ready_rotate(int32 idx)
{
    uint8 prio;

    if((idx < 0) || (idx >= arkrtos_task_count))
    {
        return;
    }
    if(arkrtos_task_table[idx].ready_next == ARKRTOS_TASK_NIL)
    {
        return;
    }

    prio = arkrtos_task_table[idx].priority;
    if((arkrtos_ready_head[prio] == (uint8)idx) &&
       (arkrtos_task_table[idx].ready_next == (uint8)idx))
    {
        return;                                 /* 桶里只有它自己，无需搬动 */
    }
    arkrtos_ready_unlink(idx, prio);
    arkrtos_ready_link(idx, prio);                /* 追加到桶尾，下一拍让位 */
}

uint32 arkrtos_sched_ready_count(void)
{
    return arkrtos_ready_total;
}

/* 诊断用：该任务当前是否挂在就绪链上（与 sched_check 的判据一致） */
uint8 arkrtos_ready_contains(int32 task_idx)
{
    if((task_idx < 0) || (task_idx >= arkrtos_task_count))
    {
        return 0u;
    }
    return (arkrtos_task_table[task_idx].ready_next != ARKRTOS_TASK_NIL) ? 1u : 0u;
}

/* ------------------------------------------------------------
 * 延时链：按绝对到期节拍升序
 * ------------------------------------------------------------ */

static void arkrtos_delay_link(int32 idx)
{
    arkrtos_task_t *p = &arkrtos_task_table[idx];
    uint8 i  = (uint8)idx;
    uint8 cur = arkrtos_delay_head;
    uint8 prev = ARKRTOS_TASK_NIL;
    uint32 t = p->delay_tick;
    /* Order by the signed distance, the same way arkrtos_delay_tick()
     * expires: a deadline armed shortly before the 32-bit tick wraps is
     * numerically small yet still the farthest away, and unsigned
     * ordering would park it at the head and block every other sleeper
     * until its own deadline. */

    while((cur != ARKRTOS_TASK_NIL) && ((int32)(arkrtos_task_table[cur].delay_tick - t) <= 0))
    {
        prev = cur;
        cur = arkrtos_task_table[cur].delay_next;
    }

    if(prev == ARKRTOS_TASK_NIL)
    {
        p->delay_next = arkrtos_delay_head;
        p->delay_prev = ARKRTOS_TASK_NIL;
        if(arkrtos_delay_head != ARKRTOS_TASK_NIL)
        {
            arkrtos_task_table[arkrtos_delay_head].delay_prev = i;
        }
        arkrtos_delay_head = i;
    }
    else
    {
        p->delay_prev = prev;
        p->delay_next = cur;
        arkrtos_task_table[prev].delay_next = i;
        if(cur != ARKRTOS_TASK_NIL)
        {
            arkrtos_task_table[cur].delay_prev = i;
        }
    }

    p->delay_queued = 1u;
}

static void arkrtos_delay_unlink(int32 idx)
{
    arkrtos_task_t *p;
    uint8 n;
    uint8 v;

    if((idx < 0) || (idx >= arkrtos_task_count))
    {
        return;
    }

    p = &arkrtos_task_table[idx];
    if(p->delay_queued == 0u)
    {
        return;
    }

    n = p->delay_next;
    v = p->delay_prev;

    if(v == ARKRTOS_TASK_NIL)
    {
        arkrtos_delay_head = n;                   /* 它是表头 */
    }
    else
    {
        arkrtos_task_table[v].delay_next = n;
    }
    if(n != ARKRTOS_TASK_NIL)
    {
        arkrtos_task_table[n].delay_prev = v;
    }

    p->delay_next = ARKRTOS_TASK_NIL;
    p->delay_prev = ARKRTOS_TASK_NIL;
    p->delay_queued = 0u;
}

void arkrtos_delay_arm(int32 idx, uint32 ticks)
{
    if((idx < 0) || (idx >= arkrtos_task_count))
    {
        return;
    }
    arkrtos_delay_unlink(idx);                    /* 幂等：先摘掉可能残留的旧节点 */
    arkrtos_task_table[idx].delay_tick = arkrtos_kernel_tick + ticks;
    arkrtos_delay_link(idx);
}

void arkrtos_delay_disarm(int32 idx)
{
    arkrtos_delay_unlink(idx);
}

/* 每拍调用：只处理链头已经到期的节点，没到期就立刻返回。
 * 提前被 post/unlock 唤醒的任务其节点可能还挂在链上（唤醒路径不必逐个摘链），
 * 这类「僵尸节点」到期时发现状态已不是 WAIT 就直接丢弃，结果仍然正确。 */
void arkrtos_delay_tick(void)
{
    while(arkrtos_delay_head != ARKRTOS_TASK_NIL)
    {
        int32 idx = (int32)arkrtos_delay_head;
        arkrtos_task_t *p = &arkrtos_task_table[idx];

        if((int32)(arkrtos_kernel_tick - p->delay_tick) < 0)
        {
            break;                              /* 有符号比较，抗节拍回绕 */
        }

        arkrtos_delay_unlink(idx);

        if(p->status != ARKRTOS_TASK_WAIT)
        {
            continue;                           /* 已被提前唤醒的僵尸节点 */
        }

        p->wake_reason = 1;                     /* 1 = 超时唤醒 */
        if(p->wait_time > 0)
        {
            p->wait_time = 0;
        }
        else
        {
            /* 周期等待到期：把下一次的间隔复位成配置周期。
             *
             * 这里曾经写的是 period_time += period（"补回一个周期"）。那在
             * 语义上等于把间隔逐次累加：第一次 250 ms、第二次 500 ms、第三次
             * 750 ms …… 因为 arkrtos_task_wait_period_internal() 是拿
             * period_time 当"从现在起再睡多久"来 arm 的。实测周期任务在
             * QEMU/LA64 上就是这样一步步慢下去的（[net] 演示的三次发送落在
             * 0.03 s / 0.79 s / 2.54 s，间隔 760 ms、1751 ms），而任何靠周期
             * 节拍推进的服务（lwIP 服务任务、socket 服务）都会跟着漂。 */
            p->period_time = p->period;
        }
        p->status = ARKRTOS_TASK_READY;
        arkrtos_ready_add(idx);
    }
}

#if (ARKRTOS_USE_TICKLESS == 1)
/* tickless idle 用：延时链里最近一次超时还有几拍。
 * 链按 delay_tick 有序，所以只看链头。已经到期（<=0，通常是僵尸节点，
 * 下一个 tick 就会清掉）按 1 拍报，让调用方不要试图跳过它。 */
uint32 arkrtos_task_next_delay_ticks(void)
{
    int32 dist;

    if(arkrtos_delay_head == ARKRTOS_TASK_NIL)
    {
        return ARKRTOS_TICKLESS_NO_EVENT;
    }
    dist = (int32)(arkrtos_task_table[arkrtos_delay_head].delay_tick - arkrtos_kernel_tick);
    if(dist <= 0)
    {
        return 1u;
    }
    return (uint32)dist;
}
#endif

void arkrtos_ready_reset(void)
{
    int32 i;
    int32 j;

    for(i = 0; i < (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        arkrtos_task_table[i].ready_next   = ARKRTOS_TASK_NIL;
        arkrtos_task_table[i].ready_prev   = ARKRTOS_TASK_NIL;
        arkrtos_task_table[i].delay_next   = ARKRTOS_TASK_NIL;
        arkrtos_task_table[i].delay_prev   = ARKRTOS_TASK_NIL;
        arkrtos_task_table[i].delay_queued = 0u;
        arkrtos_task_table[i].delay_tick   = 0u;
        arkrtos_task_table[i].slice_tick   = (int32)ARKRTOS_TIME_SLICE_TICKS;
    }
    for(j = 0; j < 256; j++)
    {
        arkrtos_ready_head[j] = ARKRTOS_TASK_NIL;
    }
    for(j = 0; j < 8; j++)
    {
        arkrtos_ready_map[j] = 0u;
    }
    arkrtos_ready_group = 0u;
    arkrtos_ready_total = 0u;
    arkrtos_recover_cnt = 0u;
    arkrtos_delay_head  = ARKRTOS_TASK_NIL;
}

/* 从任务表的 status 重新派生整个就绪集（位图 + 每优先级链表）。
 *
 * 为什么需要它：status 是唯一真相，位图/链表只是它的索引。索引一旦与真相
 * 脱钩，调度器不会报错也不会崩，只会「静默地把某个 READY 任务永远排在门外」。
 * 手工填 TCB 的旧式注册（只写 status、不挂链）就是这种脱钩。
 * 首次调度前重建一次，把这类历史写法也纳入调度；O(N) 且只发生一次。
 * 重建前先清空所有桶与 TCB 链字段，因此不会产生重复节点。 */
void arkrtos_ready_rebuild(void)
{
    int32 i;
    int32 j;

    for(j = 0; j < 256; j++)
    {
        arkrtos_ready_head[j] = ARKRTOS_TASK_NIL;
    }
    for(j = 0; j < 8; j++)
    {
        arkrtos_ready_map[j] = 0u;
    }
    arkrtos_ready_group = 0u;
    arkrtos_ready_total = 0u;

    for(i = 0; i < (int32)ARKRTOS_TASK_MAX_NUM; i++)
    {
        arkrtos_task_table[i].ready_next = ARKRTOS_TASK_NIL;
        arkrtos_task_table[i].ready_prev = ARKRTOS_TASK_NIL;
    }

    for(i = 0; i < arkrtos_task_count; i++)
    {
        #if (ARKRTOS_USE_SMP_SCHED == 1)
        /* 迁到次核的任务 status 仍是 READY（语义是"可运行"），但它跑在
         * 次核的队列上。把它挂进 CPU0 的就绪链等于让两个核都去动它的帧。 */
        if(arkrtos_smp_sched_owned_by_other(i) != 0u)
        {
            continue;
        }
        #endif
        if((arkrtos_task_table[i].status == ARKRTOS_TASK_READY) ||
           (arkrtos_task_table[i].status == ARKRTOS_TASK_RUNNING))
        {
            arkrtos_ready_link(i, arkrtos_task_table[i].priority);
        }
    }
}

/* 逐任务对照：就绪链标记（on）与任务状态（should）是否一致、
 * 声称在延时链上的任务能不能在链头找到，并顺带数出就绪任务数。
 * 次核上的任务不在 CPU0 就绪链上，这是设计而不是不一致，必须跳过。 */
static int32 sc_task_list(uint32 *p_cnt)
{
    int32 bad = 0;
    uint32 cnt = 0u;
    int32 idx;

    for(idx = 0; idx < arkrtos_task_count; idx++)
    {
        arkrtos_task_t *p = &arkrtos_task_table[idx];
        uint8 on = (p->ready_next != ARKRTOS_TASK_NIL) ? 1u : 0u;
        uint8 should = ((p->status == ARKRTOS_TASK_READY) ||
                        (p->status == ARKRTOS_TASK_RUNNING)) ? 1u : 0u;

        #if (ARKRTOS_USE_SMP_SCHED == 1)
        /* 次核上的任务不在 CPU0 就绪链上，这是设计而不是不一致：
         * 不跳过的话，只要迁出一个任务，schedcheck 就必然报 bad。 */
        if(arkrtos_smp_sched_owned_by_other(idx) != 0u)
        {
            continue;
        }
        #endif

        if(on != should)
        {
            bad++;
        }
        if(on)
        {
            cnt++;
        }
        if((p->delay_queued != 0u) && (p->delay_prev == ARKRTOS_TASK_NIL) &&
           (arkrtos_delay_head != (uint8)idx))
        {
            bad++;                              /* 声称在延时链上却找不到它 */
        }
    }

    *p_cnt = cnt;
    return bad;
}

/* 字位图 / 组位图 / 桶头三方对照：三处任意一处说有、另一处说没有就是不一致。 */
static int32 sc_bitmap(void)
{
    int32 bad = 0;
    int32 idx;

    for(idx = 0; idx < 8; idx++)
    {
        uint32 m = arkrtos_ready_map[idx];
        uint32 k;

        if((m != 0u) && ((arkrtos_ready_group & (uint8)(1u << idx)) == 0u))
        {
            bad++;                              /* 字位图非空但组位图没标 */
        }
        if((m == 0u) && ((arkrtos_ready_group & (uint8)(1u << idx)) != 0u))
        {
            bad++;                              /* 组位图说有，字位图却是空的 */
        }

        for(k = 0u; k < 32u; k++)
        {
            if((m & (1u << k)) != 0u)
            {
                uint8 pr = (uint8)((idx << 5) | (int32)k);

                if(arkrtos_ready_head[pr] == ARKRTOS_TASK_NIL)
                {
                    bad++;                      /* 位图说有，桶却是空的 */
                }
                else if(arkrtos_task_table[arkrtos_ready_head[pr]].priority != pr)
                {
                    bad++;                      /* 桶里的任务优先级对不上 */
                }
            }
        }
    }

    return bad;
}

/* 全表线性扫描选最优任务：优先级号小者胜，同优先级按 touch_tick 早者胜。
 * 只对 CPU0 的任务表子集生效（次核任务的优先级不参与本核决策）。
 * 返回任务号，没有任何就绪任务返回 -1。 */
static int32 sc_scan_best(void)
{
    int32 idx;
    int32 scan = -1;
    uint8 bp = 255u;
    uint32 bt = 0xFFFFFFFFu;

    #if (ARKRTOS_USE_SCHED_DEADLINE == 1)
    /* 自检必须和真实选择用同一条规则：deadline 类优先、节流的排除，
     * 否则 schedcheck 会把「正确的 EDF 选择」报成不一致。 */
    {
        int32 d = arkrtos_dl_top();

        if(d != ARKRTOS_TASK_NONE)
        {
            return d;
        }
    }
    #endif

    for(idx = 0; idx < arkrtos_task_count; idx++)
    {
        arkrtos_task_t *p = &arkrtos_task_table[idx];

        #if (ARKRTOS_USE_SMP_SCHED == 1)
        /* 线性优选只对 CPU0 的任务表子集：次核任务的优先级不参与本核决策。 */
        if(arkrtos_smp_sched_owned_by_other(idx) != 0u)
        {
            continue;
        }
        #endif
        if((p->status == ARKRTOS_TASK_READY) || (p->status == ARKRTOS_TASK_RUNNING))
        {
            if(p->priority < bp)
            {
                bp = p->priority;
                bt = p->touch_tick;
                scan = idx;
            }
            else if(p->priority == bp)
            {
                if(p->touch_tick < bt)
                {
                    bt = p->touch_tick;
                    scan = idx;
                }
            }
        }
    }

    return scan;
}

/* 一致性自检：把「位图/链表」与「任务表真实状态」对照一遍，
 * 再和一次全表扫描选出的最优任务比对。返回不一致的条目数，0 = 一致。
 * 供 shell 的 schedcheck 命令调用；正常运行时不需要它。 */
int32 arkrtos_sched_check(void)
{
    int32 bad;
    uint32 cnt = 0u;
    int32 scan;
    int32 top;

    bad = sc_task_list(&cnt);
    bad += sc_bitmap();

    if(cnt != arkrtos_ready_total)
    {
        bad++;
    }

    /* 位图/桶自洽之后，再把「全表扫描选出的最优」与「位图选出的最优」比一次：
     * 只有两者都非空且优先级不同才算真不一致（一侧为空已在上面两边判过）。 */
    scan = sc_scan_best();
    top = arkrtos_ready_top();
    if(((scan < 0) && (top >= 0)) || ((scan >= 0) && (top < 0)))
    {
        bad++;
    }
    else if((scan >= 0) && (arkrtos_task_table[scan].priority != arkrtos_task_table[top].priority))
    {
        bad++;                                  /* 选出的优先级不同：真不一致 */
    }

    return bad;
}

/* 首次调度前重建就绪集的一次性标记 */
static uint8 arkrtos_ready_built = 0u;

/* 调度决策快照：每次 sched_next 记一条（结果 / 组位 / map[0] / map[6] /
 * 就绪总数 / 当时的当前任务号）。只写不读，正常路径上就是六条 store。 */
volatile uint32 arkrtos_sched_probe[6u * 16u];
volatile uint32 arkrtos_sched_probe_pos = 0u;

int32 arkrtos_sched_next(void)
{
    if(arkrtos_ready_built == 0u)
    {
        /* 到这里为止所有任务都已注册完毕（首次调度必然发生在启动之后），
         * 把就绪集按 status 重新派生一次，兜住「手工填 TCB 不挂链」这类写法。 */
        arkrtos_ready_rebuild();
        arkrtos_ready_built = 1u;
    }

    if(arkrtos_recover_cnt != 0u)
    {
        /* 只有确实存在待恢复任务时才需要扫表收尾 */
        arkrtos_task_recover_pending();
    }

    /* O(1)：位图取最高优先级，再取该优先级就绪桶的队首。
     * 每次决策留一条快照（16 条环形），崩溃转储/reprobe 时能看到
     * 「做出这个决定时位图长什么样」——这是唯一能证明索引与 status
     * 到底有没有脱钩的证据，比事后猜寄存器可靠。 */
    {
    #if (ARKRTOS_USE_SMP_SYMMETRIC == 1)
        /* 对称档：任一核都可能已经拿走了桶头那个任务，选择时必须跳过
         * "正在别的核上跑"的（见 arkrtos_sym_pick）。默认档仍是 O(1)
         * 取桶头，一个字节都不变。 */
        int32 r = arkrtos_sym_pick();
    #else
        int32 r = arkrtos_ready_top();
    #endif
        uint32 i = (arkrtos_sched_probe_pos & 15u) * 6u;

        arkrtos_sched_probe[i + 0u] = (uint32)r;
        arkrtos_sched_probe[i + 1u] = (uint32)arkrtos_ready_group;
        arkrtos_sched_probe[i + 2u] = arkrtos_ready_map[0];
        arkrtos_sched_probe[i + 3u] = arkrtos_ready_map[6];
        arkrtos_sched_probe[i + 4u] = arkrtos_ready_total;
        arkrtos_sched_probe[i + 5u] = (uint32)arkrtos_current_task_id;
        arkrtos_sched_probe_pos++;
        return r;
    }
}


/* 每个节拍只处理延时链上已经到期的任务，不再全表扫倒计时；
 * 选择本身由 arkrtos_ready_top() 常数时间完成，也不再需要优先级缓存。 */
static void arkrtos_sched_tick_sweep(void)
{
    arkrtos_delay_tick();
}

arkrtos_task_t *arkrtos_task_get_current(void)
{
    /* 只读一个整数下标，读操作本身就是原子的，这里不需要也不能关中断：
     * 信号量/互斥锁/消息队列都是在各自的临界区内调用本函数，
     * 若在此处 ARKRTOS_ENABLE_IRQ()，会打开调用方的临界区，
     * 使“已挂进等待队列、但还没置 WAIT”的窗口暴露给 ISR 里的 post/unlock，
     * 唤醒被投给一个还没睡下的任务并消耗掉（丢唤醒）。 */
    if(arkrtos_current_task_id > 0)
    {
        return &arkrtos_task_table[arkrtos_current_task_id - 1];
    }
    return 0;
}

#if (ARKRTOS_USE_SCHED_LOCK == 1)
/**
* @brief 检查调度器锁是否被持有（阻塞类接口的编程错误防护）
* @return 1=已锁定（调用方应忽略本次阻塞请求），0=未锁定
* @details 在调度器锁定期间调用阻塞接口会破坏任务状态一致性，
*          此处忽略请求并记录一条故障记录，便于定位问题代码。
*/
static int32 arkrtos_sched_lock_blocks(void)
{
    if(arkrtos_sched_lock_nest != 0u)
    {
        #if (ARKRTOS_USE_FAULT_RECOVER == 1)
        arkrtos_fault_record(ARKRTOS_FAULT_SCHEDLOCK, arkrtos_current_task_id);
        #endif
        return 1;
    }
    return 0;
}
#endif


void arkrtos_task_wait_internal(uint32 ms)
{
    arkrtos_task_t *p_tsk;
    ARKRTOS_DISABLE_IRQ();
    #if (ARKRTOS_USE_SCHED_LOCK == 1)
    if(arkrtos_sched_lock_blocks())       /* 锁定期间禁止阻塞 */
    {
        ARKRTOS_ENABLE_IRQ();
        return;
    }
    #endif

    if(arkrtos_current_task_id > 0)
    {
        p_tsk = &arkrtos_task_table[arkrtos_current_task_id - 1];
        p_tsk->wait_time = (int32)ARKRTOS_MS_TO_TICK(ms);
        arkrtos_ready_del(arkrtos_current_task_id - 1);
        arkrtos_delay_arm(arkrtos_current_task_id - 1, (uint32)p_tsk->wait_time);
        p_tsk->status = ARKRTOS_TASK_WAIT;
        arkrtos_trace_wait((uint8)(arkrtos_current_task_id - 1));
        ARKRTOS_SWITCH_TASK();
    }
    ARKRTOS_ENABLE_IRQ();
}

void arkrtos_task_wait_period_internal(void)
{
    arkrtos_task_t *p_tsk;
    ARKRTOS_DISABLE_IRQ();
    #if (ARKRTOS_USE_SCHED_LOCK == 1)
    if(arkrtos_sched_lock_blocks())       /* 锁定期间禁止阻塞 */
    {
        ARKRTOS_ENABLE_IRQ();
        return;
    }
    #endif

    if(arkrtos_current_task_id > 0)
    {
        p_tsk = &arkrtos_task_table[arkrtos_current_task_id - 1];
        if(p_tsk->period_time <= 0)
        {
            p_tsk->period_time = p_tsk->period;
        }
        arkrtos_ready_del(arkrtos_current_task_id - 1);
        arkrtos_delay_arm(arkrtos_current_task_id - 1, (uint32)p_tsk->period_time);
        p_tsk->status = ARKRTOS_TASK_WAIT;
        arkrtos_trace_wait((uint8)(arkrtos_current_task_id - 1));
        ARKRTOS_SWITCH_TASK();
    }
    ARKRTOS_ENABLE_IRQ();
}

void arkrtos_task_block_internal(void)
{
    arkrtos_task_t *p_tsk;
    ARKRTOS_DISABLE_IRQ();
    #if (ARKRTOS_USE_SCHED_LOCK == 1)
    if(arkrtos_sched_lock_blocks())       /* 锁定期间禁止阻塞 */
    {
        ARKRTOS_ENABLE_IRQ();
        return;
    }
    #endif

    if(arkrtos_current_task_id > 0)
    {
        p_tsk = &arkrtos_task_table[arkrtos_current_task_id - 1];
        p_tsk->wait_time = -1;          /* 无限阻塞，仅能被 post/unlock 唤醒 */
        arkrtos_ready_del(arkrtos_current_task_id - 1);
        arkrtos_trace_wait((uint8)(arkrtos_current_task_id - 1));
        p_tsk->status = ARKRTOS_TASK_WAIT;
        ARKRTOS_SWITCH_TASK();
    }
    ARKRTOS_ENABLE_IRQ();
}

/* 在调用方已持有的临界区内完成“置等待状态 + 切走”，返回时中断仍关。
 * 关键点：等待队列的登记（调用方在关中断下完成）与本函数的置 WAIT/切走之间
 * 不允许出现中断打开的瞬间，否则 ISR 里的 post/unlock/mq_put 会把唤醒投递给
 * 一个还没睡下的任务，唤醒随即被吞掉（任务会一直阻塞到超时）。
 * @return 0=被显式唤醒，1=超时，-1=未进入阻塞（内核上下文或调度器已锁定） */
volatile uint8 arkrtos_dbg_wake_last[ARKRTOS_TASK_MAX_NUM];
volatile uint8 arkrtos_dbg_wake_hits[ARKRTOS_TASK_MAX_NUM];

int32 arkrtos_task_block_in_critical(uint32 timeout_ms)
{
    arkrtos_task_t *p_tsk;
    int32 reason;
    uint16 tr_obj13;

    /* Consume the object registration first: the caller declared it right
     * before this call, and it must not survive into the next block - not
     * even on the early returns below. */
    tr_obj13 = arkrtos_trace_take_wait_obj();

    /* 调用约定：进入时中断已关 */
    if(arkrtos_current_task_id <= 0)
    {
        return ARKRTOS_TASK_ERR_CONTEXT;                      /* 内核上下文不允许阻塞 */
    }

    #if (ARKRTOS_USE_SCHED_LOCK == 1)
    if(arkrtos_sched_lock_blocks())
    {
        return ARKRTOS_TASK_ERR_CONTEXT;                      /* 调度器锁定期间禁止阻塞 */
    }
    #endif

    p_tsk = &arkrtos_task_table[arkrtos_current_task_id - 1];
    p_tsk->wake_reason = 0;
    /* 参数类型是 uint32，调用方用 (uint32)(-1) 表示无限等待；
     * 必须先转成有符号再判断，否则负值会被当成 0xFFFFFFFF 毫秒，
     * MS_TO_TICK 溢出成一个不可控的巨大节拍数。 */
    p_tsk->wait_time   = ((int32)timeout_ms > 0) ? (int32)ARKRTOS_MS_TO_TICK((uint32)timeout_ms) : -1;
    arkrtos_ready_del(arkrtos_current_task_id - 1);
    if(p_tsk->wait_time > 0)
    {
        arkrtos_delay_arm(arkrtos_current_task_id - 1, (uint32)p_tsk->wait_time);
    }
    p_tsk->status      = ARKRTOS_TASK_WAIT;
    arkrtos_trace_wait((uint8)(arkrtos_current_task_id - 1));
    if(tr_obj13 != 0u)
    {
        /* The object wait travels as a sync record: object identity has a
         * field of its own there, so it cannot be mistaken for a task slot. */
        mdk_trace_arkrtos_obj_wait((uint16)(tr_obj13 & 0x3FFu), (uint8)(tr_obj13 >> 10));
    }

    ARKRTOS_SWITCH_TASK();                /* 只是置 PendSV pending，此刻中断还关着 */
    ARKRTOS_ENABLE_IRQ();                 /* 开中断：PendSV 切走与 ISR 唤醒才有机会发生 */
    ARKRTOS_DISABLE_IRQ();                /* 回到本函数与调用方共同的临界区 */

    reason = p_tsk->wake_reason;
    if((tr_obj13 != 0u) && ((reason & ARKRTOS_WAKE_HANDOFF) == 0))
    {
        /* No handoff token means nothing signalled on this task's behalf
         * (timeout / object deleted / a wake nobody asked for): close the
         * wait with a timeout so the host never sees an orphan wait. */
        mdk_trace_arkrtos_obj_timeout((uint16)(tr_obj13 & 0x3FFu), (uint8)(tr_obj13 >> 10));
    }
    /* Read side of the token handoff.  The producer side (arkrtos_sync.c)
     * is already provable through the object ledger; this is the only
     * way to prove the reason bit survived the window between "woken"
     * and "the woken task runs again".  One row per task, no locking:
     * a torn read can only under-report, never invent a bit. */
    {
        extern volatile uint8 arkrtos_dbg_wake_last[ARKRTOS_TASK_MAX_NUM];
        extern volatile uint8 arkrtos_dbg_wake_hits[ARKRTOS_TASK_MAX_NUM];

        if((arkrtos_current_task_id > 0) &&
           (arkrtos_current_task_id <= ARKRTOS_TASK_MAX_NUM))
        {
            arkrtos_dbg_wake_hits[(uint8)(arkrtos_current_task_id - 1)]++;
            arkrtos_dbg_wake_last[(uint8)(arkrtos_current_task_id - 1)] =
                (uint8)((uint32)reason & 0x7Fu);
        }
    }
    return reason;
}

/* 唤醒一个 WAIT 态任务（跨任务可用）。与 sync 对象的唤醒三件套同形，
 * 但收在一处：wake_reason 打令牌交接位、status 置 READY、挂回就绪链。
 * 只认 WAIT：迟到的唤醒（目标已经自己超时醒来、或已被收尸置 INVALID）
 * 一律返回 -1，什么都不改。 */
int32 arkrtos_task_wakeup_internal(int32 task_id)
{
    arkrtos_task_t *p_tsk;
    uint32 state;

    if((task_id <= 0) || (task_id > (int32)arkrtos_task_count))
    {
        return -1;
    }
    state = ARKRTOS_ENTER_CRITICAL();
    p_tsk = &arkrtos_task_table[task_id - 1];
    if(p_tsk->status != ARKRTOS_TASK_WAIT)
    {
        ARKRTOS_EXIT_CRITICAL(state);
        return -1;
    }
    p_tsk->wake_reason = ARKRTOS_WAKE_HANDOFF;
    p_tsk->wait_time   = 0;
    p_tsk->status      = ARKRTOS_TASK_READY;
    arkrtos_ready_add(task_id - 1);          /* 幂等；顺带摘掉延时链 */
    ARKRTOS_EXIT_CRITICAL(state);
    return 0;
}

#if (ARKRTOS_USE_ELF == 1)
/* T139：Shell exec 30 s 窗口看门狗（声明见 arkrtos_task.h）。
 * 30 s 判定原本在 shell_exec_file() 的等待循环里，ELF 任务（优先级 12）
 * 抢占 shell（14）期间 shell 跑不到那一行，判定永远不触发（T138 D5）。
 * 搬到这里后：到点判定在节拍体里完成、不依赖 shell 被调度；到点把 shell
 * 的有效优先级临时提到 target_prio - 1（12 -> 11）并在它 WAIT 时按
 * ARKRTOS_WAKE_HANDOFF 唤醒；目标任务 INVALID 后下一拍自动恢复。
 * 只改 priority、不动 base_priority；单槽。 */
typedef struct
{
    uint8  active;
    uint8  fired;
    uint8  target_prio;
    uint8  saved_prio;
    int32  shell_id;
    int32  target_id;
    uint32 deadline_ms;
} arkrtos_exec_watch_t;

static arkrtos_exec_watch_t s_exec_watch;

static void arkrtos_exec_watch_clear(void)
{
    s_exec_watch.active      = 0u;
    s_exec_watch.fired       = 0u;
    s_exec_watch.target_prio = 0u;
    s_exec_watch.saved_prio  = 0u;
    s_exec_watch.shell_id    = 0;
    s_exec_watch.target_id   = 0;
    s_exec_watch.deadline_ms = 0u;
}

static void arkrtos_exec_watch_restore(void)
{
    arkrtos_task_t *p_shell;
    uint8 old_prio;

    if(s_exec_watch.fired == 0u)
    {
        return;
    }
    s_exec_watch.fired = 0u;
    if((s_exec_watch.shell_id <= 0) ||
       (s_exec_watch.shell_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        return;
    }
    p_shell = &arkrtos_task_table[s_exec_watch.shell_id - 1];
    if(p_shell->status == ARKRTOS_TASK_INVALID)
    {
        return;
    }
    old_prio = p_shell->priority;
    if(old_prio != s_exec_watch.saved_prio)
    {
        p_shell->priority = s_exec_watch.saved_prio;
        arkrtos_ready_reprio(s_exec_watch.shell_id - 1, old_prio);
    }
}

void arkrtos_task_exec_watch_arm(uint8 target_prio, uint32 timeout_ms)
{
    uint32 state = ARKRTOS_ENTER_CRITICAL();
    int32 shell_id = arkrtos_current_task_id;

    if(s_exec_watch.active != 0u)
    {
        arkrtos_exec_watch_restore();
        arkrtos_exec_watch_clear();
    }
    if((shell_id > 0) && (shell_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        s_exec_watch.active      = 1u;
        s_exec_watch.fired       = 0u;
        s_exec_watch.target_prio = target_prio;
        s_exec_watch.saved_prio  = 0u;
        s_exec_watch.shell_id    = shell_id;
        s_exec_watch.target_id   = 0;
        s_exec_watch.deadline_ms = arkrtos_kernel_get_time() + timeout_ms;
    }
    ARKRTOS_EXIT_CRITICAL(state);
}

void arkrtos_task_exec_watch_bind(int32 target_id)
{
    uint32 state = ARKRTOS_ENTER_CRITICAL();

    if((s_exec_watch.active != 0u) &&
       (target_id > 0) && (target_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        s_exec_watch.target_id = target_id;
    }
    ARKRTOS_EXIT_CRITICAL(state);
}

void arkrtos_task_exec_watch_disarm(void)
{
    uint32 state = ARKRTOS_ENTER_CRITICAL();

    if(s_exec_watch.active != 0u)
    {
        arkrtos_exec_watch_restore();
        arkrtos_exec_watch_clear();
    }
    ARKRTOS_EXIT_CRITICAL(state);
}

static void arkrtos_exec_watch_tick(void)
{
    arkrtos_task_t *p_shell;
    arkrtos_task_t *p_target;
    uint32 now;
    uint8 old_prio;
    uint8 boost;

    if(s_exec_watch.active == 0u)
    {
        return;
    }
    if((s_exec_watch.shell_id <= 0) ||
       (s_exec_watch.shell_id > (int32)ARKRTOS_TASK_MAX_NUM))
    {
        arkrtos_exec_watch_clear();
        return;
    }
    p_shell = &arkrtos_task_table[s_exec_watch.shell_id - 1];
    if(p_shell->status == ARKRTOS_TASK_INVALID)
    {
        arkrtos_exec_watch_clear();
        return;
    }
    if((s_exec_watch.target_id > 0) &&
       (s_exec_watch.target_id <= (int32)ARKRTOS_TASK_MAX_NUM))
    {
        p_target = &arkrtos_task_table[s_exec_watch.target_id - 1];
        if(p_target->status == ARKRTOS_TASK_INVALID)
        {
            arkrtos_exec_watch_restore();
            arkrtos_exec_watch_clear();
            return;
        }
    }
    if(s_exec_watch.fired != 0u)
    {
        return;
    }
    now = arkrtos_kernel_get_time();
    if((int32)(now - s_exec_watch.deadline_ms) < 0)
    {
        return;
    }
    old_prio = p_shell->priority;
    s_exec_watch.saved_prio = old_prio;
    boost = (s_exec_watch.target_prio > 0u) ?
            (uint8)(s_exec_watch.target_prio - 1u) : 0u;
    if(boost < old_prio)
    {
        p_shell->priority = boost;
        arkrtos_ready_reprio(s_exec_watch.shell_id - 1, old_prio);
    }
    if(p_shell->status == ARKRTOS_TASK_WAIT)
    {
        p_shell->wake_reason = ARKRTOS_WAKE_HANDOFF;
        p_shell->wait_time   = 0;
        p_shell->status      = ARKRTOS_TASK_READY;
        arkrtos_ready_add(s_exec_watch.shell_id - 1);
    }
    s_exec_watch.fired = 1u;
}
#endif

void arkrtos_task_delay_internal(uint32 us)
{
    arkrtos_port_delay_us(us);
}

/* 任务下线收尸：清理该任务在同步对象/消息队列中的等待登记与锁持有关系。
 * 自带保存-恢复语义的临界区，因此可以在已有临界区内调用。 */
static void arkrtos_task_release_resources_core(int32 task_id, int32 handover)
{
    uint32 state;

    /* Only consumed when the hardware-safe module is built in. */
    (void)handover;

    if(task_id <= 0 || task_id > arkrtos_task_count)
    {
        return;
    }

    state = ARKRTOS_ENTER_CRITICAL();
    arkrtos_sync_release_task(task_id);
    arkrtos_mq_release_task(task_id);
#if (ARKRTOS_USE_SBUF == 1)
    arkrtos_sbuf_release_task(task_id);
#endif
#if (ARKRTOS_USE_MEMPOOL == 1)
    arkrtos_mempool_release_task(task_id);
#endif
    arkrtos_event_release_task(task_id);
    #if (ARKRTOS_USE_ESET == 1)
    arkrtos_eset_release_task(task_id);
    #endif
    /* Sockets are marked for the service task to close - no lwIP call
     * from here (this path can run with interrupts masked). */
    arkrtos_net_release_task(task_id);
    /* A dead task no longer owns its shell commands. Registering a name keeps
     * it reserved until somebody gives it back, and the dispatch guard only
     * proves the target address is inside *some* loaded image - not that it is
     * still that command. Hand the names back here, before the next image can
     * be placed over the same range. */
    (void)arkrtos_shell_release_task((uint32)task_id);
#if ARKRTOS_HW_SAFE
    /* Phase 1 (cheap, critical-safe): flag every device this dying task
     * owned. Executing the driver callbacks must NOT happen here - this
     * function is also reached from the fault handler with interrupts
     * masked; it happens right below, once the critical section is left. */
    arkrtos_hwsafe_on_death_reason(task_id, handover);
#endif
    ARKRTOS_EXIT_CRITICAL(state);

#if ARKRTOS_HW_SAFE
    /* Phase 2: run the registered safe-state callbacks for the devices the
     * dead task owned, so a crashed App cannot leave a motor / relay /
     * machine tool running. A device with no registered callback is only
     * dropped from the ledger - the kernel does not pretend it is safe. */
    (void)arkrtos_hwsafe_run_pending();
#endif
}

void arkrtos_task_release_resources(int32 task_id)
{
    arkrtos_task_release_resources_core(task_id, 0);
}

/* Planned hand-over: a MiniApp main task returning normally after handing the
 * control loop over to the next version (see docs: seamless upgrade). Same
 * reap path, but the device ledger is only dropped - no will, no callback.
 * Every OTHER death (fault / forced kill / fault-recover) still neutralizes
 * exactly as before. */
void arkrtos_task_release_resources_handover(int32 task_id)
{
    arkrtos_task_release_resources_core(task_id, 1);
}

/* Is THIS task's graceful exit a planned hand-over? Only a MiniApp main task
 * returning normally qualifies; gated by ARKRTOS_MINI_EXIT_IS_HANDOVER. */
static int32 arkrtos_task_exit_is_handover(int32 task_id)
{
#if ARKRTOS_USE_MINIAPP && ARKRTOS_MINI_EXIT_IS_HANDOVER
    return arkrtos_mini_task_is_main((uint32)task_id);
#else
    (void)task_id;
    return 0;
#endif
}

void arkrtos_task_kill_internal(void)
{
    if(arkrtos_current_task_id > 0)
    {
        ARKRTOS_LOGI("TASK", "task %d exits (self kill)",
                   (int)arkrtos_current_task_id);
        /* 收尸：不清理的话，post/unlock 会把一个已经不在等待的任务置为
         * READY（相当于从旧栈“复活”它），而它持有的互斥锁会永久锁死。 */
        if(arkrtos_task_exit_is_handover(arkrtos_current_task_id) != 0)
        {
            arkrtos_task_release_resources_handover(arkrtos_current_task_id);
        }
        else
        {
            arkrtos_task_release_resources(arkrtos_current_task_id);
        }

        ARKRTOS_DISABLE_IRQ();
        arkrtos_ready_del(arkrtos_current_task_id - 1);
        arkrtos_delay_disarm(arkrtos_current_task_id - 1);
        arkrtos_task_table[arkrtos_current_task_id - 1].status = ARKRTOS_TASK_INVALID;
        #if (ARKRTOS_USE_SCHED_DEADLINE == 1)
        /* U-28：退出即释放带宽。放在 status 已是 INVALID 之后：清理路径会把
         * 「节流中」当成需要挂回就绪集，而这时它已经不该再被调度。 */
        arkrtos_task_dl_clear(arkrtos_current_task_id);
        #endif
        ARKRTOS_ENABLE_IRQ();

        #if (ARKRTOS_USE_LINUX_ABI == 1)
        /* Linux ABI 的 fork 记账收尾：唤醒正在 wait4 等这个子进程的父进程，
         * 并放掉本进程的 fd/信号状态槽。放在 status 已是 INVALID、退出码
         * 已写好之后：父进程被唤醒后第一件事就是读这两个值，读到的必须
         * 是终态（提前唤醒会拿到"还活着"的旧读数）。 */
        arkrtos_linux_abi_on_task_exit(arkrtos_current_task_id);
        #endif
    }

#if ARKRTOS_USE_VFS
    /* Hand this task's VFS handles back before it is gone. This is the
     * thread context exit path (interrupts on), so closing the files - and
     * whatever cache flush sits behind the close - is allowed here. It is
     * deliberately NOT in arkrtos_task_release_resources(): that one is also
     * reached from the fault handler, where no file I/O may happen. A handle
     * left behind by a fault is not lost: arkrtos_vfs_app_open() reclaims the
     * handles of a task that is no longer alive. */
    arkrtos_vfs_app_task_exit((uint32)arkrtos_current_task_id);
#endif

#if ARKRTOS_USE_MINIAPP
    /* 小程序回收：主任务退出就意味着整个小程序结束，它借的那块 RAM 必须在这里还回池。
     * 放在切走之前，且此刻自身已被置为 INVALID：halt_image 不会重复收尸它，而在还块
     * 与切换之间没有任何分配者能跑（分配只在别的任务上下文里发生）。 */
    (void)arkrtos_mini_on_task_exit((uint32)arkrtos_current_task_id);
#endif /* ARKRTOS_USE_MINIAPP */
#if (ARKRTOS_USE_APPRUN == 1)
    /* 直跑回收：主任务退出就意味着这一次跑完，借来的窗必须还回池。
     * 与小程序同位：在切走之前，且此刻自身已被置为 INVALID。 */
    (void)arkrtos_apprun_on_task_exit((uint32)arkrtos_current_task_id);
#endif /* ARKRTOS_USE_APPRUN */
#if (ARKRTOS_USE_FLASHAPP == 1)
    /* flash app recycle: the code lives in internal flash (power-cycle safe),
     * only the borrowed data window has to go back to the pool. Same slot as
     * the two above: before the switch away, self already INVALID. */
    (void)arkrtos_flashapp_on_task_exit((uint32)arkrtos_current_task_id);
#endif /* ARKRTOS_USE_FLASHAPP */

    {
        int32 killed_id = arkrtos_current_task_id;

        ARKRTOS_SWITCH_TASK();
        ARKRTOS_WFE();
        /* 回到这里就说明切换没发生，而本条任务已经是 INVALID：它再也
         * 不会被唤醒，这个核上也就再没有人能把它换下去。旧实现只记一条
         * 诊断就返回，调用方（模块入口 / 入口返回口）于是永远空转，整核
         * 静默停摆 —— 门禁上表现为 smp-sym 间歇停机。
         *
         * 2026-12-08 现场：`arkrtos_sched_lock_nest == 1`。
         * 已死的任务不可能是任何临界区的合法持有者（它的 TCB 已经 INVALID，
         * 那份锁没有可归还的语义），所以先记证据，再把本核的调度器锁计数
         * 清零重试一次。仍切不走就退化成 WFE + 每拍重试：只要有一个任务
         * （哪怕只是空闲任务）就绪，本核就能重新跑起来，而不是死在 `b .`。 */
        if((killed_id > 0) && (arkrtos_current_task_id == killed_id) &&
           (arkrtos_port_in_isr() == 0u))
        {
            arkrtos_kill_ret_cnt++;
            #if (ARKRTOS_USE_SCHED_LOCK == 1)
            ARKRTOS_LOGI("TASK",
                         "kill: switch did not take (id=%d lock=%d) -> clear lock and retry",
                         (int)killed_id, (int)arkrtos_sched_lock_nest);
            arkrtos_sched_lock_nest = 0u;
            #else
            ARKRTOS_LOGI("TASK",
                         "kill: switch did not take (id=%d) -> retry",
                         (int)killed_id);
            #endif
            #if !defined(ARKRTOS_TASK_HOST_TEST)
            ARKRTOS_SWITCH_TASK();
            ARKRTOS_WFE();
            for(;;)
            {
                ARKRTOS_WFE();
                ARKRTOS_SWITCH_TASK();
            }
            #else
            /* 宿主用例里 SWITCH / WFE 都是桩，永远等不到切换：重试环会把
             * task-host 用例挂死（2026-12-09 实测整条门禁无限空转，占用一个
             * 核空转十几分钟看不出任何读数）。而且用例按「一次 switch、一次
             * wfe」计数，重试会把它算成 2。宿主档因此保持旧行为：记完证据就
             * 返回；板级档（真正的 WFE 语义）一字不变。 */
            #endif
        }
    }
}

/**
* @brief 任务入口函数返回时的回收入口
* @details 内核约定任务入口要么死循环、要么显式调 arkrtos_task_kill_internal()。
*          入口一旦返回，旧实现里初始栈帧的 ra 是 0，PC 跳到地址 0 取指，
*          硬件报 INE（ecode=0x0d）、era=0 —— 现场与「野指针打飞」完全同形，
*          排查代价极高（docs/QEMU模拟器移植与验证 §5.13.4 记的就是这一族）。
*          现在移植层把初始 ra 指向本函数：返回即按「自我结束」收尸，日志留痕，
*          然后停在本任务上下文里 wfi，等调度器把本核切给别的任务。
* @note 不返回。PLV3 的任务走不到这里（特权级不允许直呼内核函数），
*       它们返回时仍落到 App 故障处理（重启该 App）。
*/
void arkrtos_task_entry_return(void)
{
    if(arkrtos_current_task_id > 0)
    {
        ARKRTOS_LOGI("TASK", "task %d entry returned -> auto exit",
                     (int)arkrtos_current_task_id);
    }

    arkrtos_task_kill_internal();

    for(;;)
    {
        arkrtos_port_wfi();
    }
}

/* 任务状态查询：task_id 从 1 开始；非法任务号返回 -1 */
int32 arkrtos_task_status_get_internal(int32 task_id)
{
    if(task_id <= 0 || task_id > arkrtos_task_count)
        return ARKRTOS_TASK_ERR_PARAM;
    return (int32)arkrtos_task_table[task_id - 1].status;
}

/* 任务故障恢复：重建栈帧、复位状态后重新调度，
 * 鐩稿綋浜庝换鍔＄骇鈥滆蒋澶嶄綅鈥濓紝閬垮厤鏁呴殰鍚庝换鍔℃Ы姘镐箙涓㈠け */
/* 标记任务待恢复（阶段1）：置 INVALID + recover_pending。
 * 真正的栈帧重建推迟到下一次调度扫描（arkrtos_sched_next -> arkrtos_task_recover_pending），
 * 那时故障任务的旧现场已经不会再被写回 stack_ptr，重建才安全。 */
static void arkrtos_task_recover_mark(int32 task_id)
{
    arkrtos_task_t *p_task;

    if(task_id <= 0 || task_id > arkrtos_task_count)
    {
        return;
    }

    p_task = &arkrtos_task_table[task_id - 1];

    /* 它持有的锁与等待登记必须一并清理：任务重启后会从入口重新开始，
     * 不会再去解锁/摘除，留下的锁会永久锁死。 */
    arkrtos_task_release_resources(task_id);

    ARKRTOS_DISABLE_IRQ();
    /* 自身优先级按基准复位：故障时它可能正被继承提升，
     * 而收尸已把它从所有等待关系里摘除，若不复位，恢复后它会带着
     * 提升来的高优先级一直运行。 */
    /* 必须先按当前优先级把它从就绪集摘出：
     * arkrtos_ready_del 用的是「当前 priority」定位桶，若先改 priority
     * 就会去错误的桶里摘，把链表拆坏。 */
    arkrtos_ready_del(task_id - 1);
    arkrtos_delay_disarm(task_id - 1);
    #if (ARKRTOS_USE_SCHED_DEADLINE == 1)
    arkrtos_task_dl_clear(task_id);
    #endif
    p_task->priority        = p_task->base_priority;
    if(p_task->recover_pending == 0u)
    {
        arkrtos_recover_cnt++;            /* 重复 mark 同一任务只计一次 */
    }
    p_task->recover_pending = 1;
    p_task->status          = ARKRTOS_TASK_INVALID;
    ARKRTOS_ENABLE_IRQ();

    #if (ARKRTOS_USE_FAULT_RECOVER == 1)
    arkrtos_fault_record(ARKRTOS_FAULT_RECOVER, task_id);
    #endif
}

int32 arkrtos_task_recover(int32 task_id)
{
    if(task_id <= 0 || task_id > arkrtos_task_count)
    {
        return ARKRTOS_TASK_ERR_PARAM;
    }

    arkrtos_task_recover_mark(task_id);
    ARKRTOS_SWITCH_TASK();
    return 0;
}

/* 阶段2：处理待恢复任务（在调度扫描中调用，旧任务现场已保存完毕，重建栈帧安全） */
static void arkrtos_task_recover_pending(void)
{
    int32 idx;
    arkrtos_task_t *p_task;

    if(arkrtos_recover_cnt == 0u)
    {
        return;                     /* 绝大多数调度决策走这里，不扫表 */
    }

    for(idx = 0; idx < arkrtos_task_count; idx++)
    {
        p_task = &arkrtos_task_table[idx];
        if(p_task->status == ARKRTOS_TASK_INVALID && p_task->recover_pending == 1)
        {
            p_task->recover_pending = 0;
            if(arkrtos_recover_cnt > 0u)
            {
                arkrtos_recover_cnt--;
            }
            arkrtos_task_stack_init(p_task, p_task->entry, p_task->stack_bottom, p_task->stack_size);
            p_task->wait_time   = 0;
            p_task->wake_reason = 0;
            p_task->period_time = p_task->period;
            p_task->status      = ARKRTOS_TASK_READY;
            arkrtos_ready_add(idx);
        }
    }
}

uint32 arkrtos_kernel_get_time(void)
{
#if (ARKRTOS_USE_RDTIME_MS == 1)
    /* T138：LA64 用自由运行的 64 位 rdtime 换算毫秒钟，节拍中断进不来的
     * 陷入与关中断期间也照常前进；默认关档与其它核保持下面的节拍公式。 */
    return arkrtos_port_get_time_ms();
#else
    return arkrtos_kernel_tick / (1000 / ARKRTOS_TICK_PERIOD_US);
#endif
}

uint32 arkrtos_kernel_get_tick(void)
{
    return arkrtos_kernel_tick;
}

uint16 arkrtos_kernel_get_cpu_busy_ticks(void)
{
    #if (ARKRTOS_USE_CPU_LOAD == 1)
    return arkrtos_cpu_busy_ticks;
    #else
    return 0;
    #endif
}

void arkrtos_sched_activate_higher(uint8 ck_pri)
{
    #if (ARKRTOS_USE_SCHED_LOCK == 1)
    if(arkrtos_sched_lock_nest != 0u)
    {
        return;                 /* 调度器已锁定，延后到解锁时统一切换 */
    }
    #endif


    if(arkrtos_current_task_id > 0)
    {
        if(arkrtos_task_table[arkrtos_current_task_id - 1].priority > ck_pri)
        {
            ARKRTOS_SWITCH_TASK();
        }
    }
    else
    {
        ARKRTOS_SWITCH_TASK();
    }
}

#if (ARKRTOS_USE_SCHED_LOCK == 1)
/**
* @brief 获取调度器锁（用户任务经 SVC 调用）
* @details 累加嵌套计数后禁止任务切换，但不关闭中断。
*          临界区内不得调用阻塞接口（会被忽略并记录故障）。
*/
void arkrtos_sched_lock_internal(void)
{
    uint32 state = ARKRTOS_ENTER_CRITICAL();

    if(arkrtos_sched_lock_nest < 0xffffffffu)
    {
        arkrtos_sched_lock_nest++;
    }

    ARKRTOS_EXIT_CRITICAL(state);
}

/**
* @brief 释放调度器锁
* @return 剩余嵌套层数（0 表示已完全解锁）
* @details 计数归零时主动触发一次任务切换，补偿锁定期间被推迟的调度。
*/
uint32 arkrtos_sched_unlock_internal(void)
{
    uint32 state = ARKRTOS_ENTER_CRITICAL();
    uint32 nest;

    if(arkrtos_sched_lock_nest > 0u)
    {
        arkrtos_sched_lock_nest--;
    }

    nest = arkrtos_sched_lock_nest;
    ARKRTOS_EXIT_CRITICAL(state);

    if(nest == 0u)
    {
        ARKRTOS_SWITCH_TASK();        /* 补偿锁定期间被推迟的任务切换 */
    }

    return nest;
}

/**
* @brief 查询调度器锁嵌套层数
* @return 当前嵌套层数（0 表示未锁定）
*/
int32 arkrtos_sched_lock_count_internal(void)
{
    return (int32)arkrtos_sched_lock_nest;
}

/* 只减计数、不补调度。给「释放点可能处在别人临界区里」的调用方用：
 * 在那里 ARKRTOS_SWITCH_TASK() 会带着关中断的状态进切换路径。被推迟的
 * 切换由下一拍节拍补上（最坏 1 ms）。 */
void arkrtos_sched_relax_internal(void)
{
    uint32 state = ARKRTOS_ENTER_CRITICAL();

    if(arkrtos_sched_lock_nest > 0u)
    {
        arkrtos_sched_lock_nest--;
    }

    ARKRTOS_EXIT_CRITICAL(state);
}
#endif /* ARKRTOS_USE_SCHED_LOCK */

#if (ARKRTOS_USE_STACK_USAGE == 1)
/**
* @brief 查询任务栈使用情况（峰值法）
* @param task_id 任务号（从 1 开始）
* @param out3    输出数组：out3[0]=总字节，out3[1]=峰值已用字节，out3[2]=剩余字节
* @return 0=成功，-1=参数非法
* @details 同时使用两种手段并取较大值：
*          1) 扫描填充图案得到“从未触及”区域；
*          2) 上下文切换记录的历史最低栈指针。
*/
/*
 * 分项版本：把两个读数来源分开报，供诊断使用。
 * 合成后的 used 取「填充扫描」与「最低 PSP」的较大者，只看合成值分不清是哪
 * 一路顶到边界；而「栈真的用满」（要加栈或减递归）与「扫描/记录本身有错」
 * 是两个完全不同的结论，不能靠猜。
 *   out4[0]=总字节  out4[1]=合成已用  out4[2]=扫描已用  out4[3]=PSP 已用
 */
int32 arkrtos_task_stack_info_raw(int32 task_id, uint32 *out4)
{
    arkrtos_task_t *p_task;
    uint32 words;
    uint32 i;
    uint32 free_words = 0u;
    uint32 used_fill;
    uint32 used_psp;
    uint32 used;

    if((out4 == 0) || (task_id <= 0) || (task_id > arkrtos_task_count))
    {
        return ARKRTOS_TASK_ERR_PARAM;
    }

    p_task = &arkrtos_task_table[task_id - 1];
    /* 已结束（或从未创建）的槽位没有可量的栈：它的帧可能已经还回帧池，
     * 也可能被下一个任务接着用，这时扫出来的是别人内存里的字节。
     * ARKRTOS_TASK_ERR_NOSTATE 的注释就是「已结束 / 未创建」，这里落实它。 */
    if((p_task->status == ARKRTOS_TASK_INVALID) || (p_task->stack_size == 0u))
    {
        return ARKRTOS_TASK_ERR_NOSTATE;
    }
    words  = p_task->stack_size / 4u;

    /* 从栈底（跳过保护字）向上扫描连续未使用的图案区 */
    for(i = 1u; i < words; i++)
    {
        if(p_task->stack_bottom[i] != ARKRTOS_STACK_FILL_PATTERN)
        {
            break;
        }
        free_words++;
    }

    used_fill = p_task->stack_size - free_words * 4u;
    used_psp  = (p_task->stack_top > p_task->stack_peak_low) ?
                (p_task->stack_top - p_task->stack_peak_low) : 0u;

    used = (used_fill > used_psp) ? used_fill : used_psp;
    if(used > p_task->stack_size)
    {
        used = p_task->stack_size;
    }

    out4[0] = p_task->stack_size;
    out4[1] = used;
    out4[2] = used_fill;
    out4[3] = used_psp;

    return 0;
}

int32 arkrtos_task_stack_info_internal(int32 task_id, uint32 *out3)
{
    uint32 raw[4];

    if(out3 == 0)
    {
        return ARKRTOS_TASK_ERR_PARAM;
    }

    if(arkrtos_task_stack_info_raw(task_id, raw) != 0)
    {
        return ARKRTOS_TASK_ERR_PARAM;
    }

    out3[0] = raw[0];
    out3[1] = raw[1];
    out3[2] = raw[0] - raw[1];

    return 0;
}
#endif /* ARKRTOS_USE_STACK_USAGE */

