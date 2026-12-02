/**
* @file arkrtos_ldrv.h
* @brief Linux 驱动源码级移植层（shim）—— Ark 侧入口
* @details 让「按 Linux 驱动写法」写的驱动源码（`platform_driver` + `probe()` +
*          `gpio_chip` + `readl/writel` + `of_*`）在 Ark RTOS 上原样编译、原样
*          注册、原样跑起来。Linux 侧头文件在 `kernelsrc/linuxshim/include/linux/`，
*          全部是自写的薄层，**不含任何 Linux 源码**；这一头是内核侧的账本与
*          总线入口。
*
*          开关：`ARKRTOS_USE_LINUX_DRV`（默认 0）。关档时 `arkrtos_ldrv.c` 与
*          驱动文件都编成空 TU（`nm` 查不到符号），镜像逐字节不变。
*
*          边界（必须写在前面，别让"能编过"被读成"Linux 驱动全兼容"）：
*          1. 只做 **源码级** 兼容：驱动重编进本镜像，不收 `.ko`、不做 ELF
*             重定位加载（Ark 自研 ABI，`.ko` 已明确移出范围）；
*          2. 设备树是**静态 C 表**（`struct device_node` + `ARK_LDRV_PROP_U32`），
*             不是 FDT blob 解析；LA64 开 FDT 时可通过桥填同一张表；
*          3. 提供的内核 API 是驱动最常用的那一小撮：platform 总线、devres、
*             gpiolib（chip + legacy 编号接口）、clk 哑实现、printk、kmalloc、
*             readl/writel、of_property、request_irq（挂在内核中断账本上，
*             见 arkrtos_irq.h）、`gpiod_*` 描述符、regmap（MMIO）、pinctrl
*             状态选择、DMA 映射与 scatterlist（分配与 cache 维护交板级）、
*             dma_pool、dmaengine 框架（描述符/提交/回调在本层，引擎在板级）、
*             sysfs 属性表与 debugfs 值表（都只做登记与按名读写，不做 VFS）；
*             **没有**电源管理、真正的 sysfs/debugfs 文件系统、genirq 的
*             线程化中断（只有下半部泵，见下）；
*          4. 分配器是链接期定长的静态 arena，不允许睡眠；`GFP_*` 被忽略。
*/
#ifndef __ARKRTOS_LDRV_H__
#define __ARKRTOS_LDRV_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "arkrtos_def.h"

/* 这里只用指针，不 include <linux/device.h>：本头是内核侧契约，不该把 shim 的
 * 头文件拖进内核核心的编译单元。 */
struct device;
struct scatterlist;

/* shim 的静态堆（字节）。0 = 关档（同 ARKRTOS_USE_LINUX_DRV=0），>0 时在 .bss
 * 里开一块 arena。默认 4 KB：一个 platform 设备私有的 `struct mxc_gpio_port`
 * 约 64 B，4 个 GPIO 控制器 + 几个驱动私有的余量足够；写死而不按需增长是
 * 航空级的口径（内存用量构建期可算清）。 */
#ifndef ARKRTOS_LDRV_HEAP_BYTES
#define ARKRTOS_LDRV_HEAP_BYTES      4096
#endif

/* 容量上限（全部是定长表，满了明确报错而不是悄悄丢） */
/* 12：i.MX6UL 板级平台设备当前是 5 路 gpio + 1 路 i2c + 1 路 ecspi +
 * 1 个 gpio-key + 1 个负向探针（必失败夹具）+ 演示里 spi_new_device() 建的
 * nor 设备 = 10。旧值 8 会让第 9 个设备注册被丢弃 —— 而那次"丢弃"正好是
 * 负向探针，症状是"failed=0、所有设备都 probe 成功"，负向路径实际上没被
 * 走到，门禁就成了假绿。留 2 格余量给板级追加设备。 */
#ifndef ARKRTOS_LDRV_MAX_DEV
#define ARKRTOS_LDRV_MAX_DEV         12
#endif
/* 8：内置平台驱动当前是 6 个（gpio-mxc / imx-i2c / tmp105 / imx-ecspi /
 * spi-nor-lite / gpio-key），再加板级用例里的 ldrv_fail 探针 = 7。账本开到
 * 4 会让第 5 个注册以 -ENOMEM 失败，而 arkrtos_ldrv_init() 会把它折叠成
 * ARKRTOS_LDRV_ERR_STATE，症状是"所有驱动都没 probe"—— 账本开小造成的假红，
 * 和 gpio 表开 4 是同一类错误。留 1 格余量给板级追加驱动。 */
#ifndef ARKRTOS_LDRV_MAX_DRV
#define ARKRTOS_LDRV_MAX_DRV         8
#endif
/* 16：i.MX6UL 一颗片子有 5 路 GPIO 控制器；STM32F4 有 11 路（GPIOA..K，
 * 每路 16 条线）。表小于这两者会让控制器以 -ENOSPC 探测失败 —— 那不是
 * "板子不对"，是账本开小了（i.MX 上旧值 8 刚好够，换一块片子就会踩）。
 * 每格约 40 字节，吃紧的板子可用 `-DARKRTOS_LDRV_MAX_CHIP=` 裁剪。 */
#ifndef ARKRTOS_LDRV_MAX_CHIP
#define ARKRTOS_LDRV_MAX_CHIP        16
#endif
#ifndef ARKRTOS_LDRV_MAX_GPIO
#define ARKRTOS_LDRV_MAX_GPIO        256
#endif

/* 运行期账本：门禁逐项对账，也供 shell/演示打印。字段顺序与
 * `arkrtos_ldrv_stats_decode()` 的下标一一对应，改顺序两边一起改。 */
typedef struct {
    uint32 devices;        /* 已登记 platform 设备数 */
    uint32 drivers;        /* 已登记 driver 数 */
    uint32 probed;         /* probe 返回 0 的设备数 */
    uint32 probe_failed;   /* probe 返回非 0 的设备数（devres 已回卷） */
    uint32 chips;          /* 已挂上的 gpio_chip 数 */
    uint32 gpios;          /* chip 覆盖的 GPIO 总数 */
    uint32 requests;       /* 当前仍被占用的 GPIO 编号数 */
    uint32 heap_bytes;     /* arena 总字节 */
    uint32 heap_used;      /* 当前已用（含块头） */
    uint32 heap_peak;      /* 历史峰值 */
    uint32 heap_fail;      /* 分配失败次数 */
    uint32 devres_live;    /* devm_ 登记仍在的条目数（探测失败后应回落到 0） */
    uint32 irq_live;       /* 当前仍挂着的中断 action 数（共享线上多条都算；最后一条 free 才摘线） */
    uint32 irq_requests;   /* 累计成功申请的次数（不是当前占用数） */
} arkrtos_ldrv_stats_t;

/* 返回码（内部 APIs 与 shell 判据共用，值不得单独修改） */
#define ARKRTOS_LDRV_OK             0
#define ARKRTOS_LDRV_ERR_PARAM     (-1)   /* 空指针 / 尺寸非法 */
#define ARKRTOS_LDRV_ERR_NOSLOT    (-2)   /* 定长表已满 */
#define ARKRTOS_LDRV_ERR_EXIST     (-3)   /* 同名/同对象已登记 */
#define ARKRTOS_LDRV_ERR_STATE     (-4)   /* 顺序不对（先登记驱动、先 init） */
#define ARKRTOS_LDRV_ERR_NOMEM     (-5)   /* 静态 arena 不足 */

/* 一行控制台钩子：由板级或示例注册（示例把 `arkrtos_board_puts` 接上）。
 * 没有钩子时驱动打印静默丢弃 —— 不借 stdio、不因为没控制台就崩。 */
typedef void (*arkrtos_ldrv_console_fn)(const char *text);

void  arkrtos_ldrv_console_set(arkrtos_ldrv_console_fn fn);
int   arkrtos_ldrv_printf(const char *fmt, ...);

/* 清账 + 注册内置驱动 + 探测全部设备。重复调用是幂等的**除了**探测：
 * 已探测成功的设备不会被再探一次（那会在真实芯片上重复写寄存器）。 */
int32 arkrtos_ldrv_init(void);
int32 arkrtos_ldrv_probe_all(void);
int32 arkrtos_ldrv_stats(arkrtos_ldrv_stats_t *out);
uint32 arkrtos_ldrv_device_count(void);
/* 导出视图（LDRVFS 的 /sys/devices 用）：平台设备在前，其后是只靠
 * sysfs_create_file() 登记了属性、但不在平台总线上的设备（i2c 客户端等）。
 * 同一台设备只出现一次；越界返回 NULL。 */
uint32 arkrtos_ldrv_devs_count(void);
struct device *arkrtos_ldrv_devs_at(uint32 idx);
uint32 arkrtos_ldrv_probed_count(void);
uint32 arkrtos_ldrv_failed_count(void);
const char *arkrtos_ldrv_last_error(void);

/* devres 的组成部分：把 devm_request_irq 申请的线逆序摘掉。
 * 总线在探测失败/卸载时经 `arkrtos_ldrv_devres_release_all()` 调它 —— 分开
 * 导出是为了让宿主用例能只验这一段（不必造设备表）。 */
void arkrtos_ldrv_devres_release_irq(struct device *dev);
/* devm_gpiod_get() 的自动回卷。与中断同理：先把手里的脚放掉，再让 devres
 * 释放内存（顺序反了 chip 回调可能踩到已释放的驱动数据）。 */
void arkrtos_ldrv_devres_release_gpiod(struct device *dev);

/* 二进制可重入检查用：把 arena 归零（只允许在没有任何登记时调用）。
 * 宿主门禁用它在每个用例之间复位；目标上 `arkrtos_ldrv_init()` 之前也置位。 */
int32 arkrtos_ldrv_reset(void);

/* 板级驱动登记钩子（**契约层**，见 docs/硬件耦合审计.md §五）。
 *
 * 内核只调这一个函数，不知道任何具体芯片：谁提供它、里面注册哪几个
 * platform_driver，全是板级目录（board/<chip>/drv*.c）的事。
 * 为什么不开一个“默认为空”的弱实现：那样漏挂驱动会静默变成「0 个驱动」的
 * 假绿，而这里宁可链接期就报错——打开 ARKRTOS_USE_LINUX_DRV 的工程
 * 必须在自己的板级源码里提供它（i.MX6UL 的实现见
 * board/imx6ull_100ask/drvgpio_mxc.c），没有默认值。 */
int arkrtos_ldrv_register_builtin_drivers(void);

/* pinctrl 的板级 apply 钩子（**板级责任**）。内核侧的 pinctrl 只把状态名
 * （"default"/"sleep"/…）交给它，真正写 IOMUX 寄存器的是板级代码：
 *
 *     int my_board_pinctrl_apply(struct device *dev, const char *state);
 *     arkrtos_ldrv_pinctrl_set_apply(my_board_pinctrl_apply);
 *
 * 板级源码在 init 阶段注册（i.MX6UL 见 board/imx6ull_100ask/drvgpio_mxc.c）。
 * 没有注册的板子 `pinctrl_select_state()` 返回 `-ENOTSUP` —— 不假装引脚已
 * 复用。传 NULL 可以注销（只用于测试/卸载）。 */
typedef int (*arkrtos_ldrv_pinctrl_apply_fn)(struct device *dev, const char *state);

void arkrtos_ldrv_pinctrl_set_apply(arkrtos_ldrv_pinctrl_apply_fn fn);

/* gpiod_set_debounce() 的板级钩子（**板级责任**）。内核侧只做参数检查与
 * 派发，真正写消抖寄存器的是板级代码 —— 消抖在 i.MX 上属于 IOMUXC、在别的
 * SoC 上可能由控制器自己带、也可能根本没有，本层不认识任何寄存器：
 *
 *     int my_board_gpio_debounce(uint32 gpio, uint32 usec);
 *     arkrtos_ldrv_gpio_debounce_set_apply(my_board_gpio_debounce);
 *
 * `usec == 0` 表示关闭消抖（与 Linux 同口径）。返回 0 成功，负值表示该线或
 * 该消抖值不被硬件接受。没有注册钩子时 `gpiod_set_debounce()` 返回
 * `-ENOTSUP` —— 不提供"软件延时假装消抖"：那会在中断上下文里睡，且漏边沿。
 * 传 NULL 注销（只用于测试/卸载）。 */
typedef int32 (*arkrtos_ldrv_gpio_debounce_fn)(uint32 gpio, uint32 usec);

void arkrtos_ldrv_gpio_debounce_set_apply(arkrtos_ldrv_gpio_debounce_fn fn);

/* ============================================================
 * 线程化中断下半部（Linux `request_threaded_irq` 的落地方式）
 * @details 本层**不创建线程**：它只把"待跑的下半部"排进一张定长队，真正的
 *          执行发生在任务上下文 —— 由板级/示例在合适的位置调
 *          `arkrtos_ldrv_irq_thread_run()`（可以是一个低优先级任务的循环体，
 *          也可以是主循环的一站）。这样定，是因为线程由谁创建、优先级给多少、
 *          栈开多大，全是板级/应用的决定，内核层替它猜就是错。
 *
 *          纪律：
 *            - 硬上下文里绝不做可能睡的事：入队是纯记账，不分配、不回调驱动；
 *            - 同一个 action 只排一份（同 Linux 的 IRQS_PENDING 合并），
 *              中断反复来不会把队列撑爆；
 *            - 队深 = action 表深，满（丢失）理论不可达；真发生就计数，
 *              `arkrtos_ldrv_irq_thread_stats()` 看得见，不静默。
 *
 *          `IRQF_ONESHOT` 的屏蔽由本层自己做：入队时把线关一层（账本嵌套
 *          计数），下半部跑完再减一层；用户自己 `disable_irq()` 的层数不受影响。
 *
 *          想"一入队就唤醒"的板级可以注册 wake 钩子（在 IRQ 上下文里被调，
 *          只允许做"唤醒一个任务"这类不阻塞的事）。没注册钩子时队列仍然会攒着，
 *          等到下一次有人调泵 —— 不丢，但延迟取决于调用频率；这是板级要负
 *          的责任，所以钩子存在而不是替板级起线程。
 * ============================================================ */
typedef struct {
    uint32 pending;        /* 当前待跑的下半部条数 */
    uint32 runs;           /* 累计真正跑过的下半部次数 */
    uint32 drops;          /* 队满丢弃次数（应恒为 0） */
    uint32 wake_no_thread; /* 处理器返回 WAKE_THREAD 却没人接（驱动写错了） */
} arkrtos_ldrv_irq_thread_stats_t;

/* 读下半部账本；out 为空返回 ARKRTOS_LDRV_ERR_PARAM。 */
int32 arkrtos_ldrv_irq_thread_stats(arkrtos_ldrv_irq_thread_stats_t *out);

/* 在**任务上下文**调用：把待跑的下半部逐个跑完，返回本次跑了几条。
 * 跑的过程中新入队的条目会在同一轮里继续跑完。 */
uint32 arkrtos_ldrv_irq_thread_run(void);

/* 入队时（IRQ 上下文）被调的通知钩子；传 NULL 注销。 */
typedef void (*arkrtos_ldrv_irq_wake_fn)(void);

void arkrtos_ldrv_irq_thread_wake_set(arkrtos_ldrv_irq_wake_fn fn);

/* ============================================================
 * irq domain / irq_chip 层（Linux generic irq 的骨架）
 * @details 为什么它在这层而不是内核核心：内核核心（`arkrtos_irq.c`）只回答
 *          「一条线由谁处理」，它假定线号是**平的**；而 GPIO 这类控制器是
 *          「一个控制器 + 32 条子线，每个控制器内部都从 0 编号」。把 hwirq
 *          翻译成全局唯一 virq 是 Linux `irq_domain` 的职责，属于驱动 shim，
 *          不属于任何一颗芯片、也不属于内核核心。
 *
 *          落地形状（细节见 `linux/irq.h` / `linux/irqdomain.h` 文件头）：
 *            - 线性域把 `[ARKRTOS_IRQ_DOMAIN_BASE, ARKRTOS_IRQ_MAX)` 顺序切块；
 *            - 每条 virq 有一份 `irq_desc`（irq_chip + 流处理器 + 级联数据）；
 *            - 域的使能/应答转发给该线的 irq_chip，事件流决定 mask/ack 次序；
 *            - 级联控制器在父线处理器里用 `generic_handle_irq()` 分发子线。
 *
 *          读数为什么必须有：`domains=5 maps=160` 只证明"表建了"，
 *          `generic_calls/chained_calls` 才证明"事件真的从父线走到了子线"。
 * ============================================================ */
typedef struct {
    uint32 domains;        /* 当前活着的域数 */
    uint32 maps;           /* 已建 hwirq→virq 映射数 */
    uint32 descs;          /* 已占 desc 条数 */
    uint32 generic_calls;  /* generic_handle_irq() 被调用次数 */
    uint32 chained_calls;  /* 级联父线处理器真正跑过的次数 */
    uint32 bad_calls;      /* 域层的坏调用（参数非法 / 表满 / 空间不足） */
    uint32 type_missing;   /* request_irq 声明了触发类型、控制器却报 -ENXIO 的次数 */
    uint32 wake_lines;     /* 当前 wake_depth > 0 的线数 */
    uint32 wake_depth;     /* 全部线的 wake_depth 之和（引用计数总量） */
    uint32 wake_refused;   /* 唤醒请求被拒的次数（控制器无通路 + 编程失败） */
    uint32 wake_leaked;    /* reset 时仍处于唤醒态的线数（驱动忘 disable 的证据） */
    uint32 affinity_set;   /* 接受了的亲和性请求 */
    uint32 affinity_refused; /* 拒绝了的亲和性请求（空掩码 / 不含 CPU0） */
} arkrtos_ldrv_irq_domain_stats_t;

/* 读域层账本；out 为空返回 ARKRTOS_LDRV_ERR_PARAM。 */
int32 arkrtos_ldrv_irq_domain_stats(arkrtos_ldrv_irq_domain_stats_t *out);

/* ============================================================
 * DMA 的板级 ops（**板级责任**）。内核侧的 DMA 层只做 API 表面、方向/参数
 * 校验、devm 记账与派发；分配内存、换算总线地址、cache clean/invalidate 全部
 * 由板级提供 —— 这些强依赖体系结构（cache 开没开、是否恒等映射、行宽）。
 *
 * 为什么不在内核核心里给个「恒等映射 + 空 flush」的默认实现：本层拿不到
 * 「这块内存可不可缓存」的事实，猜错就是**静默数据损坏**（设备读到脏行、CPU
 * 读到旧值）。所以没注册 ops 时 `dma_alloc_coherent()` 返回 NULL、
 * `dma_map_single()` 返回 `DMA_MAPPING_ERROR` —— 都是响亮的失败，驱动按
 * Linux 写法 `if (!buf) return -ENOMEM;` 就能退出，而不是以为内存已可用于
 * DMA。航空级系统宁可「明确不支持」，不可「假装能用」。
 *
 * 约定：地址用 `arkrtos_uptr_t`（shim 的 `dma_addr_t` 就是它，uptr 宽）；
 * `dir` 是 `enum dma_data_direction` 的整型值（0/1/2）；`sync_single` 的
 * `to_cpu` 非 0 表示「设备写完、交给 CPU 读」（invalidate），0 表示「CPU 写完、
 * 交给设备读」（clean）。返回值：`alloc_coherent` 失败返回 NULL（handle 不用
 * 关心），`map_single` 失败返回全 1 哨兵。传 NULL 注销（只用于测试/卸载）。
 * ============================================================ */
struct arkrtos_ldrv_dma_ops {
    void       *(*alloc_coherent)(struct device *dev, arkrtos_uptr_t size,
                                  arkrtos_uptr_t *handle);
    void        (*free_coherent)(struct device *dev, arkrtos_uptr_t size,
                                 void *cpu, arkrtos_uptr_t handle);
    arkrtos_uptr_t (*map_single)(struct device *dev, void *cpu,
                                 arkrtos_uptr_t size, int dir);
    void        (*unmap_single)(struct device *dev, arkrtos_uptr_t addr,
                                arkrtos_uptr_t size, int dir);
    void        (*sync_single)(struct device *dev, arkrtos_uptr_t addr,
                               arkrtos_uptr_t size, int dir, int to_cpu);
};

/* 装/卸板级 DMA ops，返回先前那份（便于测试与恢复）。 */
const struct arkrtos_ldrv_dma_ops *arkrtos_ldrv_dma_set_ops(
    const struct arkrtos_ldrv_dma_ops *ops);

/* ============================================================
 * 时钟的板级 ops（**板级责任**）。shim 侧只管句柄、引用计数与 prepare/
 * enable 深度；**速率是多少、门控怎么写**由板级回答 —— 那是 CCM/CRG 寄存器，
 * 属芯片而不是本层。没装 ops 时 `clk_get_rate()` 回 0（不知道）、
 * `clk_set_rate()` 回 -ENOTSUP、`clk_round_rate()` 回负值：宁可"明确不知道"，
 * 也不编一个看似合理的频率 —— 拿错频率做分频会算错波特率/像素时钟，属于
 * 静默错数据，比响亮的失败糟得多。
 *
 * 约定：`id` 是驱动传给 `clk_get(dev, id)` 的那一个（可为 NULL，表示"这个设备
 * 的主时钟"）；返回 0 表示"本板不认识这个时钟"；`set_rate` 成功回 0、失败回负
 * errno；`round_rate` 把可接受的实际频率写进 `*out`，无此能力返回负 errno
 * （-ENOTSUP）。传 NULL 注销 ops（只用于测试/卸载）。
 * ============================================================ */
struct arkrtos_ldrv_clk_ops {
    uint32 (*get_rate)(struct device *dev, const char *id);
    int32  (*set_rate)(struct device *dev, const char *id, uint32 hz);
    int32  (*round_rate)(struct device *dev, const char *id, uint32 hz,
                         uint32 *out);
};

/* 装/卸板级时钟 ops，返回先前那份（便于测试与恢复）。 */
const struct arkrtos_ldrv_clk_ops *arkrtos_ldrv_clk_set_ops(
    const struct arkrtos_ldrv_clk_ops *ops);

/* 时钟层账本：句柄与 prepare/enable 的收发次数。`unbalanced` 是**驱动写错的
 * 证据**（多 unprepare / 多 disable），Linux 只打印警告，这里计数以便门禁判。
 * `null_ops` 记"没装板级 ops 就被要求设频/取整"的次数。 */
typedef struct {
    uint32 gets;        /* clk_get/ devm_clk_get 成功次数（含复用） */
    uint32 puts;        /* clk_put 次数 */
    uint32 prepared;    /* 进入 prepared 状态的次数（深度 0 → 1） */
    uint32 prepares;    /* 累计 prepare 调用 */
    uint32 unprepares;  /* 累计 unprepare 调用 */
    uint32 enables;     /* 累计 enable 调用 */
    uint32 disables;    /* 累计 disable 调用 */
    uint32 unbalanced;  /* 深度已是 0 还 unprepare/disable 的次数 */
    uint32 exhausted;   /* 句柄池满导致 clk_get 失败的次数 */
    uint32 set_rates;   /* 累计 clk_set_rate 调用（含失败） */
    uint32 round_rates; /* 累计 clk_round_rate 调用（含失败） */
} arkrtos_ldrv_clk_stats_t;

/* 读时钟层账本；out 为空返回 ARKRTOS_LDRV_ERR_PARAM。 */
int32 arkrtos_ldrv_clk_stats(arkrtos_ldrv_clk_stats_t *out);

/* ============================================================
 * sysfs 属性表的派发入口（**本层没有 /sys 文件系统**）
 * @details 驱动侧用 `sysfs_create_group()` / `DEVICE_ATTR_*` 把「哪个值叫什么、
 *          谁能读写」写成静态表；本层做的是这张表的语义（同名冲突、表满、
 *          分组前缀、按名派发、mode 判权限），不做文件系统本身。
 *
 *          下面三个读数就是本层的 `cat`/`echo`：门禁用它们逐条对账，
 *          板级/小 shell 也可以把属性暴露成命令。
 *
 *          `sysfs_read` 给 show 回调的是 Linux 那样的 4 KiB 页（回调里
 *          写 `sysfs_emit()`），返回拷贝到调用者缓冲的长度；`len` 不够时
 *          可见地截断（返回值变小），不越界。`sysfs_write` 原样转给 store，
 *          返回 store 的返回值（正常是 count）。两条都按 mode 判 `-EACCES`
 *          （Linux 是 VFS 在 open() 时判的）。
 * ============================================================ */
uint32 arkrtos_ldrv_sysfs_count(const struct device *dev);
const char *arkrtos_ldrv_sysfs_name(const struct device *dev, uint32 idx);
int32 arkrtos_ldrv_sysfs_read(struct device *dev, const char *name,
                              char *buf, uint32 len);
int32 arkrtos_ldrv_sysfs_write(struct device *dev, const char *name,
                               const char *buf, uint32 len);

/* 设备卸载时还留在表上、**没经 devm 登记**的属性个数（驱动忘摘的证据）。
 * 这些入口在卸载时会被强制扔掉（留着会指向已释放的驱动数据），但计数留下。 */
uint32 arkrtos_ldrv_sysfs_leftover(void);

/* ============================================================
 * debugfs 值表的派发入口（**本层没有 /sys/kernel/debug**）
 * @details 驱动侧用 `debugfs_create_u32("count", 0644, dir, &drv->count)`
 *          这一族把「名字 + 位宽 + 读写格式」压在一次调用里；本层做的是这
 *          张值表的语义（目录前缀、重名/表满/超长名/父非目录分别记账、
 *          按位宽格式化、按 mode 判权限、溢出拒绝），不做文件系统本身。
 *
 *          `debugfs_read` 按位宽输出文本（u* 十进制、x8..x64 补零十六进制、
 *          bool 输出 `Y\n`/`N\n`），返回拷贝长度；`len` 不够时可见地截断。
 *          `debugfs_write` 解析十进制或 0x 十六进制、容忍一个行尾换行，溢出
 *          -ERANGE、非法 -EINVAL、读目录 -EISDIR、名字不存在 -ENOENT、
 *          无写权限 -EACCES。两者都是本层的 `cat`/`echo`，不做 VFS。
 * ============================================================ */
typedef struct {
    uint32 created;      /* 成功登记次数 */
    uint32 removed;      /* 成功摘除次数（含递归摘子项） */
    uint32 dup;          /* 同名冲突次数（-EEXIST 口径） */
    uint32 full;         /* 表满次数 */
    uint32 nametoolong;  /* 路径超长次数 */
    uint32 badparent;    /* 父句柄不是目录的次数 */
    uint32 badparam;     /* 空名/值指针为空等参数错误次数 */
    uint32 stray;        /* 外来（非本表）dentry 句柄次数 */
    uint32 noent;        /* 按名读写时名字不存在次数 */
    uint32 eisdir;       /* 对目录读写次数 */
} arkrtos_ldrv_debugfs_stats_t;

/* 表内条目数 / 第 idx 条的名字（越界返回 NULL）。 */
uint32 arkrtos_ldrv_debugfs_count(void);
const char *arkrtos_ldrv_debugfs_name(uint32 idx);
/* 第 idx 条是不是目录：越界 -1，目录 1，值文件 0（LDRVFS 靠它区分
 * /sys/kernel/debug 下的目录与文件，不靠“有没有子项”猜）。 */
int32 arkrtos_ldrv_debugfs_isdir(uint32 idx);
/* 按名读/写一个值文件，返回长度或负 errno。 */
int32 arkrtos_ldrv_debugfs_read(const char *name, char *buf, uint32 len);
int32 arkrtos_ldrv_debugfs_write(const char *name, const char *buf, uint32 len);
/* 读账本；out 为空返回 ARKRTOS_LDRV_ERR_PARAM。 */
int32 arkrtos_ldrv_debugfs_stats(arkrtos_ldrv_debugfs_stats_t *out);

/* ============================================================
 * dmaengine 的板级 ops（**板级责任**）
 * @details 框架部分（描述符、cookie、提交队列、完成回调、terminate）在 shim
 *          里；真正编程传输控制器的是板级 —— 寄存器布局、通道映射、中断号
 *          都是芯片而不是本层。注册一个引擎：
 *
 *              arkrtos_ldrv_dmaengine_set_engine("dma0", 2u, &my_ops);
 *
 *          没有注册引擎时 `dma_request_chan()` 一律 `ERR_PTR(-ENODEV)` ——
 *          响亮的失败，不假装有通道。
 *
 *          完成回报：引擎每完成一笔，必须调
 *          `arkrtos_ldrv_dmaengine_complete(chan, cookie, residue)`。允许在
 *          `start()` 里同步调（QEMU 的循环拷贝引擎就是）；也允许事后从中断/
 *          任务里调。**同一个通道同时只跑一笔**（框架串行化）：上一笔没完成
 *          之前不会再调 `start()`。
 *
 *          约定：`chan` 是引擎内的通道号（0..channels-1，不是句柄）；
 *          `cookie` 是框架发号的整型（≥1），完成时必须原样回传；
 *          `residue` 是完成时的残留字节数（正常 0）。`stop()` 必须是同步的
 *          （返回时硬件已停）；`start()`/`stop()`/`config()` 可以为 NULL，
 *          语义分别是「不会成功启动（如实回错误）」「引擎本来就是同步停的、
 *          不需要通知」「不支持从设备配置」（回 -ENOTSUP）。
 *
 *          `dmaengine_terminate_*()`：先调 `stop()`（非 NULL 且确有在途），
 *          再把本通道队列里的**以及已预好但从未提交的**描述符全部交还描述符
 *          表（后者不给回，16 条预满就再也拿不到）。被丢的 cookie 之后报
 *          `DMA_ERROR`，不会报 `IN_PROGRESS` 让调用方永久等待；引擎如果违反
 *          「stop 同步」的契约，后续 completion 会落进 `stray_complete`。
 * ============================================================ */

/* 一笔传输的描述（`kind` = 0 是 memcpy，1 是 slave_sg）。`src`/`dst`/`len`
 * 只在 kind=0 时有效；`sgl`/`sg_len` 只在 kind=1 时有效，且段表在传输完成
 * 之前必须一直有效（本层不复制段表，也不替调用方映射地址）。 */
typedef struct {
    int32              kind;
    int32              dir;     /* 0..3，同 enum dma_transfer_direction */
    arkrtos_uptr_t     src;
    arkrtos_uptr_t     dst;
    uint32             len;     /* 字节 */
    struct scatterlist *sgl;
    uint32             sg_len;
} arkrtos_ldrv_dma_xfer_t;

/* 从设备配置的板级形状（与驱动侧 struct dma_slave_config 逐字段对应）。
 * `src_width`/`dst_width` 是字节数，0 = 未指定。 */
typedef struct {
    int32          dir;
    arkrtos_uptr_t src_addr;
    arkrtos_uptr_t dst_addr;
    uint32         src_width;
    uint32         dst_width;
    uint32         src_burst;
    uint32         dst_burst;
    uint32         slave_id;
} arkrtos_ldrv_dma_slave_cfg_t;

/* 框架三张定长表的深度（驱动自检/门禁按它们判"满了要响亮失败"）。 */
#ifndef ARK_LDRV_DMA_CH_MAX
#define ARK_LDRV_DMA_CH_MAX    8
#endif
#ifndef ARK_LDRV_DMA_DESC_MAX
#define ARK_LDRV_DMA_DESC_MAX  16
#endif
#ifndef ARK_LDRV_DMA_QUEUE_MAX
#define ARK_LDRV_DMA_QUEUE_MAX 4
#endif

struct arkrtos_ldrv_dmaengine_ops {
    int32 (*start)(uint32 chan, uint32 cookie,
                   const arkrtos_ldrv_dma_xfer_t *xfer);
    int32 (*stop)(uint32 chan);
    int32 (*config)(uint32 chan, const arkrtos_ldrv_dma_slave_cfg_t *cfg);
};

/* 登记/注销引擎（`ops == NULL` 或 `channels == 0` 为注销）。注销时仍在跑的
 * 传输会被停掉、排队描述符标 terminated；有通道被占用时回 `-EBUSY`。`name`
 * 是 `dma_request_chan()` 的匹配串（NULL = 任意名字都匹配）。
 * 返回 0 / 负 errno。 */
int32 arkrtos_ldrv_dmaengine_set_engine(const char *name, uint32 channels,
                                        const struct arkrtos_ldrv_dmaengine_ops *ops);

/* 引擎完成一笔（IRQ 或任务上下文均可）。cookie 对不上/没有在途工作时计数，
 * 不去猜是谁的完成。 */
void arkrtos_ldrv_dmaengine_complete(uint32 chan, uint32 cookie, uint32 residue);

/* 账本：每一条都是「驱动/引擎写错了」的证据，不是装饰。 */
typedef struct {
    uint32 requests;       /* dma_request_chan 成功次数 */
    uint32 releases;       /* dma_release_channel 成功次数 */
    uint32 configs;        /* slave_config 成功派发次数 */
    uint32 config_unsup;   /* 引擎没有 config 回调的次数（-ENOTSUP） */
    uint32 prep_memcpy;    /* prep_dma_memcpy 成功次数 */
    uint32 prep_sg;        /* prep_slave_sg 成功次数 */
    uint32 submits;        /* submit 入队成功次数 */
    uint32 queue_full;     /* 队列满导致 submit 失败次数 */
    uint32 desc_full;      /* 描述符表满导致 prep 失败次数 */
    uint32 started;        /* 交给引擎 start 的次数（含引擎返回错误） */
    uint32 start_errors;   /* 引擎 start 返回负值的次数 */
    uint32 completes;      /* 有效完成回报次数 */
    uint32 callbacks;      /* 因 DMA_PREP_INTERRUPT 而调的回调次数 */
    uint32 terminations;   /* terminate 调用次数（含无事可停） */
    uint32 terminated;     /* 被终止丢弃的描述符数 */
    uint32 stray_complete; /* 没有在途工作时的完成回报次数 */
    uint32 bad_cookie;     /* 在途工作存在但 cookie 对不上的次数 */
    uint32 no_engine;      /* 没有引擎就取通道的次数 */
    uint32 no_channel;     /* 没有空闲通道/名字不匹配的次数 */
    uint32 bad_param;      /* 空指针/非法方向/非法位宽等参数错误次数 */
} arkrtos_ldrv_dmaengine_stats_t;

int32  arkrtos_ldrv_dmaengine_stats(arkrtos_ldrv_dmaengine_stats_t *out);
/* 该引擎通道上排队（含在途）的描述符数；越界返回 0。 */
uint32 arkrtos_ldrv_dmaengine_pending(uint32 chan);

/* ============================================================
 * I2C 总线框架（**内核侧**，控制器在板级）
 * @details 框架部分（适配器/客户端表、驱动匹配、传输派发、SMBus 助手）在
 *          shim 里；**控制器**是板级 —— 寄存器、时钟分频、重复起始、中断都
 *          是芯片而不是本层。板级只做三步：
 *
 *              static struct i2c_adapter my_adap = { ... };
 *              static const struct i2c_algorithm my_algo = { my_xfer, my_func };
 *              i2c_add_adapter(&my_adap);          // nr 由板级填
 *
 *          没有登记适配器时 `i2c_transfer()` 一律 `-ENODEV`；没有
 *          `master_xfer` 时 `-EOPNOTSUPP` —— 响亮的失败，不假装能读。
 *
 *          约定：`master_xfer(adap, msgs, num)` 返回**已传消息数**（Linux
 *          同口径），失败返回负 errno；同一适配器上传输是串行的（重入回
 *          `-EBUSY`，本层没有等待队列）。`i2c_transfer()` 成功返回 num，
 *          失败返回负 errno。
 *
 *          客户端由板级 `i2c_new_device()` 显式建（本层不做设备树实例化）；
 *          驱动登记或客户端登记都会触发一轮匹配，probe 失败的客户端会
 *          逆序回卷 devres 并计入账本。
 * ============================================================ */

#ifndef ARK_LDRV_I2C_ADAPTER_MAX
#define ARK_LDRV_I2C_ADAPTER_MAX 4
#endif
#ifndef ARK_LDRV_I2C_CLIENT_MAX
#define ARK_LDRV_I2C_CLIENT_MAX  8
#endif
#ifndef ARK_LDRV_I2C_DRIVER_MAX
#define ARK_LDRV_I2C_DRIVER_MAX  4
#endif

/* 账本：每一条都是「驱动/控制器写错了」的证据，不是装饰。前三条是**当前**
 * 登记在案的数量（不是累计），其余是累计次数。 */
typedef struct {
    uint32 adapters;        /* 当前已登记的适配器数 */
    uint32 clients;         /* 当前已登记的客户端数 */
    uint32 drivers;         /* 当前已登记的 i2c_driver 数 */
    uint32 transfers;       /* i2c_transfer 成功次数 */
    uint32 msgs;            /* 成功传出去的消息总条数 */
    uint32 xfer_errors;     /* 控制器 master_xfer 返回负值/0 的次数 */
    uint32 bad_msg;         /* 参数检查拒绝次数（空指针/len 0/地址越界/10 位） */
    uint32 no_adapter;      /* 适配器没登记 / 没有 master_xfer 的次数 */
    uint32 busy;            /* 同一适配器传输重入被拒次数 */
    uint32 addr_conflict;   /* 同总线重复地址被拒次数 */
    uint32 probes;          /* 客户端 probe 成功次数 */
    uint32 probe_failures;  /* 客户端 probe 返回非 0 次数 */
    uint32 smbus;           /* SMBus 助手发起的传输次数 */
} arkrtos_ldrv_i2c_stats_t;

int32 arkrtos_ldrv_i2c_stats(arkrtos_ldrv_i2c_stats_t *out);

/* reset() 内部调用：清空适配器/客户端/驱动三张表与账本（与 dmaengine 同
 * 口径——一次登记对应一本账）。不对外承诺幂等，只允许在测试里没有任何
 * 客户端在用的时候调。 */
void  arkrtos_ldrv_i2c_reset(void);

/* ============================================================
 * SPI 总线框架（**内核侧**，控制器在板级）
 * @details 与 I2C 同一分工：控制器表、设备表、驱动匹配、消息泵、模式/位宽/
 *          速率校验、CS 与段间延时在 shim（`<linux/spi.h>`）；**寄存器、FIFO、
 *          时钟分频**在板级 —— 板级填一个 `struct spi_controller` + 它的
 *          `transfer_one()`（可选 `set_cs()` / `setup()`）再
 *          `spi_register_controller()`。
 *
 *          没有登记控制器时 `spi_sync()` 一律 `-ENODEV`；控制器没有
 *          `transfer_one` 时控制器根本登记不上（`-EOPNOTSUPP`）—— 一个不能
 *          传数据的总线是假的总线。
 *
 *          约定：`transfer_one(ctlr, spi, xfer)` 返回 0 继续、1 表示「消息到此
 *          为止」（Linux 同义，不是错误）、负 errno 是失败。本层**不做静默钳位**：
 *          按 50 MHz 写的传输在 1 MHz 的控制器上会被拒绝（`-EINVAL`），而不是
 *          悄悄降频跑完 —— 「看起来成功」在航空级系统里是最贵的一种错。
 *
 *          客户端由板级 `spi_new_device()` 显式建；驱动登记或设备登记都会
 *          触发一轮匹配，probe 失败的设备会逆序回卷 devres 并计入账本。
 * ============================================================ */

#ifndef ARK_LDRV_SPI_CONTROLLER_MAX
#define ARK_LDRV_SPI_CONTROLLER_MAX 2
#endif
#ifndef ARK_LDRV_SPI_DEVICE_MAX
#define ARK_LDRV_SPI_DEVICE_MAX  4
#endif
#ifndef ARK_LDRV_SPI_DRIVER_MAX
#define ARK_LDRV_SPI_DRIVER_MAX  2
#endif

/* 账本：前三条是**当前**登记在案的数量（不是累计），其余是累计次数。
 * `truncated` 是「控制器写了比 len 还多的字节」的次数 —— 只有坏控制器才会
 * 让它非零，驱动侧看见它说明总线不可信。 */
typedef struct {
    uint32 controllers;     /* 当前已登记的控制器数 */
    uint32 devices;         /* 当前已登记的从设备数 */
    uint32 drivers;         /* 当前已登记的 spi_driver 数 */
    uint32 messages;        /* spi_sync 成功跑完的消息数 */
    uint32 transfers;       /* 成功推进的传输段数 */
    uint32 tx_bytes;        /* 下发字节数 */
    uint32 rx_bytes;        /* 收回字节数 */
    uint32 errors;          /* 控制器 transfer_one 返回负值的次数 */
    uint32 bad_arg;         /* 参数校验拒绝次数（空指针/len 0/tx与rx都空等） */
    uint32 no_ctlr;         /* 控制器/设备没登记的拒绝次数 */
    uint32 busy;            /* 同一控制器消息重入被拒次数 */
    uint32 cs_conflict;     /* 同总线重复片选被拒次数 */
    uint32 setup_errors;    /* spi_setup 被控制器能力拒绝的次数 */
    uint32 probes;          /* 设备 probe 成功次数 */
    uint32 probe_failures;  /* 设备 probe 返回非 0 次数 */
} arkrtos_ldrv_spi_stats_t;

int32 arkrtos_ldrv_spi_stats(arkrtos_ldrv_spi_stats_t *out);

/* reset() 内部调用：清空控制器/设备/驱动三张表与账本（与 i2c 同口径）。
 * 板级填的 `struct spi_controller` 对象本身不动（生命周期归板级）。 */
void  arkrtos_ldrv_spi_reset(void);

/* ============================================================
 * IOMMU 的板级 ops（**板级责任**）。内核侧的 IOMMU 层只做域/设备绑定/映射
 * 账本/参数与对齐校验/IOVA 窗口边界/缺页上报；**页表、TLB、权限寄存器**由
 * 板级提供 —— 那是 SoC 的 MMU/IOTLB 而不是本层。
 *
 * 为什么不在内核核心里给「恒等映射」默认实现：本层拿不到「设备看到的是哪个
 * 地址空间」的事实（i.MX6UL 这类 SoC 根本没有 IOMMU），猜错就是**静默数据
 * 损坏**。所以没装 ops 时 `iommu_domain_alloc()` 回 NULL、`iommu_map()` 回
 * `-ENODEV`：响亮地不支持，而不是假装有隔离。
 *
 * 约定：`iova_window` 是域可用的 IOVA 窗口字节数，必须是 2 的幂、>= 4096、
 * <= 1 MiB（本层按 4 KiB 页粒度校验 iova/paddr/size，超窗 `-EINVAL`）；
 * `domain_alloc` 建页表根（失败回 NULL），`domain_free` 拆它；`map` 成功回 0、
 * 失败回负 errno（`-EIO` 之外都按「板级拒绝」记一次 map_failures）；`unmap`
 * 返回实际撤销的字节数（本层只按整条撤销派发，所以应当回 size）；`tlb_sync`
 * 在每次映射/撤销成功后调一次（`what`：0 = 本次范围、1 = 全量失效）；
 * `iova_to_phys` 只在查询时调（本层不信任它做映射账本，只做交叉核对）。
 * 传 NULL 注销（只用于测试/卸载）。
 * ============================================================ */
#define ARK_LDRV_IOMMU_DOMAIN_MAX 2

struct arkrtos_ldrv_iommu_ops {
    const char     *name;
    arkrtos_uptr_t  iova_window;
    void  *(*domain_alloc)(void);
    void   (*domain_free)(void *priv);
    int32  (*map)(void *priv, arkrtos_uptr_t iova, arkrtos_uptr_t paddr,
                  arkrtos_uptr_t size, uint32 prot);
    arkrtos_uptr_t (*unmap)(void *priv, arkrtos_uptr_t iova,
                            arkrtos_uptr_t size);
    arkrtos_uptr_t (*iova_to_phys)(void *priv, arkrtos_uptr_t iova);
    void   (*tlb_sync)(void *priv, arkrtos_uptr_t iova, arkrtos_uptr_t size,
                       int all);
};

const struct arkrtos_ldrv_iommu_ops *arkrtos_ldrv_iommu_set_ops(
    const struct arkrtos_ldrv_iommu_ops *ops);

/* 账本：前三条是**当前**状态，其余是累计次数。`no_ops` 与 `overlap` 是
 * 「驱动/板级写错了」的证据，不是装饰。 */
typedef struct {
    uint32 domains;         /* 当前已分配的域数 */
    uint32 mappings;        /* 当前映射条目总数 */
    uint32 attached;        /* 当前已挂设备数 */
    uint32 mapped_bytes;    /* 当前映射字节总数 */
    uint32 maps;            /* 累计成功映射次数 */
    uint32 map_failures;    /* 累计失败的映射请求 */
    uint32 unmaps;          /* 累计成功撤销次数 */
    uint32 unmap_misses;    /* 撤销范围没有精确命中条目 */
    uint32 bad_param;       /* 参数/对齐/窗口/权限拒绝 */
    uint32 overlap;         /* IOVA 与已有条目重叠 */
    uint32 no_ops;          /* 没有板级 ops 的域申请/映射尝试 */
    uint32 attach_busy;     /* 设备已挂在别的域 */
    uint32 faults;          /* 上报的缺页总次数 */
    uint32 faults_handled;  /* 有处理函数且返回 0 */
    uint32 faults_unhandled;/* 没处理函数或处理函数返回非 0 */
    uint32 tlb_syncs;       /* 板级 tlb_sync 调用次数 */
    uint32 phys_mismatch;   /* iova_to_phys 与板级页表读回不一致（板级写错了） */
} arkrtos_ldrv_iommu_stats_t;

int32 arkrtos_ldrv_iommu_stats(arkrtos_ldrv_iommu_stats_t *out);

/* 板级在硬件缺页中断里调：找到该设备挂的域并调它装的处理函数。没有域 /
 * 没有处理函数都是 `-ENODEV`/`-EINVAL` 并记账，**不自动解绑设备**（解绑之后
 * 所有传输都失败，这个决定交调用方）。 */
int32 arkrtos_ldrv_iommu_report_fault(struct device *dev,
                                      arkrtos_uptr_t iova, uint32 flags);

/* reset() 内部调用：撤销所有域上的映射、释放页表根、清设备表与账本。 */
void  arkrtos_ldrv_iommu_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* __ARKRTOS_LDRV_H__ */
