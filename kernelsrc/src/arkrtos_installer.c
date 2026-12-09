/**
* @file arkrtos_installer.c
* @brief Ark RTOS 内核内安装模块实现（常驻任务 + 命令触发一次性窗口）
* @details 安装流程：
*          1) 打开镜像接收设备（默认 ttyS0）；
*          2) 在字节流中搜索镜像头魔数 "SVCA" 完成逐字节同步；
*          3) 收满 256 字节镜像头；
*          4) 交给 arkrtos_loader_load_dev_hdr() / arkrtos_loader_load_driver_dev()
*             流式写入空闲槽位（长度/兼容签名校验 → 擦除 → 分块写入 → 回读复算 CRC）；
*          5) 按镜像头里的自启标志决定是否立即启动。
*
*          掉电/中断安全：写入期间槽位为 INSTALLING，只有全部写完且 CRC 复核通过
*          才会置 LOADED；因此中断安装不会留下一个「看似可用」的坏槽位。
*
*          两种使用形态：
*          - 常驻任务：arkrtos_installer_init() 注册，适合没有控制台的最小系统；
*          - 一次性窗口：arkrtos_installer_run_once() 由内核 Shell 的 `install`
*            命令调用，串行占用串口，避免「两个读者把同一串口 FIFO 分掉」。
*            开启 Shell（SHELL_ENABLE == 1）时上层只用后者。
*
* @note 本模块只能由内核特权态调用。
*/

#include "arkrtos_installer.h"
#include "arkrtos_loader.h"
#include "arkrtos_dev.h"
#include "arkrtos_task.h"
#include "arkrtos_cfg.h"
#include "arkrtos_layout.h"   /* fixed-slot mode + slot table */
#include "arkrtos_fault.h"
#include "arkrtos_ptable.h"
#include "arkrtos_share.h"
#include "arkrtos_partition.h"
#include "arkrtos_log.h"
#include "arkrtos_fs.h"
#if (ARKRTOS_USE_AUDIT_LOG == 1)
#include "arkrtos_audit_log.h"
#endif

#if (INSTALLER_ENABLE == 1)

/* Host gate (-DARKRTOS_INSTALLER_HOST_TEST): the resident task body never
 * returns on target, so the gate needs its single pass to be callable a
 * bounded number of times. In a normal build this is plain static and
 * neither the symbol nor any behaviour changes. */
#if defined(ARKRTOS_INSTALLER_HOST_TEST)
#define ARKRTOS_INSTALLER_TESTABLE
#else
#define ARKRTOS_INSTALLER_TESTABLE static
#endif

/* 空转上限：达到后先让出 CPU，下一轮继续在同一位置收（不丢已收字节） */
#define ARKRTOS_INSTALLER_IDLE_LIMIT   (20000u)

/* run_once 每轮让出 CPU 的步长（ms）：一次 pump 空转即约等于这个粒度 */
#define ARKRTOS_INSTALLER_POLL_MS      (5u)

/* The relocation table is sent with the header, but the host pauses between
 * the two writes (its own header-settle delay, tens of ms). So the drain must
 * *wait* for the table rather than stop at the first gap: give each byte this
 * long, and give up on the table after this long with nothing arriving. */
#define ARKRTOS_INSTALLER_DRAIN_BYTE_MS  (300u)

/* Trailing flush after the table: absorb any slack already on the wire, then
 * stop, so a command typed right after a failed install is not swallowed. */
#define ARKRTOS_INSTALLER_DRAIN_QUIET_MS (5u)

/* 安装任务的静态栈（内核任务，取自内核 RAM；与 App 无关） */
static uint32 arkrtos_installer_stack[INSTALLER_TASK_STACK_SIZE / 4u];

/* 收头进度（跨轮次保留，避免发送端中途停顿导致整帧作废） */
static arkrtos_app_header_t arkrtos_installer_hdr;
static uint32 arkrtos_installer_got = 0u;

/**
* @brief 推进接收状态机
* @param dev 设备句柄
* @return 0=已收满一个完整镜像头（内容在 arkrtos_installer_hdr），-1=本轮还没收完
* @details 先用 4 字节窗口匹配魔数，不匹配则逐字节左移继续找，
*          因此串口上混杂的杂散字节会被自动跳过。
*          达到空转上限时**保留已收字节**直接返回，由调用方让出 CPU 后继续。
*/
static int32 arkrtos_installer_pump(int32 dev)
{
    uint8 *p = (uint8 *)&arkrtos_installer_hdr;
    uint32 idle = 0u;

    while(arkrtos_installer_got < ARKRTOS_APP_HEADER_SIZE)
    {
        uint8 b;

        if(arkrtos_dev_read_internal(dev, &b, 1) != 1)
        {
            idle++;
            if(idle > ARKRTOS_INSTALLER_IDLE_LIMIT)
            {
                return ARKRTOS_INSTALLER_ERR_TIMEOUT;
            }
            continue;
        }

        idle = 0u;

        if(arkrtos_installer_got < 4u)
        {
            p[arkrtos_installer_got++] = b;

            if((arkrtos_installer_got == 4u) &&
               (arkrtos_installer_hdr.magic != ARKRTOS_APP_MAGIC))
            {
                /* 魔数不匹配：整体左移一字节，继续向后匹配 */
                p[0] = p[1];
                p[1] = p[2];
                p[2] = p[3];
                arkrtos_installer_got = 3u;
            }
        }
        else
        {
            p[arkrtos_installer_got++] = b;
        }
    }

    return 0;
}

/**
* @brief 把已收全的镜像头对应的负载落盘，并按自启标志决定是否立即启动
* @param dev       设备句柄（位置正好在镜像头之后）
* @param image_len 这一帧可用的总字节数：0 = 未知，按镜像头声明的尺寸读
*                  （串口路径传 0，文件路径传文件的真实长度）
* @return 成功返回槽位号（>=0），失败返回 ARKRTOS_LOADER_ERR_x
* @details 「开机是否自启」只由镜像头 flags 决定（tools/pack_app.py --autostart /
*          --no-autostart 写入，裸镜像走 arkrtos_loader_identify() 的全局默认）。
*          安装路径与开机扫描路径用同一套判据，避免同一个镜像「烧录自启、
*          安装不自启」这种不一致。
*/
/* Discard the tail of a frame that was already on the wire when the load
 * failed. The protocol sends the 256 B header and the relocation table back
 * to back, so a failure decided while reading the header (compat id, size,
 * reserve, flash) leaves that table sitting in the receive FIFO, where the
 * shell then reads it as a command and prints "Command not found". Drain
 * only what belongs to this frame and stop once the line goes quiet.
 * Only the serial path needs it: the file path (image_len != 0) feeds the
 * loader from a stream we already own. */
static void arkrtos_installer_drain(int32 dev)
{
    uint32 rt     = (arkrtos_installer_hdr.reloc_count > ARKRTOS_APP_RELOC_MAX)
                  ? (ARKRTOS_APP_RELOC_MAX * ARKRTOS_APP_RELOC_SIZE)
                  : (arkrtos_installer_hdr.reloc_count * ARKRTOS_APP_RELOC_SIZE);
    uint32 got    = 0u;
    uint32 waited = 0u;
    uint32 quiet  = 0u;
    uint8  b;

    /* Phase 1: the relocation table belongs to this frame and is already on
     * its way. Wait for the whole of it - the host's header->table pause is
     * longer than a quiet-gap heuristic can see. */
    while((got < rt) && (waited < ARKRTOS_INSTALLER_DRAIN_BYTE_MS))
    {
        if(arkrtos_dev_read_internal(dev, &b, 1) == 1)
        {
            got++;
            waited = 0u;
            continue;
        }
        arkrtos_task_wait_internal(1u);
        waited++;
    }

    /* Phase 2: whatever else of this frame has landed meanwhile. */
    while(quiet < ARKRTOS_INSTALLER_DRAIN_QUIET_MS)
    {
        if(arkrtos_dev_read_internal(dev, &b, 1) == 1)
        {
            got++;
            quiet = 0u;
            continue;
        }
        arkrtos_task_wait_internal(1u);
        quiet++;
    }

    if(got != 0u)
    {
        ARKRTOS_LOGI("INSTALL",
                   "drained %u B of the rejected frame (table %u B)",
                   (unsigned)got, (unsigned)rt);
    }

    /* The frame is dead, so drop the header collected for it too. Without
     * this the pump keeps reporting the same buffered header on every loop
     * pass, and a refusal turns into a log flood at the task period
     * ("one image already installed this boot" seen 100+ times in a row). */
    arkrtos_installer_got = 0u;
}

static int32 arkrtos_installer_load(int32 dev, uint32 image_len)
{
    uint32 autostart = ((arkrtos_installer_hdr.flags & ARKRTOS_APP_FLAG_AUTOSTART) != 0u) ? 1u : 0u;
    arkrtos_partition_table_t *pt = arkrtos_ptable_get();
    int32 r;

    /* 提交点之前的版本把关（版本单调 + 重复副本）。放在这里而不是放进
     * arkrtos_loader_load_dev_hdr()：那个函数在写入第一个字节之前就已经需要
     * 决定要不要收这一帧，而它同时被「上电扫描 / 搬移」之外的路径复用；
     * 安装语义（升级 / 回灌 / 重装）只属于安装路径。 */
    r = arkrtos_loader_check_install(&arkrtos_installer_hdr);

    if(r == ARKRTOS_LOADER_ERR_DUP)
    {
        ARKRTOS_LOGE("INSTALL",
                   "refused: identical image already installed "
                   "(id 0x%08X, v%u.%u.%u.%u, %u B) - nothing to do",
                   (unsigned)arkrtos_installer_hdr.image_id,
                   (unsigned)((arkrtos_installer_hdr.version >> 24) & 0xFFu),
                   (unsigned)((arkrtos_installer_hdr.version >> 16) & 0xFFu),
                   (unsigned)((arkrtos_installer_hdr.version >> 8) & 0xFFu),
                   (unsigned)(arkrtos_installer_hdr.version & 0xFFu),
                   (unsigned)arkrtos_installer_hdr.image_size);
    }
    else if(r == ARKRTOS_LOADER_ERR_VERSION)
    {
        ARKRTOS_LOGE("INSTALL",
                   "refused: version not increasing "
                   "(id 0x%08X, incoming v%u.%u.%u.%u <= installed) - bump the version",
                   (unsigned)arkrtos_installer_hdr.image_id,
                   (unsigned)((arkrtos_installer_hdr.version >> 24) & 0xFFu),
                   (unsigned)((arkrtos_installer_hdr.version >> 16) & 0xFFu),
                   (unsigned)((arkrtos_installer_hdr.version >> 8) & 0xFFu),
                   (unsigned)(arkrtos_installer_hdr.version & 0xFFu));
    }
    else if(r != 0)
    {
        ARKRTOS_LOGE("INSTALL", "refused: image identity missing (id 0x%08X, err %d)",
                   (unsigned)arkrtos_installer_hdr.image_id, (int)r);
    }
    else
    {
        /* App and driver share one install path; the landing slot is picked by
         * the pool allocator at install time (highest-density append), it is
         * not declared by the image header any more. A driver entry only
         * additionally requires type = DRIVER, which keeps the by-type
         * routing explicit. */
        if(arkrtos_installer_hdr.type == ARKRTOS_APP_TYPE_DRIVER)
        {
            r = arkrtos_loader_load_driver_dev(dev, &arkrtos_installer_hdr, image_len);
        }
        else
        {
            r = arkrtos_loader_load_dev_hdr(dev, &arkrtos_installer_hdr, image_len);
        }
    }

    arkrtos_installer_got = 0u;

    if(r >= 0)
    {
        /* r 是刚写入的槽位记录号：只拉起刚落盘的那个槽，
         * 不能再去启动 0 号槽（否则多槽并存时永远只启第一个）。
         * arkrtos_loader_start() 按槽位类型自动分流 App / 驱动。 */
        pt->slot_autostart[r] = autostart;

        if(autostart != 0u)
        {
            arkrtos_loader_start((uint32)r);
        }
    }

    if(r < 0)
    {
        /* 安装失败不能静默：既上控制台（当场看得见错误码），也记录故障，
         * 便于用故障读数接口（shell 的 fault）事后定位。
         * 错误码含义见 arkrtos_loader.h 的 ARKRTOS_LOADER_ERR_x。 */
        ARKRTOS_LOGE("INSTALL", "rejected: err %d, type %u, payload %u B, reloc %u",
                   (int)r,
                   (unsigned)arkrtos_installer_hdr.type,
                   (unsigned)arkrtos_installer_hdr.image_size,
                   (unsigned)arkrtos_installer_hdr.reloc_count);

        /* Close the frame for the sender. The loader only NAKs once it has
         * reached the relocation-table stage; failures decided earlier
         * (compat id, size, reserve, flash) returned with no flow byte at
         * all, so the host sat out its whole ACK timeout without knowing it
         * had already lost. NAKing here covers every failure path - and when
         * the loader did send one, the duplicate is harmless: the host stops
         * at the first flow byte it sees. */
        {
            uint8 nak = 0x15u;          /* ARKRTOS_LOADER_NAK_BYTE */

            (void)arkrtos_dev_write_internal(dev, &nak, 1u);
        }

        /* The table the host already sent is still in the receive FIFO;
         * drop it before the shell resumes, or it reads as a command. */
        if(image_len == 0u)
        {
            arkrtos_installer_drain(dev);
        }

        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
    }
    else
    {
        ARKRTOS_LOGI("INSTALL", "slot %d committed: type %u, payload %u B, autostart %u",
                   (int)r,
                   (unsigned)arkrtos_installer_hdr.type,
                   (unsigned)arkrtos_installer_hdr.image_size,
                   (unsigned)autostart);
    }

    return r;
}

/* Serial frame: the length is whatever the header declares. The sender
 * has nothing else to tell us, so 0 means "unknown, trust the header"
 * (see arkrtos_loader_load_dev_hdr). */
static int32 arkrtos_installer_commit(int32 dev)
{
    return arkrtos_installer_load(dev, 0u);
}

/*
 * Fixed-slot mode from the resident task.
 *
 * The shell path names the landing slot on the command line, so it can clear
 * that slot before it tells the host to send. The resident task has no command
 * line: the slot comes from the configuration (INSTALLER_FIXED_SLOT). What
 * both paths must obey is the same single rule - an erase is only allowed
 * while the line is quiet - so this task does two things:
 *
 *   1) once, before it listens for anything, clear the configured slot and
 *      say so on the console (the host then has a ready line to wait for,
 *      exactly like the shell's "send the file now");
 *   2) accept exactly one frame per boot. A second frame would need another
 *      erase, and by then the relocation table is on the wire; refusing it
 *      keeps the frame from being half written. With no slot configured the
 *      task refuses every frame instead of guessing one.
 *
 * AUTO mode is untouched: it never erases on reserve (it lands on a blank run
 * found by the pool scan), so there is nothing to gate.
 */
#define ARKRTOS_INSTALLER_FIXED_UNJUDGED  (-1)
#define ARKRTOS_INSTALLER_FIXED_READY     (0)
#define ARKRTOS_INSTALLER_FIXED_DONE      (1)
#define ARKRTOS_INSTALLER_FIXED_UNUSABLE  (2)

#if defined(ARKRTOS_INSTALLER_HOST_TEST)
int32 arkrtos_installer_fixed_state = ARKRTOS_INSTALLER_FIXED_UNJUDGED;
#else
static int32 arkrtos_installer_fixed_state = ARKRTOS_INSTALLER_FIXED_UNJUDGED;
#endif

/* One shot: make the configured fixed slot safe to receive into. Returns 0
 * when a frame may be accepted, -1 when nothing may be installed at all. */
static int32 arkrtos_installer_fixed_prepare(void)
{
    if(arkrtos_ptable_get()->layout_mode != (uint32)ARKRTOS_LAYOUT_MODE_FIXED)
    {
        return 0;
    }

#if (INSTALLER_FIXED_SLOT >= 0)
    {
        const arkrtos_cfg_slot_t *cs = arkrtos_layout_slot((int32)INSTALLER_FIXED_SLOT);
        arkrtos_partition_table_t *pt = arkrtos_ptable_get();
        uint32 j;

        if(cs == 0)
        {
            ARKRTOS_LOGE("INSTALL", "INSTALLER_FIXED_SLOT %d is not a configured slot",
                       (int)INSTALLER_FIXED_SLOT);
            return ARKRTOS_INSTALLER_ERR_CONFIG;
        }

        /* There is no console here, so the operator's "app stop <slot>" has to
         * happen in code: an image still running from this slot would be
         * fetched out of Flash while the clear below erases it. Stop it first;
         * if it cannot be stopped, refuse rather than erase anyway. */
        for(j = 0u; (j < pt->slot_max) && (j < ARKRTOS_SLOT_ARRAY_MAX); j++)
        {
            if(pt->slot_type[j] == ARKRTOS_SLOT_FREE)
            {
                continue;
            }
            if(!((cs->base < (pt->slot_base[j] + pt->slot_size[j])) &&
                 (pt->slot_base[j] < (cs->base + cs->size))))
            {
                continue;           /* does not overlap the configured slot */
            }
            if(pt->slot_state[j] != ARKRTOS_APP_SLOT_RUNNING)
            {
                continue;           /* nothing is executing from it */
            }

            ARKRTOS_LOGI("INSTALL",
                       "fixed slot %d holds a running image (slot %u): stopping it first",
                       (int)INSTALLER_FIXED_SLOT, (unsigned)j);

            if(arkrtos_loader_stop((uint32)j) != 0)
            {
                ARKRTOS_LOGE("INSTALL",
                           "cannot stop the running image in fixed slot %d: refusing frames",
                           (int)INSTALLER_FIXED_SLOT);
                return ARKRTOS_INSTALLER_ERR_BUSY;
            }
        }
    }

    arkrtos_loader_slot_hint_set((int32)INSTALLER_FIXED_SLOT);

    if(arkrtos_loader_clear_fixed_slot((int32)INSTALLER_FIXED_SLOT) != 0)
    {
        ARKRTOS_LOGE("INSTALL", "cannot clear fixed slot %d",
                   (int)INSTALLER_FIXED_SLOT);
        return ARKRTOS_INSTALLER_ERR_ERASE;
    }

    ARKRTOS_LOGI("INSTALL", "fixed slot %d cleared, send the file now",
               (int)INSTALLER_FIXED_SLOT);
    return 0;
#else
    /* Compile-time constant: no slot is configured, so nothing can be made
     * safe to receive into. Refusing every frame beats guessing a slot and
     * erasing it once the relocation table is already on the wire. */
    /* 这条串在编译期就是常量：必须短于 ARKRTOS_LOG_BUF_SIZE(128)，
     * 否则 -Wformat-truncation 会把 snprintf 截断报成告警。 */
    ARKRTOS_LOGE("INSTALL",
               "no INSTALLER_FIXED_SLOT: refusing frames "
               "(clearing a slot mid-frame would eat the relocation table)");
    return ARKRTOS_INSTALLER_ERR_CONFIG;
#endif
}

/* May the frame whose header just arrived be committed? On refusal the caller
 * drains the rest of the frame so it does not land in the console. */
static int32 arkrtos_installer_frame_ok(void)
{
    if(arkrtos_ptable_get()->layout_mode != (uint32)ARKRTOS_LAYOUT_MODE_FIXED)
    {
        return 1;
    }

    if((arkrtos_installer_fixed_state != ARKRTOS_INSTALLER_FIXED_READY) &&
       (arkrtos_installer_fixed_state != ARKRTOS_INSTALLER_FIXED_DONE))
    {
        return 0;               /* unusable, or the one-shot has not run yet */
    }

    if(arkrtos_installer_fixed_state == ARKRTOS_INSTALLER_FIXED_DONE)
    {
        ARKRTOS_LOGE("INSTALL",
                   "one image already installed this boot: reboot before "
                   "sending another one");
        return 0;
    }

    /* The slot was cleared before this window opened and nothing has been
     * written into it since, so the loader finds it blank and neither of its
     * erase points runs. Assert that rather than trust it. */
    if(arkrtos_loader_fixed_slot_blank((int32)INSTALLER_FIXED_SLOT) != 1)
    {
        ARKRTOS_LOGE("INSTALL",
                   "fixed slot %d is not blank: refusing the frame instead of "
                   "clearing it mid-frame (reboot and send again)",
                   (int)INSTALLER_FIXED_SLOT);
        return 0;
    }

    arkrtos_loader_slot_hint_set((int32)INSTALLER_FIXED_SLOT);
    return 1;
}

/* One pass of the resident task: open the device if needed, then either
 * collect a header, commit it, or drain a frame that may not be committed.
 * Split out of the for(;;) body so the host gate can drive exactly this
 * many passes - a task body never returns on target. The device handle is
 * kept across passes, so a frame may be split over any number of them. */
ARKRTOS_INSTALLER_TESTABLE void arkrtos_installer_tick(int32 *p_dev)
{
    char dev_name[] = INSTALLER_DEV_NAME;

    /* 设备只在需要时打开一次，之后常驻持有句柄 */
    if(*p_dev < 0)
    {
        *p_dev = arkrtos_dev_open_internal(dev_name, (uint32)INSTALLER_DEV_ARG);
    }

    if(*p_dev < 0)
    {
        return;
    }

    /* One shot, and it has to happen before the first byte is read:
     * fixed mode must have its landing slot erased while the line is
     * still quiet, not when a frame turns up. */
    if(arkrtos_installer_fixed_state == ARKRTOS_INSTALLER_FIXED_UNJUDGED)
    {
        arkrtos_installer_fixed_state = (arkrtos_installer_fixed_prepare() == 0)
                                          ? ARKRTOS_INSTALLER_FIXED_READY
                                          : ARKRTOS_INSTALLER_FIXED_UNUSABLE;
    }

    if(arkrtos_installer_pump(*p_dev) == 0)
    {
        if(arkrtos_installer_frame_ok() != 0)
        {
            int32 slot = arkrtos_installer_commit(*p_dev);

            if((slot >= 0) &&
               (arkrtos_ptable_get()->layout_mode ==
                (uint32)ARKRTOS_LAYOUT_MODE_FIXED))
            {
                arkrtos_installer_fixed_state = ARKRTOS_INSTALLER_FIXED_DONE;
            }
        }
        else
        {
            arkrtos_installer_drain(*p_dev);
        }
    }
}

static void arkrtos_installer_task(void)
{
    int32 dev = -1;

    for(;;)
    {
        arkrtos_installer_tick(&dev);

        /* 单轮结束（收完/未收完/设备未就绪）都让出 CPU，避免抢占 App 运行 */
        arkrtos_task_wait_internal((uint32)INSTALLER_TASK_PERIOD_MS);
    }
}

int32 arkrtos_installer_init(void)
{
    return arkrtos_task_register(arkrtos_installer_task,
                               arkrtos_installer_stack,
                               (uint32)sizeof(arkrtos_installer_stack),
                               (uint8)INSTALLER_TASK_PRIORITY,
                               (uint32)INSTALLER_TASK_PERIOD_MS);
}

int32 arkrtos_installer_run_once(int32 dev, uint32 timeout_ms)
{
    uint32 waited = 0u;

    if(dev < 0)
    {
        return ARKRTOS_LOADER_ERR_PARAM;
    }

    /* FIXED mode: the landing area comes from the configuration, so the slot
     * may still hold the previous image. Clear it here - before the host is
     * told to send - because an erase mid-frame stalls the CPU for about a
     * second, the RX interrupt cannot run, and the relocation table the host
     * already put on the wire is lost to a hardware overrun (the symptom is
     * err -4 with the table never written). The loader's own blank check then
     * skips its erase. The shell's `install <slot>` does exactly this; the
     * resident task needs the slot named up front, so refuse rather than
     * erase in the middle of a frame. */
    if(arkrtos_ptable_get()->layout_mode == (uint32)ARKRTOS_LAYOUT_MODE_FIXED)
    {
        int32 hint = arkrtos_loader_slot_hint_get();

        if(hint < 0)
        {
            ARKRTOS_LOGE("INSTALL",
                       "fixed-slot mode needs a slot: call "
                       "arkrtos_loader_slot_hint_set() before opening the window");
            return ARKRTOS_LOADER_ERR_PARAM;
        }
        ARKRTOS_LOGI("INSTALL",
                   "fixed slot %d: clearing it before receive "
                   "(an image running from it is stopped and invalidated)",
                   (int)hint);
        if(arkrtos_loader_clear_fixed_slot(hint) != 0)
        {
            ARKRTOS_LOGE("INSTALL", "cannot clear fixed slot %d", (int)hint);
            return ARKRTOS_LOADER_ERR_FLASH;
        }
    }

    /* 每次窗口从干净的同步状态开始，避免上一次窗口残留的半截头污染本帧 */
    arkrtos_installer_got = 0u;

    for(;;)
    {
        if(arkrtos_installer_pump(dev) == 0)
        {
            break;
        }

        if(waited >= timeout_ms)
        {
            ARKRTOS_LOGE("INSTALL", "window timed out after %u ms (got %u B)",
                       (unsigned)waited, (unsigned)arkrtos_installer_got);
            arkrtos_installer_got = 0u;
            arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
            return ARKRTOS_LOADER_ERR_PARAM;
        }

        /* 让出 CPU：窗口期内控制台任务必须是「有礼貌的轮询」，不能独占调度 */
        arkrtos_task_wait_internal(ARKRTOS_INSTALLER_POLL_MS);
        waited += ARKRTOS_INSTALLER_POLL_MS;
    }

    return arkrtos_installer_commit(dev);
}

/* ============================================================
 * Installing straight out of the file system
 *
 * The streaming loader reads a frame from a *device*, so a file is presented
 * as one: a private device whose reads pull from the file stream arkrtos_fs
 * opened. That keeps one install implementation - the same header checks, the
 * same relocation carry handling, the same single commit point - for the
 * serial path and the file path, instead of growing a second one that would
 * drift away from the first.
 * ============================================================ */
#define ARKRTOS_INSTALLER_FILE_DEV   "fsimg"

/* Non-NULL placeholder handle. The device core stores whatever drv_open
 * returns and hands it back on every read, so the state that matters - which
 * file, at which offset - stays where it belongs, in the file stream. */
static arkrtos_dev_hdr_t arkrtos_installer_file_obj;
static uint8 arkrtos_installer_file_reg = 0u;

static arkrtos_dev_hdr_t *arkrtos_installer_file_open(uint32 dev_id, uint32 param)
{
    (void)dev_id;
    (void)param;
    return &arkrtos_installer_file_obj;
}

static int32 arkrtos_installer_file_close(arkrtos_dev_hdr_t *obj)
{
    (void)obj;
    return 0;
}

static int32 arkrtos_installer_file_read(arkrtos_dev_hdr_t *obj, uint8 *pdata, int32 len)
{
    (void)obj;

    if((pdata == 0) || (len <= 0))
    {
        return ARKRTOS_INSTALLER_ERR_PARAM;
    }

    return arkrtos_fs_read_next(pdata, (uint32)len);
}

static int32 arkrtos_installer_file_write(arkrtos_dev_hdr_t *obj, uint8 *pdata, int32 len)
{
    /* The loader ACKs every chunk it has landed so that a *sender* knows to
     * send the next one. A file has no sender to pace and nothing to be told,
     * so the flow byte is dropped and reported as accepted. */
    (void)obj;
    (void)pdata;
    return len;
}

static arkrtos_dev_drv_t arkrtos_installer_file_drv =
{
    arkrtos_installer_file_open,
    arkrtos_installer_file_close,
    arkrtos_installer_file_read,
    arkrtos_installer_file_write,
    0
};

/* Register the shim once and hand back a handle. It serves whichever file
 * arkrtos_fs_open_read() has open - there is exactly one, by design. */
static int32 arkrtos_installer_file_dev(void)
{
    if(arkrtos_installer_file_reg == 0u)
    {
        if(arkrtos_dev_register(ARKRTOS_INSTALLER_FILE_DEV,
                              &arkrtos_installer_file_drv, 0u) != 0)
        {
            return ARKRTOS_INSTALLER_ERR_IO;
        }

        arkrtos_installer_file_reg = 1u;
    }

    return arkrtos_dev_open_internal(ARKRTOS_INSTALLER_FILE_DEV, 0u);
}

/* Read the 256-byte image header through the file stream that is already
 * open, so the header and the rest of the frame share one position. */
static int32 arkrtos_installer_file_hdr(void)
{
    uint32 got = 0u;

    while(got < ARKRTOS_APP_HEADER_SIZE)
    {
        int32 n = arkrtos_fs_read_next((uint8 *)&arkrtos_installer_hdr + got,
                                     (uint32)(ARKRTOS_APP_HEADER_SIZE - got));

        if(n <= 0)
        {
            return ARKRTOS_INSTALLER_ERR_IO;
        }

        got += (uint32)n;
    }

    return 0;
}

static int32 installer_from_file_body(const char *path)
{
    uint32 size = 0u;
    uint32 is_dir = 0u;
    int32 dev;
    int32 r;

    if((path == 0) || (arkrtos_fs_mounted() == 0u))
    {
        return ARKRTOS_LOADER_ERR_PARAM;
    }

    /* Size first: a file that cannot possibly fit is refused before a single
     * byte of it is read, and the report can name the real numbers. */
    if(arkrtos_fs_stat_path(path, &size, &is_dir) != 0)
    {
        ARKRTOS_LOGE("INSTALL", "cannot stat %s (fs err %d)",
                   path, (int)arkrtos_fs_last_error());
        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
        return ARKRTOS_LOADER_ERR_PARAM;
    }

    if(is_dir != 0u)
    {
        ARKRTOS_LOGE("INSTALL", "%s is a directory", path);
        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
        return ARKRTOS_LOADER_ERR_PARAM;
    }

    if((size < ARKRTOS_APP_HEADER_SIZE) || (size > IMAGE_POOL_USABLE_SIZE))
    {
        ARKRTOS_LOGE("INSTALL", "%s is %u B, not an image that fits (%u..%u)",
                   path, (unsigned)size,
                   (unsigned)ARKRTOS_APP_HEADER_SIZE,
                   (unsigned)IMAGE_POOL_USABLE_SIZE);
        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
        return ARKRTOS_LOADER_ERR_SIZE;
    }

    if(arkrtos_fs_open_read(path) != 0)
    {
        ARKRTOS_LOGE("INSTALL", "cannot open %s (fs err %d)",
                   path, (int)arkrtos_fs_last_error());
        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
        return ARKRTOS_LOADER_ERR_PARAM;
    }

    if(arkrtos_installer_file_hdr() != 0)
    {
        ARKRTOS_LOGE("INSTALL", "short read on %s (needs %u B of header)",
                   path, (unsigned)ARKRTOS_APP_HEADER_SIZE);
        (void)arkrtos_fs_close_read();
        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
        return ARKRTOS_LOADER_ERR_SIZE;
    }

    if(arkrtos_installer_hdr.magic != ARKRTOS_APP_MAGIC)
    {
        /* Say it here: an .svcapp does not identify itself by name, and a file
         * that merely looks like one would otherwise be reported deeper as a
         * corrupt header - a cause the operator cannot act on. */
        ARKRTOS_LOGE("INSTALL", "%s: magic %08X, want %08X (not an .svcapp)",
                   path, (unsigned)arkrtos_installer_hdr.magic,
                   (unsigned)ARKRTOS_APP_MAGIC);
        (void)arkrtos_fs_close_read();
        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
        return ARKRTOS_LOADER_ERR_MAGIC;
    }

    dev = arkrtos_installer_file_dev();

    if(dev < 0)
    {
        ARKRTOS_LOGE("INSTALL", "file source device unavailable");
        (void)arkrtos_fs_close_read();
        arkrtos_fault_record(ARKRTOS_FAULT_INSTALLFAIL, arkrtos_current_task_id);
        return ARKRTOS_LOADER_ERR_PARAM;
    }

    /* image_len = the file size: the loader must refuse a frame claiming more
     * than the file actually holds, and must stop at its end. */
    r = arkrtos_installer_load(dev, size);

    (void)arkrtos_dev_close_internal(dev);
    (void)arkrtos_fs_close_read();

    return r;
}

#if defined(ARKRTOS_INSTALLER_HOST_TEST)
/* ------------------------------------------------------------------
 * Host-gate accessors (never compiled into a normal build)
 *
 * Only the pieces a bounded host test cannot reach through the public
 * surface: the receive progress (to start a pass mid-frame and to prove a
 * timeout keeps what it already collected), the header itself, the file
 * shim (only the real loader calls its read/write entries, and the loader
 * is stubbed in the gate), and the fixed-slot one-shot state.
 * ------------------------------------------------------------------ */
void arkrtos_installer_test_reset(void)
{
    uint8 *p = (uint8 *)&arkrtos_installer_hdr;
    uint32 i;

    for(i = 0u; i < ARKRTOS_APP_HEADER_SIZE; i++)
    {
        p[i] = 0u;
    }

    arkrtos_installer_got = 0u;
    arkrtos_installer_fixed_state = ARKRTOS_INSTALLER_FIXED_UNJUDGED;
}

uint32 arkrtos_installer_test_got(void)
{
    return arkrtos_installer_got;
}

const arkrtos_app_header_t *arkrtos_installer_test_hdr(void)
{
    return &arkrtos_installer_hdr;
}

int32 arkrtos_installer_test_file_read(uint8 *pdata, int32 len)
{
    return arkrtos_installer_file_read(&arkrtos_installer_file_obj, pdata, len);
}

int32 arkrtos_installer_test_file_write(uint8 *pdata, int32 len)
{
    return arkrtos_installer_file_write(&arkrtos_installer_file_obj, pdata, len);
}
#endif

/* The acceptance verdict, in one place.
 *
 * The body above returns from a dozen different points (bad path, no volume,
 * bad magic, bad crc, short read, load failure). Wrapping it is what makes
 * "every refusal is recorded with its reason" true by construction instead of
 * true until someone adds a new early return.
 */
int32 arkrtos_installer_from_file(const char *path)
{
    int32 r = installer_from_file_body(path);

#if (ARKRTOS_USE_AUDIT_LOG == 1)
    if(r == 0)
    {
        (void)arkrtos_audit_log_record(ARKRTOS_AUDIT_EV_IMAGE_OK,
                                       (uint32)arkrtos_current_task_id, 0u);
    }
    else
    {
        (void)arkrtos_audit_log_record(ARKRTOS_AUDIT_EV_IMAGE_REFUSE,
                                       (uint32)arkrtos_current_task_id,
                                       (uint32)r);
    }
#endif

    return r;
}

#else   /* INSTALLER_ENABLE == 0 */

int32 arkrtos_installer_init(void)
{
    return 0;
}

int32 arkrtos_installer_run_once(int32 dev, uint32 timeout_ms)
{
    (void)dev;
    (void)timeout_ms;
    return ARKRTOS_LOADER_ERR_PARAM;
}

int32 arkrtos_installer_from_file(const char *path)
{
    (void)path;
    return ARKRTOS_LOADER_ERR_PARAM;
}

#endif
