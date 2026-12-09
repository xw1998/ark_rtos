/**
* @file drvgpiokey.c
* @brief GPIO 键客户端：把「引脚 → 中断 → 处理器」这条链真的接通
* @details 这是 GPIO 中断链的**消费者**，与 Linux 里 `gpio-keys` 的写法同构：
*          probe 里 `gpio_request()` → `gpio_direction_input()` →
*          `gpio_to_irq()`（域分配的 virq，不是芯片的合并号）→
*          `request_irq(..., IRQF_TRIGGER_LOW, ...)`，处理器里计数并
*          `disable_irq_nosync()` 收敛。
*
*          **电平源为什么是「输入引脚 + 常低」**：真机按键是外部器件把引脚
*          拉低，驱动侧只需 `gpio_direction_input()`，中断由 pad 电平决定。
*          EVK 上没有任何器件连到 GPIO 输入，但 QEMU 的 `imx_gpio` 模型里
*          输入引脚没有外部驱动时 PSR 恒为 0 —— 这本身就是一路"常低电平"，
*          于是 `direction_input()` + ICR=低电平 就构成一条真的电气闭环：
*          ICR→ISR→IMR→GIC→级联→generic→客户端处理器每一跳都是真的。
*
*          **为什么不再用「片上输出低」**：QEMU ≤9.2 的 `imx_gpio_set_int_line()`
*          有一处方向守卫写反了（`if (!extract32(s->gdir, line, 1)) return;`
*          注释说"不是输入就返回"，实际是"不是输出就返回"），只有在引脚被配
*          成**输出**时才评估中断；QEMU 10/11 把这个缺陷修掉了（现在与真硅
*          一致：只有输入引脚按 pad 电平评估，输出引脚不回灌 PSR）。依赖旧
*          行为等于把验收绑在一个已修复的模型缺陷上，所以本档改成真机写法。
*
*          代价写清楚：输入引脚在 QEMU 里没法被外部改电平（没有器件连线），
*          所以"松开再按下"这种边沿事件验不了；本档验的是**电平型**中断链，
*          重新武装靠「ISR 写清 → 电平仍在 → 立刻重新置起 → IMR 放开」。
*
*          **为什么处理器里必须屏蔽自己**：电平一直停在低有效，处理完放开就
*          立即重入 —— 真硅上按键按住不放也是同一个物理事实。Linux 的
*          gpio-keys 用「线程化 + 去抖 + 松开再武装」处理它；本档没有
*          workqueue，所以把"重新武装"显式暴露成 `imx_gpio_key_rearm()`，
*          由调用方（演示/门禁，模拟下半部）在合适的时候调。
*
*          边界：不做去抖（没有定时器上下文）、不读 `linux,code`（没有输入
*          子系统）、不实现 wakeup-source。这些都是"输入子系统"那一层的
*          事，不是 GPIO 中断链的事。
*/
#include "arkrtos_ldrv.h"

#if (ARKRTOS_USE_LINUX_DRV == 1)

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/module.h>

struct gpio_key {
    unsigned int gpio;
    int          irq;
    u32          count;        /* 处理器进来过几次 */
    u32          need_rearm;   /* 1 = 已屏蔽、等外部重新武装 */
    u32          rearm_calls;  /* 武装了几次（对账用） */
};

/* 单实例：本档只有一个键，读数 API 也就不带句柄（与 imx_ecspi_stat 同做法）。
 *
 * **为什么用静态实例而不是 devm_kzalloc**：这张板上的键是我们自己的夹具，
 * 它占的 20 字节如果走 shim 的堆，会改变 `[LDRV] stats` 里 `heap_used` /
 * `peak` / `devres` 三个**定值读数** —— 那三个数是"arena 记账正确 + 负向
 * 探测回卷"的证据，不该被一个演示客户端顺手改掉（改数字等于让证据跟着
 * 被测代码走）。真实驱动换成 `devm_kzalloc()` 只需要改这一处，堆账相应 +1，
 * 语义完全一致。 */
static struct gpio_key  s_key_obj;
static struct gpio_key *s_key;

static irqreturn_t gpio_key_irq(int irq, void *dev_id)
{
    struct gpio_key *key = (struct gpio_key *)dev_id;

    if(key == (struct gpio_key *)0)
    {
        return IRQ_NONE;
    }
    key->count++;
    key->need_rearm = 1u;
    /* 先关自己：引脚还停在有效电平上，不关就会在应答后立刻重入。 */
    disable_irq_nosync(irq);
    return IRQ_HANDLED;
}

/**
* @brief 读键的账（计数、virq、引脚、是否等武装）
* @return 0 成功；-ENODEV 还没探测；-EINVAL 出参为空
*/
int imx_gpio_key_stat(u32 *count, int *irq, u32 *gpio, u32 *need_rearm)
{
    if((count == (u32 *)0) || (irq == (int *)0) || (gpio == (u32 *)0) ||
       (need_rearm == (u32 *)0))
    {
        return -EINVAL;
    }
    if(s_key == (struct gpio_key *)0)
    {
        return -ENODEV;
    }
    *count      = s_key->count;
    *irq        = s_key->irq;
    *gpio       = s_key->gpio;
    *need_rearm = s_key->need_rearm;
    return 0;
}

/**
* @brief 重新武装一次（模拟 Linux gpio-keys 的"松开后重新使能"）
* @details 三步，次序是硬的（理由见 drvgpio_mxc.c 的 set_irq_type）：
*          ① 换成高电平：ICR 改成 01，旧挂起位被清掉且不会立刻重置；
*          ② 换回低电平：ICR 改回 00，按当前 PSR=0（输入引脚常低）立刻置起
*             新挂起；
*          ③ `enable_irq()`：解除账本屏蔽 → IMR 置位 → 线断言。
*          ①② 之所以还要做，是因为重配触发方式本身必须被证明可用（门禁的
*          type_missing=0 就盯这一步）；只做③在电平型上也能重来，但那等于
*          跳过了"重新武装"的真实验径。
* @return 0 成功；-ENODEV 还没探测
*/
int imx_gpio_key_rearm(void)
{
    if(s_key == (struct gpio_key *)0)
    {
        return -ENODEV;
    }
    (void)irq_set_irq_type((unsigned int)s_key->irq, (unsigned int)IRQ_TYPE_LEVEL_HIGH);
    (void)irq_set_irq_type((unsigned int)s_key->irq, (unsigned int)IRQ_TYPE_LEVEL_LOW);
    s_key->need_rearm = 0u;
    s_key->rearm_calls++;
    enable_irq((unsigned int)s_key->irq);
    return 0;
}

static const struct of_device_id gpio_key_of_match[] = {
    { .compatible = "ark,gpio-key" },
    { /* sentinel */ }
};

static int gpio_key_probe(struct platform_device *pdev)
{
    struct gpio_key *key;
    const struct device_node *np;
    u32 gpio = 0u;
    int rc;

    if(!pdev)
    {
        return -EINVAL;
    }
    np = pdev->dev.of_node;
    if(!np)
    {
        dev_err(&pdev->dev, "no device tree node\n");
        return -ENODEV;
    }
    rc = of_property_read_u32(np, "gpio", &gpio);
    if(rc != 0)
    {
        dev_err(&pdev->dev, "missing 'gpio' property (%d)\n", rc);
        return rc;
    }

    key = &s_key_obj;
    key->gpio        = gpio;
    key->irq         = -1;
    key->count       = 0u;
    key->need_rearm  = 0u;
    key->rearm_calls = 0u;

    rc = gpio_request(key->gpio, "gpio-key");
    if(rc != 0)
    {
        dev_err(&pdev->dev, "cannot request gpio %u (%d)\n", key->gpio, rc);
        return rc;
    }
    /* 申请之后失败一律回卷：本层没有 devm_gpio_request，手写配对。 */
    /* 输入方向 = 真机按键写法（见文件头：QEMU 输入引脚的 PSR 恒为 0，等于
     * 一路常低电平，所以 direction_input 之后 ICR 配低电平就能真的置 ISR）。 */
    rc = gpio_direction_input(key->gpio);
    if(rc != 0)
    {
        dev_err(&pdev->dev, "cannot set gpio %u to input (%d)\n", key->gpio, rc);
        gpio_free(key->gpio);
        return rc;
    }

    key->irq = gpio_to_irq(key->gpio);
    if(key->irq < 0)
    {
        dev_err(&pdev->dev, "gpio %u has no irq (%d)\n", key->gpio, key->irq);
        gpio_free(key->gpio);
        return key->irq;
    }

    /* 普通 request_irq（不是 devm）：这条线的生命周期由 remove 里显式
     * free_irq 管，devres 表不因它多一条（门禁的 devres=12 是定值证据）。 */
    rc = request_irq((unsigned int)key->irq, gpio_key_irq,
                     (unsigned long)IRQF_TRIGGER_LOW, "gpio-key", key);
    if(rc != 0)
    {
        dev_err(&pdev->dev, "cannot request irq %d (%d)\n", key->irq, rc);
        gpio_free(key->gpio);
        return rc;
    }

    dev_set_drvdata(&pdev->dev, key);
    s_key = key;

    dev_info(&pdev->dev, "gpio-key gpio=%u virq=%d level=low(input idle low)\n",
             key->gpio, key->irq);
    return 0;
}

static int gpio_key_remove(struct platform_device *pdev)
{
    struct gpio_key *key = dev_get_drvdata(&pdev->dev);

    if(key)
    {
        free_irq((unsigned int)key->irq, key);
        gpio_free(key->gpio);
        if(s_key == key)
        {
            s_key = (struct gpio_key *)0;
        }
    }
    return 0;
}

static struct platform_driver gpio_key_driver = {
    .probe = gpio_key_probe,
    .remove = gpio_key_remove,
    .name = "ark-gpio-key",
    .of_match_table = gpio_key_of_match,
};

module_platform_driver(gpio_key_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Ark RTOS");
MODULE_DESCRIPTION("GPIO key consumer (source-level port of gpio-keys)");

#endif /* ARKRTOS_USE_LINUX_DRV */
