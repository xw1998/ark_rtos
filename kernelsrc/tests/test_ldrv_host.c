/**
* @file test_ldrv_host.c
* @brief Linux 驱动源码级移植层（arkrtos_ldrv.c）的宿主单元测试
* @details 这一层是"设备树表 + platform 总线 + 静态 arena + devres + gpiolib"
*          五本账，错的方式几乎都属于**静默**的那一类：
*
*            - arena 少算块头 / 释放不合并 → 没坏，但容量悄悄缩水，
*              最后在客户板上以 ENOMEM 暴露；
*            - devres 不回卷 → probe 失败后内存与 MMIO 登记留着，
*              反复探测（改名重裁）就把账吃光；
*            - 未 gpio_request 就操作 → 两个驱动抢同一根线，谁都不报错；
*            - base 分配不看重叠 → 两个 controller 的编号区间叠在一起，
*              gpio 5 到底是谁的线取决于注册顺序；
*            - `%08x` 不支持 → 照抄的驱动编得过、日志却是 `%08x` 原文，
*              寄存器读数不可读（等于没有日志）。
*
*          被测的是真实的 arkrtos_ldrv.c；GPIO controller 用会记账的假 chip。
*          不链接 board/imx6ull_100ask/drvgpio_mxc.c：真驱动 probe 会碰 MMIO，
*          宿主上没有那块地址空间。`arkrtos_ldrv_register_builtin_drivers()`
*          由本文件提供一个空实现（目标上它由板级驱动注册 mxc + 负向驱动）。
*
*          覆盖范围（如实说明）：
*            已验证：arena 首次适配/拆分/前后合并/耗尽与复用清零、devres 登记与
*                    逆序回卷/表满、设备树属性读取（存在/缺失/长度不足/index）、
*                    of_match_device（compatible 列表/name 兜底/不匹配）、
*                    platform 设备与驱动登记（重名/表满/无 probe）、匹配与探测、
*                    探测失败记账、资源与 IRQ 查询、gpiolib（base 自动分配/
*                    区间重叠/编号边界/重复请求/未请求拒绝/方向语义/无回调
*                    -ENOSYS/chip 注销清账）、sysfs 属性登记（同名 -EEXIST/
*                    表满 -ENOSPC/超长名 -ENAMETOOLONG）、分组前缀与整组回卷、
*                    按名派发的 mode 判权（-EACCES/-EIO/-ENOENT）与短缓冲截断、
*                    sysfs_emit 按 4 KiB 页截断、devm 组卸载回卷与遗留计数、
*                    printf 宽度与零填充。
*            未验证：真 MMIO、真中断、并发（两个任务同时 probe/request）、
*                    mxc 驱动本身的寄存器语义（那要 QEMU 或板子）。
* @note 用法：由 tools/ldrv_gate.py 编译并运行，末行输出 LDRV-HOST OK。
*/

#include "arkrtos_ldrv.h"
#include "arkrtos_irq.h"   /* request_irq 挂在它上面：用例要直接驱动账本 */

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/gpio.h>
#include <linux/gpio/driver.h>
#include <linux/gpio/consumer.h>
#include <linux/regmap.h>
#include <linux/pinctrl/consumer.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/clk.h>
#include <linux/sysfs.h>
#include <linux/debugfs.h>
#include <linux/iommu.h>
#include <linux/dmaengine.h>
#include <linux/i2c.h>
#include <linux/spi.h>

/* 内核中断账本用到的临界区：宿主上是空的（单线程）。
 * 桩定义前先声明（-Wmissing-prototypes）：原型在内核侧由 arkrtos_hal.h 给出，
 * 而这份宿主 TU 不 include 架构端口头，定义点看不见原型。 */
uint32 arkrtos_port_enter_critical(void);
void   arkrtos_port_exit_critical(uint32 state);
void   arkrtos_port_delay_us(uint32 us);

uint32 arkrtos_port_enter_critical(void) { return 0u; }
void   arkrtos_port_exit_critical(uint32 state) { (void)state; }

/* SPI 段间延时走端口层的忙等（见 linux/spi.h 差异 7）。宿主上只累加，
 * 用来断言 `xfer->delay_usecs` 真的被本层执行了而不是被悄悄忽略。 */
static uint32 g_delay_us_sum;
void arkrtos_port_delay_us(uint32 us) { g_delay_us_sum += us; }

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------
 * 断言
 * ------------------------------------------------------------------ */
static int g_checks = 0;
static int g_fails  = 0;

static void ck(int cond, const char *what)
{
    g_checks++;
    if (!cond) {
        g_fails++;
        printf("FAIL: %s\n", what);
    }
}

#define CK_EQ(a, b, msg)                                                     \
    do {                                                                     \
        long long va = (long long)(a);                                       \
        long long vb = (long long)(b);                                       \
        g_checks++;                                                          \
        if (va != vb) {                                                      \
            g_fails++;                                                       \
            printf("FAIL: %s (got %lld want %lld)\n", msg, va, vb);          \
        }                                                                    \
    } while (0)

/* 指针比较单独一条：宿主编译器可能是 32 位，指针直接转 long long 会告警
 * （-Wpointer-to-int-cast）。统一经 arkrtos_uptr_t 中转。 */
#define CK_PTR_EQ(a, b, msg)                                                 \
    do {                                                                     \
        arkrtos_uptr_t va = (arkrtos_uptr_t)(a);                             \
        arkrtos_uptr_t vb = (arkrtos_uptr_t)(b);                             \
        g_checks++;                                                          \
        if (va != vb) {                                                      \
            g_fails++;                                                       \
            printf("FAIL: %s (got %08lx want %08lx)\n", msg,                 \
                   (unsigned long)va, (unsigned long)vb);                    \
        }                                                                    \
    } while (0)

/* 目标上 `arkrtos_ldrv_init()` 会调它注册内置驱动；宿主用例自己注册驱动，
 * 这里给空实现（否则链接不过）。 */
int arkrtos_ldrv_register_builtin_drivers(void)
{
    return 0;
}

/* ------------------------------------------------------------------
 * 一、arena
 * ------------------------------------------------------------------ */
static void test_arena(void)
{
    uint8 *p;
    uint8 *q;
    uint32 used0;
    arkrtos_ldrv_stats_t st;
    int i;
    void *blocks[64];

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset when empty");

    CK_EQ(arkrtos_ldrv_stats((arkrtos_ldrv_stats_t *)0), ARKRTOS_LDRV_ERR_PARAM,
          "stats null rejected");

    ck(kzalloc(0u, GFP_KERNEL) == 0, "kzalloc(0) -> NULL");
    ck(kmalloc(0u, GFP_KERNEL) == 0, "kmalloc(0) -> NULL");

    p = (uint8 *)kzalloc(100u, GFP_KERNEL);
    ck(p != 0, "kzalloc(100) non-null");
    ck(p && p[0] == 0 && p[99] == 0, "kzalloc zeroes payload");

    /* 写脏、释放、再要同尺寸：必须拿回同一块且被重新清零。 */
    if (p) {
        memset(p, 0xAA, 100u);
    }
    kfree(p);
    q = (uint8 *)kzalloc(100u, GFP_KERNEL);
    CK_PTR_EQ(q, p, "reuse same block after free");
    ck(q && q[0] == 0 && q[99] == 0, "reused block re-zeroed");

    kfree(0);                        /* 空指针：不动任何状态 */
    kfree(q);
    kfree(q);                        /* 重复释放：只告警，不破坏账本 */
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok");
    CK_EQ(st.heap_used, 0, "heap_used back to 0 after free/double-free");

    /* 耗尽：全部块释放后必须回到 0（证明前后合并把碎片还回去了）。 */
    for (i = 0; i < 64; i++) {
        blocks[i] = kmalloc(97u, GFP_KERNEL);   /* 97 → 对齐到 104，制造碎片 */
        if (!blocks[i]) {
            break;
        }
    }
    ck(i > 0, "arena hands out blocks");
    ck(i < 64, "arena eventually exhausts");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok after exhaust");
    ck(st.heap_fail >= 1u, "heap_fail counted on exhaustion");
    used0 = st.heap_used;
    ck(used0 > 0u, "heap_used > 0 while blocks live");
    while (i-- > 0) {
        kfree(blocks[i]);
    }
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok after drain");
    CK_EQ(st.heap_used, 0, "all blocks coalesced back to one free block");

    /* 比 arena 还大的一次请求：直接拒，不尝试。 */
    ck(kzalloc((arkrtos_uptr_t)ARKRTOS_LDRV_HEAP_BYTES + 1u, GFP_KERNEL) == 0,
       "oversize alloc rejected");
}

/* ------------------------------------------------------------------
 * 二、设备树属性
 * ------------------------------------------------------------------ */
static const u32 s_multi_vals[3] = { 11u, 22u, 33u };

static const struct ldrv_property s_props[] = {
    ARK_LDRV_PROP_U32("reg", 0x0209C000u),
    ARK_LDRV_PROP_U32("ngpios", 32u),
    { "multi", 12u, s_multi_vals },
    { "flag", 0u, (const void *)0 },
    ARK_LDRV_PROP_END,
};

static const struct device_node s_np = {
    "gpio@209c000",
    "fsl,imx6ul-gpio",
    s_props,
    4u,
    0u,
};

static const struct device_node s_np_nameonly = {
    "gpio-name-only",
    "",
    s_props,
    4u,
    0u,
};

static void test_of(void)
{
    u32 v = 0u;

    CK_EQ(of_property_read_u32(&s_np, "reg", &v), 0, "read reg ok");
    CK_EQ(v, 0x0209C000u, "reg value");
    CK_EQ(of_property_read_u32(&s_np, "ngpios", &v), 0, "read ngpios ok");
    CK_EQ(v, 32u, "ngpios value");
    CK_EQ(of_property_read_u32(&s_np, "missing", &v), -EINVAL, "missing prop -> EINVAL");
    CK_EQ(of_property_read_u32((const struct device_node *)0, "reg", &v), -EINVAL,
          "null node -> EINVAL");
    CK_EQ(of_property_read_u32(&s_np, "reg", (u32 *)0), -EINVAL, "null out -> EINVAL");

    CK_EQ(of_property_read_u32_index(&s_np, "multi", 1u, &v), 0, "multi[1] ok");
    CK_EQ(v, 22u, "multi[1] value");
    CK_EQ(of_property_read_u32_index(&s_np, "multi", 2u, &v), 0, "multi[2] ok");
    CK_EQ(v, 33u, "multi[2] value");
    CK_EQ(of_property_read_u32_index(&s_np, "multi", 3u, &v), -EOVERFLOW,
          "multi[3] -> EOVERFLOW");

    ck(of_property_read_bool(&s_np, "flag") != 0, "bool prop present");
    ck(of_property_read_bool(&s_np, "nope") == 0, "bool prop absent");

    ck(strcmp(of_node_full_name(&s_np), "gpio@209c000") == 0, "of_node_full_name");
    ck(strcmp(of_node_full_name((const struct device_node *)0), "(null)") == 0,
       "of_node_full_name null");
}

static const struct of_device_id s_matches[] = {
    { { 0 }, "fsl,imx6ul-gpio", (const void *)0x1234 },
    { "gpio-name-only", (const char *)0, (const void *)0 },
    { { 0 }, (const char *)0, (const void *)0 },   /* sentinel */
};

static void test_of_match(void)
{
    const struct of_device_id *m;

    m = of_match_device(s_matches, &s_np);
    ck(m == &s_matches[0], "compatible match picks first entry");
    ck(m && m->data == (const void *)0x1234, "of_device_id.data carried back");

    m = of_match_device(s_matches, &s_np_nameonly);
    ck(m == &s_matches[1], "name fallback when compatible empty");

    m = of_match_device(s_matches, (const struct device_node *)0);
    ck(m == 0, "null node -> no match");

    m = of_match_device((const struct of_device_id *)0, &s_np);
    ck(m == 0, "null matches -> no match");

    {
        /* 相邻芯片的兼容串不能误匹配（整串精确比较：逗号不是列表分隔符）。 */
        static const struct device_node other = { "x", "fsl,imx6ull-gpio", s_props, 4u, 0u };
        m = of_match_device(s_matches, &other);
        ck(m == 0, "similar-but-different compatible -> NULL");
    }
    {
        static const struct device_node none = { "x", "", s_props, 4u, 0u };
        m = of_match_device(s_matches, &none);
        ck(m == 0, "empty compatible/name -> NULL");
    }
}

/* ------------------------------------------------------------------
 * 三、platform 总线
 * ------------------------------------------------------------------ */
static int g_probe_calls;
static int g_probe_rc;
static struct platform_device *g_probe_seen;

static int fake_probe(struct platform_device *pdev)
{
    g_probe_calls++;
    g_probe_seen = pdev;
    if (g_probe_rc != 0) {
        void *p = devm_kzalloc(&pdev->dev, 48u, GFP_KERNEL);
        (void)p;                    /* 先分配再失败：回卷必须收回 */
    }
    return g_probe_rc;
}

static const struct of_device_id fake_of_match[] = {
    { { 0 }, "fsl,imx6ul-gpio", (const void *)0 },
    { { 0 }, (const char *)0, (const void *)0 },
};

static struct platform_driver fake_driver = {
    fake_probe,
    (int (*)(struct platform_device *))0,
    "fake-drv",
    fake_of_match,
};

static void test_platform(void)
{
    static const struct resource res_a[] = {
        { 0x0209C000u, 0x0209CFFFu, "gpio", IORESOURCE_MEM },
        { 55u, 55u, "irq", IORESOURCE_IRQ },
    };
    static struct platform_device pdev_a;
    static struct platform_device pdev_nomatch;
    static struct platform_device pdev_dup;
    static struct platform_device pdev_fail;
    static struct platform_device pdev_pool[ARKRTOS_LDRV_MAX_DEV];
    arkrtos_ldrv_stats_t st;
    const struct resource *r;
    int i;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before platform tests");
    g_probe_calls = 0;
    g_probe_rc = 0;
    g_probe_seen = 0;

    /* --- 设备登记参数校验 --- */
    CK_EQ(platform_device_register((struct platform_device *)0), -EINVAL, "reg null dev");
    memset(&pdev_dup, 0, sizeof(pdev_dup));
    pdev_dup.name = 0;
    CK_EQ(platform_device_register(&pdev_dup), -EINVAL, "reg null name");

    /* --- 真设备 --- */
    memset(&pdev_a, 0, sizeof(pdev_a));
    pdev_a.name = "imx6ul-gpio.0";
    pdev_a.dev.init_name = "imx6ul-gpio.0";
    pdev_a.dev.of_node = &s_np;
    pdev_a.resource = res_a;
    pdev_a.num_resources = 2u;
    CK_EQ(platform_device_register(&pdev_a), 0, "reg device a");
    ck(strcmp(pdev_a.dev.init_name, "imx6ul-gpio.0") == 0, "board init_name preserved");
    CK_EQ(platform_device_register(&pdev_a), -EBUSY, "duplicate device -> EBUSY");
    CK_EQ(arkrtos_ldrv_device_count(), 1u, "device_count=1");

    /* --- 名字兜底：板级没给 init_name 时回填平台名 --- */
    memset(&pdev_nomatch, 0, sizeof(pdev_nomatch));
    pdev_nomatch.name = "no-driver-dev";
    CK_EQ(platform_device_register(&pdev_nomatch), 0, "reg device without driver");
    ck(pdev_nomatch.dev.init_name == pdev_nomatch.name, "init_name falls back to name");

    /* --- 驱动登记 --- */
    CK_EQ(platform_driver_register((struct platform_driver *)0), -EINVAL, "drv null");
    {
        static struct platform_driver no_probe_drv;
        memset(&no_probe_drv, 0, sizeof(no_probe_drv));
        no_probe_drv.name = "no-probe";
        CK_EQ(platform_driver_register(&no_probe_drv), -EINVAL, "drv without probe");
    }
    CK_EQ(platform_driver_register(&fake_driver), 0, "reg driver");
    CK_EQ(platform_driver_register(&fake_driver), -EBUSY, "dup driver -> EBUSY");

    /* --- 探测：匹配的探、不匹配的留着 --- */
    CK_EQ(arkrtos_ldrv_probe_all(), 0, "probe_all ok");
    CK_EQ(g_probe_calls, 1, "only matching device probed");
    ck(g_probe_seen == &pdev_a, "probe got the right pdev");
    CK_EQ(arkrtos_ldrv_probed_count(), 1u, "probed=1");
    CK_EQ(pdev_nomatch.probed, 0u, "unmatched device still unprobed");

    /* 再探一次：已探测的不重复写寄存器。 */
    CK_EQ(arkrtos_ldrv_probe_all(), 0, "probe_all idempotent");
    CK_EQ(g_probe_calls, 1, "no re-probe of probed device");

    /* --- 资源查询 --- */
    r = platform_get_resource(&pdev_a, IORESOURCE_MEM, 0u);
    ck(r == &res_a[0], "platform_get_resource MEM");
    r = platform_get_resource(&pdev_a, IORESOURCE_MEM, 1u);
    ck(r == 0, "second MEM resource absent");
    r = platform_get_resource((struct platform_device *)0, IORESOURCE_MEM, 0u);
    ck(r == 0, "null device -> no resource");
    CK_EQ(platform_get_irq(&pdev_a, 0u), 55, "platform_get_irq");
    CK_EQ(platform_get_irq(&pdev_a, 1u), -ENXIO, "missing irq -> ENXIO");

    {
        void *iomem = devm_platform_ioremap_resource(&pdev_a, 0u);
        CK_EQ((arkrtos_uptr_t)iomem, 0x0209C000u, "ioremap returns phys base");
        CK_EQ(arkrtos_ldrv_devres_used(&pdev_a.dev), 1u, "ioremap registered in devres");
        ck(devm_platform_ioremap_resource(&pdev_a, 3u) == (void __iomem *)(arkrtos_uptr_t)-ENODEV,
           "missing mem resource -> -ENODEV");
        CK_PTR_EQ(devm_ioremap_resource(&pdev_a.dev, (const struct resource *)0),
                  (arkrtos_uptr_t)-EINVAL, "ioremap null res");
        arkrtos_ldrv_devres_release_all(&pdev_a.dev);
        CK_EQ(arkrtos_ldrv_devres_used(&pdev_a.dev), 0u, "devres drained");
    }

    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok");
    CK_EQ(st.heap_used, 0, "heap_used back to 0 after devres drain");

    /* --- 探测失败：设备被记为失败，devres 回卷，heap 归零 --- */
    memset(&pdev_fail, 0, sizeof(pdev_fail));
    pdev_fail.name = "fail-dev";
    pdev_fail.dev.of_node = &s_np;
    CK_EQ(platform_device_register(&pdev_fail), 0, "reg failing device");
    g_probe_rc = -EIO;
    CK_EQ(arkrtos_ldrv_probe_all(), 0, "probe_all with failing probe");
    CK_EQ(pdev_fail.probed, 2u, "failed device marked probed=2");
    CK_EQ(arkrtos_ldrv_failed_count(), 1u, "failed_count=1");
    CK_EQ(arkrtos_ldrv_devres_used(&pdev_fail.dev), 0u, "failed probe devres unwound");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok after failure");
    CK_EQ(st.heap_used, 0, "heap_used=0 after failed probe unwind");
    g_probe_rc = 0;

    /* --- 注销：probed 计数跟着回落 --- */
    platform_device_unregister(&pdev_fail);
    CK_EQ(arkrtos_ldrv_failed_count(), 0u, "unregister failed device -> failed=0");
    platform_device_unregister(&pdev_a);
    CK_EQ(arkrtos_ldrv_probed_count(), 0u, "unregister probed device -> probed=0");
    platform_device_unregister(&pdev_nomatch);
    CK_EQ(arkrtos_ldrv_device_count(), 0u, "all devices unregistered");
    platform_device_unregister(&pdev_a);   /* 再注销一次：静默忽略 */

    /* --- 表满 --- */
    for (i = 0; i < ARKRTOS_LDRV_MAX_DEV; i++) {
        memset(&pdev_pool[i], 0, sizeof(pdev_pool[i]));
        pdev_pool[i].name = "pool";
        CK_EQ(platform_device_register(&pdev_pool[i]), 0, "fill device table");
    }
    {
        static struct platform_device overflow_dev;
        memset(&overflow_dev, 0, sizeof(overflow_dev));
        overflow_dev.name = "overflow";
        CK_EQ(platform_device_register(&overflow_dev), -ENOMEM, "device table full -> ENOMEM");
    }
    for (i = 0; i < ARKRTOS_LDRV_MAX_DEV; i++) {
        platform_device_unregister(&pdev_pool[i]);
    }
    platform_driver_unregister(&fake_driver);
    platform_driver_unregister(&fake_driver);   /* 未登记：静默 */

    /* --- 驱动表满 --- */
    {
        static struct platform_driver d[ARKRTOS_LDRV_MAX_DRV + 1];
        for (i = 0; i <= ARKRTOS_LDRV_MAX_DRV; i++) {
            memset(&d[i], 0, sizeof(d[i]));
            d[i].probe = fake_probe;
            d[i].name = "d";
            if (i < ARKRTOS_LDRV_MAX_DRV) {
                CK_EQ(platform_driver_register(&d[i]), 0, "fill driver table");
            } else {
                CK_EQ(platform_driver_register(&d[i]), -ENOMEM, "driver table full -> ENOMEM");
            }
        }
        for (i = 0; i < ARKRTOS_LDRV_MAX_DRV; i++) {
            platform_driver_unregister(&d[i]);
        }
    }
}

/* ------------------------------------------------------------------
 * 四、devres
 * ------------------------------------------------------------------ */
static void test_devres(void)
{
    static struct platform_device dev;
    void *ps[ARK_LDRV_DEVRES_MAX + 1];
    int i;
    int local;

    memset(&dev, 0, sizeof(dev));
    dev.name = "devres-test";

    ck(devm_kzalloc((struct device *)0, 16u, GFP_KERNEL) == 0, "devm null dev -> NULL");

    ps[0] = devm_kzalloc(&dev.dev, 16u, GFP_KERNEL);
    ck(ps[0] != 0, "devm alloc");
    CK_EQ(arkrtos_ldrv_devres_used(&dev.dev), 1u, "devres_used=1");

    /* 不在登记表里的指针：不属于 devm_，拒绝（也不能 free 别人的内存）。 */
    devm_kfree(&dev.dev, &local);
    CK_EQ(arkrtos_ldrv_devres_used(&dev.dev), 1u, "devm_kfree of foreign ptr ignored");

    devm_kfree(&dev.dev, ps[0]);
    CK_EQ(arkrtos_ldrv_devres_used(&dev.dev), 0u, "devm_kfree registered ptr");

    /* 表满：第 ARK_LDRV_DEVRES_MAX+1 次分配失败，且已分配的那块被退回。 */
    for (i = 0; i < ARK_LDRV_DEVRES_MAX + 1; i++) {
        ps[i] = devm_kzalloc(&dev.dev, 24u, GFP_KERNEL);
    }
    ck(ps[ARK_LDRV_DEVRES_MAX] == 0, "devres table full -> NULL");
    CK_EQ(arkrtos_ldrv_devres_used(&dev.dev), (u32)ARK_LDRV_DEVRES_MAX,
          "devres_used caps at table size");
    {
        arkrtos_ldrv_stats_t st;
        CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok");
        CK_EQ(st.heap_used, (u32)ARK_LDRV_DEVRES_MAX * 32u, "heap accounts devres blocks");
    }

    /* 回卷：逆序释放，账回到 0。 */
    arkrtos_ldrv_devres_release_all(&dev.dev);
    CK_EQ(arkrtos_ldrv_devres_used(&dev.dev), 0u, "release_all drains");
    {
        arkrtos_ldrv_stats_t st;
        CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok");
        CK_EQ(st.heap_used, 0, "heap_used=0 after release_all");
    }
    arkrtos_ldrv_devres_release_all((struct device *)0);   /* 空指针：静默 */
}

/* ------------------------------------------------------------------
 * 五、gpiolib
 * ------------------------------------------------------------------ */
struct fake_gpio {
    struct gpio_chip chip;      /* 必须是第一个成员：回调里靠它取回自身 */
    u32 dr[64];
    u32 gdir[64];
    int req_fail_at;
};

static int fg_request(struct gpio_chip *chip, unsigned off)
{
    struct fake_gpio *g = (struct fake_gpio *)chip;
    if (g->req_fail_at == (int)off) {
        return -EIO;
    }
    return 0;
}
static int fg_get_direction(struct gpio_chip *chip, unsigned off)
{
    struct fake_gpio *g = (struct fake_gpio *)chip;
    return g->gdir[off] ? 1 : 0;    /* 1=输入，0=输出 */
}
static int fg_direction_input(struct gpio_chip *chip, unsigned off)
{
    struct fake_gpio *g = (struct fake_gpio *)chip;
    g->gdir[off] = 1u;
    return 0;
}
static int fg_direction_output(struct gpio_chip *chip, unsigned off, int value)
{
    struct fake_gpio *g = (struct fake_gpio *)chip;
    g->gdir[off] = 0u;
    g->dr[off] = value ? 1u : 0u;
    return 0;
}
static int fg_get(struct gpio_chip *chip, unsigned off)
{
    struct fake_gpio *g = (struct fake_gpio *)chip;
    return g->dr[off] ? 1 : 0;
}
static void fg_set(struct gpio_chip *chip, unsigned off, int value)
{
    struct fake_gpio *g = (struct fake_gpio *)chip;
    g->dr[off] = value ? 1u : 0u;
}

static void fill_fake(struct fake_gpio *g, const char *label, int base, int ngpio)
{
    memset(g, 0, sizeof(*g));
    g->chip.label = label;
    g->chip.base = base;
    g->chip.ngpio = ngpio;
    g->chip.request = fg_request;
    g->chip.direction_input = fg_direction_input;
    g->chip.direction_output = fg_direction_output;
    g->chip.get = fg_get;
    g->chip.set = fg_set;
    g->chip.get_direction = fg_get_direction;
    g->req_fail_at = -1;
}

static void test_gpio(void)
{
    static struct fake_gpio g1;
    static struct fake_gpio g2;
    static struct fake_gpio gbad;
    static struct fake_gpio gnodir;
    arkrtos_ldrv_stats_t st;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before gpio tests");

    /* --- chip 参数校验 --- */
    CK_EQ(gpiochip_add_data((struct gpio_chip *)0, 0), -EINVAL, "chip null");
    fill_fake(&gbad, 0, -1, 8);
    CK_EQ(gpiochip_add_data(&gbad.chip, 0), -EINVAL, "chip without label");
    fill_fake(&gbad, "bad", -1, 0);
    CK_EQ(gpiochip_add_data(&gbad.chip, 0), -EINVAL, "chip ngpio 0");
    fill_fake(&gbad, "bad", -1, ARKRTOS_LDRV_MAX_GPIO + 1);
    CK_EQ(gpiochip_add_data(&gbad.chip, 0), -EINVAL, "chip ngpio too large");
    fill_fake(&gbad, "bad", -1, 8);
    gbad.chip.get = 0;
    CK_EQ(gpiochip_add_data(&gbad.chip, 0), -EINVAL, "chip without get");

    /* --- base 自动分配：0 然后 32 --- */
    fill_fake(&g1, "gpio-a", -1, 32);
    CK_EQ(gpiochip_add_data(&g1.chip, 0), 0, "add chip a");
    CK_EQ(g1.chip.base, 0, "auto base 0");
    CK_EQ(gpiochip_get_base(&g1.chip), 0, "gpiochip_get_base");
    CK_EQ(gpiochip_add_data(&g1.chip, 0), -EBUSY, "duplicate chip -> EBUSY");

    fill_fake(&g2, "gpio-b", -1, 16);
    CK_EQ(gpiochip_add_data(&g2.chip, 0), 0, "add chip b");
    CK_EQ(g2.chip.base, 32, "auto base 32 (contiguous after chip a)");

    /* 显式 base 与已有区间重叠：拒。 */
    fill_fake(&gbad, "overlap", 10, 8);
    CK_EQ(gpiochip_add_data(&gbad.chip, 0), -EBUSY, "explicit base overlaps -> EBUSY");
    fill_fake(&gbad, "tail-over", ARKRTOS_LDRV_MAX_GPIO - 4, 8);
    CK_EQ(gpiochip_add_data(&gbad.chip, 0), -ENOSPC, "chip past max gpio -> ENOSPC");

    /* --- 编号边界 --- */
    CK_EQ(gpio_is_valid(0), 1, "gpio 0 valid");
    CK_EQ(gpio_is_valid(31), 1, "gpio 31 valid");
    CK_EQ(gpio_is_valid(32), 1, "gpio 32 valid (chip b)");
    CK_EQ(gpio_is_valid(47), 1, "gpio 47 valid (chip b last)");
    CK_EQ(gpio_is_valid(48), 0, "gpio 48 invalid");
    CK_EQ(gpio_is_valid(-1), 0, "gpio -1 invalid");

    /* --- 请求/释放 --- */
    CK_EQ(gpio_request(5u, "demo"), 0, "gpio_request 5");
    CK_EQ(gpio_request(5u, "demo"), -EBUSY, "duplicate request -> EBUSY");
    CK_EQ(gpio_request(999u, "demo"), -EINVAL, "request out of range -> EINVAL");
    g1.req_fail_at = 6;
    CK_EQ(gpio_request(6u, "demo"), -EIO, "controller request rejected -> EIO");
    CK_EQ(gpio_is_valid(6), 1, "rejected request leaves gpio unrequested");
    g1.req_fail_at = -1;

    /* --- 未请求就操作：拒绝 --- */
    CK_EQ(gpio_direction_output(7u, 1), -EPERM, "direction_output without request -> EPERM");
    CK_EQ(gpio_direction_input(7u), -EPERM, "direction_input without request -> EPERM");
    CK_EQ(gpio_get_value(7u), -EPERM, "get without request -> EPERM");
    CK_EQ(gpio_get_direction(7u), -EPERM, "get_direction without request -> EPERM");
    gpio_set_value(7u, 1);          /* void：未请求时静默不动 */
    CK_EQ(g1.dr[7], 0u, "set without request leaves level untouched");

    /* --- 方向与电平 --- */
    CK_EQ(gpio_direction_output(5u, 1), 0, "direction_output 5=1");
    CK_EQ(gpio_get_value(5u), 1, "get 5 after set 1");
    CK_EQ(gpio_get_direction(5u), 0, "get_direction=0 (output)");
    gpio_set_value(5u, 0);
    CK_EQ(gpio_get_value(5u), 0, "get 5 after set 0");
    CK_EQ(gpio_direction_input(5u), 0, "direction_input 5");
    CK_EQ(gpio_get_direction(5u), 1, "get_direction=1 (input)");
    CK_EQ(gpio_get_value_cansleep(5u), g1.dr[5], "cansleep get matches");
    gpio_set_value_cansleep(5u, 1);
    CK_EQ(g1.dr[5], 1u, "cansleep set reached controller");

    /* --- 无 get_direction / to_irq 回调 --- */
    g2.chip.get_direction = 0;      /* chip b 只提供最少的四个回调 */
    CK_EQ(gpio_request(32u, "b0"), 0, "request gpio 32 (chip b)");
    CK_EQ(gpio_get_direction(32u), -ENOSYS, "no get_direction -> ENOSYS");
    CK_EQ(gpio_to_irq(32u), -ENOSYS, "no to_irq -> ENOSYS");
    CK_EQ(gpio_to_irq(999u), -EINVAL, "to_irq bad gpio -> EINVAL");
    CK_EQ(gpio_export(5u, 1), -ENOSYS, "gpio_export unsupported -> ENOSYS");

    /* --- 释放与再请求 --- */
    gpio_free(32u);
    CK_EQ(gpio_request(32u, "b0"), 0, "re-request after free");
    gpio_free(32u);
    gpio_free(40u);                 /* 未请求就释放：不动账本 */
    gpio_free(999u);                /* 越界释放：静默 */

    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok");
    CK_EQ(st.chips, 2u, "chips=2");
    CK_EQ(st.gpios, 48u, "gpios=48");
    CK_EQ(st.requests, 1u, "requests=1 (only gpio 5)");

    /* --- chip 注销：已请求的线一并清账 --- */
    gpiochip_remove(&g1.chip);
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok after chip remove");
    CK_EQ(st.chips, 1u, "chips=1 after remove");
    CK_EQ(st.requests, 0u, "requests cleared with chip");
    CK_EQ(gpio_is_valid(5), 0, "gpio 5 invalid after chip removed");
    gpiochip_remove(&g1.chip);      /* 再删一次：静默 */

    /* --- 无 get_direction 的 chip 也能加 --- */
    fill_fake(&gnodir, "nodir", -1, 8);
    gnodir.chip.get_direction = 0;
    gnodir.chip.to_irq = 0;
    CK_EQ(gpiochip_add_data(&gnodir.chip, 0), 0, "add chip without get_direction");
    CK_EQ(gnodir.chip.base, 0, "base 0 freed by chip a removal");

    gpiochip_remove(&gnodir.chip);
    gpiochip_remove(&g2.chip);
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok end");
    CK_EQ(st.chips, 0u, "all chips removed");
}

/* ------------------------------------------------------------------
 * 六点五、gpiod 描述符层
 * ------------------------------------------------------------------ */
struct fake_gpiod_bus {
    struct device dev;
};

static int fg_to_irq(struct gpio_chip *chip, unsigned off)
{
    (void)chip;
    return 60 + (int)off;
}

static const u32 s_prop_gpios[2]   = { 5u, GPIO_ACTIVE_HIGH };
static const u32 s_prop_resets[4]  = { 6u, GPIO_ACTIVE_LOW, 7u, GPIO_ACTIVE_HIGH };
static const u32 s_prop_badnum[2]  = { 999u, GPIO_ACTIVE_HIGH };
static const u32 s_prop_half[1]    = { 5u };
static const u32 s_prop_pool[16]   = {
    8u, 0u, 9u, 0u, 10u, 0u, 11u, 0u,
    12u, 0u, 13u, 0u, 14u, 0u, 15u, 0u
};

static const struct ldrv_property s_gpiod_props[] = {
    { "gpios",        8u,  s_prop_gpios },
    { "reset-gpios", 16u,  s_prop_resets },
    { "oob-gpios",    8u,  s_prop_badnum },
    { "short-gpios",  4u,  s_prop_half },
    { "pool-gpios",  64u,  s_prop_pool },
    ARK_LDRV_PROP_END
};

static const struct device_node s_gpiod_np = {
    "gpiod-test", "ark,gpiod-test", s_gpiod_props, 5u, 1u
};

static void test_gpiod(void)
{
    static struct fake_gpio ga;
    static struct fake_gpio gb;
    static struct device dev;
    static struct device bare;
    struct gpio_desc *d;
    struct gpio_desc *pool[8];   /* 与实现里的 LDRV_GPIOD_MAX 一致 */
    arkrtos_ldrv_stats_t st;
    int i;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before gpiod tests");
    fill_fake(&ga, "gpiod-a", 0, 32);
    ga.chip.to_irq = fg_to_irq;
    CK_EQ(gpiochip_add_data(&ga.chip, 0), 0, "gpiod: add chip a");
    fill_fake(&gb, "gpiod-b", -1, 16);
    CK_EQ(gpiochip_add_data(&gb.chip, 0), 0, "gpiod: add chip b");

    memset(&dev, 0, sizeof(dev));
    dev.init_name = "gpiod-dev";
    dev.of_node = &s_gpiod_np;
    memset(&bare, 0, sizeof(bare));
    bare.init_name = "gpiod-no-node";

    /* --- 没有固件节点：不猜第 0 根 --- */
    CK_EQ((long)PTR_ERR(gpiod_get(&bare, (const char *)0, GPIOD_ASIS)), -ENOENT,
          "no of_node -> -ENOENT");
    CK_EQ((long)PTR_ERR(gpiod_get((struct device *)0, (const char *)0, GPIOD_ASIS)),
          -EINVAL, "null dev -> -EINVAL");

    /* --- 基础解析：gpios = <5 ACTIVE_HIGH> --- */
    d = gpiod_get(&dev, (const char *)0, GPIOD_ASIS);
    ck(!IS_ERR(d), "gpiod_get(gpios) ok");
    CK_EQ(gpiod_is_active_low(d), 0, "gpios cell 0 is active high");
    CK_EQ(gpiod_cansleep(d), 0, "chip callbacks never sleep");
    CK_EQ(gpiod_to_irq(d), 65, "gpiod_to_irq -> 60+offset");
    CK_EQ(gpiod_get_value(d), 0, "logical level 0");
    CK_EQ(gpiod_direction_output(d, 1), 0, "direction_output via desc");
    CK_EQ(ga.dr[5], 1u, "controller got raw 1");
    gpiod_set_value(d, 0);
    CK_EQ(ga.dr[5], 0u, "set_value reached controller");
    gpiod_set_raw_value(d, 1);
    CK_EQ(ga.dr[5], 1u, "set_raw_value bypasses polarity");
    CK_EQ(gpiod_get_raw_value(d), 1, "get_raw_value");
    gpiod_set_value_cansleep(d, 1);
    CK_EQ(gpiod_get_value_cansleep(d), 1, "cansleep logical read-back");
    CK_EQ(gpiod_get_raw_value_cansleep(d), 1, "cansleep raw read-back");
    CK_EQ(gpiod_get_value(d), 1, "logical read-back");

    /* 同一根脚不能同时被两条路拿着 */
    CK_EQ(gpio_request(5u, "legacy"), -EBUSY, "legacy request sees gpiod owner");
    CK_EQ((long)PTR_ERR(gpiod_get(&dev, (const char *)0, GPIOD_ASIS)), -EBUSY,
          "second gpiod_get on same line -> -EBUSY");

    gpiod_put(d);
    CK_EQ(gpiod_get_value(d), -EBADF, "released desc -> -EBADF");
    CK_EQ(gpiod_is_active_low(d), -EBADF, "released desc polarity -> -EBADF");
    gpiod_put(d);                       /* 二次释放：静默 */
    gpiod_put((struct gpio_desc *)0);
    gpiod_set_value((struct gpio_desc *)0, 1);   /* 空指针：静默 */

    /* --- active-low：逻辑与原始相反 --- */
    d = gpiod_get(&dev, "reset", GPIOD_IN);
    ck(!IS_ERR(d), "gpiod_get(reset-gpios) ok");
    CK_EQ(gpiod_is_active_low(d), 1, "reset-gpios cell 1 is active low");
    CK_EQ(gpiod_direction_input(d), 0, "direction_input via desc");
    CK_EQ(ga.gdir[6], 1u, "controller switched to input");
    ga.dr[6] = 1u;
    CK_EQ(gpiod_get_raw_value(d), 1, "raw 1");
    CK_EQ(gpiod_get_value(d), 0, "active-low logical 0");
    gpiod_set_value(d, 1);
    CK_EQ(ga.dr[6], 0u, "active-low logical 1 drives raw 0");
    CK_EQ(gpiod_direction_output(d, 1), 0, "active-low initial value inverted");
    CK_EQ(ga.dr[6], 0u, "initial logical 1 -> raw 0");
    gpiod_put(d);

    /* --- 索引与计数 --- */
    d = gpiod_get_index(&dev, "reset", 1u, GPIOD_OUT_HIGH);
    ck(!IS_ERR(d), "reset-gpios[1] ok");
    CK_EQ(ga.dr[7], 1u, "GPIOD_OUT_HIGH drives 1");
    CK_EQ(gpiod_is_active_low(d), 0, "reset-gpios[1] active high");
    gpiod_put(d);
    CK_EQ((long)PTR_ERR(gpiod_get_index(&dev, "reset", 2u, GPIOD_ASIS)), -ENOENT,
          "index past the cells -> -ENOENT");
    CK_EQ(gpiod_count(&dev, "reset"), 2, "gpiod_count(reset)=2");
    CK_EQ(gpiod_count(&dev, (const char *)0), 1, "gpiod_count(gpios)=1");
    CK_EQ(gpiod_count(&dev, "absent"), -ENOENT, "gpiod_count(absent) -> -ENOENT");
    CK_EQ(gpiod_count(&bare, (const char *)0), -ENOENT, "gpiod_count without node -> -ENOENT");

    /* --- optional 只折叠"不存在" --- */
    ck(gpiod_get_optional(&dev, "absent", GPIOD_ASIS) == (struct gpio_desc *)0,
       "optional absent -> NULL");
    CK_EQ((long)PTR_ERR(gpiod_get(&dev, "absent", GPIOD_ASIS)), -ENOENT,
          "non-optional absent -> -ENOENT");
    CK_EQ((long)PTR_ERR(gpiod_get(&dev, "oob", GPIOD_ASIS)), -ENODEV,
          "spec points at unregistered line -> -ENODEV");
    CK_EQ((long)PTR_ERR(gpiod_get(&dev, "short", GPIOD_ASIS)), -ENOENT,
          "half a descriptor (no flags cell) -> -ENOENT");
    CK_EQ((long)PTR_ERR(gpiod_get(&dev, "context-name-that-is-way-too-long", GPIOD_ASIS)),
          -EINVAL, "con_id too long for the 32-byte property name -> -EINVAL");
    CK_EQ((long)PTR_ERR(gpiod_get(&dev, (const char *)0, (enum gpiod_flags)99)),
          -EINVAL, "unknown flags -> -EINVAL and request unwound");
    CK_EQ(gpio_is_valid(5), 1, "unwound request leaves line free");
    CK_EQ(gpio_request(5u, "probe"), 0, "line really free after unwind");
    gpio_free(5u);

    /* --- 开漏：没有硬件语义，等价于普通输出（明确不假装） --- */
    d = gpiod_get(&dev, (const char *)0, GPIOD_OUT_LOW_OPEN_DRAIN);
    ck(!IS_ERR(d), "OUT_LOW_OPEN_DRAIN accepted");
    CK_EQ(ga.dr[5], 0u, "OUT_LOW_OPEN_DRAIN drives 0 like OUT_LOW");
    gpiod_put(d);

    /* --- devm：卸载时自动放线 --- */
    d = devm_gpiod_get(&dev, (const char *)0, GPIOD_OUT_HIGH);
    ck(!IS_ERR(d), "devm_gpiod_get ok");
    CK_EQ(dev.res_gpiod_used, 1u, "devres recorded the gpiod");
    CK_EQ(ga.dr[5], 1u, "devm OUT_HIGH drove 1");
    arkrtos_ldrv_devres_release_gpiod(&dev);
    CK_EQ(dev.res_gpiod_used, 0u, "devres gpiod slot released");
    CK_EQ(gpio_is_valid(5), 1, "devm put left the line addressable");
    CK_EQ(gpio_request(5u, "after-devm"), 0, "devm released the request");
    gpio_free(5u);

    d = devm_gpiod_get(&dev, (const char *)0, GPIOD_ASIS);
    ck(!IS_ERR(d), "devm get again");
    devm_gpiod_put(&dev, d);
    CK_EQ(dev.res_gpiod_used, 0u, "devm_gpiod_put drops the registration");

    /* --- 描述符池耗尽 --- */
    for (i = 0; i < 8; i++) {
        pool[i] = gpiod_get_index(&dev, "pool", (unsigned int)i, GPIOD_ASIS);
        ck(!IS_ERR(pool[i]), "pool alloc");
    }
    CK_EQ((long)PTR_ERR(gpiod_get_index(&dev, "pool", 0u, GPIOD_ASIS)), -ENOMEM,
          "descriptor pool exhausted -> -ENOMEM (8 slots, same line already held)");
    for (i = 7; i >= 0; i--) {
        gpiod_put(pool[i]);
    }

    CK_EQ(arkrtos_ldrv_stats(&st), 0, "gpiod stats ok");
    CK_EQ(st.requests, 0u, "no dangling requests after gpiod teardown");
    CK_EQ(st.chips, 2u, "two chips still registered");

    gpiochip_remove(&ga.chip);
    gpiochip_remove(&gb.chip);
}

/* ------------------------------------------------------------------
 * 六点五二、regmap（MMIO 寄存器映射）
 * ------------------------------------------------------------------ */
static u32 s_rm_buf[128];   /* 512 B：够 flag mask 0x80/0x40 落在界内 */

static bool rm_readable(struct device *dev, unsigned int reg)
{
    (void)dev;
    return reg == 0x04u;
}

static bool rm_writeable(struct device *dev, unsigned int reg)
{
    (void)dev;
    return reg == 0x08u;
}

static void test_regmap(void)
{
    static struct device dev;
    static struct device full;
    struct regmap_config cfg;
    struct regmap *m;
    unsigned int v;
    u32 bulk[4];
    u8  bbulk[4];
    int i;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before regmap tests");
    for (i = 0; i < 128; i++) {
        s_rm_buf[i] = 0u;
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.name = "rm32";
    cfg.reg_bits = 32;
    cfg.val_bits = 32;
    cfg.max_register = 0x1Cu;

    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: init 32-bit mmio");
    CK_EQ(regmap_write(m, 0x00u, 0x12345678u), 0, "regmap: write 32-bit");
    CK_EQ(regmap_read(m, 0x00u, &v), 0, "regmap: read 32-bit");
    CK_EQ(v, 0x12345678u, "regmap: read back value");
    CK_EQ(s_rm_buf[0], 0x12345678u, "regmap: write really hit MMIO");

    CK_EQ(regmap_update_bits(m, 0x00u, 0xFF000000u, 0xA5000000u), 0,
          "regmap: update_bits masked");
    CK_EQ(regmap_read(m, 0x00u, &v), 0, "regmap: read after update");
    CK_EQ(v, 0xA5345678u, "regmap: update keeps unmasked bits");
    CK_EQ(regmap_update_bits(m, 0x00u, 0xFF000000u, 0xA5000000u), 0,
          "regmap: update_bits no-op value");
    CK_EQ(regmap_read(m, 0x00u, &v), 0, "regmap: read after no-op update");
    CK_EQ(v, 0xA5345678u, "regmap: no-op update changes nothing");

    CK_EQ(regmap_read(m, 0x20u, &v), -EIO, "regmap: reg > max_register -> -EIO");
    CK_EQ(regmap_write(m, 0x24u, 1u), -EIO, "regmap: write oob -> -EIO");
    CK_EQ(regmap_read(m, 0x00u, (unsigned int *)0), -EINVAL,
          "regmap: null value pointer -> -EINVAL");
    CK_EQ(regmap_read((struct regmap *)0, 0x00u, &v), -EINVAL,
          "regmap: null map read -> -EINVAL");
    CK_EQ(regmap_write((struct regmap *)0, 0x00u, 1u), -EINVAL,
          "regmap: null map write -> -EINVAL");
    CK_EQ(regmap_update_bits((struct regmap *)0, 0x00u, 1u, 1u), -EINVAL,
          "regmap: null map update -> -EINVAL");
    regmap_exit((struct regmap *)0);   /* 允许空指针 */

    /* 配置校验：reg_bits 只支持 32、val_bits 只支持 8/16/32 */
    cfg.reg_bits = 16;
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck(IS_ERR(m), "regmap: reg_bits 16 refused");
    CK_EQ(PTR_ERR(m), -EINVAL, "regmap: reg_bits 16 -> -EINVAL");
    cfg.reg_bits = 32;
    cfg.val_bits = 24;
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck(IS_ERR(m), "regmap: val_bits 24 refused");
    CK_EQ(PTR_ERR(m), -EINVAL, "regmap: val_bits 24 -> -EINVAL");
    cfg.val_bits = 32;
    m = regmap_init_mmio((struct device *)0, (void __iomem *)0, &cfg);
    CK_EQ(PTR_ERR(m), -EINVAL, "regmap: null base -> -EINVAL");
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf,
                         (const struct regmap_config *)0);
    CK_EQ(PTR_ERR(m), -EINVAL, "regmap: null config -> -EINVAL");

    /* R/W 标志位按 Linux MMIO 语义或进寄存器地址 */
    memset(&cfg, 0, sizeof(cfg));
    cfg.reg_bits = 32;
    cfg.val_bits = 32;
    cfg.max_register = 0xFFu;
    cfg.read_flag_mask = 0x80u;
    cfg.write_flag_mask = 0x40u;
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: init with flag masks");
    CK_EQ(regmap_write(m, 0x04u, 0xCAFEBABEu), 0, "regmap: masked write");
    CK_EQ(s_rm_buf[(0x40u | 0x04u) / 4u], 0xCAFEBABEu,
          "regmap: write_flag_mask OR'd into address");
    s_rm_buf[(0x80u | 0x04u) / 4u] = 0x5A5A5A5Au;
    CK_EQ(regmap_read(m, 0x04u, &v), 0, "regmap: masked read");
    CK_EQ(v, 0x5A5A5A5Au, "regmap: read_flag_mask OR'd into address");
    regmap_exit(m);

    /* readable_reg / writeable_reg 回调 */
    memset(&cfg, 0, sizeof(cfg));
    cfg.reg_bits = 32;
    cfg.val_bits = 32;
    cfg.max_register = 0x1Cu;
    cfg.readable_reg = rm_readable;
    cfg.writeable_reg = rm_writeable;
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: init with access filters");
    CK_EQ(regmap_read(m, 0x00u, &v), -EIO, "regmap: unreadable reg -> -EIO");
    CK_EQ(regmap_read(m, 0x04u, &v), 0, "regmap: readable reg ok");
    CK_EQ(regmap_write(m, 0x04u, 1u), -EIO, "regmap: unwriteable reg -> -EIO");
    CK_EQ(regmap_write(m, 0x08u, 0x55u), 0, "regmap: writeable reg ok");
    regmap_exit(m);

    /* reg_stride：寄存器号 × 步长 = 字节偏移 */
    memset(&cfg, 0, sizeof(cfg));
    cfg.reg_bits = 32;
    cfg.val_bits = 32;
    cfg.reg_stride = 4u;
    cfg.max_register = 8u;
    for (i = 0; i < 128; i++) {
        s_rm_buf[i] = 0u;
    }
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: init stride 4");
    CK_EQ(regmap_write(m, 2u, 0x0BADF00Du), 0, "regmap: stride write");
    CK_EQ(s_rm_buf[2], 0x0BADF00Du, "regmap: stride 2 -> offset 8");
    CK_EQ(regmap_read(m, 2u, &v), 0, "regmap: stride read");
    CK_EQ(v, 0x0BADF00Du, "regmap: stride read back");
    CK_EQ(regmap_read(m, 9u, &v), -EIO, "regmap: stride max_register still applies");
    regmap_exit(m);

    /* 8 / 16 位值宽：分别落在 readb/readw */
    memset(&cfg, 0, sizeof(cfg));
    cfg.reg_bits = 32;
    cfg.val_bits = 16;
    cfg.max_register = 0x10u;
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: init 16-bit values");
    CK_EQ(regmap_write(m, 3u, 0xABCDu), 0, "regmap: write 16-bit");
    CK_EQ(regmap_read(m, 3u, &v), 0, "regmap: read 16-bit");
    CK_EQ(v, 0xABCDu, "regmap: 16-bit value round-trip");
    regmap_exit(m);

    cfg.val_bits = 8;
    cfg.max_register = 0x10u;
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: init 8-bit values");
    CK_EQ(regmap_write(m, 5u, 0x7Eu), 0, "regmap: write 8-bit");
    CK_EQ(regmap_read(m, 5u, &v), 0, "regmap: read 8-bit");
    CK_EQ(v, 0x7Eu, "regmap: 8-bit value round-trip");
    CK_EQ(regmap_write(m, 5u, 0x17Fu), 0, "regmap: 8-bit write truncates");
    CK_EQ(regmap_read(m, 5u, &v), 0, "regmap: read after truncating write");
    CK_EQ(v, 0x7Fu, "regmap: 8-bit keeps low byte");

    /* 批量：按 val_bits 紧排 */
    bbulk[0] = 1u; bbulk[1] = 2u; bbulk[2] = 3u; bbulk[3] = 4u;
    CK_EQ(regmap_bulk_write(m, 8u, bbulk, 4u), 0, "regmap: bulk_write 8-bit");
    memset(bbulk, 0, sizeof(bbulk));
    CK_EQ(regmap_bulk_read(m, 8u, bbulk, 4u), 0, "regmap: bulk_read 8-bit");
    CK_EQ(bbulk[0], 1u, "regmap: bulk 8-bit [0]");
    CK_EQ(bbulk[3], 4u, "regmap: bulk 8-bit [3]");
    CK_EQ(regmap_bulk_write(m, 0x11u, bbulk, 1u), -EIO,
          "regmap: bulk_write past max_register -> -EIO");
    CK_EQ(regmap_bulk_read(m, 0u, (void *)0, 1u), -EINVAL,
          "regmap: bulk_read null buffer -> -EINVAL");
    CK_EQ(regmap_bulk_read(m, 0u, (void *)0, 0u), 0,
          "regmap: bulk_read zero count ok");
    CK_EQ(regmap_bulk_write(m, 0u, "x", 0u), 0, "regmap: bulk_write zero count ok");
    regmap_exit(m);

    /* 32 位批量：val_bits=32 时寄存器号仍逐个 +1，靠 reg_stride=4 落到
     * 相邻 4 字节；这是 Linux regmap 的同一口径（stride 决定相邻寄存器间距）。 */
    memset(&cfg, 0, sizeof(cfg));
    cfg.reg_bits = 32;
    cfg.val_bits = 32;
    cfg.reg_stride = 4u;
    cfg.max_register = 8u;
    for (i = 0; i < 128; i++) {
        s_rm_buf[i] = 0u;
    }
    m = regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: init for 32-bit bulk");
    bulk[0] = 11u; bulk[1] = 22u; bulk[2] = 33u;
    CK_EQ(regmap_bulk_write(m, 4u, bulk, 3u), 0, "regmap: bulk_write 32-bit");
    CK_EQ(s_rm_buf[4], 11u, "regmap: bulk 32-bit [0] hit offset 16");
    CK_EQ(s_rm_buf[6], 33u, "regmap: bulk 32-bit [2] hit offset 24");
    bulk[0] = bulk[1] = bulk[2] = bulk[3] = 0u;
    CK_EQ(regmap_bulk_read(m, 4u, bulk, 3u), 0, "regmap: bulk_read 32-bit");
    CK_EQ(bulk[0], 11u, "regmap: bulk 32-bit [0]");
    CK_EQ(bulk[1], 22u, "regmap: bulk 32-bit [1]");
    CK_EQ(bulk[2], 33u, "regmap: bulk 32-bit [2]");
    CK_EQ(regmap_bulk_write(m, 8u, bulk, 2u), -EIO,
          "regmap: bulk_write past max_register -> -EIO");
    regmap_exit(m);

    /* devm：走 res[]，卸载即 kfree(map) */
    memset(&dev, 0, sizeof(dev));
    memset(&cfg, 0, sizeof(cfg));
    cfg.reg_bits = 32;
    cfg.val_bits = 32;
    cfg.max_register = 0x1Cu;
    m = devm_regmap_init_mmio(&dev, (void __iomem *)(void *)s_rm_buf, &cfg);
    ck((m != (struct regmap *)0) && !IS_ERR(m), "regmap: devm init");
    CK_EQ(arkrtos_ldrv_devres_used(&dev), 1u, "regmap: devm registered in devres");
    CK_EQ(regmap_write(m, 0x04u, 0x42u), 0, "regmap: devm write works");
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(arkrtos_ldrv_devres_used(&dev), 0u, "regmap: devres release drops map");

    m = devm_regmap_init_mmio((struct device *)0, (void __iomem *)(void *)s_rm_buf, &cfg);
    CK_EQ(PTR_ERR(m), -EINVAL, "regmap: devm null dev -> -EINVAL");

    memset(&full, 0, sizeof(full));
    full.res_used = ARK_LDRV_DEVRES_MAX;   /* 表满 */
    m = devm_regmap_init_mmio(&full, (void __iomem *)(void *)s_rm_buf, &cfg);
    CK_EQ(PTR_ERR(m), -ENOMEM, "regmap: devm devres full -> -ENOMEM");
    full.res_used = 0u;
}


/* ------------------------------------------------------------------
 * 六点五三、pinctrl：状态名来自 pinctrl-names，apply 交给板级回调
 * ------------------------------------------------------------------ */
static const char s_pnc_names[] = "default\0sleep";   /* 14 字节，含末尾 NUL */
static const char s_pnc_noname[1] = { 0 };            /* 空 blob */
static const char s_pnc_nonul[] = { 'a', 'b', 'c' };  /* 末尾缺 NUL */
static const char s_pnc_toomany[] = "a\0b\0c\0d\0e";  /* 5 项 > 4 */

static const struct ldrv_property s_pnc_props_good[] = {
    { "pinctrl-names", (u32)sizeof(s_pnc_names), s_pnc_names },
    { 0, 0u, 0 }
};
static const struct device_node s_pnc_np_good = {
    "pnc-demo", "ark,pnc-demo", s_pnc_props_good, 1u, 0u
};
static const struct ldrv_property s_pnc_props_empty[] = {
    { "pinctrl-names", 1u, s_pnc_noname },
    { 0, 0u, 0 }
};
static const struct device_node s_pnc_np_empty = {
    "pnc-empty", "ark,pnc-empty", s_pnc_props_empty, 1u, 0u
};
static const struct ldrv_property s_pnc_props_nonul[] = {
    { "pinctrl-names", (u32)sizeof(s_pnc_nonul), s_pnc_nonul },
    { 0, 0u, 0 }
};
static const struct device_node s_pnc_np_nonul = {
    "pnc-nonul", "ark,pnc-nonul", s_pnc_props_nonul, 1u, 0u
};
static const struct ldrv_property s_pnc_props_toomany[] = {
    { "pinctrl-names", (u32)sizeof(s_pnc_toomany), s_pnc_toomany },
    { 0, 0u, 0 }
};
static const struct device_node s_pnc_np_toomany = {
    "pnc-many", "ark,pnc-many", s_pnc_props_toomany, 1u, 0u
};
static const struct ldrv_property s_pnc_props_empty_table[] = {
    { 0, 0u, 0 }
};
static const struct device_node s_pnc_np_notable = {
    "pnc-bare", "ark,pnc-bare", s_pnc_props_empty_table, 0u, 0u
};

static u32 s_pnc_calls;
static char s_pnc_last[16];

static int pnc_apply(struct device *dev, const char *state)
{
    size_t n = strlen(state);

    (void)dev;
    s_pnc_calls++;
    if (n >= sizeof(s_pnc_last)) {
        n = sizeof(s_pnc_last) - 1u;
    }
    memcpy(s_pnc_last, state, n);
    s_pnc_last[n] = '\0';
    return 0;
}

static void test_pinctrl(void)
{
    static struct device dev;
    static struct device full;
    static struct device other;
    struct pinctrl *p;
    struct pinctrl *q;
    struct pinctrl_state *st_def;
    struct pinctrl_state *st_slp;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before pinctrl tests");
    arkrtos_ldrv_pinctrl_set_apply((arkrtos_ldrv_pinctrl_apply_fn)0);

    memset(&dev, 0, sizeof(dev));
    p = pinctrl_get(&dev);
    CK_EQ(PTR_ERR(p), -ENOENT, "pinctrl: no of_node -> -ENOENT");
    p = pinctrl_get((struct device *)0);
    CK_EQ(PTR_ERR(p), -EINVAL, "pinctrl: null dev -> -EINVAL");

    dev.of_node = &s_pnc_np_notable;
    p = pinctrl_get(&dev);
    CK_EQ(PTR_ERR(p), -ENOENT, "pinctrl: no pinctrl-names -> -ENOENT");

    dev.of_node = &s_pnc_np_empty;
    p = pinctrl_get(&dev);
    CK_EQ(PTR_ERR(p), -EINVAL, "pinctrl: empty name blob -> -EINVAL");

    dev.of_node = &s_pnc_np_nonul;
    p = pinctrl_get(&dev);
    CK_EQ(PTR_ERR(p), -EINVAL, "pinctrl: missing trailing NUL -> -EINVAL");

    dev.of_node = &s_pnc_np_toomany;
    p = pinctrl_get(&dev);
    CK_EQ(PTR_ERR(p), -E2BIG, "pinctrl: more than 4 states -> -E2BIG");

    dev.of_node = &s_pnc_np_good;
    p = pinctrl_get(&dev);
    ck((p != (struct pinctrl *)0) && !IS_ERR(p), "pinctrl: get with names");
    st_def = pinctrl_lookup_state(p, "default");
    st_slp = pinctrl_lookup_state(p, "sleep");
    ck(!IS_ERR(st_def) && !IS_ERR(st_slp), "pinctrl: lookup default/sleep");
    CK_EQ(PTR_ERR(pinctrl_lookup_state(p, "nope")), -ENODEV,
          "pinctrl: unknown state -> -ENODEV");
    CK_EQ(PTR_ERR(pinctrl_lookup_state(p, (const char *)0)), -EINVAL,
          "pinctrl: null state name -> -EINVAL");
    CK_EQ(PTR_ERR(pinctrl_lookup_state((struct pinctrl *)0, "default")), -EINVAL,
          "pinctrl: null handle -> -EINVAL");

    CK_EQ(pinctrl_select_state(p, (struct pinctrl_state *)0), -EINVAL,
          "pinctrl: select null state -> -EINVAL");
    CK_EQ(pinctrl_select_state((struct pinctrl *)0, st_def), -EINVAL,
          "pinctrl: select null handle -> -EINVAL");
    CK_EQ(pinctrl_select_state(p, st_def), -ENOTSUP,
          "pinctrl: no board apply hook -> -ENOTSUP");

    /* 板级回调：拿到状态名，不改内核侧任何状态 */
    s_pnc_calls = 0u;
    s_pnc_last[0] = '\0';
    arkrtos_ldrv_pinctrl_set_apply(pnc_apply);
    CK_EQ(pinctrl_select_state(p, st_def), 0, "pinctrl: select default via hook");
    ck(strcmp(s_pnc_last, "default") == 0, "pinctrl: hook got the state name");
    CK_EQ(pinctrl_select_state(p, st_slp), 0, "pinctrl: select sleep via hook");
    ck(strcmp(s_pnc_last, "sleep") == 0, "pinctrl: hook got sleep");
    CK_EQ(s_pnc_calls, 2u, "pinctrl: hook called twice");

    /* 别的句柄的状态不能拿来配这个设备的引脚 */
    memset(&other, 0, sizeof(other));
    other.of_node = &s_pnc_np_good;
    q = pinctrl_get(&other);
    ck((q != (struct pinctrl *)0) && !IS_ERR(q), "pinctrl: second handle");
    CK_EQ(pinctrl_select_state(p, pinctrl_lookup_state(q, "default")), -EINVAL,
          "pinctrl: foreign state -> -EINVAL");
    pinctrl_put(q);
    pinctrl_put(p);
    pinctrl_put((struct pinctrl *)0);   /* 空指针允许 */

    /* devm：登记进 res[]，显式 put 要摘登记，release_all 也要能清 */
    memset(&dev, 0, sizeof(dev));
    dev.of_node = &s_pnc_np_good;
    p = devm_pinctrl_get(&dev);
    ck((p != (struct pinctrl *)0) && !IS_ERR(p), "pinctrl: devm get");
    CK_EQ(arkrtos_ldrv_devres_used(&dev), 1u, "pinctrl: devm registered");
    devm_pinctrl_put(p);
    CK_EQ(arkrtos_ldrv_devres_used(&dev), 0u,
          "pinctrl: devm_pinctrl_put drops its res[] slot");
    p = devm_pinctrl_get(&dev);
    ck((p != (struct pinctrl *)0) && !IS_ERR(p), "pinctrl: devm get again");
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(arkrtos_ldrv_devres_used(&dev), 0u, "pinctrl: release_all clears");

    p = devm_pinctrl_get((struct device *)0);
    CK_EQ(PTR_ERR(p), -EINVAL, "pinctrl: devm null dev -> -EINVAL");

    memset(&full, 0, sizeof(full));
    full.of_node = &s_pnc_np_good;
    full.res_used = ARK_LDRV_DEVRES_MAX;
    p = devm_pinctrl_get(&full);
    CK_EQ(PTR_ERR(p), -ENOMEM, "pinctrl: devm res table full -> -ENOMEM");
    full.res_used = 0u;

    arkrtos_ldrv_pinctrl_set_apply((arkrtos_ldrv_pinctrl_apply_fn)0);
}

/* ------------------------------------------------------------------
 * 六、printf 格式化
 * ------------------------------------------------------------------ */
static char g_con[512];

static void con_capture(const char *text)
{
    size_t used = strlen(g_con);
    strncat(g_con, text, sizeof(g_con) - used - 1u);
}

static void test_printf(void)
{
    arkrtos_ldrv_console_set(con_capture);
    g_con[0] = '\0';
    arkrtos_ldrv_printf("%08x", (unsigned)0x1Eu);
    ck(strcmp(g_con, "0000001e\n") == 0, "%08x zero-padded width");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("0x%08lX", (unsigned long)0xDEADBEEFu);
    ck(strcmp(g_con, "0xDEADBEEF\n") == 0, "%08lX uppercase width");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("[%-8s]", "ab");
    ck(strcmp(g_con, "[ab      ]\n") == 0, "%-8s left pad");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("[%8s]", "ab");
    ck(strcmp(g_con, "[      ab]\n") == 0, "%8s right pad");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%d", -5);
    ck(strcmp(g_con, "-5\n") == 0, "%d negative");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%08d", -5);
    ck(strcmp(g_con, "-0000005\n") == 0, "%08d sign before zeros");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%ld %lu", (long)-42, (unsigned long)42u);
    ck(strcmp(g_con, "-42 42\n") == 0, "%ld %lu");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%llu", (unsigned long long)1234605616436508552ull);
    ck(strcmp(g_con, "1234605616436508552\n") == 0, "%llu wide decimal");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%016llx", (unsigned long long)0x0011223344556677ull);
    ck(strcmp(g_con, "0011223344556677\n") == 0, "%016llx wide hex");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%lld", (long long)-9000000000ll);
    ck(strcmp(g_con, "-9000000000\n") == 0, "%lld negative wide");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%p", (void *)0x1234);
    ck(strcmp(g_con, "0x1234\n") == 0, "%p prefix");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("%c%c 100%%", 'O', 'K');
    ck(strcmp(g_con, "OK 100%\n") == 0, "%c and %%");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("no newline");
    ck(strcmp(g_con, "no newline\n") == 0, "flush appends exactly one newline");

    g_con[0] = '\0';
    arkrtos_ldrv_printf("line\n");
    ck(strcmp(g_con, "line\n") == 0, "flush does not double newline");

    arkrtos_ldrv_console_set((arkrtos_ldrv_console_fn)0);

    /* dev_ 前缀 */
    g_con[0] = '\0';
    arkrtos_ldrv_console_set(con_capture);
    arkrtos_ldrv_dev_printf("imx6ul-gpio.0", "base=%08x", (unsigned)0x209C000u);
    ck(strcmp(g_con, "imx6ul-gpio.0: base=0209c000\n") == 0, "dev_printf prefixes name");
    arkrtos_ldrv_console_set((arkrtos_ldrv_console_fn)0);
}

/* ------------------------------------------------------------------
 * 七、复位语义
 * ------------------------------------------------------------------ */
static void test_reset_semantics(void)
{
    static struct platform_device dev;
    arkrtos_ldrv_stats_t st;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset when clean");

    memset(&dev, 0, sizeof(dev));
    dev.name = "busy";
    CK_EQ(platform_device_register(&dev), 0, "reg device to block reset");
    CK_EQ(arkrtos_ldrv_reset(), ARKRTOS_LDRV_ERR_STATE,
          "reset refused while devices registered");
    platform_device_unregister(&dev);

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset after unregister");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats ok");
    CK_EQ(st.devices, 0u, "devices=0");
    CK_EQ(st.probed, 0u, "probed=0");
    CK_EQ(st.heap_used, 0u, "heap_used=0");
    CK_EQ(st.heap_peak, 0u, "heap_peak=0 after reset");
    CK_EQ(st.heap_fail, 0u, "heap_fail=0 after reset");

    /* init(): 无内置驱动时就是"清账 + 探测全部（0 个）"。 */
    CK_EQ(arkrtos_ldrv_init(), 0, "init with no devices");
    CK_EQ(arkrtos_ldrv_device_count(), 0u, "init leaves 0 devices");
    ck(arkrtos_ldrv_last_error() != 0, "last_error is never NULL");
}

/* ------------------------------------------------------------------
 * 中断（request_irq 一族）：挂在内核中断账本上，不是接口摆设
 * @details 这里用**假控制器**驱动内核账本，再走一遍 shim 的 Linux 接口。
 *          验的是三件事：
 *            1) 语义翻译：Linux 处理器返回 IRQ_HANDLED / IRQ_NONE 与内核账本
 *               的 handled / unclaimed 对得上；
 *            2) 凭据配对：free_irq(irq, dev_id) 的 dev_id 不匹配时不许释放；
 *            3) devres：devm_request_irq 的线在 devres_release 时被摘掉 ——
 *               否则设备卸载后线号上还挂着一个已经失效的处理器。
 * ------------------------------------------------------------------ */
static int   g_irq_enable_log[8];
static int   g_irq_enable_n;
static int   g_irq_ack_n;

static int32 test_irq_set_enabled(uint32 irq, int32 on)
{
    if (g_irq_enable_n < 8) {
        g_irq_enable_log[g_irq_enable_n++] = (on != 0) ? (int)irq : -(int)irq;
    }
    return 0;
}

static int32 test_irq_ack(uint32 irq)
{
    (void)irq;
    g_irq_ack_n++;
    return 0;
}

static const arkrtos_irq_chip_t s_test_irq_chip = {
    "fake-irq", 0u, 32u, test_irq_set_enabled, test_irq_ack
};

static int g_isr_calls;
static int g_isr_last_irq;
static void *g_isr_last_dev;
static irqreturn_t g_isr_ret = IRQ_HANDLED;

static irqreturn_t test_isr(int irq, void *dev_id)
{
    g_isr_calls++;
    g_isr_last_irq = irq;
    g_isr_last_dev = dev_id;
    return g_isr_ret;
}

/* 共享线上的第二条 action：自己的返回值与计数器，验"扇出不互相干扰"。 */
static int g_isr2_calls;
static irqreturn_t g_isr2_ret = IRQ_HANDLED;

static irqreturn_t test_isr2(int irq, void *dev_id)
{
    (void)irq;
    (void)dev_id;
    g_isr2_calls++;
    return g_isr2_ret;
}

/* 线程化下半部：本层不该在 IRQ 上下文里调它。 */
static int g_thread_calls;
static int g_thread_last_irq;
static void *g_thread_last_dev;

static irqreturn_t test_thread_fn(int irq, void *dev_id)
{
    g_thread_calls++;
    g_thread_last_irq = irq;
    g_thread_last_dev = dev_id;
    return IRQ_HANDLED;
}

static int g_wake_calls;

static void test_wake(void)
{
    g_wake_calls++;
}

static void test_irq(void)
{
    static struct device dev;
    static int dev_a;
    static int dev_b;
    static int dev_c;
    arkrtos_irq_stats_t kst;
    arkrtos_ldrv_stats_t st;
    arkrtos_ldrv_irq_thread_stats_t tst;
    int probe_id = 7;

    /* 本层自己的计数从零开始：`irq_requests` 是 ldrv 层的累计值，
     * 前面用过 request_irq() 的用例（gpio 中断链）会把它抬起来。 */
    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before irq tests");
    CK_EQ(arkrtos_irq_reset(), 0, "irq ledger reset");
    CK_EQ(arkrtos_irq_chip_register(&s_test_irq_chip), 0, "irq chip registered");
    memset(&dev, 0, sizeof(dev));
    dev.init_name = "irq-test";
    g_irq_enable_n = 0;
    g_irq_ack_n = 0;
    g_isr_calls = 0;
    g_isr2_calls = 0;
    g_thread_calls = 0;
    g_wake_calls = 0;
    arkrtos_ldrv_irq_thread_wake_set(test_wake);

    /* --- 参数与非法形态 --- */
    CK_EQ(request_irq(5u, (irq_handler_t)0, 0, "n", &probe_id), -EINVAL,
          "null handler rejected");
    CK_EQ(request_irq(5u, test_isr, IRQF_ONESHOT, "os", &probe_id), -EINVAL,
          "IRQF_ONESHOT without a thread_fn is -EINVAL");
    CK_EQ(request_threaded_irq(5u, (irq_handler_t)0, (irq_handler_t)0, 0, "t0", &probe_id),
          -EINVAL, "threaded with neither handler is -EINVAL");
    CK_EQ(request_threaded_irq(5u, (irq_handler_t)0, test_thread_fn, 0, "t1", &probe_id),
          -EINVAL, "bottom-half-only without IRQF_ONESHOT is -EINVAL");

    /* --- 正常申请：账本真的开线了 --- */
    CK_EQ(request_irq(5u, test_isr, IRQF_TRIGGER_FALLING, "demo", &probe_id), 0,
          "request_irq ok");
    CK_EQ(g_irq_enable_n, 1, "attach enabled the line at the controller");
    CK_EQ(g_irq_enable_log[0], 5, "controller saw line 5 enabled");
    CK_EQ(irq_is_requested(5u), 1, "irq_is_requested=1");
    CK_EQ(request_irq(5u, test_isr, 0, "dup", &probe_id), -EBUSY,
          "second request on the same line is -EBUSY");
    CK_EQ(request_irq(5u, test_isr2, IRQF_SHARED, "mix", &dev_a), -EBUSY,
          "shared request on an exclusive line is -EBUSY");

    /* --- 一次真分发：Linux 处理器被调到，参数对得上 --- */
    CK_EQ(arkrtos_irq_dispatch(5u), ARKRTOS_IRQ_HANDLED, "dispatch handled");
    CK_EQ(g_isr_calls, 1, "linux handler called once");
    CK_EQ(g_isr_last_irq, 5, "linux handler got the irq number");
    ck( g_isr_last_dev == &probe_id, "linux handler got dev_id");

    /* --- IRQ_NONE：Linux"不是我"要变成账本的 unclaimed --- */
    g_isr_ret = IRQ_NONE;
    CK_EQ(arkrtos_irq_dispatch(5u), ARKRTOS_IRQ_UNHANDLED, "IRQ_NONE -> unhandled");
    CK_EQ(arkrtos_irq_stats(&kst), 0, "kernel stats ok");
    CK_EQ(kst.unclaimed, 1u, "unclaimed counted");
    g_isr_ret = IRQ_HANDLED;

    /* --- 屏蔽/复使能走账本嵌套 --- */
    disable_irq(5u);
    CK_EQ(arkrtos_irq_is_masked(5u), 1u, "disable_irq masks ledger line");
    disable_irq_nosync(5u);
    enable_irq(5u);
    CK_EQ(arkrtos_irq_is_masked(5u), 1u, "still masked after one enable");
    CK_EQ(g_irq_enable_n, 2, "controller not touched while nesting");
    enable_irq(5u);
    CK_EQ(arkrtos_irq_is_masked(5u), 0u, "unmasked at depth 0");
    CK_EQ(g_irq_enable_n, 3, "controller re-enabled once");
    CK_EQ(g_irq_enable_log[2], 5, "controller saw line 5 re-enabled");

    /* --- 凭据配对：dev_id 不匹配时不许释放别人的线 --- */
    free_irq(5u, (void *)0);
    CK_EQ(irq_is_requested(5u), 1, "free_irq with wrong dev_id is a no-op");
    free_irq(5u, &probe_id);
    CK_EQ(irq_is_requested(5u), 0, "free_irq released the line");
    CK_EQ(arkrtos_irq_attached(5u), 0u, "ledger line detached");

    /* --- 共享线：两条 action 一条线，按登记顺序全部调到 --- */
    g_isr_calls = 0;
    g_isr2_calls = 0;
    g_isr_ret = IRQ_NONE;
    g_isr2_ret = IRQ_HANDLED;
    CK_EQ(request_irq(7u, test_isr, IRQF_SHARED, "sh-a", &dev_a), 0,
          "shared action A registered");
    CK_EQ(request_irq(7u, test_isr2, IRQF_SHARED, "sh-b", &dev_b), 0,
          "shared action B registered on the same line");
    CK_EQ(request_irq(7u, test_isr, IRQF_SHARED, "sh-dup", &dev_a), -EBUSY,
          "same dev_id twice on one line is -EBUSY");
    CK_EQ(g_irq_enable_n, 5, "the shared line is enabled once, not per action (detach of line 5 also logged)");
    CK_EQ(arkrtos_irq_dispatch(7u), ARKRTOS_IRQ_HANDLED,
          "shared dispatch: B claims, A said NONE");
    CK_EQ(g_isr_calls, 1, "action A was called");
    CK_EQ(g_isr2_calls, 1, "action B was called even though A said NONE");
    {
        u32 un0;

        CK_EQ(arkrtos_irq_stats(&kst), 0, "kernel stats ok");
        un0 = kst.unclaimed;
        g_isr2_ret = IRQ_NONE;
        CK_EQ(arkrtos_irq_dispatch(7u), ARKRTOS_IRQ_UNHANDLED,
              "nobody claims the shared line -> unhandled");
        CK_EQ(arkrtos_irq_stats(&kst), 0, "kernel stats ok");
        CK_EQ(kst.unclaimed, un0 + 1u, "all-NONE on a shared line is one unclaimed");
    }
    free_irq(7u, &dev_a);
    CK_EQ(irq_is_requested(7u), 1, "line stays attached while one action remains");
    g_isr_calls = 0;
    g_isr2_calls = 0;
    g_isr2_ret = IRQ_HANDLED;
    CK_EQ(arkrtos_irq_dispatch(7u), ARKRTOS_IRQ_HANDLED, "remaining action still dispatched");
    CK_EQ(g_isr_calls, 0, "freed action is not called any more");
    CK_EQ(g_isr2_calls, 1, "remaining action called");
    free_irq(7u, &dev_b);
    CK_EQ(irq_is_requested(7u), 0, "line detached after the last action");
    CK_EQ(arkrtos_irq_attached(7u), 0u, "ledger line detached");

    /* --- 线程化：硬上下文只排队，下半部在任务上下文跑；ONESHOT 期间线关着 --- */
    CK_EQ(request_threaded_irq(8u, test_isr, test_thread_fn, IRQF_ONESHOT, "th", &dev_c), 0,
          "threaded+ONESHOT registered");
    g_isr_calls = 0;
    g_thread_calls = 0;
    g_isr_ret = IRQ_WAKE_THREAD;
    CK_EQ(arkrtos_irq_dispatch(8u), ARKRTOS_IRQ_HANDLED, "WAKE_THREAD counts as handled");
    CK_EQ(g_isr_calls, 1, "hard handler ran");
    CK_EQ(g_thread_calls, 0, "thread_fn did NOT run in IRQ context");
    CK_EQ(arkrtos_ldrv_irq_thread_stats(&tst), 0, "thread stats ok");
    CK_EQ(tst.pending, 1u, "one bottom half queued");
    CK_EQ(g_wake_calls, 1, "wake hook fired on enqueue");
    CK_EQ(arkrtos_irq_is_masked(8u), 1u, "ONESHOT masks the line until the thread runs");
    CK_EQ(arkrtos_irq_dispatch(8u), ARKRTOS_IRQ_HANDLED, "dispatch again");
    CK_EQ(arkrtos_ldrv_irq_thread_stats(&tst), 0, "thread stats ok");
    CK_EQ(tst.pending, 1u, "same action coalesced into one pending entry");
    CK_EQ(arkrtos_ldrv_irq_thread_run(), 1u, "pump ran exactly one");
    CK_EQ(g_thread_calls, 1, "thread_fn ran in task context");
    CK_EQ(g_thread_last_irq, 8, "thread_fn got the irq number");
    ck( g_thread_last_dev == &dev_c, "thread_fn got dev_id");
    CK_EQ(arkrtos_irq_is_masked(8u), 0u, "line re-enabled after the thread finished");
    CK_EQ(arkrtos_ldrv_irq_thread_stats(&tst), 0, "thread stats ok");
    CK_EQ(tst.pending, 0u, "queue drained");
    CK_EQ(tst.runs, 1u, "runs counted once");

    /* 硬处理器直接 HANDLED：不排下半部 */
    g_isr_ret = IRQ_HANDLED;
    CK_EQ(arkrtos_irq_dispatch(8u), ARKRTOS_IRQ_HANDLED, "plain handled");
    CK_EQ(arkrtos_ldrv_irq_thread_stats(&tst), 0, "thread stats ok");
    CK_EQ(tst.pending, 0u, "no bottom half queued when the hard handler claims it");

    /* 释放时把还没跑的下半部摘掉：槽位复用后不能跑到别人的下半部 */
    g_isr_ret = IRQ_WAKE_THREAD;
    CK_EQ(arkrtos_irq_dispatch(8u), ARKRTOS_IRQ_HANDLED, "queue one more");
    free_irq(8u, &dev_c);
    CK_EQ(arkrtos_ldrv_irq_thread_stats(&tst), 0, "thread stats ok");
    CK_EQ(tst.pending, 0u, "free_irq purged the pending bottom half");
    CK_EQ(arkrtos_ldrv_irq_thread_run(), 0u, "nothing left to run");
    CK_EQ(g_thread_calls, 1, "thread_fn not called after free");
    CK_EQ(arkrtos_irq_attached(8u), 0u, "ledger detached");

    /* --- 只有下半部（handler == NULL）：硬上下文直接排 --- */
    g_thread_calls = 0;
    CK_EQ(request_threaded_irq(9u, (irq_handler_t)0, test_thread_fn, IRQF_ONESHOT,
                               "bh", &dev_a), 0, "bottom-half-only registered");
    CK_EQ(arkrtos_irq_dispatch(9u), ARKRTOS_IRQ_HANDLED, "default primary claims it");
    CK_EQ(arkrtos_ldrv_irq_thread_stats(&tst), 0, "thread stats ok");
    CK_EQ(tst.pending, 1u, "queued");
    CK_EQ(arkrtos_ldrv_irq_thread_run(), 1u, "ran");
    CK_EQ(g_thread_calls, 1, "thread_fn ran");
    free_irq(9u, &dev_a);

    /* --- 返回 WAKE_THREAD 却没有下半部：计数 + 当"不是我"，不假装处理 --- */
    g_isr_ret = IRQ_WAKE_THREAD;
    CK_EQ(request_irq(10u, test_isr, 0, "wt", &dev_a), 0, "plain line ok");
    {
        u32 un0;

        CK_EQ(arkrtos_irq_stats(&kst), 0, "kernel stats ok");
        un0 = kst.unclaimed;
        CK_EQ(arkrtos_irq_dispatch(10u), ARKRTOS_IRQ_UNHANDLED, "unhandled");
        CK_EQ(arkrtos_irq_stats(&kst), 0, "kernel stats ok");
        CK_EQ(kst.unclaimed, un0 + 1u, "counted as unclaimed");
    }
    CK_EQ(arkrtos_ldrv_irq_thread_stats(&tst), 0, "thread stats ok");
    CK_EQ(tst.wake_no_thread, 1u, "wake-without-thread counted");
    free_irq(10u, &dev_a);
    g_isr_ret = IRQ_HANDLED;

    /* --- devres：设备卸载时线必须被摘掉 --- */
    CK_EQ(devm_request_irq(&dev, 6u, test_isr, 0, "devm", &dev), 0, "devm_request_irq ok");
    CK_EQ(irq_is_requested(6u), 1, "devm line requested");
    CK_EQ(dev.res_irq_used, 1u, "devres recorded the irq");
    arkrtos_ldrv_devres_release_irq(&dev);
    CK_EQ(dev.res_irq_used, 0u, "devres irq slot released");
    CK_EQ(irq_is_requested(6u), 0, "devm line freed on device teardown");
    CK_EQ(arkrtos_irq_attached(6u), 0u, "ledger detached by devres");

    /* devres 的线程化版本也走同一张表 */
    CK_EQ(devm_request_threaded_irq(&dev, 11u, test_isr, test_thread_fn, IRQF_ONESHOT,
                                    "devm-th", &dev), 0, "devm_request_threaded_irq ok");
    CK_EQ(dev.res_irq_used, 1u, "devres recorded the threaded irq");
    arkrtos_ldrv_devres_release_irq(&dev);
    CK_EQ(irq_is_requested(11u), 0, "threaded devm line freed on teardown");

    /* --- 没有控制器覆盖的线：-ENODEV（不是"静默成功"） --- */
    CK_EQ(request_irq(100u, test_isr, 0, "oob", &probe_id), -ENODEV,
          "line without controller is -ENODEV");

    /* --- 账本读数 --- */
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "ldrv stats ok");
    CK_EQ(st.irq_requests, 8u,
          "irq_requests counts successful requests only (5, 7x2, 8, 9, 10, devm 6, devm-th 11)");
    CK_EQ(st.irq_live, 0u, "irq_live back to 0");

    arkrtos_ldrv_irq_thread_wake_set((arkrtos_ldrv_irq_wake_fn)0);
    CK_EQ(arkrtos_irq_chip_unregister(&s_test_irq_chip), 0, "irq chip unregistered");
}

/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------
 * 六点五四、DMA 映射（只做 API 表面 + 派发）
 *
 * 测三件事：① 没有板级 ops 时 alloc/map **响亮失败**（不是假装成功）；
 * ② 有 ops 时方向/参数透传给板级、identity 映射与缓存维护的调用次数对；
 * ③ dmam 的登记表：表满退回上、显式 put 摘登记、release_all 逆序释放。
 * ------------------------------------------------------------------ */
static unsigned char s_dma_buf[32];

static u32 s_dma_alloc_n;
static u32 s_dma_free_n;
static u32 s_dma_map_n;
static u32 s_dma_unmap_n;
static u32 s_dma_sync_dev_n;
static u32 s_dma_sync_cpu_n;
static int s_dma_last_dir;
static int s_dma_last_to_cpu;

static void *fake_dma_alloc(struct device *dev, arkrtos_uptr_t size,
                            dma_addr_t *handle)
{
    (void)dev;
    if (size > (arkrtos_uptr_t)sizeof(s_dma_buf)) {
        return (void *)0;
    }
    s_dma_alloc_n++;
    *handle = (dma_addr_t)(arkrtos_uptr_t)s_dma_buf;
    return s_dma_buf;
}

static void fake_dma_free(struct device *dev, arkrtos_uptr_t size, void *cpu,
                          dma_addr_t handle)
{
    (void)dev;
    (void)size;
    (void)handle;
    if (cpu == (void *)s_dma_buf) {
        s_dma_free_n++;
    }
}

static dma_addr_t fake_dma_map(struct device *dev, void *cpu,
                               arkrtos_uptr_t size, int dir)
{
    (void)dev;
    if ((size == 0u) || (size > (arkrtos_uptr_t)sizeof(s_dma_buf))) {
        return DMA_MAPPING_ERROR;
    }
    s_dma_map_n++;
    s_dma_last_dir = dir;
    return (dma_addr_t)(arkrtos_uptr_t)cpu;
}

static void fake_dma_unmap(struct device *dev, dma_addr_t addr,
                           arkrtos_uptr_t size, int dir)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
    s_dma_unmap_n++;
}

static void fake_dma_sync(struct device *dev, dma_addr_t addr,
                          arkrtos_uptr_t size, int dir, int to_cpu)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
    s_dma_last_to_cpu = to_cpu;
    if (to_cpu) {
        s_dma_sync_cpu_n++;
    } else {
        s_dma_sync_dev_n++;
    }
}

static const struct arkrtos_ldrv_dma_ops s_fake_dma_ops = {
    fake_dma_alloc, fake_dma_free, fake_dma_map, fake_dma_unmap, fake_dma_sync
};

static void test_dma(void)
{
    static struct device dev;
    dma_addr_t h;
    void *cpu;
    void *cpu2;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before dma tests");
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);

    memset(&dev, 0, sizeof(dev));
    dev.init_name = "dma-test";

    /* ① 没有板级 ops：响亮失败 */
    h = (dma_addr_t)0;
    cpu = dma_alloc_coherent(&dev, 16u, &h, GFP_KERNEL);
    CK_PTR_EQ(cpu, (void *)0, "dma: no ops -> alloc returns NULL");
    CK_EQ(h, DMA_MAPPING_ERROR, "dma: no ops -> handle is DMA_MAPPING_ERROR");
    CK_EQ(dma_map_single(&dev, s_dma_buf, 16u, DMA_TO_DEVICE), DMA_MAPPING_ERROR,
          "dma: no ops -> map returns DMA_MAPPING_ERROR");
    CK_EQ(dma_mapping_error(&dev, DMA_MAPPING_ERROR), 1,
          "dma: mapping_error sees the sentinel");
    CK_EQ(dma_mapping_error(&dev, (dma_addr_t)0), 0,
          "dma: address 0 is not a mapping error");
    cpu = dmam_alloc_coherent(&dev, 16u, &h, GFP_KERNEL);
    CK_PTR_EQ(cpu, (void *)0, "dma: no ops -> dmam returns NULL");
    CK_EQ(arkrtos_ldrv_devres_dma_used(&dev), 0u, "dma: no ops -> nothing registered");

    /* 参数校验（有 ops 也一样要挡） */
    cpu = dma_alloc_coherent(&dev, 0u, &h, GFP_KERNEL);
    CK_PTR_EQ(cpu, (void *)0, "dma: size 0 -> NULL");
    cpu = dma_alloc_coherent(&dev, 16u, (dma_addr_t *)0, GFP_KERNEL);
    CK_PTR_EQ(cpu, (void *)0, "dma: NULL handle -> NULL");
    cpu = dma_alloc_coherent((struct device *)0, 16u, &h, GFP_KERNEL);
    CK_PTR_EQ(cpu, (void *)0, "dma: NULL dev -> NULL");

    /* ② 装上板级 ops */
    CK_PTR_EQ(arkrtos_ldrv_dma_set_ops(&s_fake_dma_ops),
              (const struct arkrtos_ldrv_dma_ops *)0,
              "dma: set_ops returns previous (NULL)");
    CK_PTR_EQ(arkrtos_ldrv_dma_set_ops(&s_fake_dma_ops), &s_fake_dma_ops,
              "dma: set_ops returns previous (fake)");

    s_dma_alloc_n = 0u;
    s_dma_free_n = 0u;
    h = (dma_addr_t)0;
    cpu = dma_alloc_coherent(&dev, 32u, &h, GFP_KERNEL);
    ck(cpu == (void *)s_dma_buf, "dma: alloc returns board buffer");
    CK_EQ(h, (dma_addr_t)(arkrtos_uptr_t)s_dma_buf,
          "dma: coherent handle is board-reported bus address");
    CK_EQ(s_dma_alloc_n, 1u, "dma: alloc dispatched once");

    /* 超尺寸由板级拒绝 -> handle 回到哨兵（本层不假装成功） */
    h = (dma_addr_t)0;
    cpu2 = dma_alloc_coherent(&dev, 64u, &h, GFP_KERNEL);
    CK_PTR_EQ(cpu2, (void *)0, "dma: board refuses oversized alloc");
    CK_EQ(h, DMA_MAPPING_ERROR, "dma: refused alloc leaves handle as sentinel");

    dma_free_coherent(&dev, 32u, cpu, (dma_addr_t)(arkrtos_uptr_t)s_dma_buf);
    CK_EQ(s_dma_free_n, 1u, "dma: free dispatched to board");

    /* 流式映射：方向透传、identity 地址 */
    s_dma_map_n = 0u;
    s_dma_last_dir = -1;
    CK_EQ(dma_map_single(&dev, s_dma_buf, 8u, DMA_TO_DEVICE),
          (dma_addr_t)(arkrtos_uptr_t)s_dma_buf,
          "dma: map returns identity bus address");
    CK_EQ(s_dma_last_dir, (int)DMA_TO_DEVICE, "dma: direction passed to board");
    CK_EQ(s_dma_map_n, 1u, "dma: map dispatched once");

    CK_EQ(dma_map_single(&dev, s_dma_buf, 64u, DMA_TO_DEVICE), DMA_MAPPING_ERROR,
          "dma: board refuses oversized map");
    CK_EQ(dma_map_single(&dev, (void *)0, 8u, DMA_TO_DEVICE), DMA_MAPPING_ERROR,
          "dma: NULL cpu addr -> mapping error");
    CK_EQ(dma_map_single(&dev, s_dma_buf, 0u, DMA_TO_DEVICE), DMA_MAPPING_ERROR,
          "dma: size 0 -> mapping error");
    CK_EQ(dma_map_single(&dev, s_dma_buf, 8u, DMA_NONE), DMA_MAPPING_ERROR,
          "dma: DMA_NONE -> mapping error");
    CK_EQ(dma_map_single((struct device *)0, s_dma_buf, 8u, DMA_TO_DEVICE),
          DMA_MAPPING_ERROR, "dma: NULL dev -> mapping error");

    /* sync / unmap */
    s_dma_sync_dev_n = 0u;
    s_dma_sync_cpu_n = 0u;
    s_dma_unmap_n = 0u;
    s_dma_last_to_cpu = -1;
    dma_sync_single_for_device(&dev, (dma_addr_t)(arkrtos_uptr_t)s_dma_buf, 8u,
                               DMA_TO_DEVICE);
    CK_EQ(s_dma_sync_dev_n, 1u, "dma: sync_for_device dispatched");
    CK_EQ(s_dma_last_to_cpu, 0, "dma: sync_for_device passes to_cpu=0");
    dma_sync_single_for_cpu(&dev, (dma_addr_t)(arkrtos_uptr_t)s_dma_buf, 8u,
                            DMA_FROM_DEVICE);
    CK_EQ(s_dma_sync_cpu_n, 1u, "dma: sync_for_cpu dispatched");
    CK_EQ(s_dma_last_to_cpu, 1, "dma: sync_for_cpu passes to_cpu=1");
    dma_unmap_single(&dev, (dma_addr_t)(arkrtos_uptr_t)s_dma_buf, 8u,
                     DMA_BIDIRECTIONAL);
    CK_EQ(s_dma_unmap_n, 1u, "dma: unmap dispatched");

    /* 无效映射不该被解/同步（板级计数不动） */
    s_dma_unmap_n = 0u;
    s_dma_sync_dev_n = 0u;
    dma_unmap_single(&dev, DMA_MAPPING_ERROR, 8u, DMA_TO_DEVICE);
    dma_sync_single_for_device(&dev, DMA_MAPPING_ERROR, 8u, DMA_TO_DEVICE);
    dma_unmap_single(&dev, (dma_addr_t)(arkrtos_uptr_t)s_dma_buf, 8u, DMA_NONE);
    CK_EQ(s_dma_unmap_n, 0u, "dma: unmap skips sentinel / bad direction");
    CK_EQ(s_dma_sync_dev_n, 0u, "dma: sync skips sentinel");

    /* ③ dmam：登记表 */
    s_dma_alloc_n = 0u;
    s_dma_free_n = 0u;
    h = (dma_addr_t)0;
    cpu = dmam_alloc_coherent(&dev, 32u, &h, GFP_KERNEL);
    ck(cpu == (void *)s_dma_buf, "dma: dmam alloc");
    CK_EQ(arkrtos_ldrv_devres_dma_used(&dev), 1u, "dma: dmam registered");
    /* 表满（上限 2）：第二次照常，第三次明确失败且把刚分配的退回 */
    cpu2 = dmam_alloc_coherent(&dev, 32u, &h, GFP_KERNEL);
    ck(cpu2 == (void *)s_dma_buf, "dma: dmam second alloc");
    CK_EQ(arkrtos_ldrv_devres_dma_used(&dev), 2u, "dma: two dmam entries");
    CK_EQ(s_dma_free_n, 0u, "dma: nothing freed yet");
    cpu2 = dmam_alloc_coherent(&dev, 32u, &h, GFP_KERNEL);
    CK_PTR_EQ(cpu2, (void *)0, "dma: dmam table full -> NULL");
    CK_EQ(s_dma_free_n, 1u, "dma: rejected dmam block returned to board");
    CK_EQ(arkrtos_ldrv_devres_dma_used(&dev), 2u, "dma: table still holds 2");

    /* 显式 put 摘登记，只释放一次 */
    dmam_free_coherent(&dev, 32u, cpu, (dma_addr_t)(arkrtos_uptr_t)s_dma_buf);
    CK_EQ(arkrtos_ldrv_devres_dma_used(&dev), 1u, "dma: explicit dmam_free drops entry");
    CK_EQ(s_dma_free_n, 2u, "dma: explicit dmam_free releases once");
    /* release_all 释放剩下那块，且不会再动已摘掉的那块 */
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(arkrtos_ldrv_devres_dma_used(&dev), 0u, "dma: release_all drains dmam table");
    CK_EQ(s_dma_free_n, 3u, "dma: release_all frees the remaining block once");

    /* 掩码：没有 dma_mask 指针的设备连设置都不该成功（Linux 是 -EIO） */
    CK_EQ(dma_set_mask(&dev, DMA_BIT_MASK(32)), -EIO,
          "dma: set_mask without dma_mask pointer -> -EIO");
    CK_EQ(dma_get_required_mask(&dev), 0,
          "dma: required mask unknown when no mask was ever set");
    dev.dma_mask = &dev.dma_mask_store;
    CK_EQ(dma_get_required_mask(&dev), 0,
          "dma: required mask still unknown with a null mask value");
    CK_EQ(dma_set_mask(&dev, DMA_BIT_MASK(32)), 0, "dma: set_mask 32-bit ok");
    CK_EQ(*dev.dma_mask, DMA_BIT_MASK(32), "dma: set_mask stores through the pointer");
    CK_EQ(dma_get_required_mask(&dev), DMA_BIT_MASK(32),
          "dma: required mask is the 32-bit device mask");
    CK_EQ(dma_set_mask(&dev, DMA_BIT_MASK(24)), 0, "dma: set_mask 24-bit ok");
    CK_EQ(dma_get_required_mask(&dev), DMA_BIT_MASK(32),
          "dma: required mask never goes below 32 bits");
    CK_EQ(dma_set_coherent_mask(&dev, DMA_BIT_MASK(40)), 0,
          "dma: set_coherent_mask 40-bit ok");
    CK_EQ(dev.coherent_dma_mask, DMA_BIT_MASK(40),
          "dma: coherent mask stored on the device");
    CK_EQ(dma_get_required_mask(&dev), DMA_BIT_MASK(40),
          "dma: required mask prefers the coherent mask");
    CK_EQ(dma_set_mask_and_coherent(&dev, DMA_BIT_MASK(32)), 0,
          "dma: set_mask_and_coherent 32-bit ok");
    CK_EQ(*dev.dma_mask, DMA_BIT_MASK(32), "dma: and_coherent sets the device mask");
    CK_EQ(dev.coherent_dma_mask, DMA_BIT_MASK(32),
          "dma: and_coherent sets the coherent mask");
    CK_EQ(dma_set_mask_and_coherent(&dev, (u64)0), -EINVAL,
          "dma: and_coherent 0 -> -EINVAL");
    CK_EQ(dev.coherent_dma_mask, DMA_BIT_MASK(32),
          "dma: failed and_coherent leaves the coherent mask alone");
    CK_EQ(dma_set_mask(&dev, (u64)0), -EINVAL, "dma: set_mask 0 -> -EINVAL");
    CK_EQ(dma_set_mask((struct device *)0, DMA_BIT_MASK(32)), -EIO,
          "dma: set_mask NULL dev -> -EIO");
    CK_EQ(dma_set_coherent_mask((struct device *)0, DMA_BIT_MASK(32)), -EIO,
          "dma: set_coherent_mask NULL dev -> -EIO");
    CK_PTR_EQ(dma_max_mapping_size(&dev), ~(arkrtos_uptr_t)0,
              "dma: max mapping size is 'no known limit'");
    CK_EQ(dma_get_max_seg_size(&dev), 0x10000u,
          "dma: max segment size defaults to 64 KiB");
    CK_EQ((int)(DMA_BIT_MASK(32) >> 32), 0, "dma: DMA_BIT_MASK(32) has high bits clear");
    CK_EQ((int)(DMA_BIT_MASK(32) & (u64)0xffffffff), -1,
          "dma: DMA_BIT_MASK(32) low 32 bits all set");
    dev.dma_mask = (u64 *)0;
    dev.dma_mask_store = (u64)0;
    dev.coherent_dma_mask = (u64)0;

    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
}

/* ------------------------------------------------------------------
 * 六点五四之一、scatterlist 多段映射
 *
 * 测四件事：① 表结构与遍历（末项标记、sg_next/sg_nents/sg_virt）；
 * ② 逐段派发板级 map_single，零长段不派发；③ 任一段失败**整表回卷**
 * （已映射的段解掉、dma_length 全 0、返回 0）；④ unmap/sync 只动已映射段。
 * ------------------------------------------------------------------ */
static void test_sg(void)
{
    static struct device dev;
    static struct scatterlist sg[3];
    static struct scatterlist one;
    int n;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before sg tests");
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
    memset(&dev, 0, sizeof(dev));
    dev.init_name = "sg-test";

    /* ① 表结构 */
    sg_init_table(sg, 3u);
    CK_EQ(sg_is_last(&sg[0]), 0, "sg: init leaves first entry unmarked");
    CK_EQ(sg_is_last(&sg[2]), 1, "sg: init marks the last entry");
    CK_EQ(sg_nents(sg), 3u, "sg: sg_nents walks to the last mark");
    CK_PTR_EQ(sg_next(&sg[0]), &sg[1], "sg: sg_next is the next entry");
    CK_PTR_EQ(sg_next(&sg[2]), (struct scatterlist *)0,
              "sg: sg_next past the last entry is NULL");
    CK_PTR_EQ(sg_next((struct scatterlist *)0), (struct scatterlist *)0,
              "sg: sg_next(NULL) is NULL");
    CK_EQ(sg_nents((struct scatterlist *)0), 0u, "sg: sg_nents(NULL) is 0");

    sg_set_buf(&sg[0], s_dma_buf, 8u);
    sg[1].buf = s_dma_buf;
    sg[1].offset = 8u;
    sg[1].length = 8u;
    /* sg[2] 保持空段（length 0） */
    CK_PTR_EQ(sg_virt(&sg[0]), s_dma_buf, "sg: sg_virt is buf + offset");
    CK_PTR_EQ(sg_virt(&sg[1]), (void *)(s_dma_buf + 8), "sg: sg_virt honours offset");
    CK_PTR_EQ(sg_virt(&sg[2]), (void *)0, "sg: empty segment has no virt");
    CK_PTR_EQ(sg_virt((struct scatterlist *)0), (void *)0, "sg: sg_virt(NULL) is NULL");
    sg_set_buf((struct scatterlist *)0, s_dma_buf, 8u);   /* 不崩即可 */

    sg_init_one(&one, s_dma_buf, 4u);
    CK_EQ(sg_is_last(&one), 1, "sg: sg_init_one marks a one-entry table");
    CK_EQ(one.length, 4u, "sg: sg_init_one sets the length");

    /* ② 没有板级 ops：整表不可用（不是假装映射好） */
    s_dma_map_n = 0u;
    CK_EQ(dma_map_sg(&dev, sg, 3, DMA_TO_DEVICE), 0,
          "sg: no ops -> map_sg returns 0");
    CK_EQ(s_dma_map_n, 0u, "sg: no ops -> board never called");
    CK_EQ(sg[0].dma_length, 0u, "sg: no ops -> nothing mapped");

    /* ③ 装上 ops：逐段派发，零长段跳过 */
    (void)arkrtos_ldrv_dma_set_ops(&s_fake_dma_ops);
    s_dma_map_n = 0u;
    s_dma_last_dir = -1;
    n = dma_map_sg(&dev, sg, 3, DMA_FROM_DEVICE);
    CK_EQ(n, 3, "sg: map_sg reports every entry (no coalescing)");
    CK_EQ(s_dma_map_n, 2u, "sg: zero-length segment is not dispatched");
    CK_EQ(s_dma_last_dir, (int)DMA_FROM_DEVICE, "sg: direction passed to board");
    CK_EQ((long long)sg_dma_address(&sg[0]), (long long)(arkrtos_uptr_t)s_dma_buf,
          "sg: segment 0 maps to its own address");
    CK_EQ((long long)sg_dma_address(&sg[1]),
          (long long)(arkrtos_uptr_t)(s_dma_buf + 8),
          "sg: segment 1 maps with its offset applied");
    CK_EQ(sg_dma_len(&sg[0]), 8u, "sg: dma_len mirrors the segment length");
    CK_EQ(sg_dma_len(&sg[2]), 0u, "sg: empty segment stays unmapped");

    /* 参数关：一律 0，板级计数不动 */
    s_dma_map_n = 0u;
    CK_EQ(dma_map_sg((struct device *)0, sg, 3, DMA_TO_DEVICE), 0,
          "sg: NULL dev -> 0");
    CK_EQ(dma_map_sg(&dev, (struct scatterlist *)0, 3, DMA_TO_DEVICE), 0,
          "sg: NULL table -> 0");
    CK_EQ(dma_map_sg(&dev, sg, 0, DMA_TO_DEVICE), 0, "sg: nents 0 -> 0");
    CK_EQ(dma_map_sg(&dev, sg, 3, DMA_NONE), 0, "sg: DMA_NONE -> 0");
    CK_EQ(s_dma_map_n, 0u, "sg: rejected calls never reach the board");

    /* sync：只动已映射段 */
    s_dma_sync_dev_n = 0u;
    s_dma_sync_cpu_n = 0u;
    s_dma_last_to_cpu = -1;
    dma_sync_sg_for_device(&dev, sg, 3, DMA_FROM_DEVICE);
    CK_EQ(s_dma_sync_dev_n, 2u, "sg: sync_for_device touches mapped segments only");
    CK_EQ(s_dma_last_to_cpu, 0, "sg: sync_for_device passes to_cpu=0");
    dma_sync_sg_for_cpu(&dev, sg, 3, DMA_FROM_DEVICE);
    CK_EQ(s_dma_sync_cpu_n, 2u, "sg: sync_for_cpu touches mapped segments only");
    CK_EQ(s_dma_last_to_cpu, 1, "sg: sync_for_cpu passes to_cpu=1");

    /* ④ unmap：逐段还回去，字段清空 */
    s_dma_unmap_n = 0u;
    dma_unmap_sg(&dev, sg, 3, DMA_FROM_DEVICE);
    CK_EQ(s_dma_unmap_n, 2u, "sg: unmap_sg releases mapped segments");
    CK_EQ(sg[0].dma_length, 0u, "sg: unmap clears dma_len");
    CK_EQ(sg[1].dma_length, 0u, "sg: unmap clears the second dma_len");
    s_dma_sync_dev_n = 0u;
    dma_sync_sg_for_device(&dev, sg, 3, DMA_FROM_DEVICE);
    CK_EQ(s_dma_sync_dev_n, 0u, "sg: sync after unmap is a no-op");

    /* ⑤ 中途失败：整表回卷（第一段已映射也必须解掉） */
    sg_init_table(sg, 3u);
    sg_set_buf(&sg[0], s_dma_buf, 8u);
    sg[1].buf = s_dma_buf;
    sg[1].length = 64u;                    /* 超出板级上限 -> map 失败 */
    s_dma_map_n = 0u;
    s_dma_unmap_n = 0u;
    CK_EQ(dma_map_sg(&dev, sg, 3, DMA_TO_DEVICE), 0,
          "sg: one bad segment fails the whole table");
    CK_EQ(s_dma_map_n, 1u, "sg: board mapped the good segment first");
    CK_EQ(s_dma_unmap_n, 1u, "sg: the good segment is unwound");
    CK_EQ(sg[0].dma_length, 0u, "sg: unwound segment keeps no dma_len");
    CK_EQ(sg[1].dma_length, 0u, "sg: failed segment keeps no dma_len");

    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
}

/* ------------------------------------------------------------------
 * 六点五六、dma_pool：定长块的池
 *
 * 测六件事：① create 参数关（名字/设备/长度/对齐非 2 的幂/边界不是 2 的幂/边界
 * 比块小）一律 NULL，且**不碰板级分配器**；② create 不预分配，第一块到第一次
 * alloc 才向板级要；③ 复用：free 过的块再 alloc 不会回到板级、total 不涨；
 * ④ 对齐与边界在块内挑偏移（挑出来的地址必须满足约束）；⑤ destroy 在还有活跃
 * 块时回 -EBUSY 且一块都不释放，全部 free 后按板级起点整块退回；⑥ 没板级 ops /
 * 板级分配失败时 alloc 返回 NULL 且 handle == DMA_MAPPING_ERROR。
 * ------------------------------------------------------------------ */
static unsigned char s_pool_mem[4][160];
static int s_pool_taken[4];
static u32 s_pool_alloc_n;
static u32 s_pool_free_n;
static dma_addr_t s_pool_base_dma;
static int s_pool_alloc_fail;
static void *s_pool_freed[8];
static u32 s_pool_freed_n;
static arkrtos_uptr_t s_pool_last_size;

static void *pool_dma_alloc(struct device *dev, arkrtos_uptr_t size,
                            dma_addr_t *handle)
{
    u32 i;

    (void)dev;
    s_pool_last_size = size;
    if ((s_pool_alloc_fail != 0) || (size > (arkrtos_uptr_t)sizeof(s_pool_mem[0]))) {
        *handle = DMA_MAPPING_ERROR;
        return (void *)0;
    }
    for (i = 0u; i < 4u; i++) {
        if (s_pool_taken[i] == 0) {
            s_pool_taken[i] = 1;
            s_pool_alloc_n++;
            *handle = s_pool_base_dma + (dma_addr_t)(i * 0x100u);
            return s_pool_mem[i];
        }
    }
    *handle = DMA_MAPPING_ERROR;
    return (void *)0;
}

static void pool_dma_free(struct device *dev, arkrtos_uptr_t size, void *cpu,
                          dma_addr_t handle)
{
    u32 i;

    (void)dev;
    (void)size;
    (void)handle;
    for (i = 0u; i < 4u; i++) {
        if ((void *)s_pool_mem[i] == cpu) {
            s_pool_taken[i] = 0;
            s_pool_free_n++;
            if (s_pool_freed_n < 8u) {
                s_pool_freed[s_pool_freed_n++] = cpu;
            }
            return;
        }
    }
}

static dma_addr_t pool_dma_map(struct device *dev, void *cpu,
                               arkrtos_uptr_t size, int dir)
{
    (void)dev;
    (void)size;
    (void)dir;
    return (dma_addr_t)(arkrtos_uptr_t)cpu;
}

static void pool_dma_unmap(struct device *dev, dma_addr_t addr,
                           arkrtos_uptr_t size, int dir)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
}

static void pool_dma_sync(struct device *dev, dma_addr_t addr,
                          arkrtos_uptr_t size, int dir, int to_cpu)
{
    (void)dev;
    (void)addr;
    (void)size;
    (void)dir;
    (void)to_cpu;
}

static const struct arkrtos_ldrv_dma_ops s_pool_dma_ops = {
    pool_dma_alloc, pool_dma_free, pool_dma_map, pool_dma_unmap, pool_dma_sync
};

static void test_dma_pool(void)
{
    static struct device dev;
    struct dma_pool *p;
    struct dma_pool *fill[8];
    struct dma_pool *over;
    void *a;
    void *b;
    void *c;
    dma_addr_t ha;
    dma_addr_t hb;
    dma_addr_t hc;
    u32 i;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before dma_pool tests");
    memset(&dev, 0, sizeof(dev));
    dev.init_name = "pool-test";
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
    s_pool_alloc_n = 0u;
    s_pool_free_n = 0u;
    s_pool_freed_n = 0u;
    s_pool_alloc_fail = 0;
    s_pool_base_dma = (dma_addr_t)0x1000u;

    /* ① 参数关：一律 NULL，且不碰板级 */
    CK_PTR_EQ(dma_pool_create((const char *)0, &dev, 16u, 4u, 0u),
              (struct dma_pool *)0, "pool: NULL name -> NULL");
    CK_PTR_EQ(dma_pool_create("p", (struct device *)0, 16u, 4u, 0u),
              (struct dma_pool *)0, "pool: NULL dev -> NULL");
    CK_PTR_EQ(dma_pool_create("p", &dev, 0u, 4u, 0u),
              (struct dma_pool *)0, "pool: size 0 -> NULL");
    CK_PTR_EQ(dma_pool_create("p", &dev, 16u, 3u, 0u),
              (struct dma_pool *)0, "pool: align 3 is not a power of two -> NULL");
    CK_PTR_EQ(dma_pool_create("p", &dev, 16u, 4u, 3u),
              (struct dma_pool *)0, "pool: boundary 3 is not a power of two -> NULL");
    CK_PTR_EQ(dma_pool_create("p", &dev, 16u, 4u, 8u),
              (struct dma_pool *)0, "pool: boundary smaller than size -> NULL");
    CK_EQ(s_pool_alloc_n, 0u, "pool: rejected creates never call the board");

    /* ② create 不预分配；第一块在第一次 alloc 时向板级要 */
    (void)arkrtos_ldrv_dma_set_ops(&s_pool_dma_ops);
    p = dma_pool_create("p16", &dev, 16u, 4u, 0u);
    CK_PTR_EQ(p != (struct dma_pool *)0, 1, "pool: create succeeds without memory");
    CK_EQ(s_pool_alloc_n, 0u, "pool: create does not preallocate");
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 0u, "pool: live starts at 0");
    CK_EQ(arkrtos_ldrv_dma_pool_total(p), 0u, "pool: total starts at 0");
    ck((arkrtos_ldrv_dma_pool_name(p) != (const char *)0) &&
       (strcmp(arkrtos_ldrv_dma_pool_name(p), "p16") == 0),
       "pool: name is kept");
    CK_PTR_EQ(arkrtos_ldrv_dma_pool_name((const struct dma_pool *)0),
              (const char *)0, "pool: name(NULL) is NULL");
    CK_EQ(arkrtos_ldrv_dma_pool_live((const struct dma_pool *)0), 0u,
          "pool: live(NULL) is 0");
    CK_EQ(arkrtos_ldrv_dma_pool_total((const struct dma_pool *)0), 0u,
          "pool: total(NULL) is 0");

    /* ③ 基本分配：对齐、计数、板级只被要一次一块 */
    ha = DMA_MAPPING_ERROR;
    a = dma_pool_alloc(p, GFP_KERNEL, &ha);
    CK_PTR_EQ(a, (void *)s_pool_mem[0], "pool: first block comes from the board");
    CK_EQ(s_pool_alloc_n, 1u, "pool: board asked once for one block");
    CK_EQ(s_pool_last_size, 19u, "pool: board is asked size + align - 1");
    CK_EQ((long long)(ha & (dma_addr_t)3u), 0, "pool: returned dma is aligned");
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 1u, "pool: live counts the block");
    CK_EQ(arkrtos_ldrv_dma_pool_total(p), 1u, "pool: total counts the block");

    hb = DMA_MAPPING_ERROR;
    b = dma_pool_alloc(p, GFP_KERNEL, &hb);
    CK_PTR_EQ(b, (void *)s_pool_mem[1], "pool: second block is a new one");
    CK_EQ(s_pool_alloc_n, 2u, "pool: second block asks the board");
    CK_EQ(arkrtos_ldrv_dma_pool_total(p), 2u, "pool: total is 2");

    /* ④ 复用：free 后再 alloc 不回头找板级 */
    dma_pool_free(p, a, ha);
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 1u, "pool: free lowers live");
    hc = DMA_MAPPING_ERROR;
    c = dma_pool_alloc(p, GFP_KERNEL, &hc);
    CK_PTR_EQ(c, a, "pool: reused block is the freed one");
    CK_EQ((long long)hc, (long long)ha, "pool: reused block keeps its dma");
    CK_EQ(s_pool_alloc_n, 2u, "pool: reuse does not call the board");
    CK_EQ(arkrtos_ldrv_dma_pool_total(p), 2u, "pool: reuse does not grow total");
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 2u, "pool: live back to 2");

    /* 重复释放 / 别人的指针：状态不动 */
    dma_pool_free(p, a, ha);               /* 合法释放复用块 c */
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 1u, "pool: freeing the reused block lowers live");
    CK_EQ(s_pool_free_n, 0u, "pool: free never reaches the board");
    dma_pool_free(p, a, ha);               /* 重复 */
    dma_pool_free(p, a, ha);
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 1u, "pool: double free does not lower live");
    CK_EQ(s_pool_free_n, 0u, "pool: double free does not reach the board");
    dma_pool_free(p, (void *)s_pool_mem[3], (dma_addr_t)0x9999u);
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 1u, "pool: foreign block is ignored");
    dma_pool_free(p, (void *)0, (dma_addr_t)0);
    dma_pool_free((struct dma_pool *)0, a, ha);

    /* ⑤ destroy：还有活跃块 -> -EBUSY，一块都不放 */
    CK_EQ(dma_pool_destroy(p), -EBUSY, "pool: destroy with live blocks is -EBUSY");
    CK_EQ(s_pool_free_n, 0u, "pool: busy destroy releases nothing");
    CK_EQ(arkrtos_ldrv_dma_pool_total(p), 2u, "pool: busy destroy keeps total");
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 1u, "pool: busy destroy keeps live");

    dma_pool_free(p, b, hb);
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 0u, "pool: all blocks returned");
    CK_EQ(dma_pool_destroy(p), 0, "pool: destroy after free returns 0");
    CK_EQ(s_pool_free_n, 2u, "pool: destroy returns every block to the board");
    CK_PTR_EQ(s_pool_freed[0], (void *)s_pool_mem[1], "pool: base of block 1 freed first");
    CK_PTR_EQ(s_pool_freed[1], (void *)s_pool_mem[0], "pool: base of block 0 freed next");
    CK_EQ(dma_pool_destroy(p), -EINVAL, "pool: destroy twice is -EINVAL");
    CK_EQ(dma_pool_destroy((struct dma_pool *)0), -EINVAL,
          "pool: destroy(NULL) is -EINVAL");
    CK_PTR_EQ(dma_pool_alloc((struct dma_pool *)0, GFP_KERNEL, &ha), (void *)0,
              "pool: alloc(NULL) is NULL");
    CK_EQ(ha, DMA_MAPPING_ERROR, "pool: alloc(NULL) sets the sentinel");

    /* ⑥ 对齐：块起点必须落到 align 上 */
    s_pool_base_dma = (dma_addr_t)0x3001u;
    p = dma_pool_create("p8a8", &dev, 8u, 8u, 0u);
    CK_PTR_EQ(p != (struct dma_pool *)0, 1, "pool: align pool created");
    ha = DMA_MAPPING_ERROR;
    a = dma_pool_alloc(p, GFP_KERNEL, &ha);
    CK_EQ(s_pool_last_size, 15u, "pool: align pool asks size + align - 1");
    CK_EQ((long long)(ha & (dma_addr_t)7u), 0, "pool: aligned dma is 8-aligned");
    CK_EQ((long long)ha, 0x3008LL, "pool: aligned dma skips the misaligned head");
    CK_PTR_EQ(a, (void *)(s_pool_mem[0] + 7), "pool: cpu pointer gets the same bump");
    dma_pool_free(p, a, ha);
    CK_EQ(dma_pool_destroy(p), 0, "pool: align pool destroyed");

    /* ⑦ 边界：整块必须落在同一个 boundary 窗口里 */
    s_pool_base_dma = (dma_addr_t)0x2009u;
    p = dma_pool_create("p8b16", &dev, 8u, 1u, 16u);
    CK_PTR_EQ(p != (struct dma_pool *)0, 1, "pool: boundary pool created");
    ha = DMA_MAPPING_ERROR;
    a = dma_pool_alloc(p, GFP_KERNEL, &ha);
    CK_EQ(s_pool_last_size, 23u, "pool: boundary pool asks size + boundary - 1");
    CK_EQ((long long)(ha & (dma_addr_t)15u), 0, "pool: boundary-aligned dma");
    CK_EQ((long long)ha, 0x2010LL, "pool: boundary pool picks the first window");
    ck((((arkrtos_uptr_t)ha) / 16u) == (((arkrtos_uptr_t)ha + 7u) / 16u),
       "pool: block does not cross the boundary");
    dma_pool_free(p, a, ha);
    CK_EQ(dma_pool_destroy(p), 0, "pool: boundary pool destroyed");

    /* ⑧ 没有板级 ops：create 仍成功（不碰内存），alloc 响亮失败 */
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
    p = dma_pool_create("pnoops", &dev, 16u, 1u, 0u);
    CK_PTR_EQ(p != (struct dma_pool *)0, 1, "pool: create works without board ops");
    s_pool_alloc_n = 0u;
    s_pool_free_n = 0u;
    ha = (dma_addr_t)0;
    CK_PTR_EQ(dma_pool_alloc(p, GFP_KERNEL, &ha), (void *)0,
              "pool: no ops -> alloc is NULL");
    CK_EQ(ha, DMA_MAPPING_ERROR, "pool: no ops -> sentinel handle");
    CK_EQ(arkrtos_ldrv_dma_pool_total(p), 0u, "pool: no ops -> total stays 0");
    CK_EQ(dma_pool_destroy(p), 0, "pool: empty pool destroys without the board");
    CK_EQ(s_pool_free_n, 0u, "pool: nothing extra was freed");

    /* ⑨ 板级分配失败：同样 NULL + sentinel，且不占块表 */
    (void)arkrtos_ldrv_dma_set_ops(&s_pool_dma_ops);
    p = dma_pool_create("pfail", &dev, 16u, 1u, 0u);
    s_pool_alloc_fail = 1;
    s_pool_alloc_n = 0u;
    ha = (dma_addr_t)0;
    CK_PTR_EQ(dma_pool_alloc(p, GFP_KERNEL, &ha), (void *)0,
              "pool: board failure -> alloc is NULL");
    CK_EQ(ha, DMA_MAPPING_ERROR, "pool: board failure -> sentinel handle");
    CK_EQ(arkrtos_ldrv_dma_pool_total(p), 0u, "pool: board failure -> total stays 0");
    CK_EQ(arkrtos_ldrv_dma_pool_live(p), 0u, "pool: board failure -> live stays 0");
    s_pool_alloc_fail = 0;
    CK_EQ(dma_pool_destroy(p), 0, "pool: failed pool destroys cleanly");

    /* ⑩ 池表满：第 9 个响亮失败，不偷表项 */
    for (i = 0u; i < 8u; i++) {
        fill[i] = dma_pool_create("fill", &dev, 16u, 1u, 0u);
        CK_PTR_EQ(fill[i] != (struct dma_pool *)0, 1, "pool: fill slot created");
    }
    over = dma_pool_create("over", &dev, 16u, 1u, 0u);
    CK_PTR_EQ(over, (struct dma_pool *)0, "pool: table full -> NULL");
    for (i = 0u; i < 8u; i++) {
        CK_EQ(dma_pool_destroy(fill[i]), 0, "pool: fill slot destroyed");
    }
    over = dma_pool_create("again", &dev, 16u, 1u, 0u);
    CK_PTR_EQ(over != (struct dma_pool *)0, 1,
              "pool: freed table slot is reusable again");
    CK_EQ(dma_pool_destroy(over), 0, "pool: last pool destroyed");

    /* ⑪ dmam 池：登记表 2 项，销毁/卸载时强制退回活跃块并计数 */
    CK_EQ(arkrtos_ldrv_dma_pool_forced(), 0u, "dmam pool: no forced frees yet");
    CK_PTR_EQ(dmam_pool_create("d", (struct device *)0, 16u, 4u, 0u),
              (struct dma_pool *)0, "dmam pool: NULL dev -> NULL");
    CK_PTR_EQ(dmam_pool_create((const char *)0, &dev, 16u, 4u, 0u),
              (struct dma_pool *)0, "dmam pool: NULL name -> NULL");
    CK_PTR_EQ(dmam_pool_create("bad", &dev, 16u, 3u, 0u),
              (struct dma_pool *)0, "dmam pool: bad align -> NULL");
    CK_EQ(dev.res_pool_used, 0u, "dmam pool: rejected creates do not register");
    p = dmam_pool_create("d0", &dev, 16u, 4u, 0u);
    CK_PTR_EQ(p != (struct dma_pool *)0, 1, "dmam pool: first pool created");
    CK_EQ(dev.res_pool_used, 1u, "dmam pool: first pool registered");
    fill[0] = dmam_pool_create("d1", &dev, 16u, 1u, 0u);
    CK_PTR_EQ(fill[0] != (struct dma_pool *)0, 1, "dmam pool: second pool created");
    CK_EQ(dev.res_pool_used, 2u, "dmam pool: two pools registered");
    CK_PTR_EQ(dmam_pool_create("d2", &dev, 16u, 1u, 0u), (struct dma_pool *)0,
              "dmam pool: registration table full -> NULL");
    CK_EQ(dev.res_pool_used, 2u, "dmam pool: table full keeps both entries");

    /* 活跃块未放就销毁：强收一块、登记摘掉、块表归还 */
    s_pool_free_n = 0u;
    ha = DMA_MAPPING_ERROR;
    a = dma_pool_alloc(p, GFP_KERNEL, &ha);
    CK_PTR_EQ(a != (void *)0, 1, "dmam pool: block allocated");
    CK_EQ(dma_pool_destroy(p), -EBUSY, "dmam pool: raw destroy refuses while busy");
    CK_EQ(arkrtos_ldrv_dma_pool_forced(), 0u, "dmam pool: raw destroy forces nothing");
    dmam_pool_destroy(p);
    CK_EQ(arkrtos_ldrv_dma_pool_forced(), 1u, "dmam pool: forced free counted");
    CK_EQ(s_pool_free_n, 1u, "dmam pool: live block returned to the board");
    CK_EQ(dev.res_pool_used, 1u, "dmam pool: explicit destroy unregistered");

    /* 剩下的池留一块活跃块，由设备卸载整池收回 */
    b = dma_pool_alloc(fill[0], GFP_KERNEL, &hb);
    CK_PTR_EQ(b != (void *)0, 1, "dmam pool: second pool serves a block");
    s_pool_free_n = 0u;
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(dev.res_pool_used, 0u, "dmam pool: release_all drained the pool table");
    CK_EQ(arkrtos_ldrv_dma_pool_forced(), 2u, "dmam pool: second forced free counted");
    CK_EQ(s_pool_free_n, 1u, "dmam pool: release_all returned the live block once");
    (void)arkrtos_ldrv_dma_set_ops((const struct arkrtos_ldrv_dma_ops *)0);
}

/* ------------------------------------------------------------------
 * 六点五五、gpiod 数组 / 硬件防抖 / gpio-hog
 * ------------------------------------------------------------------ */
static const u32 s_arr_two[4]   = { 1u, 0u, 2u, 1u };    /* 两个描述符 */
static const u32 s_arr_bad[4]   = { 1u, 0u, 999u, 0u };  /* 第二个编号越界 */
static const u32 s_hog_lines[4] = { 2u, 0u, 5u, 1u };    /* offset 2 高、5 active-low */
static const u32 s_hog_oob[2]   = { 9u, 0u };            /* 越界 offset */
static const u32 s_one[1]       = { 1u };

static const struct ldrv_property s_arr_props[] = {
    { "gpios",        16u, s_arr_two },
    { "badarr-gpios", 16u, s_arr_bad },
    ARK_LDRV_PROP_END
};
static const struct device_node s_arr_np = {
    "arr-test", "ark,arr-test", s_arr_props, 2u, 2u
};

/* hog：控制器节点上的属性（静态表没有子节点遍历，见 consumer.h 注释） */
static const struct ldrv_property s_hog_props[] = {
    { "gpio-hog",    4u, s_one },
    { "gpios",       16u, s_hog_lines },
    { "output-high", 4u, s_one },
    ARK_LDRV_PROP_END
};
static const struct device_node s_hog_np = {
    "hog-test", "ark,hog-test", s_hog_props, 3u, 3u
};

static const struct ldrv_property s_hog_oob_props[] = {
    { "gpio-hog",    4u, s_one },
    { "gpios",       8u,  s_hog_oob },
    { "output-low",  4u, s_one },
    ARK_LDRV_PROP_END
};
static const struct device_node s_hog_oob_np = {
    "hog-oob", "ark,hog-oob", s_hog_oob_props, 3u, 4u
};

static const struct ldrv_property s_hog_nodir_props[] = {
    { "gpio-hog", 4u, s_one },
    { "gpios",    8u, s_hog_lines },
    ARK_LDRV_PROP_END
};
static const struct device_node s_hog_nodir_np = {
    "hog-nodir", "ark,hog-nodir", s_hog_nodir_props, 2u, 5u
};

static int   s_db_calls;
static uint32 s_db_gpio;
static uint32 s_db_usec;

static int32 fake_debounce(uint32 gpio, uint32 usec)
{
    s_db_calls++;
    s_db_gpio = gpio;
    s_db_usec = usec;
    return (usec == 0xFFFFFFFFu) ? -EINVAL : 0;
}

static void test_gpiod_ext(void)
{
    static struct fake_gpio ga;
    static struct fake_gpio gh;
    static struct device dev;
    static struct device hogdev;
    static struct device hogbad;
    struct gpio_descs *arr;
    struct gpio_desc *d;
    arkrtos_ldrv_stats_t st;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before gpiod-ext tests");
    fill_fake(&ga, "arr-a", 0, 32);
    CK_EQ(gpiochip_add_data(&ga.chip, 0), 0, "ext: add chip");
    memset(&dev, 0, sizeof(dev));
    dev.init_name = "arr-dev";
    dev.of_node = &s_arr_np;

    /* --- 数组：一次取到全部描述符 --- */
    CK_EQ(gpiod_count(&dev, (const char *)0), 2, "array: count=2");
    arr = gpiod_get_array(&dev, (const char *)0, GPIOD_ASIS);
    ck(!IS_ERR(arr), "gpiod_get_array ok");
    if (!IS_ERR(arr)) {
        CK_EQ(arr->ndescs, 2u, "array: ndescs=2");
        ck(arr->desc[0] != (struct gpio_desc *)0, "array: desc[0] present");
        ck(arr->desc[1] != (struct gpio_desc *)0, "array: desc[1] present");
        CK_EQ(gpiod_is_active_low(arr->desc[0]), 0, "array: [0] active high");
        CK_EQ(gpiod_is_active_low(arr->desc[1]), 1, "array: [1] active low");
        CK_EQ(arkrtos_ldrv_stats(&st), 0, "array stats");
        CK_EQ(st.requests, 2u, "array: two lines requested");
        gpiod_put_array(arr);
        CK_EQ(arkrtos_ldrv_stats(&st), 0, "array stats after put");
        CK_EQ(st.requests, 0u, "put_array released every line");
    }

    /* --- 半途失败：整个数组回卷，一条线都不留 --- */
    CK_EQ((long)PTR_ERR(gpiod_get_array(&dev, "badarr", GPIOD_ASIS)), -ENODEV,
          "array: invalid cell -> -ENODEV");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "array bad stats");
    CK_EQ(st.requests, 0u, "array: first element unwound on failure");
    CK_EQ(gpio_request(1u, "probe"), 0, "array: line 1 really free after unwind");
    gpio_free(1u);
    CK_EQ((long)PTR_ERR(gpiod_get_array(&dev, "absent", GPIOD_ASIS)), -ENOENT,
          "array: missing property -> -ENOENT");
    CK_EQ((long)PTR_ERR(gpiod_get_array((struct device *)0, (const char *)0, GPIOD_ASIS)),
          -EINVAL, "array: null dev -> -EINVAL");

    /* --- devm 数组：卸载时整组退回 --- */
    arr = devm_gpiod_get_array(&dev, (const char *)0, GPIOD_OUT_HIGH);
    ck(!IS_ERR(arr), "devm_gpiod_get_array ok");
    CK_EQ(dev.res_gpiod_arr_used, 1u, "devm array recorded");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "devm array stats");
    CK_EQ(st.requests, 2u, "devm array requested both lines");
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(dev.res_gpiod_arr_used, 0u, "devm array slot released");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "devm array stats after release");
    CK_EQ(st.requests, 0u, "devm array released both lines");
    arr = devm_gpiod_get_array(&dev, (const char *)0, GPIOD_ASIS);
    ck(!IS_ERR(arr), "devm array again");
    devm_gpiod_put_array(&dev, arr);
    CK_EQ(dev.res_gpiod_arr_used, 0u, "devm_gpiod_put_array drops registration");

    /* --- 硬件防抖：没有板级钩子就 -ENOTSUP --- */
    d = gpiod_get(&dev, (const char *)0, GPIOD_ASIS);
    ck(!IS_ERR(d), "debounce: get desc");
    CK_EQ(gpiod_set_debounce(d, 1000u), -ENOTSUP, "debounce: no hook -> -ENOTSUP");
    arkrtos_ldrv_gpio_debounce_set_apply(fake_debounce);
    CK_EQ(gpiod_set_debounce(d, 1000u), 0, "debounce: hook accepted 1000us");
    CK_EQ(s_db_calls, 1, "debounce: hook called once");
    CK_EQ(s_db_gpio, 1u, "debounce: hook saw gpio 1");
    CK_EQ(s_db_usec, 1000u, "debounce: hook saw 1000us");
    CK_EQ(gpiod_set_debounce(d, 0u), 0, "debounce: 0 disables");
    CK_EQ(s_db_usec, 0u, "debounce: hook saw 0");
    CK_EQ(gpiod_set_debounce(d, 0xFFFFFFFFu), -EINVAL, "debounce: hook rejects");
    CK_EQ(gpiod_set_debounce((struct gpio_desc *)0, 1000u), -EBADF,
          "debounce: null desc -> -EBADF");
    arkrtos_ldrv_gpio_debounce_set_apply((arkrtos_ldrv_gpio_debounce_fn)0);
    CK_EQ(gpiod_set_debounce(d, 1000u), -ENOTSUP, "debounce: hook removed -> -ENOTSUP");
    gpiod_put(d);

    /* --- gpio-hog：chip 注册时由核心自动申请并锁方向/电平 --- */
    fill_fake(&gh, "hog-ch", 64, 8);
    memset(&hogdev, 0, sizeof(hogdev));
    hogdev.init_name = "hog-dev";
    hogdev.of_node = &s_hog_np;
    gh.chip.parent = &hogdev;
    CK_EQ(gpiochip_add_data(&gh.chip, 0), 0, "hog: chip add with hog config");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "hog stats");
    CK_EQ(st.requests, 2u, "hog: both lines requested automatically");
    CK_EQ(gh.gdir[2], 0u, "hog: offset 2 driven as output");
    CK_EQ(gh.dr[2], 1u, "hog: output-high drives raw 1");
    CK_EQ(gh.gdir[5], 0u, "hog: offset 5 driven as output");
    CK_EQ(gh.dr[5], 0u, "hog: active-low + output-high drives raw 0");
    CK_EQ(gpio_get_direction(66u), 0, "hog: line 66 output through gpiolib");
    gpiochip_remove(&gh.chip);
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "hog stats after remove");
    CK_EQ(st.requests, 0u, "hog: requests cleared with chip");

    /* 越界 offset：整条 hog 回卷，chip 也不留 */
    fill_fake(&gh, "hog-oob", 64, 8);
    memset(&hogbad, 0, sizeof(hogbad));
    hogbad.init_name = "hog-oob-dev";
    hogbad.of_node = &s_hog_oob_np;
    gh.chip.parent = &hogbad;
    CK_EQ(gpiochip_add_data(&gh.chip, 0), -EINVAL, "hog: offset past ngpio -> -EINVAL");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "hog oob stats");
    /* 本用例前面已经挂了一个 32 线的假控制器，所以 chips 应为 1 —— 回卷的是
     * 这一只 hog 控制器，不是把别人的也数没了。 */
    CK_EQ(st.chips, 1u, "hog: chip registration rolled back");
    CK_EQ(gpio_is_valid(64), 0, "hog: rolled-back chip no longer owns 64..71");
    CK_EQ(st.requests, 0u, "hog: partial hog unwound");

    /* 方向属性缺失 / 两个方向：都不猜 */
    fill_fake(&gh, "hog-nodir", 64, 8);
    memset(&hogdev, 0, sizeof(hogdev));
    hogdev.init_name = "hog-nodir-dev";
    hogdev.of_node = &s_hog_nodir_np;
    gh.chip.parent = &hogdev;
    CK_EQ(gpiochip_add_data(&gh.chip, 0), -EINVAL, "hog: no direction -> -EINVAL");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "hog nodir stats");
    CK_EQ(st.chips, 1u, "hog: chip rolled back without direction");
    CK_EQ(gpio_is_valid(64), 0, "hog: nodir chip also unregistered");

    gpiochip_remove(&ga.chip);
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "gpiod-ext stats end");
    CK_EQ(st.requests, 0u, "no dangling requests after gpiod-ext");
}

/* ------------------------------------------------------------------
 * clk：句柄/引用计数/深度在 shim，速率与门控交板级 ops
 * ------------------------------------------------------------------ */
static struct device s_clk_dev;
static u32 s_clk_rate_hz = 0u;
static u32 s_clk_set_hz  = 0u;
static u32 s_clk_rate_calls = 0u;
static u32 s_clk_set_calls  = 0u;
static u32 s_clk_round_calls = 0u;
static struct device *s_clk_dev_seen = (struct device *)0;

static u32 fake_clk_rate(struct device *dev, const char *id)
{
    s_clk_rate_calls++;
    s_clk_dev_seen = dev;
    if (!id || strcmp(id, "gpio") != 0) {
        return 0u;   /* 不认识的时钟：0 = 不知道 */
    }
    return s_clk_rate_hz;
}

static int32 fake_clk_set(struct device *dev, const char *id, u32 hz)
{
    (void)dev;
    s_clk_set_calls++;
    if (!id || strcmp(id, "gpio") != 0) {
        return -ENODEV;
    }
    s_clk_set_hz = hz;
    s_clk_rate_hz = hz;
    return 0;
}

static int32 fake_clk_round(struct device *dev, const char *id, u32 hz, u32 *out)
{
    (void)dev;
    (void)id;
    s_clk_round_calls++;
    *out = (hz + 15u) & ~15u;   /* 假装按 16 Hz 取整 */
    return 0;
}

static const struct arkrtos_ldrv_clk_ops s_fake_clk_ops = {
    fake_clk_rate, fake_clk_set, fake_clk_round
};

static void test_clk(void)
{
    static struct device dev;
    struct clk *c;
    struct clk *c2;
    struct clk *pool[4];
    arkrtos_ldrv_clk_stats_t a;
    arkrtos_ldrv_clk_stats_t b;
    u32 i;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before clk tests");
    memset(&dev, 0, sizeof(dev));
    dev.init_name = "clk-test";
    memset(&s_clk_dev, 0, sizeof(s_clk_dev));
    s_clk_dev.init_name = "clk-board";
    (void)arkrtos_ldrv_clk_set_ops((const struct arkrtos_ldrv_clk_ops *)0);

    /* --- ① 参数关：不猜 --- */
    ck(IS_ERR(clk_get((struct device *)0, "gpio")), "clk_get(NULL dev) -> ERR");
    ck(IS_ERR(clk_get(&dev, (const char *)0)), "clk_get(NULL id) -> ERR");
    ck(IS_ERR(clk_get(&dev, "this-name-is-way-too-long")),
       "clk_get(long id) -> ERR (no silent truncation)");
    CK_EQ(clk_set_rate((struct clk *)0, 1000u), -EINVAL, "clk_set_rate(NULL) -> -EINVAL");
    CK_EQ(clk_round_rate((struct clk *)0, 1000u), -EINVAL, "clk_round_rate(NULL) -> -EINVAL");
    CK_EQ(clk_prepare((struct clk *)0), -EINVAL, "clk_prepare(NULL) -> -EINVAL");
    CK_EQ(clk_enable((struct clk *)0), -EINVAL, "clk_enable(NULL) -> -EINVAL");
    CK_EQ(clk_is_enabled((struct clk *)0), 0, "clk_is_enabled(NULL) = 0");
    ck(clk_get_name((const struct clk *)0) == (const char *)0,
       "clk_get_name(NULL) = NULL");
    clk_put((struct clk *)0);   /* 不崩、不记 */

    /* --- ② 没有板级 ops：速率不知道、设频/取整响亮失败 --- */
    CK_EQ(arkrtos_ldrv_clk_stats(&a), 0, "clk stats");
    c = clk_get(&dev, "gpio");
    ck(!IS_ERR(c), "clk_get without ops still hands out a handle");
    ck(strcmp(clk_get_name(c), "gpio") == 0, "clk name kept");
    CK_EQ(clk_get_rate(c), 0u, "no ops: rate 0 (unknown)");
    CK_EQ(clk_set_rate(c, 48000000u), -ENOTSUP, "no ops: set_rate -> -ENOTSUP");
    CK_EQ(clk_round_rate(c, 48000000u), -ENOTSUP, "no ops: round_rate -> -ENOTSUP");
    CK_EQ(arkrtos_ldrv_clk_stats(&b), 0, "clk stats b");
    CK_EQ(b.set_rates - a.set_rates, 1u, "set_rate counted even when refused");
    CK_EQ(b.round_rates - a.round_rates, 1u, "round_rate counted even when refused");

    /* --- ③ prepare/enable 深度：不平衡只记账，不改状态 --- */
    CK_EQ(clk_prepare_enable(c), 0, "prepare_enable");
    CK_EQ(clk_is_enabled(c), 1, "enabled after prepare_enable");
    CK_EQ(clk_prepare(c), 0, "prepare again (depth 2)");
    clk_disable(c);
    CK_EQ(clk_is_enabled(c), 0, "one disable takes enable depth to 0");
    CK_EQ(arkrtos_ldrv_clk_stats(&a), 0, "clk stats a2");
    clk_disable(c);              /* 多关一次 */
    clk_unprepare(c);
    clk_unprepare(c);
    clk_unprepare(c);            /* 多 unprepare 一次 */
    CK_EQ(arkrtos_ldrv_clk_stats(&b), 0, "clk stats b2");
    CK_EQ(b.unbalanced - a.unbalanced, 2u,
          "two unbalanced calls counted (extra disable + extra unprepare)");
    /* prepare 深度确实下来了：再来一轮仍从 0 起算 */
    CK_EQ(clk_prepare_enable(c), 0, "prepare_enable after unbalanced");
    CK_EQ(clk_is_enabled(c), 1, "enabled again");
    clk_disable_unprepare(c);

    /* --- ④ 同一 (dev,id) 复用句柄，引用计数归零才回收 --- */
    clk_put(c);
    c = clk_get(&dev, "gpio");
    c2 = clk_get(&dev, "gpio");
    CK_PTR_EQ(c, c2, "same (dev,id) returns the same handle");
    clk_put(c2);
    clk_put(c);
    c2 = clk_get(&dev, "gpio");
    ck(!IS_ERR(c2), "slot reusable after refcount hits 0");
    CK_PTR_EQ(c, c2, "reused slot is the same storage");
    clk_put(c2);

    /* --- ⑤ 句柄池满：4 个，第 5 个 -ENOMEM；放掉后可再用 --- */
    CK_EQ(arkrtos_ldrv_clk_stats(&a), 0, "clk stats a3");
    for (i = 0u; i < 4u; i++) {
        char name[8];
        name[0] = 'c';
        name[1] = (char)('0' + (char)i);
        name[2] = '\0';
        pool[i] = clk_get(&dev, name);
        ck(!IS_ERR(pool[i]), "clk pool slot allocated");
    }
    c = clk_get(&dev, "extra");
    CK_EQ(IS_ERR(c) ? (int)PTR_ERR(c) : 0, -ENOMEM, "5th clk_get -> -ENOMEM");
    CK_EQ(arkrtos_ldrv_clk_stats(&b), 0, "clk stats b3");
    CK_EQ(b.exhausted - a.exhausted, 1u, "exhaustion counted");
    for (i = 0u; i < 4u; i++) {
        clk_put(pool[i]);
    }
    c = clk_get(&dev, "extra");
    ck(!IS_ERR(c), "slot reusable after pool release");
    clk_put(c);

    /* --- ⑥ 装板级 ops：速率/设频/取整都由板级回答 --- */
    s_clk_rate_hz = 24000000u;
    s_clk_set_hz = 0u;
    s_clk_rate_calls = 0u;
    s_clk_set_calls = 0u;
    s_clk_round_calls = 0u;
    (void)arkrtos_ldrv_clk_set_ops(&s_fake_clk_ops);
    c = clk_get(&s_clk_dev, "gpio");
    ck(!IS_ERR(c), "clk_get with ops");
    CK_EQ(clk_get_rate(c), 24000000u, "rate comes from the board");
    CK_PTR_EQ(s_clk_dev_seen, &s_clk_dev, "clk ops got the handle's device");
    CK_EQ(clk_set_rate(c, 48000000u), 0, "set_rate accepted");
    CK_EQ(s_clk_set_calls, 1u, "board set_rate called once");
    CK_EQ(s_clk_set_hz, 48000000u, "board saw the requested rate");
    CK_EQ(clk_get_rate(c), 48000000u, "rate reflects the board's change");
    CK_EQ(clk_round_rate(c, 1000u), 1008, "round_rate goes through the board");
    CK_EQ(s_clk_round_calls, 1u, "board round_rate called once");
    /* 板级不认的 id：rate 0、set_rate -ENODEV（板级自己的 errno 原样透传） */
    c2 = clk_get(&s_clk_dev, "uart");
    ck(!IS_ERR(c2), "clk_get for unknown clock still succeeds (board decides)");
    CK_EQ(clk_get_rate(c2), 0u, "unknown clock: rate 0");
    CK_EQ(clk_set_rate(c2, 115200u), -ENODEV, "board errno passed through");
    /* 可选时钟：板级不认识 -> NULL（不是错误） */
    ck(devm_clk_get_optional(&dev, "uart") == (struct clk *)0,
       "devm_clk_get_optional: unknown clock -> NULL");
    CK_EQ(dev.res_clk_used, 0u, "unknown optional clock registers nothing");
    ck(!IS_ERR(devm_clk_get_optional(&dev, "gpio")),
       "optional known clock -> handle");
    CK_EQ(dev.res_clk_used, 1u, "optional known clock registered");
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(dev.res_clk_used, 0u, "optional registration released");
    clk_put(c2);
    clk_put(c);

    /* --- ⑦ devm：卸载时自动 clk_put，且不重复放 --- */
    CK_EQ(arkrtos_ldrv_clk_stats(&a), 0, "clk stats a4");
    c = devm_clk_get(&dev, "gpio");
    ck(!IS_ERR(c), "devm_clk_get");
    CK_EQ(dev.res_clk_used, 1u, "devm_clk_get registered");
    /* 同一个时钟再 devm 一次：每次调用都占一行（每次都多一层引用），
     * 卸载时逐行 put，引用才归零。 */
    c2 = devm_clk_get(&dev, "gpio");
    CK_PTR_EQ(c, c2, "devm_clk_get twice -> same handle");
    CK_EQ(dev.res_clk_used, 2u, "second devm_clk_get adds its own row");
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(dev.res_clk_used, 0u, "release_all drops clk registrations");
    CK_EQ(arkrtos_ldrv_clk_stats(&b), 0, "clk stats b4");
    CK_EQ(b.puts - a.puts, 2u, "release_all put both references");
    /* 引用确实归零：句柄槽被释放，池子空出来（否则第 5 个会 -ENOMEM） */
    {
        struct clk *x = clk_get(&dev, "fresh");
        ck(!IS_ERR(x), "handle released after release_all");
        clk_put(x);
    }

    /* --- ⑧ 登记表满：2 行，第 3 个不同时钟 -> -ENOMEM 且回收句柄 --- */
    {
        struct clk *x = devm_clk_get(&dev, "gpio");
        struct clk *y = devm_clk_get(&dev, "perclk");
        struct clk *z;
        ck(!IS_ERR(x) && !IS_ERR(y), "two devm clocks fit");
        CK_EQ(dev.res_clk_used, 2u, "two rows used");
        z = devm_clk_get(&dev, "uart");
        CK_EQ(IS_ERR(z) ? (int)PTR_ERR(z) : 0, -ENOMEM,
              "third distinct devm clock -> -ENOMEM");
        arkrtos_ldrv_devres_release_all(&dev);
        CK_EQ(dev.res_clk_used, 0u, "clk rows cleared");
        c = clk_get(&dev, "uart");   /* 表满时被回收的句柄不能泄进池子 */
        ck(!IS_ERR(c), "rejected devm clock handle was released");
        clk_put(c);
    }

    (void)arkrtos_ldrv_clk_set_ops((const struct arkrtos_ldrv_clk_ops *)0);
    c = clk_get(&dev, "gpio");
    CK_EQ(clk_get_rate(c), 0u, "ops removed: rate back to 0");
    clk_put(c);
    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(dev.res_clk_used, 0u, "final clk rows cleared");
}

/* ------------------------------------------------------------------
 * sysfs 属性表
 * @details 验的是「属性的语义」而不是「结构体填对了」：
 *            - 同名冲突 -EEXIST、表满 -ENOSPC、名字装不下 -ENAMETOOLONG；
 *            - 分组前缀 + 建组中途失败整组回卷（不留半个接口）；
 *            - 按名派发 show/store，mode 判 -EACCES，没回调 -EIO，没名字 -ENOENT；
 *            - show 拿到的是 4 KiB 页（按 PAGESIZE 写的 show 不能把小缓冲写穿），
 *              sysfs_emit 超过一页可见地截断，sysfs_emit_at 偏移越界写 0 字节；
 *            - devm 登记的表满与卸载回卷，以及「没经 devm 的属性」在卸载时
 *              被丢掉并计数（驱动忘摘的证据）。
 * ------------------------------------------------------------------ */
static u32 s_sysfs_value;
static u32 s_sysfs_stores;

/* 宿主侧的最小字符串比较（不借 libc 的 strcmp：用例验的是「内容逐字节
 * 相同」，自己写一行比引一个依赖更直白）。 */
static int st_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (*a == *b);
}

static ssize_t val_show(struct device *dev, struct device_attribute *attr,
                        char *buf)
{
    (void)dev;
    (void)attr;
    return sysfs_emit(buf, "%u\n", s_sysfs_value);
}

static ssize_t val_store(struct device *dev, struct device_attribute *attr,
                         const char *buf, size_t count)
{
    u32 v = 0u;
    size_t i;

    (void)dev;
    (void)attr;
    if (count == 0u || buf[0] == 'x') {
        return -EINVAL;
    }
    for (i = 0u; i < count; i++) {
        if (buf[i] < '0' || buf[i] > '9') {
            break;
        }
        v = (v * 10u) + (u32)(buf[i] - '0');
    }
    s_sysfs_value = v;
    s_sysfs_stores++;
    return (ssize_t)count;
}

static ssize_t cnt_show(struct device *dev, struct device_attribute *attr,
                        char *buf)
{
    (void)dev;
    (void)attr;
    return sysfs_emit(buf, "%u\n", s_sysfs_stores);
}

static ssize_t kick_store(struct device *dev, struct device_attribute *attr,
                          const char *buf, size_t count)
{
    (void)dev;
    (void)attr;
    (void)buf;
    s_sysfs_stores++;
    return (ssize_t)count;
}

static DEVICE_ATTR_RW(val);
static DEVICE_ATTR_RO(cnt);
static DEVICE_ATTR_WO(kick);
/* mode 0644 但没 store：写必须是 -EIO（Linux dev_attr_store 同口径），
 * 而不是「静默成功」。 */
static DEVICE_ATTR(broken, 0644, val_show, (ldrv_attr_store_fn)0);
/* 名字装不下 32 字节：建属性必须响亮失败，不截断（截断会让两个属性撞名）。 */
static struct device_attribute long_attr =
    __ATTR(a_very_long_attribute_name_that_overflows_the_table, 0444,
           val_show, (ldrv_attr_store_fn)0);

static struct attribute *demo_attrs[] = {
    &dev_attr_val.attr,
    &dev_attr_cnt.attr,
    NULL,
};
static const struct attribute_group demo_grp = { "demo", demo_attrs };

static struct attribute *g2_attrs[] = {
    &dev_attr_kick.attr,
    &dev_attr_val.attr,
    NULL,
};
static const struct attribute_group g2_grp = { "g2", g2_attrs };

static void test_sysfs(void)
{
    static struct device dev;
    char buf[64];
    int n;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before sysfs tests");
    memset(&dev, 0, sizeof(dev));
    dev.init_name = "sysfs-test";
    s_sysfs_value = 0u;
    s_sysfs_stores = 0u;

    /* --- ① 建/查/摘单个属性 --- */
    CK_EQ(sysfs_create_file(&dev, &dev_attr_broken.attr), 0,
          "create single attribute");
    CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 1u, "one attribute registered");
    ck(st_eq(arkrtos_ldrv_sysfs_name(&dev, 0u), "broken"),
       "registered name is the attribute name");
    CK_EQ(sysfs_create_file(&dev, &dev_attr_broken.attr), -EEXIST,
          "duplicate name -> -EEXIST");
    CK_EQ(sysfs_create_file(&dev, (const struct attribute *)0), -EINVAL,
          "NULL attribute -> -EINVAL");
    CK_EQ(sysfs_create_file(&dev, &long_attr.attr), -ENAMETOOLONG,
          "name longer than the table -> -ENAMETOOLONG");
    sysfs_remove_file(&dev, &dev_attr_broken.attr);
    CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 0u, "remove leaves the table empty");
    sysfs_remove_file(&dev, &dev_attr_broken.attr);   /* 幂等：Linux 容忍 */
    CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 0u, "double remove is a no-op");

    /* --- ② 分组前缀与建组中途失败的回卷 --- */
    CK_EQ(sysfs_create_group(&dev, &demo_grp), 0, "create group");
    CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 2u, "group created both attributes");
    ck(st_eq(arkrtos_ldrv_sysfs_name(&dev, 0u), "demo.val"),
       "group prefix applied to the first attribute");
    ck(st_eq(arkrtos_ldrv_sysfs_name(&dev, 1u), "demo.cnt"),
       "group prefix applied to the second attribute");
    /* 先占掉 "g2.val"，再建 g2 组：第二个属性冲突 → 第一个必须回卷。 */
    CK_EQ(sysfs_create_file(&dev, &dev_attr_val.attr), 0,
          "plain attribute 'val' registered");
    CK_EQ(sysfs_create_file(&dev, &dev_attr_broken.attr), 0,
          "placeholder attribute registered");
    sysfs_remove_file(&dev, &dev_attr_broken.attr);
    {
        /* 直接把 "g2.val" 先建上：用同一份静态属性 + 手动拼名不方便，
         * 所以建一次 g2 组再摘掉第二个，留下 "g2.kick"；这里改用真正
         * 的冲突路径：先建 g2 组，再建一遍 → -EEXIST，且表不变。 */
        CK_EQ(sysfs_create_group(&dev, &g2_grp), 0, "create second group");
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 5u, "five attributes now");
        CK_EQ(sysfs_create_group(&dev, &g2_grp), -EEXIST,
              "duplicate group -> -EEXIST");
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 5u,
              "failed group left the table untouched");
        sysfs_remove_group(&dev, &g2_grp);
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 3u,
              "remove_group drops only its own attributes");
    }
    sysfs_remove_group(&dev, &demo_grp);
    sysfs_remove_file(&dev, &dev_attr_val.attr);
    CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 0u, "all attributes removed");

    /* --- ③ 按名派发：读写、权限、缺回调、缺名字 --- */
    CK_EQ(sysfs_create_group(&dev, &demo_grp), 0, "group back for dispatch");
    CK_EQ(device_create_file(&dev, &dev_attr_kick), 0, "device_create_file");
    n = arkrtos_ldrv_sysfs_read(&dev, "demo.val", buf, sizeof(buf));
    CK_EQ(n, 2, "read returns the show length");
    ck(st_eq(buf, "0\n"), "read content comes from the show callback");
    CK_EQ(arkrtos_ldrv_sysfs_write(&dev, "demo.val", "123", 3u), 3,
          "write returns the count");
    CK_EQ(s_sysfs_value, 123u, "store callback saw the value");
    n = arkrtos_ldrv_sysfs_read(&dev, "demo.val", buf, sizeof(buf));
    CK_EQ(n, 4, "read back the stored value");
    ck(st_eq(buf, "123\n"), "stored value round-trips through the page");
    CK_EQ(arkrtos_ldrv_sysfs_write(&dev, "demo.val", "x", 1u), -EINVAL,
          "store error is propagated");
    CK_EQ(arkrtos_ldrv_sysfs_write(&dev, "demo.cnt", "1", 1u), -EACCES,
          "write to a read-only attribute -> -EACCES");
    CK_EQ(arkrtos_ldrv_sysfs_read(&dev, "kick", buf, sizeof(buf)), -EACCES,
          "read of a write-only attribute -> -EACCES");
    CK_EQ(arkrtos_ldrv_sysfs_read(&dev, "nope", buf, sizeof(buf)), -ENOENT,
          "unknown name -> -ENOENT");
    CK_EQ(arkrtos_ldrv_sysfs_write(&dev, "nope", "1", 1u), -ENOENT,
          "unknown name on write -> -ENOENT");
    CK_EQ(arkrtos_ldrv_sysfs_read(&dev, "demo.val", buf, 1u), -EINVAL,
          "buffer too small -> -EINVAL");
    n = arkrtos_ldrv_sysfs_read(&dev, "demo.val", buf, 3u);
    CK_EQ(n, 2, "short buffer truncates visibly");
    ck(st_eq(buf, "12"), "truncated read keeps the prefix");

    /* 缺 show / 缺 store：-EIO（不是 -ENOSYS，也不是「静默成功」） */
    {
        static struct device dev2;

        memset(&dev2, 0, sizeof(dev2));
        dev2.init_name = "sysfs-eio";
        CK_EQ(sysfs_create_file(&dev2, &dev_attr_broken.attr), 0,
              "broken attribute registered");
        CK_EQ(arkrtos_ldrv_sysfs_write(&dev2, "broken", "1", 1u), -EIO,
              "missing store -> -EIO");
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev2), 1u, "entry still registered");
        arkrtos_ldrv_devres_release_all(&dev2);
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev2), 0u, "teardown drops it");
    }

    /* --- ④ sysfs_emit / sysfs_emit_at / sysfs_streq --- */
    {
        /* sysfs_emit 的契约是「调用者给一页」（Linux 的 show 回调拿到的就是
         * PAGESIZE），所以要给它 4096 字节的缓冲，不能拿 64 字节的 buf 去试。 */
        static char page[ARK_SYSFS_PAGE_SIZE];
        static char big[5000];
        u32 i;

        n = sysfs_emit(page, "%u/%s/%08x", 7u, "abc", 0x20u);
        CK_EQ(n, 14, "sysfs_emit length");
        ck(st_eq(page, "7/abc/00000020"), "sysfs_emit formatting");
        for (i = 0u; i < sizeof(big) - 1u; i++) {
            big[i] = 'a';
        }
        big[sizeof(big) - 1u] = '\0';
        n = sysfs_emit(page, "%s", big);
        CK_EQ(n, (int)(ARK_SYSFS_PAGE_SIZE - 1u),
              "sysfs_emit truncates at one page - 1");
        CK_EQ((u32)page[ARK_SYSFS_PAGE_SIZE - 1u], 0u,
              "truncated page is NUL-terminated");
        CK_EQ(sysfs_emit_at(page, (int)ARK_SYSFS_PAGE_SIZE, "x"), 0,
              "sysfs_emit_at past the page writes nothing");
        CK_EQ(sysfs_emit_at(page, -1, "x"), 0,
              "sysfs_emit_at negative offset writes nothing");
        n = sysfs_emit_at(page, 3, "%d", 42);
        CK_EQ(n, 2, "sysfs_emit_at length");
        ck(st_eq(&page[3], "42"), "sysfs_emit_at writes at the offset");
        ck(sysfs_streq("abc", "abc"), "streq: identical");
        ck(sysfs_streq("abc", "abc\n"), "streq: one trailing newline");
        ck(!sysfs_streq("abc", "abc\n\n"), "streq: two newlines differ");
        ck(!sysfs_streq("abc", "ab"), "streq: prefix is not equal");
        ck(sysfs_streq("", ""), "streq: empty strings");
        ck(sysfs_streq("", "\n"), "streq: empty vs newline");
        ck(!sysfs_streq("a", "A"), "streq: case sensitive");
    }

    /* --- ⑤ 表满与 devm 回卷 --- */
    {
        static struct device dev3;
        u32 i;

        memset(&dev3, 0, sizeof(dev3));
        dev3.init_name = "sysfs-full";
        /* 先只填到 7 格（表深 8），好让后面那个 2 属性的组「第一个进去、
         * 第二个表满」—— 这才是回卷路径，不是第一次就失败。 */
        for (i = 0u; i < ARK_LDRV_SYSFS_MAX - 1u; i++) {
            static struct device_attribute pad[ARK_LDRV_SYSFS_MAX];

            pad[i] = dev_attr_broken;
            pad[i].attr.name = "pad0";   /* 名字在下面按格改 */
            {
                static char names[ARK_LDRV_SYSFS_MAX][8];
                char d = (char)('0' + (char)i);

                names[i][0] = 'p';
                names[i][1] = 'a';
                names[i][2] = 'd';
                names[i][3] = d;
                names[i][4] = '\0';
                pad[i].attr.name = names[i];
            }
            CK_EQ(sysfs_create_file(&dev3, &pad[i].attr), 0,
                  "fill one attribute slot");
        }
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev3), ARK_LDRV_SYSFS_MAX - 1u,
              "seven of eight slots used");
        {
            static struct attribute_group half;
            static struct attribute *hattrs[3];

            hattrs[0] = &dev_attr_kick.attr;
            hattrs[1] = &dev_attr_cnt.attr;
            hattrs[2] = NULL;
            half.name = "half";
            half.attrs = hattrs;
            CK_EQ(sysfs_create_group(&dev3, &half), -ENOSPC,
                  "second attribute of the group hits a full table");
            CK_EQ(arkrtos_ldrv_sysfs_count(&dev3), ARK_LDRV_SYSFS_MAX - 1u,
                  "the group's first attribute was rolled back");
            CK_EQ(arkrtos_ldrv_sysfs_read(&dev3, "half.kick", buf,
                                          sizeof(buf)), -ENOENT,
                  "rolled-back attribute is not reachable");
        }
        CK_EQ(sysfs_create_file(&dev3, &dev_attr_cnt.attr), 0,
              "the last slot is still usable");
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev3), ARK_LDRV_SYSFS_MAX,
              "table is full");
        CK_EQ(sysfs_create_file(&dev3, &dev_attr_kick.attr), -ENOSPC,
              "table full -> -ENOSPC");
        {
            static struct attribute_group big;
            static struct attribute *battrs[3];

            battrs[0] = &dev_attr_kick.attr;
            battrs[1] = &dev_attr_cnt.attr;
            battrs[2] = NULL;
            big.name = "big";
            big.attrs = battrs;
            CK_EQ(sysfs_create_group(&dev3, &big), -ENOSPC,
                  "group hits the full table -> -ENOSPC");
            CK_EQ(arkrtos_ldrv_sysfs_count(&dev3), ARK_LDRV_SYSFS_MAX,
                  "a failed group leaves no partial attribute");
        }
        arkrtos_ldrv_devres_release_all(&dev3);
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev3), 0u, "teardown clears the table");
    }

    /* --- ⑥ devm 组：登记、卸载回卷、表满 --- */
    {
        static struct device dev4;

        memset(&dev4, 0, sizeof(dev4));
        dev4.init_name = "sysfs-devm";
        CK_EQ(devm_device_add_group(&dev4, &demo_grp), 0,
              "devm group registered");
        CK_EQ(dev4.res_sysfs_used, 1u, "one devm group row");
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev4), 2u, "group attributes exist");
        CK_EQ(devm_device_add_group(&dev4, &demo_grp), -EEXIST,
              "same devm group twice -> -EEXIST");
        CK_EQ(dev4.res_sysfs_used, 1u, "failed devm add left no row");
        CK_EQ(devm_device_add_group(&dev4, &g2_grp), 0, "second devm group");
        CK_EQ(dev4.res_sysfs_used, 2u, "two devm rows");
        CK_EQ(devm_device_add_group(&dev4, &demo_grp), -ENOSPC,
              "devm table full -> -ENOSPC");
        arkrtos_ldrv_devres_release_all(&dev4);
        CK_EQ(dev4.res_sysfs_used, 0u, "devres rows cleared");
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev4), 0u, "devm groups removed");
    }

    /* --- ⑦ 没经 devm 的属性在卸载时被丢掉并计数 --- */
    {
        static struct device dev5;
        u32 before = arkrtos_ldrv_sysfs_leftover();

        memset(&dev5, 0, sizeof(dev5));
        dev5.init_name = "sysfs-leftover";
        CK_EQ(sysfs_create_file(&dev5, &dev_attr_cnt.attr), 0,
              "non-devm attribute registered");
        arkrtos_ldrv_devres_release_all(&dev5);
        CK_EQ(arkrtos_ldrv_sysfs_leftover(), before + 1u,
              "leftover attribute is counted, not silently dropped");
        CK_EQ(arkrtos_ldrv_sysfs_count(&dev5), 0u,
              "leftover attribute is not reachable after teardown");
        CK_EQ(arkrtos_ldrv_sysfs_read(&dev5, "cnt", buf, sizeof(buf)),
              -ENOENT, "teardown makes the entry unreachable");
    }

    arkrtos_ldrv_devres_release_all(&dev);
    CK_EQ(arkrtos_ldrv_sysfs_count(&dev), 0u, "final teardown clears the table");
}

/* ------------------------------------------------------------------
 * debugfs：值表登记与按名读写（没有 /sys/kernel/debug）
 * ------------------------------------------------------------------ */
static void test_debugfs(void)
{
    struct dentry *dir;
    struct dentry *d2;
    struct dentry *v8;
    struct dentry *v16;
    struct dentry *v32;
    struct dentry *v64;
    struct dentry *xb8;
    struct dentry *xb16;
    struct dentry *xb32;
    struct dentry *xb64;
    struct dentry *bl;
    struct dentry *ro;
    struct dentry *wo;
    static u8   u8v   = 7u;
    static u16  u16v  = 0x1234u;
    static u32  u32v  = 4000000000u;
    static u64  u64v  = 0x1122334455667788ull;
    static u8   x8v   = 0xabu;
    static u16  x16v  = 0xbeefu;
    static u32  x32v  = 0xdeadbeefu;
    static u64  x64v  = 0x0011223344556677ull;
    static bool bv    = 1;
    char buf[64];
    arkrtos_ldrv_debugfs_stats_t st;
    int n;

    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before debugfs tests");

    /* --- ① 建目录、嵌套、重名、外来句柄、父非目录、坏参数 --- */
    dir = debugfs_create_dir("dbg", (struct dentry *)0);
    ck(dir != (struct dentry *)0, "create root debugfs dir");
    CK_EQ(arkrtos_ldrv_debugfs_count(), 1u, "one entry after root dir");
    ck(st_eq(arkrtos_ldrv_debugfs_name(0u), "dbg"), "root dir name");

    ck(debugfs_create_dir("dbg", (struct dentry *)0) == (struct dentry *)0,
       "duplicate dir -> NULL");
    v32 = debugfs_create_u32("count", 0644, dir, &u32v);
    ck(v32 != (struct dentry *)0, "create nested u32");
    ck(st_eq(arkrtos_ldrv_debugfs_name(1u), "dbg/count"),
       "parent prefix joined with '/'");

    /* 外来 dentry：不是本表里的句柄 → 拒绝并记账 */
    ck(debugfs_create_u32("evil", 0644, (struct dentry *)&st, &u32v) ==
           (struct dentry *)0, "foreign parent handle -> NULL");
    /* 父不是目录（是个值文件）→ -ENOTDIR 口径 */
    ck(debugfs_create_u32("under-val", 0644, v32, &u32v) ==
           (struct dentry *)0, "parent that is a value file -> NULL");
    /* 坏参数：空名、空值指针 */
    ck(debugfs_create_u32("", 0644, dir, &u32v) == (struct dentry *)0,
       "empty name -> NULL");
    ck(debugfs_create_u32("noval", 0644, dir, (u32 *)0) ==
           (struct dentry *)0, "NULL value pointer -> NULL");

    /* --- ② 各值类型的读格式 --- */
    v8  = debugfs_create_u8("u8", 0644, dir, &u8v);
    v16 = debugfs_create_u16("u16", 0644, dir, &u16v);
    v64 = debugfs_create_u64("u64", 0644, dir, &u64v);
    xb8 = debugfs_create_x8("x8", 0644, dir, &x8v);
    xb16 = debugfs_create_x16("x16", 0644, dir, &x16v);
    xb32 = debugfs_create_x32("x32", 0644, dir, &x32v);
    xb64 = debugfs_create_x64("x64", 0644, dir, &x64v);
    bl = debugfs_create_bool("bool", 0644, dir, &bv);
    ck(v8 && v16 && v64 && xb8 && xb16 && xb32 && xb64 && bl,
       "value files created");

    n = arkrtos_ldrv_debugfs_read("dbg/u8", buf, sizeof(buf));
    CK_EQ(n, 2, "u8 read length");
    ck(st_eq(buf, "7\n"), "u8 read is decimal");
    n = arkrtos_ldrv_debugfs_read("dbg/u16", buf, sizeof(buf));
    CK_EQ(n, 5, "u16 read length");
    ck(st_eq(buf, "4660\n"), "u16 read is decimal");
    n = arkrtos_ldrv_debugfs_read("dbg/count", buf, sizeof(buf));
    CK_EQ(n, 11, "u32 read length");
    ck(st_eq(buf, "4000000000\n"), "u32 read is decimal");
    n = arkrtos_ldrv_debugfs_read("dbg/u64", buf, sizeof(buf));
    CK_EQ(n, 20, "u64 read length");
    ck(st_eq(buf, "1234605616436508552\n"), "u64 read uses 64 bits");
    n = arkrtos_ldrv_debugfs_read("dbg/x8", buf, sizeof(buf));
    CK_EQ(n, 3, "x8 read length");
    ck(st_eq(buf, "ab\n"), "x8 read is zero-padded hex");
    n = arkrtos_ldrv_debugfs_read("dbg/x16", buf, sizeof(buf));
    CK_EQ(n, 5, "x16 read length");
    ck(st_eq(buf, "beef\n"), "x16 read is zero-padded hex");
    n = arkrtos_ldrv_debugfs_read("dbg/x32", buf, sizeof(buf));
    CK_EQ(n, 9, "x32 read length");
    ck(st_eq(buf, "deadbeef\n"), "x32 read is zero-padded hex");
    n = arkrtos_ldrv_debugfs_read("dbg/x64", buf, sizeof(buf));
    CK_EQ(n, 17, "x64 read length");
    ck(st_eq(buf, "0011223344556677\n"), "x64 read is zero-padded hex");
    n = arkrtos_ldrv_debugfs_read("dbg/bool", buf, sizeof(buf));
    CK_EQ(n, 2, "bool read length");
    ck(st_eq(buf, "Y\n"), "bool read is Y when set");
    bv = 0;
    n = arkrtos_ldrv_debugfs_read("dbg/bool", buf, sizeof(buf));
    ck(st_eq(buf, "N\n"), "bool read is N when clear");

    /* --- ③ 写：十进制、0x 前缀、换行容忍、溢出、非法 --- */
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/count", "123", 3u), 3,
          "write returns the count");
    CK_EQ(u32v, 123u, "u32 stored");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/count", "0x10", 4u), 4,
          "0x prefix accepted");
    CK_EQ(u32v, 16u, "hex value stored");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/count", "42\n", 3u), 3,
          "one trailing newline tolerated");
    CK_EQ(u32v, 42u, "newline stripped before parse");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/u8", "256", 3u), -ERANGE,
          "u8 overflow -> -ERANGE");
    CK_EQ(u8v, 7u, "u8 unchanged after overflow");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/u16", "0x1ffff", 7u), -ERANGE,
          "u16 overflow -> -ERANGE");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/count", "abc", 3u), -EINVAL,
          "non-numeric -> -EINVAL");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/count", "-1", 2u), -EINVAL,
          "negative -> -EINVAL");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/count", "", 0u), -EINVAL,
          "empty write -> -EINVAL");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/bool", "n", 1u), 1, "bool write n");
    CK_EQ(bv, 0u, "bool cleared by 'n'");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/bool", "Y", 1u), 1, "bool write Y");
    CK_EQ(bv, 1u, "bool set by 'Y'");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/bool", "2", 1u), -EINVAL,
          "illegal bool -> -EINVAL");

    /* --- ④ 目录读写、权限、名字不存在、截断 --- */
    CK_EQ(arkrtos_ldrv_debugfs_read("dbg", buf, sizeof(buf)), -EISDIR,
          "read a directory -> -EISDIR");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg", "1", 1u), -EISDIR,
          "write a directory -> -EISDIR");
    CK_EQ(arkrtos_ldrv_debugfs_read("dbg/nope", buf, sizeof(buf)), -ENOENT,
          "unknown name read -> -ENOENT");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/nope", "1", 1u), -ENOENT,
          "unknown name write -> -ENOENT");
    CK_EQ(arkrtos_ldrv_debugfs_read("dbg/count", buf, 1u), -EINVAL,
          "buffer too small -> -EINVAL");
    n = arkrtos_ldrv_debugfs_read("dbg/count", buf, 3u);
    CK_EQ(n, 2, "short buffer truncates visibly");
    ck(st_eq(buf, "42"), "truncated read keeps the prefix");
    ro = debugfs_create_u32("ro", 0444, dir, &u32v);
    ck(ro != (struct dentry *)0, "read-only value created");
    CK_EQ(arkrtos_ldrv_debugfs_write("dbg/ro", "1", 1u), -EACCES,
          "write to mode 0444 -> -EACCES");
    wo = debugfs_create_u32("wo", 0222, dir, &u32v);
    ck(wo != (struct dentry *)0, "write-only value created");
    CK_EQ(arkrtos_ldrv_debugfs_read("dbg/wo", buf, sizeof(buf)), -EACCES,
          "read of mode 0222 -> -EACCES");

    /* --- ⑤ 递归摘除：dir 连子目录一起没 --- */
    d2 = debugfs_create_dir("sub", dir);
    ck(d2 != (struct dentry *)0, "nested dir created");
    ck(debugfs_create_u8("leaf", 0644, d2, &u8v) != (struct dentry *)0,
       "leaf under nested dir");
    ck(st_eq(arkrtos_ldrv_debugfs_name(arkrtos_ldrv_debugfs_count() - 1u),
             "dbg/sub/leaf"), "deep path composed");
    debugfs_remove((struct dentry *)0);            /* 幂等：NULL 容忍 */
    debugfs_remove(dir);
    CK_EQ(arkrtos_ldrv_debugfs_count(), 0u,
          "remove drops the dir and every child recursively");
    debugfs_remove_recursive((struct dentry *)0);  /* NULL 同样容忍 */

    /* --- ⑥ stats 账本 --- */
    CK_EQ(arkrtos_ldrv_debugfs_stats(&st), 0, "stats readable");
    CK_EQ(st.dup, 1u, "stats: duplicate dir counted");
    CK_EQ(st.stray, 1u, "stats: foreign handle counted");
    CK_EQ(st.badparent, 1u, "stats: non-dir parent counted");
    CK_EQ(st.badparam, 2u, "stats: two bad params counted");
    CK_EQ(st.noent, 2u, "stats: two missing-name accesses counted");
    CK_EQ(st.eisdir, 2u, "stats: two directory accesses counted");
    ck(st.created > 0u, "stats: creations counted");
    ck(st.removed > 0u, "stats: removals counted");
    CK_EQ(arkrtos_ldrv_debugfs_stats((arkrtos_ldrv_debugfs_stats_t *)0),
          ARKRTOS_LDRV_ERR_PARAM, "NULL stats out -> ERR_PARAM");

    /* --- ⑦ 表满 --- */
    {
        u32 i;

        for (i = 0u; i < ARK_DEBUGFS_MAX; i++) {
            static char names[ARK_DEBUGFS_MAX][8];
            char d = (char)('0' + (char)i);

            names[i][0] = 'f';
            names[i][1] = 'i';
            names[i][2] = 'l';
            names[i][3] = d;
            names[i][4] = '\0';
            ck(debugfs_create_dir(names[i], (struct dentry *)0) !=
                   (struct dentry *)0, "fill one debugfs slot");
        }
        CK_EQ(arkrtos_ldrv_debugfs_count(), ARK_DEBUGFS_MAX,
              "table is full");
        ck(debugfs_create_dir("over", (struct dentry *)0) ==
               (struct dentry *)0, "table full -> NULL");
        CK_EQ(arkrtos_ldrv_debugfs_stats(&st), 0, "stats after full");
        CK_EQ(st.full, 1u, "stats: full counted");
    }

    /* --- ⑧ reset 清空 --- */
    CK_EQ(arkrtos_ldrv_reset(), 0, "reset clears the debugfs table");
    CK_EQ(arkrtos_ldrv_debugfs_count(), 0u, "debugfs table empty after reset");
    CK_EQ(arkrtos_ldrv_debugfs_stats(&st), 0, "stats readable after reset");
    CK_EQ(st.created, 0u, "stats reset");
}

/* ------------------------------------------------------------------
 * 十七、dmaengine：描述符 / 提交 / 完成 / terminate
 * ------------------------------------------------------------------ */

static uint32 s_da_starts;
static uint32 s_da_stops;
static uint32 s_da_configs;
static int32  s_da_fail_next;
static uint32 s_da_cb_count;
static arkrtos_ldrv_dma_slave_cfg_t s_da_cfg;
static struct dma_async_tx_descriptor *s_da_spare;

static void da_cb(void *param)
{
    uint32 *p = (uint32 *)param;

    s_da_cb_count++;
    if (p) {
        (*p)++;
    }
}

/* 同步引擎：设备地址按恒等映射当 CPU 指针用；干完活立刻回报完成。 */
static int32 da_start(uint32 chan, uint32 cookie,
                      const arkrtos_ldrv_dma_xfer_t *x)
{
    s_da_starts++;
    if (s_da_fail_next > 0) {
        s_da_fail_next--;
        return -EIO;
    }
    if (x->kind == 0) {
        if (x->len > 0u) {
            memcpy((void *)x->dst, (const void *)x->src, (size_t)x->len);
        }
    } else {
        struct scatterlist *sg = x->sgl;
        /* slave_sg 的方向/设备地址不在描述符里，来自 slave_config —— 板级
         * 引擎必须自己记住它（框架层不认识总线语义）。 */
        arkrtos_uptr_t dst_addr = x->dst;
        uint32 i;
        uint32 off = 0u;

        if (dst_addr == (arkrtos_uptr_t)0) {
            dst_addr = (arkrtos_uptr_t)s_da_cfg.dst_addr;
        }
        for (i = 0u; (i < x->sg_len) && sg; i++) {
            uint32 n = sg->length;

            if (n > 0u) {
                memcpy((uint8 *)(void *)dst_addr + off, sg_virt(sg), (size_t)n);
            }
            off += n;
            sg = sg_next(sg);
        }
    }
    arkrtos_ldrv_dmaengine_complete(chan, cookie, 0u);
    return 0;
}

static int32 da_stop(uint32 chan)
{
    (void)chan;
    s_da_stops++;
    return 0;
}

static int32 da_config(uint32 chan, const arkrtos_ldrv_dma_slave_cfg_t *cfg)
{
    (void)chan;
    s_da_cfg = *cfg;
    s_da_configs++;
    return 0;
}

/* 异步引擎：start 只记住"在跑哪一笔"，由用例自己调 complete 回报。 */
static uint32 s_da_async_chan;
static uint32 s_da_async_cookie;

static int32 da_async_start(uint32 chan, uint32 cookie,
                            const arkrtos_ldrv_dma_xfer_t *x)
{
    (void)x;
    s_da_starts++;
    if (s_da_fail_next > 0) {
        s_da_fail_next--;
        return -EIO;
    }
    s_da_async_chan = chan;
    s_da_async_cookie = cookie;
    return 0;
}

static const struct arkrtos_ldrv_dmaengine_ops s_da_sync_ops = {
    da_start, da_stop, da_config
};

static const struct arkrtos_ldrv_dmaengine_ops s_da_async_ops = {
    da_async_start, da_stop, (int32 (*)(uint32,
        const arkrtos_ldrv_dma_slave_cfg_t *))0
};

static void test_dmaengine(void)
{
    struct dma_chan *c0;
    struct dma_chan *c1;
    struct dma_chan *c2;
    struct dma_async_tx_descriptor *tx;
    struct dma_tx_state txs;
    struct dma_slave_config cfg;
    arkrtos_ldrv_dmaengine_stats_t st;
    uint8 src[8];
    uint8 dst[16];
    uint32 cb_arg = 0u;
    dma_cookie_t cookie = 0;
    dma_cookie_t cookie1 = 0;
    dma_cookie_t cookie2 = 0;
    struct scatterlist sg[2];
    static uint8 sga[3];
    static uint8 sgb[3];
    uint32 i;

    s_da_starts = 0u;
    s_da_stops = 0u;
    s_da_configs = 0u;
    s_da_fail_next = 0;
    s_da_cb_count = 0u;
    s_da_spare = (struct dma_async_tx_descriptor *)0;
    /* --- ① 没有引擎：响亮失败，不假装有通道 --- */
    c0 = dma_request_chan((struct device *)0, (const char *)0);
    ck(IS_ERR(c0) && (PTR_ERR(c0) == -ENODEV), "no engine -> ERR_PTR(-ENODEV)");
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats readable");
    CK_EQ(st.no_engine, 1u, "stats: no-engine request counted");
    CK_EQ(arkrtos_ldrv_dmaengine_set_engine("x", ARK_LDRV_DMA_CH_MAX + 1u,
                                            &s_da_sync_ops),
          ARKRTOS_LDRV_ERR_PARAM, "too many channels rejected");
    CK_EQ(arkrtos_ldrv_dmaengine_set_engine("x", 0u, &s_da_sync_ops),
          ARKRTOS_LDRV_OK, "channels == 0 means unregister");
    arkrtos_ldrv_dmaengine_complete(0u, 1u, 0u);
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after unregister");
    CK_EQ(st.stray_complete, 1u, "completion with no engine is stray");
    CK_EQ(st.no_engine, 0u, "unregister resets the ledger");
    /* --- ② 登记引擎与取通道 --- */
    CK_EQ(arkrtos_ldrv_dmaengine_set_engine("dma0", 2u, &s_da_sync_ops),
          ARKRTOS_LDRV_OK, "register engine");
    c0 = dma_request_chan((struct device *)0, "dma0");
    ck(!IS_ERR(c0), "request by name");
    c1 = dma_request_slave_channel((struct device *)0, (const char *)0);
    ck(!IS_ERR(c1), "second channel, NULL name matches any");
    ck(c0 != c1, "channels are exclusive");
    c2 = dma_request_chan((struct device *)0, (const char *)0);
    ck(IS_ERR(c2) && (PTR_ERR(c2) == -ENODEV), "no free channel -> -ENODEV");
    c2 = dma_request_chan((struct device *)0, "dma1");
    ck(IS_ERR(c2) && (PTR_ERR(c2) == -ENODEV), "unknown engine name -> -ENODEV");
    CK_EQ(arkrtos_ldrv_dmaengine_set_engine("dma0", 2u, &s_da_sync_ops),
          ARKRTOS_LDRV_ERR_STATE, "replacing an engine with busy channels refused");
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after requests");
    CK_EQ(st.requests, 2u, "stats: two channels handed out");
    CK_EQ(st.no_channel, 2u, "stats: two refusals counted");
    /* --- ③ 从设备配置 --- */
    memset(&cfg, 0, sizeof(cfg));
    cfg.direction = DMA_MEM_TO_DEV;
    cfg.src_addr_width = DMA_SLAVE_BUSWIDTH_4_BYTES;
    cfg.dst_addr_width = DMA_SLAVE_BUSWIDTH_1_BYTE;
    cfg.src_maxburst = 4u;
    cfg.slave_id = 2u;
    CK_EQ(dmaengine_slave_config(c0, &cfg), 0, "slave config accepted");
    CK_EQ(s_da_configs, 1u, "board config callback ran once");
    CK_EQ(dmaengine_slave_config(c0, (struct dma_slave_config *)0), -EINVAL,
          "NULL config -> -EINVAL");
    cfg.direction = (enum dma_transfer_direction)7;
    CK_EQ(dmaengine_slave_config(c0, &cfg), -EINVAL,
          "invalid direction -> -EINVAL");
    cfg.direction = DMA_MEM_TO_MEM;
    cfg.src_addr_width = (enum dma_slave_buswidth)5;
    CK_EQ(dmaengine_slave_config(c0, &cfg), -EINVAL,
          "invalid bus width -> -EINVAL");
    cfg.src_addr_width = DMA_SLAVE_BUSWIDTH_4_BYTES;
    /* --- ④ 同步 memcpy：提交、启动、完成、状态 --- */
    for (i = 0u; i < 8u; i++) {
        src[i] = (uint8)(0x10u + i);
        dst[i] = 0u;
    }
    tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)dst,
                                   (dma_addr_t)(arkrtos_uptr_t)src, 8u,
                                   DMA_CTRL_ACK);
    ck(tx != (struct dma_async_tx_descriptor *)0, "memcpy descriptor prepared");
    CK_EQ(arkrtos_ldrv_dmaengine_pending(0u), 0u, "pending is 0 before submit");
    cookie = dmaengine_submit(tx);
    CK_EQ(cookie, 1, "first cookie is 1");
    CK_EQ(arkrtos_ldrv_dmaengine_pending(0u), 1u, "pending counts the descriptor");
    CK_EQ(dmaengine_tx_status(c0, cookie, &txs), DMA_IN_PROGRESS,
          "submitted but not started -> IN_PROGRESS");
    CK_EQ(txs.residue, 8u, "in-flight residue is the request length");
    CK_EQ(txs.used, 1, "tx state: used cookie");
    CK_EQ(txs.last, 0, "tx state: nothing completed yet");
    dma_async_issue_pending(c0);
    CK_EQ(s_da_starts, 1u, "engine start ran once");
    CK_EQ(dmaengine_tx_status(c0, cookie, &txs), DMA_COMPLETE,
          "sync engine -> COMPLETE");
    CK_EQ(txs.last, 1, "tx state: last completed cookie");
    CK_EQ(txs.residue, 0u, "completed residue is 0");
    CK_EQ(dst[0], 0x10u, "memcpy first byte");
    CK_EQ(dst[7], 0x17u, "memcpy last byte");
    CK_EQ(arkrtos_ldrv_dmaengine_pending(0u), 0u, "queue empty after completion");
    CK_EQ(s_da_cb_count, 0u, "no DMA_PREP_INTERRUPT -> no callback");
    /* --- ⑤ 回调只在 DMA_PREP_INTERRUPT 时跑 --- */
    tx = dmaengine_prep_dma_memcpy(c1, (dma_addr_t)(arkrtos_uptr_t)dst,
                                   (dma_addr_t)(arkrtos_uptr_t)src, 4u,
                                   DMA_PREP_INTERRUPT);
    ck(tx != (struct dma_async_tx_descriptor *)0, "descriptor with INTERRUPT");
    tx->callback = da_cb;
    tx->callback_param = &cb_arg;
    cookie = dmaengine_submit(tx);
    CK_EQ(cookie, 1, "per-channel cookie numbering");
    dma_async_issue_pending(c1);
    CK_EQ(s_da_cb_count, 1u, "DMA_PREP_INTERRUPT -> callback ran");
    CK_EQ(cb_arg, 1u, "callback param delivered");
    CK_EQ(s_da_starts, 2u, "second channel used its own start");
    /* --- ⑥ slave_sg：两段拼到连续缓冲 --- */
    sga[0] = 0x61u; sga[1] = 0x62u; sga[2] = 0x63u;
    sgb[0] = 0x71u; sgb[1] = 0x72u; sgb[2] = 0x73u;
    memset(&cfg, 0, sizeof(cfg));
    cfg.direction = DMA_MEM_TO_MEM;
    cfg.dst_addr = (arkrtos_uptr_t)dst;
    CK_EQ(dmaengine_slave_config(c0, &cfg), 0, "sg config accepted");
    sg_init_table(sg, 2u);
    sg_set_buf(&sg[0], sga, 3u);
    sg_set_buf(&sg[1], sgb, 3u);
    for (i = 0u; i < 8u; i++) {
        dst[i] = 0u;
    }
    tx = dmaengine_prep_slave_sg(c0, sg, 2u, DMA_MEM_TO_MEM, 0ul);
    ck(tx != (struct dma_async_tx_descriptor *)0, "sg descriptor prepared");
    cookie1 = dmaengine_submit(tx);
    CK_EQ(cookie1, 2, "sg uses the same per-channel counter");
    CK_EQ(dmaengine_tx_status(c0, cookie1, &txs), DMA_IN_PROGRESS,
          "sg queued -> IN_PROGRESS");
    CK_EQ(txs.residue, 6u, "sg residue is the sum of segment lengths");
    dma_async_issue_pending(c0);
    CK_EQ(dmaengine_tx_status(c0, cookie1, &txs), DMA_COMPLETE, "sg completed");
    CK_EQ(dst[0], 0x61u, "first segment copied");
    CK_EQ(dst[2], 0x63u, "first segment tail copied");
    CK_EQ(dst[3], 0x71u, "second segment starts right after the first");
    CK_EQ(dst[5], 0x73u, "second segment tail copied");
    CK_EQ(dst[6], 0x00u, "nothing written past the total length");
    ck(dmaengine_prep_slave_sg(c0, sg, 0u, DMA_MEM_TO_MEM, 0ul) ==
       (struct dma_async_tx_descriptor *)0, "sg_len == 0 -> NULL");
    ck(dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)dst,
                                 (dma_addr_t)(arkrtos_uptr_t)src, 0u, 0ul) ==
       (struct dma_async_tx_descriptor *)0, "len == 0 -> NULL");
    /* --- ⑦ 异步引擎：在途 / 错 cookie / 迟到的完成 --- */
    dma_release_channel(c0);
    dma_release_channel(c1);
    CK_EQ(arkrtos_ldrv_dmaengine_set_engine("dma0", 1u, &s_da_async_ops),
          ARKRTOS_LDRV_OK, "swap to the async engine");
    c0 = dma_request_chan((struct device *)0, "dma0");
    ck(!IS_ERR(c0), "async channel");
    tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)dst,
                                   (dma_addr_t)(arkrtos_uptr_t)src, 4u,
                                   DMA_PREP_INTERRUPT);
    ck(tx != (struct dma_async_tx_descriptor *)0, "async descriptor");
    tx->callback = da_cb;
    tx->callback_param = (void *)0;
    cookie2 = dmaengine_submit(tx);
    CK_EQ(cookie2, 1, "async channel starts its own numbering");
    dma_async_issue_pending(c0);
    CK_EQ(dmaengine_tx_status(c0, cookie2, &txs), DMA_IN_PROGRESS,
          "async engine keeps it in flight");
    arkrtos_ldrv_dmaengine_complete(0u, (uint32)cookie2 + 7u, 0u);
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after wrong cookie");
    CK_EQ(st.bad_cookie, 1u, "stats: wrong cookie counted");
    CK_EQ(dmaengine_tx_status(c0, cookie2, &txs), DMA_IN_PROGRESS,
          "wrong cookie does not complete the transfer");
    arkrtos_ldrv_dmaengine_complete(0u, (uint32)cookie2, 2u);
    CK_EQ(dmaengine_tx_status(c0, cookie2, &txs), DMA_COMPLETE,
          "engine completion finishes the transfer");
    CK_EQ(txs.residue, 2u, "engine-reported residue surfaces in tx state");
    arkrtos_ldrv_dmaengine_complete(0u, (uint32)cookie2, 0u);
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after late completion");
    CK_EQ(st.stray_complete, 1u, "stats: completion without in-flight work counted");
    CK_EQ(arkrtos_ldrv_dmaengine_stats((arkrtos_ldrv_dmaengine_stats_t *)0),
          ARKRTOS_LDRV_ERR_PARAM, "NULL dmaengine stats out -> ERR_PARAM");
    /* --- ⑧ 队列满与描述符表满都是响亮的失败 --- */
    {
        struct dma_async_tx_descriptor *t[4];

        for (i = 0u; i < 4u; i++) {
            t[i] = dmaengine_prep_dma_memcpy(c0,
                (dma_addr_t)(arkrtos_uptr_t)dst,
                (dma_addr_t)(arkrtos_uptr_t)src, 1u, 0ul);
            ck(t[i] != (struct dma_async_tx_descriptor *)0, "fill queue");
            CK_EQ(dmaengine_submit(t[i]),
                  (dma_cookie_t)(cookie2 + 1 + (dma_cookie_t)i),
                  "queued cookie increments");
        }
        CK_EQ(arkrtos_ldrv_dmaengine_pending(0u), 4u, "queue holds four");
        s_da_spare = dmaengine_prep_dma_memcpy(c0,
            (dma_addr_t)(arkrtos_uptr_t)dst,
            (dma_addr_t)(arkrtos_uptr_t)src, 1u, 0ul);
        ck(s_da_spare != (struct dma_async_tx_descriptor *)0,
           "fifth descriptor allocated");
        CK_EQ(dmaengine_submit(s_da_spare), DMA_TRANS_NONE,
              "queue full -> cookie 0");
        CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after queue full");
        CK_EQ(st.queue_full, 1u, "stats: queue-full counted");
    }
    /* --- ⑨ terminate：停引擎、丢干净、状态如实报错 --- */
    cookie1 = cookie2 + 2;   /* 第二笔（被终止的那一笔）的 cookie */
    dma_async_issue_pending(c0);          /* 队列真正进了引擎 */
    CK_EQ(dmaengine_terminate_sync(c0), 0, "terminate with a running transfer");
    CK_EQ(s_da_stops, 1u, "board stop called once");
    CK_EQ(arkrtos_ldrv_dmaengine_pending(0u), 0u, "terminate drops the queue");
    CK_EQ(dmaengine_tx_status(c0, cookie1, &txs), DMA_ERROR,
          "terminated cookie -> DMA_ERROR (it will never complete)");
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after terminate");
    ck(st.terminated >= 5u, "stats: dropped queue and spare both counted");
    /* 满队时留下的那条（prepared、没入队）也被 terminate 收回：它不会被
     * 提交了，留着只会永久占住表项。 */
    CK_EQ(dmaengine_submit(s_da_spare), DMA_TRANS_NONE,
          "terminate also reclaimed the prepared-but-unsubmitted descriptor");
    tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)dst,
                                   (dma_addr_t)(arkrtos_uptr_t)src, 1u, 0ul);
    ck(tx != (struct dma_async_tx_descriptor *)0,
       "descriptor table recovered after terminate");
    if (tx) {
        (void)dmaengine_submit(tx);
    }
    (void)dmaengine_terminate_sync(c0);
    s_da_spare = (struct dma_async_tx_descriptor *)0;
    CK_EQ(dmaengine_terminate_sync((struct dma_chan *)0), -EINVAL,
          "terminate on NULL -> -EINVAL");
    /* --- ⑩ 引擎 start 失败：不回调、如实报错、继续服务 --- */
    s_da_fail_next = 1;
    tx = dmaengine_prep_dma_memcpy(c0, (dma_addr_t)(arkrtos_uptr_t)dst,
                                   (dma_addr_t)(arkrtos_uptr_t)src, 4u,
                                   DMA_PREP_INTERRUPT);
    ck(tx != (struct dma_async_tx_descriptor *)0, "descriptor for the failing start");
    tx->callback = da_cb;
    cookie = dmaengine_submit(tx);
    {
        uint32 cb_before = s_da_cb_count;

        dma_async_issue_pending(c0);
        CK_EQ(s_da_cb_count, cb_before, "failed start does not fire the callback");
    }
    CK_EQ(dmaengine_tx_status(c0, cookie, &txs), DMA_ERROR,
          "failed start -> cookie reports DMA_ERROR");
    CK_EQ(arkrtos_ldrv_dmaengine_pending(0u), 0u, "failed descriptor is dropped");
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after start error");
    CK_EQ(st.start_errors, 1u, "stats: start error counted");
    /* --- ⑪ 引擎不支持从设备配置：如实 -ENOTSUP --- */
    CK_EQ(dmaengine_slave_config(c0, &cfg), -ENOTSUP,
          "engine without config callback -> -ENOTSUP");
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after unsupported config");
    CK_EQ(st.config_unsup, 1u, "stats: unsupported config counted");
    /* --- ⑫ 描述符表满 --- */
    {
        struct dma_async_tx_descriptor *t[17];
        uint32 got = 0u;

        for (i = 0u; i < 17u; i++) {
            t[i] = dmaengine_prep_dma_memcpy(c0,
                (dma_addr_t)(arkrtos_uptr_t)dst,
                (dma_addr_t)(arkrtos_uptr_t)src, 1u, 0ul);
            if (t[i]) {
                got++;
            }
        }
        CK_EQ(got, ARK_LDRV_DMA_DESC_MAX, "descriptor table caps prep");
        CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after desc full");
        CK_EQ(st.desc_full, 1u, "stats: descriptor-table full counted");
        for (i = 0u; i < got; i++) {
            (void)dmaengine_submit(t[i]);
        }
        (void)dmaengine_terminate_sync(c0);   /* 交还全部描述符 */
    }
    CK_EQ(arkrtos_ldrv_dmaengine_pending(0u), 0u, "queue empty after cleanup");
    /* --- ⑬ release 与注销 --- */
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats readable before release");
    CK_EQ(st.releases, 0u, "swapping the engine cleared the ledger");
    dma_release_channel(c0);
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats after release");
    CK_EQ(st.releases, 1u, "release counted");
    dmaengine_terminate_sync(c0);
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stale handle counted");
    ck(st.bad_param >= 2u, "stale handle counted as bad param");
    c0 = dma_request_chan((struct device *)0, (const char *)0);
    ck(!IS_ERR(c0), "channel can be requested again after release");
    dma_release_channel(c0);
    CK_EQ(arkrtos_ldrv_dmaengine_set_engine((const char *)0, 0u,
                                            (const struct arkrtos_ldrv_dmaengine_ops *)0),
          ARKRTOS_LDRV_OK, "unregister engine");
    CK_EQ(arkrtos_ldrv_dmaengine_stats(&st), 0, "stats cleared on unregister");
    CK_EQ(st.requests, 0u, "unregister resets the ledger");
    ck(IS_ERR(dma_request_chan((struct device *)0, (const char *)0)),
       "no engine after unregister");
}

/* ------------------------------------------------------------------
 * I2C 总线框架（第十三节）
 * ------------------------------------------------------------------ */

/* 假控制器 + 假从设备：一块 8 字节寄存器堆、一个"寄存器指针"。写消息按
 * SMBus 口径解释（首字节是命令/寄存器号、其余是数据），读消息从当前指针
 * 顺序吐出字节。够用来验证「读寄存器 = 写命令 + 重复起始 + 读」这条链，
 * 也够验证错误注入（负 errno / 0 / 部分完成 / 重入）。 */
static u8  s_i2c_regs[8];
static u8  s_i2c_ptr;
static int s_i2c_xfer_calls;
static int s_i2c_xfer_mode;     /* 0 正常，1 -EIO，2 返回 0，3 返回 1（部分） */
static int s_i2c_reenter_rc;
static struct i2c_adapter s_i2c_adap;
static struct i2c_adapter s_i2c_adap2;
static const struct i2c_algorithm s_i2c_algo_null;   /* 没有 master_xfer */
static int s_i2c_probe_ok;
static int s_i2c_probe_fail;
static int s_i2c_remove_calls;
static int s_i2c_probe_client_addr;
static void *s_i2c_probe_data;
static struct i2c_client *s_i2c_probe_client;
static struct i2c_driver s_i2c_drv;
static struct i2c_driver s_i2c_drv2;
static struct i2c_client *s_i2c_saved_client;

static int i2c_fake_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
    int i;

    s_i2c_xfer_calls++;
    if (s_i2c_xfer_mode == 1) {
        return -EIO;
    }
    if (s_i2c_xfer_mode == 2) {
        return 0;
    }
    if (s_i2c_xfer_mode == 3) {
        return 1;
    }
    for (i = 0; i < num; i++) {
        struct i2c_msg *m = &msgs[i];
        u16 k;

        if (m->flags & I2C_M_RD) {
            for (k = 0u; k < m->len; k++) {
                m->buf[k] = s_i2c_regs[((u32)s_i2c_ptr + (u32)k) & 7u];
            }
        } else {
            s_i2c_ptr = (u8)(m->buf[0] & 7u);
            for (k = 1u; k < m->len; k++) {
                s_i2c_regs[((u32)s_i2c_ptr + (u32)(k - 1u)) & 7u] = m->buf[k];
            }
        }
    }
    (void)adap;
    return num;
}

static int i2c_fake_reenter(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
    /* 控制器在 xfer 里再调 i2c_transfer（驱动写错时的典型形状）：必须被
     * 总线层挡成 -EBUSY，而不是让它把控制器状态机踩坏。 */
    s_i2c_reenter_rc = i2c_transfer(adap, msgs, num);
    return num;
}

static u32 i2c_fake_func(struct i2c_adapter *adap)
{
    (void)adap;
    return I2C_FUNC_I2C | I2C_FUNC_SMBUS_BYTE | I2C_FUNC_SMBUS_BYTE_DATA |
           I2C_FUNC_SMBUS_WORD_DATA;
}

static const struct i2c_algorithm s_i2c_algo_real = { i2c_fake_xfer, i2c_fake_func };
static const struct i2c_algorithm s_i2c_algo_reenter = { i2c_fake_reenter, i2c_fake_func };

static int i2c_fake_probe(struct i2c_client *cli)
{
    s_i2c_probe_ok++;
    s_i2c_probe_client_addr = (int)cli->addr;
    s_i2c_probe_client = cli;
    /* devm 分配要能被失败路径回卷：probe 里分配、故意返回错误。 */
    s_i2c_probe_data = devm_kzalloc(&cli->dev, 16u, 0u);
    i2c_set_clientdata(cli, (void *)0x1234);
    return s_i2c_probe_fail ? -EIO : 0;
}

static int i2c_fake_remove(struct i2c_client *cli)
{
    (void)cli;
    s_i2c_remove_calls++;
    return 0;
}

static int i2c_fake_probe2(struct i2c_client *cli)
{
    (void)cli;
    s_i2c_probe_ok++;
    return 0;
}

static void test_i2c(void)
{
    static const struct i2c_device_id fake_ids[] = {
        { "fake-temp", 0 },
        { "", 0 },
    };
    static const struct of_device_id fake_i2c_of_match[] = {
        { "", "acme,fake-temp", (void *)0 },
        { "", (const char *)0, (void *)0 },
    };
    static struct device_node fake_np;
    struct i2c_board_info bi;
    arkrtos_ldrv_i2c_stats_t st;
    struct i2c_client *cli;
    struct i2c_client *cli2;
    int rc;
    u8 b1[2];
    u8 b2[2];

    printf("== i2c ==\n");
    arkrtos_ldrv_i2c_reset();
    memset(&s_i2c_adap, 0, sizeof(s_i2c_adap));
    memset(&s_i2c_adap2, 0, sizeof(s_i2c_adap2));
    memset(s_i2c_regs, 0, sizeof(s_i2c_regs));
    memset(&fake_np, 0, sizeof(fake_np));
    s_i2c_ptr = 0u;
    s_i2c_xfer_calls = 0;
    s_i2c_xfer_mode = 0;
    s_i2c_probe_ok = 0;
    s_i2c_probe_fail = 0;
    s_i2c_remove_calls = 0;

    /* ① 什么都没有时：传输必须 -ENODEV、账本记 no_adapter。 */
    b1[0] = 0u;
    rc = i2c_transfer(&s_i2c_adap, (struct i2c_msg *)0, 1);
    CK_EQ(rc, -ENODEV, "transfer without an adapter is refused");
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable");
    CK_EQ(st.no_adapter, 1u, "no_adapter counted");
    CK_EQ(st.adapters, 0u, "no adapters yet");

    /* ② 适配器登记的参数关：空指针 / 没名字 / 没 algo 一律 -EINVAL。 */
    CK_EQ(i2c_add_adapter((struct i2c_adapter *)0), -EINVAL, "null adapter rejected");
    s_i2c_adap.name = "i2c-0";
    s_i2c_adap.nr = 0u;
    s_i2c_adap.algo = (const struct i2c_algorithm *)0;
    CK_EQ(i2c_add_adapter(&s_i2c_adap), -EINVAL, "adapter without algo rejected");
    s_i2c_adap.algo = &s_i2c_algo_real;
    s_i2c_adap.name = (const char *)0;
    CK_EQ(i2c_add_adapter(&s_i2c_adap), -EINVAL, "adapter without a name rejected");
    s_i2c_adap.name = "i2c-0";
    CK_EQ(i2c_add_adapter(&s_i2c_adap), 0, "adapter registers");
    CK_EQ(i2c_add_adapter(&s_i2c_adap), -EBUSY, "same adapter twice is -EBUSY");
    s_i2c_adap2.name = "i2c-0b";
    s_i2c_adap2.nr = 0u;            /* 与 i2c-0 同号 */
    s_i2c_adap2.algo = &s_i2c_algo_real;
    CK_EQ(i2c_add_adapter(&s_i2c_adap2), -EBUSY, "duplicate bus number rejected");
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #2");
    CK_EQ(st.adapters, 1u, "adapter counted");
    CK_PTR_EQ(i2c_get_adapter(0), &s_i2c_adap, "get_adapter by number finds it");
    CK_PTR_EQ(i2c_get_adapter(7), (struct i2c_adapter *)0, "get_adapter unknown number is NULL");

    /* ③ 传输参数关：一帧都没发就拒掉的都记 bad_msg。 */
    {
        struct i2c_msg m;

        m.addr = 0x48u;
        m.flags = 0u;
        m.len = 1u;
        m.buf = b1;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 0), -EINVAL, "num 0 rejected");
        CK_EQ(i2c_transfer(&s_i2c_adap, (struct i2c_msg *)0, 1), -EINVAL, "null msgs rejected");
        m.len = 0u;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 1), -EINVAL, "zero-length msg rejected");
        m.len = 1u;
        m.buf = (u8 *)0;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 1), -EINVAL, "null buf rejected");
        m.buf = b1;
        m.addr = 0x07u;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 1), -EINVAL, "reserved addr 0x07 rejected");
        m.addr = 0x78u;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 1), -EINVAL, "reserved addr 0x78 rejected");
        m.addr = 0x48u;
        m.flags = I2C_M_TEN;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 1), -EOPNOTSUPP, "10-bit addressing refused");
        m.flags = 0u;
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #3");
        CK_EQ(st.bad_msg, 7u, "every bad parameter counted");
        CK_EQ(s_i2c_xfer_calls, 0, "controller was never entered on bad params");
    }

    /* ④ 控制器没有 master_xfer：-EOPNOTSUPP，且记 no_adapter。 */
    {
        struct i2c_adapter dummy;
        struct i2c_msg m;

        memset(&dummy, 0, sizeof(dummy));
        dummy.name = "i2c-dummy";
        dummy.nr = 7u;
        dummy.algo = &s_i2c_algo_null;
        CK_EQ(i2c_add_adapter(&dummy), 0, "adapter without master_xfer still registers");
        m.addr = 0x48u;
        m.flags = 0u;
        m.len = 1u;
        m.buf = b1;
        CK_EQ(i2c_transfer(&dummy, &m, 1), -EOPNOTSUPP, "no master_xfer is -EOPNOTSUPP");
        i2c_del_adapter(&dummy);
    }

    /* ⑤ 正常一笔：写 2 字节、再读回来（寄存器指针语义）。 */
    {
        struct i2c_msg msgs[2];

        b1[0] = 0x03u;
        b1[1] = 0xABu;
        msgs[0].addr = 0x48u;
        msgs[0].flags = 0u;
        msgs[0].len = 2u;
        msgs[0].buf = b1;
        CK_EQ(i2c_transfer(&s_i2c_adap, msgs, 1), 1, "single write msg accepted");
        CK_EQ(s_i2c_regs[3], 0xABu, "write landed in the fake register file");

        b2[0] = 0u;
        msgs[0].addr = 0x48u;
        msgs[0].flags = 0u;
        msgs[0].len = 1u;
        msgs[0].buf = b1;               /* b1[0] == 0x03，选回同一寄存器 */
        msgs[1].addr = 0x48u;
        msgs[1].flags = I2C_M_RD;
        msgs[1].len = 1u;
        msgs[1].buf = b2;
        CK_EQ(i2c_transfer(&s_i2c_adap, msgs, 2), 2, "write-then-read pair accepted");
        CK_EQ(b2[0], 0xABu, "read sees what was written");
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #4");
        CK_EQ(st.transfers, 2u, "successful transfers counted");
        CK_EQ(st.msgs, 3u, "messages counted");
    }

    /* ⑥ 控制器错误路径：负 errno 原样回、返回 0 归一成 -EIO、部分完成回已传
     * 条数但记 xfer_errors（不能当成功）。 */
    {
        struct i2c_msg m;

        m.addr = 0x48u;
        m.flags = 0u;
        m.len = 1u;
        m.buf = b1;
        s_i2c_xfer_mode = 1;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 1), -EIO, "controller -EIO propagates");
        s_i2c_xfer_mode = 2;
        CK_EQ(i2c_transfer(&s_i2c_adap, &m, 1), -EIO, "controller 0 becomes -EIO");
        s_i2c_xfer_mode = 3;    /* 两帧只传一帧 */
        {
            struct i2c_msg pair[2];

            pair[0] = m;
            pair[1] = m;
            /* 控制器只传出去 1 帧：不能当成功，归一成 -EIO 并记账。 */
            CK_EQ(i2c_transfer(&s_i2c_adap, pair, 2), -EIO,
                  "partial completion is reported as an error");
        }
        s_i2c_xfer_mode = 0;
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #5");
        CK_EQ(st.xfer_errors, 3u, "controller errors counted");
        CK_EQ(st.transfers, 2u, "errors did not count as transfers");
    }

    /* ⑦ 重入：控制器在 xfer 里再调一次传输，被总线层挡成 -EBUSY。 */
    {
        struct i2c_adapter ra;
        struct i2c_msg m;

        memset(&ra, 0, sizeof(ra));
        ra.name = "i2c-reent";
        ra.nr = 9u;
        ra.algo = &s_i2c_algo_reenter;
        CK_EQ(i2c_add_adapter(&ra), 0, "re-entering adapter registers");
        m.addr = 0x48u;
        m.flags = 0u;
        m.len = 1u;
        m.buf = b1;
        s_i2c_reenter_rc = 0;
        CK_EQ(i2c_transfer(&ra, &m, 1), 1, "outer transfer completes");
        CK_EQ(s_i2c_reenter_rc, -EBUSY, "nested transfer is -EBUSY");
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #6");
        CK_EQ(st.busy, 1u, "re-entry counted");
        i2c_del_adapter(&ra);
    }

    /* ⑧ i2c_master_send/recv 走同一套繁忙与参数关。 */
    {
        struct i2c_client c;

        memset(&c, 0, sizeof(c));
        c.addr = 0x48u;
        c.adapter = &s_i2c_adap;
        b1[0] = 0x05u;
        b1[1] = 0x5Au;
        CK_EQ(i2c_master_send(&c, (const char *)b1, 2), 2, "master_send returns count");
        CK_EQ(s_i2c_regs[5], 0x5Au, "master_send wrote through");
        CK_EQ(i2c_master_recv(&c, (char *)b2, 1), 1, "master_recv returns count");
        CK_EQ(b2[0], 0x5Au, "master_recv read through");
        CK_EQ(i2c_master_send(&c, (const char *)0, 1), -EINVAL, "master_send null buf");
        CK_EQ(i2c_master_recv(&c, (char *)0, 1), -EINVAL, "master_recv null buf");
        CK_EQ(i2c_master_send(&c, (const char *)b1, 0), -EINVAL, "master_send count 0");
    }

    /* ⑨ 客户端登记的参数关与地址独占。 */
    memset(&bi, 0, sizeof(bi));
    bi.addr = 0x48u;
    bi.type = "fake-temp";
    /* 先有设备、后有驱动是常态：没有驱动认领时客户端照样登记成功。 */
    cli = i2c_new_device(&s_i2c_adap, &bi);
    ck(cli != (struct i2c_client *)0, "client registers before any driver exists");
    s_i2c_probe_client = cli;
    {
        struct i2c_board_info bad;

        bad.addr = 0x48u;
        bad.type = "fake-temp";
        CK_PTR_EQ(i2c_new_device(&s_i2c_adap, (const struct i2c_board_info *)0),
                  (struct i2c_client *)0, "null board info rejected");
        bad.addr = 0x02u;
        CK_PTR_EQ(i2c_new_device(&s_i2c_adap, &bad), (struct i2c_client *)0,
                  "reserved client address rejected");
        bad.addr = 0x48u;
        bad.type = (const char *)0;
        CK_PTR_EQ(i2c_new_device(&s_i2c_adap, &bad), (struct i2c_client *)0,
                  "null type rejected");
        bad.type = "abcdefghijklmnopqrstuvwxyz";   /* 26 字符 > 20 */
        CK_PTR_EQ(i2c_new_device(&s_i2c_adap, &bad), (struct i2c_client *)0,
                  "over-long client name rejected (not truncated)");
    }

    /* ⑩ 驱动登记：probe 被调用、clientdata 可读写、id_table 匹配。 */
    memset(&s_i2c_drv, 0, sizeof(s_i2c_drv));
    s_i2c_drv.name = "fake-temp";
    s_i2c_drv.id_table = fake_ids;
    s_i2c_drv.probe = i2c_fake_probe;
    s_i2c_drv.remove = i2c_fake_remove;
    CK_EQ(i2c_register_driver(&s_i2c_drv), 0, "i2c driver registers");
    CK_EQ(i2c_register_driver(&s_i2c_drv), -EBUSY, "driver registered twice is -EBUSY");
    CK_EQ(s_i2c_probe_ok, 1, "driver probed the waiting client");
    CK_EQ(s_i2c_probe_client_addr, 0x48, "probe got the right address");
    ck(s_i2c_probe_data != (void *)0, "devm_kzalloc works on i2c_client->dev");
    CK_PTR_EQ(i2c_get_clientdata(s_i2c_probe_client), (void *)0x1234,
              "clientdata round-trips");
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #7");
    CK_EQ(st.drivers, 1u, "driver counted");
    CK_EQ(st.probes, 1u, "probe counted");

    /* ⑪ probe 失败：devres 回卷、不绑驱动、账本记失败。 */
    {
        struct i2c_board_info bi2;

        memset(&bi2, 0, sizeof(bi2));
        bi2.addr = 0x49u;
        bi2.type = "fake-temp";
        s_i2c_probe_fail = 1;
        cli2 = i2c_new_device(&s_i2c_adap, &bi2);
        ck(cli2 != (struct i2c_client *)0, "failed-probe client is still created");
        s_i2c_probe_fail = 0;
        CK_EQ(arkrtos_ldrv_devres_used(&cli2->dev), 0u, "devres unwound after probe failure");
        ck(cli2->driver == (struct i2c_driver *)0, "failed client has no driver bound");
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #8");
        CK_EQ(st.probe_failures, 1u, "probe failure counted");
        CK_EQ(st.probes, 1u, "failures do not count as probes");
        i2c_unregister_device(cli2);
        /* fake_probe 里把 s_i2c_probe_client 指到了刚被释放的那个客户端上；
         * 这里指回活着的那个，后面的断言不许踩悬垂指针。 */
        s_i2c_probe_client = cli;
    }

    /* ⑫ 地址冲突：同一总线上再建一个同地址客户端必须被拒。 */
    bi.addr = 0x48u;
    bi.type = "other";
    CK_PTR_EQ(i2c_new_device(&s_i2c_adap, &bi), (struct i2c_client *)0,
              "duplicate address on the same bus is refused");
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #9");
    CK_EQ(st.addr_conflict, 1u, "address conflict counted");

    /* ⑬ 驱动注销：remove 被调、devres 回卷、客户端留在表上。 */
    i2c_del_driver(&s_i2c_drv);
    CK_EQ(s_i2c_remove_calls, 1, "remove called on driver unregister");
    CK_EQ(arkrtos_ldrv_devres_used(&s_i2c_probe_client->dev), 0u,
          "devres unwound on driver unregister");
    ck(s_i2c_probe_client->driver == (struct i2c_driver *)0, "client unbound");
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #10");
    CK_EQ(st.drivers, 0u, "driver table emptied");

    /* ⑭ 复合驱动（of_match_table + 后登记）：客户端已在，驱动晚来也要认领。 */
    memset(&s_i2c_drv2, 0, sizeof(s_i2c_drv2));
    s_i2c_drv2.name = "fake-other";
    s_i2c_drv2.of_match_table = fake_i2c_of_match;
    s_i2c_drv2.probe = i2c_fake_probe2;
    s_i2c_drv2.remove = i2c_fake_remove;
    fake_np.name = "fake@48";
    fake_np.compatible = "acme,fake-temp";
    bi.addr = 0x4Au;
    bi.type = "fake-other";
    bi.of_node = &fake_np;
    s_i2c_probe_ok = 0;
    cli2 = i2c_new_device(&s_i2c_adap, &bi);
    ck(cli2 != (struct i2c_client *)0, "of_node client created");
    CK_EQ(s_i2c_probe_ok, 0, "no driver yet, so no probe");
    CK_EQ(i2c_register_driver(&s_i2c_drv2), 0, "late driver registers");
    CK_EQ(s_i2c_probe_ok, 1, "late driver probed the existing of_node client");
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #11");
    CK_EQ(st.probes, 2u, "one more successful probe");
    i2c_del_driver(&s_i2c_drv2);
    i2c_unregister_device(cli2);

    /* ⑮ SMBus 助手：读/写 byte、byte_data、word_data 与 swapped 变体。 */
    {
        s32 v;

        CK_EQ(i2c_smbus_write_byte_data(s_i2c_probe_client, 0x01u, 0x5Au), 0,
              "smbus write_byte_data ok");
        CK_EQ(i2c_smbus_read_byte_data(s_i2c_probe_client, 0x01u), 0x5A,
              "smbus read_byte_data ok");
        CK_EQ(i2c_smbus_write_word_data(s_i2c_probe_client, 0x02u, 0x1234u), 0,
              "smbus write_word_data ok");
        CK_EQ(i2c_smbus_read_word_data(s_i2c_probe_client, 0x02u), 0x1234,
              "smbus read_word_data is little-endian on the wire");
        CK_EQ(i2c_smbus_read_word_swapped(s_i2c_probe_client, 0x02u), 0x3412,
              "read_word_swapped swaps bytes");
        CK_EQ(i2c_smbus_write_word_swapped(s_i2c_probe_client, 0x04u, 0x1234u), 0,
              "write_word_swapped ok");
        CK_EQ(s_i2c_regs[4], 0x12u, "swapped write puts the high byte first");
        CK_EQ(s_i2c_regs[5], 0x34u, "swapped write puts the low byte second");
        CK_EQ(i2c_smbus_write_byte(s_i2c_probe_client, 0x00u), 0, "smbus write_byte ok");
        v = i2c_smbus_read_byte(s_i2c_probe_client);
        CK_EQ(v, 0x00, "smbus read_byte ok");
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #12");
        CK_EQ(st.smbus, 8u, "every smbus helper went through the bus");
    }

    /* ⑯ 注销客户端与适配器：还有客户端时 del_adapter 必须被拒。 */
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #13");
    CK_EQ(st.clients, 1u, "one client left");
    i2c_del_adapter(&s_i2c_adap);
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #14");
    CK_EQ(st.adapters, 1u, "del_adapter with a client attached is refused");
    s_i2c_saved_client = cli;
    i2c_unregister_device(s_i2c_saved_client);
    i2c_unregister_device(s_i2c_saved_client);      /* 重复注销：安全 */
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #15");
    CK_EQ(st.clients, 0u, "client table emptied");
    i2c_del_adapter(&s_i2c_adap);
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #16");
    CK_EQ(st.adapters, 0u, "adapter table emptied");

    /* ⑰ 表满必须响亮失败（不是悄悄丢）。 */
    {
        struct i2c_adapter a[ARK_LDRV_I2C_ADAPTER_MAX + 1u];
        uint32 i;

        for (i = 0u; i < ARK_LDRV_I2C_ADAPTER_MAX + 1u; i++) {
            memset(&a[i], 0, sizeof(a[i]));
            a[i].name = "i2c-fill";
            a[i].nr = 20u + i;
            a[i].algo = &s_i2c_algo_real;
        }
        for (i = 0u; i < ARK_LDRV_I2C_ADAPTER_MAX; i++) {
            CK_EQ(i2c_add_adapter(&a[i]), 0, "fill adapter table");
        }
        CK_EQ(i2c_add_adapter(&a[ARK_LDRV_I2C_ADAPTER_MAX]), -ENOMEM,
              "adapter table full is -ENOMEM");
        for (i = 0u; i < ARK_LDRV_I2C_ADAPTER_MAX; i++) {
            i2c_del_adapter(&a[i]);
        }
    }
    {
        struct i2c_board_info fb;

        memset(&fb, 0, sizeof(fb));
        fb.type = "fake-fill";
        s_i2c_adap2.name = "i2c-1";
        s_i2c_adap2.nr = 1u;
        s_i2c_adap2.algo = &s_i2c_algo_real;
        CK_EQ(i2c_add_adapter(&s_i2c_adap2), 0, "filler bus registers");
        {
            uint32 i;
            for (i = 0u; i < ARK_LDRV_I2C_CLIENT_MAX; i++) {
                fb.addr = (u16)(0x10u + i);
                ck(i2c_new_device(&s_i2c_adap2, &fb) != (struct i2c_client *)0,
                   "fill client table");
            }
            fb.addr = 0x40u;
            CK_PTR_EQ(i2c_new_device(&s_i2c_adap2, &fb), (struct i2c_client *)0,
                      "client table full is NULL");
        }
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #17");
        CK_EQ(st.clients, ARK_LDRV_I2C_CLIENT_MAX, "clients refused beyond the table");
        i2c_del_adapter(&s_i2c_adap2);   /* 还被客户端占用 -> 拒绝 */
        CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #18");
        CK_EQ(st.adapters, 1u, "bus stays while clients remain");
        /* 收尾：把这张表的客户端与适配器全部退回（reset 兜底）。 */
    }

    /* ⑱ reset 清空三张表与账本。 */
    arkrtos_ldrv_i2c_reset();
    CK_EQ(arkrtos_ldrv_i2c_stats(&st), 0, "i2c stats readable #19");
    CK_EQ(st.adapters, 0u, "reset clears adapters");
    CK_EQ(st.clients, 0u, "reset clears clients");
    CK_EQ(st.drivers, 0u, "reset clears drivers");
    CK_EQ(st.transfers, 0u, "reset clears the ledger");
    CK_EQ(arkrtos_ldrv_i2c_stats((arkrtos_ldrv_i2c_stats_t *)0),
          ARKRTOS_LDRV_ERR_PARAM, "null stats out is rejected");
}


/* ------------------------------------------------------------------
 * SPI 总线框架（第十五节）
 * ------------------------------------------------------------------ */

/* 假控制器：一笔传输按「把 rx_buf 填成 0x40 + 偏移、记住首字节与长度」来
 * 模拟一次真的交换；`s_spi_mode` 用来注入「回 -EIO」「回 1（消息到此为止）」
 * 「在 transfer_one 里重入」三种驱动/控制器写错或必须被拦住的情形。 */
static struct spi_controller s_spi_ctlr;
static struct spi_controller s_spi_ctlr2;
static struct spi_driver s_spi_drv;
static int s_spi_transfer_calls;
static int s_spi_set_cs_calls;
static int s_spi_cs_level;
static int s_spi_setup_calls;
static int s_spi_mode;
static int s_spi_reenter_rc;
static u8  s_spi_last_tx;
static u32 s_spi_last_len;
static int s_spi_probe_calls;
static int s_spi_remove_calls;
static int s_spi_probe_fail;
static struct spi_device *s_spi_probed;

static int spi_fake_setup(struct spi_device *spi)
{
    (void)spi;
    s_spi_setup_calls++;
    return 0;
}

static int spi_fake_set_cs(struct spi_device *spi, bool enable)
{
    (void)spi;
    s_spi_set_cs_calls++;
    s_spi_cs_level = enable ? 1 : 0;
    return 0;
}

static int spi_fake_transfer(struct spi_controller *ctlr,
                             struct spi_device *spi,
                             struct spi_transfer *xfer)
{
    unsigned i;

    (void)ctlr;
    s_spi_transfer_calls++;
    if (s_spi_mode == 1) {
        return -EIO;
    }
    if (s_spi_mode == 3) {
        /* 控制器在 transfer_one 里再发一条消息（重入）：本层一次只跑一条
         * 消息，必须被 -EBUSY 拦住而不是把状态机踩成两半。 */
        struct spi_message msg;
        struct spi_transfer x;
        static u8 b[2];

        memset(&x, 0, sizeof(x));
        x.tx_buf = b;
        x.len = 2u;
        spi_message_init(&msg);
        (void)spi_message_add_tail(&x, &msg);
        s_spi_reenter_rc = spi_sync(spi, &msg);
    }
    s_spi_last_len = xfer->len;
    if (xfer->tx_buf) {
        s_spi_last_tx = ((const u8 *)xfer->tx_buf)[0];
    }
    if (xfer->rx_buf) {
        for (i = 0u; i < xfer->len; i++) {
            ((u8 *)xfer->rx_buf)[i] = (u8)(0x40u + i);
        }
    }
    return (s_spi_mode == 2) ? 1 : 0;    /* 1 = 消息到此为止，不是错误 */
}

static int spi_fake_probe(struct spi_device *spi)
{
    s_spi_probe_calls++;
    if (s_spi_probe_fail) {
        return -EIO;
    }
    s_spi_probed = spi;
    spi_set_drvdata(spi, (void *)0x5678);
    return 0;
}

static int spi_fake_remove(struct spi_device *spi)
{
    (void)spi;
    s_spi_remove_calls++;
    return 0;
}

static void spi_ctlr_init(struct spi_controller *c, const char *name, u32 bus)
{
    memset(c, 0, sizeof(*c));
    c->name = name;
    c->bus_num = bus;
    c->num_chipselect = 4u;
    c->mode_bits = SPI_MODE_X_MASK;
    c->bits_per_word_mask = SPI_BPW_MASK(8u);
    c->min_speed_hz = 1000u;
    c->max_speed_hz = 1000000u;
    c->setup = spi_fake_setup;
    c->set_cs = spi_fake_set_cs;
    c->transfer_one = spi_fake_transfer;
}

static void test_spi(void)
{
    struct spi_controller bad;
    struct spi_board_info bi;
    struct spi_device *spi;
    struct spi_device *devs[ARK_LDRV_SPI_DEVICE_MAX];
    arkrtos_ldrv_spi_stats_t st;
    struct spi_message msg;
    struct spi_transfer x[ARK_LDRV_SPI_XFER_MAX + 1u];
    u8 txbuf[2];
    u8 rxbuf[2];
    u32 i;

    arkrtos_ldrv_spi_reset();

    /* ① 控制器登记：不能传数据的总线、无名、无片选、总线号重复都拒。 */
    CK_EQ(spi_register_controller((struct spi_controller *)0), -EINVAL,
          "null controller rejected");
    spi_ctlr_init(&bad, (const char *)0, 3u);
    CK_EQ(spi_register_controller(&bad), -EINVAL, "unnamed controller rejected");
    spi_ctlr_init(&bad, "spi-bad", 3u);
    bad.num_chipselect = 0u;
    CK_EQ(spi_register_controller(&bad), -EINVAL, "zero chipselect rejected");
    spi_ctlr_init(&bad, "spi-bad", 3u);
    bad.transfer_one = (int (*)(struct spi_controller *, struct spi_device *,
                                struct spi_transfer *))0;
    CK_EQ(spi_register_controller(&bad), -EOPNOTSUPP,
          "controller without transfer_one is not a bus");

    spi_ctlr_init(&s_spi_ctlr, "spi-fake", 3u);
    CK_EQ(spi_register_controller(&s_spi_ctlr), 0, "controller registers");
    CK_EQ(spi_register_controller(&s_spi_ctlr), -EBUSY, "same controller twice is -EBUSY");
    spi_ctlr_init(&s_spi_ctlr2, "spi-fake2", 3u);
    CK_EQ(spi_register_controller(&s_spi_ctlr2), -EBUSY,
          "duplicate bus number is -EBUSY");
    s_spi_ctlr2.bus_num = 4u;
    CK_EQ(spi_register_controller(&s_spi_ctlr2), 0, "second bus registers");
    CK_PTR_EQ(spi_busnum_to_master(3u), &s_spi_ctlr, "busnum 3 maps to the controller");
    CK_PTR_EQ(spi_busnum_to_master(4u), &s_spi_ctlr2, "busnum 4 maps to the second");
    CK_PTR_EQ(spi_busnum_to_master(9u), (struct spi_controller *)0,
              "unknown bus number is NULL, not auto-created");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #1");
    CK_EQ(st.controllers, 2u, "two controllers counted");

    /* ② 设备登记：坏参数一律 NULL 并进账本，而不是悄悄建成半个设备。 */
    memset(&bi, 0, sizeof(bi));
    bi.modalias = "fake-spi";
    bi.bus_num = 3u;
    bi.chip_select = 0u;
    CK_PTR_EQ(spi_new_device((struct spi_controller *)0, &bi),
              (struct spi_device *)0, "null controller -> NULL device");
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, (const struct spi_board_info *)0),
              (struct spi_device *)0, "null board info -> NULL device");
    bi.modalias = (const char *)0;
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, &bi), (struct spi_device *)0,
              "null modalias rejected");
    bi.modalias = "spi-name-that-is-longer-than-31-chars";
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, &bi), (struct spi_device *)0,
              "over-long modalias rejected (not truncated)");
    bi.modalias = "fake-spi";
    bi.chip_select = 4u;                       /* == num_chipselect */
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, &bi), (struct spi_device *)0,
              "chip_select out of range rejected");
    /* setup 口径：模式位、位宽、速率都是硬校验（本层不做静默钳位）。 */
    bi.chip_select = 0u;
    bi.max_speed_hz = 0u;                      /* 0 = 用控制器上限 */
    bi.mode = SPI_LOOP;                        /* 控制器只声明了 CPOL/CPHA */
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, &bi), (struct spi_device *)0,
              "unsupported mode is refused, not silently remapped");
    bi.mode = 0u;
    bi.max_speed_hz = 2000000u;                /* > 控制器 1 MHz */
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, &bi), (struct spi_device *)0,
              "speed above controller max is refused");
    bi.max_speed_hz = 500u;                    /* < 控制器 1 kHz */
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, &bi), (struct spi_device *)0,
              "speed below controller min is refused");
    bi.max_speed_hz = 0u;

    /* ③ 正常登记：默认位宽 8、速率落到控制器上限，setup 被调一次。 */
    s_spi_setup_calls = 0;
    spi = spi_new_device(&s_spi_ctlr, &bi);
    ck(spi != (struct spi_device *)0, "device registers with sane params");
    CK_EQ(s_spi_setup_calls, 1, "spi_setup called once at registration");
    CK_EQ(spi->bits_per_word, 8u, "bits_per_word defaults to 8");
    CK_EQ(spi->max_speed_hz, 1000000u, "speed 0 takes the controller max");
    CK_EQ(spi->registered, 1u, "device is registered");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #2");
    CK_EQ(st.devices, 1u, "device counted");
    CK_EQ(st.setup_errors, 3u, "three rejected setups counted (mode/speed high/speed low)");
    bi.chip_select = 0u;
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr, &bi), (struct spi_device *)0,
              "duplicate chip select on the same bus is refused");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #3");
    CK_EQ(st.cs_conflict, 1u, "chip-select conflict counted");

    /* ④ 驱动登记晚于设备：当场认领并 probe，clientdata round-trips。 */
    memset(&s_spi_drv, 0, sizeof(s_spi_drv));
    s_spi_drv.name = "fake-spi";
    s_spi_drv.probe = spi_fake_probe;
    s_spi_drv.remove = spi_fake_remove;
    CK_EQ(spi_register_driver(&s_spi_drv), 0, "spi driver registers");
    CK_EQ(spi_register_driver(&s_spi_drv), -EBUSY, "driver registered twice is -EBUSY");
    CK_EQ(s_spi_probe_calls, 1, "late driver probed the existing device");
    CK_PTR_EQ(s_spi_probed, spi, "probe got the right device");
    CK_PTR_EQ(spi_get_drvdata(spi), (void *)0x5678, "drvdata round-trips");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #4");
    CK_EQ(st.drivers, 1u, "driver counted");
    CK_EQ(st.probes, 1u, "probe counted");

    /* ⑤ probe 失败：devres 回卷、不绑驱动、账本记失败而不是探过。 */
    {
        struct spi_board_info fb;
        struct spi_device *spi2;

        memset(&fb, 0, sizeof(fb));
        fb.modalias = "fake-spi";
        fb.chip_select = 1u;
        s_spi_probe_fail = 1;
        spi2 = spi_new_device(&s_spi_ctlr, &fb);
        s_spi_probe_fail = 0;
        ck(spi2 != (struct spi_device *)0, "failed-probe device is still created");
        ck(spi2->driver == (struct spi_driver *)0, "failed device has no driver bound");
        CK_EQ(arkrtos_ldrv_devres_used(&spi2->dev), 0u, "devres unwound after probe failure");
        CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #5");
        CK_EQ(st.probe_failures, 1u, "probe failure counted");
        CK_EQ(st.probes, 1u, "failures do not count as probes");
        spi_unregister_device(spi2);
    }

    /* ⑥ 消息泵：两段（写命令 + 读回）、delay_usecs 真的走端口钩子。 */
    txbuf[0] = 0x9Fu;
    txbuf[1] = 0xA5u;
    memset(&x[0], 0, sizeof(x[0]));
    x[0].tx_buf = txbuf;
    x[0].len = 2u;
    memset(&x[1], 0, sizeof(x[1]));
    x[1].rx_buf = rxbuf;
    x[1].len = 2u;
    x[1].delay_usecs = 7u;
    spi_message_init(&msg);
    CK_EQ(spi_message_add_tail(&x[0], &msg), 0, "first segment appended");
    CK_EQ(spi_message_add_tail(&x[1], &msg), 0, "second segment appended");
    s_spi_set_cs_calls = 0;
    s_spi_transfer_calls = 0;
    g_delay_us_sum = 0u;
    CK_EQ(spi_sync(spi, &msg), 0, "two-segment message succeeds");
    CK_EQ(msg.status, 0, "message status is 0");
    CK_EQ(msg.actual_length, 4u, "actual_length covers both segments");
    CK_EQ(s_spi_transfer_calls, 2, "transfer_one ran once per segment");
    CK_EQ(s_spi_last_tx, 0x9Fu, "the controller saw the command byte of segment one");
    CK_EQ(s_spi_last_len, 2u, "segment length reached the controller");
    CK_EQ(s_spi_set_cs_calls, 2, "CS asserted and deasserted around the message");
    CK_EQ(s_spi_cs_level, 0, "CS left deasserted");
    CK_EQ((long)g_delay_us_sum, 7l, "delay_usecs went through the port hook");
    CK_EQ(rxbuf[0], 0x40u, "rx buffer was filled through the bus");
    CK_EQ(rxbuf[1], 0x41u, "rx buffer second byte");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #6");
    CK_EQ(st.messages, 1u, "message counted");
    CK_EQ(st.transfers, 2u, "transfers counted");
    CK_EQ(st.tx_bytes, 2u, "tx bytes counted");
    CK_EQ(st.rx_bytes, 2u, "rx bytes counted");

    /* ⑦ 快捷方式：write / read / write_then_read / w8r8 / w8r16（大端）。 */
    txbuf[0] = 0x11u;
    CK_EQ(spi_write(spi, txbuf, 1u), 0, "spi_write ok");
    CK_EQ(spi_read(spi, rxbuf, 2u), 0, "spi_read ok");
    CK_EQ(rxbuf[0], 0x40u, "spi_read saw the first byte");
    CK_EQ(spi_write_then_read(spi, txbuf, 1u, rxbuf, 2u), 0, "write_then_read ok");
    CK_EQ(spi_w8r8(spi, 0x05u), 0x40, "spi_w8r8 returns the byte");
    CK_EQ(spi_w8r16(spi, 0x05u), 0x4041, "spi_w8r16 is big-endian on the wire");
    CK_EQ(spi_write((struct spi_device *)0, txbuf, 1u), -EINVAL, "null device rejected");
    CK_EQ(spi_write(spi, (const void *)0, 1u), -EINVAL, "null tx buffer rejected");

    /* ⑧ 消息/段级参数的硬校验与「不允许悄悄丢段」。 */
    spi_message_init(&msg);
    CK_EQ(spi_sync(spi, &msg), -EINVAL, "empty message is -EINVAL");
    for (i = 0u; i < (u32)(ARK_LDRV_SPI_XFER_MAX + 1u); i++) {
        memset(&x[i], 0, sizeof(x[i]));
        x[i].tx_buf = txbuf;
        x[i].len = 1u;
    }
    spi_message_init(&msg);
    for (i = 0u; i < (u32)ARK_LDRV_SPI_XFER_MAX; i++) {
        CK_EQ(spi_message_add_tail(&x[i], &msg), 0, "append within the fixed array");
    }
    CK_EQ(spi_message_add_tail(&x[ARK_LDRV_SPI_XFER_MAX], &msg), -ENOSPC,
          "segment overflow is -ENOSPC, never a silent drop");
    spi_message_init(&msg);
    memset(&x[0], 0, sizeof(x[0]));
    spi_message_init(&msg);
    x[0].tx_buf = txbuf;
    x[0].len = 0u;                              /* 长度 0 */
    (void)spi_message_add_tail(&x[0], &msg);
    CK_EQ(spi_sync(spi, &msg), -EINVAL, "zero-length segment rejected");
    spi_message_init(&msg);
    memset(&x[0], 0, sizeof(x[0]));
    x[0].len = 2u;                              /* tx/rx 都空 */
    (void)spi_message_add_tail(&x[0], &msg);
    CK_EQ(spi_sync(spi, &msg), -EINVAL, "segment with no buffer rejected");
    spi_message_init(&msg);
    memset(&x[0], 0, sizeof(x[0]));
    x[0].tx_buf = txbuf;
    x[0].len = 2u;
    x[0].speed_hz = 2000000u;                   /* 超控制器上限 */
    (void)spi_message_add_tail(&x[0], &msg);
    CK_EQ(spi_sync(spi, &msg), -EINVAL, "per-transfer speed above max rejected");
    spi_message_init(&msg);
    memset(&x[0], 0, sizeof(x[0]));
    x[0].tx_buf = txbuf;
    x[0].len = 2u;
    x[0].bits_per_word = 16u;                   /* 控制器只支持 8 */
    (void)spi_message_add_tail(&x[0], &msg);
    CK_EQ(spi_sync(spi, &msg), -EINVAL, "per-transfer bits_per_word outside mask rejected");

    /* ⑨ transfer_one 回 1 = 消息到此为止（不是错误）；回负 = 失败并计错。 */
    memset(&x[0], 0, sizeof(x[0]));
    x[0].tx_buf = txbuf;
    x[0].len = 1u;
    spi_message_init(&msg);
    (void)spi_message_add_tail(&x[0], &msg);
    (void)spi_message_add_tail(&x[0], &msg);
    s_spi_mode = 2;
    s_spi_transfer_calls = 0;
    CK_EQ(spi_sync(spi, &msg), 0, "transfer_one returning 1 ends the message cleanly");
    CK_EQ(s_spi_transfer_calls, 1, "the pump stopped after the first segment");
    CK_EQ(msg.actual_length, 1u, "actual_length stops where the controller stopped");
    s_spi_mode = 1;
    spi_message_init(&msg);
    (void)spi_message_add_tail(&x[0], &msg);
    CK_EQ(spi_sync(spi, &msg), -EIO, "controller error propagates");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #7");
    CK_EQ(st.errors, 1u, "controller error counted");
    s_spi_mode = 3;
    spi_message_init(&msg);
    (void)spi_message_add_tail(&x[0], &msg);
    s_spi_reenter_rc = 0;
    CK_EQ(spi_sync(spi, &msg), 0, "outer message still succeeds");
    CK_EQ(s_spi_reenter_rc, -EBUSY, "re-entrant message is -EBUSY");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #8");
    CK_EQ(st.busy, 1u, "re-entrancy counted");
    s_spi_mode = 0;

    /* ⑩ cs_change：段后翻转片选（撤 -> 再拉），只有控制器有 set_cs 才生效。 */
    memset(&x[0], 0, sizeof(x[0]));
    x[0].tx_buf = txbuf;
    x[0].len = 1u;
    x[0].cs_change = 1u;
    spi_message_init(&msg);
    (void)spi_message_add_tail(&x[0], &msg);
    s_spi_set_cs_calls = 0;
    CK_EQ(spi_sync(spi, &msg), 0, "message with cs_change succeeds");
    CK_EQ(s_spi_set_cs_calls, 4, "cs_change toggles CS (assert, off/on, deassert)");

    /* ⑪ 还有设备挂着就不许摘控制器；驱动注销要调 remove 并解绑。 */
    CK_EQ(spi_unregister_controller(&s_spi_ctlr), -EBUSY,
          "controller with devices attached is -EBUSY");
    spi_unregister_driver(&s_spi_drv);
    CK_EQ(s_spi_remove_calls, 1, "remove called on driver unregister");
    ck(spi->driver == (struct spi_driver *)0, "device unbound");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #9");
    CK_EQ(st.drivers, 0u, "driver table emptied");

    /* ⑫ 设备表满必须响亮失败；注销设备后设备数回 0。 */
    spi_unregister_device(spi);         /* 先腾出总表里那一个位置 */
    memset(&bi, 0, sizeof(bi));
    bi.modalias = "fake-spi";
    bi.max_speed_hz = 1000000u;
    s_spi_ctlr2.num_chipselect = 8u;
    for (i = 0u; i < (u32)ARK_LDRV_SPI_DEVICE_MAX; i++) {
        bi.chip_select = (u16)i;
        devs[i] = spi_new_device(&s_spi_ctlr2, &bi);
        ck(devs[i] != (struct spi_device *)0, "fill device table");
    }
    bi.chip_select = 5u;
    CK_PTR_EQ(spi_new_device(&s_spi_ctlr2, &bi), (struct spi_device *)0,
              "device table full is NULL");
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #10");
    CK_EQ(st.devices, (uint32)ARK_LDRV_SPI_DEVICE_MAX, "devices refused beyond the table");
    for (i = 0u; i < (u32)ARK_LDRV_SPI_DEVICE_MAX; i++) {
        spi_unregister_device(devs[i]);
    }
    spi_unregister_device(spi);
    spi_unregister_device(spi);            /* 重复注销：安全 */
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #11");
    CK_EQ(st.devices, 0u, "device table emptied");
    CK_EQ(spi_unregister_controller(&s_spi_ctlr), 0, "controller unregisters");
    CK_EQ(spi_unregister_controller(&s_spi_ctlr2), 0, "second controller unregisters");
    CK_EQ(spi_unregister_controller(&s_spi_ctlr), -ENODEV, "stale controller is -ENODEV");
    spi_unregister_driver(&s_spi_drv);   /* 再注销一次：空操作，不崩 */

    /* ⑬ reset 清空三张表与账本；空指针出参被拒。 */
    arkrtos_ldrv_spi_reset();
    CK_EQ(arkrtos_ldrv_spi_stats(&st), 0, "spi stats readable #12");
    CK_EQ(st.controllers, 0u, "reset clears controllers");
    CK_EQ(st.devices, 0u, "reset clears devices");
    CK_EQ(st.drivers, 0u, "reset clears drivers");
    CK_EQ(st.messages, 0u, "reset clears the ledger");
    CK_EQ(arkrtos_ldrv_spi_stats((arkrtos_ldrv_spi_stats_t *)0),
          ARKRTOS_LDRV_ERR_PARAM, "null stats out is rejected");
}

/* ---------------------------------------------------------------- iommu */

static int s_iommu_root;
static int s_iommu_map_calls;
static int s_iommu_unmap_calls;
static int s_iommu_tlb_calls;
static int s_iommu_domain_alls;
static int s_iommu_domain_frees;
static int s_iommu_map_mode;    /* 0 正常，1 回 -EIO */
static int s_iommu_unmap_short; /* >0：少撤这么多字节 */
static long s_iommu_pt_lie;     /* 交叉核对时页表读回多加的偏移 */
static int s_iommu_fault_calls;
static int s_iommu_fault_rc;
static unsigned long s_iommu_fault_iova;
static int s_iommu_fault_flags;

/* 假页表：记录板级"真的建了哪几条映射"，iova_to_phys 从它读回 —— 交叉核对
 * 要有真东西可核，否则 phys_mismatch 永远是 0，等于没验。 */
struct s_iommu_pt {
    arkrtos_uptr_t iova;
    arkrtos_uptr_t paddr;
    arkrtos_uptr_t size;
};
static struct s_iommu_pt s_iommu_pt[8];
static unsigned int s_iommu_pt_n;

static void *iommu_fake_domain_alloc(void)
{
    s_iommu_domain_alls++;
    return (void *)&s_iommu_root;
}

static void iommu_fake_domain_free(void *priv)
{
    ck(priv == (void *)&s_iommu_root, "domain_free gets the root back");
    s_iommu_domain_frees++;
}

static int32 iommu_fake_map(void *priv, arkrtos_uptr_t iova,
                            arkrtos_uptr_t paddr, arkrtos_uptr_t size,
                            uint32 prot)
{
    ck(priv == (void *)&s_iommu_root, "map gets the root");
    ck(prot != 0u, "map only sees a non-zero prot");
    s_iommu_map_calls++;
    if (s_iommu_map_mode == 1) {
        return -EIO;
    }
    if (s_iommu_pt_n < 8u) {
        s_iommu_pt[s_iommu_pt_n].iova = iova;
        s_iommu_pt[s_iommu_pt_n].paddr = paddr;
        s_iommu_pt[s_iommu_pt_n].size = size;
        s_iommu_pt_n++;
    }
    return 0;
}

static arkrtos_uptr_t iommu_fake_unmap(void *priv, arkrtos_uptr_t iova,
                                       arkrtos_uptr_t size)
{
    unsigned int i;

    ck(priv == (void *)&s_iommu_root, "unmap gets the root");
    s_iommu_unmap_calls++;
    for (i = 0u; i < s_iommu_pt_n; i++) {
        if (s_iommu_pt[i].iova == iova && s_iommu_pt[i].size == size) {
            unsigned int k;

            for (k = i; k + 1u < s_iommu_pt_n; k++) {
                s_iommu_pt[k] = s_iommu_pt[k + 1u];
            }
            s_iommu_pt_n--;
            break;
        }
    }
    return (s_iommu_unmap_short > 0) ? (size - (arkrtos_uptr_t)s_iommu_unmap_short)
                                     : size;
}

static arkrtos_uptr_t iommu_fake_iova_to_phys(void *priv, arkrtos_uptr_t iova)
{
    unsigned int i;

    (void)priv;
    for (i = 0u; i < s_iommu_pt_n; i++) {
        if (iova >= s_iommu_pt[i].iova &&
            iova < s_iommu_pt[i].iova + s_iommu_pt[i].size) {
            return (arkrtos_uptr_t)((long)(s_iommu_pt[i].paddr +
                                           (iova - s_iommu_pt[i].iova)) +
                                    s_iommu_pt_lie);
        }
    }
    return 0u;
}

static void iommu_fake_tlb_sync(void *priv, arkrtos_uptr_t iova,
                                arkrtos_uptr_t size, int all)
{
    (void)priv;
    (void)iova;
    (void)size;
    ck(all == 0, "tlb_sync is asked for the range, not the whole TLB");
    s_iommu_tlb_calls++;
}

static int iommu_fake_fault(struct iommu_domain *domain, struct device *dev,
                            unsigned long iova, int flags, void *token)
{
    ck(domain != (struct iommu_domain *)0, "fault carries the domain");
    ck(dev != (struct device *)0, "fault carries the device");
    ck(token == (void *)&s_iommu_root, "fault carries the token");
    s_iommu_fault_calls++;
    s_iommu_fault_iova = iova;
    s_iommu_fault_flags = flags;
    return s_iommu_fault_rc;
}

static const struct arkrtos_ldrv_iommu_ops s_iommu_fake_ops = {
    "fake-iommu",
    65536u,
    iommu_fake_domain_alloc,
    iommu_fake_domain_free,
    iommu_fake_map,
    iommu_fake_unmap,
    iommu_fake_iova_to_phys,
    iommu_fake_tlb_sync,
};

static const struct arkrtos_ldrv_iommu_ops s_iommu_bad_window_ops = {
    "bad-window",
    3000u,          /* 不是 2 的幂，也不到一页 */
    iommu_fake_domain_alloc,
    iommu_fake_domain_free,
    iommu_fake_map,
    iommu_fake_unmap,
    iommu_fake_iova_to_phys,
    iommu_fake_tlb_sync,
};

static void test_iommu(void)
{
    struct iommu_domain *dom;
    struct iommu_domain *dom2;
    struct device devs[ARK_LDRV_IOMMU_DEV_MAX + 1];
    arkrtos_ldrv_iommu_stats_t st;
    unsigned int i;

    printf("== iommu ==\n");
    arkrtos_ldrv_iommu_reset();
    (void)arkrtos_ldrv_iommu_set_ops((const struct arkrtos_ldrv_iommu_ops *)0);
    s_iommu_map_calls = 0;
    s_iommu_unmap_calls = 0;
    s_iommu_tlb_calls = 0;
    s_iommu_domain_alls = 0;
    s_iommu_domain_frees = 0;
    s_iommu_map_mode = 0;
    s_iommu_unmap_short = 0;
    s_iommu_pt_lie = 0;
    s_iommu_fault_calls = 0;
    s_iommu_fault_rc = 0;
    s_iommu_pt_n = 0u;
    memset(devs, 0, sizeof(devs));

    /* ① 没有板级 ops：申请域回 NULL、映射响亮失败。没有隔离就必须说没有，
     * 不许拿"恒等映射"顶替。 */
    CK_PTR_EQ(iommu_domain_alloc(IOMMU_DOMAIN_UNMANAGED),
              (struct iommu_domain *)0, "no ops -> domain_alloc is NULL");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable");
    CK_EQ(st.no_ops, 1u, "no_ops counted");
    CK_EQ(st.domains, 0u, "no domains yet");
    CK_EQ(iommu_map((struct iommu_domain *)0, 0x1000ul, 0x9000ul, 0x1000ul,
                    IOMMU_READ),
          -EINVAL, "map on a NULL domain is refused");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #1b");
    CK_EQ(st.bad_param, 1u, "bad_param counted on the NULL domain");

    /* ② 板级窗口写错（不是 2 的幂）：申请域直接回 NULL，不按最大值截一段。 */
    (void)arkrtos_ldrv_iommu_set_ops(&s_iommu_bad_window_ops);
    CK_PTR_EQ(iommu_domain_alloc(IOMMU_DOMAIN_DMA),
              (struct iommu_domain *)0, "bad window -> no domain");
    CK_EQ(s_iommu_domain_alls, 0, "bad window never reaches domain_alloc");

    /* ③ 正常 ops：域分配、类型校验、表满。 */
    (void)arkrtos_ldrv_iommu_set_ops(&s_iommu_fake_ops);
    CK_PTR_EQ(iommu_domain_alloc(7),
              (struct iommu_domain *)0, "unknown domain type is refused");
    dom = iommu_domain_alloc(IOMMU_DOMAIN_UNMANAGED);
    ck(dom != (struct iommu_domain *)0, "unmanaged domain allocated");
    CK_EQ(s_iommu_domain_alls, 1, "domain_alloc called once");
    dom2 = iommu_domain_alloc(IOMMU_DOMAIN_IDENTITY);
    ck(dom2 != (struct iommu_domain *)0, "identity domain allocated");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #2");
    CK_EQ(st.domains, 2u, "two domains live");
    CK_PTR_EQ(iommu_domain_alloc(IOMMU_DOMAIN_DMA),
              (struct iommu_domain *)0, "domain table full -> NULL");

    /* ④ 参数/对齐/窗口/权限：每一条都必须拒绝，且都记 bad_param。 */
    CK_EQ(iommu_map(dom, 0x1000ul, 0x9000ul, 0ul, IOMMU_READ), -EINVAL,
          "size 0 refused");
    CK_EQ(iommu_map(dom, 0x1001ul, 0x9000ul, 0x1000ul, IOMMU_READ), -EINVAL,
          "unaligned iova refused");
    CK_EQ(iommu_map(dom, 0x1000ul, 0x9001ul, 0x1000ul, IOMMU_READ), -EINVAL,
          "unaligned paddr refused");
    CK_EQ(iommu_map(dom, 0x1000ul, 0x9000ul, 0x800ul, IOMMU_READ), -EINVAL,
          "sub-page size refused");
    CK_EQ(iommu_map(dom, 0x1000ul, 0x9000ul, 0x1000ul, 0), -EINVAL,
          "prot 0 refused");
    CK_EQ(iommu_map(dom, 0x1000ul, 0x9000ul, 0x1000ul, 1 << 2), -EINVAL,
          "unknown prot bit refused");
    CK_EQ(iommu_map(dom, 0xf000ul, 0x9000ul, 0x2000ul, IOMMU_READ), -EINVAL,
          "range past the window refused");
    CK_EQ(s_iommu_map_calls, 0, "no rejected request reached the board");
    CK_EQ(iommu_map(dom2, 0x1000ul, 0x9000ul, 0x1000ul, IOMMU_READ), -EINVAL,
          "identity domain refuses mappings");

    /* ⑤ 成功映射：板级 map 一次、tlb_sync 一次、账本加一条。 */
    CK_EQ(iommu_map(dom, 0x1000ul, 0x9000ul, 0x2000ul,
                    IOMMU_READ | IOMMU_WRITE), 0, "map succeeds");
    CK_EQ(s_iommu_map_calls, 1, "board map called once");
    CK_EQ(s_iommu_tlb_calls, 1, "tlb_sync called once after map");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #3");
    CK_EQ(st.maps, 1u, "maps counted");
    CK_EQ(st.mappings, 1u, "one mapping live");
    CK_EQ(st.mapped_bytes, 0x2000u, "mapped bytes counted");

    /* ⑥ 重叠：iova 落在已有条目里就 -EEXIST，不去问板级。 */
    CK_EQ(iommu_map(dom, 0x2000ul, 0xa000ul, 0x1000ul, IOMMU_READ), -EEXIST,
          "overlapping iova refused");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #4");
    CK_EQ(st.overlap, 1u, "overlap counted");
    CK_EQ(s_iommu_map_calls, 1, "overlap never reached the board");

    /* ⑦ 查询：账本为准，并和板级页表交叉核对。 */
    CK_EQ((unsigned long)iommu_iova_to_phys(dom, 0x1000ul), 0x9000ul,
          "iova 0x1000 -> pa 0x9000");
    CK_EQ((unsigned long)iommu_iova_to_phys(dom, 0x2ffcul), 0xaffcul,
          "offset inside the mapping is preserved");
    CK_EQ((unsigned long)iommu_iova_to_phys(dom, 0x3000ul), 0ul,
          "unmapped iova reads 0");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #5");
    CK_EQ(st.phys_mismatch, 0u, "page table agrees with the ledger");
    s_iommu_pt_lie = 0x1000;
    (void)iommu_iova_to_phys(dom, 0x1000ul);
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #6");
    CK_EQ(st.phys_mismatch, 1u, "a lying page table is caught");
    s_iommu_pt_lie = 0;

    /* ⑧ 板级 map 失败：原样回 -EIO，账本记 map_failures，不留条目。 */
    s_iommu_map_mode = 1;
    CK_EQ(iommu_map(dom, 0x4000ul, 0xc000ul, 0x1000ul, IOMMU_READ), -EIO,
          "board map failure is reported");
    s_iommu_map_mode = 0;
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #7");
    CK_EQ(st.map_failures, 1u, "map_failures counted");
    CK_EQ(st.mappings, 1u, "failed map left no entry");

    /* ⑨ 条目录满：8 条全用上之后 -ENOSPC，且不进板级。 */
    for (i = 0u; i < (unsigned int)(ARK_LDRV_IOMMU_MAP_MAX - 1); i++) {
        CK_EQ(iommu_map(dom, 0x4000ul + (unsigned long)i * 0x1000ul,
                        0xc000ul + (unsigned long)i * 0x1000ul, 0x1000ul,
                        IOMMU_READ), 0, "fill the map table");
    }
    CK_EQ(iommu_map(dom, 0xb000ul, 0xf000ul, 0x1000ul, IOMMU_READ), -ENOSPC,
          "map table full -> -ENOSPC");

    /* ⑩ 撤销：只认整条命中。半撤返回 0 并记 unmap_misses，板级也不会被叫。 */
    CK_EQ(iommu_unmap(dom, 0x1000ul, 0x1000ul), 0ul,
          "partial unmap is refused");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #8");
    CK_EQ(st.unmap_misses, 1u, "unmap_misses counted");
    CK_EQ(s_iommu_unmap_calls, 0, "partial unmap never reached the board");
    CK_EQ(iommu_unmap(dom, 0x1000ul, 0x2000ul), 0x2000ul, "whole entry unmapped");
    CK_EQ(s_iommu_unmap_calls, 1, "board unmap called once");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #9");
    CK_EQ(st.unmaps, 1u, "unmaps counted");
    CK_EQ(st.mappings, (uint32)(ARK_LDRV_IOMMU_MAP_MAX - 1), "entry removed");

    /* ⑪ 板级少撤：账本不跟着改（否则真释放内存时会有人拿到还被映射的页）。 */
    s_iommu_unmap_short = 0x1000;
    CK_EQ(iommu_unmap(dom, 0x4000ul, 0x1000ul), 0ul,
          "board unmapping too little is reported as 0");
    s_iommu_unmap_short = 0;
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #10");
    CK_EQ(st.unmap_misses, 2u, "short unmap counted as a miss");
    CK_EQ(st.mappings, (uint32)(ARK_LDRV_IOMMU_MAP_MAX - 1),
          "short unmap keeps the entry");

    /* ⑫ 设备绑定：一个设备同时只能挂一个域；重复挂 -EBUSY；表满 -ENOSPC。 */
    devs[0].init_name = "iommu-dev0";
    CK_EQ(iommu_attach_device(dom, &devs[0]), 0, "attach succeeds");
    CK_EQ(iommu_attach_device(dom2, &devs[0]), -EBUSY, "second attach refused");
    CK_PTR_EQ(iommu_get_domain_for_dev(&devs[0]), dom, "device keeps its domain");
    for (i = 1u; i < (unsigned int)ARK_LDRV_IOMMU_DEV_MAX; i++) {
        devs[i].init_name = "iommu-dev";
        CK_EQ(iommu_attach_device(dom, &devs[i]), 0, "attach fills the table");
    }
    CK_EQ(iommu_attach_device(dom, &devs[ARK_LDRV_IOMMU_DEV_MAX]), -ENOSPC,
          "device table full -> -ENOSPC");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #11");
    CK_EQ(st.attached, (uint32)ARK_LDRV_IOMMU_DEV_MAX, "attached counted");

    /* ⑬ 缺页上报：没处理函数 / 处理函数返回非 0 都算未处理，且不自动解绑。 */
    CK_EQ(arkrtos_ldrv_iommu_report_fault(&devs[0], 0x1000ul, 1u), -EINVAL,
          "fault without a handler is unhandled");
    CK_EQ(iommu_set_fault_handler(dom, iommu_fake_fault, (void *)&s_iommu_root),
          0, "fault handler installed");
    CK_EQ(arkrtos_ldrv_iommu_report_fault(&devs[0], 0x1234ul, 2u), 0,
          "handled fault returns 0");
    CK_EQ(s_iommu_fault_calls, 1, "handler called once");
    CK_EQ((long)s_iommu_fault_iova, 0x1234l, "handler sees the fault address");
    CK_EQ(s_iommu_fault_flags, 2, "handler sees the fault flags");
    s_iommu_fault_rc = 7;
    CK_EQ(arkrtos_ldrv_iommu_report_fault(&devs[0], 0x1234ul, 2u), 7,
          "unhandled fault propagates the handler's verdict");
    s_iommu_fault_rc = 0;
    CK_EQ(arkrtos_ldrv_iommu_report_fault(&devs[ARK_LDRV_IOMMU_DEV_MAX], 0ul,
                                          0u), -ENODEV,
          "fault on an unattached device is refused");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #12");
    CK_EQ(st.faults, 4u, "faults counted");
    CK_EQ(st.faults_handled, 1u, "handled faults counted");
    CK_EQ(st.faults_unhandled, 3u, "unhandled faults counted");
    CK_PTR_EQ(iommu_get_domain_for_dev(&devs[0]), dom,
              "an unhandled fault does not detach the device");

    /* ⑭ 解绑与释放域：设备跟着域一起摘（按域遍历），映射逐条交还板级。 */
    iommu_detach_device(dom, &devs[1]);
    CK_PTR_EQ(iommu_get_domain_for_dev(&devs[1]), (struct iommu_domain *)0,
              "detach clears the binding");
    iommu_domain_free(dom2);
    CK_EQ(s_iommu_domain_frees, 1, "domain_free reached the board");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #13");
    CK_EQ(st.domains, 1u, "one domain left");
    CK_EQ(st.attached, (uint32)(ARK_LDRV_IOMMU_DEV_MAX - 1u),
          "devices attached to the freed domain are gone");
    iommu_domain_free(dom);
    CK_EQ(s_iommu_domain_frees, 2, "second domain freed");
    CK_EQ(s_iommu_unmap_calls, 2 + (int)(ARK_LDRV_IOMMU_MAP_MAX - 1),
          "domain_free hands every mapping back");
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #14");
    CK_EQ(st.domains, 0u, "no domains left");
    CK_EQ(st.mappings, 0u, "no mappings left");
    CK_EQ(st.mapped_bytes, 0u, "mapped bytes back to 0");
    CK_EQ(st.attached, 0u, "no devices left");

    /* ⑮ 有板级 ops 但域表已空时映射照样拒绝；reset 清账本。 */
    CK_EQ(iommu_map(dom, 0x1000ul, 0x9000ul, 0x1000ul, IOMMU_READ), -EINVAL,
          "map on a freed domain is refused");
    arkrtos_ldrv_iommu_reset();
    CK_EQ(arkrtos_ldrv_iommu_stats(&st), 0, "iommu stats readable #15");
    CK_EQ(st.maps, 0u, "reset clears the ledger");
    CK_EQ(st.bad_param, 0u, "reset clears bad_param");
    CK_EQ(arkrtos_ldrv_iommu_stats((arkrtos_ldrv_iommu_stats_t *)0),
          ARKRTOS_LDRV_ERR_PARAM, "null stats out is rejected");
    (void)arkrtos_ldrv_iommu_set_ops((const struct arkrtos_ldrv_iommu_ops *)0);
}

/* ------------------------------------------------------------------
 * GPIO 中断链：gpiochip_irqchip_add（域）+ gpiochip_set_chained_irqchip（父线）
 *
 * 这一段的「静默错法」有四种，宿主上都能抓：
 *   ① 没有 irqchip 却给了编号 —— gpio_to_irq 必须 -ENOSYS，不能猜；
 *   ② 域切出来的一批 virq 是两个 bank 共用的 —— 每个 chip 的 virq 必须是
 *      自己那段（域基址 + 线偏移），否则 bank1 的线 0 与 bank0 的线 32 撞；
 *   ③ 级联父线只是「登记了一下」而没真的分发 —— 父线处理器里必须能通过
 *      irq_find_mapping + generic_handle_irq 把子线的事件送进内核核心；
 *   ④ handle_level_irq 的出口守卫丢了 —— 处理器里 disable_irq_nosync 之后
 *      不许被流处理器自动放开（电平型会活锁）。
 * ------------------------------------------------------------------ */
static int g_chain_ack_n;
static int g_chain_mask_n;
static int g_chain_unmask_n;
static unsigned int g_chain_type;
static int g_chain_child_n;
static int g_chain_parent_n;
static unsigned int g_chain_isr_bits;

static void chain_mask(struct irq_data *d)
{
    (void)d;
    g_chain_mask_n++;
}
static void chain_unmask(struct irq_data *d)
{
    (void)d;
    g_chain_unmask_n++;
}
static void chain_ack(struct irq_data *d)
{
    (void)d;
    g_chain_ack_n++;
}
static int chain_set_type(struct irq_data *d, unsigned int type)
{
    (void)d;
    g_chain_type = type;
    return 0;
}

static struct irq_chip s_chain_irq_chip = {
    "gpio-chain", chain_mask, chain_unmask, chain_ack, chain_set_type,
    0                              /* irq_set_wake：这条级联线没有唤醒通路 */
};

/* 父线处理器：照 Linux gpio-mxc 的写法读子控制器的挂起位，逐位送进核心。 */
static void chain_parent(struct irq_desc *desc)
{
    struct gpio_chip *gc = (struct gpio_chip *)irq_desc_get_handler_data(desc);
    unsigned int virq;

    g_chain_parent_n++;
    if ((g_chain_isr_bits & (1u << 3)) != 0u) {
        virq = irq_find_mapping(gc->irqdomain, 3u);
        if (virq != 0u) {
            generic_handle_irq(virq);
        }
    }
}

static irqreturn_t chain_child_isr(int irq, void *dev_id)
{
    (void)irq;
    (void)dev_id;
    g_chain_child_n++;
    return IRQ_HANDLED;
}

static void test_gpio_irq_chain(void)
{
    static struct fake_gpio gc;
    arkrtos_ldrv_irq_domain_stats_t ds;
    unsigned int virq;
    unsigned int parent = 9u;   /* 假控制器（0..31）里一条父线 */

    printf("== gpio irq chain ==\n");
    CK_EQ(arkrtos_ldrv_reset(), 0, "reset before gpio irq tests");
    CK_EQ(arkrtos_irq_reset(), 0, "irq ledger reset");
    CK_EQ(arkrtos_irq_chip_register(&s_test_irq_chip), 0,
          "parent controller registered");
    g_chain_ack_n = 0;
    g_chain_mask_n = 0;
    g_chain_unmask_n = 0;
    g_chain_type = 0u;
    g_chain_child_n = 0;
    g_chain_parent_n = 0;
    g_chain_isr_bits = 0u;

    fill_fake(&gc, "chain", -1, 32);
    CK_EQ(gpiochip_add_data(&gc.chip, 0), 0, "chain chip added");

    /* ① 没登记 irqchip：不许猜编号。 */
    CK_EQ(gpio_to_irq(3u), -ENOSYS, "no irqchip -> gpio_to_irq is -ENOSYS");

    /* ② 域：参数校验 + 每个 chip 一段连续 virq。 */
    CK_EQ(gpiochip_irqchip_add(&gc.chip, (struct irq_chip *)0, 0,
                               handle_level_irq, IRQ_TYPE_LEVEL_LOW),
          -EINVAL, "null irqchip rejected");
    CK_EQ(gpiochip_irqchip_add(&gc.chip, &s_chain_irq_chip, 0,
                               handle_level_irq, IRQ_TYPE_LEVEL_LOW), 0,
          "irqchip added (linear domain)");
    CK_EQ(gpiochip_irqchip_add(&gc.chip, &s_chain_irq_chip, 0,
                               handle_level_irq, IRQ_TYPE_LEVEL_LOW), -EBUSY,
          "second irqchip add on the same chip is -EBUSY");
    virq = (unsigned int)gpio_to_irq(3u);
    CK_EQ((int)virq, (int)(ARKRTOS_IRQ_DOMAIN_BASE + 3u),
          "virq = domain base + line offset");
    CK_EQ((int)gpio_to_irq(32u), -EINVAL, "line past ngpio is refused");
    ck(gc.chip.irqdomain != (struct irq_domain *)0, "chip records its domain");

    /* ③ 申请：触发类型编程到 irq_chip，然后上使能；handler 挂在子线上。 */
    CK_EQ(request_irq(virq, chain_child_isr, IRQF_TRIGGER_LOW, "chain", &gc), 0,
          "child line requested");
    CK_EQ((int)g_chain_type, (int)IRQ_TYPE_LEVEL_LOW,
          "trigger type programmed through gpio irq_chip");
    CK_EQ(g_chain_unmask_n, 1, "child line unmasked on request");

    /* ④ 父线级联：挂上即上使能；没有控制器覆盖的线要响亮拒绝。 */
    CK_EQ(gpiochip_set_chained_irqchip(&gc.chip, &s_chain_irq_chip, 300u,
                                       chain_parent), -ENODEV,
          "parent line nobody owns is refused (-ENODEV)");
    CK_EQ(gpiochip_set_chained_irqchip(&gc.chip, &s_chain_irq_chip, parent,
                                       chain_parent), 0,
          "chained parent attached");

    /* ⑤ 一次真分发：父线 → generic_handle_irq → handle_level_irq → action。 */
    g_chain_isr_bits = 1u << 3;
    CK_EQ(arkrtos_irq_dispatch(parent), ARKRTOS_IRQ_HANDLED,
          "parent line dispatch handled");
    CK_EQ(g_chain_parent_n, 1, "parent handler ran");
    CK_EQ(g_chain_child_n, 1, "child handler ran through generic_handle_irq");
    /* 应答两次是分层的结果，不是重复：电平流处理器先 ack（Linux 语义，
     * 先清挂起再跑处理器），内核核心在返回前**再** ack 一次 —— 核心对
     * 「无人认领」的线也必须应答，不能指望流处理器一定存在。写 1 清零的
     * 寄存器重写一次无害（QEMU 的 ISR 同样只置不清）。 */
    CK_EQ(g_chain_ack_n, 2, "level flow + core both acknowledged the child line");
    CK_EQ(g_chain_mask_n, 1, "level flow masked before running the handler");
    CK_EQ(g_chain_unmask_n, 2, "level flow unmasked on exit");

    /* ⑥ 电平型出口守卫：处理器里 disable_irq_nosync 之后不许被自动放开。 */
    disable_irq_nosync(virq);
    g_chain_isr_bits = 1u << 3;
    CK_EQ(arkrtos_irq_dispatch(parent), ARKRTOS_IRQ_HANDLED,
          "second dispatch while software-masked");
    CK_EQ(g_chain_child_n, 2, "child handler still called (mask is software)");
    CK_EQ(g_chain_unmask_n, 2,
          "unmask skipped: a handler that disabled its own line stays masked");
    CK_EQ(arkrtos_irq_is_masked(virq), 1u, "ledger says masked");
    enable_irq(virq);
    CK_EQ(arkrtos_irq_is_masked(virq), 0u, "re-enabled by the driver");

    /* ⑦ 域账本：一个域、32 条映射、若干 desc；注销域必须先放处理器。 */
    CK_EQ(arkrtos_ldrv_irq_domain_stats(&ds), 0, "domain stats readable");
    CK_EQ(ds.domains, 1u, "one domain live");
    CK_EQ(ds.maps, 32u, "32 mappings");
    CK_EQ(ds.generic_calls, 2u, "two generic dispatches counted");
    CK_EQ(ds.chained_calls, 2u, "two chained dispatches counted");
    CK_EQ(ds.bad_calls, 0u, "no bad calls");
    CK_EQ(ds.type_missing, 0u, "type was programmed");
    {
        unsigned int i;
        int left = 0;

        for (i = 0u; i < 32u; i++) {
            if (irq_find_mapping(gc.chip.irqdomain, i) == 0u) {
                left++;
            }
        }
        CK_EQ(left, 0, "every line has a mapping (no lazy gaps)");
    }

    free_irq(virq, &gc);
    CK_EQ(irq_set_chained_handler_and_data(parent, (irq_flow_handler_t)0, 0), 0,
          "chained parent detached");
    gpiochip_irqchip_remove(&gc.chip);
    CK_EQ(gpio_to_irq(3u), -ENOSYS, "irqchip removed -> back to -ENOSYS");
    gpiochip_remove(&gc.chip);
    /* 假父控制器也得摘：留着它，下一个用例的 arkrtos_irq_reset() 会以
     * ERR_STATE 响亮拒绝（"还挂着东西"),而报错点离真正的漏点很远。 */
    CK_EQ(arkrtos_irq_chip_unregister(&s_test_irq_chip), 0,
          "parent controller unregistered");
}

/* ---- 唤醒源与亲和性（2026-12-02）------------------------------------
 *
 * 这两块都是「单核上只能说一半」的接口，判据因此不是「配上了」，而是
 * **答不上来时怎么拒绝**：
 *   - 没有 desc → -ENXIO（不是 -EINVAL：区别是「线没绑定」还是「参数错」）；
 *   - 控制器没实现 irq_set_wake → -EOPNOTSUPP，且 wake_depth 保持 0；
 *   - 控制器编程失败 → 错误原样上报，计数回滚，不让驱动以为已撤销；
 *   - 亲和性：带 CPU0 接受，空掩码 / 不含 CPU0 拒绝；NULL 只有 hint 接受。
 */

static unsigned int s_wake_on;      /* 假 chip 的「硬件」状态 */
static unsigned int s_wake_calls;   /* irq_set_wake 被调次数 */

static int wake_capable_set(struct irq_data *d, unsigned int on)
{
    (void)d;
    s_wake_calls++;
    s_wake_on = on;
    return 0;
}

static int wake_failing_set(struct irq_data *d, unsigned int on)
{
    (void)d;
    (void)on;
    return -ENOSYS;     /* 「这条线归别的子系统管」那种回答 */
}

static struct irq_chip s_wake_chip = {
    .name = "wake-capable",
    .irq_set_wake = wake_capable_set,
};

static struct irq_chip s_nowake_chip = {
    .name = "wake-less",
};

static struct irq_chip s_wakefail_chip = {
    .name = "wake-fails",
    .irq_set_wake = wake_failing_set,
};

static void test_irq_wake_affinity(void)
{
    arkrtos_ldrv_irq_domain_stats_t ds;
    unsigned int irq = 310u;
    unsigned int other = 311u;
    struct cpumask m;

    /* ① 一条没绑定的线：每个入口都必须回 -ENXIO，而不是「默默成功」。 */
    CK_EQ(irq_set_wake(irq, 1u), -ENXIO, "wake: unbound line -> -ENXIO");
    CK_EQ(enable_irq_wake(irq), -ENXIO, "enable_irq_wake: unbound -> -ENXIO");
    CK_EQ(disable_irq_wake(irq), -ENXIO, "disable_irq_wake: unbound -> -ENXIO");
    CK_EQ(irq_get_wake_depth(irq), -ENXIO, "wake depth: unbound -> -ENXIO");
    CK_EQ(irq_set_affinity_hint(irq, cpumask_of(0u)), -ENXIO,
          "affinity hint: unbound -> -ENXIO");
    CK_EQ(irq_set_affinity(irq, cpumask_of(0u)), -ENXIO,
          "affinity: unbound -> -ENXIO");

    /* ② 控制器没有唤醒通路：-EOPNOTSUPP 且不记账（fail-closed 的核心）。 */
    CK_EQ(irq_set_chip_and_handler(irq, &s_nowake_chip, handle_level_irq), 0,
          "bind a chip without irq_set_wake");
    CK_EQ(enable_irq_wake(irq), -EOPNOTSUPP,
          "no irq_set_wake -> -EOPNOTSUPP (not a silent success)");
    CK_EQ(irq_get_wake_depth(irq), 0, "refused wake leaves depth at 0");
    CK_EQ(disable_irq_wake(irq), -EINVAL, "nothing to disable -> -EINVAL");

    /* ③ 控制器编程失败：错误原样上报，计数不涨。 */
    CK_EQ(irq_set_chip_and_handler(other, &s_wakefail_chip, handle_level_irq), 0,
          "bind a chip whose irq_set_wake fails");
    CK_EQ(enable_irq_wake(other), -ENOSYS, "chip refusal is propagated verbatim");
    CK_EQ(irq_get_wake_depth(other), 0, "failed program leaves depth at 0");

    /* ④ 引用计数：只有 0→1 / 1→0 动硬件。 */
    s_wake_on = 0u;
    s_wake_calls = 0u;
    CK_EQ(irq_set_chip_and_handler(irq, &s_wake_chip, handle_level_irq), 0,
          "rebind a wake-capable chip on the same line");
    CK_EQ(enable_irq_wake(irq), 0, "first enable accepted");
    CK_EQ(s_wake_calls, 1, "hardware programmed once");
    CK_EQ(s_wake_on, 1u, "hardware is armed");
    CK_EQ(enable_irq_wake(irq), 0, "second enable accepted (shared line)");
    CK_EQ(s_wake_calls, 1, "second enable does not touch the controller again");
    CK_EQ(irq_get_wake_depth(irq), 2, "depth counts both users");
    CK_EQ(disable_irq_wake(irq), 0, "first disable accepted");
    CK_EQ(s_wake_calls, 1, "still armed while one user remains");
    CK_EQ(s_wake_on, 1u, "hardware still armed");
    CK_EQ(disable_irq_wake(irq), 0, "second disable accepted");
    CK_EQ(s_wake_calls, 2, "last disable turns the controller off");
    CK_EQ(s_wake_on, 0u, "hardware disarmed");
    CK_EQ(disable_irq_wake(irq), -EINVAL, "extra disable refused");

    /* ⑤ irq_set_wake() 是不计数的那一档：动硬件，不碰 depth。 */
    CK_EQ(irq_set_wake(irq, 1u), 0, "raw irq_set_wake accepted");
    CK_EQ(s_wake_on, 1u, "raw call programmed the controller");
    CK_EQ(irq_get_wake_depth(irq), 0, "raw call does not bump the refcount");
    CK_EQ(irq_set_wake(irq, 0u), 0, "raw irq_set_wake off accepted");

    /* ⑥ 亲和性：单核语义。带 CPU0 接受；空掩码 / 不含 CPU0 一律拒绝。 */
    CK_EQ(irq_set_affinity_hint(irq, cpumask_of(0u)), 0,
          "hint with CPU0 accepted");
    CK_EQ(irq_set_affinity(irq, cpumask_of(0u)), 0, "affinity with CPU0 accepted");
    CK_EQ(irq_set_affinity_hint(irq, (const struct cpumask *)0), 0,
          "NULL clears a hint (Linux semantics)");
    CK_EQ(irq_set_affinity(irq, (const struct cpumask *)0), -EINVAL,
          "NULL is not a valid affinity setting");
    cpumask_clear(&m);
    CK_EQ(irq_set_affinity_hint(irq, &m), -EINVAL, "empty mask refused");
    CK_EQ(irq_set_affinity(irq, cpumask_of(1u)), -EINVAL,
          "affinity for a CPU we do not have is refused, not rewritten");

    /* ⑦ 账本：wake_lines 反映真实占用，计数把「拒绝」与「成功」分开。 */
    CK_EQ(arkrtos_ldrv_irq_domain_stats(&ds), 0, "domain stats readable");
    CK_EQ(ds.wake_lines, 0u, "no line is left armed");
    CK_EQ(ds.wake_depth, 0u, "refcount total is back to zero");
    /* 精确值而不是下界：本用例是本层唯一调用这些入口的地方，计数要是对不上
     * 就说明别处悄悄改了行为（下界断言会把「多了几次」这种退化放过去）。 */
    if ((ds.wake_refused != 2u) || (ds.affinity_set != 2u) ||
        (ds.affinity_refused != 3u)) {
        printf("  FAIL: counters wake_refused=%u affinity_set=%u affinity_refused=%u\n",
               (unsigned)ds.wake_refused, (unsigned)ds.affinity_set,
               (unsigned)ds.affinity_refused);
        g_fails++;
    }
    g_checks++;
}

int main(void)
{
    /* 输出不缓冲：用例中途崩掉时已经跑过的行不能陪着一块丢 —— 门禁要能
     * 看见「卡在哪一条」而不是只拿到一个退出码。 */
    (void)setvbuf(stdout, (char *)0, _IONBF, 0);
    printf("== ldrv host tests ==\n");

    test_arena();
    test_of();
    test_of_match();
    test_platform();
    test_devres();
    test_gpio();
    test_gpiod();
    test_gpiod_ext();
    test_regmap();
    test_pinctrl();
    test_dma();
    test_sg();
    test_dma_pool();
    test_clk();
    test_sysfs();
    test_debugfs();
    test_dmaengine();
    test_i2c();
    test_spi();
    test_iommu();
    test_gpio_irq_chain();
    test_irq_wake_affinity();
    test_printf();
    test_reset_semantics();
    test_irq();

    printf("checks=%d fails=%d\n", g_checks, g_fails);
    if (g_fails != 0) {
        printf("LDRV-HOST FAILED\n");
        return 1;
    }
    printf("LDRV-HOST OK\n");
    return 0;
}

#endif /* ARKRTOS_USE_LINUX_DRV */
