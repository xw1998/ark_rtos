/**
* @file arkrtos_irq.h
* @brief 内核中断核心：线号账本 + 控制器登记 + 处理器分发
* @details 这个文件只回答一个问题：**一条中断线由谁处理**。
*
*          在它之前内核里没有这个答案：每个 port 都把自己的中断源写死在异常
*          入口里 —— A7 只认节拍 PPI，别的一律记 spurious（`arkrtos_port.c`
*          的原话是「本 port 还没有别的中断源。来了就是配置错误」），Cortex-M
*          走向量表静态绑定。于是驱动想要一条线，唯一的办法是改 port；每加
*          一个带中断的驱动，就要动一次「内核核心 + 每个架构的 port」。这正是
*          Linux（request_irq）、RT-Thread（rt_hw_interrupt_install）、
*          FreeRTOS（每个 port 自定义）都在字节面上各自解决过的问题。
*
*          三本账，全部定长、构建期可算清：
*            1) 控制器表（arkrtos_irq_chip_t）：一段连续线号 + 使能/关闭/应答
*               三个回调。形状与 Linux `irq_domain_add_linear()` 一致：线性域、
*               按线号直接索引，不做树、不做 phandle 翻译；
*            2) 线号账本（arkrtos_irq_slot_t，内部）：每线一个处理器 + 参数 +
*               名字 + 屏蔽嵌套深度；
*            3) 统计（arkrtos_irq_stats_t）：登记控制器数、已挂线数、分发次数、
*               无人认领次数、坏调用次数。门禁与 shell 都读它，别让「没生效」
*               和「没触发」长得一样。
*
*          **边界（必须写在前面，别把「能挂处理器」读成「Linux 中断子系统」）**：
*            - **不共享中断线**：一条线一个处理器。Linux 的 IRQF_SHARED 要求
*              每个处理器都能在不碰设备的前提下回答「是不是我」，而 MCU 上大
*              多数驱动拿不到这种手段；硬支持只会得到「谁都不认领、谁也不
*              报错」的静默失败。要共享就自己在一层里聚合，那一层的账自己记；
*            - **无中断嵌套**：处理器在关中断上下文里跑，与 RT-Thread 同口径。
*              因此处理器里不得阻塞、不得睡眠、不得调用会切任务的内核 API；
*            - 无 threaded IRQ、无 CPU 亲和性、无 irq domain 树；
*            - 处理器没有 Linux 的第三态（IRQ_WAKE_THREAD）：返回 0 = 认领，
*              非 0 = 不是我（此时内核记 unclaimed 并继续往上抛错误码）。
*
*          开关：`ARKRTOS_USE_IRQ`（默认 0）。关档时 `arkrtos_irq.c` 编成空 TU，
*          port 维持原来的静态分发（中断源写死在异常入口），镜像逐字节不变。
*
*          谁调用谁：
*            - port 在异常入口里读到线号后调 `arkrtos_irq_dispatch()`，
*              由它查表、调处理器、替 port 应答（若控制器给了 ack 回调）；
*            - 驱动（含 Linux shim 的 request_irq）调 attach/detach/enable/disable；
*            - 控制器驱动在初始化时调 `arkrtos_irq_chip_register()`。
* @author xw
*/

#ifndef __ARKRTOS_IRQ_H__
#define __ARKRTOS_IRQ_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "arkrtos_def.h"

/* 全局线号上限（= 账本长度）。默认 320：前 160 给主控制器（i.MX6UL 的 GIC
 * 给 160 条：SPI 0..127 + PPI 16..31 + SGI 0..15），后 160 给**动态区**
 * （线性 irq domain 切块，见 ARKRTOS_IRQ_DOMAIN_BASE）。160 ÷ 32 = 5 路 GPIO，
 * 正好是这颗片子的 GPIOn 数。
 *
 * 板级可以用 -D 覆盖：每多一条线多 16 字节静态 RAM，MCU 档要按实际外设裁。
 * **动态区不够时 irq_domain_add_linear 返回 NULL（响亮失败），不会挤占主控制器
 * 的线号** —— 两者区间重叠会让 GIC 的线被域当成自己的线使能，是最难查的一类。 */
#ifndef ARKRTOS_IRQ_MAX
#define ARKRTOS_IRQ_MAX                 320
#endif

/* 动态区起点（irq domain 的第一条 virq）。必须 >= 所有静态控制器的
 * base+lines：默认 160 = i.MX6UL GIC 的线数（A7_GIC_IRQ_LINES）。
 * 换一颗 GIC 线数不同的片子时，板级把这两个数一起改（或让 port 用同一个宏）。 */
#ifndef ARKRTOS_IRQ_DOMAIN_BASE
#define ARKRTOS_IRQ_DOMAIN_BASE         160
#endif

/* 控制器表长度。8 够用：主控制器（GIC / NVIC）+ 每个 irq domain 一个
 * （i.MX6UL 是 5 路 GPIO）+ 余量（FPGA 桥、IIO）。满了返回明确错误，
 * 不悄悄覆盖。 */
#ifndef ARKRTOS_IRQ_CHIP_MAX
#define ARKRTOS_IRQ_CHIP_MAX            8
#endif

/* 返回码。0 是"成功"，1 在 dispatch 里表示"这条线没人认领"，
 * 负数一律是错误 —— 与 Linux 的 0/-EXXX 口径一致。 */
#define ARKRTOS_IRQ_OK                  0
#define ARKRTOS_IRQ_HANDLED             0
#define ARKRTOS_IRQ_UNHANDLED           1
#define ARKRTOS_IRQ_ERR_PARAM         (-1)   /* 空指针 / 非法参数 */
#define ARKRTOS_IRQ_ERR_RANGE         (-2)   /* 线号越界 */
#define ARKRTOS_IRQ_ERR_NOCHIP        (-3)   /* 没有控制器覆盖这条线 */
#define ARKRTOS_IRQ_ERR_EXIST         (-4)   /* 线已挂 / 控制器区间重叠 */
#define ARKRTOS_IRQ_ERR_STATE         (-5)   /* 顺序不对（未挂、enable 失衡） */
#define ARKRTOS_IRQ_ERR_NOSLOT        (-6)   /* 控制器表已满 */

/**
* @brief 中断处理器
* @param irq 线号（全局编号，与控制器表里的 base 同一坐标系）
* @param arg 挂处理器时给的参数（驱动上下文指针）
* @return 0 = 认领（我处理了）；非 0 = 不是我（内核记 unclaimed）
* @note 在关中断上下文里调用：不得阻塞、不得睡眠、不得切任务。
*/
typedef int32 (*arkrtos_irq_fn)(uint32 irq, void *arg);

/**
* @brief 中断控制器描述（线性域）
* @details 一个控制器负责 [base, base+lines) 这一段线号。三个回调里只有
*          set_enabled 是必须的：应答（EOI / 清挂起）在某些控制器上是例外
*          语义（A7 的 GIC 用 GICC_EOIR，Cortex-M 的 NVIC 写 ICPR），而有的
*          控制器根本没有应答寄存器（写使能位即清）。给 NULL 表示"不需要"，
*          由 port 在自己的异常出口补上 —— **不要**为了填满结构体而写一个
*          空实现，那会让"忘记应答"看起来像"应答过了"。
*/
typedef struct {
    const char *name;                              /* 静态字符串，不拷贝 */
    uint32      base;                              /* 本控制器负责的最小线号 */
    uint32      lines;                             /* 连续线号条数 */
    /** 使能/关闭一条线。on != 0 = 使能；0 = 关闭。0 = 成功，负 = 拒绝。 */
    int32 (*set_enabled)(uint32 irq, int32 on);
    /** 应答一条线（EOI / 清挂起）。可空。0 = 成功，负 = 拒绝。 */
    int32 (*ack)(uint32 irq);
} arkrtos_irq_chip_t;

/** @brief 运行期账本（顺序固定，shell 与门禁按下标读） */
typedef struct {
    uint32 chips;        /* 已登记控制器数 */
    uint32 lines;        /* 控制器覆盖的线号总数 */
    uint32 attached;     /* 当前挂了处理器的线数 */
    uint32 dispatches;   /* dispatch 被调用的次数（进了异常就算） */
    uint32 handled;      /* 处理器认领的次数 */
    uint32 unclaimed;    /* 处理器返回非 0 的次数（"不是我"，含未挂的线） */
    uint32 bad_call;     /* 越界线号 / 无控制器的 dispatch 次数 */
    uint32 enable_fail;  /* 控制器 set_enabled 返回负值的次数 */
} arkrtos_irq_stats_t;

/* ------------------------------------------------------------------
 * 控制器登记
 * ------------------------------------------------------------------ */

/**
* @brief 登记一个中断控制器
* @return 0 成功；-1 参数非法；-4 与已登记区间重叠或同名；-6 控制器表满
* @details 区间重叠一律拒绝：两条线号被两个控制器同时认领，之后谁使能、
*          谁应答就取决于查表顺序 —— 那正是最难查的一类竞态。
*/
int32 arkrtos_irq_chip_register(const arkrtos_irq_chip_t *chip);

/**
* @brief 注销控制器
* @return 0 成功；-1 参数非法；-5 还有线挂着处理器（先 detach 再注销）
* @details 「先挂线后注销」必须被拒绝：否则线号账本里留下指向已消失控制器的
*          条目，下一次 dispatch 会回 -3，而驱动以为自己的处理器还在。
*/
int32 arkrtos_irq_chip_unregister(const arkrtos_irq_chip_t *chip);

/* ------------------------------------------------------------------
 * 线号账本
 * ------------------------------------------------------------------ */

/**
* @brief 为一条线挂处理器（等价 Linux request_irq 的核心部分）
* @param irq  线号
* @param fn   处理器（不得为空）
* @param arg  传给处理器的参数
* @param name 名字（静态字符串，只存指针；用于 shell 与调试打印）
* @return 0 成功；-1 参数非法；-2 线号越界；-3 没有控制器覆盖；-4 已挂
* @details 挂上即**上使能**（与 Linux request_irq 的 irq_startup 同口径：
*          驱动不需要再自己 enable 一次）。屏蔽嵌套深度复位为 0。
*          name 传 NULL 时用 "?"，不为它分配内存。
*/
int32 arkrtos_irq_attach(uint32 irq, arkrtos_irq_fn fn, void *arg, const char *name);

/**
* @brief 摘掉处理器并关这条线
* @return 0 成功；-2 线号越界；-5 该线没有挂处理器
* @details 无论屏蔽嵌套深度是多少都先关线再清账：留着一条"已关但还有处理器"
*          的线，下一次有人 attach 时会因为 -4 失败，很难看出是谁没摘干净。
*/
int32 arkrtos_irq_detach(uint32 irq);

/**
* @brief 允许这条线中断（嵌套计数减一，减到 0 才真正开）
* @return 0 成功；-2 越界；-5 未挂或已经开过（enable 次数多于 disable）
* @details 语义照 Linux：disable_irq 可以嵌套，成对调用才恢复。enable 多于
*          disable 是调用方的记账错误，返回 -5 而不是静默加一 —— 后者会让
*          「忘了 disable」永远看不出来。
*/
int32 arkrtos_irq_enable(uint32 irq);

/**
* @brief 屏蔽这条线中断（嵌套计数加一，第一次才真正关）
* @return 0 成功；-2 越界；-5 未挂
*/
int32 arkrtos_irq_disable(uint32 irq);

/** @brief 这条线当前是否挂了处理器（1 = 是） */
uint32 arkrtos_irq_attached(uint32 irq);

/** @brief 这条线当前是否在屏蔽态（嵌套计数 > 0；1 = 屏蔽） */
uint32 arkrtos_irq_is_masked(uint32 irq);

/** @brief 这条线的名字；没挂或越界返回 NULL */
const char *arkrtos_irq_name(uint32 irq);

/* ------------------------------------------------------------------
 * 分发（port 调用）
 * ------------------------------------------------------------------ */

/**
* @brief 分发一条中断线（由 port 的异常入口在读到线号后调用）
* @param irq 线号
* @return ARKRTOS_IRQ_HANDLED(0) 处理器认领了；
*         ARKRTOS_IRQ_UNHANDLED(1) 线上没人，或处理器说"不是我"；
*         负值：线号越界（-2）、没有控制器（-3）、处理器返回了负值（-1）
* @details **应答语义**：控制器给了 `ack` 回调时，本函数在返回前调用它 ——
*          无论有没有人认领。这是「不吞中断」的口径：一条没人管的线也必须
*          EOI，否则电平型中断会在异常出口立刻重新挂起，形成活锁。
*          控制器**没有**给 ack 回调时，返回值告诉 port 自己去应答：
*          rc >= 0 时 port 仍需自行 EOI（见各 port 的注释）。
*/
int32 arkrtos_irq_dispatch(uint32 irq);

/* ------------------------------------------------------------------
 * 账本与复位
 * ------------------------------------------------------------------ */

/** @brief 读账本；out 为空返回 -1 */
int32 arkrtos_irq_stats(arkrtos_irq_stats_t *out);

/** @brief 全局线号上限（= 账本长度），供 shell/驱动算边界 */
uint32 arkrtos_irq_max(void);

/**
* @brief 清空账本（只允许在没有任何控制器与处理器时调用）
* @return 0 成功；-5 还有控制器或处理器挂着
* @details 宿主用例在每段之间复位；目标上在 irq_init 之前也置位。带守卫是
*          因为「清空一半」会让后面的用例看到上一个用例的残账。
*/
int32 arkrtos_irq_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* __ARKRTOS_IRQ_H__ */
