/**
* @file arkrtos_ldrv.c
* @brief Linux 驱动源码级移植层（shim）—— 总线 / 分配器 / gpiolib / printk
* @details 本文件是 `kernelsrc/linuxshim/include/linux/` 下的头文件的实现侧。设计口径见
*          `arkrtos_ldrv.h` 文件头：源码级兼容、设备树是静态 C 表、只做驱动最
*          常用的那一小撮 API。
*
*          为什么这一层必须自己写（不抄 Linux）：Linux 的这些接口受 GPL 约束，
*          而且它们假定的基础设施（struct device 的 kobject、sysfs、workqueue、
*          中断子系统）在 MCU 档根本不存在；照抄进来只会得到一份"编得过、跑
*          不起来"的骨架。这里的每一处实现都能在 QEMU 上打出读数（见
*          `docs/Linux驱动源码级移植-shim.md` §5）。
*
*          关档（ARKRTOS_USE_LINUX_DRV=0）时整个文件编成空 TU。
*/
#include "arkrtos_ldrv.h"

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/printk.h>
#include <linux/platform_device.h>
#include <linux/gpio.h>
#include <linux/gpio/driver.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/clk.h>
#include <linux/module.h>
#include <linux/interrupt.h>
#include <linux/gpio/consumer.h>
#include <linux/regmap.h>
#include <linux/pinctrl/consumer.h>
#include <linux/dma-mapping.h>
#include <linux/sysfs.h>
#include <linux/debugfs.h>
#include <linux/dmaengine.h>
#include <linux/i2c.h>
#include <linux/iommu.h>
#include <linux/spi.h>
#include "arkrtos_irq.h"
#include "arkrtos_hal.h"     /* ARKRTOS_ENTER_CRITICAL：下半部泵的出队要跟 IRQ 入队互斥 */
#include <stdarg.h>

/* 前置声明：reset() 在文件前部就要查设备表，定义在后面。 */
/* 中断域计数器：request_threaded_irq 在节八就用到触发类型计数，
 * 定义写在节八点五（tentative definition，与下面的定义合为一处）。 */
static u32 s_irq_type_missing;
static uint32 s_devices_used(void);
/* 属性表的卸载在 devres 回卷里最先跑，实现放在文末第十节（同 pool 的做法）。 */
static void ldrv_sysfs_release(struct device *dev);
static void ldrv_sysfs_forced_clear(void);
/* debugfs 的表在 reset() 里清空（全局表，不属于任何设备）。 */
static void ldrv_debugfs_clear_all(void);
/* debugfs 的递归摘除要用前缀判定，定义在节末，先声明。 */
static int32 ldrv_str_prefix(const char *name, const char *prefix, uint32 plen);
/* dmaengine 的引擎/描述符表在 reset() 里清空（全局表，不属于任何设备）。 */
static void ldrv_dmaeng_clear_all(void);
/* I2C 的适配器/客户端/驱动表同理（第十三节）。 */
void arkrtos_ldrv_i2c_reset(void);
/* IOMMU 的域/设备表同理（第十四节）。 */
void arkrtos_ldrv_iommu_reset(void);
/* SPI 的控制器/设备/驱动表（第十五节）。 */
void arkrtos_ldrv_spi_reset(void);
/* irq domain / desc 表（第八点五节）。 */
static void ldrv_irq_domain_reset(void);
/* 触发类型翻译（第八点五节）；request_irq 在它之前，先声明。 */
static unsigned int ldrv_trigger_type(unsigned long flags);
/* sysfs 属性页的设备枚举表：平台设备在 s_devs 里，i2c 等非平台设备的属性
 * 只能靠 sysfs_create_file() 时指名登记（见第十六节）。表在 reset() 里清空，
 * 所以声明放在文件前部。 */
#define ARK_LDRV_SYSFS_OWNER_MAX 8u
static struct device *s_sysfs_owner[ARK_LDRV_SYSFS_OWNER_MAX];
static uint32 s_sysfs_owner_used;

/* ============================================================
 * 一、控制台：printf 与钩子
 * ============================================================ */

#define LDRV_LINE_MAX 160

static arkrtos_ldrv_console_fn s_console;
static char    s_line[LDRV_LINE_MAX];
static uint32  s_line_len;

/* 输出汇：默认是行缓冲（printk 走控制台）；`sysfs_emit()` 这类「格式化到
 * 调用者缓冲区」的 API 临时把汇指到外部页上（Linux 侧就是 PAGESIZE 的
 * 属性页）。之所以做加法而不是再写一份格式化器：两份必然分叉，一份
 * 支持的格式子集才是「驱动源码原样编进来」真正验证到的东西。
 * `s_out_ovf` 记「写满被丢过」—— 返回值已经表达了长度，这个位只是给
 * sysfs_emit_at 的边界判断留个痕迹，不对外部行为做手脚。 */
static char   *s_out_buf;
static uint32  s_out_cap;
static uint32  s_out_len;
static uint32  s_out_ovf;

static void ldrv_putc(char c)
{
    if (s_out_buf) {
        if (s_out_len + 1u < s_out_cap) {
            s_out_buf[s_out_len++] = c;
        } else {
            s_out_ovf = 1u;
        }
        return;
    }
    if (s_line_len + 1u < LDRV_LINE_MAX) {
        s_line[s_line_len++] = c;
    }
}

static void ldrv_putc_cstr(const char *s)
{
    if (!s) {
        s = "(null)";
    }
    while (*s) {
        ldrv_putc(*s++);
    }
}

static uint32 ldrv_cstr_len(const char *s)
{
    uint32 n = 0u;

    if (!s) {
        return 0u;
    }
    while (s[n]) {
        n++;
    }
    return n;
}

void arkrtos_ldrv_console_set(arkrtos_ldrv_console_fn fn)
{
    s_console = fn;
}

/* 把无符号整数按 base 旋成字符串（不补零），返回长度；缓冲区不足时截断，
 * 绝不越界。cap 含结尾 NUL。 */
static uint32 ldrv_utoa(char *buf, uint32 cap, arkrtos_uptr_t v,
                        uint32 base, int32 uppercase)
{
    char tmp[24];
    uint32 n = 0u;
    uint32 i = 0u;
    const char *digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";

    if (!buf || cap < 2u || base < 2u || base > 16u) {
        if (buf && cap > 0u) {
            buf[0] = '\0';
        }
        return 0u;
    }
    if (v == 0u) {
        buf[0] = '0';
        buf[1] = '\0';
        return 1u;
    }
    while (v != 0u && n < sizeof(tmp)) {
        tmp[n++] = digits[(uint32)(v % base)];
        v /= base;
    }
    while (i < n && (i + 1u) < cap) {
        buf[i] = tmp[n - 1u - i];
        i++;
    }
    buf[i] = '\0';
    return i;
}

/* 64 位版：`%llu`/`%llx` 与 `debugfs_create_u64/x64` 都要它。与 32 位版同
 * 口径（不补零、缓冲区不足截断、cap 含 NUL），只是余数用 64 位除。 */
static uint32 ldrv_utoa64(char *buf, uint32 cap, u64 v, uint32 base,
                          int32 uppercase)
{
    char tmp[24];
    uint32 n = 0u;
    uint32 i = 0u;
    const char *digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";

    if (!buf || cap < 2u || base < 2u || base > 16u) {
        if (buf && cap > 0u) {
            buf[0] = '\0';
        }
        return 0u;
    }
    if (v == 0u) {
        buf[0] = '0';
        buf[1] = '\0';
        return 1u;
    }
    while (v != 0u && n < sizeof(tmp)) {
        tmp[n++] = digits[(uint32)(v % (u64)base)];
        v /= (u64)base;
    }
    while (i < n && (i + 1u) < cap) {
        buf[i] = tmp[n - 1u - i];
        i++;
    }
    buf[i] = '\0';
    return i;
}

/* 补位：把整段已渲染好的内容按 width 补齐（空格或零）。sign 可为 "-" / "0x"
 * 这类前缀，宽度算的是**整段**（含前缀），与 printf 一致。 */
static void ldrv_emit_padded(const char *sign, const char *body, uint32 width,
                             uint32 zpad, uint32 left)
{
    uint32 body_len = ldrv_cstr_len(body);
    uint32 total = body_len + ldrv_cstr_len(sign);

    if (left || !zpad) {
        uint32 have = total;
        if (!left) {
            while (have < width) { ldrv_putc(' '); have++; }
        }
        if (sign) {
            ldrv_putc_cstr(sign);
        }
        ldrv_putc_cstr(body);
        have = total;
        if (left) {
            while (have < width) { ldrv_putc(' '); have++; }
        }
        return;
    }
    /* 零填充：前缀先出，零补在前缀与数字之间（%08d 的 -5 → -0000005）。 */
    if (sign) {
        ldrv_putc_cstr(sign);
    }
    while (total < width) { ldrv_putc('0'); total++; }
    ldrv_putc_cstr(body);
}

/* 支持子集：%[0|-][宽度]{s,d,i,u,x,X,p,c,%%} 与 l 长度修饰（仅用于整型）。
 * 为什么要有宽度：Linux 驱动满地把寄存器打成 `%08x`，不支持就等于"照抄的
 * 驱动源码改不了、编出来的日志也读不了"。这里不支持浮点与 `%*`。 */
static void ldrv_vformat(const char *fmt, va_list ap)
{
    char buf[32];

    while (*fmt) {
        uint32 zpad, left, width;
        char sign[3];

        if (*fmt != '%') {
            ldrv_putc(*fmt++);
            continue;
        }
        fmt++;
        zpad = 0u;
        left = 0u;
        width = 0u;
        sign[0] = '\0';
        sign[1] = '\0';
        sign[2] = '\0';

        while (*fmt == '0' || *fmt == '-') {
            if (*fmt == '0') {
                zpad = 1u;
            } else {
                left = 1u;
            }
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = (width * 10u) + (uint32)(*fmt - '0');
            fmt++;
        }
        if (zpad && left) {
            zpad = 0u;   /* 左对齐不再吃零填充，与 printf 一致 */
        }

        switch (*fmt) {
        case 's': {
            const char *sv = va_arg(ap, const char *);
            if (!sv) {
                sv = "(null)";
            }
            ldrv_emit_padded(0, sv, width, 0u, left);
            break;
        }
        case 'd':
        case 'i': {
            int32 v = (int32)va_arg(ap, int);
            if (v < 0) {
                sign[0] = '-';
                ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)(-(long long)v), 10u, 0);
            } else {
                ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)v, 10u, 0);
            }
            ldrv_emit_padded(sign, buf, width, zpad, left);
            break;
        }
        case 'u':
            ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)va_arg(ap, unsigned int), 10u, 0);
            ldrv_emit_padded(0, buf, width, zpad, left);
            break;
        case 'x':
            ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)va_arg(ap, unsigned int), 16u, 0);
            ldrv_emit_padded(0, buf, width, zpad, left);
            break;
        case 'X':
            ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)va_arg(ap, unsigned int), 16u, 1);
            ldrv_emit_padded(0, buf, width, zpad, left);
            break;
        case 'p':
            ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)va_arg(ap, void *), 16u, 0);
            ldrv_emit_padded("0x", buf, width, zpad, left);
            break;
        case 'c':
            buf[0] = (char)va_arg(ap, int);
            buf[1] = '\0';
            ldrv_emit_padded(0, buf, width, zpad, left);
            break;
        case 'l':
            fmt++;
            if (*fmt == 'l') {
                /* `%lld/%llu/%llx/%llX`：64 位统计量在 32 位目标上是常态
                 * （`debugfs_create_u64` 的读法就是 `%llu\n`）。 */
                u64 v64;
                long long sv64;

                fmt++;
                if (!*fmt) {
                    ldrv_putc('%');
                    ldrv_putc('l');
                    ldrv_putc('l');
                    return;
                }
                if (*fmt == 'd' || *fmt == 'i') {
                    sv64 = va_arg(ap, long long);
                    if (sv64 < 0) {
                        sign[0] = '-';
                        ldrv_utoa64(buf, sizeof(buf),
                                    (u64)(0u - (unsigned long long)sv64), 10u, 0);
                    } else {
                        ldrv_utoa64(buf, sizeof(buf), (u64)sv64, 10u, 0);
                    }
                    ldrv_emit_padded(sign, buf, width, zpad, left);
                } else if (*fmt == 'u') {
                    v64 = (u64)va_arg(ap, unsigned long long);
                    ldrv_utoa64(buf, sizeof(buf), v64, 10u, 0);
                    ldrv_emit_padded(0, buf, width, zpad, left);
                } else if (*fmt == 'x') {
                    v64 = (u64)va_arg(ap, unsigned long long);
                    ldrv_utoa64(buf, sizeof(buf), v64, 16u, 0);
                    ldrv_emit_padded(0, buf, width, zpad, left);
                } else if (*fmt == 'X') {
                    v64 = (u64)va_arg(ap, unsigned long long);
                    ldrv_utoa64(buf, sizeof(buf), v64, 16u, 1);
                    ldrv_emit_padded(0, buf, width, zpad, left);
                } else {
                    ldrv_putc('%');
                    ldrv_putc('l');
                    ldrv_putc('l');
                    ldrv_putc(*fmt);
                }
                break;
            }
            if (!*fmt) {
                ldrv_putc('%');
                ldrv_putc('l');
                return;
            }
            if (*fmt == 'd') {
                long v = va_arg(ap, long);
                if (v < 0) {
                    sign[0] = '-';
                    ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)(-(long long)v), 10u, 0);
                } else {
                    ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)v, 10u, 0);
                }
                ldrv_emit_padded(sign, buf, width, zpad, left);
            } else if (*fmt == 'u') {
                ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)va_arg(ap, unsigned long), 10u, 0);
                ldrv_emit_padded(0, buf, width, zpad, left);
            } else if (*fmt == 'x') {
                ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)va_arg(ap, unsigned long), 16u, 0);
                ldrv_emit_padded(0, buf, width, zpad, left);
            } else if (*fmt == 'X') {
                ldrv_utoa(buf, sizeof(buf), (arkrtos_uptr_t)va_arg(ap, unsigned long), 16u, 1);
                ldrv_emit_padded(0, buf, width, zpad, left);
            } else {
                ldrv_putc('%');
                ldrv_putc('l');
                ldrv_putc(*fmt);
            }
            break;
        case '%':
            ldrv_putc('%');
            break;
        case '\0':
            ldrv_putc('%');
            return;
        default:
            ldrv_putc('%');
            ldrv_putc(*fmt);
            break;
        }
        if (*fmt) {
            fmt++;
        }
    }
}

/* 行尾收口：恰好一个换行（fmt 自带就不补），然后一次交给钩子 —— 一次格式化
 * 一次输出，避免半行被别的任务插进来（QEMU 控制台是轮询输出，插进去就断行）。*/
static uint32 ldrv_flush(void)
{
    uint32 written = s_line_len;

    if (s_console) {
        if (s_line_len == 0u || s_line[s_line_len - 1u] != '\n') {
            if (s_line_len + 1u < LDRV_LINE_MAX) {
                s_line[s_line_len++] = '\n';
            }
        }
        s_line[s_line_len] = '\0';
        s_console(s_line);
    }
    return written;
}

int arkrtos_ldrv_printf(const char *fmt, ...)
{
    va_list ap;
    uint32 written;

    s_line_len = 0u;
    if (!fmt) {
        return 0;
    }
    va_start(ap, fmt);
    ldrv_vformat(fmt, ap);
    va_end(ap);
    written = ldrv_flush();
    return (int)written;
}

int arkrtos_ldrv_dev_printf(const char *name, const char *fmt, ...)
{
    va_list ap;
    uint32 written;

    s_line_len = 0u;
    if (!name) {
        name = "(unnamed)";
    }
    if (!fmt) {
        return 0;
    }
    ldrv_putc_cstr(name);
    ldrv_putc(':');
    ldrv_putc(' ');
    va_start(ap, fmt);
    ldrv_vformat(fmt, ap);
    va_end(ap);
    written = ldrv_flush();
    return (int)written;
}

/* ============================================================
 * 二、静态 arena：kmalloc / kzalloc / kfree
 * ============================================================ */

typedef struct {
    uint32 size;   /* 载荷字节数（不含块头） */
    uint32 used;   /* 0 = 空闲，1 = 已分配 */
} ldrv_blk_t;

#define LDRV_BLK_HDR  ((uint32)sizeof(ldrv_blk_t))
#define LDRV_ALIGN    8u
#define LDRV_SPLIT_MIN 16u    /* 余量小于这个就不拆（拆了也放不下头） */

static uint32 s_heap[(ARKRTOS_LDRV_HEAP_BYTES + 3u) / 4u]
    __attribute__((aligned(LDRV_ALIGN)));

static uint32 s_heap_used;
static uint32 s_heap_peak;
static uint32 s_heap_fail;

static uint32 ldrv_align_up(uint32 v)
{
    return (v + (LDRV_ALIGN - 1u)) & ~(LDRV_ALIGN - 1u);
}

static uint8 *ldrv_heap_base(void)
{
    return (uint8 *)s_heap;
}

static void ldrv_pool_forced_clear(void);
static int32 ldrv_irq_ledger_reset(void);

int32 arkrtos_ldrv_reset(void)
{
    ldrv_blk_t *blk;

    if (s_devices_used() != 0u) {
        return ARKRTOS_LDRV_ERR_STATE;
    }
    blk = (ldrv_blk_t *)ldrv_heap_base();
    blk->size = (uint32)sizeof(s_heap) - LDRV_BLK_HDR;
    blk->used = 0u;
    s_heap_used = 0u;
    s_heap_peak = 0u;
    s_heap_fail = 0u;
    s_line_len = 0u;
    s_console = (arkrtos_ldrv_console_fn)0;
    ldrv_pool_forced_clear();
    ldrv_sysfs_forced_clear();
    s_sysfs_owner_used = 0u;
    ldrv_debugfs_clear_all();
    ldrv_dmaeng_clear_all();
    arkrtos_ldrv_i2c_reset();
    arkrtos_ldrv_spi_reset();
    arkrtos_ldrv_iommu_reset();
    ldrv_irq_domain_reset();
    /* 中断申请表也归这一层：不跟着复位的话，`irq_requests`/`irq_thread_*`
     * 这些"账本读数"会把上一个用例（或上一次板级初始化）的累计值带进
     * 下一轮，读数与 live 数对不上。守卫与设备表同口径：还有活着的 action
     * 就拒绝复位，绝不静默丢一条挂着处理器的线。 */
    {
        int32 irc = ldrv_irq_ledger_reset();

        if (irc != ARKRTOS_LDRV_OK) {
            return irc;
        }
    }
    return ARKRTOS_LDRV_OK;
}

static void *ldrv_alloc(uint32 size, uint32 zero)
{
    uint8 *p = ldrv_heap_base();
    uint8 *end = p + sizeof(s_heap);

    if (size == 0u) {
        return (void *)0;
    }
    size = ldrv_align_up(size);

    while (p + LDRV_BLK_HDR <= end) {
        ldrv_blk_t *blk = (ldrv_blk_t *)p;

        if (blk->used == 0u) {
            if (blk->size >= size) {
                uint32 rest = blk->size - size;

                if (rest >= LDRV_SPLIT_MIN) {
                    ldrv_blk_t *next = (ldrv_blk_t *)(p + LDRV_BLK_HDR + size);
                    next->size = rest - LDRV_BLK_HDR;
                    next->used = 0u;
                    blk->size = size;
                }
                blk->used = 1u;
                s_heap_used += blk->size + LDRV_BLK_HDR;
                if (s_heap_used > s_heap_peak) {
                    s_heap_peak = s_heap_used;
                }
                if (zero) {
                    uint32 i;
                    uint8 *payload = p + LDRV_BLK_HDR;
                    for (i = 0u; i < blk->size; i++) {
                        payload[i] = 0u;
                    }
                }
                return p + LDRV_BLK_HDR;
            }
        }
        p += LDRV_BLK_HDR + blk->size;
    }

    s_heap_fail++;
    return (void *)0;
}

void *kmalloc(arkrtos_uptr_t size, u32 flags)
{
    (void)flags;
    if (size > (arkrtos_uptr_t)sizeof(s_heap)) {
        s_heap_fail++;
        return (void *)0;
    }
    return ldrv_alloc((uint32)size, 0u);
}

void *kzalloc(arkrtos_uptr_t size, u32 flags)
{
    (void)flags;
    if (size > (arkrtos_uptr_t)sizeof(s_heap)) {
        s_heap_fail++;
        return (void *)0;
    }
    return ldrv_alloc((uint32)size, 1u);
}

void kfree(const void *ptr)
{
    uint8 *p = ldrv_heap_base();
    uint8 *end = p + sizeof(s_heap);

    if (!ptr) {
        return;
    }
    while (p + LDRV_BLK_HDR <= end) {
        ldrv_blk_t *blk = (ldrv_blk_t *)p;

        if ((const void *)(p + LDRV_BLK_HDR) == ptr) {
            if (blk->used == 0u) {
                return;   /* 重复释放：一个字节都不动 */
            }
            blk->used = 0u;
            s_heap_used -= blk->size + LDRV_BLK_HDR;

            /* 向后合并 */
            {
                uint8 *n = p + LDRV_BLK_HDR + blk->size;
                while (n + LDRV_BLK_HDR <= end) {
                    ldrv_blk_t *nb = (ldrv_blk_t *)n;
                    if (nb->used != 0u) {
                        break;
                    }
                    blk->size += LDRV_BLK_HDR + nb->size;
                    n = p + LDRV_BLK_HDR + blk->size;
                }
            }
            /* 向前合并 */
            {
                uint8 *q = ldrv_heap_base();
                while (q + LDRV_BLK_HDR <= p) {
                    ldrv_blk_t *qb = (ldrv_blk_t *)q;
                    uint8 *nq = q + LDRV_BLK_HDR + qb->size;
                    if (nq == p && qb->used == 0u) {
                        qb->size += LDRV_BLK_HDR + blk->size;
                        break;
                    }
                    q = nq;
                }
            }
            return;
        }
        p += LDRV_BLK_HDR + blk->size;
    }
}

/* ============================================================
 * 三、devres：devm_kzalloc / 探测失败逆序回卷
 * ============================================================ */

void *devm_kzalloc(struct device *dev, arkrtos_uptr_t size, u32 flags)
{
    void *p;

    if (!dev) {
        return (void *)0;
    }
    p = kzalloc(size, flags);
    if (!p) {
        return (void *)0;
    }
    if (dev->res_used >= ARK_LDRV_DEVRES_MAX) {
        kfree(p);
        return (void *)0;
    }
    dev->res[dev->res_used].ptr = p;
    dev->res_used++;
    return p;
}

void devm_kfree(struct device *dev, void *ptr)
{
    uint32 i;

    if (!dev || !ptr) {
        return;
    }
    for (i = 0u; i < dev->res_used; i++) {
        if (dev->res[i].ptr == ptr) {
            uint32 j;
            for (j = i + 1u; j < dev->res_used; j++) {
                dev->res[j - 1u].ptr = dev->res[j].ptr;
            }
            dev->res_used--;
            kfree(ptr);
            return;
        }
    }
    /* 不在登记表里的指针：不属于 devm_，拒绝（不 free 别人的内存） */
}

/* 前向声明：定义在“八、中断”一节，释放顺序是「先摘中断、再放内存」——
 * 反过来的话处理器可能拿着已经 free 的 dev_id 跑（中断随时会来）。 */
void arkrtos_ldrv_devres_release_irq(struct device *dev);
void arkrtos_ldrv_devres_release_gpiod(struct device *dev);
void arkrtos_ldrv_devres_release_gpiod_array(struct device *dev);
void arkrtos_ldrv_devres_release_clk(struct device *dev);
void arkrtos_ldrv_devres_release_pool(struct device *dev);

static void ldrv_devres_release_dma(struct device *dev);

void arkrtos_ldrv_devres_release_all(struct device *dev)
{
    if (!dev) {
        return;
    }
    /* 属性表排最前：它是用户态的入口（`cat`/`echo` 的替身），设备要走了
     * 还留着入口，下一次窗口期就会回调到已经卸载的驱动上。 */
    ldrv_sysfs_release(dev);
    /* 再放 GPIO 描述符、再摘中断，最后才是堆内存：两个回调都可能碰到驱动
     * 自己的上下文，必须都排在 kfree 之前。 */
    arkrtos_ldrv_devres_release_gpiod_array(dev);
    arkrtos_ldrv_devres_release_gpiod(dev);
    arkrtos_ldrv_devres_release_clk(dev);
    /* 池要排在中断之前：池里的块是板级一致性内存，设备还在收中断时就把块
     * 退回分配器，等于给处理器一个随时会被别人复用的缓冲区。 */
    arkrtos_ldrv_devres_release_pool(dev);
    arkrtos_ldrv_devres_release_irq(dev);
    ldrv_devres_release_dma(dev);
    while (dev->res_used > 0u) {
        dev->res_used--;
        kfree(dev->res[dev->res_used].ptr);
        dev->res[dev->res_used].ptr = (void *)0;
    }
}

u32 arkrtos_ldrv_devres_used(const struct device *dev)
{
    return dev ? dev->res_used : 0u;
}

/* ============================================================
 * 四、设备树（静态 C 表）
 * ============================================================ */

static const struct ldrv_property *of_lookup(const struct device_node *np,
                                             const char *propname)
{
    uint32 i;

    if (!np || !propname) {
        return (const struct ldrv_property *)0;
    }
    for (i = 0u; i < np->nprops; i++) {
        const char *n = np->props[i].name;
        const char *q = propname;
        if (!n) {
            continue;
        }
        while (*n && *n == *q) {
            n++;
            q++;
        }
        if (*n == '\0' && *q == '\0') {
            return &np->props[i];
        }
    }
    return (const struct ldrv_property *)0;
}

int of_property_read_u32_index(const struct device_node *np, const char *propname,
                               u32 index, u32 *out_value)
{
    const struct ldrv_property *prop = of_lookup(np, propname);
    const u32 *cells;

    if (!out_value) {
        return -EINVAL;
    }
    if (!prop || !prop->value) {
        return -EINVAL;
    }
    if ((index + 1u) * 4u > prop->len) {
        return -EOVERFLOW;
    }
    cells = (const u32 *)prop->value;
    *out_value = cells[index];
    return 0;
}

int of_property_read_u32(const struct device_node *np, const char *propname,
                         u32 *out_value)
{
    return of_property_read_u32_index(np, propname, 0u, out_value);
}

bool of_property_read_bool(const struct device_node *np, const char *propname)
{
    return of_lookup(np, propname) ? true : false;
}

const char *of_node_full_name(const struct device_node *np)
{
    return np && np->name ? np->name : "(null)";
}

static int of_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* `compatible` 在静态 C 表里是**单个**字符串（`struct device_node` 只有一个
 * 指针，表达不了 Linux 那种"一个节点按优先级列多个兼容串"的列表）。所以这里
 * 做**整串精确比较**，绝不按逗号切分 —— 逗号是 `vendor,device` 内部的分隔符，
 * 按它切会把 "fsl,imx6ul-gpio" 切成 "fsl" 与 "imx6ul-gpio"，于是永远匹配不上。
 * 第一版就是按逗号切的，宿主用例 test_ldrv_host.c 当场抓到；这一条在目标上
 * 之所以没暴露，是因为板级的 platform 设备名恰好与驱动名相同，走的是 name
 * 匹配那条兜底。边界与对策见 docs/Linux驱动源码级移植-shim.md：
 * 需要匹配多个兼容串时，在驱动侧写多条 of_device_id；板级按最高优先级填一条。 */
static int of_compatible_has(const char *list, const char *want)
{
    if (!list || !want) {
        return 0;
    }
    return of_strcmp(list, want) == 0;
}

const struct of_device_id *of_match_device(const struct of_device_id *matches,
                                           const struct device_node *np)
{
    const struct of_device_id *m;

    if (!matches) {
        return (const struct of_device_id *)0;
    }
    for (m = matches; m->compatible || m->name[0]; m++) {
        if (!np) {
            continue;
        }
        if (m->compatible && of_compatible_has(np->compatible, m->compatible)) {
            return m;
        }
        if (!m->compatible && m->name[0] && np->name && of_strcmp(np->name, m->name) == 0) {
            return m;
        }
    }
    return (const struct of_device_id *)0;
}

/* ============================================================
 * 五、platform 总线
 * ============================================================ */

static struct platform_device *s_devs[ARKRTOS_LDRV_MAX_DEV];
static uint32 s_devs_used;

static bool ldrv_dev_in_s_devs(const struct device *dev)
{
    uint32 i;

    for (i = 0u; i < s_devs_used; i++) {
        if ((const struct device *)s_devs[i] == dev) {
            return true;
        }
    }
    return false;
}

/* 非平台设备（i2c 客户端等）建了属性就登记进 owner 表，/sys 才列得出来。
 * 按指针去重；表满时不假装记住了 —— 宁可少列一个设备，也不越界写。 */
static void ldrv_sysfs_note_owner(struct device *dev)
{
    uint32 i;

    if (!dev || ldrv_dev_in_s_devs(dev)) {
        return;
    }
    for (i = 0u; i < s_sysfs_owner_used; i++) {
        if (s_sysfs_owner[i] == dev) {
            return;
        }
    }
    if (s_sysfs_owner_used >= ARK_LDRV_SYSFS_OWNER_MAX) {
        return;
    }
    s_sysfs_owner[s_sysfs_owner_used++] = dev;
}

/* 设备不再持有任何属性时把它从 /sys 的 owner 表里摘掉。不摘的话，一个
 * 已经注销的设备会一直出现在 /sys/devices 里 —— 那是「列出了一个不存在
 * 的设备」；i2c 客户端的池槽还会被下一次 i2c_new_device() 复用，那就成了
 * 把别的设备的属性挂到旧名字下。 */
static void ldrv_sysfs_drop_owner(struct device *dev)
{
    uint32 i;

    if (!dev || dev->sysfs_used != 0u) {
        return;
    }
    for (i = 0u; i < s_sysfs_owner_used; i++) {
        if (s_sysfs_owner[i] == dev) {
            uint32 j;

            for (j = i + 1u; j < s_sysfs_owner_used; j++) {
                s_sysfs_owner[j - 1u] = s_sysfs_owner[j];
            }
            s_sysfs_owner_used--;
            s_sysfs_owner[s_sysfs_owner_used] = (struct device *)0;
            return;
        }
    }
}
static struct platform_driver *s_drvs[ARKRTOS_LDRV_MAX_DRV];
static uint32 s_drvs_used;
static uint32 s_probed;
static uint32 s_probe_failed;
static const char *s_last_error = "";

static uint32 s_devices_used(void)
{
    return s_devs_used;
}

const char *arkrtos_ldrv_last_error(void)
{
    return s_last_error;
}

int platform_device_register(struct platform_device *pdev)
{
    uint32 i;

    if (!pdev || !pdev->name) {
        s_last_error = "platform_device_register: null";
        return -EINVAL;
    }
    if (s_devs_used >= ARKRTOS_LDRV_MAX_DEV) {
        s_last_error = "platform_device_register: table full";
        return -ENOMEM;
    }
    for (i = 0u; i < s_devs_used; i++) {
        if (s_devs[i] == pdev) {
            s_last_error = "platform_device_register: already registered";
            return -EBUSY;
        }
    }
    /* 名字：板级若已给 dev.init_name（Linux 的 "name.id" 形态），**不许覆盖** ——
     * 覆盖掉之后 5 路 GPIO 控制器会都叫 "imx6ul-gpio"，读数就分不清是谁打的。
     * 板级没给时退回平台名（此时与 Linux 的 dev_set_name 不同：本层不做
     * 名字拼接的堆分配，见 docs/Linux驱动源码级移植-shim.md 的边界）。 */
    if (!pdev->dev.init_name) {
        pdev->dev.init_name = pdev->name;
    }
    pdev->dev.pdev = pdev;
    /* 32 位平台设备在 Linux 上由板级/arch 给 dma_mask 与 32 位一致性掩码；
     * 本层同口径补上默认值（板级若已自己设过就不覆盖），否则驱动的
     * dma_set_mask() 会像 Linux 一样回 -EIO —— 那是真实行为，不是本层的怪癖。 */
    if (!pdev->dev.dma_mask) {
        pdev->dev.dma_mask = &pdev->dev.dma_mask_store;
    }
    if (pdev->dev.coherent_dma_mask == (u64)0) {
        pdev->dev.coherent_dma_mask = DMA_BIT_MASK(32);
    }
    pdev->probed = 0u;
    s_devs[s_devs_used++] = pdev;
    return 0;
}

static struct platform_driver *ldrv_match(struct platform_device *pdev);

/* 解绑一台已探测成功的设备：先 `driver->remove()`，再放掉 devres。
 *
 * 顺序不能反 —— Linux 的 `device_release_driver()` 就是 remove 在前：驱动在
 * remove 里往往还要用到 probe 时 `devm_kzalloc()` 出来的私有结构（本层的
 * `stm32_gpio_unwind()` 要拿 `ctl->banks[]` 摘 chip），devres 先放掉就是
 * use-after-free。设备注销与驱动注销共用这一段。
 *
 * 解绑后 `probed` 回 0：设备还在总线上，驱动再次注册时它应该被重新探测
 * （Linux 同义）。探测失败的设备（probed=2）没有 bind 过，这里不碰它。 */
static void ldrv_device_unbind(struct platform_device *pdev)
{
    struct platform_driver *drv;

    if (pdev->probed != 1u) {
        return;
    }
    drv = ldrv_match(pdev);
    if ((drv != (struct platform_driver *)0) &&
        (drv->remove != (int (*)(struct platform_device *))0)) {
        (void)drv->remove(pdev);
    }
    arkrtos_ldrv_devres_release_all(&pdev->dev);
    pdev->probed = 0u;
    if (s_probed > 0u) {
        s_probed--;
    }
}

void platform_device_unregister(struct platform_device *pdev)
{
    uint32 i;

    for (i = 0u; i < s_devs_used; i++) {
        if (s_devs[i] == pdev) {
            uint32 j;
            /* 先解绑（driver->remove + devres 回收），再摘出设备表：Linux 的
             * `device_unregister()` 也走 `device_release_driver()`。少了这一步，
             * 「板级卸载控制器」会把 11 个 gpio_chip 和一个 irq_domain 留在
             * 账本里，而设备已经不在了 —— 没有任何后续路径能再回收它们，
             * 下一次加载同一块板子只会拿到 -ENOSPC/-EBUSY。 */
            ldrv_device_unbind(pdev);
            for (j = i + 1u; j < s_devs_used; j++) {
                s_devs[j - 1u] = s_devs[j];
            }
            s_devs_used--;
            if (pdev->probed == 2u) {
                s_probe_failed--;
            }
            pdev->probed = 0u;
            return;
        }
    }
}

struct platform_device *to_platform_device(struct device *dev)
{
    return dev ? dev->pdev : (struct platform_device *)0;
}

int platform_driver_register(struct platform_driver *drv)
{
    uint32 i;

    if (!drv || !drv->probe) {
        s_last_error = "platform_driver_register: no probe";
        return -EINVAL;
    }
    if (s_drvs_used >= ARKRTOS_LDRV_MAX_DRV) {
        s_last_error = "platform_driver_register: table full";
        return -ENOMEM;
    }
    for (i = 0u; i < s_drvs_used; i++) {
        if (s_drvs[i] == drv) {
            s_last_error = "platform_driver_register: already registered";
            return -EBUSY;
        }
    }
    s_drvs[s_drvs_used++] = drv;
    return 0;
}

void platform_driver_unregister(struct platform_driver *drv)
{
    uint32 i;

    /* 先解绑它接管的设备（Linux: driver_unregister → 总线上每台设备
     * device_release_driver）。不解绑的话，驱动从表里消失而它 probe 出来的
     * chip/域还挂着：`probe_all()` 再也找不到驱动认领这些设备，资源没人回收。 */
    for (i = 0u; i < s_devs_used; i++) {
        if ((s_devs[i]->probed == 1u) && (ldrv_match(s_devs[i]) == drv)) {
            ldrv_device_unbind(s_devs[i]);
        }
    }
    for (i = 0u; i < s_drvs_used; i++) {
        if (s_drvs[i] == drv) {
            uint32 j;
            for (j = i + 1u; j < s_drvs_used; j++) {
                s_drvs[j - 1u] = s_drvs[j];
            }
            s_drvs_used--;
            return;
        }
    }
}

static struct platform_driver *ldrv_match(struct platform_device *pdev)
{
    uint32 i;

    for (i = 0u; i < s_drvs_used; i++) {
        struct platform_driver *drv = s_drvs[i];

        if (drv->of_match_table && pdev->dev.of_node) {
            if (of_match_device(drv->of_match_table, pdev->dev.of_node)) {
                return drv;
            }
        }
        if (drv->name && pdev->name && of_strcmp(drv->name, pdev->name) == 0) {
            return drv;
        }
    }
    return (struct platform_driver *)0;
}

int32 arkrtos_ldrv_probe_all(void)
{
    uint32 i;

    for (i = 0u; i < s_devs_used; i++) {
        struct platform_device *pdev = s_devs[i];
        struct platform_driver *drv;
        int rc;

        if (pdev->probed != 0u) {
            continue;   /* 已探测过：不重复写寄存器 */
        }
        drv = ldrv_match(pdev);
        if (!drv) {
            continue;   /* 没有驱动认领：留待下一次（驱动后注册） */
        }
        rc = drv->probe(pdev);
        if (rc == 0) {
            pdev->probed = 1u;
            s_probed++;
        } else {
            pdev->probed = 2u;
            s_probe_failed++;
            arkrtos_ldrv_devres_release_all(&pdev->dev);
            s_last_error = "probe failed";
            arkrtos_ldrv_printf("[ldrv] %s: probe failed rc=%d", pdev->name, rc);
        }
    }
    return ARKRTOS_LDRV_OK;
}

const struct resource *platform_get_resource(struct platform_device *pdev,
                                             u32 type, u32 num)
{
    u32 i;
    u32 seen = 0u;

    if (!pdev || !pdev->resource) {
        return (const struct resource *)0;
    }
    for (i = 0u; i < pdev->num_resources; i++) {
        if ((pdev->resource[i].flags & type) == type) {
            if (seen == num) {
                return &pdev->resource[i];
            }
            seen++;
        }
    }
    return (const struct resource *)0;
}

int platform_get_irq(struct platform_device *pdev, u32 num)
{
    const struct resource *res = platform_get_resource(pdev, IORESOURCE_IRQ, num);

    if (!res) {
        return -ENXIO;
    }
    return (int)res->start;
}

void __iomem *devm_ioremap_resource(struct device *dev, const struct resource *res)
{
    void *p;

    if (!dev || !res) {
        return (void __iomem *)(arkrtos_uptr_t)-EINVAL;
    }
    if ((res->flags & IORESOURCE_MEM) == 0u || res->end < res->start) {
        return (void __iomem *)(arkrtos_uptr_t)-EINVAL;
    }
    /* 记账：把"这个设备用过这块 MMIO"记进 devres，卸载时能打印/核对。
     * 物理地址直访（A7 的 MMIO 恒等映射），所以返回值就是 start。 */
    p = kzalloc(sizeof(struct resource), GFP_KERNEL);
    if (!p) {
        return (void __iomem *)(arkrtos_uptr_t)-ENOMEM;
    }
    *(struct resource *)p = *res;
    if (dev->res_used >= ARK_LDRV_DEVRES_MAX) {
        kfree(p);
        return (void __iomem *)(arkrtos_uptr_t)-ENOMEM;
    }
    dev->res[dev->res_used].ptr = p;
    dev->res_used++;
    return (void __iomem *)res->start;
}

void __iomem *devm_platform_ioremap_resource(struct platform_device *pdev, u32 index)
{
    const struct resource *res;

    if (!pdev) {
        return (void __iomem *)(arkrtos_uptr_t)-EINVAL;
    }
    res = platform_get_resource(pdev, IORESOURCE_MEM, index);
    if (!res) {
        return (void __iomem *)(arkrtos_uptr_t)-ENODEV;
    }
    return devm_ioremap_resource(&pdev->dev, res);
}

/* ============================================================
 * 六、gpiolib-lite
 * ============================================================ */

typedef struct {
    struct gpio_chip *chip;
    uint32            requested[ARKRTOS_LDRV_MAX_GPIO / 32u];
    uint32            used;
} ldrv_chip_slot_t;

static ldrv_chip_slot_t s_chips[ARKRTOS_LDRV_MAX_CHIP];
static uint32 s_gpios;
static uint32 s_requests;

/* gpio_request()/gpio_free()/gpio_direction_*() 定义在本节之后（编号 API 在
 * chip 表之后才写），hog 在 chip 登记里就要用，所以先声明。 */
int gpio_request(unsigned gpio, const char *label);
void gpio_free(unsigned gpio);
int gpio_direction_input(unsigned gpio);
int gpio_direction_output(unsigned gpio, int value);

/* ------------------------------------------------------------
 * gpio-hog：控制器登记时自动把指定线申请并锁死方向/电平
 * ------------------------------------------------------------
 * Linux 用控制器节点的 `gpio-hog` 子节点表达；静态设备树没有子节点遍历
 * （见 `<linux/of.h>`），所以在控制器节点上用**属性**表达，语义一一对应：
 *
 *     gpio-hog                       布尔，存在即启用
 *     gpios                          N 组 <offset, flags>；offset 是**控制器内
 *                                    偏移**（与 Linux 同形），flags bit0 =
 *                                    ACTIVE_LOW（对输出电平取反；输入方向下无意义）
 *     input / output-low / output-high   三者必须**恰有其一**（Linux 也没有缺省
 *                                    方向；缺了就是设备树写错，不猜）
 *
 * 由 `gpiochip_add_data()` 在登记成功后调用；失败时调用方把整个 chip 注册
 * 回卷 —— 留给驱动一个"hog 只配了一半"的控制器，比不给它更糟。
 *
 * 为什么归内核做而不是驱动做：hog 的意义就是「驱动完全无感」——某条线上电
 * 就必须是固定电平（外部器件的复位脚、闪存的 WP 脚），驱动连知道都不用知道。
 * 放在 gpiolib 里，换板子只改设备树。
 * ------------------------------------------------------------ */
static int32 ldrv_gpio_hog_apply(struct gpio_chip *chip)
{
    const struct device_node *np;
    const struct ldrv_property *p;
    uint32 groups;
    uint32 i;
    uint32 done = 0u;
    int32 dir;   /* 0 = 输入，1 = 输出 0，2 = 输出 1 */
    int32 rc;

    if (!chip || !chip->parent) {
        return 0;   /* 没有父设备就没有设备树，无从 hog */
    }
    np = chip->parent->of_node;
    if (!np) {
        return 0;
    }
    if (!of_property_read_bool(np, "gpio-hog")) {
        return 0;
    }
    p = of_lookup(np, "gpios");
    if (!p || p->len == 0u || (p->len % 8u) != 0u) {
        return -EINVAL;
    }
    groups = p->len / 8u;
    {
        int32 nin = of_property_read_bool(np, "input") ? 1 : 0;
        int32 nlow = of_property_read_bool(np, "output-low") ? 1 : 0;
        int32 nhigh = of_property_read_bool(np, "output-high") ? 1 : 0;

        if (nin + nlow + nhigh != 1) {
            return -EINVAL;   /* 方向必须恰有一个：不猜"默认输入" */
        }
        dir = nin ? 0 : (nlow ? 1 : 2);
    }
    rc = 0;
    for (i = 0u; i < groups; i++) {
        u32 off = 0u;
        u32 flags = 0u;
        int32 gpio;
        int32 value;

        if (of_property_read_u32_index(np, "gpios", i * 2u, &off) != 0 ||
            of_property_read_u32_index(np, "gpios", i * 2u + 1u, &flags) != 0) {
            rc = -EINVAL;
            break;
        }
        if (off >= (u32)chip->ngpio) {
            rc = -EINVAL;
            break;
        }
        gpio = chip->base + (int32)off;
        rc = gpio_request((unsigned)gpio, "gpio-hog");
        if (rc != 0) {
            break;
        }
        done++;
        if (dir == 0) {
            rc = gpio_direction_input((unsigned)gpio);
        } else {
            value = (dir == 2) ? 1 : 0;
            if ((flags & 1u) != 0u) {
                value = !value;   /* ACTIVE_LOW：逻辑电平与线电平相反 */
            }
            rc = gpio_direction_output((unsigned)gpio, value);
        }
        if (rc != 0) {
            break;
        }
    }
    if (rc != 0) {
        /* 回卷：已申请的全部释放，一条不留。chip 已经登记过，这里只退线；
         * 退 chip 由调用方做（顺序是先线后 chip）。 */
        for (i = 0u; i < done; i++) {
            u32 off = 0u;

            (void)of_property_read_u32_index(np, "gpios", i * 2u, &off);
            gpio_free((unsigned)(chip->base + (int32)off));
        }
    }
    return rc;
}

static int32 ldrv_chip_find(int gpio, ldrv_chip_slot_t **out, uint32 *offset)
{
    uint32 i;

    if (gpio < 0) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    for (i = 0u; i < ARKRTOS_LDRV_MAX_CHIP; i++) {
        struct gpio_chip *chip = s_chips[i].chip;
        if (!chip) {
            continue;
        }
        if (gpio >= chip->base && gpio < chip->base + chip->ngpio) {
            *out = &s_chips[i];
            *offset = (uint32)(gpio - chip->base);
            return 0;
        }
    }
    return ARKRTOS_LDRV_ERR_PARAM;
}

static uint32 ldrv_bit_get(const uint32 *map, uint32 bit)
{
    return (map[bit / 32u] >> (bit % 32u)) & 1u;
}

static void ldrv_bit_set(uint32 *map, uint32 bit)
{
    map[bit / 32u] |= (1u << (bit % 32u));
}

static void ldrv_bit_clear(uint32 *map, uint32 bit)
{
    map[bit / 32u] &= ~(1u << (bit % 32u));
}

int gpiochip_add_data(struct gpio_chip *chip, void *data)
{
    uint32 i;
    int32 base;

    if (!chip || !chip->label || chip->ngpio <= 0 ||
        chip->ngpio > (int)ARKRTOS_LDRV_MAX_GPIO ||
        !chip->direction_input || !chip->direction_output ||
        !chip->get || !chip->set) {
        return -EINVAL;
    }
    for (i = 0u; i < ARKRTOS_LDRV_MAX_CHIP; i++) {
        if (s_chips[i].chip == chip) {
            return -EBUSY;
        }
    }
    /* base 分配：-1 = 顺序取第一个空闲编号；否则必须不与已有 chip 重叠。 */
    if (chip->base < 0) {
        int32 candidate = 0;
        int32 k;
        for (k = 0; k < (int)ARKRTOS_LDRV_MAX_CHIP; k++) {
            struct gpio_chip *c = s_chips[k].chip;
            if (c && candidate < c->base + c->ngpio && candidate + chip->ngpio > c->base) {
                candidate = c->base + c->ngpio;
            }
        }
        base = candidate;
    } else {
        for (i = 0u; i < ARKRTOS_LDRV_MAX_CHIP; i++) {
            struct gpio_chip *c = s_chips[i].chip;
            if (c && chip->base < c->base + c->ngpio && chip->base + chip->ngpio > c->base) {
                return -EBUSY;
            }
        }
        base = chip->base;
    }
    if (base + chip->ngpio > (int)ARKRTOS_LDRV_MAX_GPIO) {
        return -ENOSPC;
    }
    for (i = 0u; i < ARKRTOS_LDRV_MAX_CHIP; i++) {
        if (!s_chips[i].chip) {
            uint32 k;
            s_chips[i].chip = chip;
            s_chips[i].used = 1u;
            for (k = 0u; k < (ARKRTOS_LDRV_MAX_GPIO / 32u); k++) {
                s_chips[i].requested[k] = 0u;
            }
            chip->base = base;
            chip->data = data;
            s_gpios += (uint32)chip->ngpio;

            /* 设备树上的 gpio-hog：登记成功后再锁线（要用 base 算全局编号）。
             * 失败就把这张登记整个退掉 —— 半个 hog 的控制器比没有更糟。 */
            {
                int32 hog_rc = ldrv_gpio_hog_apply(chip);

                if (hog_rc != 0) {
                    s_gpios -= (uint32)chip->ngpio;
                    s_chips[i].chip = (struct gpio_chip *)0;
                    s_chips[i].used = 0u;
                    return hog_rc;
                }
            }
            return 0;
        }
    }
    return -ENOSPC;
}

void gpiochip_remove(struct gpio_chip *chip)
{
    uint32 i;

    for (i = 0u; i < ARKRTOS_LDRV_MAX_CHIP; i++) {
        if (s_chips[i].chip == chip) {
            uint32 k;
            for (k = 0u; k < (ARKRTOS_LDRV_MAX_GPIO / 32u); k++) {
                uint32 b;
                for (b = 0u; b < 32u; b++) {
                    if ((s_chips[i].requested[k] >> b) & 1u) {
                        s_requests--;
                    }
                }
            }
            s_gpios -= (uint32)chip->ngpio;
            s_chips[i].chip = (struct gpio_chip *)0;
            s_chips[i].used = 0u;
            return;
        }
    }
}

int gpiochip_get_base(const struct gpio_chip *chip)
{
    return chip ? chip->base : -EINVAL;
}

int gpio_is_valid(int gpio)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;
    return (ldrv_chip_find(gpio, &slot, &offset) == 0) ? 1 : 0;
}

int gpio_request(unsigned gpio, const char *label)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;
    int rc;

    (void)label;
    rc = ldrv_chip_find((int)gpio, &slot, &offset);
    if (rc != 0) {
        return -EINVAL;
    }
    if (ldrv_bit_get(slot->requested, offset)) {
        return -EBUSY;
    }
    if (slot->chip->request) {
        rc = slot->chip->request(slot->chip, offset);
        if (rc != 0) {
            return rc;
        }
    }
    ldrv_bit_set(slot->requested, offset);
    s_requests++;
    return 0;
}

void gpio_free(unsigned gpio)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;
    int rc;

    rc = ldrv_chip_find((int)gpio, &slot, &offset);
    if (rc != 0 || !ldrv_bit_get(slot->requested, offset)) {
        return;   /* 未申请就释放：不动任何状态（Linux 同样只告警） */
    }
    if (slot->chip->free) {
        slot->chip->free(slot->chip, offset);
    }
    ldrv_bit_clear(slot->requested, offset);
    s_requests--;
}

static int32 ldrv_gpio_require(int gpio, ldrv_chip_slot_t **slot, uint32 *offset)
{
    if (ldrv_chip_find(gpio, slot, offset) != 0) {
        return -EINVAL;
    }
    if (!ldrv_bit_get((*slot)->requested, *offset)) {
        return -EPERM;   /* 没有 gpio_request 就操作：拒绝，不静默放行 */
    }
    return 0;
}

int gpio_direction_input(unsigned gpio)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;
    int32 rc = ldrv_gpio_require((int)gpio, &slot, &offset);

    if (rc != 0) {
        return rc;
    }
    return slot->chip->direction_input(slot->chip, offset);
}

int gpio_direction_output(unsigned gpio, int value)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;
    int32 rc = ldrv_gpio_require((int)gpio, &slot, &offset);

    if (rc != 0) {
        return rc;
    }
    return slot->chip->direction_output(slot->chip, offset, value);
}

int gpio_get_value(unsigned gpio)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;
    int32 rc = ldrv_gpio_require((int)gpio, &slot, &offset);

    if (rc != 0) {
        return rc;
    }
    return slot->chip->get(slot->chip, offset);
}

/* 与 Linux 一致：返回 1 = 输入、0 = 输出；chip 没提供 get_direction 时返回
 * -ENOSYS（明确"这一档问不出来"，不猜）。 */
int gpio_get_direction(unsigned gpio)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;
    int32 rc = ldrv_gpio_require((int)gpio, &slot, &offset);

    if (rc != 0) {
        return rc;
    }
    if (!slot->chip->get_direction) {
        return -ENOSYS;
    }
    return slot->chip->get_direction(slot->chip, offset);
}

void gpio_set_value(unsigned gpio, int value)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;

    if (ldrv_gpio_require((int)gpio, &slot, &offset) != 0) {
        return;
    }
    slot->chip->set(slot->chip, offset, value);
}

int gpio_get_value_cansleep(unsigned gpio)
{
    return gpio_get_value(gpio);
}

void gpio_set_value_cansleep(unsigned gpio, int value)
{
    gpio_set_value(gpio, value);
}

void *gpiochip_get_data(struct gpio_chip *chip)
{
    return (chip != (struct gpio_chip *)0) ? chip->data : (void *)0;
}

int gpio_to_irq(unsigned gpio)
{
    ldrv_chip_slot_t *slot;
    uint32 offset;

    if (ldrv_chip_find((int)gpio, &slot, &offset) != 0) {
        return -EINVAL;
    }
    if (!slot->chip->to_irq) {
        return -ENOSYS;
    }
    return slot->chip->to_irq(slot->chip, offset);
}

int gpio_export(unsigned gpio, bool direction_may_change)
{
    (void)gpio;
    (void)direction_may_change;
    return -ENOSYS;   /* 没有 sysfs */
}

/* ============================================================
 * 六点五、gpiod 描述符层（Linux 4.5+ 驱动用的那一套）
 * ============================================================
 * 与编号 API 共用 chip 表与 request 记账：`gpiod_get()` 内部就是按解析出的
 * 全局编号做一次 `gpio_request()`，`gpiod_put()` 就是 `gpio_free()`。这样驱动
 * 混用两套接口也不会出现"同一根脚两个人同时拿着"的情况。
 */

#define LDRV_GPIOD_MAX 8

typedef struct {
    uint32 used;
    uint32 gpio;
    uint32 active_low;
} ldrv_desc_slot_t;

static ldrv_desc_slot_t s_descs[LDRV_GPIOD_MAX];

/* `con_id` → 属性名："reset" → "reset-gpios"；NULL → "gpios"。 */
static int32 ldrv_gpiod_prop_name(const char *con_id, char *buf, uint32 cap)
{
    uint32 n = 0u;

    if (!buf || cap == 0u) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    if (!con_id) {
        const char *s = "gpios";
        while (*s && n + 1u < cap) {
            buf[n++] = *s++;
        }
        buf[n] = '\0';
        return (*s == '\0') ? 0 : ARKRTOS_LDRV_ERR_PARAM;
    }
    while (*con_id) {
        if (n + 8u >= cap) {   /* 还要留 "-gpios" */
            return ARKRTOS_LDRV_ERR_PARAM;
        }
        buf[n++] = *con_id++;
    }
    buf[n++] = '-';
    {
        const char *s = "gpios";
        while (*s) {
            buf[n++] = *s++;
        }
    }
    buf[n] = '\0';
    return 0;
}

static ldrv_desc_slot_t *ldrv_desc_alloc(void)
{
    uint32 i;

    for (i = 0u; i < LDRV_GPIOD_MAX; i++) {
        if (!s_descs[i].used) {
            s_descs[i].used = 1u;
            s_descs[i].active_low = 0u;
            s_descs[i].gpio = 0u;
            return &s_descs[i];
        }
    }
    return (ldrv_desc_slot_t *)0;
}

/* 描述符就是槽地址；`used == 0` 的槽指针视为无效（put 过之后再用会返回
 * -EBADF 一类错误，而不是读写别人手里的脚）。 */
static ldrv_desc_slot_t *ldrv_desc_of(const struct gpio_desc *desc)
{
    /* 走整数转换而不是 (void *)：`desc` 是 const 入参（Linux 的读接口就是
     * const），强转会丢限定符。这里只是把"槽地址"当句柄比回去。 */
    ldrv_desc_slot_t *slot = (ldrv_desc_slot_t *)(arkrtos_uptr_t)desc;
    arkrtos_uptr_t base = (arkrtos_uptr_t)(void *)&s_descs[0];
    arkrtos_uptr_t addr = (arkrtos_uptr_t)(void *)slot;

    if (!slot) {
        return (ldrv_desc_slot_t *)0;
    }
    if (addr < base || addr >= base + sizeof(s_descs)) {
        return (ldrv_desc_slot_t *)0;
    }
    return slot->used ? slot : (ldrv_desc_slot_t *)0;
}

struct gpio_desc *gpiod_get_index(struct device *dev, const char *con_id,
                                  unsigned int idx, enum gpiod_flags flags)
{
    struct device_node *np;
    char prop[32];
    u32 num = 0u;
    u32 cell = 0u;
    ldrv_desc_slot_t *slot;
    int rc;

    if (!dev) {
        return (struct gpio_desc *)ERR_PTR(-EINVAL);
    }
    np = (struct device_node *)(arkrtos_uptr_t)dev->of_node;
    if (!np) {
        /* 没有固件节点就无从知道用哪根脚 —— 与 Linux 一样返回 -ENOENT，
         * 不猜"第 0 根"。 */
        return (struct gpio_desc *)ERR_PTR(-ENOENT);
    }
    if (ldrv_gpiod_prop_name(con_id, prop, (uint32)sizeof(prop)) != 0) {
        return (struct gpio_desc *)ERR_PTR(-EINVAL);
    }
    /* 每个描述符两格：<全局编号, 标志>。属性不存在与索引越界都按"找不到
     * 这个描述符"处理（Linux 同样返回 -ENOENT）。 */
    if (of_property_read_u32_index(np, prop, idx * 2u, &num) != 0 ||
        of_property_read_u32_index(np, prop, idx * 2u + 1u, &cell) != 0) {
        return (struct gpio_desc *)ERR_PTR(-ENOENT);
    }
    if (!gpio_is_valid((int)num)) {
        return (struct gpio_desc *)ERR_PTR(-ENODEV);
    }
    slot = ldrv_desc_alloc();
    if (!slot) {
        return (struct gpio_desc *)ERR_PTR(-ENOMEM);
    }
    slot->gpio = num;
    slot->active_low = cell & 1u;
    rc = gpio_request((unsigned)num, con_id ? con_id : "gpiod");
    if (rc != 0) {
        slot->used = 0u;
        return (struct gpio_desc *)ERR_PTR(rc);
    }
    switch (flags) {
    case GPIOD_ASIS:
        break;
    case GPIOD_IN:
        rc = gpiod_direction_input((struct gpio_desc *)(void *)slot);
        break;
    case GPIOD_OUT_LOW:
    case GPIOD_OUT_LOW_OPEN_DRAIN:
        rc = gpiod_direction_output((struct gpio_desc *)(void *)slot, 0);
        break;
    case GPIOD_OUT_HIGH:
    case GPIOD_OUT_HIGH_OPEN_DRAIN:
        rc = gpiod_direction_output((struct gpio_desc *)(void *)slot, 1);
        break;
    default:
        rc = -EINVAL;
        break;
    }
    if (rc != 0) {
        gpio_free((unsigned)num);
        slot->used = 0u;
        return (struct gpio_desc *)ERR_PTR(rc);
    }
    return (struct gpio_desc *)(void *)slot;
}

struct gpio_desc *gpiod_get(struct device *dev, const char *con_id,
                            enum gpiod_flags flags)
{
    return gpiod_get_index(dev, con_id, 0u, flags);
}

struct gpio_desc *gpiod_get_index_optional(struct device *dev, const char *con_id,
                                           unsigned int idx, enum gpiod_flags flags)
{
    struct gpio_desc *desc = gpiod_get_index(dev, con_id, idx, flags);

    /* optional 只把"属性不存在"折成 NULL；其它错误原样带出去。 */
    return (PTR_ERR(desc) == -ENOENT) ? (struct gpio_desc *)0 : desc;
}

struct gpio_desc *gpiod_get_optional(struct device *dev, const char *con_id,
                                     enum gpiod_flags flags)
{
    return gpiod_get_index_optional(dev, con_id, 0u, flags);
}

void gpiod_put(struct gpio_desc *desc)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return;   /* 空/已释放：不动任何状态（Linux 同样不容忍，这里不给它踩内存的机会） */
    }
    gpio_free((unsigned)slot->gpio);
    slot->used = 0u;
    slot->gpio = 0u;
    slot->active_low = 0u;
}

struct gpio_desc *devm_gpiod_get_index(struct device *dev, const char *con_id,
                                       unsigned int idx, enum gpiod_flags flags)
{
    struct gpio_desc *desc = gpiod_get_index(dev, con_id, idx, flags);

    if (IS_ERR(desc)) {
        return desc;
    }
    if (dev->res_gpiod_used >= ARK_LDRV_DEVRES_GPIOD_MAX) {
        gpiod_put(desc);
        return (struct gpio_desc *)ERR_PTR(-ENOMEM);
    }
    dev->res_gpiod[dev->res_gpiod_used].desc = desc;
    dev->res_gpiod_used++;
    return desc;
}

struct gpio_desc *devm_gpiod_get(struct device *dev, const char *con_id,
                                 enum gpiod_flags flags)
{
    return devm_gpiod_get_index(dev, con_id, 0u, flags);
}

struct gpio_desc *devm_gpiod_get_index_optional(struct device *dev,
                                                const char *con_id,
                                                unsigned int idx,
                                                enum gpiod_flags flags)
{
    struct gpio_desc *desc = gpiod_get_index_optional(dev, con_id, idx, flags);

    if (!desc) {
        return (struct gpio_desc *)0;   /* 属性不存在 */
    }
    if (IS_ERR(desc)) {
        return desc;
    }
    if (dev->res_gpiod_used >= ARK_LDRV_DEVRES_GPIOD_MAX) {
        gpiod_put(desc);
        return (struct gpio_desc *)ERR_PTR(-ENOMEM);
    }
    dev->res_gpiod[dev->res_gpiod_used].desc = desc;
    dev->res_gpiod_used++;
    return desc;
}

struct gpio_desc *devm_gpiod_get_optional(struct device *dev, const char *con_id,
                                          enum gpiod_flags flags)
{
    return devm_gpiod_get_index_optional(dev, con_id, 0u, flags);
}

void devm_gpiod_put(struct device *dev, struct gpio_desc *desc)
{
    uint32 i;

    if (!dev || !desc) {
        return;
    }
    for (i = 0u; i < dev->res_gpiod_used; i++) {
        if (dev->res_gpiod[i].desc == desc) {
            uint32 k;
            for (k = i + 1u; k < dev->res_gpiod_used; k++) {
                dev->res_gpiod[k - 1u] = dev->res_gpiod[k];
            }
            dev->res_gpiod_used--;
            dev->res_gpiod[dev->res_gpiod_used].desc = (struct gpio_desc *)0;
            break;
        }
    }
    gpiod_put(desc);
}

void arkrtos_ldrv_devres_release_gpiod(struct device *dev)
{
    if (dev == (struct device *)0) {
        return;
    }
    while (dev->res_gpiod_used > 0u) {
        dev->res_gpiod_used--;
        gpiod_put(dev->res_gpiod[dev->res_gpiod_used].desc);
        dev->res_gpiod[dev->res_gpiod_used].desc = (struct gpio_desc *)0;
    }
}

int gpiod_direction_input(struct gpio_desc *desc)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return -EBADF;
    }
    return gpio_direction_input((unsigned)slot->gpio);
}

int gpiod_direction_output(struct gpio_desc *desc, int value)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return -EBADF;
    }
    return gpio_direction_output((unsigned)slot->gpio,
                                 slot->active_low ? !value : value);
}

int gpiod_get_raw_value(const struct gpio_desc *desc)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return -EBADF;
    }
    return gpio_get_value((unsigned)slot->gpio);
}

int gpiod_get_value(const struct gpio_desc *desc)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);
    int raw;

    if (!slot) {
        return -EBADF;
    }
    raw = gpio_get_value((unsigned)slot->gpio);
    if (raw < 0) {
        return raw;
    }
    return slot->active_low ? !(raw != 0) : (raw != 0);
}

int gpiod_get_value_cansleep(const struct gpio_desc *desc)
{
    return gpiod_get_value(desc);
}

int gpiod_get_raw_value_cansleep(const struct gpio_desc *desc)
{
    return gpiod_get_raw_value(desc);
}

void gpiod_set_raw_value(struct gpio_desc *desc, int value)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return;
    }
    gpio_set_value((unsigned)slot->gpio, value);
}

void gpiod_set_value(struct gpio_desc *desc, int value)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return;
    }
    gpio_set_value((unsigned)slot->gpio, slot->active_low ? !value : value);
}

void gpiod_set_value_cansleep(struct gpio_desc *desc, int value)
{
    gpiod_set_value(desc, value);
}

void gpiod_set_raw_value_cansleep(struct gpio_desc *desc, int value)
{
    gpiod_set_raw_value(desc, value);
}

int gpiod_to_irq(const struct gpio_desc *desc)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return -EBADF;
    }
    return gpio_to_irq((unsigned)slot->gpio);
}

int gpiod_is_active_low(const struct gpio_desc *desc)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    return slot ? (int)slot->active_low : -EBADF;
}

int gpiod_cansleep(const struct gpio_desc *desc)
{
    return ldrv_desc_of(desc) ? 0 : -EBADF;   /* Ark 的 chip 回调都不许睡 */
}

int gpiod_count(struct device *dev, const char *con_id)
{
    struct device_node *np;
    char prop[32];
    const struct ldrv_property *p;

    if (!dev || !dev->of_node) {
        return -ENOENT;
    }
    np = (struct device_node *)(arkrtos_uptr_t)dev->of_node;
    if (ldrv_gpiod_prop_name(con_id, prop, (uint32)sizeof(prop)) != 0) {
        return -EINVAL;
    }
    p = of_lookup(np, prop);
    if (!p) {
        return -ENOENT;
    }
    return (int)(p->len / 8u);   /* 两格 u32 一个描述符 */
}

/* ============================================================
 * 六点六、gpiod 补充三件（数组 / 硬件消抖 / gpio-hog 的申请侧）
 * ============================================================
 * 这三件都是 Linux gpiolib 的"库内动作"，驱动只写一行调用：
 *   - `gpiod_get_array()` 一次取属性里的全部描述符（片选组、数据总线）；
 *   - `gpiod_set_debounce()` 把消抖时间交给控制器（硬件消抖）；
 *   - `gpio-hog` 在控制器登记时自动把某几条线申请并锁到指定方向/电平，
 *     驱动完全无感（实现见 `ldrv_gpio_hog_apply()`，在 chip 登记里调用）。
 *
 * 与前几节同一条纪律：**本层不知道硬件细节就响亮失败**。消抖寄存器在各 SoC
 * 上形状各异（i.MX 在 IOMUXC、有的控制器根本没有），所以 `gpiod_set_debounce()`
 * 派发到板级钩子，没有钩子返回 `-ENOTSUP`；不提供"用软件延时假装消抖"——
 * 那会在中断上下文里睡，且掩盖漏边沿。
 * ============================================================ */

static arkrtos_ldrv_gpio_debounce_fn s_gpio_debounce_apply;

void arkrtos_ldrv_gpio_debounce_set_apply(arkrtos_ldrv_gpio_debounce_fn fn)
{
    s_gpio_debounce_apply = fn;
}

int gpiod_set_debounce(struct gpio_desc *desc, unsigned int debounce)
{
    ldrv_desc_slot_t *slot = ldrv_desc_of(desc);

    if (!slot) {
        return -EBADF;
    }
    if (!s_gpio_debounce_apply) {
        return -ENOTSUP;   /* 本板没有硬件消抖：不假装已经消抖 */
    }
    return (int)s_gpio_debounce_apply(slot->gpio, (uint32)debounce);
}

struct gpio_descs *gpiod_get_array(struct device *dev, const char *con_id,
                                   enum gpiod_flags flags)
{
    struct gpio_descs *array;
    arkrtos_uptr_t bytes;
    unsigned int n;
    unsigned int i;
    int count;

    if (!dev) {
        return (struct gpio_descs *)ERR_PTR(-EINVAL);
    }
    count = gpiod_count(dev, con_id);
    if (count < 0) {
        return (struct gpio_descs *)ERR_PTR(count);
    }
    if (count == 0) {
        return (struct gpio_descs *)ERR_PTR(-ENOENT);
    }
    n = (unsigned int)count;
    bytes = (arkrtos_uptr_t)sizeof(struct gpio_descs) +
            (arkrtos_uptr_t)n * (arkrtos_uptr_t)sizeof(struct gpio_desc *);
    array = (struct gpio_descs *)kmalloc(bytes, GFP_KERNEL);
    if (!array) {
        return (struct gpio_descs *)ERR_PTR(-ENOMEM);
    }
    array->ndescs = n;
    for (i = 0u; i < n; i++) {
        struct gpio_desc *d = gpiod_get_index(dev, con_id, i, flags);

        if (IS_ERR(d)) {
            /* 半个数组不能留给调用方：已取到的全部退回（后取的先放），再把
             * 错误带出去。 */
            while (i > 0u) {
                i--;
                gpiod_put(array->desc[i]);
            }
            kfree(array);
            return (struct gpio_descs *)d;
        }
        array->desc[i] = d;
    }
    return array;
}

void gpiod_put_array(struct gpio_descs *descs)
{
    unsigned int i;

    if (!descs) {
        return;
    }
    for (i = 0u; i < descs->ndescs; i++) {
        gpiod_put(descs->desc[i]);
    }
    kfree(descs);
}

struct gpio_descs *devm_gpiod_get_array(struct device *dev, const char *con_id,
                                        enum gpiod_flags flags)
{
    struct gpio_descs *descs;

    if (!dev) {
        return (struct gpio_descs *)ERR_PTR(-EINVAL);
    }
    descs = gpiod_get_array(dev, con_id, flags);
    if (IS_ERR(descs)) {
        return descs;
    }
    if (dev->res_gpiod_arr_used >= ARK_LDRV_DEVRES_GPIOD_ARR_MAX) {
        gpiod_put_array(descs);
        return (struct gpio_descs *)ERR_PTR(-ENOMEM);
    }
    dev->res_gpiod_arr[dev->res_gpiod_arr_used].descs = descs;
    dev->res_gpiod_arr_used++;
    return descs;
}

void devm_gpiod_put_array(struct device *dev, struct gpio_descs *descs)
{
    uint32 i;

    if (!dev || !descs) {
        return;
    }
    for (i = 0u; i < dev->res_gpiod_arr_used; i++) {
        if (dev->res_gpiod_arr[i].descs == descs) {
            uint32 k;

            for (k = i + 1u; k < dev->res_gpiod_arr_used; k++) {
                dev->res_gpiod_arr[k - 1u] = dev->res_gpiod_arr[k];
            }
            dev->res_gpiod_arr_used--;
            dev->res_gpiod_arr[dev->res_gpiod_arr_used].descs =
                (struct gpio_descs *)0;
            break;
        }
    }
    gpiod_put_array(descs);
}

void arkrtos_ldrv_devres_release_gpiod_array(struct device *dev)
{
    if (dev == (struct device *)0) {
        return;
    }
    while (dev->res_gpiod_arr_used > 0u) {
        dev->res_gpiod_arr_used--;
        gpiod_put_array(dev->res_gpiod_arr[dev->res_gpiod_arr_used].descs);
        dev->res_gpiod_arr[dev->res_gpiod_arr_used].descs = (struct gpio_descs *)0;
    }
}

/* ============================================================
 * 六点七、regmap：MMIO 寄存器映射
 * @details 只做「基址 + 地址策略 + 值位宽」这一件事。基址由驱动传进来，
 *          本层不认识任何芯片；地址策略（stride / max_register / R/W 标志位）
 *          与值位宽全部来自 `struct regmap_config`，因此换 SoC 时驱动只换基址。
 *
 *          为什么没有寄存器缓存：Linux 的 regcache 是性能设施。没有它，每次
 *          `regmap_read` 读到的都是硬件当前值，语义仍然正确；有了它反而要处
 *          理"写后缓存与硬件不一致"的一堆规则。这一层宁慢不乱，边界写进
 *          `linux/regmap.h` 的头注释，驱动作者一眼能看到。
 * ============================================================ */

struct regmap {
    void __iomem         *base;
    struct device        *dev;
    struct regmap_config  cfg;
};

/* 寄存器号 → 字节偏移（含 stride 与 R/W 标志位），并做上界检查。 */
static int ldrv_regmap_off(const struct regmap *map, unsigned int reg,
                           unsigned int flag_mask, u32 *off)
{
    u64 span;
    u32 stride;

    if (map->cfg.max_register != 0u && reg > map->cfg.max_register) {
        return -EIO;
    }
    stride = (map->cfg.reg_stride != 0u) ? map->cfg.reg_stride : 1u;
    span = (u64)reg * (u64)stride;
    if (span > 0xFFFFFFFFull) {
        return -EIO;
    }
    *off = (u32)span | flag_mask;
    return 0;
}

static struct regmap *ldrv_regmap_new(struct device *dev, void __iomem *base,
                                      const struct regmap_config *config)
{
    struct regmap *map;
    u64 span;
    u32 stride;

    if (!base || !config) {
        return ERR_PTR(-EINVAL);
    }
    if (config->reg_bits != 32) {
        return ERR_PTR(-EINVAL);   /* MMIO 的寄存器地址是字节偏移 */
    }
    if ((config->val_bits != 8) && (config->val_bits != 16) &&
        (config->val_bits != 32)) {
        return ERR_PTR(-EINVAL);
    }
    stride = (config->reg_stride != 0u) ? config->reg_stride : 1u;
    span = (u64)config->max_register * (u64)stride;
    if (span > 0xFFFFFFFFull) {
        return ERR_PTR(-EINVAL);
    }
    map = kzalloc((arkrtos_uptr_t)sizeof(*map), GFP_KERNEL);
    if (!map) {
        return ERR_PTR(-ENOMEM);
    }
    map->base = base;
    map->dev = dev;
    map->cfg = *config;   /* 拷一份：驱动的 config 可能在栈上 */
    return map;
}

struct regmap *regmap_init_mmio(struct device *dev, void __iomem *base,
                                const struct regmap_config *config)
{
    return ldrv_regmap_new(dev, base, config);
}

struct regmap *devm_regmap_init_mmio(struct device *dev, void __iomem *base,
                                     const struct regmap_config *config)
{
    struct regmap *map;

    if (!dev) {
        return ERR_PTR(-EINVAL);
    }
    map = ldrv_regmap_new(dev, base, config);
    if (IS_ERR(map)) {
        return map;
    }
    /* `regmap_exit()` 就是 kfree(map)，与 res[] 的卸载动作一致，所以复用
     * 第一张 devres 表，不为 regmap 再开一张。 */
    if (dev->res_used >= ARK_LDRV_DEVRES_MAX) {
        kfree(map);
        return ERR_PTR(-ENOMEM);
    }
    dev->res[dev->res_used].ptr = map;
    dev->res_used++;
    return map;
}

void regmap_exit(struct regmap *map)
{
    if (!map) {
        return;
    }
    kfree(map);
}

int regmap_read(struct regmap *map, unsigned int reg, unsigned int *val)
{
    u32 off;
    int rc;

    if (!map || !val) {
        return -EINVAL;
    }
    if (map->cfg.readable_reg && !map->cfg.readable_reg(map->dev, reg)) {
        return -EIO;
    }
    rc = ldrv_regmap_off(map, reg, map->cfg.read_flag_mask, &off);
    if (rc != 0) {
        return rc;
    }
    switch (map->cfg.val_bits) {
    case 8:
        *val = (unsigned int)readb(map->base + off);
        break;
    case 16:
        *val = (unsigned int)readw(map->base + off);
        break;
    default:
        *val = (unsigned int)readl(map->base + off);
        break;
    }
    return 0;
}

int regmap_write(struct regmap *map, unsigned int reg, unsigned int val)
{
    u32 off;
    int rc;

    if (!map) {
        return -EINVAL;
    }
    if (map->cfg.writeable_reg && !map->cfg.writeable_reg(map->dev, reg)) {
        return -EIO;
    }
    rc = ldrv_regmap_off(map, reg, map->cfg.write_flag_mask, &off);
    if (rc != 0) {
        return rc;
    }
    switch (map->cfg.val_bits) {
    case 8:
        writeb((u8)val, map->base + off);
        break;
    case 16:
        writew((u16)val, map->base + off);
        break;
    default:
        writel((u32)val, map->base + off);
        break;
    }
    return 0;
}

int regmap_update_bits(struct regmap *map, unsigned int reg,
                       unsigned int mask, unsigned int val)
{
    unsigned int old = 0u;
    unsigned int next;
    int rc;

    if (!map) {
        return -EINVAL;
    }
    rc = regmap_read(map, reg, &old);
    if (rc != 0) {
        return rc;
    }
    next = (old & ~mask) | (val & mask);
    if (next == old) {
        return 0;   /* 值没变就不写：少一次 MMIO，语义不变 */
    }
    return regmap_write(map, reg, next);
}

int regmap_bulk_read(struct regmap *map, unsigned int reg, void *val,
                     arkrtos_uptr_t val_count)
{
    arkrtos_uptr_t i;
    unsigned int r = reg;

    if (!map || (!val && val_count != 0u)) {
        return -EINVAL;
    }
    for (i = 0u; i < val_count; i++) {
        unsigned int v = 0u;
        int rc = regmap_read(map, r, &v);

        if (rc != 0) {
            return rc;
        }
        switch (map->cfg.val_bits) {
        case 8:
            ((u8 *)val)[i] = (u8)v;
            break;
        case 16:
            ((u16 *)val)[i] = (u16)v;
            break;
        default:
            ((u32 *)val)[i] = (u32)v;
            break;
        }
        r++;
    }
    return 0;
}

int regmap_bulk_write(struct regmap *map, unsigned int reg, const void *val,
                      arkrtos_uptr_t val_count)
{
    arkrtos_uptr_t i;
    unsigned int r = reg;

    if (!map || (!val && val_count != 0u)) {
        return -EINVAL;
    }
    for (i = 0u; i < val_count; i++) {
        unsigned int v;
        int rc;

        switch (map->cfg.val_bits) {
        case 8:
            v = (unsigned int)((const u8 *)val)[i];
            break;
        case 16:
            v = (unsigned int)((const u16 *)val)[i];
            break;
        default:
            v = (unsigned int)((const u32 *)val)[i];
            break;
        }
        rc = regmap_write(map, r, v);
        if (rc != 0) {
            return rc;
        }
        r++;
    }
    return 0;
}

/* ============================================================
 * 六点八、pinctrl：状态名 + 板级 apply 回调
 * @details 内核核心只认识「状态名」，不认识 SoC 的 IOMUX 寄存器：状态名来自
 *          静态 `device_node` 的 `pinctrl-names`（NUL 分隔），真正写复用寄存器
 *          的动作由板级注册的 apply 回调完成。没有注册回调就是 `-ENOTSUP`，
 *          不假装成功 —— 假装成功会让驱动以为引脚已复用，实际还是复位默认功能。
 *
 *          为什么状态表放在 static blob 里而不是拷一份：`pinctrl-names` 的
 *          值本来就是板级编译期常量（与 `compatible`/属性表同寿命），指针指
 *          进去即可；拷一份反而要管第二个释放点。
 * ============================================================ */

#define LDRV_PINCTRL_STATES_MAX 4

struct pinctrl_state {
    const char *name;
};

struct pinctrl {
    struct device       *dev;
    struct pinctrl_state states[LDRV_PINCTRL_STATES_MAX];
    uint32               nstates;
};

typedef int (*ldrv_pinctrl_apply_fn)(struct device *dev, const char *state);

static ldrv_pinctrl_apply_fn s_pinctrl_apply;   /* 板级注册；0 = 本板不支持 */

void arkrtos_ldrv_pinctrl_set_apply(int (*fn)(struct device *dev, const char *state))
{
    s_pinctrl_apply = fn;
}

/* `pinctrl-names` 是 NUL 分隔的字符串序列（Linux DT 同形）。末尾必须有 NUL，
 * 不允许空名字；每项存指针，不拷贝。 */
static int ldrv_pinctrl_parse_names(const struct ldrv_property *prop,
                                    struct pinctrl *p)
{
    const char *blob = (const char *)prop->value;
    uint32 off = 0u;

    if (!blob || prop->len == 0u) {
        return -EINVAL;
    }
    while (off < prop->len) {
        uint32 end = off;

        while ((end < prop->len) && (blob[end] != '\0')) {
            end++;
        }
        if (end >= prop->len) {
            return -EINVAL;   /* 末尾缺 NUL：属性表写坏了 */
        }
        if (end == off) {
            return -EINVAL;   /* 空名字 */
        }
        if (p->nstates >= LDRV_PINCTRL_STATES_MAX) {
            return -E2BIG;
        }
        p->states[p->nstates].name = blob + off;
        p->nstates++;
        off = end + 1u;
    }
    return (p->nstates == 0u) ? -EINVAL : 0;
}

struct pinctrl *pinctrl_get(struct device *dev)
{
    const struct ldrv_property *prop;
    const struct device_node *np;
    struct pinctrl *p;
    int rc;

    if (!dev) {
        return (struct pinctrl *)ERR_PTR(-EINVAL);
    }
    np = dev->of_node;
    if (!np) {
        return (struct pinctrl *)ERR_PTR(-ENOENT);
    }
    prop = of_lookup(np, "pinctrl-names");
    if (!prop || !prop->value) {
        return (struct pinctrl *)ERR_PTR(-ENOENT);
    }
    p = (struct pinctrl *)kzalloc((arkrtos_uptr_t)sizeof(*p), GFP_KERNEL);
    if (!p) {
        return (struct pinctrl *)ERR_PTR(-ENOMEM);
    }
    p->dev = dev;
    rc = ldrv_pinctrl_parse_names(prop, p);
    if (rc != 0) {
        kfree(p);
        return (struct pinctrl *)ERR_PTR(rc);
    }
    return p;
}

void pinctrl_put(struct pinctrl *p)
{
    if (!p) {
        return;
    }
    kfree(p);
}

struct pinctrl *devm_pinctrl_get(struct device *dev)
{
    struct pinctrl *p = pinctrl_get(dev);

    if (IS_ERR(p)) {
        return p;
    }
    /* 与 regmap 同理：卸载动作就是 kfree，复用 res[]，不再开新表。 */
    if (dev->res_used >= ARK_LDRV_DEVRES_MAX) {
        kfree(p);
        return (struct pinctrl *)ERR_PTR(-ENOMEM);
    }
    dev->res[dev->res_used].ptr = p;
    dev->res_used++;
    return p;
}

void devm_pinctrl_put(struct pinctrl *p)
{
    struct device *dev;
    uint32 i;

    if (!p) {
        return;
    }
    dev = p->dev;
    /* 显式放掉就要把 res[] 里的登记摘掉，否则 release_all 会二次 kfree。 */
    if (dev) {
        for (i = 0u; i < dev->res_used; i++) {
            if (dev->res[i].ptr == (void *)p) {
                uint32 k;

                for (k = i + 1u; k < dev->res_used; k++) {
                    dev->res[k - 1u] = dev->res[k];
                }
                dev->res_used--;
                dev->res[dev->res_used].ptr = (void *)0;
                break;
            }
        }
    }
    kfree(p);
}

struct pinctrl_state *pinctrl_lookup_state(struct pinctrl *p, const char *name)
{
    uint32 i;

    if (!p || !name) {
        return (struct pinctrl_state *)ERR_PTR(-EINVAL);
    }
    for (i = 0u; i < p->nstates; i++) {
        if (of_strcmp(p->states[i].name, name) == 0) {
            return &p->states[i];
        }
    }
    return (struct pinctrl_state *)ERR_PTR(-ENODEV);
}

int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *state)
{
    uint32 i;

    if (!p || !state) {
        return -EINVAL;
    }
    /* 必须属于这个 pinctrl 句柄：拿 A 设备的状态去配 B 设备的引脚是错用。 */
    for (i = 0u; i < p->nstates; i++) {
        if (&p->states[i] == state) {
            break;
        }
    }
    if (i >= p->nstates) {
        return -EINVAL;
    }
    if (!s_pinctrl_apply) {
        return -ENOTSUP;   /* 本板没有 pinctrl 支持：不假装成功 */
    }
    return s_pinctrl_apply(p->dev, state->name);
}

/* ============================================================
 * 六点九、DMA 映射：API 表面 + 派发（地址与缓存维护交板级）
 * @details 内核核心只拥有「API 表面 + 参数/方向校验 + devm 记账 + 统一派发」，
 *          分配与 cache 维护交给板级注册的 `struct arkrtos_ldrv_dma_ops`。
 *
 *          为什么不做「默认恒等映射 + 按需 flush」：本层拿不到「这块内存可不可
 *          缓存」的事实，猜错就是**静默数据损坏**（设备读到脏行、CPU 读到旧值）。
 *          所以没有板级 ops 时，`dma_alloc_coherent()` 返回 NULL、
 *          `dma_map_single()` 返回 `DMA_MAPPING_ERROR` —— 都是响亮的失败，驱动
 *          按 Linux 写法 `if (!buf) return -ENOMEM;` 就能退出，而不是以为内存已
 *          可用于 DMA。航空级系统宁可「明确不支持」，不可「假装能用」。
 * ============================================================ */

static const struct arkrtos_ldrv_dma_ops *s_dma_ops;

const struct arkrtos_ldrv_dma_ops *arkrtos_ldrv_dma_set_ops(
    const struct arkrtos_ldrv_dma_ops *ops)
{
    const struct arkrtos_ldrv_dma_ops *old = s_dma_ops;

    s_dma_ops = ops;
    return old;
}

/* 方向合法性：`DMA_NONE` 不传给映射函数（Linux 同）。用 int 比较，避免枚举
 * 与整型混比在 -Wconversion 下告警。 */
static int ldrv_dma_dir_ok(int dir)
{
    return (dir == (int)DMA_TO_DEVICE) || (dir == (int)DMA_FROM_DEVICE) ||
           (dir == (int)DMA_BIDIRECTIONAL);
}

/* 由 release_all 调用：把 dmam_alloc_coherent 登记的块按逆序退回板级分配器。
 * 放在这里（而不是 devres 那节）是因为它要用 s_dma_ops。 */
static void ldrv_devres_release_dma(struct device *dev)
{
    while (dev->res_dma_used > 0u) {
        struct ldrv_devres_dma *e;

        dev->res_dma_used--;
        e = &dev->res_dma[dev->res_dma_used];
        if (s_dma_ops && s_dma_ops->free_coherent && e->cpu) {
            s_dma_ops->free_coherent(dev, e->size, e->cpu, e->handle);
        }
        e->cpu = (void *)0;
        e->size = 0u;
        e->handle = (dma_addr_t)0;
    }
}

void *dma_alloc_coherent(struct device *dev, arkrtos_uptr_t size,
                         dma_addr_t *dma_handle, u32 gfp)
{
    dma_addr_t handle = DMA_MAPPING_ERROR;
    void *cpu;

    (void)gfp;
    if (dma_handle) {
        *dma_handle = DMA_MAPPING_ERROR;   /* 失败时调用方也能看到「不是地址」 */
    }
    if (!dev || (size == 0u) || !dma_handle) {
        return (void *)0;
    }
    if (!s_dma_ops || !s_dma_ops->alloc_coherent) {
        return (void *)0;                  /* 本板没有 DMA 支持：明确失败 */
    }
    cpu = s_dma_ops->alloc_coherent(dev, size, &handle);
    if (!cpu) {
        return (void *)0;
    }
    *dma_handle = handle;
    return cpu;
}

void dma_free_coherent(struct device *dev, arkrtos_uptr_t size,
                       void *cpu_addr, dma_addr_t dma_handle)
{
    /* 没有 ops 就是空操作：只有 alloc 成功过的地址才该走到这里，正确驱动
     * 走不到。这里不能「替它 kfree」——分配者不是本层。 */
    if (!s_dma_ops || !s_dma_ops->free_coherent) {
        return;
    }
    s_dma_ops->free_coherent(dev, size, cpu_addr, dma_handle);
}

dma_addr_t dma_map_single(struct device *dev, void *cpu_addr,
                          arkrtos_uptr_t size, enum dma_data_direction dir)
{
    if (!dev || !cpu_addr || (size == 0u) || !ldrv_dma_dir_ok((int)dir)) {
        return DMA_MAPPING_ERROR;
    }
    if (!s_dma_ops || !s_dma_ops->map_single) {
        return DMA_MAPPING_ERROR;          /* 没人做 cache 维护：不能假装映射好 */
    }
    return s_dma_ops->map_single(dev, cpu_addr, size, (int)dir);
}

void dma_unmap_single(struct device *dev, dma_addr_t dma_addr,
                      arkrtos_uptr_t size, enum dma_data_direction dir)
{
    if (!s_dma_ops || !s_dma_ops->unmap_single) {
        return;
    }
    if (!ldrv_dma_dir_ok((int)dir) || (dma_addr == DMA_MAPPING_ERROR)) {
        return;                            /* 无效映射没东西可解 */
    }
    s_dma_ops->unmap_single(dev, dma_addr, size, (int)dir);
}

void dma_sync_single_for_cpu(struct device *dev, dma_addr_t dma_addr,
                             arkrtos_uptr_t size, enum dma_data_direction dir)
{
    if (!s_dma_ops || !s_dma_ops->sync_single) {
        return;
    }
    if (!ldrv_dma_dir_ok((int)dir) || (dma_addr == DMA_MAPPING_ERROR)) {
        return;
    }
    s_dma_ops->sync_single(dev, dma_addr, size, (int)dir, 1);
}

void dma_sync_single_for_device(struct device *dev, dma_addr_t dma_addr,
                                arkrtos_uptr_t size,
                                enum dma_data_direction dir)
{
    if (!s_dma_ops || !s_dma_ops->sync_single) {
        return;
    }
    if (!ldrv_dma_dir_ok((int)dir) || (dma_addr == DMA_MAPPING_ERROR)) {
        return;
    }
    s_dma_ops->sync_single(dev, dma_addr, size, (int)dir, 0);
}

int dma_mapping_error(struct device *dev, dma_addr_t dma_addr)
{
    (void)dev;                             /* Linux 也忽略 dev */
    return (dma_addr == DMA_MAPPING_ERROR) ? 1 : 0;
}

void *dmam_alloc_coherent(struct device *dev, arkrtos_uptr_t size,
                          dma_addr_t *dma_handle, u32 gfp)
{
    dma_addr_t handle = DMA_MAPPING_ERROR;
    void *cpu;

    if (!dev) {
        if (dma_handle) {
            *dma_handle = DMA_MAPPING_ERROR;
        }
        return (void *)0;
    }
    cpu = dma_alloc_coherent(dev, size, &handle, gfp);
    if (!cpu) {
        return (void *)0;
    }
    if (dev->res_dma_used >= ARK_LDRV_DEVRES_DMA_MAX) {
        /* 表满：把刚分配的块退回板级分配器，再明确失败（不能泄漏）。 */
        if (s_dma_ops && s_dma_ops->free_coherent) {
            s_dma_ops->free_coherent(dev, size, cpu, handle);
        }
        if (dma_handle) {
            *dma_handle = DMA_MAPPING_ERROR;
        }
        return (void *)0;
    }
    dev->res_dma[dev->res_dma_used].cpu = cpu;
    dev->res_dma[dev->res_dma_used].size = size;
    dev->res_dma[dev->res_dma_used].handle = handle;
    dev->res_dma_used++;
    if (dma_handle) {
        *dma_handle = handle;
    }
    return cpu;
}

void dmam_free_coherent(struct device *dev, arkrtos_uptr_t size,
                        void *cpu_addr, dma_addr_t dma_handle)
{
    u32 i;

    if (!dev || !cpu_addr) {
        return;
    }
    /* 摘掉自己的登记，防 release_all 二次释放（与 devm_pinctrl_put 同理）。 */
    for (i = 0u; i < dev->res_dma_used; i++) {
        if (dev->res_dma[i].cpu == cpu_addr) {
            u32 k;

            for (k = i + 1u; k < dev->res_dma_used; k++) {
                dev->res_dma[k - 1u] = dev->res_dma[k];
            }
            dev->res_dma_used--;
            dev->res_dma[dev->res_dma_used].cpu = (void *)0;
            dev->res_dma[dev->res_dma_used].size = 0u;
            dev->res_dma[dev->res_dma_used].handle = (dma_addr_t)0;
            break;
        }
    }
    dma_free_coherent(dev, size, cpu_addr, dma_handle);
}

u32 arkrtos_ldrv_devres_dma_used(const struct device *dev)
{
    return dev ? dev->res_dma_used : 0u;
}

int dma_set_mask(struct device *dev, u64 mask)
{
    /* Linux 同口径：设备没挂 `dma_mask` 指针 → `-EIO`（不是 EINVAL）：这不是
     * 参数写错，而是"这个设备根本没有可协商的地址宽"。掩码 0 仍是 `-EINVAL`。 */
    if (!dev || !dev->dma_mask) {
        return -EIO;
    }
    if (mask == (u64)0) {
        return -EINVAL;
    }
    *dev->dma_mask = mask;
    return 0;
}

int dma_set_coherent_mask(struct device *dev, u64 mask)
{
    if (!dev) {
        return -EIO;
    }
    if (mask == (u64)0) {
        return -EINVAL;
    }
    dev->coherent_dma_mask = mask;
    return 0;
}

int dma_set_mask_and_coherent(struct device *dev, u64 mask)
{
    int ret = dma_set_mask(dev, mask);

    if (ret) {
        return ret;                        /* 第一个失败就不动第二个（Linux 同） */
    }
    dev->coherent_dma_mask = mask;
    return 0;
}

u64 dma_get_required_mask(struct device *dev)
{
    u64 mask;

    if (!dev) {
        return (u64)0;
    }
    /* 与 Linux 的顺序一致：先看一致性掩码，再退回设备掩码指针。两者都没有
     * = 这个设备没谈过地址宽，回 0（驱动不得据此做分段/分频计算）。 */
    mask = dev->coherent_dma_mask;
    if ((mask == (u64)0) && dev->dma_mask) {
        mask = *dev->dma_mask;
    }
    if (mask == (u64)0) {
        return (u64)0;
    }
    /* Linux 同语义：返回值至少 32 位（分配器最少按 32 位对齐返回），哪怕设备
     * 只挂了 24 位地址。 */
    if (mask < DMA_BIT_MASK(32)) {
        mask = DMA_BIT_MASK(32);
    }
    return mask;
}

arkrtos_uptr_t dma_max_mapping_size(struct device *dev)
{
    /* 本层不了解 IOMMU 与设备窗口：回"没有已知上限"（Linux 在无受限总线时
     * 也是这个值）。驱动拿它算分段数时得到的是全 1，不会把段切错。 */
    (void)dev;
    return (arkrtos_uptr_t)~(arkrtos_uptr_t)0;
}

unsigned int dma_get_max_seg_size(struct device *dev)
{
    /* Linux 的默认值 SZ_64K（没有 dma_parms 时）。本层没有 dma_parms 概念，
     * 一律回默认值而不是编一个 SoC 相关的数。 */
    (void)dev;
    return 0x10000u;
}

/* ============================================================
 * 六点十、scatterlist：多段映射（同一份板级 ops，不新增接口）
 *
 *          本层只做「表结构 + 逐段派发 + 失败整表回卷」。每段的地址与 cache
 *          维护仍是板级 `map_single`/`unmap_single`/`sync_single` 的责任，
 *          所以一张 sg 表和一次 `dma_map_single()` 走的是同一条路径 —— 换 SoC
 *          只换板级 ops。没有 `struct page`，段直接持 CPU 虚拟地址（见头文件）。
 *
 *          为什么失败要整表回卷：设备拿到半张表就会按自己的长度去读写，
 *          后半段是垃圾地址 —— 静默数据损坏。所以要么整张表可用，要么 0、
 *          一条都不留（Linux 同口径）。
 * ============================================================ */

void sg_init_table(struct scatterlist *sg, unsigned int nents)
{
    unsigned int i;

    if (!sg || (nents == 0u)) {
        return;                            /* 空表：调用方契约错误，不打标记 */
    }
    for (i = 0u; i < nents; i++) {
        sg[i].buf = (void *)0;
        sg[i].offset = 0u;
        sg[i].length = 0u;
        sg[i].dma_address = (dma_addr_t)0;
        sg[i].dma_length = 0u;
        sg[i].flags = 0u;
    }
    sg[nents - 1u].flags |= SG_FLAG_LAST;
}

void sg_set_buf(struct scatterlist *sg, const void *buf, unsigned int buflen)
{
    if (!sg) {
        return;
    }
    sg->buf = (void *)buf;                 /* 本层不做 MINALIGN 对齐（见头文件） */
    sg->offset = 0u;
    sg->length = buflen;
}

void sg_init_one(struct scatterlist *sg, const void *buf, unsigned int buflen)
{
    sg_init_table(sg, 1u);
    sg_set_buf(sg, buf, buflen);
}

struct scatterlist *sg_next(struct scatterlist *sg)
{
    if (!sg || sg_is_last(sg)) {
        return (struct scatterlist *)0;    /* 表尾之后没有下一项 */
    }
    return sg + 1;
}

void *sg_virt(struct scatterlist *sg)
{
    if (!sg || !sg->buf) {
        return (void *)0;
    }
    return (void *)((arkrtos_uptr_t)sg->buf + (arkrtos_uptr_t)sg->offset);
}

unsigned int sg_nents(struct scatterlist *sg)
{
    unsigned int n = 0u;

    while (sg) {
        n++;
        if (sg_is_last(sg)) {
            break;
        }
        sg++;
    }
    return n;
}

/* 段是否可交给板级：有虚拟地址、长度非 0、偏移+长度不溢出。 */
static int ldrv_sg_seg_ok(const struct scatterlist *sg)
{
    if (!sg->buf || (sg->length == 0u)) {
        return 0;
    }
    if ((arkrtos_uptr_t)sg->offset > ((arkrtos_uptr_t)~(arkrtos_uptr_t)0) -
                                     (arkrtos_uptr_t)sg->length) {
        return 0;
    }
    return 1;
}

/* 把已经映射过的前 n 段还回去（失败回卷与 unmap 共用）。 */
static void ldrv_sg_unwind(struct device *dev, struct scatterlist *sg,
                           int n, int dir)
{
    int i;

    for (i = 0; i < n; i++) {
        if (sg[i].dma_length == 0u) {
            continue;
        }
        if (s_dma_ops && s_dma_ops->unmap_single) {
            s_dma_ops->unmap_single(dev, sg[i].dma_address,
                                    (arkrtos_uptr_t)sg[i].dma_length, dir);
        }
        sg[i].dma_address = (dma_addr_t)0;
        sg[i].dma_length = 0u;
    }
}

int dma_map_sg(struct device *dev, struct scatterlist *sg, int nents,
               enum dma_data_direction dir)
{
    int i;

    if (!dev || !sg || (nents <= 0) || !ldrv_dma_dir_ok((int)dir)) {
        return 0;
    }
    if (!s_dma_ops || !s_dma_ops->map_single) {
        return 0;                          /* 没人做 cache 维护：整表不可用 */
    }
    for (i = 0; i < nents; i++) {
        dma_addr_t d;

        if (!ldrv_sg_seg_ok(&sg[i])) {
            /* 空段不派发（dma_length=0 表示"未映射"）；有 buf 却长度 0 也走这里，
             * 与 Linux「段长度不得为 0」的调用契约一致，不猜。 */
            sg[i].dma_address = (dma_addr_t)0;
            sg[i].dma_length = 0u;
            continue;
        }
        d = s_dma_ops->map_single(dev, sg_virt(&sg[i]),
                                  (arkrtos_uptr_t)sg[i].length, (int)dir);
        if (d == DMA_MAPPING_ERROR) {
            ldrv_sg_unwind(dev, sg, i, (int)dir);   /* 整表回卷，一条不留 */
            return 0;
        }
        sg[i].dma_address = d;
        sg[i].dma_length = sg[i].length;
    }
    return nents;                          /* 本层不合并相邻段，如实返回段数 */
}

void dma_unmap_sg(struct device *dev, struct scatterlist *sg, int nents,
                  enum dma_data_direction dir)
{
    if (!dev || !sg || (nents <= 0) || !ldrv_dma_dir_ok((int)dir)) {
        return;
    }
    ldrv_sg_unwind(dev, sg, nents, (int)dir);
}

void dma_sync_sg_for_cpu(struct device *dev, struct scatterlist *sg, int nents,
                         enum dma_data_direction dir)
{
    int i;

    if (!dev || !sg || (nents <= 0) || !ldrv_dma_dir_ok((int)dir)) {
        return;
    }
    if (!s_dma_ops || !s_dma_ops->sync_single) {
        return;                            /* 没 map 成功过就走不到这里 */
    }
    for (i = 0; i < nents; i++) {
        if (sg[i].dma_length == 0u) {
            continue;
        }
        s_dma_ops->sync_single(dev, sg[i].dma_address,
                               (arkrtos_uptr_t)sg[i].dma_length, (int)dir, 1);
    }
}

void dma_sync_sg_for_device(struct device *dev, struct scatterlist *sg,
                            int nents, enum dma_data_direction dir)
{
    int i;

    if (!dev || !sg || (nents <= 0) || !ldrv_dma_dir_ok((int)dir)) {
        return;
    }
    if (!s_dma_ops || !s_dma_ops->sync_single) {
        return;
    }
    for (i = 0; i < nents; i++) {
        if (sg[i].dma_length == 0u) {
            continue;
        }
        s_dma_ops->sync_single(dev, sg[i].dma_address,
                               (arkrtos_uptr_t)sg[i].dma_length, (int)dir, 0);
    }
}

/* ============================================================
 * 六点十一、dma_pool：定长块的缓存池（地址仍来自板级分配器）
 *
 *          用途：驱动反复要"同尺寸、对齐、不能跨边界"的小块（描述符环、DMA
 *          邮箱），Linux 用 dma_pool 避免每次都走页分配器。本层的池**不自己
 *          管内存**：块仍然由板级 `alloc_coherent` 一次一块地要来，池只做
 *          「对齐 / 边界挑选 + 空闲表复用 + 销毁时整体退回」。所以换 SoC 还是
 *          只换板级 ops，一条接口都不新增。
 *
 *          三条边界（都写死在这里，驱动读不到第二条路径）：
 *            - **不预分配、不整页切块**：`dma_pool_create()` 只要参数合法就成功，
 *              一块内存都不碰；第一块在第一次 `alloc` 时才向板级要。所以
 *              create 失败只可能是参数错，不会因为"内存不够"。
 *            - **对齐与边界在这里算死**：多要 `align - 1 + boundary - 1` 字节，
 *              在块内挑一个「既对齐、又不跨 boundary」的偏移；挑不出来就把
 *              这块原样退回板级并返回 NULL（不返回一个违反约束的地址）。
 *            - **`dma_pool_destroy()` 返回 int**（Linux 是 void）：还有活跃块时
 *              回 `-EBUSY` 且一块都不释放 —— 设备手里可能还攥着这些地址，
 *              悄悄收回去等于给它一个悬空句柄。这是与 Linux 的有意偏差，驱动
 *              把返回值忽略掉也照样编过。
 * ============================================================ */

struct ldrv_pool_blk {
    void      *base;         /* 板级分配起点 */
    dma_addr_t base_dma;
    arkrtos_uptr_t base_size;
    void      *cpu;          /* 交给驱动的（对齐后）块起点 */
    dma_addr_t dma;
    struct ldrv_pool_blk *next_all;
    struct ldrv_pool_blk *next_free;
    int        in_use;
};

struct dma_pool {
    int        used;
    char       name[12];
    struct device *dev;
    arkrtos_uptr_t size;
    arkrtos_uptr_t align;
    arkrtos_uptr_t boundary;   /* 0 = 不约束 */
    struct ldrv_pool_blk *free_list;
    struct ldrv_pool_blk *all;
    u32        live;           /* 在用的块 */
    u32        total;          /* 已经向板级要过的块 */
};

#define ARK_LDRV_DMA_POOL_MAX        8u
#define ARK_LDRV_DMA_POOL_BLOCK_MAX  32u

static struct dma_pool s_dma_pools[ARK_LDRV_DMA_POOL_MAX];
static struct ldrv_pool_blk s_dma_pool_blks[ARK_LDRV_DMA_POOL_BLOCK_MAX];

static int ldrv_pow2(arkrtos_uptr_t v)
{
    return ((v != 0u) && ((v & (v - 1u)) == 0u)) ? 1 : 0;
}

/* 一段 [`dma`, `dma + size`) 是否落在同一个 boundary 窗口里。boundary 为 0
 * 表示不约束（Linux 同）。 */
static int ldrv_pool_fits(dma_addr_t dma, arkrtos_uptr_t size,
                          arkrtos_uptr_t boundary)
{
    dma_addr_t start;
    dma_addr_t end;

    if (boundary == 0u) {
        return 1;
    }
    start = dma & ~((dma_addr_t)boundary - 1u);
    end = (dma + (dma_addr_t)(size - 1u)) & ~((dma_addr_t)boundary - 1u);
    return (start == end) ? 1 : 0;
}

struct dma_pool *dma_pool_create(const char *name, struct device *dev,
                                 arkrtos_uptr_t size, arkrtos_uptr_t align,
                                 arkrtos_uptr_t boundary)
{
    u32 i;

    if (!name || !dev || (size == 0u)) {
        return (struct dma_pool *)0;
    }
    if (align == 0u) {
        align = 1u;                        /* Linux 同：0 当 1 */
    }
    if (!ldrv_pow2(align)) {
        return (struct dma_pool *)0;       /* 对齐不是 2 的幂：当场拒绝 */
    }
    if (boundary != 0u) {
        if (!ldrv_pow2(boundary) || (boundary < size)) {
            return (struct dma_pool *)0;   /* 边界比块还小：永远挑不出偏移 */
        }
    }
    for (i = 0u; i < ARK_LDRV_DMA_POOL_MAX; i++) {
        struct dma_pool *p = &s_dma_pools[i];
        u32 k;

        if (p->used != 0) {
            continue;
        }
        p->used = 1;
        p->dev = dev;
        p->size = size;
        p->align = align;
        p->boundary = boundary;
        p->free_list = (struct ldrv_pool_blk *)0;
        p->all = (struct ldrv_pool_blk *)0;
        p->live = 0u;
        p->total = 0u;
        for (k = 0u; k < (u32)sizeof(p->name); k++) {
            p->name[k] = (char)0;
        }
        for (k = 0u; (k < (u32)(sizeof(p->name) - 1u)) && (name[k] != '\0'); k++) {
            p->name[k] = name[k];
        }
        return p;
    }
    return (struct dma_pool *)0;           /* 池表满：响亮失败，不偷第 9 个 */
}

const char *arkrtos_ldrv_dma_pool_name(const struct dma_pool *pool)
{
    return pool ? pool->name : (const char *)0;
}

u32 arkrtos_ldrv_dma_pool_live(const struct dma_pool *pool)
{
    return pool ? pool->live : 0u;
}

u32 arkrtos_ldrv_dma_pool_total(const struct dma_pool *pool)
{
    return pool ? pool->total : 0u;
}

/* 在板级给的 `base/base_dma`(`base_size` 字节) 里挑一个既满足对齐又满足
 * boundary 的偏移；挑不出来返回 0（调用方负责把这块退回板级）。 */
static int ldrv_pool_pick(const struct dma_pool *pool, void *base,
                          dma_addr_t base_dma, arkrtos_uptr_t base_size,
                          void **cpu, dma_addr_t *dma)
{
    arkrtos_uptr_t off;
    arkrtos_uptr_t step = pool->align;
    arkrtos_uptr_t limit = base_size - pool->size;

    /* 第一个满足对齐的偏移：让 (base_dma + off) % align == 0。 */
    {
        arkrtos_uptr_t mis = (arkrtos_uptr_t)(base_dma &
                                              (dma_addr_t)(pool->align - 1u));

        off = (mis == 0u) ? 0u : (pool->align - mis);
    }
    while (off <= limit) {
        if (ldrv_pool_fits(base_dma + (dma_addr_t)off, pool->size,
                           pool->boundary)) {
            *cpu = (void *)((unsigned char *)base + off);
            *dma = base_dma + (dma_addr_t)off;
            return 1;
        }
        off += step;
    }
    return 0;
}

static struct ldrv_pool_blk *ldrv_pool_take_slot(void)
{
    u32 i;

    for (i = 0u; i < ARK_LDRV_DMA_POOL_BLOCK_MAX; i++) {
        if (s_dma_pool_blks[i].base == (void *)0) {
            return &s_dma_pool_blks[i];
        }
    }
    return (struct ldrv_pool_blk *)0;
}

void *dma_pool_alloc(struct dma_pool *pool, u32 gfp, dma_addr_t *handle)
{
    struct ldrv_pool_blk *blk;
    void *cpu;
    dma_addr_t dma;

    if (!pool || (pool->used == 0)) {
        if (handle) {
            *handle = DMA_MAPPING_ERROR;
        }
        return (void *)0;
    }
    if (pool->free_list) {
        /* 复用：不再打扰板级分配器（这就是池存在的理由）。 */
        blk = pool->free_list;
        pool->free_list = blk->next_free;
        blk->next_free = (struct ldrv_pool_blk *)0;
        blk->in_use = 1;
        pool->live++;
        if (handle) {
            *handle = blk->dma;
        }
        return blk->cpu;
    }
    blk = ldrv_pool_take_slot();
    if (!blk) {
        if (handle) {
            *handle = DMA_MAPPING_ERROR;
        }
        return (void *)0;                  /* 块表满：不让池无限膨胀 */
    }
    {
        /* 多要「对齐 - 1 + 边界 - 1」字节，好让块内挑得出合规偏移。 */
        arkrtos_uptr_t need = pool->size + (pool->align - 1u);

        if (pool->boundary != 0u) {
            need += pool->boundary - 1u;
        }
        dma = DMA_MAPPING_ERROR;
        cpu = dma_alloc_coherent(pool->dev, need, &dma, gfp);
        if (!cpu || (dma == DMA_MAPPING_ERROR)) {
            if (handle) {
                *handle = DMA_MAPPING_ERROR;
            }
            return (void *)0;              /* 板级没有 DMA 支持或内存不够 */
        }
        {
            void *pick_cpu = (void *)0;
            dma_addr_t pick_dma = DMA_MAPPING_ERROR;

            if (!ldrv_pool_pick(pool, cpu, dma, need, &pick_cpu, &pick_dma)) {
                /* 约束挑不出来：原样退回，绝不交出违反约束的地址。 */
                dma_free_coherent(pool->dev, need, cpu, dma);
                if (handle) {
                    *handle = DMA_MAPPING_ERROR;
                }
                return (void *)0;
            }
            blk->base = cpu;
            blk->base_dma = dma;
            blk->base_size = need;
            blk->cpu = pick_cpu;
            blk->dma = pick_dma;
        }
    }
    blk->in_use = 1;
    blk->next_free = (struct ldrv_pool_blk *)0;
    blk->next_all = pool->all;
    pool->all = blk;
    pool->live++;
    pool->total++;
    if (handle) {
        *handle = blk->dma;
    }
    return blk->cpu;
}

void dma_pool_free(struct dma_pool *pool, void *vaddr, dma_addr_t dma)
{
    struct ldrv_pool_blk *blk;

    if (!pool || !vaddr || (pool->used == 0)) {
        return;
    }
    for (blk = pool->all; blk; blk = blk->next_all) {
        if ((blk->cpu == vaddr) && (blk->dma == dma)) {
            break;
        }
    }
    if (!blk || (blk->in_use == 0)) {
        return;                            /* 不是本池的块 / 重复释放：不动状态 */
    }
    blk->in_use = 0;
    blk->next_free = pool->free_list;
    pool->free_list = blk;
    pool->live--;
}

int dma_pool_destroy(struct dma_pool *pool)
{
    struct ldrv_pool_blk *blk;

    if (!pool || (pool->used == 0)) {
        return -EINVAL;
    }
    if (pool->live != 0u) {
        return -EBUSY;                     /* 还有块在设备手里：一块都不放 */
    }
    blk = pool->all;
    while (blk) {
        struct ldrv_pool_blk *next = blk->next_all;

        dma_free_coherent(pool->dev, blk->base_size, blk->base, blk->base_dma);
        blk->base = (void *)0;
        blk->cpu = (void *)0;
        blk->dma = (dma_addr_t)0;
        blk->base_dma = (dma_addr_t)0;
        blk->base_size = 0u;
        blk->next_all = (struct ldrv_pool_blk *)0;
        blk->next_free = (struct ldrv_pool_blk *)0;
        blk->in_use = 0;
        blk = next;
    }
    pool->all = (struct ldrv_pool_blk *)0;
    pool->free_list = (struct ldrv_pool_blk *)0;
    pool->live = 0u;
    pool->total = 0u;
    pool->used = 0;
    pool->dev = (struct device *)0;
    pool->size = 0u;
    pool->align = 0u;
    pool->boundary = 0u;
    return 0;
}

/* ============================================================
 * 六点十二、dma_pool 的 devm 版：设备卸载时整池退回
 *
 *          `dmam_pool_create()` 只是「登记 + 转调」，语义边界在销毁一侧：
 *          设备要销毁时，驱动已经不在、没人再持有块地址，按 `dma_pool_destroy()`
 *          的 `-EBUSY` 拒收只会让板级一致性内存永久泄漏。所以这里**强制**收回：
 *          先把 live 清零（块已经无主），再整池退回，并把"强收了几个块"记进
 *          读数 —— 有驱动在卸载路径漏放块时，这个数会说话，而不是静默泄漏。
 * ============================================================ */

static u32 s_dma_pool_forced;

static void ldrv_pool_forced_clear(void)
{
    s_dma_pool_forced = 0u;
}

u32 arkrtos_ldrv_dma_pool_forced(void)
{
    return s_dma_pool_forced;
}

/* 把池从设备的登记表里摘掉（显式 destroy 与卸载释放共用）。池的 dev 指针
 * 在被 dma_pool_destroy() 清空之前必须用它定位表。 */
static void ldrv_pool_unregister(struct dma_pool *pool)
{
    struct device *dev;
    u32 i;

    if (!pool || !pool->dev) {
        return;
    }
    dev = pool->dev;
    for (i = 0u; i < dev->res_pool_used; i++) {
        if (dev->res_pool[i].pool == pool) {
            u32 k;

            for (k = i + 1u; k < dev->res_pool_used; k++) {
                dev->res_pool[k - 1u] = dev->res_pool[k];
            }
            dev->res_pool_used--;
            dev->res_pool[dev->res_pool_used].pool = (struct dma_pool *)0;
            break;
        }
    }
}

struct dma_pool *dmam_pool_create(const char *name, struct device *dev,
                                  arkrtos_uptr_t size, arkrtos_uptr_t align,
                                  arkrtos_uptr_t boundary)
{
    struct dma_pool *pool;

    if (!dev || !name) {
        return (struct dma_pool *)0;
    }
    if (dev->res_pool_used >= ARK_LDRV_DEVRES_POOL_MAX) {
        return (struct dma_pool *)0;       /* 登记表满：响亮失败 */
    }
    pool = dma_pool_create(name, dev, size, align, boundary);
    if (!pool) {
        return (struct dma_pool *)0;       /* 参数错/池表满，原样传出去 */
    }
    dev->res_pool[dev->res_pool_used].pool = pool;
    dev->res_pool_used++;
    return pool;
}

void dmam_pool_destroy(struct dma_pool *pool)
{
    if (!pool) {
        return;
    }
    ldrv_pool_unregister(pool);
    /* devm 版的销毁就是"给设备收尾"：还有活跃块时不能按 -EBUSY 留下板级
     * 内存与定长块表项（那块内存已经没人认得，留着才是真泄漏）。强收并计数。 */
    if (pool->live != 0u) {
        s_dma_pool_forced += pool->live;
        pool->live = 0u;
    }
    (void)dma_pool_destroy(pool);
}

void arkrtos_ldrv_devres_release_pool(struct device *dev)
{
    if (!dev) {
        return;
    }
    while (dev->res_pool_used > 0u) {
        struct dma_pool *pool;

        dev->res_pool_used--;
        pool = dev->res_pool[dev->res_pool_used].pool;
        dev->res_pool[dev->res_pool_used].pool = (struct dma_pool *)0;
        if (!pool) {
            continue;
        }
        /* 卸载路径：块已经无主，强收（见本节注释）。 */
        s_dma_pool_forced += pool->live;
        pool->live = 0u;
        (void)dma_pool_destroy(pool);
    }
}

/* ============================================================
 * 七、clk：句柄与 prepare/enable 深度在这里，速率与门控交板级
 * ============================================================ */

#define ARK_LDRV_CLK_MAX      4u
#define ARK_LDRV_CLK_NAME_MAX 16u

struct clk {
    u32           used;
    u32           refs;      /* clk_get 的引用计数，归零才回收槽位 */
    u32           prepared;  /* prepare 深度（Linux 语义：prepare 与 enable 各一层） */
    u32           enabled;   /* enable 深度 */
    const struct device *dev;
    char          name[ARK_LDRV_CLK_NAME_MAX];
};

static struct clk s_clks[ARK_LDRV_CLK_MAX];
static const struct arkrtos_ldrv_clk_ops *s_clk_ops;
static arkrtos_ldrv_clk_stats_t s_clk_stats;

const struct arkrtos_ldrv_clk_ops *arkrtos_ldrv_clk_set_ops(
    const struct arkrtos_ldrv_clk_ops *ops)
{
    const struct arkrtos_ldrv_clk_ops *prev = s_clk_ops;

    s_clk_ops = ops;
    return prev;
}

int32 arkrtos_ldrv_clk_stats(arkrtos_ldrv_clk_stats_t *out)
{
    if (!out) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    *out = s_clk_stats;
    return 0;
}

static int ldrv_clk_same(const struct clk *clk, const struct device *dev,
                         const char *id)
{
    return (clk->dev == dev) && (of_strcmp(clk->name, id ? id : "") == 0);
}

struct clk *clk_get(struct device *dev, const char *id)
{
    uint32 i;
    uint32 free_slot = ARK_LDRV_CLK_MAX;
    uint32 n;

    if (!dev || !id) {
        return (struct clk *)ERR_PTR(-EINVAL);
    }
    /* 名字要能整段装下：装不下就拒绝，截断会让两个不同的时钟别名成同一个
     * 句柄（那是最难查的一类错）。 */
    n = ldrv_cstr_len(id);
    if (n >= ARK_LDRV_CLK_NAME_MAX) {
        return (struct clk *)ERR_PTR(-ENAMETOOLONG);
    }
    for (i = 0u; i < ARK_LDRV_CLK_MAX; i++) {
        if (s_clks[i].used && ldrv_clk_same(&s_clks[i], dev, id)) {
            s_clks[i].refs++;
            s_clk_stats.gets++;
            return &s_clks[i];
        }
    }
    for (i = 0u; i < ARK_LDRV_CLK_MAX; i++) {
        if (!s_clks[i].used) {
            free_slot = i;
            break;
        }
    }
    if (free_slot >= ARK_LDRV_CLK_MAX) {
        s_clk_stats.exhausted++;
        return (struct clk *)ERR_PTR(-ENOMEM);
    }
    {
        struct clk *clk = &s_clks[free_slot];
        uint32 k;

        clk->used = 1u;
        clk->refs = 1u;
        clk->prepared = 0u;
        clk->enabled = 0u;
        clk->dev = dev;
        for (k = 0u; k < ARK_LDRV_CLK_NAME_MAX; k++) {
            clk->name[k] = '\0';
        }
        for (k = 0u; k < n; k++) {
            clk->name[k] = id[k];
        }
        s_clk_stats.gets++;
        return clk;
    }
}

void clk_put(struct clk *clk)
{
    if (!clk) {
        return;
    }
    s_clk_stats.puts++;
    if (clk->refs > 0u) {
        clk->refs--;
    }
    if (clk->refs == 0u) {
        /* 语义边界：句柄回收时不清零 prepared/enabled 深度 —— 那些计数属于
         * 硬件状态，回收句柄不等于关时钟；板级该关没关应该在驱动里显式做。 */
        clk->used = 0u;
        clk->dev = (const struct device *)0;
        clk->name[0] = '\0';
    }
}

/* devm_clk_get 的登记，由 release_all 调用。 */
void arkrtos_ldrv_devres_release_clk(struct device *dev)
{
    if (!dev) {
        return;
    }
    while (dev->res_clk_used > 0u) {
        dev->res_clk_used--;
        clk_put(dev->res_clk[dev->res_clk_used].clk);
        dev->res_clk[dev->res_clk_used].clk = (struct clk *)0;
    }
}

static struct clk *ldrv_devm_clk_get(struct device *dev, const char *id,
                                     int optional)
{
    struct clk *clk;

    if (!dev || !id) {
        return (struct clk *)ERR_PTR(-EINVAL);
    }
    /* 可选时钟：板级不认识这个 id 就回 NULL（不是错误），与 Linux 的
     * devm_clk_get_optional 同义。 */
    if (optional && s_clk_ops && s_clk_ops->get_rate &&
        s_clk_ops->get_rate(dev, id) == 0u) {
        return (struct clk *)0;
    }
    clk = clk_get(dev, id);
    if (IS_ERR(clk)) {
        return clk;
    }
    /* 每次 devm_clk_get 都占一行，**即使句柄相同**：每次调用都做过一次
     * clk_get（引用 +1），卸载时必须有对应的一次 clk_put，否则引用永远不归零、
     * 句柄槽悄悄漏掉。Linux 的 devres 也是每次调用挂一个节点。 */
    if (dev->res_clk_used >= ARK_LDRV_DEVRES_CLK_MAX) {
        clk_put(clk);
        return (struct clk *)ERR_PTR(-ENOMEM);
    }
    dev->res_clk[dev->res_clk_used].clk = clk;
    dev->res_clk_used++;
    return clk;
}

struct clk *devm_clk_get(struct device *dev, const char *id)
{
    return ldrv_devm_clk_get(dev, id, 0);
}

struct clk *devm_clk_get_optional(struct device *dev, const char *id)
{
    return ldrv_devm_clk_get(dev, id, 1);
}

int clk_prepare(struct clk *clk)
{
    if (!clk) {
        return -EINVAL;
    }
    s_clk_stats.prepares++;
    if (clk->prepared == 0u) {
        s_clk_stats.prepared++;
    }
    if (clk->prepared < 0xFFFFFFFFu) {
        clk->prepared++;
    }
    return 0;
}

void clk_unprepare(struct clk *clk)
{
    if (!clk) {
        return;
    }
    s_clk_stats.unprepares++;
    if (clk->prepared == 0u) {
        s_clk_stats.unbalanced++;
        return;
    }
    clk->prepared--;
}

int clk_enable(struct clk *clk)
{
    if (!clk) {
        return -EINVAL;
    }
    s_clk_stats.enables++;
    if (clk->enabled < 0xFFFFFFFFu) {
        clk->enabled++;
    }
    return 0;
}

void clk_disable(struct clk *clk)
{
    if (!clk) {
        return;
    }
    s_clk_stats.disables++;
    if (clk->enabled == 0u) {
        s_clk_stats.unbalanced++;
        return;
    }
    clk->enabled--;
}

int clk_prepare_enable(struct clk *clk)
{
    int rc = clk_prepare(clk);

    if (rc != 0) {
        return rc;
    }
    return clk_enable(clk);
}

void clk_disable_unprepare(struct clk *clk)
{
    clk_disable(clk);
    clk_unprepare(clk);
}

int clk_is_enabled(struct clk *clk)
{
    if (!clk) {
        return 0;
    }
    return (clk->enabled > 0u) ? 1 : 0;
}

const char *clk_get_name(const struct clk *clk)
{
    return clk ? clk->name : (const char *)0;
}

u32 clk_get_rate(struct clk *clk)
{
    if (!clk || !s_clk_ops || !s_clk_ops->get_rate) {
        return 0u;   /* 0 = 这一档不知道速率（见 clk.h 文件头） */
    }
    return s_clk_ops->get_rate((struct device *)clk->dev, clk->name);
}

int clk_set_rate(struct clk *clk, u32 hz)
{
    s_clk_stats.set_rates++;
    if (!clk) {
        return -EINVAL;
    }
    if (!s_clk_ops || !s_clk_ops->set_rate) {
        /* 不假装改成功：没装 ops 就回 -ENOTSUP，驱动据此报错而不是以为改了。 */
        return -ENOTSUP;
    }
    return s_clk_ops->set_rate((struct device *)clk->dev, clk->name, hz);
}

int32 clk_round_rate(struct clk *clk, u32 hz)
{
    uint32 out = 0u;
    int32 rc;

    s_clk_stats.round_rates++;
    if (!clk) {
        return -EINVAL;
    }
    if (!s_clk_ops || !s_clk_ops->round_rate) {
        /* 没有取整能力就如实回错：回 hz 等于承诺"板级必然接受这个频率"，那是
         * 编出来的保证。 */
        return -ENOTSUP;
    }
    rc = s_clk_ops->round_rate((struct device *)clk->dev, clk->name, hz, &out);
    if (rc != 0) {
        return rc;
    }
    return (int32)out;
}

/* ============================================================
 * 八、中断：request_irq 一族挂在内核中断账本上
 * ============================================================ */

/* 桥接表：Linux 处理器签名是 (int irq, void *dev_id)，内核账本的是
 * (uint32 irq, void *arg)。这里把"挂上去的那一份"记下来 —— free_irq 靠
 * dev_id 配对，enable/disable 靠 irq 找到人，都从这张表查。
 *
 * 为什么用定长表而不是把 dev_id 直接塞进账本的 arg：账本只存一个指针，
 * 而 free_irq 需要 **配对凭据**（Linux 语义：dev_id 不匹配就不该释放别人的
 * 线）。表项 16 条够用：LDRV 场景是 SoC 片上外设，4~8 个驱动封顶。
 *
 * **共享线**（IRQF_SHARED）：一条线上可以挂多条 action。内核账本仍然坚持
 * "一条线一个处理器"，扇出在这一层做 —— 对应 Linux 的 generic irq 层
 * （`__handle_irq_event_percpu` 遍历 action chain）。这样内核核心不必为共享
 * 改造：原生 RTOS 用户与别的 port 看到的账本语义不变。
 *
 * **线程化中断**（request_threaded_irq）：本层不创建线程，只把"待跑的下半部"
 * 排进定长队；真正的执行在任务上下文，由板级调
 * `arkrtos_ldrv_irq_thread_run()`。入队是纯记账：不分配、不睡、不回调驱动。
 * 同一个 action 只排一份（同 Linux 的 IRQS_PENDING 合并）。 */
#define LDRV_IRQ_REQ_MAX     16
#define LDRV_IRQ_LINE_MAX    LDRV_IRQ_REQ_MAX
#define LDRV_IRQ_THREAD_MAX  LDRV_IRQ_REQ_MAX

typedef struct {
    u32             irq;
    void           *dev_id;
    irq_handler_t   handler;    /* 硬上下文处理器；只登记下半部时为 0 */
    irq_handler_t   thread_fn;  /* 0 = 非线程化 */
    const char     *name;
    unsigned long   flags;
} ldrv_irq_req_t;

/* 一条线一份账（users = 这条线上挂了几条 action；0 = 空槽）。 */
typedef struct {
    u32 irq;
    u32 users;
} ldrv_irq_line_t;

/* 待跑的下半部。req 指向 action 槽：free_irq 会把对应条目摘掉，槽位复用后
 * 也不会把别人的下半部跑起来。 */
typedef struct {
    ldrv_irq_req_t *req;
    u32             irq;
    u32             oneshot;    /* 入队时已关线，跑完要开回来 */
} ldrv_irq_pend_t;

static ldrv_irq_req_t  s_irq_reqs[LDRV_IRQ_REQ_MAX];
static ldrv_irq_line_t s_irq_lines[LDRV_IRQ_LINE_MAX];
static u32             s_irq_reqs_used;    /* 当前 action 数（stats.irq_live） */
static u32             s_irq_requests;     /* 成功申请的累计次数（账本读数） */

static ldrv_irq_pend_t s_irq_pend[LDRV_IRQ_THREAD_MAX];
static u32             s_irq_pend_n;
static u32             s_irq_thread_runs;     /* 真正跑过的下半部次数 */
static u32             s_irq_thread_drops;    /* 队满丢弃（队深 = action 表深，正常不可达） */
static u32             s_irq_wake_no_thread;  /* 处理器返回 WAKE_THREAD 却没人接 */
static arkrtos_ldrv_irq_wake_fn s_irq_wake;

static int ldrv_irq_action_live(const ldrv_irq_req_t *req)
{
    return (req->handler != (irq_handler_t)0) ||
           (req->thread_fn != (irq_handler_t)0);
}

static ldrv_irq_req_t *ldrv_irq_find(u32 irq, void *dev_id, int need_id)
{
    u32 i;

    for (i = 0u; i < LDRV_IRQ_REQ_MAX; i++) {
        if (!ldrv_irq_action_live(&s_irq_reqs[i]) || s_irq_reqs[i].irq != irq) {
            continue;
        }
        if (need_id && (s_irq_reqs[i].dev_id != dev_id)) {
            continue;
        }
        return &s_irq_reqs[i];
    }
    return (ldrv_irq_req_t *)0;
}

/* 该线在表里的账；没挂过返回 0。 */
static ldrv_irq_line_t *ldrv_irq_line_find(u32 irq)
{
    u32 i;

    for (i = 0u; i < LDRV_IRQ_LINE_MAX; i++) {
        if ((s_irq_lines[i].users != 0u) && (s_irq_lines[i].irq == irq)) {
            return &s_irq_lines[i];
        }
    }
    return (ldrv_irq_line_t *)0;
}

/* 复位中断申请表（由 `arkrtos_ldrv_reset()` 调用）。有活着的 action 就拒绝：
 * 账本（内核 irq 核心）与这张表是一对，单方面清这里会让核心那边留下
 * 指向已消失槽位的处理器 —— 下一次 dispatch 调到空指针。 */
static int32 ldrv_irq_ledger_reset(void)
{
    u32 i;

    if (s_irq_reqs_used != 0u) {
        return ARKRTOS_LDRV_ERR_STATE;
    }
    for (i = 0u; i < LDRV_IRQ_REQ_MAX; i++) {
        s_irq_reqs[i].irq = 0u;
        s_irq_reqs[i].dev_id = (void *)0;
        s_irq_reqs[i].handler = (irq_handler_t)0;
        s_irq_reqs[i].thread_fn = (irq_handler_t)0;
        s_irq_reqs[i].name = (const char *)0;
        s_irq_reqs[i].flags = 0u;
    }
    for (i = 0u; i < LDRV_IRQ_LINE_MAX; i++) {
        s_irq_lines[i].irq = 0u;
        s_irq_lines[i].users = 0u;
    }
    for (i = 0u; i < LDRV_IRQ_THREAD_MAX; i++) {
        s_irq_pend[i].req = (ldrv_irq_req_t *)0;
        s_irq_pend[i].irq = 0u;
        s_irq_pend[i].oneshot = 0u;
    }
    s_irq_reqs_used = 0u;
    s_irq_requests = 0u;
    s_irq_pend_n = 0u;
    s_irq_thread_runs = 0u;
    s_irq_thread_drops = 0u;
    s_irq_wake_no_thread = 0u;
    s_irq_wake = (arkrtos_ldrv_irq_wake_fn)0;
    return ARKRTOS_LDRV_OK;
}

/* 这条线上挂了几条 action。不能只看线表的 users：那条账是缓存，真正的
 * 事实源是 action 表（free_irq 把 action 清掉后 users 才减一，两者在临界区
 * 之外会短暂不一致，所以审批一律从 action 表重算）。 */
static u32 ldrv_irq_users(u32 irq)
{
    u32 i;
    u32 n = 0u;

    for (i = 0u; i < LDRV_IRQ_REQ_MAX; i++) {
        if (ldrv_irq_action_live(&s_irq_reqs[i]) && (s_irq_reqs[i].irq == irq)) {
            n++;
        }
    }
    return n;
}

/* 入队（IRQ 上下文）。只做记账：不分配、不睡、不调这个层以外的东西。 */
static void ldrv_irq_enqueue(ldrv_irq_req_t *req)
{
    u32 i;
    ldrv_irq_pend_t *p;

    for (i = 0u; i < s_irq_pend_n; i++) {
        if (s_irq_pend[i].req == req) {
            return;                     /* 已排：合并，不重复跑（Linux IRQS_PENDING） */
        }
    }
    if (s_irq_pend_n >= LDRV_IRQ_THREAD_MAX) {
        s_irq_thread_drops++;           /* 队深 = action 表深，正常不可达 */
        return;
    }
    p = &s_irq_pend[s_irq_pend_n];
    p->req = req;
    p->irq = req->irq;
    p->oneshot = ((req->flags & IRQF_ONESHOT) != 0u) ? 1u : 0u;
    s_irq_pend_n++;

    /* ONESHOT：下半部跑完之前把线关住。电平型中断不关，会在异常出口立刻
     * 重新挂起，下半部永远排不上（Linux 的 IRQF_ONESHOT 就是干这个）。
     * 走账本的嵌套计数：用户自己 disable_irq 的层数不会被这里冲掉。 */
    if (p->oneshot != 0u) {
        (void)arkrtos_irq_disable(req->irq);
    }
    if (s_irq_wake != (arkrtos_ldrv_irq_wake_fn)0) {
        s_irq_wake();                   /* 只允许"唤醒一个任务"级别的动作 */
    }
}

/* 内核账本回调 → 本线的全部 Linux 处理器（共享线扇出）。
 * 返回 0 = 有人认领（账本记 handled）；1 = 全都说"不是我"（记 unclaimed，
 * 与 Linux 共享线上的 spurious 同口径）。 */
static int32 ldrv_irq_adapter(uint32 irq, void *arg)
{
    ldrv_irq_line_t *line = (ldrv_irq_line_t *)arg;
    u32 i;
    int32 handled = 0;

    if (line == (ldrv_irq_line_t *)0) {
        return 1;
    }
    /* 按登记顺序**全部**调一遍 —— Linux 共享线就是这样：每个处理器自己判断
     * 是不是它的设备，谁都不能假设"前面那个人处理了就没我的事"。 */
    for (i = 0u; i < LDRV_IRQ_REQ_MAX; i++) {
        ldrv_irq_req_t *req = &s_irq_reqs[i];
        irqreturn_t r;

        if (!ldrv_irq_action_live(req) || (req->irq != line->irq)) {
            continue;
        }
        if (req->handler == (irq_handler_t)0) {
            /* 只登记了下半部（申请时已强制 IRQF_ONESHOT）：硬上下文无事可做 */
            r = IRQ_WAKE_THREAD;
        } else {
            r = req->handler((int)irq, req->dev_id);
        }
        if (r == IRQ_WAKE_THREAD) {
            if (req->thread_fn != (irq_handler_t)0) {
                ldrv_irq_enqueue(req);
                handled = 1;            /* 排上下半部就算认领（Linux 同口径） */
            } else {
                s_irq_wake_no_thread++; /* 驱动返回了没人接的请求：计数，不假装处理 */
            }
        } else if (r == IRQ_HANDLED) {
            handled = 1;
        }
        /* IRQ_NONE：这条 action 说不是它，继续问下一条 */
    }
    return (handled != 0) ? 0 : 1;
}

int request_threaded_irq(unsigned int irq, irq_handler_t handler,
                         irq_handler_t thread_fn, unsigned long flags,
                         const char *name, void *dev_id)
{
    ldrv_irq_req_t *slot = (ldrv_irq_req_t *)0;
    ldrv_irq_line_t *line;
    u32 i;
    u32 users;

    if ((handler == (irq_handler_t)0) && (thread_fn == (irq_handler_t)0)) {
        return -EINVAL;
    }
    /* ONESHOT 是给"下半部在跑"用的屏蔽语义；没有下半部还声明它就是自相矛盾
     * （Linux 同样返回 -EINVAL）。 */
    if ((thread_fn == (irq_handler_t)0) && ((flags & IRQF_ONESHOT) != 0u)) {
        return -EINVAL;
    }
    /* 只登记下半部时必须 ONESHOT：没有硬处理器，线不在下半部跑完前关住，
     * 电平型中断会在入队的瞬间再次进异常，排队变成刷屏。Linux 同规。 */
    if ((handler == (irq_handler_t)0) && ((flags & IRQF_ONESHOT) == 0u)) {
        return -EINVAL;
    }
    if (s_irq_reqs_used >= LDRV_IRQ_REQ_MAX) {
        return -ENOMEM;
    }

    users = ldrv_irq_users((u32)irq);
    if (users != 0u) {
        /* 独占线上再挂一个（不管声明与否）：-EBUSY，与 Linux "irq 已被占用"同口径。
         * 共享线上挂独占的也拒 —— 两种语义混在一根线上，独占方会假设自己是
         * 唯一收件人而吞掉别人的事件。 */
        if ((flags & IRQF_SHARED) == 0u) {
            return -EBUSY;
        }
        for (i = 0u; i < LDRV_IRQ_REQ_MAX; i++) {
            if (ldrv_irq_action_live(&s_irq_reqs[i]) &&
                (s_irq_reqs[i].irq == (u32)irq) &&
                ((s_irq_reqs[i].flags & IRQF_SHARED) == 0u)) {
                return -EBUSY;          /* 线上已有独占者 */
            }
        }
        /* 同一 dev_id 在同一线上重复挂：同一个设备挂两次处理器是 bug，
         * 放手会让 free_irq 的配对失去唯一性。 */
        if (ldrv_irq_find((u32)irq, dev_id, 1) != (ldrv_irq_req_t *)0) {
            return -EBUSY;
        }
    }

    for (i = 0u; i < LDRV_IRQ_REQ_MAX; i++) {
        if (!ldrv_irq_action_live(&s_irq_reqs[i])) {
            slot = &s_irq_reqs[i];
            break;
        }
    }
    if (slot == (ldrv_irq_req_t *)0) {
        return -ENOMEM;
    }

    slot->irq = (u32)irq;
    slot->dev_id = dev_id;
    slot->handler = handler;
    slot->thread_fn = thread_fn;
    slot->name = name;
    slot->flags = flags;
    s_irq_reqs_used++;

    if (users == 0u) {
        /* 这条线的第一条 action：分配线账并真正挂到内核账本 */
        int32 rc;

        line = (ldrv_irq_line_t *)0;
        for (i = 0u; i < LDRV_IRQ_LINE_MAX; i++) {
            if (s_irq_lines[i].users == 0u) {
                line = &s_irq_lines[i];
                break;
            }
        }
        if (line == (ldrv_irq_line_t *)0) {
            slot->handler = (irq_handler_t)0;
            slot->thread_fn = (irq_handler_t)0;
            slot->irq = 0u;
            slot->dev_id = (void *)0;
            slot->name = (const char *)0;
            slot->flags = 0u;
            s_irq_reqs_used--;
            return -ENOMEM;
        }
        line->irq = (u32)irq;
        line->users = 1u;

        /* 触发类型必须在**上使能之前**编程：电平型 GPIO 的挂起位是在写 ICR
         * 那一刻按当前引脚电平置起来的，晚于 unmask 就会漏掉第一个事件。
         * 控制器不实现 set_type 时 -ENXIO 只表示"这一档问不出来"，不因此让
         * 申请失败（很多控制器靠硬件默认），但要计数，让"没设上"看得见。 */
        {
            unsigned int ttype = ldrv_trigger_type(flags);

            if (ttype != 0u) {
                if (irq_set_irq_type((unsigned int)irq, ttype) == -ENXIO) {
                    s_irq_type_missing++;
                }
            }
        }

        rc = arkrtos_irq_attach((u32)irq, ldrv_irq_adapter, line,
                                (name != (const char *)0) ? name : "ldrv");
        if (rc < 0) {
            /* 账本没挂上：线账与 action 一起回卷，别留下"表里有、账本没有" */
            line->users = 0u;
            line->irq = 0u;
            slot->handler = (irq_handler_t)0;
            slot->thread_fn = (irq_handler_t)0;
            slot->irq = 0u;
            slot->dev_id = (void *)0;
            slot->name = (const char *)0;
            slot->flags = 0u;
            s_irq_reqs_used--;
            switch (rc) {
            case ARKRTOS_IRQ_ERR_RANGE:  return -ERANGE;
            case ARKRTOS_IRQ_ERR_NOCHIP: return -ENODEV;
            case ARKRTOS_IRQ_ERR_EXIST:  return -EBUSY;
            case ARKRTOS_IRQ_ERR_NOSLOT: return -ENOMEM;
            default:                     return -EINVAL;
            }
        }
    } else {
        line = ldrv_irq_line_find((u32)irq);
        if (line != (ldrv_irq_line_t *)0) {
            line->users++;
        }
    }

    s_irq_requests++;
    return 0;
}

int request_irq(unsigned int irq, irq_handler_t handler, unsigned long flags,
                const char *name, void *dev_id)
{
    /* Linux 里 request_irq 就是"没有下半部"的 threaded 版本 */
    return request_threaded_irq(irq, handler, (irq_handler_t)0, flags, name, dev_id);
}

void free_irq(unsigned int irq, void *dev_id)
{
    ldrv_irq_req_t *req = ldrv_irq_find((u32)irq, dev_id, 1);
    ldrv_irq_line_t *line;
    u32 i;

    if (req == (ldrv_irq_req_t *)0) {
        return;                 /* 不是你的线：静默返回（与 Linux 同口径） */
    }
    req->handler = (irq_handler_t)0;
    req->thread_fn = (irq_handler_t)0;
    req->irq = 0u;
    req->dev_id = (void *)0;
    req->name = (const char *)0;
    req->flags = 0u;
    if (s_irq_reqs_used > 0u) {
        s_irq_reqs_used--;
    }

    /* 把还没跑的下半部摘掉：槽位会被下一个申请复用，留着旧指针就会调到
     * "别的新驱动"的下半部 —— 比不调用更糟（串设备）。 */
    for (i = 0u; i < s_irq_pend_n; ) {
        if (s_irq_pend[i].req == req) {
            u32 j;

            for (j = i; (j + 1u) < s_irq_pend_n; j++) {
                s_irq_pend[j] = s_irq_pend[j + 1u];
            }
            s_irq_pend_n--;
        } else {
            i++;
        }
    }

    /* 线账：只有最后一条 action 走人才把线从账本上摘掉（共享线的另一家
     * 还得收中断）。 */
    line = ldrv_irq_line_find((u32)irq);
    if (line != (ldrv_irq_line_t *)0) {
        if (line->users > 0u) {
            line->users--;
        }
        if (line->users == 0u) {
            (void)arkrtos_irq_detach((u32)irq);
            line->irq = 0u;
        }
    }
}

void enable_irq(unsigned int irq)
{
    /* 账本用返回值表达"enable 多于 disable"这类记账错误；Linux 的 enable_irq
     * 没有返回值，这里也不假装有 —— 错误会进账本的 enable_fail 计数，
     * 由 arkrtos_ldrv_stats() 的读数看见。 */
    (void)arkrtos_irq_enable((u32)irq);
}

void disable_irq_nosync(unsigned int irq)
{
    (void)arkrtos_irq_disable((u32)irq);
}

void disable_irq(unsigned int irq)
{
    /* 本 shim 里处理器在关中断上下文里跑、不阻塞，所以"等正在执行的处理器
     * 返回"这一步天然成立；nosync 与非 nosync 的区别在这里只剩语义。 */
    (void)arkrtos_irq_disable((u32)irq);
}

int irq_is_requested(unsigned int irq)
{
    return (ldrv_irq_find((u32)irq, (void *)0, 0) != (ldrv_irq_req_t *)0) ? 1 : 0;
}

int devm_request_threaded_irq(struct device *dev, unsigned int irq,
                              irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long flags, const char *name, void *dev_id)
{
    int rc;

    if (dev == (struct device *)0) {
        return -EINVAL;
    }
    if (dev->res_irq_used >= ARK_LDRV_DEVRES_IRQ_MAX) {
        return -ENOMEM;
    }
    rc = request_threaded_irq(irq, handler, thread_fn, flags, name, dev_id);
    if (rc != 0) {
        return rc;
    }
    dev->res_irq[dev->res_irq_used].irq = (u32)irq;
    dev->res_irq[dev->res_irq_used].dev_id = dev_id;
    dev->res_irq_used++;
    return 0;
}

int devm_request_irq(struct device *dev, unsigned int irq, irq_handler_t handler,
                     unsigned long flags, const char *name, void *dev_id)
{
    return devm_request_threaded_irq(dev, irq, handler, (irq_handler_t)0,
                                     flags, name, dev_id);
}

/* 由 arkrtos_ldrv_devres_release_all() 调用：设备卸载/探测失败时把
 * devm_request_irq 申请的线按逆序摘干净。摘漏的后果不是内存泄漏，而是
 * "线号上挂着一个已经 unmap 的设备" —— 下次中断进来处理器踩空指针。 */
void arkrtos_ldrv_devres_release_irq(struct device *dev)
{
    if (dev == (struct device *)0) {
        return;
    }
    while (dev->res_irq_used > 0u) {
        dev->res_irq_used--;
        free_irq((unsigned int)dev->res_irq[dev->res_irq_used].irq,
                 dev->res_irq[dev->res_irq_used].dev_id);
        dev->res_irq[dev->res_irq_used].irq = 0u;
        dev->res_irq[dev->res_irq_used].dev_id = (void *)0;
    }
}

/* ------------------------------------------------------------------
 * 线程化中断的"下半部泵"
 * @details IRQ 上下文只入队，真正的 thread_fn 在这里（任务上下文）执行。
 *          为什么不在中断里直接调 thread_fn：Linux 线程化中断的全部意义就是
 *          "允许这个处理器睡"（I2C/SPI 传输、mutex、msleep）。在关中断上下文
 *          里跑它，等于把驱动最危险的那部分代码放进最苛刻的执行环境。
 *
 *          ONESHOT 的复使能在下半部**跑完之后**：先跑再开线，否则开线的瞬间
 *          电平型中断立刻重入，同一件事排两遍。
 * ------------------------------------------------------------------ */

uint32 arkrtos_ldrv_irq_thread_run(void)
{
    u32 ran = 0u;

    for (;;) {
        ldrv_irq_pend_t job;
        irq_handler_t fn;
        void *dev_id;
        uint32 state;
        u32 i;

        /* 出队与入队要互斥：入队发生在中断上下文，会插在任务上下文的
         * 任何一条指令之间。 */
        state = ARKRTOS_ENTER_CRITICAL();
        if (s_irq_pend_n == 0u) {
            ARKRTOS_EXIT_CRITICAL(state);
            break;
        }
        job = s_irq_pend[0];
        for (i = 0u; (i + 1u) < s_irq_pend_n; i++) {
            s_irq_pend[i] = s_irq_pend[i + 1u];
        }
        s_irq_pend_n--;
        ARKRTOS_EXIT_CRITICAL(state);

        fn = job.req->thread_fn;
        dev_id = job.req->dev_id;
        if (fn != (irq_handler_t)0) {
            /* 下半部允许睡、允许长跑：这里是任务上下文 */
            (void)fn((int)job.irq, dev_id);
            s_irq_thread_runs++;
            ran++;
        }
        if (job.oneshot != 0u) {
            /* 线还在（action 没被释放）才开回来；释放已经把线摘了，
             * 再 enable 会返回记账错误。 */
            if (irq_is_requested(job.irq) != 0) {
                (void)arkrtos_irq_enable(job.irq);
            }
        }
    }
    return ran;
}

int32 arkrtos_ldrv_irq_thread_stats(arkrtos_ldrv_irq_thread_stats_t *out)
{
    if (out == (arkrtos_ldrv_irq_thread_stats_t *)0) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    out->pending        = s_irq_pend_n;
    out->runs           = s_irq_thread_runs;
    out->drops          = s_irq_thread_drops;
    out->wake_no_thread = s_irq_wake_no_thread;
    return ARKRTOS_LDRV_OK;
}

void arkrtos_ldrv_irq_thread_wake_set(arkrtos_ldrv_irq_wake_fn fn)
{
    s_irq_wake = fn;
}

/* ============================================================
 * 八点五、irq domain + irq_chip：hwirq → virq 的翻译与事件流
 *
 * @details 设计口径见 linux/irq.h 与 linux/irqdomain.h 的文件头。这里只补
 *          三条**实现**约定：
 *
 *          1) desc 表是定长的、按 virq 线性查找。为什么不按 virq 直接索引：
 *             virq 空间有 320 个位置，而真正带 irq_chip 的线只有动态区那几十
 *             条；直接索引要 320 份 desc（每份 24 字节 = 7.5 KiB）只为省掉
 *             一次线性查找，而这次查找不在热路径上 —— 每条中断的热路径走的是
 *             内核账本的 O(1) 下标，desc 只在「控制器编程 / 事件流整理」时查。
 *
 *          2) `request_irq()` 上使能**之前**先按 IRQF_TRIGGER_* 编程触发类型：
 *             电平型 GPIO 的挂起位是在写 ICR 的那一刻按当前引脚电平置起来的，
 *             晚于 unmask 就会漏掉第一个事件（板级资源上的
 *             IORESOURCE_IRQ_LOWLEVEL 等也在那里翻成 IRQ_TYPE_*）。
 *
 *          3) 域的使能/应答回调（交给内核账本的 set_enabled/ack）转发给这条
 *             线的 irq_chip；线没绑定 chip 时返回负值 —— 让 attach 失败，而不是
 *             挂上一条「永远不使能」的线然后说一切正常。
 * ============================================================ */

/* desc 表长度：一颗 i.MX6UL 有 5 路 GPIO，每路一个 32 线的域（建域时**全部**
 * 线都建 desc，见 irqdomain.h 的说明）= 160 条，再加每路两条父线（低/高 16 线
 * 合并线）= 10 条，共 170 条。192 是这个数向上取整；表满时 `ldrv_desc_ensure()`
 * 返回 NULL，`irq_set_chip_and_handler()` 回 -ENOMEM —— 响亮失败，不静默丢线。
 * 板级可 -D 覆盖（换一颗 GPIO 更多的芯片时改这里，而不是改实现）。 */
#ifndef ARK_LDRV_IRQ_DESC_MAX
#define ARK_LDRV_IRQ_DESC_MAX   192
#endif

/* 域表长度 = gpiochip 表长度上限（域的主体就是 gpiochip / 级联控制器）。 */
#define ARK_LDRV_IRQ_DOMAIN_MAX 8

typedef struct {
    u32             used;
    struct irq_desc desc;
} ldrv_irq_desc_slot_t;

/* 级联适配器：把内核账本的"处理器"接到 desc 的流处理器上。声明提前，
 * 因为父线 attach 在它定义之前。 */
static int32 ldrv_irq_chained_adapter(uint32 irq, void *arg);

static struct irq_domain    s_irq_domain_pool[ARK_LDRV_IRQ_DOMAIN_MAX];
static ldrv_irq_desc_slot_t s_irq_descs[ARK_LDRV_IRQ_DESC_MAX];
static u32                  s_irq_desc_used;

static struct irq_domain   *s_irq_domains[ARK_LDRV_IRQ_DOMAIN_MAX];
static arkrtos_irq_chip_t   s_irq_domain_chip[ARK_LDRV_IRQ_DOMAIN_MAX];
static const char           s_irq_domain_name[] = "irqdomain";
static u32                  s_irq_domain_count;
static u32                  s_irq_domain_virq_next;   /* 单调切块，不回收 */
static u32                  s_irq_domain_maps;        /* 已建映射数 */

static u32                  s_irq_generic_calls;      /* generic_handle_irq 次数 */
static u32                  s_irq_chained_calls;      /* 级联父线处理器次数 */
static u32                  s_irq_domain_bad;         /* 域层坏调用（参数/表满） */
static u32                  s_irq_type_missing;       /* request_irq 声明了触发类型但控制器不支持 */
static u32                  s_irq_wake_refused;       /* 控制器没有唤醒通路 / 唤醒编程失败次数 */
static u32                  s_irq_affinity_set;        /* 接受了的亲和性请求次数 */
static u32                  s_irq_affinity_refused;    /* 被拒的亲和性请求（空掩码 / 不含 CPU0） */
static u32                  s_irq_wake_leaked;         /* reset 时仍处于唤醒态的线数 */

static ldrv_irq_desc_slot_t *ldrv_desc_find(unsigned int irq)
{
    u32 i;

    for (i = 0u; i < ARK_LDRV_IRQ_DESC_MAX; i++) {
        if ((s_irq_descs[i].used != 0u) && (s_irq_descs[i].desc.irq_data.irq == irq)) {
            return &s_irq_descs[i];
        }
    }
    return (ldrv_irq_desc_slot_t *)0;
}

static ldrv_irq_desc_slot_t *ldrv_desc_ensure(unsigned int irq)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);
    u32 i;

    if (slot != (ldrv_irq_desc_slot_t *)0) {
        return slot;
    }
    for (i = 0u; i < ARK_LDRV_IRQ_DESC_MAX; i++) {
        if (s_irq_descs[i].used == 0u) {
            slot = &s_irq_descs[i];
            slot->used = 1u;
            slot->desc.irq_data.irq = irq;
            slot->desc.irq_data.hwirq = 0u;
            slot->desc.irq_data.chip = (struct irq_chip *)0;
            slot->desc.irq_data.domain = (struct irq_domain *)0;
            slot->desc.irq_data.chip_data = (void *)0;
            slot->desc.handle_irq = (irq_flow_handler_t)0;
            slot->desc.handler_data = (void *)0;
            slot->desc.wake_depth = 0u;
            s_irq_desc_used++;
            return slot;
        }
    }
    return (ldrv_irq_desc_slot_t *)0;
}

/* 把一条 desc 还回池子。只对"临时 desc"用：级联父线在没有域、也没有
 * irq_chip 时，这条 desc 纯粹是为了挂流处理器才建的（`irq_set_chained_handler_and_data`），
 * 摘掉处理器后它没有任何事实可留。域线的 desc 归域所有，不能在这里还
 * （域注销时统一清，`irq_domain_remove()`）；绑了 chip 的线归驱动所有。 */
static void ldrv_desc_release(ldrv_irq_desc_slot_t *slot)
{
    if (slot == (ldrv_irq_desc_slot_t *)0) {
        return;
    }
    slot->used = 0u;
    slot->desc.irq_data.irq = 0u;
    slot->desc.irq_data.hwirq = 0u;
    slot->desc.irq_data.chip = (struct irq_chip *)0;
    slot->desc.irq_data.domain = (struct irq_domain *)0;
    slot->desc.irq_data.chip_data = (void *)0;
    slot->desc.handle_irq = (irq_flow_handler_t)0;
    slot->desc.handler_data = (void *)0;
    slot->desc.wake_depth = 0u;
    if (s_irq_desc_used > 0u) {
        s_irq_desc_used--;
    }
}

/* ---- 线 → 控制器 ---------------------------------------------------- */

int irq_set_chip_and_handler(unsigned int irq, struct irq_chip *chip,
                             irq_flow_handler_t handle)
{
    ldrv_irq_desc_slot_t *slot;

    if ((chip == (struct irq_chip *)0) || (handle == (irq_flow_handler_t)0)) {
        return -EINVAL;
    }
    slot = ldrv_desc_ensure(irq);
    if (slot == (ldrv_irq_desc_slot_t *)0) {
        s_irq_domain_bad++;
        return -ENOMEM;
    }
    slot->desc.irq_data.chip = chip;
    slot->desc.handle_irq = handle;
    return 0;
}

void irq_set_chip_data(unsigned int irq, void *data)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);

    if (slot == (ldrv_irq_desc_slot_t *)0) {
        s_irq_domain_bad++;
        return;
    }
    slot->desc.irq_data.chip_data = data;
}

struct irq_data *irq_get_irq_data(unsigned int irq)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);

    return (slot != (ldrv_irq_desc_slot_t *)0) ? &slot->desc.irq_data : (struct irq_data *)0;
}

int irq_set_irq_type(unsigned int irq, unsigned int type)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);

    if ((slot == (ldrv_irq_desc_slot_t *)0) || (slot->desc.irq_data.chip == (struct irq_chip *)0)) {
        return -ENXIO;      /* 「这条线没有控制器」——调用方据此决定放弃还是只记录 */
    }
    if (slot->desc.irq_data.chip->irq_set_type == (int (*)(struct irq_data *, unsigned int))0) {
        return -ENXIO;
    }
    return slot->desc.irq_data.chip->irq_set_type(&slot->desc.irq_data, type);
}

/* ---- 亲和性与唤醒源 --------------------------------------------------
 *
 * 两块都只做「单核上说得通」的那一半，理由写在 linux/irq.h 的文件头：
 *   亲和性：带 CPU0 的掩码接受，不带 CPU0 的掩码拒绝（不是悄悄改成 CPU0）；
 *   唤醒：按引用计数问控制器，控制器没实现就回 -EOPNOTSUPP 且不记账。
 *
 * 为什么拒绝而不是改写掩码：驱动写 `irq_set_affinity(irq, cpumask_of(3))`
 * 的意图是「这条线的实时性要求只有 3 号核能满足」。悄悄挪到 CPU0 会让驱动
 * 以为约束已经生效，而实际上它在一个不合适的核上跑 —— 这是**静默的错误**，
 * 比明确 -EINVAL 危险得多。
 */

int irq_set_affinity_hint(unsigned int irq, const struct cpumask *m)
{
    if (ldrv_desc_find(irq) == (ldrv_irq_desc_slot_t *)0) {
        return -ENXIO;
    }
    if (m == (const struct cpumask *)0) {
        /* Linux 同名语义：NULL = 清除提示。提示本身没被本层保存，这里只是
         * 「接受」——不要为了「有副作用」去记一个假状态。 */
        return 0;
    }
    if ((cpumask_empty(m) != 0) || (cpumask_test_cpu(0u, m) == 0)) {
        s_irq_affinity_refused++;
        return -EINVAL;
    }
    s_irq_affinity_set++;
    return 0;
}

int irq_set_affinity(unsigned int irq, const struct cpumask *m)
{
    if (ldrv_desc_find(irq) == (ldrv_irq_desc_slot_t *)0) {
        return -ENXIO;
    }
    if ((m == (const struct cpumask *)0) || (cpumask_empty(m) != 0) ||
        (cpumask_test_cpu(0u, m) == 0)) {
        s_irq_affinity_refused++;
        return -EINVAL;
    }
    s_irq_affinity_set++;
    return 0;
}

int irq_set_wake(unsigned int irq, unsigned int on)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);

    if ((slot == (ldrv_irq_desc_slot_t *)0) ||
        (slot->desc.irq_data.chip == (struct irq_chip *)0)) {
        return -ENXIO;
    }
    if (slot->desc.irq_data.chip->irq_set_wake ==
        (int (*)(struct irq_data *, unsigned int))0) {
        /* 控制器没有唤醒通路：如实报，不记账。这是本层最重要的一条纪律 ——
         * 没有电源管理子系统时，「已设为唤醒源」只能由控制器回答。 */
        s_irq_wake_refused++;
        return -EOPNOTSUPP;
    }
    return slot->desc.irq_data.chip->irq_set_wake(&slot->desc.irq_data, on);
}

int enable_irq_wake(unsigned int irq)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);
    int rc;

    if ((slot == (ldrv_irq_desc_slot_t *)0) ||
        (slot->desc.irq_data.chip == (struct irq_chip *)0)) {
        return -ENXIO;
    }
    if (slot->desc.irq_data.chip->irq_set_wake ==
        (int (*)(struct irq_data *, unsigned int))0) {
        s_irq_wake_refused++;
        return -EOPNOTSUPP;
    }
    if (slot->desc.wake_depth == 0u) {
        /* 只有 0→1 才动硬件：两个驱动共用一条线时，第二个 enable 不该把
         * 第一个的配置再写一遍（对某些芯片是「重写中断寄存器」，会丢事件）。 */
        rc = slot->desc.irq_data.chip->irq_set_wake(&slot->desc.irq_data, 1u);
        if (rc != 0) {
            s_irq_wake_refused++;
            return rc;
        }
    }
    slot->desc.wake_depth++;
    return 0;
}

int disable_irq_wake(unsigned int irq)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);
    int rc;

    if ((slot == (ldrv_irq_desc_slot_t *)0) ||
        (slot->desc.irq_data.chip == (struct irq_chip *)0)) {
        return -ENXIO;
    }
    if (slot->desc.wake_depth == 0u) {
        return -EINVAL;     /* 本来就没开：不假装关成功 */
    }
    slot->desc.wake_depth--;
    if (slot->desc.wake_depth == 0u) {
        rc = slot->desc.irq_data.chip->irq_set_wake(&slot->desc.irq_data, 0u);
        if (rc != 0) {
            /* 控制器拒绝撤销：把计数还回去，让下一次 disable 还能重试。
             * 不还回去的话，驱动会以为「已关」，而硬件仍在唤醒。 */
            slot->desc.wake_depth++;
            s_irq_wake_refused++;
            return rc;
        }
    }
    return 0;
}

int irq_get_wake_depth(unsigned int irq)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);

    if (slot == (ldrv_irq_desc_slot_t *)0) {
        return -ENXIO;
    }
    return (int)slot->desc.wake_depth;
}

/* 把 IRQF_TRIGGER_* / IORESOURCE_IRQ_* 翻成 IRQ_TYPE_*。没有触发位返回 0。 */
static unsigned int ldrv_trigger_type(unsigned long flags)
{
    if ((flags & IRQF_TRIGGER_MASK) == 0u) {
        return 0u;
    }
    if ((flags & (IRQF_TRIGGER_LOW | IRQF_TRIGGER_HIGH)) != 0u) {
        return ((flags & IRQF_TRIGGER_LOW) != 0u) ? (unsigned int)IRQ_TYPE_LEVEL_LOW
                                                  : (unsigned int)IRQ_TYPE_LEVEL_HIGH;
    }
    if ((flags & (IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING)) ==
        (IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING)) {
        return (unsigned int)IRQ_TYPE_EDGE_BOTH;
    }
    return ((flags & IRQF_TRIGGER_RISING) != 0u) ? (unsigned int)IRQ_TYPE_EDGE_RISING
                                                 : (unsigned int)IRQ_TYPE_EDGE_FALLING;
}

/* ---- 事件流 --------------------------------------------------------- */

void handle_level_irq(struct irq_desc *desc)
{
    struct irq_data *d;

    if (desc == (struct irq_desc *)0) {
        return;
    }
    d = &desc->irq_data;
    /* 次序是硬的：先屏蔽（处理器跑完前不再收这条线），再应答（清掉已经挂起
     * 的那一次），再跑处理器，最后放开。电平型中断若先应答后处理，引脚还
     * 在有效电平上，出口立刻重新挂起 = 活锁。 */
    if ((d->chip != (struct irq_chip *)0) && (d->chip->irq_mask != (void (*)(struct irq_data *))0)) {
        d->chip->irq_mask(d);
    }
    if ((d->chip != (struct irq_chip *)0) && (d->chip->irq_ack != (void (*)(struct irq_data *))0)) {
        d->chip->irq_ack(d);
    }
    (void)arkrtos_irq_dispatch(d->irq);
    /* 出口守卫：处理器里调 disable_irq_nosync() 的（电平型按键驱动就这么做，
     * 见 board/imx6ull_100ask/drvgpiokey.c）必须保持屏蔽，不能在这里被放开，
     * 否则电平还在有效态，放开即重挂 = 活锁。对应 Linux 在
     * __handle_irq_event_percpu 之后查 IRQS_DISABLED 位再决定是否 unmask。
     * 注意这是"软件层 disable 位"，不是 irq_chip->irq_mask 的硬件态，
     * 两者语义不同，不能拿 irq_data 的 mask 状态代替。 */
    if ((d->chip != (struct irq_chip *)0) && (d->chip->irq_unmask != (void (*)(struct irq_data *))0)
        && (arkrtos_irq_is_masked(d->irq) == 0u)) {
        d->chip->irq_unmask(d);
    }
}

void handle_edge_irq(struct irq_desc *desc)
{
    struct irq_data *d;

    if (desc == (struct irq_desc *)0) {
        return;
    }
    d = &desc->irq_data;
    /* 边沿型：先应答再处理。应答晚于处理，处理期间新到的边沿会被一起清掉。 */
    if ((d->chip != (struct irq_chip *)0) && (d->chip->irq_ack != (void (*)(struct irq_data *))0)) {
        d->chip->irq_ack(d);
    }
    (void)arkrtos_irq_dispatch(d->irq);
}

void handle_simple_irq(struct irq_desc *desc)
{
    if (desc == (struct irq_desc *)0) {
        return;
    }
    (void)arkrtos_irq_dispatch(desc->irq_data.irq);
}

void generic_handle_irq(unsigned int irq)
{
    ldrv_irq_desc_slot_t *slot;

    s_irq_generic_calls++;
    slot = ldrv_desc_find(irq);
    if ((slot == (ldrv_irq_desc_slot_t *)0) ||
        (slot->desc.handle_irq == (irq_flow_handler_t)0)) {
        /* 没绑定流处理器：直接进内核账本，不静默丢。这条路径也是"域建了但
         * 驱动没 set_chip_and_handler"的兜底 —— 它仍会被计数（dispatches）。 */
        (void)arkrtos_irq_dispatch(irq);
        return;
    }
    slot->desc.handle_irq(&slot->desc);
}

/* ---- 级联 ----------------------------------------------------------- */

int irq_set_chained_handler_and_data(unsigned int irq,
                                     irq_flow_handler_t handler, void *data)
{
    ldrv_irq_desc_slot_t *slot;
    int32 rc;

    if (handler == (irq_flow_handler_t)0) {
        /* Linux 用同一个入口拆级联：handler 为 NULL = 摘掉父线的处理器。
         * 不提供这条路径的话，卸控制器时那条父线会一直挂着（下一个用户
         * attach 拿到 -EBUSY），而调用方只看得到一个"卸载失败"。 */
        slot = ldrv_desc_find(irq);
        if (slot == (ldrv_irq_desc_slot_t *)0) {
            return -ENODEV;
        }
        if (slot->desc.handle_irq == (irq_flow_handler_t)0) {
            return -ENODEV;   /* 本来就没挂：不当作成功，免得掩盖状态错 */
        }
        slot->desc.handle_irq = (irq_flow_handler_t)0;
        slot->desc.handler_data = (void *)0;
        rc = arkrtos_irq_detach(irq);
        if (rc < 0) {
            return (rc == ARKRTOS_IRQ_ERR_RANGE) ? -ERANGE : -EINVAL;
        }
        /* 父线是裸线（没有域、也没有 irq_chip）时，这条 desc 是为级联临时
         * 建的：摘掉处理器就一起还回池子。否则反复加载/卸载控制器会把
         * 192 条 desc 耗光，下一次 gpiochip 加载在 irq_set_chip_and_handler
         * 里拿到 -ENOMEM 却看不出是谁漏的。域线（父线本身是别的域的线，
         * 例如挂在 GPIO 扩展器上的二级控制器）归域所有，不能在这里还。 */
        if ((slot->desc.irq_data.domain == (struct irq_domain *)0) &&
            (slot->desc.irq_data.chip == (struct irq_chip *)0)) {
            ldrv_desc_release(slot);
        }
        return 0;
    }
    slot = ldrv_desc_ensure(irq);
    if (slot == (ldrv_irq_desc_slot_t *)0) {
        s_irq_domain_bad++;
        return -ENOMEM;
    }
    slot->desc.handle_irq = handler;
    slot->desc.handler_data = data;
    /* 父线挂到内核账本：挂上即上使能，这是「子控制器能被听见」的唯一开关。
     * 父线本身没有 irq_chip（GIC 的屏蔽/应答由 port 的异常出口负责），所以
     * 这里给 NULL 并不会让 dispatch 失败 —— 账本的 chip 是 GIC 那一个。 */
    rc = arkrtos_irq_attach(irq, ldrv_irq_chained_adapter, slot, "chained");
    if (rc < 0) {
        switch (rc) {
        case ARKRTOS_IRQ_ERR_RANGE:  return -ERANGE;
        case ARKRTOS_IRQ_ERR_NOCHIP: return -ENODEV;
        case ARKRTOS_IRQ_ERR_EXIST:  return -EBUSY;
        default:                     return -EINVAL;
        }
    }
    return 0;
}

void chained_irq_enter(struct irq_chip *chip, struct irq_desc *desc)
{
    (void)desc;
    if ((chip != (struct irq_chip *)0) && (chip->irq_mask != (void (*)(struct irq_data *))0)) {
        chip->irq_mask(&desc->irq_data);
    }
}

void chained_irq_exit(struct irq_chip *chip, struct irq_desc *desc)
{
    (void)desc;
    if ((chip != (struct irq_chip *)0) && (chip->irq_unmask != (void (*)(struct irq_data *))0)) {
        chip->irq_unmask(&desc->irq_data);
    }
}

/* 内核账本的处理器 → desc 的流处理器。返回 0 = 认领（父线的事件已被子控制器
 * 消化）；1 = desc 丢了（不该发生，但比踩空指针好）。 */
static int32 ldrv_irq_chained_adapter(uint32 irq, void *arg)
{
    ldrv_irq_desc_slot_t *slot = (ldrv_irq_desc_slot_t *)arg;

    (void)irq;
    if ((slot == (ldrv_irq_desc_slot_t *)0) ||
        (slot->desc.handle_irq == (irq_flow_handler_t)0)) {
        return 1;
    }
    s_irq_chained_calls++;
    slot->desc.handle_irq(&slot->desc);
    return 0;
}

/* ---- 线性域 --------------------------------------------------------- */

/* 内核账本里的控制器回调：转发给这条线的 irq_chip。 */
static int32 ldrv_domain_set_enabled(uint32 irq, int32 on)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);
    struct irq_data *d;

    if (slot == (ldrv_irq_desc_slot_t *)0) {
        return -1;
    }
    d = &slot->desc.irq_data;
    if (d->chip == (struct irq_chip *)0) {
        return -1;      /* 线没有控制器：让 attach 失败，别挂一条不会使能的线 */
    }
    if (on != 0) {
        if (d->chip->irq_unmask != (void (*)(struct irq_data *))0) {
            d->chip->irq_unmask(d);
        }
    } else {
        if (d->chip->irq_mask != (void (*)(struct irq_data *))0) {
            d->chip->irq_mask(d);
        }
    }
    return 0;
}

static int32 ldrv_domain_ack(uint32 irq)
{
    ldrv_irq_desc_slot_t *slot = ldrv_desc_find(irq);
    struct irq_data *d;

    if (slot == (ldrv_irq_desc_slot_t *)0) {
        return -1;
    }
    d = &slot->desc.irq_data;
    if ((d->chip != (struct irq_chip *)0) && (d->chip->irq_ack != (void (*)(struct irq_data *))0)) {
        d->chip->irq_ack(d);
    }
    return 0;
}

struct irq_domain *irq_domain_add_linear(struct device_node *of_node,
                                         unsigned int size,
                                         const struct irq_domain_ops *ops,
                                         void *host_data)
{
    struct irq_domain *d = (struct irq_domain *)0;
    arkrtos_irq_chip_t *kc;
    u32 i;
    u32 base;
    int32 rc;

    if ((size == 0u) || (size > 64u)) {
        s_irq_domain_bad++;
        return (struct irq_domain *)0;
    }
    for (i = 0u; i < ARK_LDRV_IRQ_DOMAIN_MAX; i++) {
        if (s_irq_domains[i] == (struct irq_domain *)0) {
            d = &s_irq_domain_pool[i];
            kc = &s_irq_domain_chip[i];
            break;
        }
    }
    if (d == (struct irq_domain *)0) {
        s_irq_domain_bad++;
        return (struct irq_domain *)0;
    }
    /* 从动态区顺序切块。起点在第一次建域时对齐到 ARKRTOS_IRQ_DOMAIN_BASE。 */
    if (s_irq_domain_virq_next == 0u) {
        s_irq_domain_virq_next = (u32)ARKRTOS_IRQ_DOMAIN_BASE;
    }
    base = s_irq_domain_virq_next;
    if ((base >= arkrtos_irq_max()) || (size > (arkrtos_irq_max() - base))) {
        s_irq_domain_bad++;     /* 动态区不够：响亮失败，不挤占主控制器线号 */
        return (struct irq_domain *)0;
    }

    d->name = s_irq_domain_name;
    d->ops = ops;
    d->host_data = host_data;
    d->of_node = of_node;
    d->size = size;
    d->virq_base = base;
    d->mapped[0] = 0u;
    d->mapped[1] = 0u;

    kc->name = s_irq_domain_name;
    kc->base = base;
    kc->lines = size;
    kc->set_enabled = ldrv_domain_set_enabled;
    kc->ack = ldrv_domain_ack;
    rc = arkrtos_irq_chip_register(kc);
    if (rc != ARKRTOS_IRQ_OK) {
        d->name = (const char *)0;
        s_irq_domain_bad++;
        return (struct irq_domain *)0;   /* 编号没被切走：next 不动 */
    }

    s_irq_domains[i] = d;
    s_irq_domain_count++;
    s_irq_domain_virq_next = base + size;
    return d;
}

int irq_domain_remove(struct irq_domain *domain)
{
    u32 i;
    u32 hwirq;

    if ((domain == (struct irq_domain *)0) || (domain->size == 0u)) {
        return -EINVAL;
    }
    for (i = 0u; i < ARK_LDRV_IRQ_DOMAIN_MAX; i++) {
        if (s_irq_domains[i] == domain) {
            break;
        }
    }
    if (i == ARK_LDRV_IRQ_DOMAIN_MAX) {
        return -EINVAL;      /* 不是本层建的域 */
    }
    /* 还有线挂着就拒：注销后复用的 virq 会撞上旧 desc（见 irqdomain.h）。 */
    for (hwirq = 0u; hwirq < domain->size; hwirq++) {
        if (arkrtos_irq_attached(domain->virq_base + hwirq) != 0u) {
            return -EBUSY;
        }
    }
    if (arkrtos_irq_chip_unregister(&s_irq_domain_chip[i]) != ARKRTOS_IRQ_OK) {
        return -EBUSY;
    }
    for (hwirq = 0u; hwirq < domain->size; hwirq++) {
        unsigned int virq = domain->virq_base + hwirq;
        ldrv_irq_desc_slot_t *slot;

        if ((domain->mapped[hwirq / 32u] & (1u << (hwirq % 32u))) == 0u) {
            continue;
        }
        if ((domain->ops != (const struct irq_domain_ops *)0) &&
            (domain->ops->unmap != (void (*)(struct irq_domain *, unsigned int))0)) {
            domain->ops->unmap(domain, virq);
        }
        slot = ldrv_desc_find(virq);
        if (slot != (ldrv_irq_desc_slot_t *)0) {
            /* 清整条 desc（含 chip/handler）：留着它，下一条复用这个 virq 的线
             * 会看到上一个控制器的回调。 */
            slot->used = 0u;
            slot->desc.irq_data.irq = 0u;
            slot->desc.irq_data.chip = (struct irq_chip *)0;
            slot->desc.irq_data.domain = (struct irq_domain *)0;
            slot->desc.irq_data.chip_data = (void *)0;
            slot->desc.handle_irq = (irq_flow_handler_t)0;
            slot->desc.handler_data = (void *)0;
            if (s_irq_desc_used > 0u) {
                s_irq_desc_used--;
            }
        }
    }
    domain->size = 0u;
    s_irq_domains[i] = (struct irq_domain *)0;
    if (s_irq_domain_count > 0u) {
        s_irq_domain_count--;
    }
    return 0;
}

unsigned int irq_create_mapping(struct irq_domain *domain,
                                irq_hw_number_t hwirq)
{
    unsigned int virq;
    ldrv_irq_desc_slot_t *slot;

    if ((domain == (struct irq_domain *)0) || (hwirq >= (irq_hw_number_t)domain->size)) {
        s_irq_domain_bad++;
        return 0u;
    }
    virq = domain->virq_base + (unsigned int)hwirq;
    /* desc 在这里就建：hwirq / domain 是 irq_data 的事实，而 irq_set_chip_and_handler
     * 只负责"谁处理"。Linux 的 irq_create_mapping 同样会在这一步分配 desc。 */
    slot = ldrv_desc_ensure(virq);
    if (slot == (ldrv_irq_desc_slot_t *)0) {
        s_irq_domain_bad++;
        return 0u;
    }
    slot->desc.irq_data.hwirq = hwirq;
    slot->desc.irq_data.domain = domain;

    if ((domain->mapped[hwirq / 32u] & (1u << (hwirq % 32u))) != 0u) {
        return virq;            /* 已建：幂等 */
    }
    if ((domain->ops != (const struct irq_domain_ops *)0) &&
        (domain->ops->map != (int (*)(struct irq_domain *, unsigned int, irq_hw_number_t))0)) {
        if (domain->ops->map(domain, virq, hwirq) != 0) {
            s_irq_domain_bad++;
            return 0u;
        }
    }
    domain->mapped[hwirq / 32u] |= (1u << (hwirq % 32u));
    s_irq_domain_maps++;
    return virq;
}

unsigned int irq_find_mapping(struct irq_domain *domain,
                              irq_hw_number_t hwirq)
{
    if ((domain == (struct irq_domain *)0) || (hwirq >= (irq_hw_number_t)domain->size)) {
        return 0u;
    }
    if ((domain->mapped[hwirq / 32u] & (1u << (hwirq % 32u))) == 0u) {
        return 0u;
    }
    return domain->virq_base + (unsigned int)hwirq;
}

/* ---- gpiochip 侧：把子线接到域上 ------------------------------------ */

/* 默认的 to_irq：Linux 的 gpiochip_to_irq 同义 —— 有了域之后，线偏移到 virq
 * 的翻译就是域自己的事，驱动不必再写一遍。驱动自己实现了 to_irq（比如要按
 * 触发类型做额外校验）就保留它，这里只在为空时补上。 */
static int ldrv_gpiochip_to_irq(struct gpio_chip *chip, unsigned int offset)
{
    unsigned int virq;

    if (chip->irqdomain == (struct irq_domain *)0) {
        return -ENOSYS;
    }
    if ((int)offset >= chip->ngpio) {
        return -EINVAL;
    }
    virq = irq_find_mapping(chip->irqdomain, (irq_hw_number_t)offset);
    return (virq == 0u) ? -ENOSYS : (int)virq;
}

int gpiochip_irqchip_add(struct gpio_chip *chip, struct irq_chip *irqchip,
                         unsigned int first_irq, irq_flow_handler_t handler,
                         unsigned int default_type)
{
    struct irq_domain *d;
    int i;
    int rc;

    (void)first_irq;    /* Linux 的历史参数：virq 由域分配，不再由调用方指定 */
    if ((chip == (struct gpio_chip *)0) || (irqchip == (struct irq_chip *)0) ||
        (handler == (irq_flow_handler_t)0) || (chip->ngpio <= 0)) {
        return -EINVAL;
    }
    if (chip->irqdomain != (struct irq_domain *)0) {
        return -EBUSY;
    }
    d = irq_domain_add_linear((chip->parent != (struct device *)0)
                                  ? (struct device_node *)chip->parent->of_node
                                  : (struct device_node *)0,
                              (unsigned int)chip->ngpio,
                              (const struct irq_domain_ops *)0, chip);
    if (d == (struct irq_domain *)0) {
        return -ENOMEM;
    }
    chip->irqdomain = d;
    chip->irq_base = d->virq_base;
    if (chip->to_irq == (int (*)(struct gpio_chip *, unsigned int))0) {
        chip->to_irq = ldrv_gpiochip_to_irq;
    }

    for (i = 0; i < chip->ngpio; i++) {
        unsigned int virq = irq_create_mapping(d, (irq_hw_number_t)i);

        if (virq == 0u) {
            rc = -ENOMEM;
            goto fail;
        }
        rc = irq_set_chip_and_handler(virq, irqchip, handler);
        if (rc != 0) {
            goto fail;
        }
        irq_set_chip_data(virq, chip);
        if (default_type != (unsigned int)IRQ_TYPE_NONE) {
            (void)irq_set_irq_type(virq, default_type);
        }
    }
    return 0;

fail:
    /* 回卷：留半个中断域的 gpiochip，`gpio_to_irq()` 会返回查得到但永远不触发
     * 的 virq —— 比没有中断更难查。 */
    (void)irq_domain_remove(d);
    chip->irqdomain = (struct irq_domain *)0;
    chip->irq_base = 0u;
    if (chip->to_irq == ldrv_gpiochip_to_irq) {
        chip->to_irq = (int (*)(struct gpio_chip *, unsigned int))0;
    }
    return rc;
}

int gpiochip_set_chained_irqchip(struct gpio_chip *chip,
                                 struct irq_chip *irqchip,
                                 unsigned int parent_irq,
                                 irq_flow_handler_t parent_handler)
{
    (void)irqchip;      /* 子控制器的回调在每条 virq 的 irq_data 里，父线不用它 */
    if ((chip == (struct gpio_chip *)0) || (parent_handler == (irq_flow_handler_t)0) ||
        (chip->irqdomain == (struct irq_domain *)0)) {
        return -EINVAL;
    }
    if (parent_irq == 0u) {
        return -EINVAL;
    }
    return irq_set_chained_handler_and_data(parent_irq, parent_handler, chip);
}

void gpiochip_irqchip_remove(struct gpio_chip *chip)
{
    if (chip == (struct gpio_chip *)0) {
        return;
    }
    if (chip->irqdomain != (struct irq_domain *)0) {
        (void)irq_domain_remove(chip->irqdomain);
        chip->irqdomain = (struct irq_domain *)0;
        chip->irq_base = 0u;
    }
    if (chip->to_irq == ldrv_gpiochip_to_irq) {
        chip->to_irq = (int (*)(struct gpio_chip *, unsigned int))0;
    }
}

/* 域层读数：与 sysfs 的"readable evidence"同口径 —— 没有读数就没法证明
 * "域真的建了、映射真的建了、级联真的跑过"。 */
int32 arkrtos_ldrv_irq_domain_stats(arkrtos_ldrv_irq_domain_stats_t *out)
{
    if (out == (arkrtos_ldrv_irq_domain_stats_t *)0) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    out->domains       = s_irq_domain_count;
    out->maps          = s_irq_domain_maps;
    out->descs         = s_irq_desc_used;
    out->generic_calls = s_irq_generic_calls;
    out->chained_calls = s_irq_chained_calls;
    out->bad_calls     = s_irq_domain_bad;
    out->type_missing  = s_irq_type_missing;
    out->wake_lines    = 0u;
    out->wake_depth    = 0u;
    out->wake_leaked   = s_irq_wake_leaked;
    out->affinity_set  = s_irq_affinity_set;
    out->affinity_refused = s_irq_affinity_refused;
    {
        u32 i;

        for (i = 0u; i < ARK_LDRV_IRQ_DESC_MAX; i++) {
            if ((s_irq_descs[i].used != 0u) && (s_irq_descs[i].desc.wake_depth != 0u)) {
                out->wake_lines++;
                out->wake_depth += s_irq_descs[i].desc.wake_depth;
            }
        }
    }
    out->wake_refused  = s_irq_wake_refused;
    return ARKRTOS_LDRV_OK;
}

static void ldrv_irq_domain_reset(void)
{
    u32 i;

    for (i = 0u; i < ARK_LDRV_IRQ_DESC_MAX; i++) {
        s_irq_descs[i].used = 0u;
        s_irq_descs[i].desc.irq_data.irq = 0u;
        s_irq_descs[i].desc.irq_data.chip = (struct irq_chip *)0;
        s_irq_descs[i].desc.irq_data.domain = (struct irq_domain *)0;
        s_irq_descs[i].desc.handle_irq = (irq_flow_handler_t)0;
        s_irq_descs[i].desc.handler_data = (void *)0;
        /* 唤醒态在这里**不**调 chip 撤销，也不静默丢掉：驱动忘 disable 的，
         * 计数进 wake_leaked，让 reset 的读数自己说出来。这里调 chip 反而危险
         * —— reset 可能发生在控制器已注销之后，那块寄存器已经不属于我们。*/
        if (s_irq_descs[i].desc.wake_depth != 0u) {
            s_irq_wake_leaked++;
        }
        s_irq_descs[i].desc.wake_depth = 0u;
    }
    for (i = 0u; i < ARK_LDRV_IRQ_DOMAIN_MAX; i++) {
        s_irq_domains[i] = (struct irq_domain *)0;
        s_irq_domain_pool[i].size = 0u;
        s_irq_domain_pool[i].virq_base = 0u;
    }
    s_irq_desc_used = 0u;
    s_irq_domain_count = 0u;
    s_irq_domain_virq_next = 0u;
    s_irq_domain_maps = 0u;
    s_irq_generic_calls = 0u;
    s_irq_chained_calls = 0u;
    s_irq_domain_bad = 0u;
    s_irq_type_missing = 0u;
    s_irq_wake_refused = 0u;
    s_irq_affinity_set = 0u;
    s_irq_affinity_refused = 0u;
    s_irq_wake_leaked = 0u;
}

/* ============================================================
 * 九、账本与初始化
 * ============================================================ */

/* 内置驱动由**板级**源文件用 module_platform_driver() 生成注册函数，这里显式
 * 调用 —— 不用链接段（没有任何板级的链接脚本需要为它改动）。声明的唯一真源
 * 是 arkrtos_ldrv.h：内核核心只认这一个契约，不出现任何芯片名。 */

int32 arkrtos_ldrv_stats(arkrtos_ldrv_stats_t *out)
{
    uint32 i;
    uint32 live = 0u;

    if (!out) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    for (i = 0u; i < s_devs_used; i++) {
        live += arkrtos_ldrv_devres_used(&s_devs[i]->dev);
    }
    out->devices      = s_devs_used;
    out->drivers      = s_drvs_used;
    out->probed       = s_probed;
    out->probe_failed = s_probe_failed;
    out->chips        = 0u;
    for (i = 0u; i < ARKRTOS_LDRV_MAX_CHIP; i++) {
        if (s_chips[i].chip) {
            out->chips++;
        }
    }
    out->gpios        = s_gpios;
    out->requests     = s_requests;
    out->heap_bytes   = (uint32)sizeof(s_heap);
    out->heap_used    = s_heap_used;
    out->heap_peak    = s_heap_peak;
    out->heap_fail    = s_heap_fail;
    out->devres_live  = live;
    out->irq_live     = s_irq_reqs_used;
    out->irq_requests = s_irq_requests;
    return ARKRTOS_LDRV_OK;
}

uint32 arkrtos_ldrv_device_count(void)
{
    return s_devs_used;
}

/* /sys 的设备枚举视图：先平台设备（登记顺序），再只带属性的非平台设备。
 * 同一台设备只出现一次（ldrv_sysfs_note_owner() 已排除平台设备）。 */
uint32 arkrtos_ldrv_devs_count(void)
{
    return s_devs_used + s_sysfs_owner_used;
}

struct device *arkrtos_ldrv_devs_at(uint32 idx)
{
    if (idx < s_devs_used) {
        return (struct device *)s_devs[idx];
    }
    idx -= s_devs_used;
    if (idx < s_sysfs_owner_used) {
        return s_sysfs_owner[idx];
    }
    return (struct device *)0;
}

uint32 arkrtos_ldrv_probed_count(void)
{
    return s_probed;
}

uint32 arkrtos_ldrv_failed_count(void)
{
    return s_probe_failed;
}

int32 arkrtos_ldrv_init(void)
{
    ldrv_blk_t *blk;
    int rc;

    /* 首次调用：把 arena 初始化成一个大空闲块。重复调用保持原状。 */
    blk = (ldrv_blk_t *)ldrv_heap_base();
    if (blk->size == 0u && blk->used == 0u) {
        blk->size = (uint32)sizeof(s_heap) - LDRV_BLK_HDR;
        blk->used = 0u;
    }

    rc = arkrtos_ldrv_register_builtin_drivers();
    if (rc != 0) {
        /* 别把所有原因折叠成同一个码：表满（-ENOMEM）说明账本开小了，
         * 与"驱动本身的 probe 指针没填"（-EINVAL）是两类问题，混在一起
         * 只会看到"init 失败、所有驱动都没 probe"。 */
        s_last_error = (rc == -ENOMEM) ? "builtin driver table full"
                                       : "builtin driver register failed";
        return (rc == -ENOMEM) ? ARKRTOS_LDRV_ERR_NOSLOT : ARKRTOS_LDRV_ERR_STATE;
    }
    return arkrtos_ldrv_probe_all();
}

/* ============================================================
 * 十、sysfs：属性登记与 show/store 派发（本层没有 /sys 文件系统）
 *
 *          Linux 驱动把「哪个值叫什么、谁能读、谁能写」写成静态属性表，
 *          用户态 `cat`/`echo` 就拿到它。本层做的是这张表的**语义**：
 *          同名冲突、表满、分组前缀、按名派发、mode 判权限、没有回调回
 *          `-EIO`。不做的是文件系统本身（inode/目录项/poll）—— 那需要
 *          VFS，而本层连 `open()` 都没有。
 *
 *          派发入口 `arkrtos_ldrv_sysfs_read()/write()` 就是本层的 `cat`/
 *          `echo`：门禁用它逐条对账，板级/示例也可以把它接给小 shell。
 *          所以「属性真的能读能写」是被验证过的，不是「结构体填对了」。
 * ============================================================ */

/* 属性页大小：Linux 的 sysfs show 回调拿到的就是 PAGESIZE（4 KiB）缓冲。
 * 常量在 <linux/sysfs.h> 里（驱动侧也要用它交代缓冲大小）。 */
#define ARK_LDRV_PAGE_SIZE ARK_SYSFS_PAGE_SIZE

/* 卸载时没经 devm 登记、仍留在表上的属性数：驱动漏了 sysfs_remove_group()
 * 的证据。Linux 下这种漏叫「sysfs 目录项指向已释放内存」，这里能计数。 */
static uint32 s_sysfs_leftover;

static void ldrv_sysfs_forced_clear(void)
{
    s_sysfs_leftover = 0u;
}

u32 arkrtos_ldrv_sysfs_leftover(void)
{
    return s_sysfs_leftover;
}

/* 定长拷贝（cap 含 NUL），返回写下的长度；超长由调用方先判。 */
static uint32 ldrv_str_copy(char *dst, uint32 cap, const char *src)
{
    uint32 n = 0u;

    if (!dst || cap == 0u) {
        return 0u;
    }
    while (src && src[n] && (n + 1u) < cap) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
    return n;
}

static int32 ldrv_str_same(const char *a, const char *b)
{
    uint32 i = 0u;

    if (!a || !b) {
        return 0;
    }
    while (a[i] && b[i]) {
        if (a[i] != b[i]) {
            return 0;
        }
        i++;
    }
    return (a[i] == b[i]) ? 1 : 0;
}

/* 按登记名查表，命中返回下标，否则 -1。 */
static int32 ldrv_sysfs_find(const struct device *dev, const char *name)
{
    u32 i;

    if (!dev || !name) {
        return -1;
    }
    for (i = 0u; i < dev->sysfs_used; i++) {
        if (ldrv_str_same(dev->sysfs[i].name, name)) {
            return (int32)i;
        }
    }
    return -1;
}

static void ldrv_sysfs_clear_slot(struct device *dev, u32 idx)
{
    u32 k;

    for (k = idx + 1u; k < dev->sysfs_used; k++) {
        dev->sysfs[k - 1u] = dev->sysfs[k];
    }
    dev->sysfs_used--;
    dev->sysfs[dev->sysfs_used].attr = (const struct attribute *)0;
    dev->sysfs[dev->sysfs_used].name[0] = '\0';
    ldrv_sysfs_drop_owner(dev);
}

/* 登记一条：名字已拼好（含分组前缀）。同名 -EEXIST、表满 -ENOSPC、
 * 名字装不下一律 -ENAMETOOLONG —— 截断名字会让两个属性撞成一个。 */
static int ldrv_sysfs_add(struct device *dev, const struct attribute *attr,
                          const char *name)
{
    if (!dev || !attr || !attr->name || !name) {
        return -EINVAL;
    }
    if (dev->sysfs_used >= ARK_LDRV_SYSFS_MAX) {
        return -ENOSPC;
    }
    if (ldrv_sysfs_find(dev, name) >= 0) {
        return -EEXIST;
    }
    if (ldrv_cstr_len(name) + 1u > ARK_LDRV_SYSFS_NAME_MAX) {
        return -ENAMETOOLONG;
    }
    (void)ldrv_str_copy(dev->sysfs[dev->sysfs_used].name,
                        ARK_LDRV_SYSFS_NAME_MAX, name);
    dev->sysfs[dev->sysfs_used].attr = attr;
    dev->sysfs_used++;
    ldrv_sysfs_note_owner(dev);
    return 0;
}

static void ldrv_sysfs_del_name(struct device *dev, const char *name)
{
    int32 idx;

    if (!dev) {
        return;
    }
    idx = ldrv_sysfs_find(dev, name);
    if (idx >= 0) {
        ldrv_sysfs_clear_slot(dev, (u32)idx);
    }
}

/* 属性名 = 组名前缀 + 属性名的拼装；返回 0 成功、-ENAMETOOLONG 装不下。 */
static int ldrv_sysfs_full_name(const struct attribute_group *grp,
                                const struct attribute *attr, char *out,
                                uint32 cap)
{
    uint32 n = 0u;

    if (!grp || !attr || !attr->name || !out) {
        return -EINVAL;
    }
    if (grp->name && grp->name[0]) {
        n = ldrv_cstr_len(grp->name);
        if (n + 1u >= cap) {
            return -ENAMETOOLONG;
        }
        (void)ldrv_str_copy(out, cap, grp->name);
        out[n++] = '.';
        out[n] = '\0';
        if (n + ldrv_cstr_len(attr->name) + 1u > cap) {
            return -ENAMETOOLONG;
        }
        (void)ldrv_str_copy(out + n, cap - n, attr->name);
        return 0;
    }
    if (ldrv_cstr_len(attr->name) + 1u > cap) {
        return -ENAMETOOLONG;
    }
    (void)ldrv_str_copy(out, cap, attr->name);
    return 0;
}

int sysfs_create_file(struct device *dev, const struct attribute *attr)
{
    if (!dev || !attr || !attr->name) {
        return -EINVAL;
    }
    return ldrv_sysfs_add(dev, attr, attr->name);
}

void sysfs_remove_file(struct device *dev, const struct attribute *attr)
{
    u32 i;

    if (!dev || !attr) {
        return;
    }
    for (i = 0u; i < dev->sysfs_used; i++) {
        if (dev->sysfs[i].attr == attr) {
            ldrv_sysfs_clear_slot(dev, i);
            return;
        }
    }
}

int sysfs_create_group(struct device *dev, const struct attribute_group *grp)
{
    uint32 made = 0u;
    uint32 i;
    int rc = 0;

    if (!dev || !grp || !grp->attrs) {
        return -EINVAL;
    }
    for (i = 0u; grp->attrs[i]; i++) {
        char name[ARK_LDRV_SYSFS_NAME_MAX];

        rc = ldrv_sysfs_full_name(grp, grp->attrs[i], name, sizeof(name));
        if (rc == 0) {
            rc = ldrv_sysfs_add(dev, grp->attrs[i], name);
        }
        if (rc != 0) {
            break;
        }
        made++;
    }
    if (rc != 0) {
        /* 整组回卷：建到一半失败时把本组已经建好的摘掉，不留半个接口
         * （Linux internal_create_group() 同口径）。 */
        uint32 k;

        for (k = 0u; k < made; k++) {
            char name[ARK_LDRV_SYSFS_NAME_MAX];

            if (ldrv_sysfs_full_name(grp, grp->attrs[k], name,
                                     sizeof(name)) == 0) {
                ldrv_sysfs_del_name(dev, name);
            }
        }
    }
    return rc;
}

void sysfs_remove_group(struct device *dev, const struct attribute_group *grp)
{
    uint32 i;

    if (!dev || !grp || !grp->attrs) {
        return;
    }
    for (i = 0u; grp->attrs[i]; i++) {
        char name[ARK_LDRV_SYSFS_NAME_MAX];

        if (ldrv_sysfs_full_name(grp, grp->attrs[i], name, sizeof(name)) == 0) {
            ldrv_sysfs_del_name(dev, name);
        }
    }
}

int sysfs_create_groups(struct device *dev,
                        const struct attribute_group **groups)
{
    uint32 i;

    if (!dev) {
        return -EINVAL;
    }
    for (i = 0u; groups && groups[i]; i++) {
        int rc = sysfs_create_group(dev, groups[i]);

        if (rc != 0) {
            /* 最多回卷已经建好的那几组（组 0..i-1）。 */
            uint32 k;

            for (k = 0u; k < i; k++) {
                sysfs_remove_group(dev, groups[k]);
            }
            return rc;
        }
    }
    return 0;
}

void sysfs_remove_groups(struct device *dev,
                         const struct attribute_group **groups)
{
    uint32 i;

    if (!dev) {
        return;
    }
    for (i = 0u; groups && groups[i]; i++) {
        sysfs_remove_group(dev, groups[i]);
    }
}

int device_create_file(struct device *dev, const struct device_attribute *attr)
{
    if (!dev || !attr) {
        return -EINVAL;
    }
    return sysfs_create_file(dev, &attr->attr);
}

void device_remove_file(struct device *dev,
                        const struct device_attribute *attr)
{
    if (dev && attr) {
        sysfs_remove_file(dev, &attr->attr);
    }
}

int device_add_groups(struct device *dev,
                      const struct attribute_group **groups)
{
    return sysfs_create_groups(dev, groups);
}

void device_remove_groups(struct device *dev,
                          const struct attribute_group **groups)
{
    sysfs_remove_groups(dev, groups);
}

void devm_device_remove_group(struct device *dev,
                              const struct attribute_group *grp);

/* devm 版：登记进设备的 devres，卸载时自动摘。表满/建组失败都回错误，
 * 不把「登记了但没建」的半条留在表里。 */
int devm_device_add_group(struct device *dev, const struct attribute_group *grp)
{
    int rc;

    if (!dev || !grp) {
        return -EINVAL;
    }
    if (dev->res_sysfs_used >= ARK_LDRV_DEVRES_SYSFS_MAX) {
        return -ENOSPC;
    }
    rc = sysfs_create_group(dev, grp);
    if (rc != 0) {
        return rc;
    }
    dev->res_sysfs[dev->res_sysfs_used].grp = grp;
    dev->res_sysfs_used++;
    return 0;
}

int devm_device_add_groups(struct device *dev,
                           const struct attribute_group **groups)
{
    uint32 i;

    if (!dev) {
        return -EINVAL;
    }
    for (i = 0u; groups && groups[i]; i++) {
        int rc = devm_device_add_group(dev, groups[i]);

        if (rc != 0) {
            /* 回卷：本组及前面建好的都摘掉，devres 登记一并退回。 */
            uint32 k;

            for (k = 0u; k < i; k++) {
                devm_device_remove_group(dev, groups[k]);
            }
            return rc;
        }
    }
    return 0;
}

/* 从 devres 表里摘掉一组登记（显式 remove 与卸载释放共用），返回是否摘到。 */
static int32 ldrv_sysfs_drop_devres(struct device *dev,
                                    const struct attribute_group *grp)
{
    u32 i;

    for (i = 0u; i < dev->res_sysfs_used; i++) {
        if (dev->res_sysfs[i].grp == grp) {
            u32 k;

            for (k = i + 1u; k < dev->res_sysfs_used; k++) {
                dev->res_sysfs[k - 1u] = dev->res_sysfs[k];
            }
            dev->res_sysfs_used--;
            dev->res_sysfs[dev->res_sysfs_used].grp =
                (const struct attribute_group *)0;
            return 1;
        }
    }
    return 0;
}

void devm_device_remove_group(struct device *dev,
                              const struct attribute_group *grp)
{
    if (!dev || !grp) {
        return;
    }
    sysfs_remove_group(dev, grp);
    (void)ldrv_sysfs_drop_devres(dev, grp);
}

void devm_device_remove_groups(struct device *dev,
                               const struct attribute_group **groups)
{
    uint32 i;

    if (!dev) {
        return;
    }
    for (i = 0u; groups && groups[i]; i++) {
        devm_device_remove_group(dev, groups[i]);
    }
}

/* 设备卸载时的属性回卷：先摘 devm 登记的组（逆序，与登记相反），再把
 * 剩下**没经 devm 登记**的属性全部扔掉并计数 —— 驱动忘了 sysfs_remove_group()
 * 是驱动自己的 bug，读数要看得见（`arkrtos_ldrv_sysfs_leftover()`），
 * 但设备已经不存在时留着这些入口只会把用户态引到已释放的驱动数据上。 */
static void ldrv_sysfs_release(struct device *dev)
{
    if (!dev) {
        return;
    }
    while (dev->res_sysfs_used > 0u) {
        const struct attribute_group *grp;

        dev->res_sysfs_used--;
        grp = dev->res_sysfs[dev->res_sysfs_used].grp;
        dev->res_sysfs[dev->res_sysfs_used].grp =
            (const struct attribute_group *)0;
        if (grp) {
            sysfs_remove_group(dev, grp);
        }
    }
    s_sysfs_leftover += dev->sysfs_used;
    dev->sysfs_used = 0u;
    ldrv_sysfs_drop_owner(dev);
    {
        u32 i;

        for (i = 0u; i < ARK_LDRV_SYSFS_MAX; i++) {
            dev->sysfs[i].attr = (const struct attribute *)0;
            dev->sysfs[i].name[0] = '\0';
        }
    }
}

/* ---- 派发入口：本层的 `cat` / `echo` ---------------------------------- */

u32 arkrtos_ldrv_sysfs_count(const struct device *dev)
{
    return dev ? dev->sysfs_used : 0u;
}

const char *arkrtos_ldrv_sysfs_name(const struct device *dev, u32 idx)
{
    if (!dev || idx >= dev->sysfs_used) {
        return (const char *)0;
    }
    return dev->sysfs[idx].name;
}

/* show 回调拿到的是 Linux 那样的一页缓冲：先用内部页接，再按调用者的容量
 * 拷贝 —— 否则一个按 PAGESIZE 写的 show（`sysfs_emit` 的标准写法）会把
 * 小缓冲写穿。返回值 = 拷贝后的长度（不含 NUL）。 */
static char s_sysfs_page[ARK_LDRV_PAGE_SIZE];

int32 arkrtos_ldrv_sysfs_read(struct device *dev, const char *name,
                              char *buf, u32 len)
{
    int32 idx;
    const struct device_attribute *da;
    ssize_t n;
    u32 copy;

    if (!dev || !name || !buf || len < 2u) {
        return -EINVAL;
    }
    idx = ldrv_sysfs_find(dev, name);
    if (idx < 0) {
        return -ENOENT;
    }
    if ((dev->sysfs[idx].attr->mode & 0444u) == 0u) {
        return -EACCES;      /* 只写属性：Linux 是 VFS 在 open() 时拒绝 */
    }
    da = to_dev_attr(dev->sysfs[idx].attr);
    if (!da->show) {
        return -EIO;         /* Linux dev_attr_show：没有 show 就是 -EIO */
    }
    n = da->show(dev, (struct device_attribute *)da, s_sysfs_page);
    if (n < 0) {
        return (int32)n;
    }
    if (n > (ssize_t)(ARK_LDRV_PAGE_SIZE - 1u)) {
        n = (ssize_t)(ARK_LDRV_PAGE_SIZE - 1u);   /* 一页装不下：可见地截断 */
    }
    s_sysfs_page[n] = '\0';
    copy = (u32)n;
    if (copy > len - 1u) {
        copy = len - 1u;
    }
    {
        u32 i;

        for (i = 0u; i < copy; i++) {
            buf[i] = s_sysfs_page[i];
        }
        buf[copy] = '\0';
    }
    return (int32)copy;
}

int32 arkrtos_ldrv_sysfs_write(struct device *dev, const char *name,
                               const char *buf, u32 len)
{
    int32 idx;
    const struct device_attribute *da;
    ssize_t n;

    if (!dev || !name || !buf) {
        return -EINVAL;
    }
    idx = ldrv_sysfs_find(dev, name);
    if (idx < 0) {
        return -ENOENT;
    }
    if ((dev->sysfs[idx].attr->mode & 0222u) == 0u) {
        return -EACCES;      /* 只读属性：`echo` 到它上面必须是权限错 */
    }
    da = to_dev_attr(dev->sysfs[idx].attr);
    if (!da->store) {
        return -EIO;
    }
    n = da->store(dev, (struct device_attribute *)da, buf, (size_t)len);
    if (n < 0) {
        return (int32)n;
    }
    return (int32)n;
}

/* ---- sysfs_emit 一族 ---------------------------------------------------- */

/* 把格式化输出暂时接到调用者的页上。返回写下的字节数（不含 NUL），发生
 * 截断时返回值就是容量 - 1。 */
static int ldrv_emit(char *buf, uint32 cap, const char *fmt, va_list ap)
{
    char   *prev_buf;
    uint32  prev_cap;
    uint32  prev_len;
    uint32  prev_ovf;
    int     n;

    prev_buf = s_out_buf;
    prev_cap = s_out_cap;
    prev_len = s_out_len;
    prev_ovf = s_out_ovf;
    s_out_buf = buf;
    s_out_cap = cap;
    s_out_len = 0u;
    s_out_ovf = 0u;
    ldrv_vformat(fmt, ap);
    buf[s_out_len] = '\0';
    n = (int)s_out_len;
    s_out_buf = prev_buf;
    s_out_cap = prev_cap;
    s_out_len = prev_len;
    s_out_ovf = prev_ovf;
    return n;
}

int sysfs_emit(char *buf, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (!buf || !fmt) {
        return -EINVAL;
    }
    va_start(ap, fmt);
    n = ldrv_emit(buf, ARK_LDRV_PAGE_SIZE, fmt, ap);
    va_end(ap);
    return n;
}

int sysfs_emit_at(char *buf, int at, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (!buf || !fmt) {
        return -EINVAL;
    }
    if (at < 0 || (uint32)at >= ARK_LDRV_PAGE_SIZE) {
        return 0;            /* Linux 在这里 WARN：偏移越界，什么都不写 */
    }
    va_start(ap, fmt);
    n = ldrv_emit(buf + at, ARK_LDRV_PAGE_SIZE - (uint32)at, fmt, ap);
    va_end(ap);
    return n;
}

bool sysfs_streq(const char *s1, const char *s2)
{
    uint32 i = 0u;

    if (!s1 || !s2) {
        return false;
    }
    while (s1[i] && s1[i] == s2[i]) {
        i++;
    }
    if (s1[i] == s2[i]) {
        return true;         /* 两串完全一致 */
    }
    /* 只容忍**一个**行尾换行：`echo 1 > attr` 送来的是 "1\n"。 */
    if (s1[i] == '\0' && s2[i] == '\n' && s2[i + 1u] == '\0') {
        return true;
    }
    return false;
}

/* ============================================================
 * 十一、debugfs：调试项登记与按名读写（本层没有 /sys/kernel/debug）
 *
 *          debugfs 是驱动挂"调试用内部量"的地方：计数、开关、状态。Linux 的
 *          `debugfs_create_u32("count", 0644, dir, &drv->count)` 这一族把
 *          「名字 + 位宽 + 读写格式」压在**一次调用**里，驱动不用写任何回调
 *          —— 所以本层也能做一个忠实的小实现：值指针存进表，读写按位宽
 *          格式化。
 *
 *          与 sysfs 的分工：sysfs 的属性对象是驱动静态定义、带 show/store
 *          回调；debugfs 的值对象是本层代管的指针，没有回调。两者都不做
 *          文件系统，派发入口都是"按名 cat/echo"。
 * ============================================================ */

/* 条目种类。DIR 是容器，其余是值文件；`data` 对 DIR 为空。 */
#define LDRV_DBG_DIR 0u
#define LDRV_DBG_U8  1u
#define LDRV_DBG_U16 2u
#define LDRV_DBG_U32 3u
#define LDRV_DBG_U64 4u
#define LDRV_DBG_X8  5u
#define LDRV_DBG_X16 6u
#define LDRV_DBG_X32 7u
#define LDRV_DBG_X64 8u
#define LDRV_DBG_BOOL 9u

/* 不透明句柄的实布局：`priv` 指回条目自身（也用于外部指针的归属校验）。 */
struct dentry {
    void *priv;
};

struct ldrv_debugfs_entry {
    struct dentry h;
    char          name[ARK_DEBUGFS_NAME_MAX];
    u8            kind;
    u16           mode;
    void         *data;
};

static struct ldrv_debugfs_entry s_dbg[ARK_DEBUGFS_MAX];
static uint32 s_dbg_used;
static arkrtos_ldrv_debugfs_stats_t s_dbg_stats;
/* 读写格式化用的页（Linux 的 debugfs 读写也是一页）。 */
static char s_dbg_page[ARK_SYSFS_PAGE_SIZE];

static void ldrv_dbg_clear_entry(struct ldrv_debugfs_entry *e)
{
    uint32 i;

    e->h.priv = (void *)0;
    e->kind = 0u;
    e->mode = 0u;
    e->data = (void *)0;
    for (i = 0u; i < ARK_DEBUGFS_NAME_MAX; i++) {
        e->name[i] = '\0';
    }
}

static void ldrv_debugfs_clear_all(void)
{
    uint32 i;

    for (i = 0u; i < ARK_DEBUGFS_MAX; i++) {
        ldrv_dbg_clear_entry(&s_dbg[i]);
    }
    s_dbg_used = 0u;
    s_dbg_stats.created = 0u;
    s_dbg_stats.removed = 0u;
    s_dbg_stats.dup = 0u;
    s_dbg_stats.full = 0u;
    s_dbg_stats.nametoolong = 0u;
    s_dbg_stats.badparent = 0u;
    s_dbg_stats.badparam = 0u;
    s_dbg_stats.stray = 0u;
    s_dbg_stats.noent = 0u;
    s_dbg_stats.eisdir = 0u;
}

static int32 ldrv_dbg_find(const char *name)
{
    uint32 i;

    if (!name) {
        return -1;
    }
    for (i = 0u; i < s_dbg_used; i++) {
        if (ldrv_str_same(s_dbg[i].name, name)) {
            return (int32)i;
        }
    }
    return -1;
}

/* 外部 dentry 指针的归属校验：只认本表内的句柄（驱动存了一个野指针时
 * 不能凭它去读任意内存）。 */
static struct ldrv_debugfs_entry *ldrv_dbg_owned(struct dentry *d)
{
    uint32 i;

    if (!d) {
        return (struct ldrv_debugfs_entry *)0;
    }
    for (i = 0u; i < s_dbg_used; i++) {
        if (&s_dbg[i].h == d) {
            return &s_dbg[i];
        }
    }
    return (struct ldrv_debugfs_entry *)0;
}

/* 拼完整路径：父名 + "/" + name。父不是目录 -ENOTDIR；装不下
 * -ENAMETOOLONG（不截断：截断会让两个调试项撞名）。 */
static int32 ldrv_dbg_compose(const struct dentry *parent, const char *name,
                              char *out)
{
    uint32 n = 0u;
    uint32 i;

    if (!name || name[0] == '\0' || !out) {
        return -EINVAL;
    }
    if (parent) {
        const struct ldrv_debugfs_entry *pe;

        pe = ldrv_dbg_owned((struct dentry *)parent);
        if (!pe) {
            return -EINVAL;
        }
        if (pe->kind != LDRV_DBG_DIR) {
            return -ENOTDIR;
        }
        i = 0u;
        while (pe->name[i]) {
            if ((n + 1u) >= ARK_DEBUGFS_NAME_MAX) {
                return -ENAMETOOLONG;
            }
            out[n++] = pe->name[i++];
        }
        if ((n + 1u) >= ARK_DEBUGFS_NAME_MAX) {
            return -ENAMETOOLONG;
        }
        out[n++] = '/';
    }
    i = 0u;
    while (name[i]) {
        if ((n + 1u) >= ARK_DEBUGFS_NAME_MAX) {
            return -ENAMETOOLONG;
        }
        out[n++] = name[i++];
    }
    out[n] = '\0';
    return 0;
}

/* 公共创建路径：所有 `debugfs_create_*` 都走这里，失败原因进 stats，
 * 驱动侧只看到 NULL（与 Linux 的 `if (!d)` 同写法）。 */
static struct dentry *ldrv_dbg_add(u8 kind, u16 mode, const char *name,
                                   struct dentry *parent, void *data)
{
    char full[ARK_DEBUGFS_NAME_MAX];
    int32 rc;
    struct ldrv_debugfs_entry *e;

    if (!name || name[0] == '\0') {
        s_dbg_stats.badparam++;
        return (struct dentry *)0;
    }
    if ((kind != LDRV_DBG_DIR) && (!data)) {
        s_dbg_stats.badparam++;
        return (struct dentry *)0;
    }
    if (parent && (!ldrv_dbg_owned(parent))) {
        s_dbg_stats.stray++;
        return (struct dentry *)0;
    }
    rc = ldrv_dbg_compose(parent, name, full);
    if (rc == -ENOTDIR) {
        s_dbg_stats.badparent++;
        return (struct dentry *)0;
    }
    if (rc == -ENAMETOOLONG) {
        s_dbg_stats.nametoolong++;
        return (struct dentry *)0;
    }
    if (rc != 0) {
        s_dbg_stats.badparam++;
        return (struct dentry *)0;
    }
    if (s_dbg_used >= ARK_DEBUGFS_MAX) {
        s_dbg_stats.full++;
        return (struct dentry *)0;
    }
    if (ldrv_dbg_find(full) >= 0) {
        s_dbg_stats.dup++;
        return (struct dentry *)0;
    }
    e = &s_dbg[s_dbg_used];
    ldrv_dbg_clear_entry(e);
    (void)ldrv_str_copy(e->name, ARK_DEBUGFS_NAME_MAX, full);
    e->kind = kind;
    /* Linux：mode 为 0 时按 0600 处理（debugfs 的默认）。 */
    e->mode = (mode == 0u) ? (u16)0600 : mode;
    e->data = data;
    e->h.priv = e;
    s_dbg_used++;
    s_dbg_stats.created++;
    return &e->h;
}

struct dentry *debugfs_create_dir(const char *name, struct dentry *parent)
{
    return ldrv_dbg_add(LDRV_DBG_DIR, 0755u, name, parent, (void *)0);
}

struct dentry *debugfs_create_u8(const char *name, u16 mode,
                                 struct dentry *parent, u8 *value)
{
    return ldrv_dbg_add(LDRV_DBG_U8, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_u16(const char *name, u16 mode,
                                  struct dentry *parent, u16 *value)
{
    return ldrv_dbg_add(LDRV_DBG_U16, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_u32(const char *name, u16 mode,
                                  struct dentry *parent, u32 *value)
{
    return ldrv_dbg_add(LDRV_DBG_U32, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_u64(const char *name, u16 mode,
                                  struct dentry *parent, u64 *value)
{
    return ldrv_dbg_add(LDRV_DBG_U64, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_x8(const char *name, u16 mode,
                                 struct dentry *parent, u8 *value)
{
    return ldrv_dbg_add(LDRV_DBG_X8, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_x16(const char *name, u16 mode,
                                  struct dentry *parent, u16 *value)
{
    return ldrv_dbg_add(LDRV_DBG_X16, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_x32(const char *name, u16 mode,
                                  struct dentry *parent, u32 *value)
{
    return ldrv_dbg_add(LDRV_DBG_X32, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_x64(const char *name, u16 mode,
                                  struct dentry *parent, u64 *value)
{
    return ldrv_dbg_add(LDRV_DBG_X64, mode, name, parent, (void *)value);
}

struct dentry *debugfs_create_bool(const char *name, u16 mode,
                                   struct dentry *parent, bool *value)
{
    return ldrv_dbg_add(LDRV_DBG_BOOL, mode, name, parent, (void *)value);
}

/* 单条摘除（数组搬移，保持创建顺序）。 */
static void ldrv_dbg_drop(uint32 idx)
{
    uint32 k;

    for (k = idx + 1u; k < s_dbg_used; k++) {
        s_dbg[k - 1u] = s_dbg[k];
    }
    s_dbg_used--;
    ldrv_dbg_clear_entry(&s_dbg[s_dbg_used]);
    s_dbg_stats.removed++;
}

/* 摘掉 `prefix` 自身与所有 `prefix/...` 子项。名字先拷出来：删除会搬移
 * 数组，指向条目的指针在第一次删除后就失效了。 */
static void ldrv_dbg_remove_tree(const char *prefix)
{
    char root[ARK_DEBUGFS_NAME_MAX];
    uint32 plen;
    int32 idx;

    if (!prefix) {
        return;
    }
    if (ldrv_str_copy(root, ARK_DEBUGFS_NAME_MAX, prefix) == 0u) {
        return;
    }
    plen = ldrv_cstr_len(root);
    for (;;) {
        uint32 i;
        int32 hit = -1;

        for (i = 0u; i < s_dbg_used; i++) {
            const char *n = s_dbg[i].name;

            if (ldrv_str_same(n, root)) {
                hit = (int32)i;
                break;
            }
            if (ldrv_str_prefix(n, root, plen)) {
                hit = (int32)i;
                break;
            }
        }
        if (hit < 0) {
            break;
        }
        ldrv_dbg_drop((uint32)hit);
        idx = ldrv_dbg_find(root);
        if (idx < 0) {
            /* 根已经删掉了，后续只剩子项：继续按前缀扫一轮。 */
        }
    }
}

void debugfs_remove(struct dentry *dentry)
{
    struct ldrv_debugfs_entry *e;

    if (!dentry) {
        return;
    }
    e = ldrv_dbg_owned(dentry);
    if (!e) {
        s_dbg_stats.stray++;
        return;
    }
    ldrv_dbg_remove_tree(e->name);
}

void debugfs_remove_recursive(struct dentry *dentry)
{
    debugfs_remove(dentry);
}

/* `name` 是否以 `prefix` 开头并且下一个字符是 '/'（或 prefix 就是全名）。 */
static int32 ldrv_str_prefix(const char *name, const char *prefix, uint32 plen)
{
    uint32 i;

    if (!name || !prefix || plen == 0u) {
        return 0;
    }
    for (i = 0u; i < plen; i++) {
        if (name[i] != prefix[i]) {
            return 0;
        }
    }
    return (name[plen] == '/') ? 1 : 0;
}

uint32 arkrtos_ldrv_debugfs_count(void)
{
    return s_dbg_used;
}

const char *arkrtos_ldrv_debugfs_name(uint32 idx)
{
    if (idx >= s_dbg_used) {
        return (const char *)0;
    }
    return s_dbg[idx].name;
}

/* 第 idx 条是不是目录（debugfs_create_dir 的登记项）。越界 -1、目录 1、
 * 值文件 0 —— /sys/kernel/debug 的目录/文件区分靠它，不靠「有没有子项」猜，
 * 否则一个空目录会被列成文件。 */
int32 arkrtos_ldrv_debugfs_isdir(uint32 idx)
{
    if (idx >= s_dbg_used) {
        return -1;
    }
    return (s_dbg[idx].kind == LDRV_DBG_DIR) ? 1 : 0;
}

/* 值 → 文本。按位宽与进制，与 Linux 的 debugfs 读格式一致：
 * u* 十进制、x8/x16/x32/x64 补零十六进制、bool 是 `Y\n`/`N\n`。 */
static int32 ldrv_dbg_format(const struct ldrv_debugfs_entry *e, char *page)
{
    switch (e->kind) {
    case LDRV_DBG_U8:
        return sysfs_emit(page, "%u\n", (unsigned int)*(const u8 *)e->data);
    case LDRV_DBG_U16:
        return sysfs_emit(page, "%u\n", (unsigned int)*(const u16 *)e->data);
    case LDRV_DBG_U32:
        return sysfs_emit(page, "%u\n", (unsigned int)*(const u32 *)e->data);
    case LDRV_DBG_U64:
        return sysfs_emit(page, "%llu\n", (unsigned long long)*(const u64 *)e->data);
    case LDRV_DBG_X8:
        return sysfs_emit(page, "%02x\n", (unsigned int)*(const u8 *)e->data);
    case LDRV_DBG_X16:
        return sysfs_emit(page, "%04x\n", (unsigned int)*(const u16 *)e->data);
    case LDRV_DBG_X32:
        return sysfs_emit(page, "%08x\n", (unsigned int)*(const u32 *)e->data);
    case LDRV_DBG_X64:
        return sysfs_emit(page, "%016llx\n",
                          (unsigned long long)*(const u64 *)e->data);
    case LDRV_DBG_BOOL:
        return sysfs_emit(page, "%c\n", (*(const bool *)e->data != 0) ? 'Y' : 'N');
    default:
        return -EISDIR;
    }
}

/* 解析无符号数：十进制或 0x 前缀十六进制，允许一个行尾换行。
 * 负号、空串、尾随垃圾、溢出都回 -EINVAL（原值不动）。 */
static int32 ldrv_dbg_parse_u64(const char *buf, uint32 len, u64 *out)
{
    uint32 i = 0u;
    u64 v = 0u;
    u32 base = 10u;
    u32 digits = 0u;

    if (!buf || !out || len == 0u) {
        return -EINVAL;
    }
    while ((i < len) && ((buf[i] == ' ') || (buf[i] == '\t'))) {
        i++;
    }
    if ((i + 1u < len) && (buf[i] == '0') && ((buf[i + 1u] == 'x') || (buf[i + 1u] == 'X'))) {
        base = 16u;
        i += 2u;
    }
    for (; (i < len) && (buf[i] != '\n') && (buf[i] != '\r'); i++) {
        u32 d;
        char c = buf[i];

        if ((c >= '0') && (c <= '9')) {
            d = (u32)(c - '0');
        } else if ((base == 16u) && (c >= 'a') && (c <= 'f')) {
            d = (u32)(c - 'a') + 10u;
        } else if ((base == 16u) && (c >= 'A') && (c <= 'F')) {
            d = (u32)(c - 'A') + 10u;
        } else {
            return -EINVAL;
        }
        if (v > (((u64)-1) - (u64)d) / (u64)base) {
            return -EINVAL;          /* 溢出 */
        }
        v = (v * (u64)base) + (u64)d;
        digits++;
    }
    if (digits == 0u) {
        return -EINVAL;
    }
    /* 换行后只允许空白 */
    for (; i < len; i++) {
        if ((buf[i] != '\n') && (buf[i] != '\r') && (buf[i] != ' ') && (buf[i] != '\t')) {
            return -EINVAL;
        }
    }
    *out = v;
    return 0;
}

/* 布尔：`y/Y/1` 真、`n/N/0` 假，允许一个行尾换行。其它一律 -EINVAL。 */
static int32 ldrv_dbg_parse_bool(const char *buf, uint32 len, bool *out)
{
    uint32 n = len;

    if (!buf || !out || len == 0u) {
        return -EINVAL;
    }
    if (buf[n - 1u] == '\n') {
        n--;
    }
    if (buf[n - 1u] == '\r') {
        n--;
    }
    if (n != 1u) {
        return -EINVAL;
    }
    switch (buf[0]) {
    case 'y':
    case 'Y':
    case '1':
        *out = 1;
        return 0;
    case 'n':
    case 'N':
    case '0':
        *out = 0;
        return 0;
    default:
        return -EINVAL;
    }
}

int32 arkrtos_ldrv_debugfs_read(const char *name, char *buf, uint32 len)
{
    int32 idx;
    const struct ldrv_debugfs_entry *e;
    int32 n;
    uint32 copy;

    if (!name || !buf || len < 2u) {
        return -EINVAL;
    }
    idx = ldrv_dbg_find(name);
    if (idx < 0) {
        s_dbg_stats.noent++;
        return -ENOENT;
    }
    e = &s_dbg[(uint32)idx];
    if ((e->mode & 0444u) == 0u) {
        return -EACCES;
    }
    n = ldrv_dbg_format(e, s_dbg_page);
    if (n < 0) {
        s_dbg_stats.eisdir++;
        return n;
    }
    copy = (uint32)n;
    if (copy > (len - 1u)) {
        copy = len - 1u;      /* 可见截断：返回值变小 */
    }
    {
        uint32 i;

        for (i = 0u; i < copy; i++) {
            buf[i] = s_dbg_page[i];
        }
        buf[copy] = '\0';
    }
    return (int32)copy;
}

int32 arkrtos_ldrv_debugfs_write(const char *name, const char *buf, uint32 len)
{
    int32 idx;
    struct ldrv_debugfs_entry *e;
    u64 v = 0u;
    int32 rc;

    if (!name || !buf || len == 0u) {
        return -EINVAL;
    }
    idx = ldrv_dbg_find(name);
    if (idx < 0) {
        s_dbg_stats.noent++;
        return -ENOENT;
    }
    e = &s_dbg[(uint32)idx];
    if (e->kind == LDRV_DBG_DIR) {
        s_dbg_stats.eisdir++;
        return -EISDIR;
    }
    if ((e->mode & 0222u) == 0u) {
        return -EACCES;
    }
    if (e->kind == LDRV_DBG_BOOL) {
        rc = ldrv_dbg_parse_bool(buf, len, (bool *)e->data);
        return (rc == 0) ? (int32)len : rc;
    }
    rc = ldrv_dbg_parse_u64(buf, len, &v);
    if (rc != 0) {
        return rc;
    }
    switch (e->kind) {
    case LDRV_DBG_U8:
    case LDRV_DBG_X8:
        if (v > 0xffu) {
            return -ERANGE;
        }
        *(u8 *)e->data = (u8)v;
        break;
    case LDRV_DBG_U16:
    case LDRV_DBG_X16:
        if (v > 0xffffu) {
            return -ERANGE;
        }
        *(u16 *)e->data = (u16)v;
        break;
    case LDRV_DBG_U32:
    case LDRV_DBG_X32:
        if (v > 0xffffffffu) {
            return -ERANGE;
        }
        *(u32 *)e->data = (u32)v;
        break;
    default:
        *(u64 *)e->data = v;
        break;
    }
    return (int32)len;
}

int32 arkrtos_ldrv_debugfs_stats(arkrtos_ldrv_debugfs_stats_t *out)
{
    if (!out) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    *out = s_dbg_stats;
    return ARKRTOS_LDRV_OK;
}


/* ============================================================
 * 十二、dmaengine：描述符 / 提交队列 / 完成回调（引擎在板级）
 *
 * 框架只做四件事：发 cookie、按序把一个通道上的描述符交给引擎、按完成回报
 * 收尾（含回调）、terminate 时把队列丢干净并记账。**同通道串行**：上一笔
 * 没完成之前不会再调 `start()` —— 并发是引擎自己的事，框架不替它猜。
 *
 * 三张定长表：通道 8（句柄 + 队列状态）、描述符 16、每通道队列 4。全满时
 * 是响亮的失败（`submit` 回 0、`request` 回 `ERR_PTR(-ENODEV)`），不是静默丢。
 * ============================================================ */

#define LDRV_DMA_CH_MAX    ((uint32)ARK_LDRV_DMA_CH_MAX)
#define LDRV_DMA_DESC_MAX  ((uint32)ARK_LDRV_DMA_DESC_MAX)
#define LDRV_DMA_QUEUE_MAX ((uint32)ARK_LDRV_DMA_QUEUE_MAX)

/* 描述符状态。`DONE` 只在完成回调运行期间存在（回调里能再次 prep），回调
 * 返回后立刻回到 `FREE`。 */
enum {
    LDRV_DMA_FREE = 0,
    LDRV_DMA_PREPARED,
    LDRV_DMA_SUBMITTED,
    LDRV_DMA_DONE,
    LDRV_DMA_ERROR
};

enum {
    LDRV_DMA_KIND_MEMCPY = 0,
    LDRV_DMA_KIND_SG     = 1
};

struct ldrv_dma_desc {
    struct dma_async_tx_descriptor tx;   /* 必须在第一个：驱动手里只有这个指针 */
    uint8  state;
    uint8  kind;
    int32  dir;
    uint32 chan;                         /* 引擎通道号 */
    dma_addr_t src;                      /* kind=0 */
    dma_addr_t dst;
    arkrtos_uptr_t len;
    struct scatterlist *sgl;             /* kind=1，段表由调用方持有 */
    uint32 sg_len;
    uint32 residue;                      /* 在途 = 请求长度；完成后 = 引擎报的值 */
};

struct ldrv_dma_chan_state {
    uint8  registered;   /* 已被 dma_request_chan 占用 */
    uint8  running;      /* 有一笔在引擎里没完成 */
    uint8  pumping;      /* 正在泵队列（回调里再提交用的重入闸） */
    uint8  again;        /* 泵的过程中被要求再泵一遍 */
    uint32 next_cookie;  /* 上一条发出去的号（0 保留） */
    uint32 last_completed;
    uint32 last_used;
    uint32 last_residue; /* 最近一次完成时引擎报的残留量（tx_status 要回放） */
    uint32 q[LDRV_DMA_QUEUE_MAX];
    uint32 q_head;
    uint32 q_count;
};

/* 交给驱动的句柄：不透明，只回指槽位。 */
struct dma_chan {
    uint32 slot;
};

static struct ldrv_dma_desc        s_dma_desc[LDRV_DMA_DESC_MAX];
static struct ldrv_dma_chan_state  s_dma_state[LDRV_DMA_CH_MAX];
static struct dma_chan             s_dma_chan[LDRV_DMA_CH_MAX];
static const char                 *s_dmaeng_name;
static uint32                      s_dmaeng_channels;
static const struct arkrtos_ldrv_dmaengine_ops *s_dmaeng_ops;
static arkrtos_ldrv_dmaengine_stats_t s_dmaeng_stats;

/* 总线位宽只认 Linux 枚举里的那几档（0 表示"保持引擎当前设置"）。 */
static int32 ldrv_dma_width_ok(uint32 w)
{
    switch (w) {
    case 0u:
    case 1u:
    case 2u:
    case 3u:
    case 4u:
    case 8u:
    case 16u:
    case 32u:
    case 64u:
        return 1;
    default:
        return 0;
    }
}

/* 句柄 -> 槽位。逐项比地址而不做指针算术：句柄表是静态数组，比较是确定的，
 * 落到表外的野指针一律不认；未登记的槽位也回 -1（release 后的旧句柄）。 */
static int32 ldrv_dma_slot(const struct dma_chan *chan)
{
    uint32 i;

    if (!chan) {
        return -1;
    }
    for (i = 0u; i < LDRV_DMA_CH_MAX; i++) {
        if (chan == &s_dma_chan[i]) {
            return (s_dma_state[i].registered != 0u) ? (int32)i : -1;
        }
    }
    return -1;
}

static void ldrv_dmaeng_clear_chan(uint32 slot)
{
    struct ldrv_dma_chan_state *st = &s_dma_state[slot];
    uint32 i;

    st->registered     = 0u;
    st->running        = 0u;
    st->pumping        = 0u;
    st->again          = 0u;
    st->next_cookie    = 0u;
    st->last_completed = 0u;
    st->last_used      = 0u;
    st->last_residue   = 0u;
    st->q_head         = 0u;
    st->q_count        = 0u;
    for (i = 0u; i < LDRV_DMA_QUEUE_MAX; i++) {
        st->q[i] = 0u;
    }
}

static void ldrv_dmaeng_clear_all(void)
{
    uint32 i;

    for (i = 0u; i < LDRV_DMA_DESC_MAX; i++) {
        s_dma_desc[i].state = LDRV_DMA_FREE;
        s_dma_desc[i].tx.chan = (struct dma_chan *)0;
        s_dma_desc[i].tx.cookie = 0;
        s_dma_desc[i].tx.callback = (dma_async_tx_callback)0;
        s_dma_desc[i].tx.callback_param = (void *)0;
        s_dma_desc[i].tx.flags = 0ul;
    }
    for (i = 0u; i < LDRV_DMA_CH_MAX; i++) {
        ldrv_dmaeng_clear_chan(i);
    }
    s_dmaeng_name     = (const char *)0;
    s_dmaeng_channels = 0u;
    s_dmaeng_ops      = (const struct arkrtos_ldrv_dmaengine_ops *)0;
    s_dmaeng_stats.requests       = 0u;
    s_dmaeng_stats.releases       = 0u;
    s_dmaeng_stats.configs        = 0u;
    s_dmaeng_stats.config_unsup   = 0u;
    s_dmaeng_stats.prep_memcpy    = 0u;
    s_dmaeng_stats.prep_sg        = 0u;
    s_dmaeng_stats.submits        = 0u;
    s_dmaeng_stats.queue_full     = 0u;
    s_dmaeng_stats.desc_full      = 0u;
    s_dmaeng_stats.started        = 0u;
    s_dmaeng_stats.start_errors   = 0u;
    s_dmaeng_stats.completes      = 0u;
    s_dmaeng_stats.callbacks      = 0u;
    s_dmaeng_stats.terminations   = 0u;
    s_dmaeng_stats.terminated     = 0u;
    s_dmaeng_stats.stray_complete = 0u;
    s_dmaeng_stats.bad_cookie     = 0u;
    s_dmaeng_stats.no_engine      = 0u;
    s_dmaeng_stats.no_channel     = 0u;
    s_dmaeng_stats.bad_param      = 0u;
}


int32 arkrtos_ldrv_dmaengine_set_engine(const char *name, uint32 channels,
                                        const struct arkrtos_ldrv_dmaengine_ops *ops)
{
    uint32 i;

    if ((ops == (const struct arkrtos_ldrv_dmaengine_ops *)0) || (channels == 0u)) {
        /* 注销：先按引擎自报的能力停掉在途工作，再清表。占用的通道不算错误 ——
         * 注销就是要把它们收走。 */
        for (i = 0u; i < s_dmaeng_channels && i < LDRV_DMA_CH_MAX; i++) {
            if ((s_dma_state[i].running != 0u) &&
                (s_dmaeng_ops != (const struct arkrtos_ldrv_dmaengine_ops *)0) &&
                (s_dmaeng_ops->stop != (int32 (*)(uint32))0)) {
                (void)s_dmaeng_ops->stop(i);
            }
        }
        ldrv_dmaeng_clear_all();
        return ARKRTOS_LDRV_OK;
    }
    if (channels > LDRV_DMA_CH_MAX) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    /* 换引擎：旧通道还被占用就拒绝 —— 静默换掉会让在途传输失去引擎。 */
    for (i = 0u; i < s_dmaeng_channels && i < LDRV_DMA_CH_MAX; i++) {
        if (s_dma_state[i].registered != 0u) {
            return ARKRTOS_LDRV_ERR_STATE;
        }
    }
    ldrv_dmaeng_clear_all();
    s_dmaeng_name     = name;
    s_dmaeng_channels = channels;
    s_dmaeng_ops      = ops;
    return ARKRTOS_LDRV_OK;
}

struct dma_chan *dma_request_chan(struct device *dev, const char *name)
{
    (void)dev;
    if ((s_dmaeng_ops == (const struct arkrtos_ldrv_dmaengine_ops *)0) ||
        (s_dmaeng_channels == 0u)) {
        s_dmaeng_stats.no_engine++;
        return (struct dma_chan *)ERR_PTR(-ENODEV);
    }
    return dma_request_slave_channel((struct device *)0, name);
}

struct dma_chan *dma_request_slave_channel(struct device *dev, const char *name)
{
    uint32 i;

    (void)dev;
    if ((s_dmaeng_ops == (const struct arkrtos_ldrv_dmaengine_ops *)0) ||
        (s_dmaeng_channels == 0u)) {
        s_dmaeng_stats.no_engine++;
        return (struct dma_chan *)ERR_PTR(-ENODEV);
    }
    if (name && s_dmaeng_name && (ldrv_str_same(name, s_dmaeng_name) == 0)) {
        s_dmaeng_stats.no_channel++;
        return (struct dma_chan *)ERR_PTR(-ENODEV);
    }
    for (i = 0u; i < s_dmaeng_channels; i++) {
        if (s_dma_state[i].registered == 0u) {
            ldrv_dmaeng_clear_chan(i);
            s_dma_chan[i].slot = i;
            s_dma_state[i].registered = 1u;
            s_dmaeng_stats.requests++;
            return &s_dma_chan[i];
        }
    }
    s_dmaeng_stats.no_channel++;
    return (struct dma_chan *)ERR_PTR(-ENODEV);
}

/* terminate 的公共本体：停引擎（如果它自报有 stop）、丢干净队列。
 * 约定：`stop == NULL` 的引擎必须是同步的（start 返回前就完成），因此这时
 * `running` 不该为 1；真为 1 就是引擎违反了契约 —— 照样丢描述符并计数，
 * 之后引擎再报完成会落进 `stray_complete`，读得出来。 */
static int32 ldrv_dma_terminate(struct dma_chan *chan, const char *who)
{
    int32 slot = ldrv_dma_slot(chan);
    struct ldrv_dma_chan_state *st;
    uint32 i;
    int32 rc = 0;

    (void)who;
    if (slot < 0) {
        s_dmaeng_stats.bad_param++;
        return -EINVAL;
    }
    st = &s_dma_state[(uint32)slot];
    s_dmaeng_stats.terminations++;
    if ((st->running != 0u) &&
        (s_dmaeng_ops != (const struct arkrtos_ldrv_dmaengine_ops *)0) &&
        (s_dmaeng_ops->stop != (int32 (*)(uint32))0)) {
        rc = s_dmaeng_ops->stop((uint32)slot);
    }
    while (st->q_count > 0u) {
        struct ldrv_dma_desc *d = &s_dma_desc[st->q[st->q_head]];

        d->state = LDRV_DMA_FREE;
        st->q_head = (st->q_head + 1u) % LDRV_DMA_QUEUE_MAX;
        st->q_count--;
        s_dmaeng_stats.terminated++;
    }
    /* 预好但还没提交的描述符也算本通道的在途工作：本层没有"释放描述符"的
     * 驱动 API，不在这里收走就会永久占住表项（16 条预完就再也拿不到）。 */
    for (i = 0u; i < LDRV_DMA_DESC_MAX; i++) {
        struct ldrv_dma_desc *d = &s_dma_desc[i];

        if ((d->state == LDRV_DMA_PREPARED) && (d->chan == (uint32)slot)) {
            d->state = LDRV_DMA_FREE;
            s_dmaeng_stats.terminated++;
        }
    }
    st->running = 0u;
    return rc;
}

void dma_release_channel(struct dma_chan *chan)
{
    int32 slot = ldrv_dma_slot(chan);

    if (slot < 0) {
        s_dmaeng_stats.bad_param++;
        return;
    }
    (void)ldrv_dma_terminate(chan, "release");
    ldrv_dmaeng_clear_chan((uint32)slot);
    s_dmaeng_stats.releases++;
}

/* 方向值来自调用方：`enum dma_transfer_direction` 的底层类型由 ABI 定，
 * ARM EABI 下是无符号，`dir < DMA_MEM_TO_MEM` 会被编译器折成恒假并告警
 * （-Wtype-limits），判据本身也就没了。先落到 volatile 的 int32 再比：
 * volatile 是一次真实的存储/读取，编译器不能把取值范围带过来，判据按
 * 调用方给的字节原样生效——驱动交上来的越界方向值要能拒。 */
static int32 ldrv_dma_xfer_dir_ok(enum dma_transfer_direction dir)
{
    volatile int32 v = (int32)dir;

    return ((v >= (int32)DMA_MEM_TO_MEM) &&
            (v <= (int32)DMA_DEV_TO_DEV)) ? 1 : 0;
}

int dmaengine_slave_config(struct dma_chan *chan, struct dma_slave_config *cfg)
{
    int32 slot = ldrv_dma_slot(chan);
    arkrtos_ldrv_dma_slave_cfg_t kcfg;
    int32 rc;

    if ((slot < 0) || (!cfg)) {
        s_dmaeng_stats.bad_param++;
        return -EINVAL;
    }
    if (ldrv_dma_xfer_dir_ok(cfg->direction) == 0) {
        s_dmaeng_stats.bad_param++;
        return -EINVAL;
    }
    if (!ldrv_dma_width_ok((uint32)cfg->src_addr_width) ||
        !ldrv_dma_width_ok((uint32)cfg->dst_addr_width)) {
        s_dmaeng_stats.bad_param++;
        return -EINVAL;
    }
    if ((s_dmaeng_ops == (const struct arkrtos_ldrv_dmaengine_ops *)0) ||
        (s_dmaeng_ops->config == (int32 (*)(uint32,
            const arkrtos_ldrv_dma_slave_cfg_t *))0)) {
        s_dmaeng_stats.config_unsup++;
        return -ENOTSUP;
    }
    kcfg.dir       = (int32)cfg->direction;
    kcfg.src_addr  = (arkrtos_uptr_t)cfg->src_addr;
    kcfg.dst_addr  = (arkrtos_uptr_t)cfg->dst_addr;
    kcfg.src_width = (uint32)cfg->src_addr_width;
    kcfg.dst_width = (uint32)cfg->dst_addr_width;
    kcfg.src_burst = cfg->src_maxburst;
    kcfg.dst_burst = cfg->dst_maxburst;
    kcfg.slave_id  = cfg->slave_id;
    rc = s_dmaeng_ops->config((uint32)slot, &kcfg);
    if (rc == 0) {
        s_dmaeng_stats.configs++;
    }
    return rc;
}

static struct ldrv_dma_desc *ldrv_dma_desc_alloc(uint32 chan, int32 kind,
                                                 int32 dir, unsigned long flags)
{
    uint32 i;

    for (i = 0u; i < LDRV_DMA_DESC_MAX; i++) {
        struct ldrv_dma_desc *d = &s_dma_desc[i];

        if (d->state != LDRV_DMA_FREE) {
            continue;
        }
        d->state  = LDRV_DMA_PREPARED;
        d->kind   = (uint8)kind;
        d->dir    = dir;
        d->chan   = chan;
        d->src    = (dma_addr_t)0;
        d->dst    = (dma_addr_t)0;
        d->len    = 0u;
        d->sgl    = (struct scatterlist *)0;
        d->sg_len = 0u;
        d->residue = 0u;
        d->tx.chan = (struct dma_chan *)0;
        d->tx.cookie = 0;
        d->tx.callback = (dma_async_tx_callback)0;
        d->tx.callback_param = (void *)0;
        d->tx.flags = flags;
        return d;
    }
    return (struct ldrv_dma_desc *)0;
}

struct dma_async_tx_descriptor *dmaengine_prep_dma_memcpy(
    struct dma_chan *chan, dma_addr_t dest, dma_addr_t src,
    arkrtos_uptr_t len, unsigned long flags)
{
    int32 slot = ldrv_dma_slot(chan);
    struct ldrv_dma_desc *d;

    if ((slot < 0) || (len == 0u) ||
        ((src == (dma_addr_t)0) && (dest == (dma_addr_t)0))) {
        s_dmaeng_stats.bad_param++;
        return (struct dma_async_tx_descriptor *)0;
    }
    d = ldrv_dma_desc_alloc((uint32)slot, LDRV_DMA_KIND_MEMCPY,
                            (int32)DMA_MEM_TO_MEM, flags);
    if (!d) {
        s_dmaeng_stats.desc_full++;
        return (struct dma_async_tx_descriptor *)0;
    }
    d->src = src;
    d->dst = dest;
    d->len = len;
    d->residue = (uint32)len;
    d->tx.chan = chan;
    s_dmaeng_stats.prep_memcpy++;
    return &d->tx;
}

struct dma_async_tx_descriptor *dmaengine_prep_slave_sg(
    struct dma_chan *chan, struct scatterlist *sgl, unsigned int sg_len,
    enum dma_transfer_direction dir, unsigned long flags)
{
    int32 slot = ldrv_dma_slot(chan);
    struct ldrv_dma_desc *d;
    struct scatterlist *sg;
    uint32 i;
    uint32 total = 0u;

    if ((slot < 0) || (!sgl) || (sg_len == 0u) || (ldrv_dma_xfer_dir_ok(dir) == 0)) {
        s_dmaeng_stats.bad_param++;
        return (struct dma_async_tx_descriptor *)0;
    }
    /* 段表里每一段的长度都要能算进残留量：`length` 是调用方给的（不是
     * dma_length），本层不做映射，也不算"已映射段"的账。 */
    sg = sgl;
    for (i = 0u; (i < (uint32)sg_len) && sg; i++) {
        total += sg->length;
        sg = sg_next(sg);
    }
    if (total == 0u) {
        s_dmaeng_stats.bad_param++;
        return (struct dma_async_tx_descriptor *)0;
    }
    d = ldrv_dma_desc_alloc((uint32)slot, LDRV_DMA_KIND_SG, (int32)dir, flags);
    if (!d) {
        s_dmaeng_stats.desc_full++;
        return (struct dma_async_tx_descriptor *)0;
    }
    d->sgl = sgl;
    d->sg_len = (uint32)sg_len;
    d->residue = total;
    d->tx.chan = chan;
    s_dmaeng_stats.prep_sg++;
    return &d->tx;
}

/* 描述符指针必须落在本表内（驱动可能把野指针传进来）。 */
static struct ldrv_dma_desc *ldrv_dma_desc_of(struct dma_async_tx_descriptor *tx)
{
    uint32 i;

    if (!tx) {
        return (struct ldrv_dma_desc *)0;
    }
    for (i = 0u; i < LDRV_DMA_DESC_MAX; i++) {
        if (tx == &s_dma_desc[i].tx) {
            return &s_dma_desc[i];
        }
    }
    return (struct ldrv_dma_desc *)0;
}

dma_cookie_t dmaengine_submit(struct dma_async_tx_descriptor *tx)
{
    struct ldrv_dma_desc *d = ldrv_dma_desc_of(tx);
    struct ldrv_dma_chan_state *st;
    int32 slot;

    if (!d || (d->state != LDRV_DMA_PREPARED)) {
        s_dmaeng_stats.bad_param++;
        return DMA_TRANS_NONE;
    }
    slot = ldrv_dma_slot(tx->chan);
    if (slot < 0) {
        s_dmaeng_stats.bad_param++;
        return DMA_TRANS_NONE;
    }
    st = &s_dma_state[(uint32)slot];
    if (st->q_count >= LDRV_DMA_QUEUE_MAX) {
        s_dmaeng_stats.queue_full++;
        return DMA_TRANS_NONE;
    }
    st->next_cookie++;
    if (st->next_cookie == 0u) {
        st->next_cookie = 1u;          /* 0 是 DMA_TRANS_NONE，跳过 */
    }
    tx->cookie = (dma_cookie_t)st->next_cookie;
    st->last_used = st->next_cookie;
    d->state = LDRV_DMA_SUBMITTED;
    st->q[(st->q_head + st->q_count) % LDRV_DMA_QUEUE_MAX] =
        (uint32)(d - &s_dma_desc[0]);
    st->q_count++;
    s_dmaeng_stats.submits++;
    return tx->cookie;
}

/* 把队列里的描述符按序交给引擎。`complete()` 里会回调进来（同步引擎在
 * `start()` 里就完成），所以用 `pumping`/`again` 两道闸把重入压成迭代：
 * 栈深与队列长度无关，回调里再提交也不会把栈打穿。 */
static void ldrv_dma_start_next(uint32 slot)
{
    struct ldrv_dma_chan_state *st = &s_dma_state[slot];

    if (st->pumping != 0u) {
        st->again = 1u;
        return;
    }
    st->pumping = 1u;
    do {
        st->again = 0u;
        while ((st->running == 0u) && (st->q_count > 0u)) {
            struct ldrv_dma_desc *d = &s_dma_desc[st->q[st->q_head]];
            arkrtos_ldrv_dma_xfer_t x;
            int32 rc;

            x.kind   = (int32)d->kind;
            x.dir    = d->dir;
            x.src    = (arkrtos_uptr_t)d->src;
            x.dst    = (arkrtos_uptr_t)d->dst;
            x.len    = (uint32)d->len;
            x.sgl    = d->sgl;
            x.sg_len = d->sg_len;

            st->running = 1u;
            s_dmaeng_stats.started++;
            if (s_dmaeng_ops->start == (int32 (*)(uint32, uint32,
                    const arkrtos_ldrv_dma_xfer_t *))0) {
                rc = -ENOTSUP;
            } else {
                rc = s_dmaeng_ops->start(slot, (uint32)d->tx.cookie, &x);
            }
            if (rc < 0) {
                /* 没启动：这一笔连回调都不该有（它从未交给设备）。 */
                s_dmaeng_stats.start_errors++;
                st->running = 0u;
                st->q_head = (st->q_head + 1u) % LDRV_DMA_QUEUE_MAX;
                st->q_count--;
                d->state = LDRV_DMA_FREE;
                continue;
            }
            /* 同步引擎：complete() 已把 running 清 0 并把描述符出队，
             * 循环继续下一笔；异步引擎：running 仍是 1，退出等待回报。 */
        }
    } while (st->again != 0u);
    st->pumping = 0u;
}

void dma_async_issue_pending(struct dma_chan *chan)
{
    int32 slot = ldrv_dma_slot(chan);

    if (slot < 0) {
        s_dmaeng_stats.bad_param++;
        return;
    }
    ldrv_dma_start_next((uint32)slot);
}

void arkrtos_ldrv_dmaengine_complete(uint32 chan, uint32 cookie, uint32 residue)
{
    struct ldrv_dma_chan_state *st;
    struct ldrv_dma_desc *d;

    if ((chan >= LDRV_DMA_CH_MAX) ||
        (s_dmaeng_ops == (const struct arkrtos_ldrv_dmaengine_ops *)0) ||
        (s_dma_state[chan].registered == 0u)) {
        s_dmaeng_stats.stray_complete++;
        return;
    }
    st = &s_dma_state[chan];
    if ((st->running == 0u) || (st->q_count == 0u)) {
        s_dmaeng_stats.stray_complete++;
        return;
    }
    d = &s_dma_desc[st->q[st->q_head]];
    if ((uint32)d->tx.cookie != cookie) {
        s_dmaeng_stats.bad_cookie++;
        return;
    }
    d->residue = residue;
    d->state = LDRV_DMA_DONE;
    st->last_completed = cookie;
    st->last_residue = residue;
    st->running = 0u;
    st->q_head = (st->q_head + 1u) % LDRV_DMA_QUEUE_MAX;
    st->q_count--;
    s_dmaeng_stats.completes++;

    /* 回调在描述符仍有效时跑（回调里能读 tx->cookie），跑完才回收。 */
    if ((d->tx.flags & DMA_PREP_INTERRUPT) != 0ul && d->tx.callback) {
        dma_async_tx_callback cb = d->tx.callback;
        void *param = d->tx.callback_param;

        s_dmaeng_stats.callbacks++;
        cb(param);
    }
    d->state = LDRV_DMA_FREE;
    ldrv_dma_start_next(chan);
}

enum dma_status dmaengine_tx_status(struct dma_chan *chan, dma_cookie_t cookie,
                                    struct dma_tx_state *state)
{
    int32 slot = ldrv_dma_slot(chan);
    struct ldrv_dma_chan_state *st;
    uint32 i;

    if (slot < 0) {
        s_dmaeng_stats.bad_param++;
        return DMA_ERROR;
    }
    st = &s_dma_state[(uint32)slot];
    if (state) {
        state->residue_granularity = DMA_RESIDUE_GRANULARITY_DESCRIPTOR;
        state->last = (dma_cookie_t)st->last_completed;
        state->used = (dma_cookie_t)st->last_used;
        state->residue = 0u;
    }
    if (cookie <= DMA_TRANS_NONE) {
        return DMA_IN_PROGRESS;        /* Linux 同口径：没给 cookie 就是"在途" */
    }
    if ((uint32)cookie <= st->last_completed) {
        if (state) {
            /* 描述符已经回收，残留量只能从通道侧回放（否则调用方读到 0，
             * 把"引擎报了 2 字节没搬"当成"全搬完了"）。 */
            state->residue = st->last_residue;
        }
        return DMA_COMPLETE;
    }
    for (i = 0u; i < st->q_count; i++) {
        struct ldrv_dma_desc *d =
            &s_dma_desc[st->q[(st->q_head + i) % LDRV_DMA_QUEUE_MAX]];

        if ((uint32)d->tx.cookie == (uint32)cookie) {
            if (state) {
                state->residue = d->residue;
            }
            return DMA_IN_PROGRESS;
        }
    }
    /* > last_used：从没发过这个号；或者发过但被 terminate 丢了 —— 都不会
     * 再完成，如实报错误，不报 IN_PROGRESS 让调用方永久等待。 */
    return DMA_ERROR;
}

int dmaengine_terminate_sync(struct dma_chan *chan)
{
    return ldrv_dma_terminate(chan, "sync");
}

int dmaengine_terminate_all(struct dma_chan *chan)
{
    return ldrv_dma_terminate(chan, "all");
}

int dmaengine_terminate_async(struct dma_chan *chan)
{
    /* 引擎的 stop 是同步的（见 arkrtos_ldrv.h 的契约），所以 async 与 sync
     * 同一份实现；名字保留只是为了驱动源码不改。 */
    return ldrv_dma_terminate(chan, "async");
}

void dmaengine_synchronize(struct dma_chan *chan)
{
    /* stop 已经同步等住了硬件，这里没有等待队列要排。句柄非法时只记账。 */
    if (ldrv_dma_slot(chan) < 0) {
        s_dmaeng_stats.bad_param++;
    }
}

int32 arkrtos_ldrv_dmaengine_stats(arkrtos_ldrv_dmaengine_stats_t *out)
{
    if (!out) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    *out = s_dmaeng_stats;
    return ARKRTOS_LDRV_OK;
}

uint32 arkrtos_ldrv_dmaengine_pending(uint32 chan)
{
    if ((chan >= LDRV_DMA_CH_MAX) || (s_dma_state[chan].registered == 0u)) {
        return 0u;
    }
    return s_dma_state[chan].q_count;
}

/* ============================================================
 * 十三、I2C：适配器/客户端表、驱动匹配、传输派发、SMBus 助手
 *
 *          Linux 里这一层是 `drivers/i2c/i2c-core-base.c` 的骨架。驱动侧看到
 *          的东西一样：`i2c_driver` + `probe(client)` + `i2c_transfer()` /
 *          `i2c_smbus_read_*()`。控制器（寄存器、时钟分频、重复起始）是板级，
 *          本层只认 `algo->master_xfer()`。
 *
 *          本层没有的东西（都写进 <linux/i2c.h> 的"有意差异"里）：
 *          没有等待队列（重入回 -EBUSY）、没有 mux/atr、没有 10 位地址、
 *          没有 SMBus 协议族全表、没有设备树实例化。
 * ============================================================ */

/* 适配器槽：`s_i2c_busy[]` 与它同下标，按槽而不是按指针记"在途" ——
 * 适配器注销后同一下标立刻可以重登记，陈旧标志会拦错人。 */
static struct i2c_adapter *s_i2c_adap[ARK_LDRV_I2C_ADAPTER_MAX];
static uint32 s_i2c_adap_used;
static uint8  s_i2c_busy[ARK_LDRV_I2C_ADAPTER_MAX];

/* 客户端对象本身放在静态池里，不从 4 KB 的 arena 里切：一个 `struct device`
 * 带着 8 张 devres 记账表（≈600 B），8 个客户端就要 5 KB —— 那是 arena 的
 * 1.2 倍。池大小由 `ARK_LDRV_I2C_CLIENT_MAX` 决定，板级可以调小。 */
static struct i2c_client  s_i2c_cli_pool[ARK_LDRV_I2C_CLIENT_MAX];
static struct i2c_client *s_i2c_cli[ARK_LDRV_I2C_CLIENT_MAX];
static uint32 s_i2c_cli_used;

static void *ldrv_memset0(void *dst, uint32 n)
{
    uint8 *p = (uint8 *)dst;
    uint32 i;

    for (i = 0u; i < n; i++) {
        p[i] = 0u;
    }
    return dst;
}

static struct i2c_driver *s_i2c_drv[ARK_LDRV_I2C_DRIVER_MAX];
static uint32 s_i2c_drv_used;

static arkrtos_ldrv_i2c_stats_t s_i2c_stats;

/* 槽号查适配器。返回 -1 = 没登记（不是本层的适配器、或已注销）。 */
static int32 ldrv_i2c_adap_slot(const struct i2c_adapter *adap)
{
    uint32 i;

    if (!adap || adap->registered == 0u) {
        return -1;
    }
    for (i = 0u; i < s_i2c_adap_used; i++) {
        if (s_i2c_adap[i] == adap) {
            return (int32)i;
        }
    }
    return -1;
}

/* 客户端槽号。按指针查，不按地址 —— 同一个地址在不同适配器上是两个客户端。 */
static int32 ldrv_i2c_cli_slot(const struct i2c_client *cli)
{
    uint32 i;

    if (!cli || cli->registered == 0u) {
        return -1;
    }
    for (i = 0u; i < s_i2c_cli_used; i++) {
        if (s_i2c_cli[i] == cli) {
            return (int32)i;
        }
    }
    return -1;
}

/* 从定长表里摘掉第 idx 项（保持顺序：门禁读数按登记顺序打印）。 */
static void ldrv_i2c_pop(void **tab, uint32 *used, uint32 idx)
{
    uint32 i;

    for (i = idx + 1u; i < *used; i++) {
        tab[i - 1u] = tab[i];
    }
    (*used)--;
    tab[*used] = (void *)0;
}

static int ldrv_i2c_name_ok(const char *name)
{
    uint32 n = 0u;

    if (!name || name[0] == '\0') {
        return 0;
    }
    while (name[n] != '\0') {
        n++;
        if (n >= 20u) {
            return 0;   /* 超 `i2c_client.name` 的定长缓冲：拒绝，不截断 */
        }
    }
    return 1;
}

/* 驱动与客户端的匹配：compatible 优先（有设备树节点时），再 id_table，
 * 最后驱动名对客户端名 —— 与 Linux 的 i2c_device_match 同序。 */
static int ldrv_i2c_match(const struct i2c_client *cli,
                          const struct i2c_driver *drv)
{
    if (!cli || !drv) {
        return 0;
    }
    if (drv->of_match_table && cli->dev.of_node) {
        if (of_match_device(drv->of_match_table, cli->dev.of_node)) {
            return 1;
        }
    }
    if (drv->id_table) {
        uint32 i;

        for (i = 0u; drv->id_table[i].name[0] != '\0'; i++) {
            if (of_strcmp(drv->id_table[i].name, cli->name) == 0) {
                return 1;
            }
        }
    }
    if (drv->name && of_strcmp(drv->name, cli->name) == 0) {
        return 1;
    }
    return 0;
}

/* 给一个客户端找驱动并 probe。已经认领过的不重复探（同 platform 总线：
 * 不重复写寄存器）。probe 失败时逆序回卷 devres —— 与 Linux 的
 * `devres_release_all()` 同一处语义，否则失败路径会漏掉 devm_* 的内存。 */
static void ldrv_i2c_probe_client(struct i2c_client *cli)
{
    uint32 i;

    if (!cli || cli->driver || cli->registered == 0u) {
        return;
    }
    for (i = 0u; i < s_i2c_drv_used; i++) {
        struct i2c_driver *drv = s_i2c_drv[i];
        int rc;

        if (!ldrv_i2c_match(cli, drv)) {
            continue;
        }
        rc = drv->probe ? drv->probe(cli) : -ENODEV;
        if (rc == 0) {
            cli->driver = drv;
            s_i2c_stats.probes++;
        } else {
            s_i2c_stats.probe_failures++;
            arkrtos_ldrv_devres_release_all(&cli->dev);
            arkrtos_ldrv_printf("[i2c] %s@0x%02x: probe failed rc=%d",
                                cli->name, (uint32)cli->addr, rc);
        }
        return;     /* 一个客户端只认一个驱动（Linux 同） */
    }
}

static void ldrv_i2c_probe_all(void)
{
    uint32 i;

    for (i = 0u; i < s_i2c_cli_used; i++) {
        ldrv_i2c_probe_client(s_i2c_cli[i]);
    }
}

int i2c_add_adapter(struct i2c_adapter *adap)
{
    uint32 i;

    if (!adap || !adap->name || !adap->algo) {
        return -EINVAL;
    }
    for (i = 0u; i < s_i2c_adap_used; i++) {
        if (s_i2c_adap[i] == adap) {
            return -EBUSY;      /* 同一个适配器登记两次 */
        }
        if (s_i2c_adap[i]->nr == adap->nr) {
            return -EBUSY;      /* 总线号重复：读数会串 */
        }
    }
    if (s_i2c_adap_used >= ARK_LDRV_I2C_ADAPTER_MAX) {
        return -ENOMEM;
    }
    if (!adap->dev.init_name) {
        adap->dev.init_name = adap->name;
    }
    adap->registered = 1u;
    s_i2c_busy[s_i2c_adap_used] = 0u;
    s_i2c_adap[s_i2c_adap_used++] = adap;
    return 0;
}

int i2c_add_numbered_adapter(struct i2c_adapter *adap)
{
    /* Linux 的名字区别在"自动分配还是用给定号"；本层只走给定号（见头文件），
     * 所以两个入口是同一份实现。 */
    return i2c_add_adapter(adap);
}

struct i2c_adapter *i2c_get_adapter(int nr)
{
    uint32 i;

    for (i = 0u; i < s_i2c_adap_used; i++) {
        if (s_i2c_adap[i]->registered != 0u && (int)s_i2c_adap[i]->nr == nr) {
            return s_i2c_adap[i];
        }
    }
    return NULL;
}

void i2c_del_adapter(struct i2c_adapter *adap)
{
    int32 slot = ldrv_i2c_adap_slot(adap);
    uint32 i;

    if (slot < 0) {
        return;
    }
    /* 还有客户端挂着就不许摘：Linux 会先 unregister 子设备，本层把这件事
     * 交回调用方，并如实回 -EBUSY（返回值体现在账本的 bad 计数上）。 */
    for (i = 0u; i < s_i2c_cli_used; i++) {
        if (s_i2c_cli[i]->adapter == adap) {
            s_i2c_stats.bad_msg++;
            arkrtos_ldrv_printf("[i2c] %s: del refused, clients still attached",
                                adap->name);
            return;
        }
    }
    adap->registered = 0u;
    s_i2c_busy[slot] = 0u;
    ldrv_i2c_pop((void **)s_i2c_adap, &s_i2c_adap_used, (uint32)slot);
    /* busy 标志数组按槽压缩：与 s_i2c_adap 同步搬一次。 */
    for (i = (uint32)slot; i < s_i2c_adap_used; i++) {
        s_i2c_busy[i] = s_i2c_busy[i + 1u];
    }
    s_i2c_busy[s_i2c_adap_used] = 0u;
}

int i2c_register_driver(struct i2c_driver *drv)
{
    uint32 i;

    if (!drv || !drv->probe) {
        return -EINVAL;
    }
    for (i = 0u; i < s_i2c_drv_used; i++) {
        if (s_i2c_drv[i] == drv) {
            return -EBUSY;
        }
    }
    if (s_i2c_drv_used >= ARK_LDRV_I2C_DRIVER_MAX) {
        return -ENOMEM;
    }
    s_i2c_drv[s_i2c_drv_used++] = drv;
    /* 驱动晚于客户端登记是常态（Linux 同）：登记完立刻认领一轮。 */
    ldrv_i2c_probe_all();
    return 0;
}

void i2c_del_driver(struct i2c_driver *drv)
{
    uint32 i;

    if (!drv) {
        return;
    }
    for (i = 0u; i < s_i2c_drv_used; i++) {
        if (s_i2c_drv[i] == drv) {
            uint32 j;

            /* 先解绑它认领的客户端：remove 回调 + devres 回卷，客户端留在
             * 表上等下一个驱动（Linux 的 `i2c_unbind_device` 同口径）。 */
            for (j = 0u; j < s_i2c_cli_used; j++) {
                struct i2c_client *cli = s_i2c_cli[j];

                if (cli->driver != drv) {
                    continue;
                }
                if (drv->remove) {
                    drv->remove(cli);
                }
                arkrtos_ldrv_devres_release_all(&cli->dev);
                cli->driver = (struct i2c_driver *)0;
                cli->dev.driver_data = (void *)0;
            }
            ldrv_i2c_pop((void **)s_i2c_drv, &s_i2c_drv_used, i);
            return;
        }
    }
}

struct i2c_client *i2c_new_device(struct i2c_adapter *adap,
                                  const struct i2c_board_info *info)
{
    struct i2c_client *cli;
    uint32 i;
    uint32 n;

    if (ldrv_i2c_adap_slot(adap) < 0 || !info || !ldrv_i2c_name_ok(info->type)) {
        s_i2c_stats.bad_msg++;
        return (struct i2c_client *)0;
    }
    if ((info->addr < I2C_MIN_ADDR) || (info->addr > I2C_MAX_ADDR)) {
        s_i2c_stats.bad_msg++;
        return (struct i2c_client *)0;
    }
    for (i = 0u; i < s_i2c_cli_used; i++) {
        if ((s_i2c_cli[i]->adapter == adap) && (s_i2c_cli[i]->addr == info->addr)) {
            s_i2c_stats.addr_conflict++;
            return (struct i2c_client *)0;
        }
    }
    if (s_i2c_cli_used >= ARK_LDRV_I2C_CLIENT_MAX) {
        return (struct i2c_client *)0;
    }
    cli = (struct i2c_client *)0;
    for (i = 0u; i < ARK_LDRV_I2C_CLIENT_MAX; i++) {
        uint32 j;
        uint32 taken = 0u;

        for (j = 0u; j < s_i2c_cli_used; j++) {
            if (s_i2c_cli[j] == &s_i2c_cli_pool[i]) {
                taken = 1u;
                break;
            }
        }
        if (taken == 0u) {
            cli = &s_i2c_cli_pool[i];
            break;
        }
    }
    if (!cli) {
        return (struct i2c_client *)0;
    }
    ldrv_memset0(cli, (uint32)sizeof(*cli));
    n = 0u;
    cli->addr = info->addr;
    cli->adapter = adap;
    for (n = 0u; info->type[n] != '\0'; n++) {
        cli->name[n] = info->type[n];
    }
    cli->name[n] = '\0';
    cli->dev.init_name = cli->name;
    cli->dev.of_node = info->of_node;
    cli->registered = 1u;
    s_i2c_cli[s_i2c_cli_used++] = cli;
    ldrv_i2c_probe_client(cli);
    return cli;
}

void i2c_unregister_device(struct i2c_client *cli)
{
    int32 slot = ldrv_i2c_cli_slot(cli);

    if (slot < 0) {
        return;
    }
    if (cli->driver) {
        if (cli->driver->remove) {
            cli->driver->remove(cli);
        }
        cli->driver = (struct i2c_driver *)0;
    }
    /* devres 必须先回卷再还内存：devm_* 的指针都落在这块客户端里/由它记账。 */
    arkrtos_ldrv_devres_release_all(&cli->dev);
    ldrv_i2c_pop((void **)s_i2c_cli, &s_i2c_cli_used, (uint32)slot);
    /* 池里的对象不清零：reset()/下一次 i2c_new_device() 会整块清。只把
     * 「这个槽不再有效」的两个判据写清楚（registered == 0 就查不到）。 */
    cli->registered = 0u;
    cli->adapter = (struct i2c_adapter *)0;
}

/* 参数检查：一帧都还没发就拒掉的错误都记 `bad_msg`；"控制器/适配器不在"
 * 记 `no_adapter`。两者分开，门禁才能区分"驱动写错参数"和"板级没登记"。 */
static int ldrv_i2c_check_msgs(const struct i2c_msg *msgs, int num)
{
    int i;

    if (!msgs || (num <= 0)) {
        return -EINVAL;
    }
    for (i = 0; i < num; i++) {
        const struct i2c_msg *m = &msgs[i];

        if (m->flags & I2C_M_TEN) {
            return -EOPNOTSUPP;
        }
        if ((m->addr < I2C_MIN_ADDR) || (m->addr > I2C_MAX_ADDR)) {
            return -EINVAL;
        }
        if (!m->buf || (m->len == 0u)) {
            return -EINVAL;
        }
    }
    return 0;
}

int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
    int32 slot = ldrv_i2c_adap_slot(adap);
    int rc;

    if (slot < 0) {
        s_i2c_stats.no_adapter++;
        return -ENODEV;
    }
    rc = ldrv_i2c_check_msgs(msgs, num);
    if (rc != 0) {
        s_i2c_stats.bad_msg++;
        return rc;
    }
    if (!adap->algo || !adap->algo->master_xfer) {
        s_i2c_stats.no_adapter++;
        return -EOPNOTSUPP;
    }
    if (s_i2c_busy[slot] != 0u) {
        s_i2c_stats.busy++;
        return -EBUSY;      /* 重入：控制器状态机只有一份 */
    }
    s_i2c_busy[slot] = 1u;
    rc = adap->algo->master_xfer(adap, msgs, num);
    s_i2c_busy[slot] = 0u;

    if (rc == num) {
        s_i2c_stats.transfers++;
        s_i2c_stats.msgs += (uint32)num;
        return num;
    }
    /* 控制器返回 0 或部分完成都算错误：返回 0 会让调用方把"没发出去"当成功
     * （Linux 的约定是返回 num 才算全部成功）。 */
    s_i2c_stats.xfer_errors++;
    return (rc < 0) ? rc : -EIO;
}

int i2c_master_send(const struct i2c_client *client, const char *buf, int count)
{
    struct i2c_msg msg;
    int rc;

    if (!client || !buf || (count <= 0)) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    msg.addr = client->addr;
    msg.flags = 0u;
    msg.len = (u16)((count > 0xFFFF) ? 0xFFFF : count);
    msg.buf = (u8 *)buf;
    rc = i2c_transfer(client->adapter, &msg, 1);
    return (rc == 1) ? msg.len : rc;
}

int i2c_master_recv(const struct i2c_client *client, char *buf, int count)
{
    struct i2c_msg msg;
    int rc;

    if (!client || !buf || (count <= 0)) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    msg.addr = client->addr;
    msg.flags = I2C_M_RD;
    msg.len = (u16)((count > 0xFFFF) ? 0xFFFF : count);
    msg.buf = (u8 *)buf;
    rc = i2c_transfer(client->adapter, &msg, 1);
    return (rc == 1) ? msg.len : rc;
}

/* ------------------------------------------------------------
 * SMBus 助手：全部用 `i2c_transfer()` 拼消息。Linux 有控制器的 `smbus_xfer`
 * 快路径，本层的控制器不实现它 —— 拼消息是 ABI 层面等价的（SMBus 读寄存器
 * = 写命令 + 重复起始 + 读 1/2 字节），代价只是多两条消息。
 * ------------------------------------------------------------ */

static s32 ldrv_i2c_smbus_transfer(const struct i2c_client *client,
                                   struct i2c_msg *msgs, int num, int out_len)
{
    int rc;

    if (!client || !client->adapter) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    s_i2c_stats.smbus++;
    rc = i2c_transfer(client->adapter, msgs, num);
    return (rc == num) ? out_len : (s32)rc;
}

s32 i2c_smbus_read_byte(const struct i2c_client *client)
{
    struct i2c_msg msg;
    u8 val = 0u;

    if (!client) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    msg.addr = client->addr;
    msg.flags = I2C_M_RD;
    msg.len = 1u;
    msg.buf = &val;
    {
        s32 rc = ldrv_i2c_smbus_transfer(client, &msg, 1, 0);

        if (rc < 0) {
            return rc;
        }
    }
    return (s32)val;
}

s32 i2c_smbus_write_byte(const struct i2c_client *client, u8 value)
{
    struct i2c_msg msg;
    u8 buf[1];

    if (!client) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    buf[0] = value;
    msg.addr = client->addr;
    msg.flags = 0u;
    msg.len = 1u;
    msg.buf = buf;
    return ldrv_i2c_smbus_transfer(client, &msg, 1, 0);
}

s32 i2c_smbus_read_byte_data(const struct i2c_client *client, u8 command)
{
    struct i2c_msg msgs[2];
    u8 val = 0u;

    if (!client) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    msgs[0].addr = client->addr;
    msgs[0].flags = 0u;
    msgs[0].len = 1u;
    msgs[0].buf = (u8 *)&command;
    msgs[1].addr = client->addr;
    msgs[1].flags = I2C_M_RD;
    msgs[1].len = 1u;
    msgs[1].buf = &val;
    {
        s32 rc = ldrv_i2c_smbus_transfer(client, msgs, 2, 0);

        if (rc < 0) {
            return rc;
        }
    }
    return (s32)val;
}

s32 i2c_smbus_write_byte_data(const struct i2c_client *client, u8 command, u8 value)
{
    struct i2c_msg msg;
    u8 buf[2];

    if (!client) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    buf[0] = command;
    buf[1] = value;
    msg.addr = client->addr;
    msg.flags = 0u;
    msg.len = 2u;
    msg.buf = buf;
    return ldrv_i2c_smbus_transfer(client, &msg, 1, 0);
}

s32 i2c_smbus_read_word_data(const struct i2c_client *client, u8 command)
{
    struct i2c_msg msgs[2];
    u8 val[2];

    val[0] = 0u;
    val[1] = 0u;
    if (!client) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    msgs[0].addr = client->addr;
    msgs[0].flags = 0u;
    msgs[0].len = 1u;
    msgs[0].buf = (u8 *)&command;
    msgs[1].addr = client->addr;
    msgs[1].flags = I2C_M_RD;
    msgs[1].len = 2u;
    msgs[1].buf = val;
    {
        s32 rc = ldrv_i2c_smbus_transfer(client, msgs, 2, 0);

        if (rc < 0) {
            return rc;
        }
    }
    return (s32)((u16)val[0] | ((u16)val[1] << 8));
}

s32 i2c_smbus_write_word_data(const struct i2c_client *client, u8 command, u16 value)
{
    struct i2c_msg msg;
    u8 buf[3];

    if (!client) {
        s_i2c_stats.bad_msg++;
        return -EINVAL;
    }
    buf[0] = command;
    buf[1] = (u8)(value & 0xFFu);
    buf[2] = (u8)((value >> 8) & 0xFFu);
    msg.addr = client->addr;
    msg.flags = 0u;
    msg.len = 3u;
    msg.buf = buf;
    return ldrv_i2c_smbus_transfer(client, &msg, 1, 0);
}

s32 i2c_smbus_read_word_swapped(const struct i2c_client *client, u8 command)
{
    s32 v = i2c_smbus_read_word_data(client, command);

    if (v < 0) {
        return v;
    }
    /* 12 位温度这类寄存器在设备里是**大端**，而 SMBus word 线上是低字节先。 */
    return (s32)(((((u32)v & 0xFFu) << 8) | (((u32)v >> 8) & 0xFFu)));
}

s32 i2c_smbus_write_word_swapped(const struct i2c_client *client, u8 command, u16 value)
{
    return i2c_smbus_write_word_data(client, command,
                                     (u16)(((value & 0xFFu) << 8) | ((value >> 8) & 0xFFu)));
}

int32 arkrtos_ldrv_i2c_stats(arkrtos_ldrv_i2c_stats_t *out)
{
    if (!out) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    *out = s_i2c_stats;
    /* 三个"当前数量"每次现算：它们是表长，不是累计值 —— 统计结构体里放一份
     * 就得在每个登记/注销点手动维护，漏一处读数就会说谎。 */
    out->adapters = s_i2c_adap_used;
    out->clients = s_i2c_cli_used;
    out->drivers = s_i2c_drv_used;
    return ARKRTOS_LDRV_OK;
}

void arkrtos_ldrv_i2c_reset(void)
{
    uint32 i;

    for (i = 0u; i < ARK_LDRV_I2C_ADAPTER_MAX; i++) {
        if (s_i2c_adap[i]) {
            s_i2c_adap[i]->registered = 0u;
        }
        s_i2c_adap[i] = (struct i2c_adapter *)0;
        s_i2c_busy[i] = 0u;
    }
    for (i = 0u; i < ARK_LDRV_I2C_CLIENT_MAX; i++) {
        s_i2c_cli[i] = (struct i2c_client *)0;
    }
    for (i = 0u; i < ARK_LDRV_I2C_DRIVER_MAX; i++) {
        s_i2c_drv[i] = (struct i2c_driver *)0;
    }
    s_i2c_adap_used = 0u;
    s_i2c_cli_used = 0u;
    s_i2c_drv_used = 0u;
    for (i = 0u; i < (uint32)sizeof(s_i2c_stats); i++) {
        ((uint8 *)&s_i2c_stats)[i] = 0u;
    }
}

/* ============================================================
 * 十四、IOMMU：域/设备绑定/映射账本（页表与 TLB 交板级）
 * @details 内核核心只拥有「域池、设备-域绑定、映射条目账本、参数/对齐/窗口
 *          校验、缺页派发」，页表与 TLB 由板级 `struct arkrtos_ldrv_iommu_ops`
 *          提供。
 *
 *          为什么没有板级 ops 就一律失败：本层拿不到「设备看到的是哪个地址
 *          空间」的事实（i.MX6UL 这类 SoC 根本没有 IOMMU），猜错就是**静默
 *          数据损坏** —— 设备按一个 CPU 不知道的地址访问内存。航空级系统宁可
 *          「明确没有隔离」，不可「假装有隔离」。
 *
 *          粒度固定 4 KiB（Linux 有 pgsize_bitmap 按域协商）：iova / paddr /
 *          size 必须是 4096 的倍数，否则 -EINVAL。撤销只认整条命中：撤多一半
 *          是"少映射"、留一半是"多映射"，两种都是静默错数据，所以宁可让调用
 *          方把映射切成自己要撤的形状。
 * ============================================================ */

#define LDRV_IOMMU_PAGE      4096u
#define LDRV_IOMMU_MAX_WINDOW (1024u * 1024u)

static const struct arkrtos_ldrv_iommu_ops *s_iommu_ops;
static struct iommu_domain  s_iommu_dom[ARK_LDRV_IOMMU_DOMAIN_MAX];
static struct iommu_domain *s_iommu_dev_dom[ARK_LDRV_IOMMU_DEV_MAX];
static struct device       *s_iommu_dev[ARK_LDRV_IOMMU_DEV_MAX];
static arkrtos_ldrv_iommu_stats_t s_iommu_stats;

const struct arkrtos_ldrv_iommu_ops *arkrtos_ldrv_iommu_set_ops(
    const struct arkrtos_ldrv_iommu_ops *ops)
{
    const struct arkrtos_ldrv_iommu_ops *old = s_iommu_ops;

    s_iommu_ops = ops;
    return old;
}

static int ldrv_iommu_aligned(arkrtos_uptr_t v)
{
    return (v & (arkrtos_uptr_t)(LDRV_IOMMU_PAGE - 1u)) == 0u;
}

/* 板级自报的窗口必须可用：2 的幂、不少于一页、不超过 1 MiB。写错就是板级
 * bug，这里拒绝而不是"按最大值截一段"（截出来的窗口和板级页表不一致，
 * 属静默错数据）。 */
static int ldrv_iommu_window_ok(const struct arkrtos_ldrv_iommu_ops *ops)
{
    arkrtos_uptr_t w = ops->iova_window;

    if (w < (arkrtos_uptr_t)LDRV_IOMMU_PAGE ||
        w > (arkrtos_uptr_t)LDRV_IOMMU_MAX_WINDOW) {
        return 0;
    }
    return (w & (w - 1u)) == 0u;
}

static struct iommu_domain *ldrv_iommu_dom_of(const struct device *dev)
{
    uint32 i;

    if (!dev) {
        return (struct iommu_domain *)0;
    }
    for (i = 0u; i < ARK_LDRV_IOMMU_DEV_MAX; i++) {
        if (s_iommu_dev[i] == dev && s_iommu_dev_dom[i]) {
            return s_iommu_dev_dom[i];
        }
    }
    return (struct iommu_domain *)0;
}

static void ldrv_iommu_detach_all(struct iommu_domain *dom)
{
    uint32 i;

    for (i = 0u; i < ARK_LDRV_IOMMU_DEV_MAX; i++) {
        if (s_iommu_dev_dom[i] == dom && s_iommu_dev[i]) {
            s_iommu_dev_dom[i] = (struct iommu_domain *)0;
            s_iommu_dev[i] = (struct device *)0;
            if (s_iommu_stats.attached > 0u) {
                s_iommu_stats.attached--;
            }
        }
    }
}

struct iommu_domain *iommu_domain_alloc(int type)
{
    uint32 i;

    if (!s_iommu_ops || !s_iommu_ops->domain_alloc ||
        !s_iommu_ops->map || !s_iommu_ops->unmap) {
        s_iommu_stats.no_ops++;
        return (struct iommu_domain *)0;
    }
    if (!ldrv_iommu_window_ok(s_iommu_ops)) {
        s_iommu_stats.bad_param++;
        return (struct iommu_domain *)0;
    }
    if (type != IOMMU_DOMAIN_UNMANAGED && type != IOMMU_DOMAIN_DMA &&
        type != IOMMU_DOMAIN_IDENTITY) {
        s_iommu_stats.bad_param++;
        return (struct iommu_domain *)0;
    }
    for (i = 0u; i < ARK_LDRV_IOMMU_DOMAIN_MAX; i++) {
        struct iommu_domain *dom = &s_iommu_dom[i];
        void *priv;

        if (dom->used) {
            continue;
        }
        priv = s_iommu_ops->domain_alloc();
        if (!priv) {
            return (struct iommu_domain *)0;   /* 板级建不出页表根：如实回 NULL */
        }
        dom->type = (unsigned int)type;
        dom->priv = priv;
        dom->window = (unsigned long)s_iommu_ops->iova_window;
        dom->nent = 0u;
        dom->fault_handler = (int (*)(struct iommu_domain *, struct device *,
                                      unsigned long, int, void *))0;
        dom->fault_token = (void *)0;
        dom->used = 1u;
        s_iommu_stats.domains++;
        return dom;
    }
    s_iommu_stats.bad_param++;   /* 域表满 */
    return (struct iommu_domain *)0;
}

void iommu_domain_free(struct iommu_domain *domain)
{
    uint32 i;

    if (!domain || !domain->used) {
        return;
    }
    /* 先把映射逐条交还板级。用当前装的 ops：如果板级在这一步之前就把 ops
     * 摘了，本层只能清账（没有页表可拆），这已经在文档边界里写明。 */
    if (s_iommu_ops && s_iommu_ops->unmap && domain->priv) {
        for (i = 0u; i < domain->nent; i++) {
            (void)s_iommu_ops->unmap(domain->priv,
                                     (arkrtos_uptr_t)domain->ent[i].iova,
                                     (arkrtos_uptr_t)domain->ent[i].size);
        }
    }
    ldrv_iommu_detach_all(domain);
    if (s_iommu_ops && s_iommu_ops->domain_free && domain->priv) {
        s_iommu_ops->domain_free(domain->priv);
    }
    if (s_iommu_stats.mappings >= domain->nent) {
        s_iommu_stats.mappings -= domain->nent;
    } else {
        s_iommu_stats.mappings = 0u;
    }
    for (i = 0u; i < domain->nent; i++) {
        if (s_iommu_stats.mapped_bytes >= (uint32)domain->ent[i].size) {
            s_iommu_stats.mapped_bytes -= (uint32)domain->ent[i].size;
        } else {
            s_iommu_stats.mapped_bytes = 0u;
        }
    }
    if (s_iommu_stats.domains > 0u) {
        s_iommu_stats.domains--;
    }
    {
        uint32 k;

        for (k = 0u; k < (uint32)sizeof(*domain); k++) {
            ((uint8 *)domain)[k] = 0u;
        }
    }
}

int iommu_map(struct iommu_domain *domain, unsigned long iova,
              phys_addr_t paddr, unsigned long size, int prot)
{
    uint32 i;
    int32 rc;

    if (!domain || !domain->used) {
        s_iommu_stats.bad_param++;
        return -EINVAL;
    }
    if (!s_iommu_ops || !s_iommu_ops->map) {
        s_iommu_stats.no_ops++;
        return -ENODEV;
    }
    if (domain->type == IOMMU_DOMAIN_IDENTITY) {
        /* identity 域的意思是"设备直接用物理地址"，任何映射请求都是调用方
         * 想错了；建映射会让"直通"和"转换"同时成立。 */
        s_iommu_stats.bad_param++;
        return -EINVAL;
    }
    if (size == 0u ||
        !ldrv_iommu_aligned((arkrtos_uptr_t)iova) ||
        !ldrv_iommu_aligned((arkrtos_uptr_t)paddr) ||
        !ldrv_iommu_aligned((arkrtos_uptr_t)size)) {
        s_iommu_stats.bad_param++;
        return -EINVAL;
    }
    if (prot == 0 || (prot & ~(int)(IOMMU_READ | IOMMU_WRITE)) != 0) {
        s_iommu_stats.bad_param++;
        return -EINVAL;
    }
    if (iova >= domain->window ||
        size > domain->window - iova) {
        s_iommu_stats.bad_param++;
        return -EINVAL;
    }
    for (i = 0u; i < domain->nent; i++) {
        unsigned long e = domain->ent[i].iova;

        if (iova < e + domain->ent[i].size && e < iova + size) {
            s_iommu_stats.overlap++;
            return -EEXIST;
        }
    }
    if (domain->nent >= (uint32)ARK_LDRV_IOMMU_MAP_MAX) {
        s_iommu_stats.map_failures++;
        return -ENOSPC;
    }
    rc = s_iommu_ops->map(domain->priv, (arkrtos_uptr_t)iova,
                          (arkrtos_uptr_t)paddr, (arkrtos_uptr_t)size,
                          (uint32)prot);
    if (rc != 0) {
        s_iommu_stats.map_failures++;
        return (rc < 0) ? rc : -EIO;
    }
    domain->ent[domain->nent].iova = iova;
    domain->ent[domain->nent].paddr = (unsigned long)paddr;
    domain->ent[domain->nent].size = size;
    domain->ent[domain->nent].prot = prot;
    domain->nent++;
    s_iommu_stats.maps++;
    s_iommu_stats.mappings++;
    s_iommu_stats.mapped_bytes += (uint32)size;
    if (s_iommu_ops->tlb_sync) {
        s_iommu_ops->tlb_sync(domain->priv, (arkrtos_uptr_t)iova,
                              (arkrtos_uptr_t)size, 0);
        s_iommu_stats.tlb_syncs++;
    }
    return 0;
}

unsigned long iommu_unmap(struct iommu_domain *domain, unsigned long iova,
                          unsigned long size)
{
    uint32 i;
    arkrtos_uptr_t got;

    if (!domain || !domain->used || size == 0u ||
        !ldrv_iommu_aligned((arkrtos_uptr_t)iova) ||
        !ldrv_iommu_aligned((arkrtos_uptr_t)size)) {
        s_iommu_stats.bad_param++;
        return 0ul;
    }
    if (!s_iommu_ops || !s_iommu_ops->unmap) {
        s_iommu_stats.no_ops++;
        return 0ul;
    }
    for (i = 0u; i < domain->nent; i++) {
        if (domain->ent[i].iova == iova && domain->ent[i].size == size) {
            break;
        }
    }
    if (i >= domain->nent) {
        s_iommu_stats.unmap_misses++;
        return 0ul;
    }
    got = s_iommu_ops->unmap(domain->priv, (arkrtos_uptr_t)iova,
                             (arkrtos_uptr_t)size);
    if (got != (arkrtos_uptr_t)size) {
        /* 板级没有按整条撤：账本不跟着改（跟着改就是替板级擦屁股，下次
         * 真正释放内存时会有人拿到还被映射着的页）。 */
        s_iommu_stats.unmap_misses++;
        return (unsigned long)got;
    }
    domain->nent--;
    for (; i < domain->nent; i++) {
        domain->ent[i] = domain->ent[i + 1u];
    }
    s_iommu_stats.unmaps++;
    if (s_iommu_stats.mappings > 0u) {
        s_iommu_stats.mappings--;
    }
    if (s_iommu_stats.mapped_bytes >= (uint32)size) {
        s_iommu_stats.mapped_bytes -= (uint32)size;
    } else {
        s_iommu_stats.mapped_bytes = 0u;
    }
    if (s_iommu_ops->tlb_sync) {
        s_iommu_ops->tlb_sync(domain->priv, (arkrtos_uptr_t)iova,
                              (arkrtos_uptr_t)size, 0);
        s_iommu_stats.tlb_syncs++;
    }
    return size;
}

phys_addr_t iommu_iova_to_phys(struct iommu_domain *domain, unsigned long iova)
{
    uint32 i;

    if (!domain || !domain->used) {
        return (phys_addr_t)0;
    }
    for (i = 0u; i < domain->nent; i++) {
        if (iova >= domain->ent[i].iova &&
            iova < domain->ent[i].iova + domain->ent[i].size) {
            phys_addr_t pa = (phys_addr_t)(domain->ent[i].paddr +
                                           (iova - domain->ent[i].iova));

            /* 账本为准，顺手核对页表读回：不一致就是板级漏了页表写或
             * flush，属真缺陷。 */
            if (s_iommu_ops && s_iommu_ops->iova_to_phys && domain->priv) {
                arkrtos_uptr_t hw = s_iommu_ops->iova_to_phys(
                    domain->priv, (arkrtos_uptr_t)iova);

                if (hw != (arkrtos_uptr_t)pa) {
                    s_iommu_stats.phys_mismatch++;
                }
            }
            return pa;
        }
    }
    if (s_iommu_ops && s_iommu_ops->iova_to_phys && domain->priv) {
        if (s_iommu_ops->iova_to_phys(domain->priv,
                                      (arkrtos_uptr_t)iova) != 0u) {
            /* 板级还映射着本层不知道的东西：这才是真正危险的方向。 */
            s_iommu_stats.phys_mismatch++;
        }
    }
    return (phys_addr_t)0;
}

int iommu_attach_device(struct iommu_domain *domain, struct device *dev)
{
    uint32 i;

    if (!domain || !domain->used || !dev) {
        s_iommu_stats.bad_param++;
        return -EINVAL;
    }
    if (!s_iommu_ops) {
        s_iommu_stats.no_ops++;
        return -ENODEV;
    }
    if (ldrv_iommu_dom_of(dev)) {
        s_iommu_stats.attach_busy++;
        return -EBUSY;
    }
    for (i = 0u; i < ARK_LDRV_IOMMU_DEV_MAX; i++) {
        if (!s_iommu_dev[i]) {
            s_iommu_dev[i] = dev;
            s_iommu_dev_dom[i] = domain;
            s_iommu_stats.attached++;
            return 0;
        }
    }
    s_iommu_stats.bad_param++;   /* 设备表满 */
    return -ENOSPC;
}

void iommu_detach_device(struct iommu_domain *domain, struct device *dev)
{
    uint32 i;

    for (i = 0u; i < ARK_LDRV_IOMMU_DEV_MAX; i++) {
        if (s_iommu_dev[i] == dev && s_iommu_dev_dom[i] == domain) {
            s_iommu_dev[i] = (struct device *)0;
            s_iommu_dev_dom[i] = (struct iommu_domain *)0;
            if (s_iommu_stats.attached > 0u) {
                s_iommu_stats.attached--;
            }
            return;
        }
    }
}

struct iommu_domain *iommu_get_domain_for_dev(struct device *dev)
{
    return ldrv_iommu_dom_of(dev);
}

int iommu_set_fault_handler(struct iommu_domain *domain,
                            int (*handler)(struct iommu_domain *,
                                           struct device *, unsigned long,
                                           int, void *),
                            void *token)
{
    if (!domain || !domain->used) {
        s_iommu_stats.bad_param++;
        return -EINVAL;
    }
    domain->fault_handler = handler;
    domain->fault_token = token;
    return 0;
}

int32 arkrtos_ldrv_iommu_report_fault(struct device *dev,
                                      arkrtos_uptr_t iova, uint32 flags)
{
    struct iommu_domain *dom;
    int rc;

    s_iommu_stats.faults++;
    dom = ldrv_iommu_dom_of(dev);
    if (!dom) {
        s_iommu_stats.faults_unhandled++;
        return -ENODEV;
    }
    if (!dom->fault_handler) {
        s_iommu_stats.faults_unhandled++;
        return -EINVAL;
    }
    rc = dom->fault_handler(dom, dev, (unsigned long)iova, (int)flags,
                            dom->fault_token);
    if (rc == 0) {
        s_iommu_stats.faults_handled++;
        return 0;
    }
    s_iommu_stats.faults_unhandled++;
    return (int32)rc;
}

int32 arkrtos_ldrv_iommu_stats(arkrtos_ldrv_iommu_stats_t *out)
{
    uint32 i;

    if (!out) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    /* 当前状态三项（域/映射/设备/字节）在增量里维护，这里再算一遍自己那份
     * 累加不划算；只把表内真实状态校准一次，免得某条错误路径漏减。 */
    s_iommu_stats.domains = 0u;
    s_iommu_stats.mappings = 0u;
    s_iommu_stats.mapped_bytes = 0u;
    s_iommu_stats.attached = 0u;
    for (i = 0u; i < ARK_LDRV_IOMMU_DOMAIN_MAX; i++) {
        uint32 k;

        if (!s_iommu_dom[i].used) {
            continue;
        }
        s_iommu_stats.domains++;
        s_iommu_stats.mappings += s_iommu_dom[i].nent;
        for (k = 0u; k < s_iommu_dom[i].nent; k++) {
            s_iommu_stats.mapped_bytes += (uint32)s_iommu_dom[i].ent[k].size;
        }
    }
    for (i = 0u; i < ARK_LDRV_IOMMU_DEV_MAX; i++) {
        if (s_iommu_dev[i]) {
            s_iommu_stats.attached++;
        }
    }
    *out = s_iommu_stats;
    return ARKRTOS_LDRV_OK;
}

void arkrtos_ldrv_iommu_reset(void)
{
    uint32 i;

    for (i = 0u; i < ARK_LDRV_IOMMU_DOMAIN_MAX; i++) {
        if (s_iommu_dom[i].used) {
            iommu_domain_free(&s_iommu_dom[i]);
        }
    }
    for (i = 0u; i < ARK_LDRV_IOMMU_DEV_MAX; i++) {
        s_iommu_dev[i] = (struct device *)0;
        s_iommu_dev_dom[i] = (struct iommu_domain *)0;
    }
    for (i = 0u; i < (uint32)sizeof(s_iommu_stats); i++) {
        ((uint8 *)&s_iommu_stats)[i] = 0u;
    }
    /* 板级 ops 保持不动：它属于板级生命周期（与 dma/clk 同口径）。 */
}



/* ============================================================
 * 十五、SPI：控制器表、设备表、驱动匹配、消息泵（控制器在板级）
 * @details Linux 里这一层是 `drivers/spi/spi.c` 的骨架：驱动侧看到的还是
 *          `spi_driver` + `probe(spi)` + `spi_sync()` / `spi_write_then_read()`。
 *          控制器（ECSPI 寄存器、FIFO、时钟分频、CS 时序）是板级，本层只认
 *          `transfer_one()`（以及可选的 `set_cs()` / `setup()`）。
 *
 *          三条硬口径（与 I2C 层同源，理由也一样）：
 *            ① 没有控制器就没有总线：`spi_sync()` 回 `-ENODEV`，不静默回 0；
 *            ② 控制器没有 `transfer_one` 就登记不上（`-EOPNOTSUPP`）；
 *            ③ 一次只跑一条消息（重入 `-EBUSY`），本层没有等待队列也没有
 *               消息线程 —— 有队列就得有"谁来推进"的答案，而那个答案在
 *               MCU 档是调度器策略，不是总线框架的事。
 *
 *          为什么 `transfer_one()` 返回 1 要当成功停止：Linux 的语义是
 *          "控制器已经处理完这条消息、不要再喂了"（`spi_bitbang` 之类的
 *          多段一次成型用它）。把它当错误会让合法驱动装不进本层。
 * ============================================================ */

static struct spi_controller *s_spi_ctlr[ARK_LDRV_SPI_CONTROLLER_MAX];
static uint32 s_spi_ctlr_used;

/* 与 i2c 同：按槽而不是按指针记"在途"，控制器注销后同一下标可立刻重登记。 */
static uint8 s_spi_busy[ARK_LDRV_SPI_CONTROLLER_MAX];

/* 设备对象放静态池：一个 `struct device` 带 8 张 devres 记账表（≈600 B），
 * 从 4 KB arena 里切不够用（同 i2c 客户端池的理由）。 */
static struct spi_device  s_spi_dev_pool[ARK_LDRV_SPI_DEVICE_MAX];
static struct spi_device *s_spi_dev[ARK_LDRV_SPI_DEVICE_MAX];
static uint32 s_spi_dev_used;

static struct spi_driver *s_spi_drv[ARK_LDRV_SPI_DRIVER_MAX];
static uint32 s_spi_drv_used;

static arkrtos_ldrv_spi_stats_t s_spi_stats;

/* mode_bits == 0 时的口径：按"定义的位全支持"处理（Linux 里 0 是"只能跑
 * 模式 0"的反面 —— 本层要求板级把能力写清楚才好拒绝，所以 0 当作未声明）。 */
#define LDRV_SPI_MODE_ALL 0xFFu

static int32 ldrv_spi_ctlr_slot(const struct spi_controller *ctlr)
{
    uint32 i;

    if (!ctlr || ctlr->registered == 0u) {
        return -1;
    }
    for (i = 0u; i < s_spi_ctlr_used; i++) {
        if (s_spi_ctlr[i] == ctlr) {
            return (int32)i;
        }
    }
    return -1;
}

static int32 ldrv_spi_dev_slot(const struct spi_device *spi)
{
    uint32 i;

    if (!spi || spi->registered == 0u) {
        return -1;
    }
    for (i = 0u; i < s_spi_dev_used; i++) {
        if (s_spi_dev[i] == spi) {
            return (int32)i;
        }
    }
    return -1;
}

/* 模态名长度上界就是 modalias 的大小（32）：超了说明板级表写错，不截断
 * （截断会让两个设备撞成同一个名字，读数就分不清谁是谁）。 */
static int ldrv_spi_name_ok(const char *name)
{
    uint32 n = 0u;

    if (!name || name[0] == '\0') {
        return 0;
    }
    while (name[n] != '\0') {
        n++;
        if (n >= (uint32)sizeof(((struct spi_device *)0)->modalias)) {
            return 0;
        }
    }
    return 1;
}

/* 驱动与设备的匹配：compatible 优先（有设备树节点时），再 id_table，最后
 * 驱动名对模态名 —— 与 Linux 的 `spi_match_device()` 同序。 */
static int ldrv_spi_match(const struct spi_device *spi,
                          const struct spi_driver *drv)
{
    if (!spi || !drv) {
        return 0;
    }
    if (drv->of_match_table && spi->dev.of_node) {
        if (of_match_device(drv->of_match_table, spi->dev.of_node)) {
            return 1;
        }
    }
    if (drv->id_table) {
        uint32 i;

        for (i = 0u; drv->id_table[i].name[0] != '\0'; i++) {
            if (of_strcmp(drv->id_table[i].name, spi->modalias) == 0) {
                return 1;
            }
        }
    }
    if (drv->name && of_strcmp(drv->name, spi->modalias) == 0) {
        return 1;
    }
    return 0;
}

/* 给一个设备找驱动并 probe。已经认领的不重复探（同 platform 总线：不重复写
 * 寄存器）。probe 失败逆序回卷 devres —— 失败路径漏掉 devm_* 是真实泄漏。 */
static void ldrv_spi_probe_dev(struct spi_device *spi)
{
    uint32 i;

    if (!spi || spi->driver || spi->registered == 0u) {
        return;
    }
    for (i = 0u; i < s_spi_drv_used; i++) {
        struct spi_driver *drv = s_spi_drv[i];
        int rc;

        if (!ldrv_spi_match(spi, drv)) {
            continue;
        }
        rc = drv->probe ? drv->probe(spi) : -ENODEV;
        if (rc == 0) {
            spi->driver = drv;
            s_spi_stats.probes++;
        } else {
            s_spi_stats.probe_failures++;
            arkrtos_ldrv_devres_release_all(&spi->dev);
            arkrtos_ldrv_printf("[spi] %s@cs%u: probe failed rc=%d",
                                spi->modalias, (uint32)spi->chip_select, rc);
        }
        return;     /* 一个设备只认一个驱动（Linux 同） */
    }
}

static void ldrv_spi_probe_all(void)
{
    uint32 i;

    for (i = 0u; i < s_spi_dev_used; i++) {
        ldrv_spi_probe_dev(s_spi_dev[i]);
    }
}

int spi_register_controller(struct spi_controller *ctlr)
{
    uint32 i;

    if (!ctlr || !ldrv_spi_name_ok(ctlr->name) || (ctlr->num_chipselect == 0u)) {
        return -EINVAL;
    }
    if (!ctlr->transfer_one) {
        /* 不能传数据的控制器登记进来，驱动会以为总线可用，然后在第一笔
         * 传输上报错 —— 错误离根因太远。这里就拒。 */
        return -EOPNOTSUPP;
    }
    for (i = 0u; i < s_spi_ctlr_used; i++) {
        if (s_spi_ctlr[i] == ctlr) {
            return -EBUSY;      /* 同一个控制器登记两次 */
        }
        if (s_spi_ctlr[i]->bus_num == ctlr->bus_num) {
            return -EBUSY;      /* 总线号重复：读数会串 */
        }
    }
    if (s_spi_ctlr_used >= ARK_LDRV_SPI_CONTROLLER_MAX) {
        return -ENOSPC;
    }
    if (!ctlr->dev.init_name) {
        ctlr->dev.init_name = ctlr->name;
    }
    ctlr->registered = 1u;
    s_spi_busy[s_spi_ctlr_used] = 0u;
    s_spi_ctlr[s_spi_ctlr_used++] = ctlr;
    return 0;
}

int spi_unregister_controller(struct spi_controller *ctlr)
{
    int32 slot = ldrv_spi_ctlr_slot(ctlr);
    uint32 i;

    if (slot < 0) {
        return -ENODEV;
    }
    /* 还有设备挂着就不许摘：先 `spi_unregister_device()`（Linux 的顺序）。 */
    for (i = 0u; i < s_spi_dev_used; i++) {
        if (s_spi_dev[i]->controller == ctlr) {
            return -EBUSY;
        }
    }
    ldrv_i2c_pop((void **)s_spi_ctlr, &s_spi_ctlr_used, (uint32)slot);
    /* 该槽之后的槽位整体前移了，busy 标志按槽记会错位 —— 整排重排一次
     * （表最多两三个元素，代价可以忽略；错位会让"重入"拦到别的控制器）。 */
    for (i = (uint32)slot; (i + 1u) < (ARK_LDRV_SPI_CONTROLLER_MAX); i++) {
        s_spi_busy[i] = s_spi_busy[i + 1u];
    }
    s_spi_busy[ARK_LDRV_SPI_CONTROLLER_MAX - 1u] = 0u;
    ctlr->registered = 0u;
    return 0;
}

struct spi_controller *spi_busnum_to_master(u16 bus_num)
{
    uint32 i;

    for (i = 0u; i < s_spi_ctlr_used; i++) {
        if ((s_spi_ctlr[i]->registered != 0u)
            && (s_spi_ctlr[i]->bus_num == (u32)bus_num)) {
            return s_spi_ctlr[i];
        }
    }
    return (struct spi_controller *)0;
}

int spi_register_driver(struct spi_driver *drv)
{
    uint32 i;

    if (!drv || !ldrv_spi_name_ok(drv->name)) {
        return -EINVAL;
    }
    for (i = 0u; i < s_spi_drv_used; i++) {
        if (s_spi_drv[i] == drv) {
            return -EBUSY;
        }
    }
    if (s_spi_drv_used >= ARK_LDRV_SPI_DRIVER_MAX) {
        return -ENOSPC;
    }
    s_spi_drv[s_spi_drv_used++] = drv;
    ldrv_spi_probe_all();       /* 驱动晚于设备是常态（Linux 同） */
    return 0;
}

void spi_unregister_driver(struct spi_driver *drv)
{
    uint32 i;

    if (!drv) {
        return;
    }
    for (i = 0u; i < s_spi_drv_used; i++) {
        if (s_spi_drv[i] != drv) {
            continue;
        }
        {
            uint32 j;

            /* 先解绑它认领的设备：remove 回调 + devres 回卷，设备留在表上等
             * 下一个驱动（与 i2c 同口径）。 */
            for (j = 0u; j < s_spi_dev_used; j++) {
                struct spi_device *spi = s_spi_dev[j];

                if (spi->driver != drv) {
                    continue;
                }
                if (drv->remove) {
                    drv->remove(spi);
                }
                arkrtos_ldrv_devres_release_all(&spi->dev);
                spi->driver = (struct spi_driver *)0;
                spi->dev.driver_data = (void *)0;
            }
        }
        ldrv_i2c_pop((void **)s_spi_drv, &s_spi_drv_used, i);
        return;
    }
}

/* 设备参数校验（`spi_setup()` 与每笔传输共用的一份口径）。返回 0 或负
 * errno；`what` 只用于账本分流：0 = setup、1 = 传输段。 */
static int ldrv_spi_check_params(struct spi_device *spi)
{
    struct spi_controller *ctlr;
    u32 mode;
    u32 mask;
    u32 bpw;

    if (!spi || spi->registered == 0u) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    ctlr = spi->controller;
    if (!ctlr || ctlr->registered == 0u) {
        s_spi_stats.no_ctlr++;
        return -ENODEV;
    }
    mode = (u32)spi->mode;
    if (mode & ~(ctlr->mode_bits ? ctlr->mode_bits : LDRV_SPI_MODE_ALL)) {
        s_spi_stats.setup_errors++;
        return -EINVAL;             /* 控制器不支持这个模式：不静默改成模式 0 */
    }
    if (spi->bits_per_word == 0u) {
        spi->bits_per_word = 8u;    /* Linux 的默认值 */
    }
    bpw = (u32)spi->bits_per_word;
    if ((bpw == 0u) || (bpw > 32u) || ((bpw & (bpw - 1u)) != 0u)) {
        s_spi_stats.setup_errors++;
        return -EINVAL;             /* 非 2 的幂：驱动器算不出位时钟 */
    }
    mask = ctlr->bits_per_word_mask ? ctlr->bits_per_word_mask : SPI_BPW_MASK(8u);
    if ((mask & SPI_BPW_MASK(bpw)) == 0u) {
        s_spi_stats.setup_errors++;
        return -EINVAL;
    }
    if (spi->max_speed_hz == 0u) {
        spi->max_speed_hz = ctlr->max_speed_hz ? ctlr->max_speed_hz : 1000000u;
    }
    if (ctlr->max_speed_hz && (spi->max_speed_hz > ctlr->max_speed_hz)) {
        s_spi_stats.setup_errors++;
        return -EINVAL;
    }
    if (ctlr->min_speed_hz && (spi->max_speed_hz < ctlr->min_speed_hz)) {
        s_spi_stats.setup_errors++;
        return -EINVAL;
    }
    return 0;
}

int spi_setup(struct spi_device *spi)
{
    int rc = ldrv_spi_check_params(spi);

    if (rc != 0) {
        return rc;
    }
    if (spi->controller->setup) {
        rc = spi->controller->setup(spi);
        if (rc != 0) {
            s_spi_stats.setup_errors++;
        }
    }
    return rc;
}

/* 传输段的参数校验：`len == 0` 与「tx/rx 都空」都是驱动写错，不是总线错。
 * 段级的 speed / bits_per_word 覆盖值走与设备同一套边界。 */
static int ldrv_spi_check_xfer(const struct spi_controller *ctlr,
                               const struct spi_transfer *x)
{
    u32 speed;
    u32 bpw;
    u32 mask;

    if (!x || (x->len == 0u) || (!x->tx_buf && !x->rx_buf)) {
        return -EINVAL;
    }
    speed = x->speed_hz;
    if (speed != 0u) {
        if (ctlr->max_speed_hz && (speed > ctlr->max_speed_hz)) {
            return -EINVAL;
        }
        if (ctlr->min_speed_hz && (speed < ctlr->min_speed_hz)) {
            return -EINVAL;
        }
    }
    bpw = (u32)x->bits_per_word;
    if (bpw != 0u) {
        mask = ctlr->bits_per_word_mask ? ctlr->bits_per_word_mask
                                        : SPI_BPW_MASK(8u);
        if ((bpw > 32u) || ((bpw & (bpw - 1u)) != 0u)
            || ((mask & SPI_BPW_MASK(bpw)) == 0u)) {
            return -EINVAL;
        }
    }
    return 0;
}

void spi_message_init(struct spi_message *msg)
{
    if (msg) {
        ldrv_memset0(msg, (uint32)sizeof(*msg));
    }
}

int spi_message_add_tail(struct spi_transfer *xfer, struct spi_message *msg)
{
    if (!msg || !xfer) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    if (msg->n >= (unsigned)ARK_LDRV_SPI_XFER_MAX) {
        /* 不静默丢段：少发一段在 SPI 上是"寄存器写了一半"，比失败更难查。 */
        s_spi_stats.bad_arg++;
        return -ENOSPC;
    }
    msg->transfers[msg->n++] = xfer;
    return 0;
}

/* 消息泵：CS（若控制器提供 set_cs）→ 逐段 transfer_one → 段间延时 →
 * 收尾 CS。账本只记"真的推进过"的事，失败也如实停在中途（`actual_length`）。 */
static int ldrv_spi_pump(struct spi_device *spi, struct spi_message *msg)
{
    struct spi_controller *ctlr;
    int32 slot;
    unsigned i;
    int rc = 0;

    if (!spi || spi->registered == 0u || !msg) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    ctlr = spi->controller;
    if (!ctlr || ctlr->registered == 0u) {
        s_spi_stats.no_ctlr++;
        return -ENODEV;
    }
    if (!ctlr->transfer_one) {
        s_spi_stats.no_ctlr++;
        return -EOPNOTSUPP;
    }
    if (msg->n == 0u) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    slot = ldrv_spi_ctlr_slot(ctlr);
    if (slot < 0) {
        s_spi_stats.no_ctlr++;
        return -ENODEV;
    }
    msg->ctlr = ctlr;
    msg->spi = spi;
    msg->actual_length = 0u;
    for (i = 0u; i < msg->n; i++) {
        rc = ldrv_spi_check_xfer(ctlr, msg->transfers[i]);
        if (rc != 0) {
            s_spi_stats.bad_arg++;
            return rc;
        }
    }
    if (s_spi_busy[slot] != 0u) {
        s_spi_stats.busy++;
        return -EBUSY;      /* 重入：控制器状态机只有一份 */
    }
    s_spi_busy[slot] = 1u;
    if (ctlr->set_cs) {
        rc = ctlr->set_cs(spi, true);
    }
    if (rc == 0) {
        for (i = 0u; i < msg->n; i++) {
            struct spi_transfer *x = msg->transfers[i];

            rc = ctlr->transfer_one(ctlr, spi, x);
            if (rc < 0) {
                s_spi_stats.errors++;
                break;
            }
            s_spi_stats.transfers++;
            if (x->tx_buf) {
                s_spi_stats.tx_bytes += (uint32)x->len;
            }
            if (x->rx_buf) {
                s_spi_stats.rx_bytes += (uint32)x->len;
            }
            msg->actual_length += (unsigned)x->len;
            if (x->delay_usecs != 0u) {
                /* 端口层的忙等：本档没有 `usleep_range()`，也不该为一条段间
                 * 延时拉起调度器（Linux 的 `spi_transfer_delay_exec()` 在
                 * 原子上下文里同样是忙等）。 */
                arkrtos_port_delay_us((uint32)x->delay_usecs);
            }
            if (rc == 1) {
                rc = 0;     /* 控制器说"消息到此为止"，不是错误 */
                break;
            }
            if ((x->cs_change != 0u) && ctlr->set_cs) {
                int rc2;

                rc2 = ctlr->set_cs(spi, false);
                if (rc2 != 0) {
                    rc = rc2;
                    break;
                }
                rc2 = ctlr->set_cs(spi, true);
                if (rc2 != 0) {
                    rc = rc2;
                    break;
                }
            }
        }
    }
    if (ctlr->set_cs) {
        int rc2 = ctlr->set_cs(spi, false);

        if ((rc == 0) && (rc2 != 0)) {
            rc = rc2;   /* 收尾失败要上报：片选卡住＝总线被别人占着 */
        }
    }
    s_spi_busy[slot] = 0u;
    if (rc == 0) {
        s_spi_stats.messages++;
    }
    return rc;
}

int spi_sync(struct spi_device *spi, struct spi_message *msg)
{
    if (!msg) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    msg->status = ldrv_spi_pump(spi, msg);
    return msg->status;
}

int spi_async(struct spi_device *spi, struct spi_message *msg)
{
    /* 见头文件差异 2：本层没有工作队列，异步 = 同步；`complete` 不会被调。 */
    return spi_sync(spi, msg);
}

int spi_write(struct spi_device *spi, const void *buf, size_t len)
{
    struct spi_transfer xfer;
    struct spi_message msg;

    if (!buf) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    ldrv_memset0(&xfer, (uint32)sizeof(xfer));
    xfer.tx_buf = buf;
    xfer.len = (unsigned)len;
    spi_message_init(&msg);
    (void)spi_message_add_tail(&xfer, &msg);
    return spi_sync(spi, &msg);
}

int spi_read(struct spi_device *spi, void *buf, size_t len)
{
    struct spi_transfer xfer;
    struct spi_message msg;

    if (!buf) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    ldrv_memset0(&xfer, (uint32)sizeof(xfer));
    xfer.rx_buf = buf;
    xfer.len = (unsigned)len;
    spi_message_init(&msg);
    (void)spi_message_add_tail(&xfer, &msg);
    return spi_sync(spi, &msg);
}

int spi_write_then_read(struct spi_device *spi,
                        const void *txbuf, unsigned n_tx,
                        void *rxbuf, unsigned n_rx)
{
    struct spi_transfer tx;
    struct spi_transfer rx;
    struct spi_message msg;

    if ((n_tx != 0u) && !txbuf) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    if ((n_rx != 0u) && !rxbuf) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    if ((n_tx == 0u) && (n_rx == 0u)) {
        s_spi_stats.bad_arg++;
        return -EINVAL;
    }
    spi_message_init(&msg);
    if (n_tx != 0u) {
        ldrv_memset0(&tx, (uint32)sizeof(tx));
        tx.tx_buf = txbuf;
        tx.len = n_tx;
        (void)spi_message_add_tail(&tx, &msg);
    }
    if (n_rx != 0u) {
        ldrv_memset0(&rx, (uint32)sizeof(rx));
        rx.rx_buf = rxbuf;
        rx.len = n_rx;
        (void)spi_message_add_tail(&rx, &msg);
    }
    return spi_sync(spi, &msg);
}

struct spi_device *spi_new_device(struct spi_controller *ctlr,
                                  const struct spi_board_info *info)
{
    struct spi_device *spi;
    uint32 i;
    uint32 n;
    int rc;

    if ((ldrv_spi_ctlr_slot(ctlr) < 0) || !info || !ldrv_spi_name_ok(info->modalias)) {
        s_spi_stats.bad_arg++;
        return (struct spi_device *)0;
    }
    if ((uint32)info->chip_select >= ctlr->num_chipselect) {
        s_spi_stats.bad_arg++;
        return (struct spi_device *)0;
    }
    for (i = 0u; i < s_spi_dev_used; i++) {
        if ((s_spi_dev[i]->controller == ctlr)
            && (s_spi_dev[i]->chip_select == (uint32)info->chip_select)) {
            s_spi_stats.cs_conflict++;
            return (struct spi_device *)0;
        }
    }
    if (s_spi_dev_used >= ARK_LDRV_SPI_DEVICE_MAX) {
        return (struct spi_device *)0;
    }
    spi = (struct spi_device *)0;
    for (i = 0u; i < ARK_LDRV_SPI_DEVICE_MAX; i++) {
        uint32 j;
        uint32 taken = 0u;

        for (j = 0u; j < s_spi_dev_used; j++) {
            if (s_spi_dev[j] == &s_spi_dev_pool[i]) {
                taken = 1u;
                break;
            }
        }
        if (taken == 0u) {
            spi = &s_spi_dev_pool[i];
            break;
        }
    }
    if (!spi) {
        return (struct spi_device *)0;
    }
    ldrv_memset0(spi, (uint32)sizeof(*spi));
    spi->controller = ctlr;
    spi->chip_select = (u32)info->chip_select;
    spi->max_speed_hz = info->max_speed_hz;
    spi->mode = info->mode;
    spi->irq = info->irq;
    for (n = 0u; info->modalias[n] != '\0'; n++) {
        spi->modalias[n] = info->modalias[n];
    }
    spi->modalias[n] = '\0';
    spi->dev.init_name = spi->modalias;
    spi->dev.of_node = info->of_node;
    /* 先 setup 再入表：参数不合控制器能力的设备不该出现在"已登记"里。
     * `spi_setup()` 会校验"设备已登记"，所以这里先把 registered 置位、
     * 失败再清回 —— 与"在不在表里"是两件事：表是 probe 之后才进。 */
    spi->registered = 1u;
    rc = spi_setup(spi);
    if (rc != 0) {
        spi->registered = 0u;
        return (struct spi_device *)0;
    }
    s_spi_dev[s_spi_dev_used++] = spi;
    ldrv_spi_probe_dev(spi);
    return spi;
}

void spi_unregister_device(struct spi_device *spi)
{
    int32 slot = ldrv_spi_dev_slot(spi);

    if (slot < 0) {
        return;
    }
    if (spi->driver) {
        if (spi->driver->remove) {
            spi->driver->remove(spi);
        }
        spi->driver = (struct spi_driver *)0;
    }
    /* devres 必须先回卷再还内存：devm_* 的指针都落在这块设备里/由它记账。 */
    arkrtos_ldrv_devres_release_all(&spi->dev);
    ldrv_i2c_pop((void **)s_spi_dev, &s_spi_dev_used, (uint32)slot);
    spi->registered = 0u;
    spi->controller = (struct spi_controller *)0;
}

int32 arkrtos_ldrv_spi_stats(arkrtos_ldrv_spi_stats_t *out)
{
    if (!out) {
        return ARKRTOS_LDRV_ERR_PARAM;
    }
    *out = s_spi_stats;
    /* 三个"当前数量"每次现算：它们是表长，不是累计值。 */
    out->controllers = s_spi_ctlr_used;
    out->devices = s_spi_dev_used;
    out->drivers = s_spi_drv_used;
    return ARKRTOS_LDRV_OK;
}

void arkrtos_ldrv_spi_reset(void)
{
    uint32 i;

    for (i = 0u; i < ARK_LDRV_SPI_CONTROLLER_MAX; i++) {
        if (s_spi_ctlr[i]) {
            s_spi_ctlr[i]->registered = 0u;
        }
        s_spi_ctlr[i] = (struct spi_controller *)0;
        s_spi_busy[i] = 0u;
    }
    for (i = 0u; i < ARK_LDRV_SPI_DEVICE_MAX; i++) {
        s_spi_dev[i] = (struct spi_device *)0;
    }
    for (i = 0u; i < ARK_LDRV_SPI_DRIVER_MAX; i++) {
        s_spi_drv[i] = (struct spi_driver *)0;
    }
    s_spi_ctlr_used = 0u;
    s_spi_dev_used = 0u;
    s_spi_drv_used = 0u;
    for (i = 0u; i < (uint32)sizeof(s_spi_stats); i++) {
        ((uint8 *)&s_spi_stats)[i] = 0u;
    }
}

#endif /* ARKRTOS_USE_LINUX_DRV */
