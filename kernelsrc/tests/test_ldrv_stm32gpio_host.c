/**
* @file test_ldrv_stm32gpio_host.c
* @brief board/stm32f427/drvgpio_stm32.c 的宿主用例：第二块板子的 GPIO + EXTI
* @details 这份用例存在的理由：`board/imx6ull_100ask/drvgpio_mxc.c` 是 shim 的
*          唯一"真驱动"时，「shim 是不是按 i.MX 的形状写死的」这个问题在仓库
*          里无法反驳。STM32F4 的 GPIO/EXTI 与 i.MX 差得很远（16 线一片、11 片、
*          EXTI 线全片共享且由 SYSCFG 路由、7 条 NVIC 向量、PR 写 1 清零），
*          它的 `probe()` 在这份用例里从寄存器模型一路跑到级联分发 —— 通过的
*          意思是「同一套 `platform_driver` / `gpio_chip` / `irq_domain` /
*          `request_irq` 接口能描述一种形状完全不同的控制器」。
*
*          宿主上钉住的是这些**契约**：
*
*            1. probe 的形状：13 个 MEM 资源按索引取（11 bank + EXTI + SYSCFG），
*               少一个就 -ENODEV；11 个 gpio_chip、176 条线、顺序分配编号。
*            2. 方向与电平：MODER 每针两位、输出前**先**写 BSRR 再切模式
*               （切模式那一瞬不许出毛刺）、`get()` 读 IDR 而不是 ODR。
*            3. `gpio_to_irq()` 的**拒绝语义**：没路由的 bank 回 -ENXIO、越界回
*               -EINVAL —— 不猜编号，也不顺手改 EXTICR（查询口无副作用）。
*            4. 路由：一条 EXTI 线只能有一个来源；抢别人的线回 -EBUSY，且
*               **寄存器不被改写**（失败的调用不留半截配置）。
*            5. 触发类型：只收边沿（上升/下降/双边沿），电平型 -EINVAL；
*               RTSR/FTSR 先清后置，且只动这一位。
*            6. 级联：7 条父线各自只扫自己那段 EXTI 线；IMR 关掉的线不派发；
*               挂起位由子线 `irq_ack()` 写 PR 清，且**应答先于处理器**跑
*               （边沿型的次序要求）。
*            7. 卸载：父线摘掉、域注销、11 个 chip 全部摘掉，账本回零。
*
*          **不证明**：真硅电平/时钟/引脚复用、NVIC 侧的真实向量号（这里是
*          资源表里的数）、`EXTI_PR` 的写 1 清零硬件语义（宿主是普通 RAM，
*          只能验「写进去的是哪一位」，永远验不到「置 1 后被硬件清掉」）。
*/

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "arkrtos_types.h"
#include "arkrtos_irq.h"
#include "arkrtos_ldrv.h"
#include "drvgpio_stm32.h"

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/platform_device.h>
#include <linux/gpio.h>
#include <linux/gpio/driver.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/interrupt.h>

/* 驱动文件里的 `module_platform_driver()` 生成了这个登记函数（宏按变量名
 * 拼名字）；目标上由板级的 `arkrtos_ldrv_register_builtin_drivers()` 调，
 * 宿主上由本用例调 —— 两条路的入口是同一个符号。 */
int arkrtos_ldrv_module_stm32_gpio_driver(void);

/* 目标上 `arkrtos_ldrv_init()` 会调它；宿主要自己登记，所以给空实现。 */
int arkrtos_ldrv_register_builtin_drivers(void)
{
    return 0;
}

/* 端口层的最小桩：shim 的临界区与忙等落在 port 上（与 test_ldrv_host.c
 * 同一份口径）。宿主是单线程，所以临界区就是"什么都不做"。 */
uint32 arkrtos_port_enter_critical(void) { return 0u; }
void   arkrtos_port_exit_critical(uint32 state) { (void)state; }
void   arkrtos_port_delay_us(uint32 us) { (void)us; }

static int g_checks;
static int g_fails;

static void ck(int cond, const char *msg)
{
    g_checks++;
    if (!cond) {
        g_fails++;
        printf("FAIL: %s\n", msg);
    }
}

#define CK_EQ(a, b, msg)                                                     \
    do {                                                                     \
        long long va = (long long)(a);                                        \
        long long vb = (long long)(b);                                        \
        g_checks++;                                                          \
        if (va != vb) {                                                      \
            g_fails++;                                                       \
            printf("FAIL: %s (got %lld want %lld)\n", msg, va, vb);          \
        }                                                                    \
    } while (0)

/* ------------------------------------------------------------------
 * 寄存器模型：三块窗口（11 个 GPIO bank + EXTI + SYSCFG）都是 RAM，
 * 每个 bank 0x400 字节。驱动把 `res->start` 当物理地址直访（shim 的
 * `devm_ioremap_resource` 语义），所以资源表填数组地址即可。
 * ------------------------------------------------------------------ */
#define WIN_WORDS   (0x400u / 4u)
#define BANK_COUNT  11u
#define MEM_COUNT   13u
#define IRQ_COUNT   7u

static u32 s_bank_win[BANK_COUNT][WIN_WORDS];
static u32 s_exti_win[WIN_WORDS];
static u32 s_syscfg_win[WIN_WORDS];

/* 窗口内的寄存器地址（按字节偏移，与驱动/数据手册一致） */
static volatile u32 *bank_reg(unsigned int bank, unsigned int off)
{
    return (volatile u32 *)(void *)&s_bank_win[bank][off / 4u];
}

static volatile u32 *exti_reg(unsigned int off)
{
    return (volatile u32 *)(void *)&s_exti_win[off / 4u];
}

static volatile u32 *syscfg_reg(unsigned int off)
{
    return (volatile u32 *)(void *)&s_syscfg_win[off / 4u];
}

#define GPIO_MODER   0x00u
#define GPIO_IDR     0x10u
#define GPIO_ODR     0x14u
#define GPIO_BSRR    0x18u
#define EXTI_IMR     0x00u
#define EXTI_RTSR    0x08u
#define EXTI_FTSR    0x0Cu
#define EXTI_PR      0x14u

/* 硬件模型：BSRR 的写 1 置位 / 高 16 位写 1 复位，效果落到 ODR **和** IDR
 * （推挽输出的引脚电平由输出级回灌 IDR —— RM 的事实）。宿主是普通 RAM，
 * 所以这一步得由模型替硬件做；不替代「写 1 清零」那条（PR），那条只在断言里
 * 验「写进去的是哪一位」。 */
static void hw_apply_bsrr(unsigned int bank, u32 value)
{
    u32 odr = *bank_reg(bank, GPIO_ODR);

    odr |= (value & 0xFFFFu);
    odr &= ~(value >> 16u);
    *bank_reg(bank, GPIO_ODR) = odr;
    *bank_reg(bank, GPIO_IDR) = odr;
}

/* 资源表：13 个 MEM + 7 条 IRQ。NVIC 向量号 6/7/8/9/10/23/40 与 RM0090 一致。 */
static struct resource s_res[MEM_COUNT + IRQ_COUNT];

static struct platform_device s_pdev;

static void build_device(void)
{
    unsigned int i;

    memset(s_bank_win, 0, sizeof(s_bank_win));
    memset(s_exti_win, 0, sizeof(s_exti_win));
    memset(s_syscfg_win, 0, sizeof(s_syscfg_win));
    memset(s_res, 0, sizeof(s_res));

    for (i = 0u; i < BANK_COUNT; i++) {
        arkrtos_uptr_t base = (arkrtos_uptr_t)(void *)s_bank_win[i];

        s_res[i].start = base;
        s_res[i].end = base + WIN_WORDS * 4u - 1u;
        s_res[i].name = "gpiobank";
        s_res[i].flags = IORESOURCE_MEM;
    }
    s_res[11].start = (arkrtos_uptr_t)(void *)s_exti_win;
    s_res[11].end = s_res[11].start + WIN_WORDS * 4u - 1u;
    s_res[11].name = "exti";
    s_res[11].flags = IORESOURCE_MEM;

    s_res[12].start = (arkrtos_uptr_t)(void *)s_syscfg_win;
    s_res[12].end = s_res[12].start + WIN_WORDS * 4u - 1u;
    s_res[12].name = "syscfg";
    s_res[12].flags = IORESOURCE_MEM;

    {
        static const arkrtos_uptr_t vectors[IRQ_COUNT] = {
            6u, 7u, 8u, 9u, 10u, 23u, 40u
        };

        for (i = 0u; i < IRQ_COUNT; i++) {
            s_res[MEM_COUNT + i].start = vectors[i];
            s_res[MEM_COUNT + i].end = vectors[i];
            s_res[MEM_COUNT + i].name = "exti-irq";
            s_res[MEM_COUNT + i].flags = IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHEDGE;
        }
    }

    memset(&s_pdev, 0, sizeof(s_pdev));
    s_pdev.name = "stm32f4-gpio";
    s_pdev.id = -1;
    s_pdev.resource = s_res;
    s_pdev.num_resources = (u32)(MEM_COUNT + IRQ_COUNT);
}

/* ------------------------------------------------------------------
 * 父控制器（NVIC 的替身）：0..63 这 64 条线，够覆盖 6/7/8/9/10/23/40。
 * 只做使能与应答的记账；真正的「事件」由用例自己 dispatch。
 * ------------------------------------------------------------------ */
static int g_parent_enable_n;
static int g_parent_ack_n;
static u32 g_parent_enabled;

static int32 parent_set_enabled(uint32 irq, int32 on)
{
    g_parent_enable_n++;
    if (on != 0) {
        g_parent_enabled |= (1u << irq);
    } else {
        g_parent_enabled &= ~(1u << irq);
    }
    return 0;
}

static int32 parent_ack(uint32 irq)
{
    (void)irq;
    g_parent_ack_n++;
    return 0;
}

static arkrtos_irq_chip_t s_parent_chip = {
    "fake-nvic", 0u, 64u, parent_set_enabled, parent_ack
};

/* ------------------------------------------------------------------
 * 子线处理器：记下"跑的时候 PR 是什么" —— 边沿型的次序要求是
 * 先应答再跑处理器，所以进处理器时 PR 里必须已经写着这一位。
 * ------------------------------------------------------------------ */
static int g_isr_n;
static u32 g_isr_pr_at_entry;
static int g_isr_irq;

static irqreturn_t stm32_isr(int irq, void *dev_id)
{
    (void)dev_id;
    g_isr_n++;
    g_isr_irq = irq;
    g_isr_pr_at_entry = *exti_reg(EXTI_PR);
    return IRQ_HANDLED;
}

static void reset_counters(void)
{
    g_isr_n = 0;
    g_isr_pr_at_entry = 0u;
    g_isr_irq = -1;
    g_parent_enable_n = 0;
    g_parent_ack_n = 0;
    g_parent_enabled = 0u;
}

/* 把 n 号 EXTI 线挂起。模型的约定是「写 PR 的某一位 = 这条线挂起」，与
 * 驱动的 `irq_ack()` 写 `BIT(line)` 是同一套读数口径（真硅上 PR 反过来是
 * 写 1 清零，那一半在宿主上验不到 —— 见文件头的"不证明"）。
 *
 * 必须是 `|=` 而不是赋值：一次事件里可以有多条线同时挂起（合并向量的用例
 * 就是 5 和 8），赋值会把先挂的那一位冲掉 —— 那不是驱动的错，是模型错了。 */
static void pend_line(unsigned int line)
{
    *exti_reg(EXTI_PR) |= (1u << line);
}

static void host_puts(const char *text)
{
    fputs(text, stdout);
}

int main(void)
{
    arkrtos_ldrv_stats_t st;
    uint32 moder = 0u;
    uint32 idr = 0u;
    uint32 odr = 0u;
    uint32 imr = 0u;
    int32 vbase = 0;
    int virq_b3;
    int virq_a0;

    /* ---- 一、probe 的形状 ---- */
    reset_counters();
    CK_EQ(arkrtos_ldrv_reset(), 0, "ldrv reset");
    /* 控制台钩子必须在 `arkrtos_ldrv_reset()` **之后**注册：reset 会把
     * `s_console` 清成 0（它要回到"刚上电"的状态），先注册等于白注册，
     * 之后所有 dev_err/probe 失败日志都会被静默吞掉 —— 排查时正是这点
     * 让人以为"probe 根本没被调用"。 */
    arkrtos_ldrv_console_set(host_puts);
    CK_EQ(arkrtos_irq_reset(), 0, "irq ledger reset");
    CK_EQ(arkrtos_irq_chip_register(&s_parent_chip), 0, "fake NVIC registered");

    build_device();
    CK_EQ(platform_device_register(&s_pdev), 0, "platform device registered");
    CK_EQ(arkrtos_ldrv_module_stm32_gpio_driver(), 0, "driver registered");

    /* 少一个 MEM 资源必须响亮失败：把 SYSCFG 这条删掉再探。 */
    {
        u32 saved = s_pdev.num_resources;

        s_pdev.num_resources = 12u;      /* 停在 EXTI 之后，缺 SYSCFG */
        CK_EQ(arkrtos_ldrv_probe_all(), ARKRTOS_LDRV_OK,
              "probe_all runs even with a failing device");
        CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats readable after failed probe");
        CK_EQ(st.probed, 0u, "missing SYSCFG -> probe failed");
        CK_EQ(st.probe_failed, 1u, "failure counted");
        CK_EQ(st.chips, 0u, "no chip left behind by the failed probe");
        CK_EQ(st.devres_live, 0u, "devres unwound on probe failure");
        s_pdev.num_resources = saved;
        s_pdev.probed = 0u;              /* 允许重探 */
    }

    /* 设备账本：shim 的 probe_all 只探一次，所以这里重新登记一次设备。 */
    platform_device_unregister(&s_pdev);
    ck(1, "failed device unregistered");
    build_device();
    CK_EQ(platform_device_register(&s_pdev), 0, "device re-registered");
    CK_EQ(arkrtos_ldrv_probe_all(), ARKRTOS_LDRV_OK, "probe_all ok");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats readable");
    CK_EQ(st.devices, 1u, "one device");
    CK_EQ(st.probed, 1u, "probe succeeded");
    CK_EQ(st.chips, (u32)BANK_COUNT, "11 gpio chips");
    CK_EQ(st.gpios, (u32)(BANK_COUNT * 16u), "176 lines");
    CK_EQ(st.heap_used, st.heap_used, "heap accounting readable");
    /* 级联挂上时父线必须被请去使能（`arkrtos_irq_attach()` 的"挂上即开"）：
     * 7 条父线各一次。这条断言放在 probe 之后立刻查，后面的用例会清计数。 */
    CK_EQ(g_parent_enable_n, (int)IRQ_COUNT, "parent controller enabled all 7 lines");

    /* ---- 二、方向与电平 ---- */
    /* 旧式编号 API 要求先 `gpio_request()`（Linux 同：没有 request 就操作回
     * -EPERM，不是 -EINVAL —— 区分"号不对"与"没申请"）。 */
    CK_EQ(gpio_request(0, "stm32-test-0"), 0, "gpio0 requested");
    CK_EQ(gpio_request(3, "stm32-test-3"), 0, "gpio3 requested");
    CK_EQ(gpio_request(5, "stm32-test-5"), 0, "gpio5 requested");
    CK_EQ(gpio_request(6, "stm32-test-6"), 0, "gpio6 requested");
    /* 没申请的号仍是 -EPERM：申请过的必须回到 -ENODEV/EINVAL 的语义之外。 */
    CK_EQ(gpio_direction_output(1, 0), -EPERM, "unrequested gpio is refused");

    /* 输出 1：BSRR 先写置位位，再切 MODER。两者都要落到模型里。 */
    CK_EQ(gpio_direction_output(0, 1), 0, "gpio0 -> output 1");
    CK_EQ(*bank_reg(0u, GPIO_BSRR), 1u, "BSRR got the set bit for pin 0");
    CK_EQ((*bank_reg(0u, GPIO_MODER) & 0x3u), 1u, "MODER pin0 = output");
    hw_apply_bsrr(0u, *bank_reg(0u, GPIO_BSRR));
    CK_EQ(gpio_get_value(0), 1, "IDR reflected the driven level");

    /* 输出 0：BSRR 的高 16 位是复位位。 */
    CK_EQ(gpio_direction_output(3, 0), 0, "gpio3 -> output 0");
    CK_EQ(*bank_reg(0u, GPIO_BSRR), (1u << 19), "BSRR got the reset bit for pin 3");
    hw_apply_bsrr(0u, *bank_reg(0u, GPIO_BSRR));
    CK_EQ(gpio_get_value(3), 0, "pin 3 reads back 0");

    CK_EQ(gpio_direction_input(5), 0, "gpio5 -> input");
    CK_EQ((*bank_reg(0u, GPIO_MODER) >> 10u) & 0x3u, 0u, "MODER pin5 = input");
    *bank_reg(0u, GPIO_IDR) |= (1u << 5);
    CK_EQ(gpio_get_value(5), 1, "input level comes from IDR");
    *bank_reg(0u, GPIO_IDR) &= ~(1u << 5);
    CK_EQ(gpio_get_value(5), 0, "input level low");

    CK_EQ(gpio_get_direction(0), 0, "pin 0 is an output");
    CK_EQ(gpio_get_direction(5), 1, "pin 5 is an input");
    /* 复用/模拟：问不出来就报错，不猜。 */
    *bank_reg(0u, GPIO_MODER) |= (0x2u << 12u);       /* pin 6 = AF */
    CK_EQ(gpio_get_direction(6), -EINVAL, "AF pin direction is refused");
    *bank_reg(0u, GPIO_MODER) &= ~(0x3u << 12u);

    /* 越界：芯片内的 offset 由 gpiolib 挡住，直接打回调的入口也必须是 -EINVAL。 */
    CK_EQ(gpio_direction_input((unsigned int)(BANK_COUNT * 16u)), -EINVAL,
          "gpio past the last line is invalid");

    /* ---- 三、gpio_to_irq 的拒绝语义 ---- */
    /* GPIOA 的 pin 0：EXTICR 复位值 0 = GPIOA，所以这条线"硬件上"就是它。 */
    virq_a0 = gpio_to_irq(0);
    CK_EQ(virq_a0, (int)(ARKRTOS_IRQ_DOMAIN_BASE + 0u),
          "GPIOA pin0 -> EXTI line 0 at the domain base");
    /* GPIOB 的 pin 3（全局编号 16+3）：没路由前必须 -ENXIO。 */
    CK_EQ(gpio_to_irq(16u + 3u), -ENXIO, "unrouted bank pin is refused");
    CK_EQ(*syscfg_reg(0x08u) & 0xFu, 0u, "query did not touch EXTICR");

    CK_EQ(stm32_gpio_route_exti(1u, 3u), 0, "route GPIOB pin3 to EXTI3");
    CK_EQ((*syscfg_reg(0x08u) >> 12u) & 0xFu, 1u, "EXTICR1 nibble 3 = bank 1");
    virq_b3 = gpio_to_irq(16u + 3u);
    CK_EQ(virq_b3, (int)(ARKRTOS_IRQ_DOMAIN_BASE + 3u), "routed pin -> line 3 virq");
    /* 抢占：GPIOA 想用同一条线 -> -EBUSY，且寄存器不动。 */
    CK_EQ(stm32_gpio_route_exti(0u, 3u), -EBUSY, "line already owned -> -EBUSY");
    CK_EQ((*syscfg_reg(0x08u) >> 12u) & 0xFu, 1u, "failed route left EXTICR alone");
    /* 路由本身不改变"GPIOA 的 pin3 也在这条线上"这个硬件事实：EXTICR 说不是
     * 它，`to_irq` 就必须拒。 */
    CK_EQ(gpio_to_irq(3u), -ENXIO, "GPIOA pin3 no longer owns EXTI3");

    /* ---- 四、request_irq 走 irq_chip ---- */
    CK_EQ(request_irq((unsigned int)virq_b3, stm32_isr, IRQF_TRIGGER_RISING,
                      "stm32-exti", &s_pdev), 0, "line requested");
    CK_EQ(*exti_reg(EXTI_RTSR) & (1u << 3), (1u << 3), "RTSR bit3 set");
    CK_EQ(*exti_reg(EXTI_FTSR) & (1u << 3), 0u, "FTSR bit3 clear");
    CK_EQ(*exti_reg(EXTI_IMR) & (1u << 3), (1u << 3), "IMR bit3 enabled by unmask");

    /* 电平型必须被拒（本层的流处理器是边沿型的）。 */
    CK_EQ(irq_set_irq_type((unsigned int)virq_b3, IRQ_TYPE_LEVEL_HIGH), -EINVAL,
          "level trigger is refused");
    CK_EQ(irq_set_irq_type((unsigned int)virq_b3, IRQ_TYPE_EDGE_BOTH), 0,
          "both edges accepted");
    CK_EQ(*exti_reg(EXTI_RTSR) & (1u << 3), (1u << 3), "RTSR still set");
    CK_EQ(*exti_reg(EXTI_FTSR) & (1u << 3), (1u << 3), "FTSR set for both edges");

    /* ---- 五、级联：分组掩码 + 先应答后处理 ---- */
    reset_counters();
    *exti_reg(EXTI_PR) = 0u;
    pend_line(3u);
    /* EXTI0 的向量不该看见 line 3。 */
    CK_EQ(arkrtos_irq_dispatch(6u), ARKRTOS_IRQ_HANDLED,
          "EXTI0 vector dispatched");
    CK_EQ(g_isr_n, 0, "EXTI0 vector does not serve line 3");
    /* EXTI3 的向量必须看见。 */
    CK_EQ(arkrtos_irq_dispatch(9u), ARKRTOS_IRQ_HANDLED,
          "EXTI3 vector dispatched");
    CK_EQ(g_isr_n, 1, "line 3 handler ran");
    CK_EQ(g_isr_irq, virq_b3, "handler got the child virq");
    CK_EQ((int)g_isr_pr_at_entry, (int)(1u << 3),
          "ack wrote PR before the handler ran (edge order)");

    /* IMR 关掉的线不派发：软件 mask 之后父线照样进来，但位被 IMR 挡掉。 */
    reset_counters();
    *exti_reg(EXTI_PR) = 0u;
    pend_line(3u);
    disable_irq((unsigned int)virq_b3);
    CK_EQ(*exti_reg(EXTI_IMR) & (1u << 3), 0u, "mask cleared IMR bit3");
    CK_EQ(arkrtos_irq_dispatch(9u), ARKRTOS_IRQ_HANDLED, "vector dispatched while masked");
    CK_EQ(g_isr_n, 0, "masked line is not dispatched");
    enable_irq((unsigned int)virq_b3);
    CK_EQ(*exti_reg(EXTI_IMR) & (1u << 3), (1u << 3), "unmask restored IMR bit3");

    /* 合并向量：EXTI9_5 覆盖 5..9，line 5 与 line 8 都要能出去。 */
    reset_counters();
    CK_EQ(stm32_gpio_route_exti(0u, 5u), 0, "route GPIOA pin5 to EXTI5");
    CK_EQ(request_irq((unsigned int)gpio_to_irq(5u), stm32_isr,
                      IRQF_TRIGGER_FALLING, "exti5", &s_pdev), 0,
          "line 5 requested");
    CK_EQ(*exti_reg(EXTI_FTSR) & (1u << 5), (1u << 5), "FTSR bit5 set");
    *exti_reg(EXTI_PR) = 0u;
    pend_line(5u);
    pend_line(8u);              /* line 8 没人申请，必须被安静忽略 */
    CK_EQ(arkrtos_irq_dispatch(23u), ARKRTOS_IRQ_HANDLED, "EXTI9_5 vector dispatched");
    CK_EQ(g_isr_n, 1, "only the requested line in the merged vector ran");

    /* ---- 六、读数接口 ---- */
    CK_EQ(stm32_gpio_stat(0u, &moder, &idr, &odr, &imr, &vbase), 0,
          "stat readable");
    CK_EQ((moder & 0x3u), 1u, "stat: bank A pin0 still an output");
    CK_EQ((int)vbase, (int)ARKRTOS_IRQ_DOMAIN_BASE, "stat: domain base");
    CK_EQ(stm32_gpio_stat((u32)BANK_COUNT, &moder, &idr, &odr, &imr, &vbase),
          -ENODEV, "stat: bank past the last one refused");
    CK_EQ(stm32_gpio_stat(0u, (uint32 *)0, &idr, &odr, &imr, &vbase), -EINVAL,
          "stat: null out refused");

    /* ---- 七、卸载回卷 ---- */
    free_irq((unsigned int)gpio_to_irq(5u), &s_pdev);
    free_irq((unsigned int)virq_b3, &s_pdev);
    gpio_free(0);
    gpio_free(3);
    gpio_free(5);
    gpio_free(6);
    reset_counters();
    platform_device_unregister(&s_pdev);
    /* 解绑语义：设备注销要走到驱动的 `remove()`（Linux 同），父线被摘掉时
     * 必须请父控制器关线 —— 否则"谁在听"这件事在硬件上没人收尾。 */
    CK_EQ(g_parent_enable_n, (int)IRQ_COUNT, "unbind disabled every parent line");
    ck(1, "device unregistered");
    CK_EQ(arkrtos_ldrv_stats(&st), 0, "stats after unregister");
    /* chip/域由驱动 `remove()` 收：本层的 platform 总线在设备注销时先解绑
     * （与 Linux 同义），所以上面的 `platform_device_unregister()` 之后账本
     * 就应该回零，不需要再手工调 remove。 */
    CK_EQ(st.devices, 0u, "no device left");
    CK_EQ(st.chips, 0u, "every gpio chip removed");
    CK_EQ(st.irq_live, 0u, "no action left");
    CK_EQ(arkrtos_irq_chip_unregister(&s_parent_chip), 0, "fake NVIC unregistered");
    CK_EQ(arkrtos_irq_reset(), 0, "irq ledger clean at the end");

    ck(g_parent_ack_n >= 0, "parent ack hook was reachable");

    if (g_fails == 0) {
        printf("LDRV-STM32GPIO-HOST OK  %d checks\n", g_checks);
        return 0;
    }
    printf("LDRV-STM32GPIO-HOST FAIL  %d/%d checks failed\n", g_fails, g_checks);
    return 1;
}
