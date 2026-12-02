# Linux 驱动源码级移植（shim）：在 Ark RTOS 上原样编 Linux 写法的驱动

**[简体中文](Linux驱动源码级移植-shim.md) | English([Linux驱动源码级移植-shim.en.md](Linux驱动源码级移植-shim.en.md))**

## 0 一句话

让**按 Linux 驱动写法**写的源码（`platform_driver` + `probe()` + `gpio_chip` +
`readl/writel` + `of_*` + `devm_*`）在 Ark RTOS 上**原样编译、原样注册、原样跑**。
首个驱动是 i.MX6UL 的 `gpio-mxc`（5 路控制器、160 根线），在 QEMU 上跑出
`[LDRV] PASS`。

**边界先说清**：这是**源码级**兼容 —— 驱动重编进本镜像，**不收 `.ko`**、不做 ELF
重定位加载（Ark 自研 ABI，`.ko` 已明确移出范围）。第 4 节列的是明确不做的项。

## 1 为什么需要这一层

路线裁定（2026-11-29）是「Ark 自研 ABI，`.ko` 移出范围」，于是「Linux 100% 驱动」
只剩一条可行路径：**源码级移植**。目标是让一份 Linux 驱动源码只改板级接线（谁在
哪个地址、哪根线），不改驱动主体。要做到这一点，缺的不是"能编过"，而是驱动真正
依赖的那几件内核设施：

| 驱动依赖的东西 | Linux 里叫什么 | Ark 上怎么办 |
|---|---|---|
| 设备从哪来 | `platform_device` + 设备树 | 静态 C 表（`device_node` + `ARK_LDRV_PROP_U32`） |
| 怎么匹配 | `of_match_table` / 名字 | 同一套，compatible 优先、名字兜底 |
| 随手分配、失败自动回收 | `devm_kzalloc` / devres | 8 条定长 devres 表 + 探测失败逆序回卷 |
| 寄存器访问 | `readl` / `writel` | 物理地址直访（A7 MMIO 恒等映射） |
| GPIO 编号与记账 | gpiolib（`gpio_chip` + `gpio_request`） | 8 槽 chip 表 + 256 线位图记账 |
| 打印 | `dev_err` / `printk` | 极简格式化器（支持 `%08x`、`%08lx`、`%-8s`） |
| 时钟 | `clk_get` / `clk_prepare_enable` / `clk_get_rate` | 句柄与深度在 shim，速率/门控交板级（见 §4.11） |
| 属性表 | `DEVICE_ATTR_RW` / `sysfs_create_group` / `sysfs_emit` | 登记表 + 分组前缀 + 按名派发；不做 VFS（见 §4.13） |
| 调试值表 | `debugfs_create_u32` / `debugfs_create_bool` / `debugfs_remove` | 值指针登记表 + 按位宽按名读写；不做 file_operations（见 §4.15） |
| 传输引擎 | `dma_request_chan` / `dmaengine_submit` / `dmaengine_terminate_*` | 描述符、cookie、队列、完成回调在内核层；引擎寄存器与 cache 交板级 ops（见 §4.16） |
| I2C 总线 | `i2c_add_adapter` / `i2c_transfer` / `i2c_smbus_*` | 适配器/客户端/驱动表与 SMBus 助手在内核层；寄存器时序交板级 `master_xfer`（见 §4.17） |
| IOMMU | `iommu_domain_alloc` / `iommu_map` / `iommu_attach_device` | 域/设备绑定/映射账本与参数校验在内核层；页表与 TLB 交板级 ops（见 §4.18） |
| GPIO 中断 | `gpiochip_irqchip_add` / `gpio_to_irq` / `irq_set_chained_handler_and_data` | 线性 `irq_domain` + `irq_chip` + 流处理器 + 级联在内核层；ICR/IMR/ISR 的位序交板级（见 §4.21） |
| 唤醒源 / 亲和性 | `enable_irq_wake` / `irq_set_wake` / `irq_set_affinity_hint` | 引用计数与单核判定在内核层，控制器直接拒绝「没有唤醒通路」；没有 PM 子系统（见 §4.23） |

## 2 组成

```
kernelsrc/linuxshim/include/linux/      # 27 个薄头文件，全部自研，不含 Linux 源码
    types.h errno.h kernel.h io.h printk.h slab.h of.h device.h
    platform_device.h module.h clk.h gpio.h gpio/driver.h gpio/consumer.h
    interrupt.h irq.h irqdomain.h cpumask.h regmap.h pinctrl/consumer.h
    dma-mapping.h sysfs.h debugfs.h dmaengine.h i2c.h iommu.h spi.h
kernelsrc/include/arkrtos_ldrv.h        # Ark 侧账本与入口（灌 arena、init、stats）
kernelsrc/src/arkrtos_ldrv.c            # ~8900 行：arena/devres/设备树/platform/gpiolib/gpiod/regmap/pinctrl/dma/clk/中断（含线性域与级联）/printf/sysfs/debugfs/dmaengine/i2c/iommu/spi
board/imx6ull_100ask/drvgpio_mxc.c      # 首个 Linux 写法驱动：i.MX6UL GPIO1..5（**板级**，含 `irq_chip` 与级联处理器）
board/imx6ull_100ask/drvgpiokey.c       # GPIO 按键客户端（`ark,gpio-key`，`gpiod_get`→`request_irq`，**板级**）
board/imx6ull_100ask/drvi2c_imx.c       # i.MX6UL I2C1 控制器驱动（轮询，**板级**）
board/imx6ull_100ask/drvtmp105.c        # TMP105 温度传感器客户端驱动（sysfs 属性，**板级**）
board/imx6ull_100ask/drvspi_imx.c       # i.MX6UL ECSPI4 控制器驱动（轮询，**板级**）
board/imx6ull_100ask/drvspiflash.c      # `spi-nor-lite` 客户端（只读三属性，**板级**）
kernelsrc/components/ark_vfs/port/ark_vfs_ldrvfs.c
                                        # /sys 这层 VFS（fsdrv "ldrvfs"，由上面两张登记表供给）
```

**芯片驱动为什么不放在 `kernelsrc/src/`**：每个 example 的 Makefile 用
`$(wildcard kernelsrc/src/*.c)` 收源文件，放在内核核心就等于"谁的镜像都编进这颗芯片
的寄存器偏移、线数和 compatible 串"。所以芯片驱动下沉到 `board/<chip>/`，内核只留
一个**契约钩子**（`arkrtos_ldrv.h`）：

```c
int arkrtos_ldrv_register_builtin_drivers(void);   /* 由板级源文件定义 */
```

`arkrtos_ldrv.c` 只调这一个函数，不认识任何芯片名；换芯片 = 复制
`board/imx6ull_100ask/drvgpio_mxc.c` 改寄存器口径 + 在板子 Makefile 的 `SRCS_C` 里
写一行，内核一行不动。钩子**故意不给弱默认实现**：漏挂驱动应当是链接错误，而不是
"0 个驱动"的假绿。门禁 `hw-decoupling` 钉住这三件事（见 §7）。

`module_platform_driver(x)` 在 Linux 里把驱动塞进链接段；这里宏展开成一个**具名注册
函数** `arkrtos_ldrv_module_##x()`，由板级 `arkrtos_ldrv_register_builtin_drivers()`
的显式表调用 —— 「写了 `module_platform_driver` 就会被注册」这一条在源码层面仍然
成立，只是登记点从链接段变成了一张显式表。

## 3 首个驱动：i.MX6UL GPIO（以及一次真实的寄存器口径纠错）

第一版按「DR_SET / DR_CLEAR / DR_TOGGLE 位带别名寄存器（0x24/0x28/0x2C）写 1 生效」
实现输出，QEMU 上直接数据中止：

```
[A7 FATAL] dabt pc=80002260 ... far=0209C024 fsr=0808
```

查根因用了两步，而不是猜：

1. QEMU monitor `info mtree -f`：`imx.gpio` 的映射窗口**只有 0x20 字节**
   （`000000000209c000-000000000209c01f`），`xp` 到 `0x209c020` 就是
   `Cannot access memory`；
2. 核对 i.MX6UL/6ULL 参考手册：这一代 GPIO **只有 8 个寄存器** ——
   `DR(0x00) GDIR(0x04) PSR(0x08) ICR1(0x0C) ICR2(0x10) IMR(0x14) ISR(0x18)
   EDGE_SEL(0x1C)`。**没有 DR_SET**，那是 i.MX8 一类 SoC 才有的。

于是输出改成 **DR 读改写**（与 Linux `drivers/gpio/gpio-mxc.c` 的 `mxc_gpio_set()`
一致）；`direction_output` 先写 DR 再置 GDIR 位。

### 3.1 PSR 读不回来：一个必须写明的仿真边界

Linux 的 `mxc_gpio_get()` 读 PSR。实测 QEMU 的 `imx.gpio` 模型**不把内部输出回灌
PSR**：`GDIR=0x20`、`DR=0x20` 之后 `PSR` 仍是 0（driver 的 `regs out1` 行三列都在
串口里，肉眼可核）。照抄 Linux 会得到仿真永远 0 的假读数。

按参考手册 32.5.1，**DR 的读是方向相关的**：输出读回写入值、输入读回 pad 状态
（=PSR）。所以 Ark 侧 `get` 读 **DR**：硅片上与读 PSR 等价，仿真可验。代价如实写在
驱动注释里 —— 读 DR 看不到「外部把输出拉反」这种情况，要那一路就得等真机/中断。

## 4 覆盖的 API 与明确不做的

**已提供**：`platform_device_register/unregister`、`platform_driver_register/
unregister`、`platform_get_resource`、`platform_get_irq`、
`devm_ioremap_resource`/`devm_platform_ioremap_resource`、`devm_kzalloc`/
`devm_kfree`/`devres_release_all`、`kmalloc/kzalloc/kfree`、`of_property_read_u32
(_index)`/`of_property_read_bool`/`of_match_device`/`of_node_full_name`、
`request_irq`/`request_threaded_irq`/`free_irq`/`enable_irq`/`disable_irq(_nosync)`/
`irq_is_requested`/`devm_request_irq`/`devm_request_threaded_irq`、
**generic irq 层** `irq_chip`/`irq_data`/`irq_desc`/`irq_set_chip_and_handler`/
`irq_set_chip_data`/`irq_get_irq_data`/`irq_set_irq_type`/`generic_handle_irq`/
`handle_level_irq`/`handle_edge_irq`/`handle_simple_irq`/
`irq_set_chained_handler_and_data`/`chained_irq_enter`/`chained_irq_exit`、
**线性中断域** `irq_domain_add_linear`/`irq_domain_remove`/`irq_create_mapping`/
`irq_find_mapping`、**gpio 中断** `gpiochip_irqchip_add`/
`gpiochip_set_chained_irqchip`/`gpiochip_irqchip_remove`/`gpiochip_get_data`、
**唤醒源与亲和性** `enable_irq_wake`/`disable_irq_wake`/`irq_set_wake`/
`irq_get_wake_depth`/`irq_set_affinity_hint`/`irq_set_affinity` 与
`linux/cpumask.h`（`struct cpumask`/`cpumask_of`/`cpumask_clear`/
`cpumask_set_cpu`/`cpumask_test_cpu`/`cpumask_empty`/`num_online_cpus`，见 §4.23）、

**`IRQF_SHARED` 共享线**（多条 action 扇出）与 **`IRQF_ONESHOT` 线程化下半部**
（挂在 `ARKRTOS_USE_IRQ` 的内核中断核心上，见 §4.2/§4.8）、
`gpiochip_add_data`/`gpiochip_remove`/`gpiochip_get_base`、`gpio_request/free/
direction_input/direction_output/get_value/set_value/get_direction/to_irq/
is_valid/export(_cansleep)`、**描述符 API** `gpiod_get/get_index/get_optional/
get_index_optional`、`gpiod_put`、`devm_gpiod_get/get_index/get_optional/
get_index_optional`、`devm_gpiod_put`、`gpiod_direction_input/output`、
`gpiod_get_value(_cansleep)`/`gpiod_get_raw_value(_cansleep)`、`gpiod_set_value
(_cansleep)`/`gpiod_set_raw_value(_cansleep)`、`gpiod_to_irq`/`gpiod_is_active_low`/
`gpiod_cansleep`/`gpiod_count`、**描述符数组** `gpiod_get_array`/`gpiod_put_array`/
`devm_gpiod_get_array`/`devm_gpiod_put_array`、**硬件消抖** `gpiod_set_debounce`
（板级钩子，没钩子 `-ENOTSUP`）、**`gpio-hog`**（控制器节点属性，`gpiochip_add_data`
登记时自动申请并锁方向，见 §4.7）、**寄存器映射** `regmap_init_mmio`/
`devm_regmap_init_mmio`/`regmap_exit`/`regmap_read`/`regmap_write`/
`regmap_update_bits`/`regmap_bulk_read`/`regmap_bulk_write`（见 §4.4）、
**pinctrl 状态选择** `pinctrl_get`/`devm_pinctrl_get`/`pinctrl_put`/`devm_pinctrl_put`/
`pinctrl_lookup_state`/`pinctrl_select_state`（见 §4.5）、**DMA 映射**
`dma_alloc_coherent`/`dma_free_coherent`/`dma_map_single`/`dma_unmap_single`/
`dma_sync_single_for_cpu`/`dma_sync_single_for_device`/`dma_mapping_error`/
`dmam_alloc_coherent`/`dmam_free_coherent`/`dma_set_mask`/`dma_set_coherent_mask`/
`dma_set_mask_and_coherent`/`dma_get_required_mask`/`dma_max_mapping_size`/
`dma_get_max_seg_size`、
**散列表多段映射** `sg_init_table`/`sg_init_one`/`sg_set_buf`/`sg_next`/`sg_nents`/
`sg_virt`/`sg_is_last`/`for_each_sg`/`dma_map_sg`/`dma_unmap_sg`/
`dma_sync_sg_for_cpu`/`dma_sync_sg_for_device`（见 §4.6/§4.9）、
**定长块池** `dma_pool_create`/`dma_pool_alloc`/`dma_pool_free`/`dma_pool_destroy`
与其 devm 版 `dmam_pool_create`/`dmam_pool_destroy`
（块仍来自板级 `alloc_coherent`，见 §4.10；掩码与 devm 池的收尾见 §4.12）、
**时钟** `clk_get`/`devm_clk_get`/`devm_clk_get_optional`/`clk_put`/
`clk_prepare`/`clk_unprepare`/`clk_enable`/`clk_disable`/`clk_prepare_enable`/
`clk_disable_unprepare`/`clk_is_enabled`/`clk_get_rate`/`clk_set_rate`/
`clk_round_rate`/`clk_get_name`（句柄与深度在本层，速率与门控交板级，见 §4.11）、
`printk`/`pr_*`/`dev_*`、`readl/writel/
readb/writeb/setbits_le32/clrbits_le32`。

**明确不做**（不是"还没做"，是"这一层不做"）：

- `.ko` 加载 / ELF 重定位（Ark 自研 ABI，已移出范围）；
- 中断子系统里的**域树**（`irq_domain_add_tree`/`add_nomap`/`irq_domain_xlate_*`：
  没有 phandle 就没有翻译输入）、中断**优先级继承**（`irq_set_priority` 那一族，
  本内核的 NVIC/GIC 优先级由板级直接编程）、**真正的多核亲和性**（单核档只判
  「掩码里有没有 CPU0」，见 §4.23）、`irq_set_wake` 的**电源/唤醒硬件**语义
  （记账与回调在层内，GPC/pinmux 的唤醒配置属板级且本内核没有 PM 子系统）；
  只实现**线性域** + 级联（见 §4.21）。`gpio_to_irq` 没接 irqchip 的控制器
  返回 `-ENOSYS`，不猜编号；
  **本层不创建线程**：线程化下半部的调度由板级调泵（见 §4.8）；
- IOMMU 的**页表与 TLB 侧**（域/设备绑定/映射账本/参数校验已在框架层落地，见
  §4.18）、dmaengine 的**控制器驱动**（寄存器/通道映射/cache 维护属
  板级；框架层已落地，见 §4.16）—— 多段映射已见 §4.9，定长池见 §4.10；
  **没有 `struct page` 就没有 `sg_page`/`sg_set_page`/`sg_phys`**，多段映射也不做
  相邻段合并（如实返回 nents）；
- pinctrl 的**驱动侧**（`pinctrl_register`/`pinctrl_desc`/`pinctrl_map` 表）——那属于板级
  与具体 IOMUX，内核核心只做消费者语义（见 §4.5）；
- regmap 的寄存器缓存（regcache）、`regmap_field`/`regmap_irq`/`regmap_bus`、
  I2C/SPI 总线后端、`regmap_read_poll_timeout` 一族（见 §4.4）；
- 电源管理；`sysfs` 只做**属性表的语义**（登记/分组/派发/emit），`debugfs`
  只做**值与目录的登记与读写**，两者都不做文件系统：没有 inode、目录项、
  `poll()`、`bin_attribute`、`is_visible()`、`file_operations`（见 §4.13 / §4.15）；
- phandle / `__symbols__` / 子节点遍历；`of_property_read_u32` 只读 1 个 cell；
- 动态内存增长（arena 是链接期定长 4 KB，不允许睡眠，`GFP_*` 被忽略）。

### 4.1 compatible 是单个字符串，不是列表

`struct device_node` 只有一个 `const char *compatible`，表达不了 Linux「一个节点按
优先级列多个兼容串」的列表。第一版按逗号切分做「任意一项相等」，结果
`"fsl,imx6ul-gpio"` 被切成 `"fsl"` 与 `"imx6ul-gpio"`，**永远匹配不上** —— 逗号是
`vendor,device` 的内部分隔符，不是列表分隔符。宿主用例 `test_ldrv_host.c` 当场抓到
（目标上没暴露，是因为平台设备名恰好与驱动名相同，走的是名字兜底）。

修正为**整串精确比较**。需要匹配多个兼容串时，在驱动侧写多条 `of_device_id`，板级
按最高优先级填一条。

### 4.2 中断走内核中断核心，不是 shim 自己维护一张表

`request_irq` 一族**不**在 shim 里另起一套：它们把线号挂到内核的
`arkrtos_irq_*`（`kernelsrc/include/arkrtos_irq.h`）上，由内核找控制器、调处理器、
统一应答。理由与结构：

- **一条线只有一个答案**。shim 若自己存处理器，port 的中断入口就得知道 shim 存在，
  等于把「驱动 → 内核」的依赖反过来；现在 port 只认 `arkrtos_irq_dispatch(iar)`，
  shim 只是它的一个使用者。
- **控制器是硬件事实**。GIC 作为 `arkrtos_irq_chip_t`（`base=0`、`lines=160`）由
  A7 port 登记，`set_enabled` 复用 `a7_gic_enable_irq()`（group0 / 触发方式 / 优先级 /
  目标核一起配），`ack` 写 `GICC_EOIR`。换 SoC 只换控制器实现，内核核心与 shim 不动。
- **16 槽凭据表**（`s_irq_reqs[]`，键 `(irq, dev_id)`）只为满足 Linux 的配对语义：
  `free_irq(irq, dev_id)` 的 `dev_id` 必须与申请时相同，不匹配静默返回（与 Linux 一致）。
- **支持的形态**：独占线（一条 action）、`IRQF_SHARED` 共享线（同一线多条
  action，扇出在本层做，见 §4.8）、线程化 `request_threaded_irq`（硬处理器只排队，
  下半部在任务上下文跑，见 §4.8）。
- **拒掉的语义要显式**：独占线与共享线混挂 → `-EBUSY`；同一 `dev_id` 在同一线
  重复挂 → `-EBUSY`；`IRQF_ONESHOT` 却没有下半部 → `-EINVAL`；只有下半部
  （`handler == NULL`）却没声明 `IRQF_ONESHOT` → `-EINVAL`；线号超出控制器 →
  `-ERANGE`；没有控制器 → `-ENODEV`。不把「做不到」静默退化成「当私有线用」。
- **`devm_request_irq` 用另一张表**（`struct device` 的 `res_irq[4]`）：`res[]` 的项
  卸载时是 `kfree`，中断要 `free_irq(irq, dev_id)`，混表就得加类型字段。卸载顺序
  必须是**先摘中断、再放内存**（`arkrtos_ldrv_devres_release_all()` 的第一步），
  反了处理器会踩已释放内存。
- **`ARKRTOS_USE_LINUX_DRV=1` 强制 `ARKRTOS_USE_IRQ=1`**：`arkrtos_config.h` 的
  `#error` 与 `Kconfig.features` 的 `depends on` 双重拦。没有中断核心时
  `request_irq` 只剩 `-ENOSYS`，那是「接口在、语义不在」。

实测读数（`IRQ=1`，见 [QEMU模拟器移植与验证](QEMU模拟器移植与验证.md)）：内核侧
`[IRQ] PASS` 与 `stats ... dispatches=5 handled=4 unclaimed=1`；shim 侧宿主用例
`test_ldrv_host.c` 的中断段验了申请/配对/嵌套/自动回卷/stats。**GICv2 的 SGI 是
RAO/WI（永远使能、软件屏蔽无效）**这一条是硬件事实，因此屏蔽语义不在目标上验，
改由假控制器在宿主用例里验。

### 4.3 gpiod 描述符：两格 `<编号, 标志>`，没有 phandle

Linux 4.5+ 的驱动只该用 `gpiod_*`：拿描述符，方向、电平、active-low 挂在描述符上，
驱动不碰全局编号。Ark 的 MCU 档没有 FDT、没有 phandle，所以 `gpios` 属性的约定是
**两格一个描述符**：

```
<全局编号, 标志>      标志 0 = active high，1 = active low（与 Linux GPIO_ACTIVE_LOW 同值）
```

`con_id` 为 `NULL` 读 `gpios`，为 `"reset"` 读 `reset-gpios`（拼不出来 / 超过 32 字节
返回 `-EINVAL`）。形状仍是 Linux 的 `<controller offset flags>` 三元组语义，只是把
前两格压成一个全局编号 —— **没有 phandle 解引用，就没有"驱动拿到错节点"这一类错**。

几条硬约定：

- **与 `gpio_*` 共用同一张 chip 表和同一份请求记账**：同一个脚不能既被 `gpio_request`
  又被 `gpiod_get` 各拿一次，第二次 `-EBUSY`；`gpiod_put` 后 `stats.requests` 必须回 0。
- **active-low 在描述符上，不在驱动里**：`gpiod_direction_output(d, 0)` 对 active-low
  脚落成 **raw=1**；`gpiod_get_value()` 返回逻辑值（`active_low ? !raw : !!raw`），
  `gpiod_get_raw_value()` 返回物理电平。写反了驱动会以为继电器吸合、其实断开。
- **`devm_gpiod_get` 用第三张表**（`struct device` 的 `res_gpiod[4]`）：`res[]` 卸载是
  `kfree`、`res_irq[]` 是 `free_irq`、gpiod 是 `gpiod_put`（内部 `gpio_free`）。卸载
  顺序是 **gpiod → irq → kfree**：gpiod 的 `free` 回调可能间接用到中断账本与驱动上下文，
  必须都排在堆释放之前。
- **不假装硬件语义**：没有开漏通路，`GPIOD_OUT_*_OPEN_DRAIN` 与对应普通输出等价并在头
  文件写明；`gpiod_cansleep()` 恒 0（不睡眠也不真睡眠）；`gpiod_to_irq()` 没回调就
  `-ENOSYS`，不猜编号。
- **错误码确定**：无 `of_node` / 属性或索引缺失 → `-ENOENT`；编号不属于已注册 chip →
  `-ENODEV`；描述符池耗尽 → `-ENOMEM`；无效 flags → `-EINVAL`；已释放的描述符 →
  `-EBADF`（`errno.h` 为此补了 `EBADF 9`）。

### 4.4 regmap：只做 MMIO 的「基址 + 地址策略 + 值位宽」

```c
struct regmap_config {
    const char *name;
    unsigned int reg_bits, val_bits, reg_stride, max_register;
    unsigned int read_flag_mask, write_flag_mask;
    bool (*readable_reg)(struct device *, unsigned int);
    bool (*writeable_reg)(struct device *, unsigned int);
    bool (*volatile_reg)(struct device *, unsigned int);
    bool (*precious_reg)(struct device *, unsigned int);
};
```

- **只做 MMIO**：`regmap_init_mmio(dev, base, cfg)` / `devm_regmap_init_mmio`。基址由驱动
  传进来，本层不认识任何芯片；换 SoC 只换基址，等价于 Linux 的 `devm_regmap_init_mmio`。
- **`reg_bits` 只接受 32**：MMIO 的寄存器地址是**字节偏移**，8/16 位地址总线在这一层没有
  意义；传别的值 `-EINVAL`，不假装能编址。`val_bits` 只接受 8/16/32，对应 `readb/readw/
  readl`。
- **`reg_stride`**：0 视为 1；字节偏移 = `寄存器号 × stride`，与 Linux 同口径（32 位值宽
  的连续寄存器要靠 `reg_stride = 4` 才落到相邻 4 字节）。
- **`max_register` 按寄存器号检查**（不是字节偏移），超出 `-EIO`。`0` 表示不设上界。
- **`read_flag_mask` / `write_flag_mask` 或进寄存器地址**：`offset = reg × stride | mask`，
  与 Linux 的 MMIO 语义一致（用来表达「读地址 bit7 置位」这类总线约定）。
- **访问过滤**：`readable_reg`/`writeable_reg` 返回 false → `-EIO`，与 Linux 一致；静默放行
  会把非法访问落到硬件上。
- **没有寄存器缓存**：`volatile_reg`/`precious_reg` 只接受、不参与判断 —— 每次读都是真硬件，
  语义始终正确，只是慢。头注释里写明：要 regcache 就得处理「写后缓存与硬件不一致」的一堆
  规则，这一层宁慢不乱。
- **`regmap_update_bits`**：读回 → 只改掩码位 → **值没变就不写**（省一次 MMIO，语义不变，
  与 Linux 相同）。
- **`regmap_bulk_read/write`**：逐寄存器走 `regmap_read/write`，按 `val_bits` 宽度紧排
  （`u8[]`/`u16[]`/`u32[]`），寄存器号逐个 +1（再乘 stride）。
- **`devm_regmap_init_mmio` 复用 `dev->res[]`**：`regmap_exit()` 就是 `kfree(map)`，与 `res[]`
  的卸载动作完全一致，因此不为 regmap 再开第四张表；表满 `-ENOMEM`。
- **不做的**：regcache、`regmap_field`/`regmap_irq`/`regmap_bus`、I2C/SPI 后端、
  `regmap_read_poll_timeout`（超时轮询该由驱动自己按需写，不塞进这一层）。

### 4.5 pinctrl：状态名 + 板级 apply 回调

```c
struct pinctrl;                       /* 不透明：一面「状态名」的表 */
struct pinctrl_state;                 /* 一个状态名，只比对不解析 */
struct pinctrl *pinctrl_get(struct device *dev);
struct pinctrl *devm_pinctrl_get(struct device *dev);
void pinctrl_put(struct pinctrl *p);
void devm_pinctrl_put(struct pinctrl *p);
struct pinctrl_state *pinctrl_lookup_state(struct pinctrl *p, const char *name);
int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *state);
```

- **只做「状态选择」**：`pinctrl-names` 是一串 NUL 分隔的名字（`"default\0sleep\0"`），
  本层把它们切成至多 4 个状态（超出 `-E2BIG`）。名字是指向静态 `device_node` 属性的
  指针，不拷贝 —— 与 `compatible` 同寿命，不新增释放点。
- **真正写 IOMUX 的是板级**：`pinctrl_select_state()` 只把状态名交给板级钩子
  `int (*)(struct device *, const char *state)`（`arkrtos_ldrv_pinctrl_set_apply(fn)`
  注册，`fn=NULL` 注销）。内核核心一行寄存器偏移都不认识，换 SoC 只换板级 apply。
- **没注册板级钩子 → `-ENOTSUP`（不是 0）**：假装成功会让驱动以为引脚已经复用，实际
  还是复位默认功能 —— 这正是航空级不能容忍的静默失败。这里是**故意不装成"OK"**。
- **边界**：`of_node` 缺失或没有 `pinctrl-names` → `-ENOENT`；属性形状错（空名、缺末尾
  NUL）→ `-EINVAL`；查不到的状态 → `-ENODEV`；`state` 不属于该句柄 → `-EINVAL`。
- **devm 复用 `dev->res[]`**：`devm_pinctrl_get` 登记的元素卸载动作就是 `kfree(p)`，与
  regmap 同表；显式 `devm_pinctrl_put()` 必须把自己的登记**摘掉**，否则
  `devres_release_all` 会二次 `kfree`。
- **不做的**：pinctrl 驱动侧（`pinctrl_register`/`pinctrl_desc`/`pinctrl_map` 表）、
  `pinctrl_gpio_*`、`pinctrl_force_*`、把状态名解析成 pinmux group/function。

### 4.6 DMA：API 表面 + 派发，分配与 cache 维护交板级

（传输引擎的框架层见 §4.16；这里讲的是单地址映射与分配。）

```c
void *dma_alloc_coherent(struct device *dev, arkrtos_uptr_t size,
                         dma_addr_t *dma_handle, u32 gfp);
dma_addr_t dma_map_single(struct device *dev, void *cpu_addr,
                          arkrtos_uptr_t size, enum dma_data_direction dir);
void dma_sync_single_for_device(...);   /* CPU 写完交给设备读：clean */
void dma_sync_single_for_cpu(...);      /* 设备写完交给 CPU 读：invalidate */
int  dma_mapping_error(struct device *dev, dma_addr_t addr);
```

- **内核核心不做任何地址/缓存假设**：分配内存、换算总线地址、cache clean/
  invalidate 全部交给板级 `struct arkrtos_ldrv_dma_ops`（`arkrtos_ldrv_dma_set_ops()`
  装/卸）。这些强依赖体系结构（cache 开没开、是否恒等映射、行宽），内核核心
  不认识；换 SoC 只换板级 ops，一行内核代码不动。
- **没有板级 ops 就响亮失败**：`dma_alloc_coherent()` 返回 NULL 且
  `*dma_handle = DMA_MAPPING_ERROR`；`dma_map_single()` 返回 `DMA_MAPPING_ERROR`
  且 `dma_mapping_error()` 为真。驱动按 Linux 写法 `if (!buf) return -ENOMEM;`
  就能退出。**为什么不像 Linux 那样默认恒等映射 + 空 flush**：本层拿不到「这块
  内存可不可缓存」的事实，猜错就是静默数据损坏（设备读到脏行、CPU 读到旧值），
  航空级系统不能容忍。
- **参数与方向校验**：`size == 0`、`cpu_addr == NULL`、`dev == NULL`、方向为
  `DMA_NONE` 或非法值，一律映射失败；已映射的 `unmap`/`sync` 只在方向合法且
  地址不是哨兵时才派发（无效映射没有东西可解、也不该去刷缓存）。
- **`dmam_alloc_coherent` 走设备自己的 DMA 登记表**（`ARK_LDRV_DEVRES_DMA_MAX`
  2 项，卸载动作是 `dma_free_coherent`）：表满时把刚分配的块退回板级并返回
  NULL（不泄漏）；显式 `dmam_free_coherent()` 摘掉自己的登记，防二次释放。
- **`dma_set_mask`/`dma_set_coherent_mask`/`dma_set_mask_and_coherent`**：
  掩码**记到设备上**（`dma_mask` 指针 + `coherent_dma_mask`），设备没挂
  `dma_mask` 指针时设置回 `-EIO`（Linux 同口径：这不是参数错，是"设备没有可
  协商的地址宽"），掩码 0 → `-EINVAL`。`dma_get_required_mask()` 读记下的
  值、且不低于 32 位（详见 §4.12）。
- **不做的**：IOMMU。`sg_page`/`sg_set_page`/`sg_phys` 也不做 ——
  本层没有 `struct page`（多段映射见 §4.9，定长池见 §4.10，掩码与 devm 池
  见 §4.12）。

### 4.7 gpiod 补充三件：数组、硬件消抖、gpio-hog

```c
struct gpio_descs {                 /* desc[] 柔性数组，一次 kmalloc */
    unsigned int      ndescs;
    struct gpio_desc *desc[];
};
struct gpio_descs *gpiod_get_array(struct device *dev, const char *con_id,
                                   enum gpiod_flags flags);
void gpiod_put_array(struct gpio_descs *descs);
struct gpio_descs *devm_gpiod_get_array(...);   /* 第五张 devres 表 */
void devm_gpiod_put_array(struct device *dev, struct gpio_descs *descs);

int gpiod_set_debounce(struct gpio_desc *desc, unsigned int usec);
```

- **数组是"全有或全无"**：`gpiod_get_array()` 先 `gpiod_count()` 拿到格数，
  一次 `kmalloc(sizeof + ndescs * sizeof(ptr))`，再逐个 `gpiod_get_index()`；
  任何一个失败就把**已取到的全部退回**（后取先放）再返回该错误 —— 不许把
  "半个数组"交给驱动（半组片选比一组都没有更难查）。
- **`devm_gpiod_get_array` 用第五张表**（`struct device` 的
  `res_gpiod_arr[2]`，卸载动作 `gpiod_put_array`）：与前四张表同理单独一张，
  释放动作不同就不混表；`devm_gpiod_put_array` 摘自己的登记再放描述符。
- **消抖进板级**：`gpiod_set_debounce()` 只做 `desc` 有效性与派发，真正写寄存器的是
  板级钩子
  ```c
  typedef int32 (*arkrtos_ldrv_gpio_debounce_fn)(uint32 gpio, uint32 usec);
  void arkrtos_ldrv_gpio_debounce_set_apply(arkrtos_ldrv_gpio_debounce_fn fn);
  ```
  没有钩子 → `-ENOTSUP`；`desc` 无效 → `-EBADF`；`usec == 0` 是**关闭**（Linux 同口径）。
  **为什么不用软件延时假装消抖**：那会在中断上下文里睡，且窗口内的边沿被吃掉，
  静默丢事件是最坏的一种"成功"。
- **`gpio-hog` 用属性表达**（静态设备树没有子节点遍历，见 `<linux/of.h>`）：
  控制器节点上 `gpio-hog`（布尔，存在即启用）+ `gpios`（N 组
  `<控制器内偏移, 标志>`，标志 bit0 = ACTIVE_LOW）+ `input` / `output-low` /
  `output-high` **恰有其一**（缺了或给了两个都 `-EINVAL`，不猜默认方向）。
  `gpiochip_add_data()` 登记成功后调用；`gpio_request()` 标号是 `"gpio-hog"`；
  任何一条失败（越界 / 申请失败 / 设向失败）都**先把已申请的线全退掉，再让调用方
  把整个 chip 注册回卷** —— 半 hog 的控制器比没有更糟。为什么归内核做：hog 的意义
  就是"驱动完全无感"（复位脚、闪存 WP 脚上电就得定死），换板子只改设备树。
- **开工顺序**：`arkrtos_ldrv_devres_release_all()` 现在先放数组、再放单描述符、
  再摘中断、最后 `kfree` —— 数组里的描述符与单描述符共用槽表，先放谁都不会踩对方，
  但两者都必须在堆释放之前。

### 4.8 共享线与线程化下半部：扇出在 shim、线程由板级

```c
int request_threaded_irq(unsigned int irq, irq_handler_t handler,
                         irq_handler_t thread_fn, unsigned long flags,
                         const char *name, void *dev_id);
int devm_request_threaded_irq(struct device *dev, unsigned int irq,
                              irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long flags, const char *name, void *dev_id);

/* 板级：任务上下文里跑下半部；wake 钩子在 IRQ 上下文里被调（只许唤醒任务） */
uint32 arkrtos_ldrv_irq_thread_run(void);
void   arkrtos_ldrv_irq_thread_wake_set(arkrtos_ldrv_irq_wake_fn fn);
int32  arkrtos_ldrv_irq_thread_stats(arkrtos_ldrv_irq_thread_stats_t *out);
```

- **共享线：内核账本仍然"一线一处理器"，扇出在这一层**。第一张 action 挂上去时
  给账本装一个适配器（`arg` 是这条线的账），适配器按登记顺序把**所有** action
  调一遍，谁返回 `IRQ_HANDLED`/`IRQ_WAKE_THREAD` 算谁认领，全都 `IRQ_NONE` 才记
  unclaimed（Linux 共享线的 spurious 同口径）。这样做的理由是**分层**：Linux 的
  action chain 本来就在 generic irq 层，本 shim 正是那一层的替身；内核核心保持
  "一线一处理器"，原生 RTOS 用户与其它 port 不为共享改造。
- **最后一条 action 走了才摘线**：`free_irq` 只清自己那条凭据；线表 `users` 归零
  才对账本 `arkrtos_irq_detach()` —— 提前摘线就是"共享的另一家静默失联"。
- **线程化：本层不创建线程**。硬处理器返回 `IRQ_WAKE_THREAD`（或 `handler == NULL`
  的默认硬处理器）时，把这条 action 排进定长队（**同一个 action 只排一份**，
  同 Linux `IRQS_PENDING` 合并），然后返回"已认领"。真正的 `thread_fn` 由板级在
  任务上下文调 `arkrtos_ldrv_irq_thread_run()` 跑 —— 线程的创建、优先级、栈
  都是板级/应用的决定（内核替你猜就是错）。
- **`IRQF_ONESHOT` 的屏蔽由本层做**：入队时 `arkrtos_irq_disable()` 关一层
  （账本嵌套计数），下半部跑完再 `enable_irq()` 开一层。电平型中断不关，会在
  异常出口立刻重入，下半部永远排不上；用户自己 `disable_irq()` 的层数不受影响。
- **释放要收干净**：`free_irq` 把该 action 还没跑的下半部从队列里摘掉 —— 槽位会
  被下个申请复用，留着旧指针就会跑到"别的新驱动"的下半部（串设备）。释放发生在
  下半部自己身上也安全（泵已经取走句柄，跑完只是不再碰线）。
- **失败要响**：`wake_no_thread`（处理器返回 `WAKE_THREAD` 却没有下半部）、
  `drops`（队满，队深 = 表深，正常不可达）都在 `arkrtos_ldrv_irq_thread_stats()`
  里可见；不静默丢、不假装处理。


### 4.9 scatterlist：多段映射（表结构 + 逐段派发 + 整表回卷）

```c
struct scatterlist {
    void      *buf;         /* 段起始 CPU 虚拟地址 */
    u32        offset;      /* 段内偏移 */
    u32        length;
    dma_addr_t dma_address;
    u32        dma_length;  /* 0 = 未映射 */
    u32        flags;       /* bit0 = SG_FLAG_LAST（对应 Linux 的 SG_END） */
};
int  dma_map_sg(struct device *dev, struct scatterlist *sg, int nents,
                enum dma_data_direction dir);
void dma_unmap_sg(...);                          /* 解掉表里所有已映射段 */
void dma_sync_sg_for_cpu/_for_device(...);       /* 只碰已映射段 */
```

- **表结构不抄 Linux 的 `page_link`**：本层没有 `struct page`，用 `buf + offset`
  直接持 CPU 虚拟地址，Linux 的 `SG_END` 魔数落成显式 `flags` 位。**故意不提供
  `sg_page`/`sg_set_page`/`sg_phys`**：驱动写了它们编译期就报错（响亮的失败），
  比编译通过、运行时把一个虚拟地址当物理地址用（静默损坏）好得多。
- **建表必须走 `sg_init_table()`**：它清零并把末项打 `SG_FLAG_LAST`，
  `sg_nents`/`sg_next`/`for_each_sg` 都靠这个标记收尾。手工填的表不打标记就会
  走飞 —— 本层不做魔数探测去猜"这张表是谁填的"。
- **逐段派发，不合并**：`dma_map_sg()` 对每个非空段调板级 `map_single()`，
  返回**传入的 nents**（Linux 允许合并相邻段并返回更小的值；这里不做，因为
  "返回值与表项不一致"只在边界条件下咬人，航空级不赌）。
- **零长段跳过**：`length == 0` 的段既不派发也不写 `dma_address`，`dma_length`
  留 0 —— `sync`/`unmap` 只碰 `dma_length != 0` 的段。
- **坏段整表回卷**：任一段 `buf` 为空 / `length` 为 0 但要求映射 / `offset+length`
  溢出 / 板级 `map_single` 映射失败，就把**已经映射的段全部解掉**并清字段、
  返回 0。设备拿到半张表就是静默数据损坏，与 Linux 同口径。
- **没有板级 ops 就返回 0**（表不变、不派发）：和单缓冲一样，本层不认识地址与
  cache，猜不得。

### 4.10 dma_pool：定长块的池

```c
struct dma_pool;
struct dma_pool *dma_pool_create(const char *name, struct device *dev,
                                 arkrtos_uptr_t size, arkrtos_uptr_t align,
                                 arkrtos_uptr_t boundary);
void  *dma_pool_alloc(struct dma_pool *pool, u32 gfp, dma_addr_t *handle);
void   dma_pool_free(struct dma_pool *pool, void *vaddr, dma_addr_t dma);
int    dma_pool_destroy(struct dma_pool *pool);   /* Linux 是 void */
```

- **池不自己管内存**：块仍然由板级 `alloc_coherent` 一次一块要来，池只做
  「对齐/边界挑偏移 + 空闲表复用 + 销毁时整体退回」。所以换 SoC 还是只换板级
  ops，一条接口都不新增，池自己不认识地址与 cache。
- **create 不预分配、必然成功**（只要参数合法）：第一块到第一次 `alloc` 才向板级
  要。所以 create 失败只有「参数错」和「池表满（8 个）」两种，驱动不必区分
  "内存不够"。
- **对齐与边界在这里算死**：向板级多要 `align - 1 + boundary - 1` 字节，在块内挑
  一个「既对齐、又不跨 boundary 窗口」的偏移；挑不出来把这块原样退回板级并返回
  NULL —— 绝不交出一个违反约束的地址。`align` 必须是 2 的幂（0 当 1），
  `boundary` 必须是 2 的幂且不小于块长（否则当场拒绝）。
- **复用不打扰板级**：`free` 只把块挂回空闲表，下一次 `alloc` 直接复用，`total`
  不涨 —— 这就是池存在的理由；池表/块表各有上限（8 池 × 32 块），满了响亮失败，
  不让池无限膨胀。
- **`destroy` 返回 int（与 Linux 有意偏差）**：还有活跃块时回 `-EBUSY` 且一块都
  不释放 —— 设备手里可能还攥着这些地址，悄悄收回去等于给它一个悬空句柄。驱动
  忽略返回值也照样编过，但正确驱动会看。
- **没有板级 ops 或板级分配失败**：`alloc` 返回 NULL、`handle = DMA_MAPPING_ERROR`，
  `total/live` 不涨；参数里 `vaddr`/`dma` 不匹配本池的块、重复释放都不动状态。

### 4.11 clk：句柄与深度在本层，速率与门控交板级

```c
struct clk;                                      /* 不透明 */
struct clk *clk_get(struct device *dev, const char *id);
struct clk *devm_clk_get(struct device *dev, const char *id);
struct clk *devm_clk_get_optional(struct device *dev, const char *id);
void clk_put(struct clk *clk);
int  clk_prepare/clk_enable/clk_prepare_enable(struct clk *clk);
void clk_unprepare/clk_disable/clk_disable_unprepare(struct clk *clk);
int  clk_is_enabled(struct clk *clk);
u32  clk_get_rate(struct clk *clk);
int  clk_set_rate(struct clk *clk, u32 hz);
int32 clk_round_rate(struct clk *clk, u32 hz);   /* 负值 = -errno */
const char *clk_get_name(const struct clk *clk);
```

两条占用关系容易混，这里写清楚：

- **本层管的**：句柄（`(dev,id)` 唯一、同址复用加引用）、`prepare`/`enable`
  两级深度（Linux 里 `clk_prepare` 与 `clk_enable` 是两套计数）、`devm` 登记
  表（每次 `devm_clk_get` 占一行，卸载时逐行 `put`）、以及一本账
  （`get/put/prepared/prepares/unprepares/enables/disables/unbalanced/set_rates/
  round_rates`）。
- **板级管的**（`arkrtos_ldrv_clk_ops`）：`get_rate`/`set_rate`/`round_rate`
  —— 频率与门控强依赖 SoC 的 CCM/CRG，本层不认识也不编。

由此定了四条语义：

1. **无板级 ops 时频率是「不知道」= 0**，不是编一个数：拿错频率算波特率/像素
   时钟属静默错数据，比响亮失败危险得多；`set_rate`/`round_rate` 无 ops 时
   `-ENOTSUP`。`clk_get` 照样发句柄（驱动可以只做 `prepare_enable` 而从不问
   频率）。
2. **不平衡只记账、不改状态**：`clk_disable`/`clk_unprepare` 是 `void`、无回错
   通道，多关一次不会被上层看见——正是最容易掩盖驱动 bug 的地方，所以把
   每一次「已经 0 了还关」记进 `unbalanced` 让门禁可判。
3. **`devm_clk_get` 每次登记一行，不去重**：保证 get 与 put 次数必然配对、引用
   最终归零；表满（2 行）时先 `clk_put` 把刚拿的句柄放回去再回 `-ENOMEM`。
4. **`clk_round_rate` 返 `int32` 负 errno（与 Linux 有意偏差）**：Linux 是
   `unsigned long` 里塞负值，本层给一条干净的回错通道；头注释已写明。

句柄池 4 个、名字 16 字节上限（超长 `-ENAMETOOLONG`），换 SoC 只换板级 ops。

### 4.12 DMA 掩码协商与 dmam 池的收尾

```c
int dma_set_mask(struct device *dev, u64 mask);
int dma_set_coherent_mask(struct device *dev, u64 mask);
int dma_set_mask_and_coherent(struct device *dev, u64 mask);
u64 dma_get_required_mask(struct device *dev);
arkrtos_uptr_t dma_max_mapping_size(struct device *dev);
unsigned int   dma_get_max_seg_size(struct device *dev);

struct dma_pool *dmam_pool_create(const char *name, struct device *dev,
                                  arkrtos_uptr_t size, arkrtos_uptr_t align,
                                  arkrtos_uptr_t boundary);
void dmam_pool_destroy(struct dma_pool *pool);
```

掩码这一族驱动主要用它**决定分段/分频**，所以"接受并扔掉"是错的：驱动读回来
必须是自己设过的值。

- **掩码真的记在设备上**：`dma_set_mask()` 写 `*dev->dma_mask`（平台设备登记
  时指向 `dma_mask_store`，与 Linux 的 plat 设备预置同口径），
  `dma_set_coherent_mask()` 写 `coherent_dma_mask`；
  `dma_set_mask_and_coherent()` 两个一起设，第一个失败就一个都不动。
- **没有 `dma_mask` 指针回 `-EIO`（不是 `-EINVAL`）**：Linux 的语义是"这个设备
  没有可协商的地址宽"，与"参数写错"是两件事 —— 读数上必须能分开。
- **`dma_get_required_mask()` 不低于 32 位**：先看一致性掩码、再退回设备掩码，
  两者都没设回 0（= 未知）；有值但不含 32 位时按 32 位返回 —— Linux 同语义
  （分配器最少按 32 位对齐返回），这里不"优化"成设备的实际窄掩码。
- **`dma_max_mapping_size()` 回全 1、`dma_get_max_seg_size()` 回 64 KiB**：
  本层不了解 IOMMU 与设备窗口，给 Linux 在没有受限总线/`dma_parms` 时的默认
  值，而不是编一个 SoC 相关的数。
- **`dmam_pool_create()` 只是"登记 + 转调"**：进设备的池表（2 项），参数错/表满
  原样回 NULL。
- **devm 池的销毁是"给设备收尾"**：普通 `dma_pool_destroy()` 有活跃块回
  `-EBUSY` 一块不放（见 §4.10），但设备都要销毁了、没人再认得这些块，按
  `-EBUSY` 留着就是板级一致性内存与块表项的永久泄漏。所以 devm 版
  （显式 `dmam_pool_destroy()` 与卸载释放两条路径）**强制收回**，并把"强收了几
  块"记进 `arkrtos_ldrv_dma_pool_forced()` —— 驱动卸载路径漏放块时，这个读数
  会说话，而不是静默泄漏。

### 4.13 sysfs：属性表的语义，不做文件系统

```c
int  sysfs_create_file (struct device *dev, const struct attribute *attr);
int  sysfs_create_group(struct device *dev, const struct attribute_group *grp);
int  devm_device_add_group(struct device *dev, const struct attribute_group *grp);
void sysfs_remove_group(struct device *dev, const struct attribute_group *grp);
int  sysfs_emit   (char *buf, const char *fmt, ...);
int  sysfs_emit_at(char *buf, int at, const char *fmt, ...);
bool sysfs_streq  (const char *s1, const char *s2);
```

驱动的 `DEVICE_ATTR_RW()` 是**自描述接口**：静态表里写着"哪个值叫什么、谁能读、
谁能写"，show/store 是回调。本层没有 VFS，所以只做这张表的**语义**：

- **登记表挂在 `struct device` 上**（8 格，名字上限 31 字节）。同名 `-EEXIST`、
  表满 `-ENOSPC`、空指针 `-EINVAL`、名字装不下 `-ENAMETOOLONG` —— **不截断**：
  截断会让两个属性撞名，比报错危险得多。
- **分组名带前缀**（`name.attr`），`sysfs_create_group()` 建到一半失败会把本组
  **已经建好的**全部摘掉再回错（Linux 的 `internal_create_group()` 同口径，
  否则 probe 失败会留下半个接口）；`remove_group()` 只摘自己那几条。
- **按名派发就是本层的 `cat` / `echo`**：`arkrtos_ldrv_sysfs_read/write()`。
  `show` 拿到的是一页 4 KiB（Linux 的 `PAGESIZE`），返回值是内容长度；
  写只读属性、读只写属性按 `attr.mode` 判 `-EACCES`（Linux 是 VFS 在 open 时判，
  本层没有 open，所以在派发口判）；名字不存在 `-ENOENT`；`show`/`store` 缺失
  `-EIO`（Linux 的 `dev_attr_show/store` 同口径）；调用者缓冲比内容短时**可见地
  截断**（返回值变小），不越界。
- **`sysfs_emit()` 复用同一份格式化器**（`ldrv_putc` 加了一个"输出汇"），不另写
  一份 snprintf —— 两份格式化器必然分叉，而"驱动源码原样编进来"验证的正是这份子集。
  写入超过一页按 Linux 截断（最多 4095 字节 + NUL），`sysfs_emit_at()` 偏移越界回 0。
- **`sysfs_streq()` 容忍一个行尾 `\n`**（`echo 1 > ...` 会带换行），两个换行不等。
- **devm 组在设备卸载时回卷**，且 `release_all()` 里排在最前（sysfs → gpiod 数组 →
  gpiod → clk → 池 → 中断 → dma → res[]）：设备要走了还留着用户态入口，回调会
  打到已卸载驱动的数据上。**没经 devm 登记、也没显式摘的属性**在卸载时被强摘，
  并累加 `arkrtos_ldrv_sysfs_leftover()` —— 驱动漏摘的证据，不是静默泄漏。

### 4.14 属性表的大小与 `ssize_t`

`size_t` / `ssize_t` 由 shim 提供，但按 libc 的守卫宏（`_SIZE_T_DEFINED` /
`_SSIZE_T_` / `_SSIZE_T_DEFINED`）让位：宿主门禁链接 MinGW libc（i686，二者分别是
`unsigned int` / `int`），目标上不链接 libc。宽度用 `__SIZE_TYPE__` /
`__PTRDIFF_TYPE__` 取编译器口径，两处一致，语义不丢 —— 这也是宿主用例能在同一份
源码上跑的原因。

### 4.15 debugfs：调试值表，不做 file_operations

```c
struct dentry *debugfs_create_dir  (const char *name, struct dentry *parent);
struct dentry *debugfs_create_u8 / u16 / u32 / u64(name, mode, parent, value);
struct dentry *debugfs_create_x8 / x16 / x32 / x64(name, mode, parent, value);
struct dentry *debugfs_create_bool (name, mode, parent, bool *value);
void debugfs_remove           (struct dentry *dentry);
void debugfs_remove_recursive (struct dentry *dentry);
```

`debugfs_create_u32("count", 0644, dir, &drv->count)` 这一族把「名字 + 位宽 + 读写
格式」压在**一次调用**里，驱动不写回调 —— 所以本层能做一个忠实的小实现：值指针
存进表，读写按位宽格式化。与 sysfs 的分工：sysfs 的属性是驱动静态定义、带
show/store 回调；debugfs 的值对象是本层代管的指针，没有回调。两者都不做文件系统，
派发入口都是"按名 cat/echo"。

- **表挂在全局**（24 格，名字上限 47 字节，拼成 `父/名` 完整路径）：名字装不下是
  `-ENAMETOOLONG`（不截断，截断会让两个调试项撞名）；同名 `-EEXIST`；表满
  `-ENOSPC`；父句柄必须是本表里的目录（外来指针记账但绝不解引用，父是值文件
  `-ENOTDIR`）；空名/空值指针 `-EINVAL`。
- **读格式按位宽**：u8/u16/u32/u64 十进制 `%u\n`/`%llu\n`，x8/x16/x32/x64 补零
  十六进制（`%02x` / `%04x` / `%08x` / `%016llx`），bool `Y\n` / `N\n`。u64 走
  格式化器新加的 `%ll` 分支（32 位目标上 64 位统计量是常态）。
- **写**解析十进制或 `0x` 十六进制、容忍一个行尾换行；按位宽查溢出（u8 > 0xff
  等 → `-ERANGE`，原值不动），非法字符/负号 `-EINVAL`；bool 只认 `y/Y/1` 与
  `n/N/0`。
- **`arkrtos_ldrv_debugfs_read/write()` 是本层的 cat/echo**：按 `mode` 判 `-EACCES`、
  读/写目录 `-EISDIR`、名字不存在 `-ENOENT`；`debugfs_remove()` **递归**摘掉 `父`
  与所有 `父/...` 子项（Linux 同口径），`debugfs_remove_recursive()` 同义。
- **所有成功与失败都进账本** `arkrtos_ldrv_debugfs_stats()`（created/removed/dup/
  full/nametoolong/badparent/badparam/stray/noent/eisdir）—— 驱动写错的证据不会
  静默消失。
- **不做** `debugfs_create_file`（要 `file_operations`/`seq_file`）、`blob`、
  `regset32`、`str`、`devm_*`、`debugfs_lookup` —— 只做"最常用的一小撮"。

### 4.16 dmaengine：框架在内核层，引擎在板级

```c
struct dma_chan *dma_request_chan  (struct device *dev, const char *name);
struct dma_chan *dma_request_slave_channel (struct device *dev, const char *name);
void dma_release_channel (struct dma_chan *chan);
int  dmaengine_slave_config (struct dma_chan *chan, struct dma_slave_config *cfg);
struct dma_async_tx_descriptor *dmaengine_prep_slave_sg
        (struct dma_chan *chan, struct scatterlist *sgl, unsigned int sg_len,
         enum dma_transfer_direction dir, unsigned long flags);
struct dma_async_tx_descriptor *dmaengine_prep_dma_memcpy
        (struct dma_chan *chan, dma_addr_t dst, dma_addr_t src,
         size_t len, unsigned long flags);
dma_cookie_t dmaengine_submit (struct dma_async_tx_descriptor *tx);
void dma_async_issue_pending (struct dma_chan *chan);
enum dma_status dmaengine_tx_status (struct dma_chan *chan, dma_cookie_t cookie,
                                     struct dma_tx_state *state);
int  dmaengine_terminate_sync / _async / _all (struct dma_chan *chan);
void dmaengine_synchronize (struct dma_chan *chan);
```

**分工**：描述符表、cookie 发号、提交队列、完成回调、`terminate` 语义在
`kernelsrc/src/arkrtos_ldrv.c`；**寄存器怎么编、通道怎么映射、cache 怎么维护**
在板级 `struct arkrtos_ldrv_dmaengine_ops`（`arkrtos_ldrv_dmaengine_set_engine()`
装/卸）。换 SoC 只换板级 ops —— 与 dma-mapping、clk、pinctrl 一个路子。

- **通道独占**：`dma_request_chan()` 一次只有一个持有者，第二个请求（含名字相同）
  回 `ERR_PTR(-ENODEV)` 并记 `no_channel`；没有引擎时回 `ERR_PTR(-ENODEV)` 记
  `no_engine`。**不排队等待** —— RTOS 内核里不造看不见的等待队列。
- **cookie 每通道从 1 起**（0 保留为 `DMA_TRANS_NONE`），回绕跳过 0。
- **同通道串行**：上一笔没完成不会再调 `start()`；队列定长（每通道 4、全表 16），
  满了 `dmaengine_submit()` 回 0 并记 `queue_full` —— **响亮失败，不静默丢**。
- **描述符表满**：`prep_*` 回 NULL 且记 `desc_full`（与 `queue_full` 分开记账，
  否则"表用完"和"队列满"两种驱动 bug 分不清）。
- **`slave_sg` 不替调用方映射段**：本层不认识总线/IOMMU，猜错是静默数据损坏；
  段地址与方向来自 `dmaengine_slave_config()`，引擎自己记住（与 §4.6 同口径）。
- **`tx_status()`**：未提交过的号 > `last_used` 或已被 terminate 丢掉的号一律
  `DMA_ERROR` —— 报 `IN_PROGRESS` 会让调用方永久等待。**在途 `residue` 报请求
  长度**（框架不知道引擎进度，不编中间值）；完成后的 `residue` 由引擎回报，且
  描述符已回收时从**通道侧回放**（`last_residue`），不会读成 0。
- **`terminate_async` ≡ `terminate_sync`**：本层没有完成量/等待队列，`stop()`
  的契约就是同步的；`dmaengine_synchronize()` 是空操作（非法句柄照样记账）。
  `terminate` 除了停引擎、清队列，还**收回本通道已预好但从未提交的描述符** ——
  不给回的话 16 条预满就再也拿不到（本层没有"释放描述符"的驱动 API）。
- **回调只在 `DMA_PREP_INTERRUPT` 且 `tx->callback` 非空时跑**，且在描述符回收
  **之前**跑（回调里能读 `tx->cookie`）。`start()` 失败的描述符**不跑回调**
  （它从未交给设备），直接回收并记 `start_errors`。
- **重入闸**：同步引擎在 `start()` 里就调 `complete()`，`complete()` 又泵下一笔；
  `pumping`/`again` 两道闸把递归压成迭代，栈深与队列长度无关。
- **账本** `arkrtos_ldrv_dmaengine_stats()`：requests/releases/configs/config_unsup/
  prep_memcpy/prep_sg/submits/queue_full/desc_full/started/start_errors/completes/
  callbacks/terminations/terminated/stray_complete/bad_cookie/no_engine/no_channel/
  bad_param；**注销引擎（`channels == 0` 或 `ops == NULL`）会清空整本账**。
- **不做**：`dma_slave_caps`/`dma_get_slave_caps`、cyclic（`prep_dma_cyclic`）、
  `dmaengine_get/put`（全局通道池）、`dma_request_channel` 的过滤回调、
  `dmaengine_unmap` 池、`dma_set_residue`、按 `slave_id` 的 DT 解析。

### 4.17 i2c：适配器/客户端/驱动在内核层，寄存器时序在板级

```c
int  i2c_add_adapter / i2c_add_numbered_adapter (struct i2c_adapter *adap);
void i2c_del_adapter (struct i2c_adapter *adap);
struct i2c_adapter *i2c_get_adapter (int nr);       /* 不做引用计数，见下 */
int  i2c_register_driver (struct module *owner, struct i2c_driver *drv);
void i2c_del_driver (struct i2c_driver *drv);       /* #define i2c_add_driver */
struct i2c_client *i2c_new_device (struct i2c_adapter *adap,
                                   struct i2c_board_info *info);
void i2c_unregister_device (struct i2c_client *client);
int  i2c_transfer (struct i2c_adapter *adap, struct i2c_msg *msgs, int num);
int  i2c_master_send / i2c_master_recv (const struct i2c_client *client, ...);
s32  i2c_smbus_read_byte / _write_byte / _read_byte_data / _write_byte_data
     / _read_word_data / _write_word_data / _read_word_swapped / _write_word_swapped;
```

**分工**：适配器表、客户端表、驱动匹配与 probe/remove、传输派发、SMBus 助手在
`kernelsrc/src/arkrtos_ldrv.c`；**寄存器怎么编、时序怎么等、总线怎么收尾**在板级
`struct i2c_algorithm::master_xfer`（本档实现见 `board/imx6ull_100ask/drvi2c_imx.c`）。
换 SoC 只换板级那一个文件 —— 与 GPIO/DMA/clk/pinctrl 一个路子。

- **客户端来自静态池**（`ARK_LDRV_I2C_CLIENT_MAX`，默认 8）：一个 `i2c_client`
  内嵌 `struct device` 的 8 张 devres 记账表，约 620 字节，而本档 arena 只有 4 KiB
  ——从 arena 分配第 8 个就会 `-ENOMEM`。池是确定的，`i2c_unregister_device()`
  只把槽位标空，不 `kfree`。
- **`i2c_transfer()` 只有 `rc == num` 才算成功**：控制器返回 0 或"发了一半"一律
  归一成 `-EIO`（返回 0 会让调用方把"没发出去"当成功，Linux 的约定也是 num）。
- **重入是 `-EBUSY`**：控制器状态机只有一份，本层不做 `i2c_lock_bus()`，也不做
  总线恢复（SDA 被拉死怎么办留到上板档）。
- **SMBus 一律用 `master_xfer` 拼消息**：控制器不必实现 `smbus_xfer`，ABI 等价，
  代价是多一条消息。`read_word_swapped`/`write_word_swapped` 只做字节序交换，
  所以账本里只算一跳。
- **匹配顺序与 Linux 相同**：`of_match_table` → `id_table` → 驱动名。驱动晚于
  客户端注册时，`i2c_register_driver()` 会认领已有客户端并当场 probe。
- **删除适配器前必须先摘客户端**：还有客户端挂着就拒绝（`-EBUSY` + 日志），
  否则客户端会指向已释放的适配器 —— 这类悬垂在本层不靠"调用方小心"。
- **`i2c_get_adapter()` 不做引用计数**：本层没有 `i2c_put_adapter()`，适配器
  生命周期归板级（板级不会再注销它）。写进头文件注释，不假装有。
- **账本** `arkrtos_ldrv_i2c_stats()`：adapters/clients/drivers/transfers/msgs/
  xfer_errors/bad_msg/no_adapter/busy/addr_conflict/probes/probe_failures/smbus。
- **不做**：`i2c_smbus_xfer` 全协议族（只做 read/write byte/word 与 swapped）、
  10 位地址（`I2C_M_TEN` 直接 `-EOPNOTSUPP`）、`i2c_transfer_atomic`、mux/
  dummy/ancillary 驱动、`i2c_register_board_info` 的段表、`i2c_client` 的
  `platform_data`/设备树实例化（客户端由板级或调用方显式 `i2c_new_device()`
  建，本档的 tmp105 就是调用方建的）。

### 4.18 IOMMU：域/设备绑定/映射账本在内核层，页表与 TLB 在板级

```c
struct iommu_domain *iommu_domain_alloc (int type);   /* Linux 是 (struct bus_type *) */
void iommu_domain_free (struct iommu_domain *domain);
int  iommu_map (struct iommu_domain *domain, unsigned long iova,
                phys_addr_t paddr, unsigned long size, int prot);
unsigned long iommu_unmap (struct iommu_domain *domain, unsigned long iova,
                           unsigned long size);
phys_addr_t iommu_iova_to_phys (struct iommu_domain *domain, unsigned long iova);
int  iommu_attach_device (struct iommu_domain *domain, struct device *dev);
void iommu_detach_device (struct iommu_domain *domain, struct device *dev);
struct iommu_domain *iommu_get_domain_for_dev (struct device *dev);
int  iommu_set_fault_handler (struct iommu_domain *domain, handler, void *token);
```

**分工**：域池（2 个）、设备-域绑定（4 格）、映射条目账本（每域 8 条）、参数/
对齐/窗口/重叠/权限校验、整条撤销、缺页派发在 `kernelsrc/src/arkrtos_ldrv.c`；
**页表怎么写、TLB 怎么失效、权限寄存器怎么设**在板级
`struct arkrtos_ldrv_iommu_ops`。i.MX6UL 没有 IOMMU，所以本档的板级 ops 是
"影子页表 + 记账"的演示实现 —— 它证明框架决定，不证明任何硬件地址转换；
接真 IOMMU 只换这一个文件。

- **没有 ops 就没有域**：`iommu_domain_alloc()` 回 NULL、`iommu_map()` 回
  `-ENODEV`。理由和 DMA 映射一致 —— 本层拿不到"设备看到的是哪个地址空间"的
  事实，给"恒等映射"默认实现就是假装有隔离。
- **粒度固定 4 KiB**（Linux 有 `pgsize_bitmap` 按域协商）：`iova`/`paddr`/`size`
  必须是 4096 的倍数，否则 `-EINVAL`。更细的粒度要在板级 domain ops 里做。
- **只认整条撤销**：撤销范围必须精确命中一条已映射条目，否则返回 0 并记
  `unmap_misses`。半撤要求先拆页表再重拼，撤多是"少映射"、撤少是"多映射"，
  两种都是静默错数据 —— 宁可让调用方把映射切成自己要撤的形状。
- **板级 unmap 少撤不跟着改账本**：返回 `!= size` 时按失败记 `unmap_misses` 并
  **保留**条目。跟着改就是替板级擦屁股，下次真释放内存时会有人拿到还被映射的页。
- **一个设备只能挂一个域**：再挂 `-EBUSY`（Linux 的语义也是先 detach）；
  `iommu_domain_free()` 会把绑在它上面的设备一并摘掉（不留悬垂指针）。
- **缺页不解绑设备**：`arkrtos_ldrv_iommu_report_fault()` 只派发到
  `iommu_set_fault_handler()` 装的处理函数；处理函数返回非 0 记 `faults_unhandled`。
  Linux 默认处理是"解绑"，但解绑之后所有传输都失败，这个决定交调用方。
- **`iova_to_phys` 以账本为准并交叉核对**：装了板级 `iova_to_phys` 时对一次页表
  读回，不一致记 `phys_mismatch`（页表被改坏或漏 flush 的证据）。
- **账本** `arkrtos_ldrv_iommu_stats()`：domains/mappings/attached/mapped_bytes/
  maps/map_failures/unmaps/unmap_misses/bad_param/overlap/no_ops/attach_busy/
  faults/faults_handled/faults_unhandled/tlb_syncs/phys_mismatch。
- **不做**：`iommu_map_sg` / `iommu_map_pages` 批量映射、`iommu_group` 与默认域、
  DMA-IOMMU 的 IOVA 分配器（地址由调用方挑）、嵌套域（`iommu_enable_nesting`）、
  SVA/PASID。

### 4.19 ldrvfs：`/sys` 这层 VFS 由 shim 自己的登记表供给

前面 4.13/4.14 做的是 sysfs 属性表与 debugfs 值表的**语义**（登记、派发、格式化），
这一节做的是它们的**视图**：怎么从 `/sys` 走进去、怎么列出名字、怎么读写。

```c
/* 对外只有 VFS 层，没有新的门面 API：一个 fsdrv 挂到 "/sys" */
extern const ark_vfs_fsdrv_t ark_vfs_arkrtos_ldrvfs;   /* 名字 "ldrvfs" */
```

挂载由 `ark_vfs_port_init()` 完成（`ARKRTOS_USE_LDRVFS=1` 时）：

```c
ark_vfs_mount("ldrvfs", "/sys", &ark_vfs_arkrtos_ldrvfs, NULL, 0u, NULL);
```

**路径语法**（回调收到的路径已规范化、相对挂载点、无前导 `/`）：

| 路径 | 内容 |
| --- | --- |
| `""` | `devices` + `kernel` 两项 |
| `devices` | 已登记设备名（平台设备 + 挂过属性的所有者） |
| `devices/<dev>` | 该设备的属性名 |
| `devices/<dev>/<attr>` | 属性文件：读走 `show`、写走 `store` |
| `kernel` | `debug` |
| `kernel/debug` | debugfs 顶层名（含合成子目录） |
| `kernel/debug/<key>` | 值文件（`key` 可带 `/`，目录靠前缀合成） |

- **现读现生成，不缓存**：`read` 每次都调 `show` 重新渲染到共享页，`stat` 报
  `ARK_SYSFS_PAGE_SIZE`（sysfs）或 0（debugfs）—— **不在 `stat` 里跑 `show`**。
  Linux 的 kernfs 也是这个口径：`ls -l` 不能触发一次硬件读。
- **不编名字**：列表里的每一项都来自登记表；`resolve()` 查不到就是
  `ARK_E_NOENT`。`/sys/devices` 只列"真的有属性"的设备 —— 属性被摘光的设备当场
  从 owner 表退出，所以 `i2c_unregister_device()` 之后 `/sys` 里不再有它。
- **同名设备取第一个**（按登记顺序）：本层不做唯一名，也不加序号后缀；要唯一
  名是设备模型该做的事。
- **只读属性写 `-EROFS`**：由 sysfs 的 mode 判权，不是这一层自己判。
- **目录不能当文件 `open`**：返回 `ARK_E_NOENT` 之前先判类型，避免"读目录读到
  垃圾"。`opendir` 只接受目录。
- **合成目录按前缀判**：`kernel/debug/a/b` 这种键没有单独的目录登记项，列
  `a/` 时靠"有子项"认定它是目录；重复子项去重一次。够用即可 —— 不一次列全树，
  也不建缓存。
- **不做的**：kobject/uevent、`/sys/class`、`/sys/bus`、符号链接与权限位、
  `poll`/`mmap`、写属性时的 `store` 分段缓冲（一次写入即一次 `store`）。

### 4.20 SPI：控制器/设备/驱动与消息泵在内核层，ECSPI 寄存器在板级

```c
int  spi_register_controller (struct spi_controller *ctlr);
int  spi_unregister_controller (struct spi_controller *ctlr);
struct spi_controller *spi_busnum_to_master (u16 bus_num);
int  spi_register_driver (struct spi_driver *drv);
void spi_unregister_driver (struct spi_driver *drv);
struct spi_device *spi_new_device (struct spi_controller *ctlr,
                                   const struct spi_board_info *info);
void spi_unregister_device (struct spi_device *spi);
int  spi_setup (struct spi_device *spi);
void spi_message_init (struct spi_message *msg);
int  spi_message_add_tail (struct spi_transfer *x, struct spi_message *msg);
int  spi_sync / spi_async (struct spi_device *spi, struct spi_message *msg);
int  spi_write / spi_read / spi_write_then_read (...);
static inline int spi_w8r8 / spi_w8r16 (struct spi_device *spi, u8 cmd);
```

**分工**：控制器表（2 个）、设备表（4 个）、驱动表（2 个）、驱动匹配与
probe/remove、消息泵（逐段派发、CS 收尾、`cs_change`、段间延时）、mode /
位宽 / 速率的硬校验在 `kernelsrc/src/arkrtos_ldrv.c` 第十五节；**寄存器怎么编、
FIFO 怎么排空、时钟怎么分频、CS 什么时候拉**在板级
`struct spi_controller::transfer_one()`（本档实现见
`board/imx6ull_100ask/drvspi_imx.c`，i.MX6UL ECSPI4）。换 SoC 只换这一个文件。

客户端是 `board/imx6ull_100ask/drvspiflash.c`（`spi-nor-lite`）：按 Linux
`drivers/mtd/spi-nor/core.c` 的读路径写法组织 —— `spi_driver` + `probe()` +
`spi_write_then_read()` + `DEVICE_ATTR_RO`，读 JEDEC ID 与状态寄存器。它证明的
是"SPI 客户端经总线框架真的和器件交换了字节"，不是"Ark 有 MTD"。

- **消息里的传输段用定长数组**（`ARK_LDRV_SPI_XFER_MAX`=8），Linux 用链表。
  `spi_message_add_tail()` 超了回 `-ENOSPC` —— **不静默丢段**。直接摸
  `msg->transfers` 链表节点的驱动移植不了，这是明说的边界。
- **不做静默钳位**：mode 位不在控制器 `mode_bits` 里、位宽不在
  `bits_per_word_mask` 里、速率超出 `min/max_speed_hz`，一律 `-EINVAL`。
  让一笔按 50 MHz 写的传输悄悄跑在 1 MHz 上是"看起来成功"，航空级系统不能要。
- **`transfer_one()` 返回 1 = "消息到此为止"，不是错误**（Linux 同义）：泵停止、
  `actual_length` 停在中途、`status` 保持 0。返回负 errno 才计 `errors`。
- **重入是 `-EBUSY`**：控制器状态机只有一份，本层不做 `spi_bus_lock()`。
- **`spi_async()` = `spi_sync()`**：本层没有工作队列与消息线程，`complete`
  回调不会被调用。拿异步当"发完通知"的驱动要改成同步。
- **`delay_usecs` 走 `arkrtos_port_delay_us()`**：本层没有 `usleep_range()`，
  也不为一条段间延时拉起调度器（Linux 的 `spi_transfer_delay_exec()` 在原子
  上下文里同样是忙等）。
- **客户端来自静态池**：`spi_device` 内嵌 `struct device` 与 devres 记账表，
  从 arena 分配会吃掉本档 4 KiB 的大半；池化 + 注销时不 `kfree`。
- **账本** `arkrtos_ldrv_spi_stats()`：controllers/devices/drivers/messages/
  transfers/tx_bytes/rx_bytes/errors/bad_arg/no_ctlr/busy/cs_conflict/
  setup_errors/probes/probe_failures。
- **控制器总线号由本层分配**（板级给 `bus_num`，重复即 `-EBUSY`），**不做自动
  分配**：定长表里自动分配会让读数随调用顺序变，门禁没法逐行对账。

**六条 QEMU 仿真边界**（全部实测，不是推测；真机上不存在）：

1. **ECSPI 的 EN=0 会丢弃 TXDATA 写**（`qemu/hw/ssi/imx_spi.c`）：所以板级
   `setup()` 必须**先**写 CONREG 置 EN，再发第一个字节。旧顺序（先 TXDATA 后
   CONREG）的首字节会丢，表现为"JEDEC 读成全 0"。
2. **RX FIFO 每交换一个字节就 push 一个 32 位 word**：TX-only 段不读 RXDATA 会
   让 FIFO 领先一格，下一段读到的全是错位的字节。板级对**每个字节**都读一次
   RXDATA 排空。
3. **`m25p80` 的 JEDEC_READ(0x9F) 返回 6 字节**（3 字节 JEDEC + 3 字节 EID）：
   少读的字节会残留在命令流里，下一条命令会被当成数据吞掉。客户端按 Linux
   `SPI_NOR_MAX_ID_LEN` 读满 6 字节。
4. **`m25p80` 的 RDSR(0x05) 进入连续读循环，只能靠片选撤销退出**；而
   `fsl-imx6ul.c` 没有把 imx_spi 的 cs gpio 连到器件，CS 永远处于选中，
   `imx_spi` 也没有可撤销 CS 的寄存器 —— **RDSR 是"一次性"的：读完之后同器件
   的命令都会被当数据吞掉**。处置：`probe` 只读 RDID（幂等），`status` 属性现读
   且被安排在 demo 的最后一次总线操作。真机有真实 CS，不存在这条限制。
5. **`set_cs()` 只记账不发 MMIO**：`imx_spi` 没有 CS 寄存器，所以板级只累加
   `cs_asserts` 供读数交叉核对。
6. **只支持 8 位字**：模型把 burst 长度向上取整到 8 的倍数，非 8 位字的语义
   在真机上再验；本层用 `bits_per_word_mask = SPI_BPW_MASK(8)` 把 16 位请求
   当场拒掉，而不是让它跑成两个 8 位。

### 4.21 GPIO 中断：线性域 + `irq_chip` + 级联，一层都不省

```c
/* 控制器侧（谁被编程） */
int  irq_set_chip_and_handler (unsigned int virq, struct irq_chip *chip,
                               irq_flow_handler_t handle);
void irq_set_chip_data (unsigned int virq, void *data);
struct irq_data *irq_get_irq_data (unsigned int virq);
int  irq_set_irq_type (unsigned int virq, unsigned int type);   /* 0 / -ENXIO / 负 */
void generic_handle_irq (unsigned int virq);
void handle_level_irq / handle_edge_irq / handle_simple_irq (struct irq_desc *);

/* 域（hwirq ↔ virq 的翻译表） */
struct irq_domain *irq_domain_add_linear (struct device_node *, unsigned int size,
                                          const struct irq_domain_ops *, void *host);
int           irq_domain_remove (struct irq_domain *);
unsigned int  irq_create_mapping / irq_find_mapping (struct irq_domain *, irq_hw_number_t);

/* 级联（父线 → 子控制器） */
int  irq_set_chained_handler_and_data (unsigned int parent, irq_flow_handler_t, void *);
void chained_irq_enter / chained_irq_exit (struct irq_chip *, struct irq_desc *);

/* gpio 层的封装（与 Linux 同名同签名） */
int  gpiochip_irqchip_add (struct gpio_chip *, struct irq_chip *, unsigned int first_irq,
                           irq_flow_handler_t, unsigned int default_type);
int  gpiochip_set_chained_irqchip (struct gpio_chip *, struct irq_chip *,
                                   unsigned int parent_irq, irq_flow_handler_t);
void gpiochip_irqchip_remove (struct gpio_chip *);
void *gpiochip_get_data (struct gpio_chip *);
```

**为什么非要这一整层**：`request_irq()` 那一层（§4.2/§4.8）回答的是「谁想要这条线」，
它把处理器挂在**内核中断账本**（`arkrtos_irq.h`）的线号上。而一颗 GPIO 控制器有
32 条子线，驱动要的是「第 8 根引脚有事件时跑到我的处理器」—— 这中间缺三件东西：
**编号翻译**（hwirq 8 → 全局唯一的 virq）、**控制器编程**（屏蔽/应答/触发类型）、
**事件流语义**（先屏蔽还是先应答）。缺任何一件，驱动就只能自己拿引脚号当线号，
那正是上一版驱动的错法：`to_irq = 合并中断号 + 偏移`，bank0 的 66..97 与 bank1 的
67..98 直接重叠，非零号上两个 bank 抢同一个数（当时 QEMU 只读过编号，所以"看起来
对"）。这一节就是把这三件事补上，并让 5 路控制器真的能同时接中断。

**编号怎么来（域的算术）**：

- 内核账本的本体（GIC）占 `0..N-1`（A7 档 `N=160`），域从
  `ARKRTOS_IRQ_DOMAIN_BASE`（默认 **160**）往上**顺序切块**，每建一个域切走 `size` 条，
  `virq = base + hwirq`。
- 切块账**单调**：注销的域不把编号还回去。复用已注销域的 virq 会让「上一个驱动
  忘了 `free_irq()`」变成「新驱动的处理器被旧中断调用」—— 这类错误在日志里长得像
  随机串设备，不值得为省几个编号换。
- 5 路 GPIO × 32 线 = **160 条域线**，virq **160..319**；`zero`-based 的编号正好
  与 `ARKRTOS_IRQ_MAX=320` 对齐。读数：`to_irq=165 / to_irq_b1=197 /
  to_irq_end=319`（bank0 线 5、bank1 线 5、bank4 线 31）。
- **建域时就把 32 条映射全部建出来**（Linux 是懒创建）。本层没有「virq → desc」的
  懒分配路径，而 `gpio_to_irq()` 在任何时刻都必须查得到；32 × 5 的静态账比一条
  运行期失败路径便宜。desc 表 192 条 = 160 条域线 + 每路 2 条父线（低/高 16 线
  合并中断）× 5 = 170，向上取整（`ARK_LDRV_IRQ_DESC_MAX`，板级可 `-D` 覆盖；
  表满时 `irq_set_chip_and_handler()` 回 `-ENOMEM`，不静默丢线）。

**事件怎么走（一次真实分发）**：

```
GIC 收到 GPIO1 的合并中断（INTID 98）
  → port 的异常出口 arkrtos_irq_dispatch(98)
    → 账本找到处理器 = ldrv_irq_chained_adapter（父线 attach 时挂的）
      → desc[98].handle_irq = mxc_gpio_irq_handler（板级，drvgpio_mxc.c）
        → pending = ISR & IMR；逐位 __ffs
          → generic_handle_irq(irq_find_mapping(domain, 8)) = virq 168
            → desc[168].handle_irq = handle_level_irq
              → chip->irq_mask（IMR 清 bit8）→ chip->irq_ack（ISR 写 1 清）
              → 账本 dispatch(168) → 扇出 action chain（gpio-key 的处理器）
              → 出口：未被软件 disable 则 chip->irq_unmask（IMR 置 bit8）
```

三段各有各的账，门禁分开核对：`generic=2`（`generic_handle_irq` 被调 2 次）、
`chained=2`（父线处理器跑 2 次）、`count1/count2`（客户端处理器真的跑了 2 次）——
只核其中一个都可能被「直接把函数调一遍」蒙过去。

**分流语义（三个流处理器，别混用）**：

- `handle_level_irq`：**先屏蔽 → 应答 → 跑处理器 → 放开**。电平型不先屏蔽，
  处理器还没跑完线就再次断言（QEMU 的 ISR 只置不清，这一条在那里表现为"立刻
  重挂"，在真硅上同样成立）。
- `handle_edge_irq`：**先应答 → 跑处理器**。应答晚于处理，处理期间新到的边沿会
  被一起清掉。
- `handle_simple_irq`：只跑，不做次序假设（给那些自己保证不重入的控制器）。
- **出口守卫**：处理器里调 `disable_irq_nosync()` 的（电平型按键驱动都这么写，
  见 `board/imx6ull_100ask/drvgpiokey.c`）必须保持屏蔽。流处理器出口查
  `arkrtos_irq_is_masked()`，是「软件层 disable 位」而不是 `irq_data` 的硬件态 ——
  拿硬件态代替会把"处理器自己关的线"在出口又放开，电平还在 = 活锁。
- **两层 ack 不是重复**：流处理器 ack（Linux 语义，先清挂起再跑）+ 内核核心在
  `dispatch()` 返回前**再** ack 一次（核心对「没人认领」的线也必须应答，不能指望
  流处理器一定存在）。写 1 清零的寄存器重写一次无害。

**板上那一份（`board/imx6ull_100ask/drvgpio_mxc.c`）只做寄存器**：

- `irq_chip` = `mask/unmask/ack/set_type` 四个回调，全部按 `irq_data` 里的
  `hwirq` 算 ICR1/ICR2 的两位、`IMR`/`ISR` 的一位、`EDGE_SEL` 的覆盖位。
- `set_irq_type()` 的次序是硬的：**先写 ICR，再写 ISR 清旧挂起**。QEMU 的
  `imx_gpio_set_int_line()` 只置不清，先清后写 ICR 会把旧电平重新点亮；对电平型
  来说写 ISR 那一刻同时就是"按新配置武装"（低电平立即置位、高电平立即清掉）。
- `to_irq` 走域（`irq_find_mapping`），不是加法。
- 父线处理器 `mxc_gpio_irq_handler()` 与 Linux 的 `mxc_gpio_irq_handler` 同形状：
  `chained_irq_enter` → 读 `ISR & IMR` → 逐位 `generic_handle_irq` → `chained_irq_exit`。
  扫整 32 位，所以「低 16 线走 irq[0]、高 16 线走 irq[1]」的硬件差异在处理器里
  不需要体现。
- 客户端 `board/imx6ull_100ask/drvgpiokey.c`（`compatible = "ark,gpio-key"`）按
  Linux `gpio-keys` 的写法组织：`gpiod_get` → `gpiod_to_irq` → `request_irq`，
  处理器里 `disable_irq_nosync()` 并置 `need_rearm`，由演示重新武装。

**六条实测边界（QEMU `mcimx6ul-evk`）**：

1. **`imx_gpio_set_int_line()` 有 `if (!extract32(s->gdir, line, 1)) return;`**：
   模型只在 GDIR=1 时评估中断，而 GDIR=1 在真硅上是**输出**方向 —— 与真硅的
   「输入才上报」相反。所以演示的电平源用 `gpio_direction_output(gpio, 0)`
   （片上把自己拉低）：同时满足模型守卫与真硅的电气成立（ICR 只看电平）。驱动
   注释里写明真机应当 `direction_input`，这是被测对象收窄到"中断链"的边界，不是
   把驱动写反去迁就模型。
2. **ISR 只置不清**：`ack` 写 1 之后，电平仍成立时模型会立刻重新置位。收敛靠
   `handle_level_irq` 的「先屏蔽再应答」，不靠"多写几次 ISR"。
3. **GIC 的外部输入是扁平 INTID**：`imx6ul` 的 `98+2n` 已经含了 SPI 偏移 32
   （GPIO1_LOW_IRQ=66 → INTID 98）。别处若按「SPI 号再加 32」就整体错位 32。
4. **`GICD_ISENABLER`/`IGROUPR` 是每 32 条一个字**（真 bug，本轮修掉）：
   port 里原来只写 word 0，所以 INTID ≥ 32 的线（所有 GPIO 合并中断都在 98..108）
   从来没被真正使能过 —— 表现为"分发函数单独能被调用，整机永远不进来"。读数
   `gic_enab98=1` 就是这条修复的证据（读 `0x00A01000+0x100+12`）。
5. **`gic_pend98=0` 在处理器跑完之后**：电平线被应答且 IMR 关着，模型不再挂起。
   这条读数同时证明「子线真的走完了应答」和「父线没有留下挂起」。
6. **边沿型不可验**：模型的 `EDGE_SEL`/边沿位不产生事件（没有可编程的电平跳变
   源），所以本档只验电平链；边沿路径（`handle_edge_irq` + `EDGE_SEL`）只在
   宿主用例里验语义，真机再验。

**与 Linux 的差（都是明说的）**：域只有线性一种、`size ≤ 64`（位图一个字宽）、
`revmap` 只有一个方向；`irq_domain_remove()` 返回 `int`（Linux 是 `void`）——
注销失败必须看得见，静默失败会让新域复用旧 virq 时撞上旧 desc；级联父线若是裸线
（没有域、也没有 `irq_chip`），摘处理器时**把那条临时 desc 还回池子**（Linux 的
desc 表是常驻的，本层是 192 条定长池，反复加载/卸载控制器不回收会耗尽）；没有
`pinctrl` 的唤醒配置、没有 `IRQF_NO_AUTOEN`、没有 per-line 优先级。
唤醒源与亲和性另有单独一节（§4.23）：本层做的是**记账与拒绝**，硬件那一半
（GPC / pinmux / 唤醒位）属于板级。

### 4.22 第二块板子：STM32F427 GPIO + EXTI（形状完全不同的一份驱动）

`board/stm32f427/drvgpio_stm32.c` 存在的理由只有一个：**反驳"shim 其实是按 i.MX 的
形状写死的"**。在此之前"真驱动"只有 `gpio-mxc` 一份，任何"这套接口只适配那一种
控制器"的说法在仓库里都拿不出反例。STM32F4 的 GPIO/EXTI 与它差在每一层：

| 形状 | i.MX6UL `gpio-mxc` | STM32F427 `drvgpio_stm32` |
|---|---|---|
| 一片的线数 | 32 | 16 |
| 一片片子几个控制器 | 5 | 11（GPIOA..K）⇒ 176 条线 |
| 中断来源 | 每片 **2 条**合并线（低/高 16 线） | 16 条 EXTI 线**全片共享**，哪片的针接哪条线由 `SYSCFG_EXTICR` 四位字段选 |
| 父子关系 | 每片自己的子域 → 自己的父线 | **一个** 16 线子域 → **7 条** NVIC 向量（EXTI0..4 各一条、5..9 合并、10..15 合并） |
| 挂起位 | `ISR` 写 1 清 | `EXTI_PR` 写 1 清 |
| 触发类型 | `ICR1/ICR2` 两位编码 | `RTSR`/`FTSR` 两条寄存器各自一位 |
| 输出寄存器 | `DR` 直写 | `BSRR`（低 16 置位 / 高 16 复位） |

**为什么不是"照抄 gpio-mxc 改改寄存器"**：`gpiochip_irqchip_add()` 会把域大小定成
`chip->ngpio`，而 STM32 是 11 片 × 16 线 = 176 > 64（线性域上限），且 EXTI 线本就
全片共享 —— 给每片建一个域在语义上就是错的。所以这里的分工与 Linux
`pinctrl-stm32.c` + `irq-stm32-exti.c` 一致：

- **11 个纯 `gpio_chip`**（每 bank 一个，没有 `irqdomain`），负责方向/电平；
- **一个 16 线 `irq_domain_add_linear()`**，`gpio_to_irq()` 走 `chip->to_irq`：
  `offset >= 16` 回 `-EINVAL`；读 `EXTICR` 半字节与本 bank 编号不符回 `-ENXIO`
  （这条线的"硬件事实"不是这张片），相符才 `irq_find_mapping()`；
- **7 条父线各挂一个分组处理器**（`stm32_exti_group0..6`），只扫自己那段
  `PR & IMR & range`，逐位 `generic_handle_irq()`。

**两条刻意的语义选择**：

1. **`to_irq()` 不改寄存器**。带配置副作用的查询口会在 `gpiod_to_irq()` 这种
   "看一眼"的调用里踩坑；路由做成显式 `stm32_gpio_route_exti(bank, pin)`：抢别人
   已占的线回 `-EBUSY`，且**失败时不写任何寄存器**（不留半截配置）。软件归属表
   （`s_exti_owner[]`，`0xFF` = 未分配）与硬件 `EXTICR` 读数分开看：复位值 0 恒
   "像 GPIOA 占着"，只看寄存器分不清"真在用"与"从来没配过"。
2. **`irq_set_type()` 只收边沿**（`EDGE_RISING/FALLING/BOTH`），电平型回
   `-EINVAL`。本层的流处理器在建域时就定死成 `handle_edge_irq`（EXTI 的边沿语义），
   电平型要另一个流处理器 + 出口守卫，属于单独一档。`NONE` 回 0（等同"不关心类型"）。

**证据档（写清楚，免得"能编过"被读成"真板跑过"）**：

- **宿主全链**：`kernelsrc/tests/test_ldrv_stm32gpio_host.c`（87 条断言）把 11 个
  bank + EXTI + SYSCFG 三块窗口做成 RAM，跑真的 `probe()` → 11 次
  `gpiochip_add_data()` → `irq_domain_add_linear()` → `request_irq()` → 7 条父线
  级联 → `handle_edge_irq`。断言逐条钉住寄存器写入（`MODER`/`BSRR`/`IDR`/`IMR`/
  `RTSR`/`FTSR`/`PR`/`EXTICR`）、`gpio_to_irq` 的拒绝语义、路由冲突不落寄存器、
  分组掩码（`EXTI0` 的向量不服务 line 3、`EXTI9_5` 服务 line 5）、**应答先于
  处理器**（进入 ISR 时 `PR` 已写着这一位）、IMR 关掉的线不派发、卸载回卷。
- **Cortex-M4 编译档**：`arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -Wall -Wextra
  -Werror` 只编不链，证明这份代码不是 A7 专属。
- **没做**：本板（`board/stm32f427/`）**没有**开 `ARKRTOS_USE_LINUX_DRV`。那个开关
  硬性要求 `ARKRTOS_USE_IRQ=1`，而该 port 还没有中断控制器的 bring-up（NVIC 侧只有
  异常入口），强行打开只会造出"能编过但跑不了"的假绿灯。所以这份驱动的 `probe()`
  现在没有任何量产路径会调到它 —— 这是事实，不写成"已上板"。真板上板时要补：
  NVIC 向量表与 `arkrtos_irq_chip_register()`（`base=0`、64 线）、SYSCFG 时钟、
  以及边沿型的实测。

**它逼出来的三处框架修正（都是真缺陷，不是配置问题）**：

1. **`ARK_LDRV_DEVRES_MAX` 8 → 16**：一个 11 bank 的控制器要 13 次
   `devm_ioremap_resource()` + 1 次 `devm_kzalloc()`。旧值 8 让第 9 次 mapping 以
   `-ENOMEM` 失败，症状是"probe 在第 8 块窗口上莫名其妙地失败" —— 不是寄存器、不是
   设备树。点不是"STM32 要得多"，而是**定长表的默认值原本只按一块板子的形状定**。
2. **`ARKRTOS_LDRV_MAX_CHIP` 8 → 16**：旧值刚好够 i.MX 的 5 路；11 路的片子会以
   `-ENOSPC` 在第 9 片失败。两个宏都改成了 `#ifndef` 可覆盖，吃紧的板子按构建裁剪。
3. **注销真的要解绑**：`platform_device_unregister()` 原来只把设备摘出表，
   **从不调 `driver->remove()`** —— 这一条直到"板级卸载一个 11 片控制器"才暴露：
   设备没了而 11 个 `gpio_chip` + 一个 `irq_domain` 还挂在账本里，再没有任何路径能
   回收它们。现在按 Linux 的 `device_release_driver()` 顺序补上：**先
   `remove()`、再放 devres**（反过来就是 use-after-free：`stm32_gpio_unwind()` 要拿
   `ctl->banks[]` 去摘 chip）；`platform_driver_unregister()` 同样先解绑它接管的
   设备。宿主用例里"卸载后 `chips==0`、`irq_live==0`、父线被请去关线"三条断言
   就是这条的证据。

**门禁**：`tools/ldrv_gate.py` 多了两个档 —— `host-stm32`（上面那份 87 条断言，
要求 `LDRV-STM32GPIO-HOST OK`）与 `cm4`（Cortex-M4 编过）。它们和 i.MX 的宿主档、
QEMU 读数档并列，任何一档红了整道门禁就红。


### 4.23 中断线的唤醒源与亲和性：单核语义 + fail-closed（2026-12-02）

这两块在 Linux 里都属于「多核 + 电源管理」的边角，本内核这两样都没有。但**驱动源码
里它们出现得并不少**（`enable_irq_wake()` 在 suspend 路径里几乎是标配，
`irq_set_affinity_hint()` 在收包类驱动里也常见），所以这一层的任务不是「实现调度
和电源」，而是**让驱动编得过、跑得起来，并在说不清的时候明确拒绝**。

**四个入口，四种语义**（与 Linux 同名同义）：

| 入口 | 语义 | 控制器没实现时 |
|---|---|---|
| `enable_irq_wake(irq)` | 引用计数 +1，**只在 0→1 时**调 `irq_chip.irq_set_wake(data, 1)` | `-EOPNOTSUPP`，**不记账** |
| `disable_irq_wake(irq)` | 引用计数 −1，只在 1→0 时调 `irq_chip.irq_set_wake(data, 0)`；本来就是 0 回 `-EINVAL` | 控制器拒绝时**把计数还回去** |
| `irq_set_wake(irq, on)` | 不计数，直接问控制器（Linux 同名的那一档） | `-EOPNOTSUPP` |
| `irq_get_wake_depth(irq)` | 读当前引用计数；线没绑过回 `-ENXIO` | — |

为什么引用计数只在两端动硬件：一条线被两个驱动共用时（共享线，见 §4.2），第二个
`enable_irq_wake()` 若把寄存器再写一遍，某些芯片会顺带清掉挂起位 —— 那是**丢事件**。
为什么拒绝撤销时要回滚计数：不还回去，驱动会以为「已经关了」，而硬件还在唤醒，
下一次 suspend 就带着一条不该唤醒的线睡下去。

**亲和性只有「单核答案」**：

```c
irq_set_affinity_hint(irq, cpumask_of(0));   /* 0  */
irq_set_affinity_hint(irq, NULL);            /* 0  —— Linux 语义：清除提示 */
irq_set_affinity(irq, cpumask_of(1));        /* -EINVAL —— 本机没有 CPU1 */
```

- 带 CPU0 的掩码**接受**，空掩码 / 不含 CPU0 的掩码**拒绝**（`-EINVAL`），**不改写**。
  改写是这里最危险的偷懒：驱动写 `cpumask_of(3)` 的意图是「这条线的实时性只有 3 号
  核满足」，悄悄挪到 CPU0 会让它以为自己配好了，而在一个不合适的核上跑 —— 静默的
  错误远比明确的拒绝糟。
- `struct cpumask` 是**单字**（`ARKRTOS_CPU_NUM` 上限 8）。真出现第 33 个核时，
  `1UL << cpu` 会被编译器按位移越界拦住，而不是静默算错。
- `cpumask_of(cpu)` 是复合字面量（C99）：只能立即消费（传进上面这些入口），不要存
  起来跨函数用 —— 这一条写在 `linux/cpumask.h` 的文件头里。

**账本**（`arkrtos_ldrv_irq_domain_stats_t` 新增五个字段，`[GPIOIRQ]` 现读现打）：
`wake_lines`（当前 `wake_depth > 0` 的线数）、`wake_depth`（计数总和）、
`wake_refused`、`affinity_set`、`affinity_refused`。另有一个只在 reset 时出现的
`wake_leaked`：`arkrtos_ldrv_reset()` **不**替驱动撤销唤醒（那时控制器可能已经注销，
那块寄存器不属于我们了），而是把「还开着的线」计数留下 —— 驱动忘 `disable_irq_wake`
的证据必须能看见，不能靠人回忆。

**QEMU 实测（`LDRV=1`，`mcimx6ul-evk`，接在 §4.21 的 `[GPIOIRQ]` 组里）**：

```
[GPIOIRQ] wake_rc=-95          # i.MX6UL 的 GPIO 没有唤醒位（唤醒在 GPC）⇒ -EOPNOTSUPP
[GPIOIRQ] wake_depth=0         # 拒绝之后不记账
[GPIOIRQ] aff_hint_rc=0        # cpumask_of(0) 接受
[GPIOIRQ] aff_empty_rc=-22     # 空掩码拒绝
[GPIOIRQ] aff_cpu1_rc=-22      # 不含 CPU0 的掩码拒绝，不改写
[GPIOIRQ] wake_lines=0
[GPIOIRQ] wake_refused=1
[GPIOIRQ] affinity_set=1
[GPIOIRQ] affinity_refused=2
```

这九行的方向是**故意的**：本档没有一条能成功的唤醒 —— 因为这块 SoC 的 GPIO 本来
就没有唤醒位，写成"成功"才是假读数。宿主侧另用三个假 `irq_chip`（支持 / 不支持 /
支持但拒绝）验成功路径、引用计数与回滚，见 `test_ldrv_host.c` 的
`test_irq_wake_affinity()`（40 条断言）。

**门禁**：`tools/ldrv_gate.py` 的 `[GPIOIRQ]` 段新增九条逐行对账（含 `-95` / `-22`
这两个具体错误码），并加四条变异自检 —— 把 `wake_rc` 改成 0、拒绝却记账、
`aff_cpu1_rc` 改成 0、空掩码改成 0，四者都必须把这道门禁变红。关档 `nm` 的符号
黑名单也加了 `irq_set_wake`/`enable_irq_wake`/`irq_set_affinity` 三个。

**仍然不做**（都是明说的边界，不是遗漏）：真正的多核亲和性（本内核单核，SMP 只有
骨架）、per-line 优先级与优先级继承（优先级由板级直接编程）、`irq_set_wake` 的
**硬件**一半（GPC 唤醒源、pinmux 唤醒配置、suspend/resume 状态机）—— 本内核没有
电源管理子系统，这一层只保证"驱动问得到答案，且答案要么是它，要么是明确的拒绝"。

## 5 开关与构建

- 开关：`ARKRTOS_USE_LINUX_DRV`，**默认 0**（`kernelsrc/include/arkrtos_features.h`
  + `config/kconfig/Kconfig.features`）。
- 关档时 `arkrtos_ldrv.c` 与 `drvgpio_mxc.c` 编成**空 TU**：`nm` 查不到 `arkrtos_ldrv_*`
  或 `gpio_*`，镜像逐字节不变。`linuxshim` 的头目录**只在开档时**进搜索路径 ——
  关档时任何 `#include <linux/...>` 都必须当场报错，而不是被这层悄悄满足。
- 构建：`make -f example/qemu_imx6ull_ark/Makefile LDRV=1 BUILD=build/qemu_imx6ull_ark_ldrv`。
- `/sys` 这层另有开关：`ARKRTOS_USE_LDRVFS`，**默认 0**，强制依赖
  `ARKRTOS_USE_LINUX_DRV=1` 且 `ARKRTOS_USE_VFS=1`（`arkrtos_config.h` 里两条
  `#error` 兜住，Makefile 的 `LDRVFS=1` 会自动带上 `BLK=1 VFS=1`）。关档时
  `ark_vfs_ldrvfs.c` 编成空 TU，`/sys` 不存在、日志里也没有一行 `[LDRVFS]`。
  构建：`make -f example/qemu_imx6ull_ark/Makefile LDRV=1 LDRVFS=1 BUILD=build/qemu_imx6ull_ark_ldrvfs`。

## 6 QEMU 读数（`mcimx6ul-evk`，LDRV=1）

```
imx6ul-gpio.0: imx6ul-gpio base=0x209c000 ngpio=32 irq=98 irq_hi=99 gdir=0x00000000 dr=0x00000000 psr=0x00000000
... imx6ul-gpio.1..4 同构（base 0x20a0000/0x20a4000/0x20a8000/0x20ac000，irq 100/102/104/106，irq_hi 各 +1）
ark-gpio-key.0: gpio-key gpio=8 virq=168 level=low(片上输出低)
ark-ldrv-probe-fail.0: intentional failure (negative probe)
[ldrv] ark-ldrv-probe-fail: probe failed rc=-5
[LDRV] init=0
[LDRV] bus devices=9 probed=8 failed=1
[LDRV] valid 0=1 31=1 32=1 159=1 160=0
[LDRV] req=0
[LDRV] out1=0
[LDRV] regs out1 gdir=00000120 dr=00000020 psr=00000000
[LDRV] get1=1
[LDRV] regs set0 gdir=00000120 dr=00000000 psr=00000000
[LDRV] get0=0
[LDRV] in=0
[LDRV] dir_in=1
[LDRV] req_dup=-16
[LDRV] req_bad=-22
[LDRV] noreq=-1
[LDRV] to_irq=165
[LDRV] to_irq_b1=197
[LDRV] to_irq_end=319
[LDRV] regs after-free gdir=00000100 dr=00000000 psr=00000000
[LDRV] stats devices=9 drivers=5 probed=8 failed=1 chips=5 gpios=160 requests=1 heap_used=728 peak=768 fail=0 devres=12
[LDRV] PASS
[GPIOD] count_null=1
[GPIOD] count_reset=1
[GPIOD] get_hi_err=0
[GPIOD] get_lo_err=0
[GPIOD] lo_active_low=1
[GPIOD] out_low_raw=1
[GPIOD] out_low_logic=0
[GPIOD] set1_raw=0
[GPIOD] set1_logic=1
[GPIOD] to_irq=167
[GPIOD] noent=-2
[GPIOD] requests_after_put=1
[GPIOD] devm_err=0
[GPIOD] devm_requests=2
[GPIOD] devm_after_release=1
[GPIOD] PASS
[REGMAP] init_err=0
[REGMAP] read_gdir=0
[REGMAP] write_bit5=0
[REGMAP] gdir_bit5_set=32
[REGMAP] update_clr=0
[REGMAP] gdir_bit5_clr=0
[REGMAP] oob=-5
[REGMAP] devm_err=0
[REGMAP] devm_used=1
[REGMAP] devm_after=0
[REGMAP] PASS
[PINCTRL] get_err=0
[PINCTRL] lookup_default=0
[PINCTRL] lookup_sleep=0
[PINCTRL] lookup_nope=-19
[PINCTRL] select_nohook=-95
[PINCTRL] apply_default=0
[PINCTRL] hook_default=1
[PINCTRL] apply_sleep=0
[PINCTRL] hook_sleep=1
[PINCTRL] hook_calls=2
[PINCTRL] devm_err=0
[PINCTRL] devm_used=1
[PINCTRL] devm_after_put=0
[PINCTRL] PASS
[DMA] ops_prev_null=1
[DMA] noops_alloc_null=1
[DMA] noops_map_err=1
[DMA] alloc_err=0
[DMA] handle_identity=1
[DMA] map_identity=1
[DMA] dir_to_device=0
[DMA] sync_dev=1
[DMA] sync_cpu=1
[DMA] unmap=1
[DMA] dmam_used=1
[DMA] dmam_full_err=1
[DMA] dmam_after=1
[DMA] mask_bad=-22
[DMA] PASS
[SG] nents=3
[SG] last=1
[SG] next_null=1
[SG] virt_off=1
[SG] empty_len=0
[SG] map=3
[SG] maps=2
[SG] addr0=1
[SG] addr1=1
[SG] len0=8
[SG] len2=0
[SG] sync_dev=2
[SG] sync_cpu=2
[SG] unmap=2
[SG] rollback=0
[SG] rollback_unmap=1
[SG] left=0
[SG] PASS
[DMAPOOL] noops_create=1
[DMAPOOL] noops_alloc=1
[DMAPOOL] noops_handle=1
[DMAPOOL] noops_destroy=0
[DMAPOOL] create=1
[DMAPOOL] create_board_calls=0
[DMAPOOL] alloc=1
[DMAPOOL] align_ok=1
[DMAPOOL] dma0=4128
[DMAPOOL] cpu_bump=1
[DMAPOOL] total1=1
[DMAPOOL] total2=2
[DMAPOOL] board2=2
[DMAPOOL] reuse=1
[DMAPOOL] reuse_dma=1
[DMAPOOL] reuse_board=2
[DMAPOOL] reuse_total=2
[DMAPOOL] busy_destroy=-16
[DMAPOOL] busy_live=2
[DMAPOOL] busy_frees=0
[DMAPOOL] after_free_live=0
[DMAPOOL] destroy=0
[DMAPOOL] board_free=2
[DMAPOOL] b_create=1
[DMAPOOL] b_alloc=1
[DMAPOOL] b_dma=8224
[DMAPOOL] b_window=1
[DMAPOOL] b_destroy=0
[DMAPOOL] bad_boundary=1
[DMAPOOL] PASS
[DMAMASK] no_ptr=-5
[DMAMASK] unknown=1
[DMAMASK] zero=-22
[DMAMASK] set32=0
[DMAMASK] req32=1
[DMAMASK] set24=0
[DMAMASK] req_never_below32=1
[DMAMASK] and64=0
[DMAMASK] req64=1
[DMAMASK] and_zero=-22
[DMAMASK] req_kept=1
[DMAMASK] max_seg=65536
[DMAMASK] dmam_create=1
[DMAMASK] dmam_reg=1
[DMAMASK] dmam_alloc=1
[DMAMASK] dmam_busy=-16
[DMAMASK] dmam_forced0=0
[DMAMASK] dmam_release_reg=0
[DMAMASK] dmam_release_forced=1
[DMAMASK] dmam_release_free=1
[DMAMASK] PASS
[GPIOARR] count=2
[GPIOARR] ndescs=2
[GPIOARR] desc0_low=0
[GPIOARR] desc1_low=1
[GPIOARR] requests=3
[GPIOARR] after_put=1
[GPIOARR] bad=-19
[GPIOARR] bad_left=1
[GPIOARR] PASS
[DEBOUNCE] nohook=-95
[DEBOUNCE] hook_rc=0
[DEBOUNCE] hook_gpio=6
[DEBOUNCE] hook_usec=1000
[DEBOUNCE] calls=1
[DEBOUNCE] off_rc=0
[DEBOUNCE] off_usec=0
[DEBOUNCE] unhook=-95
[DEBOUNCE] PASS
[HOG] add=0
[HOG] requests=3
[HOG] gdir2=0
[HOG] dr2=1
[HOG] dr5=0
[HOG] after_remove=1
[HOG] oob=-22
[HOG] oob_left=1
[HOG] oob_valid=0
[HOG] PASS
[IRQSHARE] req_a=0
[IRQSHARE] req_b=0
[IRQSHARE] a=1
[IRQSHARE] b=1
[IRQSHARE] wrong=0
[IRQSHARE] after_one=1
[IRQSHARE] after_all=0
[IRQSHARE] PASS
[IRQTHREAD] req=0
[IRQTHREAD] hard=1
[IRQTHREAD] soft_before=0
[IRQTHREAD] masked=1
[IRQTHREAD] pending=1
[IRQTHREAD] ran=1
[IRQTHREAD] soft_after=1
[IRQTHREAD] masked_after=0
[IRQTHREAD] pending_after=0
[IRQTHREAD] runs=1
[IRQTHREAD] after_free=0
[IRQTHREAD] PASS
[CLK] noops_get=1
[CLK] noops_rate=0
[CLK] noops_set=-95
[CLK] noops_round=-95
[CLK] name_ok=1
[CLK] same=1
[CLK] prep=0
[CLK] enabled1=1
[CLK] enabled0=0
[CLK] unbal=2
[CLK] rate=24000000
[CLK] set=0
[CLK] set_calls=1
[CLK] rate_after=48000000
[CLK] round=1008
[CLK] unknown_rate=0
[CLK] optional_null=1
[CLK] devm_rows=1
[CLK] PASS
[SYSFS] create=0
[SYSFS] count1=1
[SYSFS] name0=1
[SYSFS] dup=-17
[SYSFS] null=-22
[SYSFS] toolong=-36
[SYSFS] removed=0
[SYSFS] group=0
[SYSFS] gcount=2
[SYSFS] gname0=1
[SYSFS] gname1=1
[SYSFS] gdup=-17
[SYSFS] gdup_count=2
[SYSFS] g2=0
[SYSFS] g2count=4
[SYSFS] g2gone=2
[SYSFS] read_len=2
[SYSFS] read_zero=1
[SYSFS] write=3
[SYSFS] wrote_val=321
[SYSFS] read_back=4
[SYSFS] read_back_val=1
[SYSFS] store_err=-22
[SYSFS] ro_write=-13
[SYSFS] missing=-2
[SYSFS] small=-22
[SYSFS] trunc_len=2
[SYSFS] trunc_val=1
[SYSFS] wo_add=0
[SYSFS] wo_read=-13
[SYSFS] eio_add=0
[SYSFS] eio_write=-5
[SYSFS] emit_len=14
[SYSFS] emit_val=1
[SYSFS] emit_trunc=4095
[SYSFS] emit_at_oob=0
[SYSFS] emit_at_neg=0
[SYSFS] streq_nl=1
[SYSFS] streq_2nl=0
[SYSFS] devm_add=0
[SYSFS] devm_rows=1
[SYSFS] devm_count=2
[SYSFS] devm_dup=-17
[SYSFS] leftover_add=0
[SYSFS] devm_after=0
[SYSFS] teardown_count=0
[SYSFS] leftover=1
[SYSFS] after_read=-2
[SYSFS] PASS
[DBGFS] dir=1
[DBGFS] count1=1
[DBGFS] name0=1
[DBGFS] dup=0
[DBGFS] nested_name=1
[DBGFS] stray=0
[DBGFS] badparent=0
[DBGFS] badparam=0
[DBGFS] u32_len=11
[DBGFS] u32_val=1
[DBGFS] u64_len=20
[DBGFS] u64_val=1
[DBGFS] x8_val=1
[DBGFS] x32_val=1
[DBGFS] bool_Y=1
[DBGFS] write=3
[DBGFS] wrote=123
[DBGFS] hex_write=4
[DBGFS] hex_val=16
[DBGFS] overflow=-34
[DBGFS] invalid=-22
[DBGFS] bool_clear=1
[DBGFS] bool_val=0
[DBGFS] eisdir=-21
[DBGFS] noent=-2
[DBGFS] missing2=-2
[DBGFS] removed=0
[DBGFS] stats=0
[DBGFS] stats_dup=1
[DBGFS] stats_stray=1
[DBGFS] stats_badparent=1
[DBGFS] stats_badparam=1
[DBGFS] stats_eisdir=1
[DBGFS] PASS
```

读法：

| 读数 | 证明 |
|---|---|
| `bus devices=9 probed=8 failed=1` | 5 路控制器 + I2C + ECSPI + gpio-key + 1 个负向设备；探测成功 8、失败 1 |
| `valid ...159=1 160=0` | 编号 0..159 有效（5×32），160 越界 |
| `regs out1 gdir=00000020 dr=00000020` | 输出走 DR 读改写；`psr=0` 是 QEMU 不回灌的实测边界 |
| `req_dup=-16` / `req_bad=-22` / `noreq=-1` | 重复请求、越界编号、未请求就操作分别被拒 |
| `irq=98 irq_hi=99` … `irq=106 irq_hi=107` | 五路 GPIO 的两个合并中断（低/高）来自板级 IRQ 资源，扁平 INTID **不加 32**；驱动只记到日志，不参与编号 |
| `to_irq=165` / `to_irq_b1=197` / `to_irq_end=319` | `gpio_to_irq` 走 `irq_domain`：域基址 160 + bank×32 + 线偏移（bank0 线 5、bank1 线 5、bank4 线 31） |
| `[GPIOD] to_irq=167` | 描述符经自己的 chip 与域解析：bank0 线 7 → 160+7 |
| `heap_used=728 peak=768 devres=12` | arena 记账；`devres=12` 证明 13 条登记里失败探测的那 1 块已回卷；`requests=1` 是 gpio-key 常驻占的一条线。2026-12-02 起比旧值多 40 字节：`struct irq_desc` 增 4 字节 `wake_depth`，此处恰好 10 条 desc 已分配（5 bank × 2 条合并父线）—— 数值变化本身即「描述符按线真实分配」的旁证 |
| `regs out1 gdir=00000120` | bit5 是演示自己开的输出；bit8 是 gpio-key 的「片上电平源」（见 §4.21），所以两处读数都带着它 |
| `lo_active_low=1` | 描述符的极性来自属性第二格（`7,1`），不是驱动猜的 |
| `out_low_raw=1` / `out_low_logic=0` | active-low 的 OUT_LOW 驱动物理线为高，逻辑读回 0 |
| `set1_raw=0` / `set1_logic=1` | 写逻辑 1 落成 raw=0，逻辑/物理必须相反 |
| `noent=-2` | 属性缺失是 `-ENOENT`，不返回 NULL 让驱动空指针 |
| `requests_after_put=1` / `devm_after_release=1` | gpiod 与 legacy 共用记账；put/release 只放自己那条，gpio-key 那条仍然在 |
| `gdir_bit5_set=32` | 写 GDIR bit5 后读回仍是 32：写穿透，没有寄存器缓存 |
| `gdir_bit5_clr=0` | `regmap_update_bits` 只清掩码位，其余位不动 |
| `oob=-5` | 寄存器号 0x10 > `max_register` 0x08 → `-EIO`，越界不落到硬件 |
| `devm_used=1` / `devm_after=0` | `devm_regmap_init_mmio` 登记进 `res[]`，release_all 后归零 |
| `lookup_nope=-19` | 未声明的状态名是 `-ENODEV`，不是 NULL |
| `select_nohook=-95` | 没注册板级 apply 时 `-ENOTSUP`，绝不假装引脚已复用 |
| `hook_default=1` / `hook_sleep=1` / `hook_calls=2` | 板级回调收到的正是 `pinctrl-names` 里的名字，一态一次 |
| `devm_used=1` / `devm_after_put=0` | devm 复用 `res[]`，显式 put 摘掉自己的登记、不留二次 kfree |
| `noops_alloc_null=1` / `noops_map_err=1` | 没有板级 DMA ops 时 alloc/map 响亮失败，不假装可用 |
| `handle_identity=1` / `map_identity=1` | 演示板级 ops 返回 identity 总线地址（QEMU 无 DMA 控制器） |
| `dir_to_device=0` | 映射方向原样透传给板级（0 = `DMA_TO_DEVICE`） |
| `sync_dev=1` / `sync_cpu=1` / `unmap=1` | 三个后置动作各派发一次，`to_cpu` 方向由 API 决定 |
| `dmam_full_err=1` / `dmam_after=1` | dmam 表满明确失败（块退回板级）；显式 free 少一项 |
| `[SG] nents=3` / `last=1` / `next_null=1` | 三段表由 `sg_init_table` 打 END 标记，`sg_nents` 数得对，越界 `sg_next` 折 NULL |
| `[SG] virt_off=1` / `empty_len=0` | `sg_virt` 叠了段内偏移；末尾空段保持空（不是被当成一段真数据） |
| `[SG] map=3` / `maps=2` | 返回值是传入的 nents（不合并）；真正派发只有 2 段 —— 零长段没打扰板级 |
| `[SG] addr0=1` / `addr1=1` / `len0=8` | 每段的 `dma_address` 来自它自己的 `map_single`，段 1 带偏移；`dma_len` 照抄段长 |
| `[SG] sync_dev=2` / `sync_cpu=2` | 两个同步动作只碰已映射段（空段不该被刷缓存） |
| `[SG] unmap=2` / `left=0` | 解映射只对已映射段派发，解完 `dma_length` 全归零 |
| `[SG] rollback=0` / `rollback_unmap=1` | 第三段超上限 → 整表回卷：返回 0，已映射的那段被解掉（泄漏 0） |
| `[DMAPOOL] create_board_calls=0` | `dma_pool_create` 一块内存都不碰，首块留到第一次 alloc |
| `[DMAPOOL] dma0=4128` / `cpu_bump=1` | 板级给的基址 0x1009 不对齐，块内挑到 0x1020；CPU 指针同步挪 23 字节 |
| `[DMAPOOL] total1=1` / `total2=2` / `board2=2` | 每块都向板级要一次，total 是真实块数 |
| `[DMAPOOL] reuse=1` / `reuse_board=2` / `reuse_total=2` | free 过的块被原样复用，板级与 total 都没再动 |
| `[DMAPOOL] busy_destroy=-16` / `busy_frees=0` | 还有活跃块时 `destroy` 回 `-EBUSY`，一块都不退回板级 |
| `[DMAPOOL] after_free_live=0` / `destroy=0` / `board_free=2` | 全部释放后销毁成功，两块都按板级起点退回 |
| `[DMAPOOL] b_dma=8224` / `b_window=1` | 边界池从 0x2019 起跳到 0x2020，16 字节块完整落在同一个 32 字节窗口 |
| `[DMAPOOL] noops_alloc=1` / `noops_handle=1` | 没有板级 ops 时 alloc 响亮失败（哨兵 handle），create 仍只记参数 |
| `[DMAMASK] no_ptr=-5` / `zero=-22` | 设备没有 `dma_mask` 指针时 `-EIO`（无地址宽），有指针但掩码 0 才是 `-EINVAL` |
| `[DMAMASK] unknown=1` / `set32=0` / `req32=1` | 没设过掩码时 required=0（未知）；设 32 位后读回的就是那个掩码 |
| `[DMAMASK] set24=0` / `req_never_below32=1` | 24 位掩码照样接受，但 `dma_get_required_mask()` 按 32 位返回（Linux 同语义） |
| `[DMAMASK] and64=0` / `req64=1` / `and_zero=-22` / `req_kept=1` | `set_mask_and_coherent` 两个一起设；失败时一个都不动 |
| `[DMAMASK] max_seg=65536` | 无 `dma_parms` 时的默认段长（Linux 同值），不编 SoC 相关数 |
| `[DMAMASK] dmam_create=1` / `dmam_reg=1` | devm 池进设备池表 |
| `[DMAMASK] dmam_busy=-16` / `dmam_forced0=0` | 普通 `dma_pool_destroy` 仍有活跃块 → `-EBUSY`，强收计数不动 |
| `[DMAMASK] dmam_release_forced=1` / `dmam_release_free=1` | 设备卸载时 devm 池把那块强制退回板级，并记账 1 块（不是静默泄漏） |
| `[GPIOARR] ndescs=2` / `requests=2` | 两格一个描述符，`gpios = <6 0; 7 1>` 一次全取 |
| `[GPIOARR] bad=-19` / `bad_left=0` | 第二格编号 999 越界 → `-ENODEV`，第一格已申请也必须退回 |
| `[GPIOARR] after_put=0` | `gpiod_put_array` 与 legacy 共用记账，put 后全释放 |
| `[DEBOUNCE] nohook=-95` / `unhook=-95` | 没板级钩子就是 `-ENOTSUP`：不假装消抖 |
| `[DEBOUNCE] hook_gpio=6` / `hook_usec=1000` | 钩子收到的正是描述符的编号与微秒数 |
| `[DEBOUNCE] off_usec=0` | `usec == 0` 关闭消抖，原样透传 |
| `[HOG] requests=3` / `dr5=0` | 登记时自动申请两条线（+key 一条 = 3）；offset 5 是 active-low，`output-high` 落成 raw 0 |
| `[HOG] gdir2=0` / `dr2=1` | offset 2 被锁成输出并驱动高电平 |
| `[HOG] after_remove=0` | chip 注销连带清请求记账，没有悬空占用 |
| `[HOG] oob=-22` / `oob_left=0` / `oob_valid=0` | 越界 offset → `-EINVAL`；整只 chip 注册回卷，200..207 不再有主人 |
| `[IRQSHARE] a=1` / `b=1` / `wrong=0` | 一次真 GIC 注入把两条 action 都叫起来（A 说 NONE 也挡不住 B），参数都对 |
| `[IRQSHARE] after_one=1` / `after_all=0` | 只 free 掉一条时线还在（另一家要收）；最后一条走了才摘线 |
| `[IRQTHREAD] hard=1` / `soft_before=0` | 硬处理器在中断里跑过，下半部**没有**在中断上下文里跑 |
| `[IRQTHREAD] masked=1` / `masked_after=0` | ONESHOT 在排队期间关线，任务上下文泵跑完才开线 |
| `[IRQTHREAD] pending=1` → `pending_after=0` / `runs=1` | 队列一进一出，账本计数对得上 |
| `[IRQTHREAD] after_free=0` | `free_irq` 把线摘干净，没有悬空处理器 |
| `[CLK] noops_get=1` / `noops_rate=0` | 没有板级 ops 也发句柄，但频率是「不知道」= 0（不编） |
| `[CLK] noops_set=-95` / `noops_round=-95` | 无 ops 时设频/取整响亮 `-ENOTSUP`，不静默成功 |
| `[CLK] same=1` / `name_ok=1` | 同 `(dev,id)` 复用同一句柄；`clk_get_name` 回原 id |
| `[CLK] prep=0` / `enabled1=1` / `enabled0=0` | `prepare_enable` 后使能，平衡 `disable` 后关闭 |
| `[CLK] unbal=2` | 多关一次 + 多 unprepare 一次都进 `unbalanced` 账本，状态不被改 |
| `[CLK] rate=24000000` / `set=0` / `set_calls=1` / `rate_after=48000000` | 取频/设频真派发到板级 ops，设频后读回新值 |
| `[CLK] round=1008` | `clk_round_rate` 派发板级，按其 16 Hz 取整 |
| `[CLK] unknown_rate=0` / `optional_null=1` | 板级不认识的时钟 rate 0；`devm_clk_get_optional` 折 NULL 而不是错误 |
| `[CLK] devm_rows=1` / `devm_after=0` | `devm_clk_get` 占一行登记，`release_all` 后句柄归还、登记归零 |
| `[SYSFS] dup=-17` / `null=-22` / `toolong=-36` | 同名、空指针、超长名三种失败各是各的 errno；名字不截断（截断会撞名） |
| `[SYSFS] gname0=1` / `gname1=1` / `g2gone=2` | 组名前缀真拼进属性名；`remove_group` 只摘自己的两条 |
| `[SYSFS] read_len=2` / `read_zero=1` / `read_back_val=1` | 读走 show 回调、内容经 4 KiB 页回读，写进去的值能原样读回来 |
| `[SYSFS] ro_write=-13` / `wo_read=-13` / `eio_write=-5` | 只读不许写、只写不许读（`-EACCES`）；缺 store 的 0644 属性写 `-EIO`，不静默成功 |
| `[SYSFS] missing=-2` / `small=-22` / `trunc_len=2` | 名字不存在 `-ENOENT`；缓冲装不下内容 `-EINVAL`；只差一点时可见截断 |
| `[SYSFS] emit_trunc=4095` / `emit_at_oob=0` | `sysfs_emit` 按一页截断；`emit_at` 偏移越界一个字都不写 |
| `[SYSFS] streq_nl=1` / `streq_2nl=0` | `sysfs_streq` 只容忍一个行尾换行 |
| `[SYSFS] devm_rows=1` / `devm_after=0` / `teardown_count=0` | devm 组占一行，卸载回卷干净 |
| `[SYSFS] leftover=1` / `after_read=-2` | 非 devm 属性卸载时被强摘并计数；之后不可达（不是静默泄漏） |
| `[DBGFS] nested_name=1` / `dup=0` / `stray=0` | 父目录前缀真拼进完整路径；重名回 NULL；外来 dentry 句柄被拒 |
| `[DBGFS] u32_val=1` / `u64_val=1` / `x32_val=1` / `bool_Y=1` | u* 十进制、u64 用满 64 位、x32 补零十六进制、bool 读 `Y` |
| `[DBGFS] write=3` / `hex_write=4` / `hex_val=16` | 写返回 count；十进制与 `0x` 前缀都解析，值真落进指针 |
| `[DBGFS] overflow=-34` / `invalid=-22` / `bool_val=0` | 超位宽 `-ERANGE`、非法字符 `-EINVAL`、bool 写 `n` 清零 |
| `[DBGFS] eisdir=-21` / `noent=-2` / `missing2=-2` | 目录读写 `-EISDIR`；读/写不存在名字 `-ENOENT` |
| `[DBGFS] removed=0` | `debugfs_remove` 递归摘掉目录与 `sub/leaf`、`sub/deep` 全部子项 |
| `[DBGFS] stats_dup=1` / `stats_stray=1` / `stats_badparent=1` / `stats_badparam=1` / `stats_eisdir=1` | 五类失败各记一笔账：驱动写错的证据不会静默消失 |

| `[DMAENG] noeng_errno=-19` / `noeng_again=-19` | 没引擎（含注销后）一律 `ERR_PTR(-ENODEV)`，不假装有通道 |
| `[DMAENG] register=0` / `req_ok=1` / `exclusive=1` / `nofree_errno=-19` | 引擎登记、按名与空名各取一条、通道独占、无空闲同级拒绝 |
| `[DMAENG] config_rc=0` / `config_cb=1` | `slave_config` 真派发到板级回调 |
| `[DMAENG] prep_memcpy=1` / `cookie1=1` / `status_queued=1` / `status_done=0` | memcpy 描述符、cookie 从 1 起、提交后在途、完成后 COMPLETE |
| `[DMAENG] memcpy_data=1` / `residue=0` | 数据真搬过去；同步引擎完成即 `residue=0` |
| `[DMAENG] sg_cookie=2` / `sg_residue=5` / `sg_status=0` / `sg_data=1` | 同通道继续发号；在途残留=请求长度；两段按配置地址拼成连续缓冲且不多写 |
| `[DMAENG] queue_full=0` / `pending4=4` | 队列深 4，第五笔提交回 `DMA_TRANS_NONE`，不静默丢 |
| `[DMAENG] terminate_rc=0` / `stops=1` / `pending0=0` / `terminated_status=3` | terminate 调板级 stop 一次、清队列、被丢的 cookie 报 `DMA_ERROR` |
| `[DMAENG] fail_status=3` / `fail_pending=0` / `stats_start_errors=1` | 引擎 start 失败：报错、不留在途、描述符回收并记账 |
| `[DMAENG] desc_max=16` / `stats_desc_full=1` / `desc_reclaim=1` | 描述符表 16 条封顶、第 17 条回 NULL 且记账、terminate 把预好的全部收回（之后还能再预） |
| `[DMAENG] stats_ok=0` / `stats_releases=2` / `unregister=0` / `stats_cleared=0` | 账本可读、release 计数、注销成功且清空账本 |

| `[SPI] ctlr=1` / `unknown_bus=1` | 控制器来自板级 platform 探测；没登记过的总线号取不到（不自动建总线） |
| `[SPI] bad_cs=1` / `bad_speed=1` / `bad_name=1` | 片选越界、速率超控制器上限、模态名超长全部回 NULL（名字不截断） |
| `[SPI] device=1` / `probes=1` / `probe_failures=0` | 客户端建出来就被 `spi-nor-lite` 驱动认领并 probe |
| `[SPI] cs_conflict=1` | 同一片选重复建设备被拒（否则读数会串） |
| `[SPI] jedec=2105364` / `rdid=2105364` | sysfs `jedec_id` 与直调 `spi_write_then_read(0x9F)` 读数一致：Micron M25P80（0x202014） |
| `[SPI] partname=1` / `status=0` | 型号查表得 `m25p80`；状态寄存器读回 0（清 WIP） |
| `[SPI] cs_asserts=4` / `ecspi_bytes=23` | 控制器自己的账：4 次片选、23 字节真换过（4 发 + 19 收），不是"框架说成功" |
| `[SPI] conreg_en=1` / `conreg_chmode0=1` / `statreg_tc=0` | CONREG 里 EN 与通道 0 主机位留着；TC 已在每字节后清掉 |
| `[SPI] messages=4` / `transfers=8` / `tx_bytes=4` / `rx_bytes=19` | 账本与控制器读数交叉对得上（6+6+6+1 = 19 收） |
| `[SPI] xfer_errors=0` / `devices_after=0` / `gone=1` | 无失败传输；注销后设备表回 0、sysfs 组摘净 |

### GPIO 中断链的一组（`[GPIOIRQ]`，见 §4.21）

```
[GPIOIRQ] regs before icr1=00000000 icr2=00000000 imr=00000000 isr=000001E0
[GPIOIRQ] gic_pend98=0
[GPIOIRQ] gic_enab98=1
[GPIOIRQ] gpio=8
[GPIOIRQ] virq=168
[GPIOIRQ] virq_base=160
[GPIOIRQ] count1=1
[GPIOIRQ] need_rearm1=1
[GPIOIRQ] regs after1 icr1=00000000 icr2=00000000 imr=00000000 isr=000001E0
[GPIOIRQ] rearm=0
[GPIOIRQ] count2=2
[GPIOIRQ] need_rearm2=1
[GPIOIRQ] regs after2 icr1=00000000 icr2=00000000 imr=00000000 isr=000001C0
[GPIOIRQ] domains=5
[GPIOIRQ] maps=160
[GPIOIRQ] descs=170
[GPIOIRQ] generic=2
[GPIOIRQ] chained=2
[GPIOIRQ] bad=0
[GPIOIRQ] type_missing=0
[GPIOIRQ] wake_rc=-95
[GPIOIRQ] wake_depth=0
[GPIOIRQ] aff_hint_rc=0
[GPIOIRQ] aff_empty_rc=-22
[GPIOIRQ] aff_cpu1_rc=-22
[GPIOIRQ] wake_lines=0
[GPIOIRQ] wake_refused=1
[GPIOIRQ] affinity_set=1
[GPIOIRQ] affinity_refused=2
[GPIOIRQ] PASS
```

| 读数 | 证明 |
|---|---|
| `regs before ... isr=000001E0` | IMR=0（没有线被使能）但 ISR 已经有挂起位；这些位在 ICR 编程那一刻就按电平置起来了 —— 次序必须是「先编程、再上使能」 |
| `gic_enab98=1` | 合并中断 INTID 98 在 GIC 里**真的使能**了（`ISENABLER` 第 3 个字，不是 word 0）；上一版只写 word 0，所以这条线永远进不来 |
| `gic_pend98=0` | 处理器跑完后父线没有留挂起：子线被应答、IMR 关着，合并线不再断言 |
| `gpio=8 virq=168 virq_base=160` | 客户端从描述符拿到的就是「域基址 + 线偏移」，不是合并中断号加偏移 |
| `count1=1 need_rearm1=1` | 一次电平事件真的跑到了客户端处理器，处理器自己关了线 |
| `rearm=0` → `count2=2` | 三步重新武装（高→低→`enable_irq`）之后第二次事件也进来了 —— 证明不是同一次事件的回声 |
| `regs after2 ... imr=00000000` | 第二次之后线又处于「已关」态（处理器关自己），不是被自动放开形成活锁 |
| `domains=5 maps=160 descs=170` | 5 个域 × 32 条映射全部建好；desc = 160 条域线 + 10 条父线 |
| `generic=2 chained=2` | 事件真的走了「父线处理器 → `generic_handle_irq` → 流处理器」两层，不是直接调客户端函数 |
| `bad=0 type_missing=0` | 没有坏调用；`IRQF_TRIGGER_LOW` 真的编程到了 ICR（没走「控制器不支持就算了」那条路） |

### `LDRVFS=1` 追加的一组（同一颗内核，`/sys` 读出来的账本）

```
[LDRVFS] vfs_init=0
[LDRVFS] root_count=2 root_dirs=2 root_devices=1 root_kernel=1 stale_dev=0
[LDRVFS] dev_is_dir=9
[LDRVFS] add_rw=0 add_ro=0 probe_dir=1 attr_count=2 attr_files=2 attr_val=1
[LDRVFS] val_len=2 val_read=1 val_write=2 val_word=61 val_readback=1
[LDRVFS] ro_write=-9 noent=-1 open_dir=-1
[LDRVFS] dbg_dir=1 dbg_add=1 dbg_root=0 dbg_sub_count=1 dbg_sub_file=1
[LDRVFS] dbg_len=2 dbg_val=1 dbg_write=2 dbg_word=42 dbg_readback=1 dbg_noent=-1
[LDRVFS] drop_dev=0 drop_path=-1
[LDRVFS] PASS
```

（上面为了篇幅按组并排，串口里是一行一个值，门禁逐行匹配。）

- `stale_dev=0`：`i2c_demo()` 里注销掉的 tmp105 客户端**不再**出现在 `/sys/devices`
  —— 属性摘光即刻退出 owner 表，不留空壳设备。
- `dev_is_dir=9`：`/sys/devices` 下 9 项全是目录（`value == count`，与平台设备表条数一致）。
- `val_word=61`：写 `a
` 时 `store` 收到的是 `a`（`0x61`），行尾换行被吃掉一次。
- `ro_write=-9`：只读属性写失败是 `-EROFS`（`ARK_E_ROFS = -9`），不是"静默成功"。
- `open_dir=-1`：以读方式 `open` 一个目录是 `-ENOENT`（`ARK_E_NOENT`）。
- `dbg_word=42`：debugfs 值写 `42` 之后读回渲染成 `42`，且在 `kernel/debug/<key>`
  这条路径上而不是在 sysfs 属性表里。
- `drop_path=-1`：`device_remove_file()` 摘光属性后，该设备的路径立刻 `-ENOENT`。

这组行在 `LDRVFS=0` 的档里**必须一行都没有** —— 门禁按"出现即判红"处理，
和 `nm` 查不到符号一起，构成"开关关掉就真没这段代码"的两条证据。

## 7 门禁 `tools/ldrv_gate.py`

四块，缺一块都算没过：

1. **关档零符号**：`LDRV=0` 构建后 `arm-none-eabi-nm` 查不到任何 shim 符号；
2. **开关一致**：`features.h` 默认 0 与 `Kconfig.features` 同名项同时存在；
3. **宿主用例** `kernelsrc/tests/test_ldrv_host.c`：1579 条断言，覆盖 arena
   （首次适配/拆分/前后合并/耗尽/复用清零）、devres（登记/逆序回卷/表满/外部指针
   拒绝）、设备树（存在/缺失/长度不足/index/bool/整串 compatible/name 兜底）、
   platform（重名/表满/无 probe/匹配与探测/探测失败记账/资源与 IRQ/注销）、gpiolib
   （base 自动分配/区间重叠/编号边界/重复请求/未请求拒绝/方向语义/无回调
   `-ENOSYS`/chip 注销清账）、**中断**（`request_irq` 参数校验/重复线 `-EBUSY`/
   真分发/无人认领仍应答/嵌套开关/凭据配对/`free_irq` 误配静默/devm 自动摘线/
   无控制器 `-ENODEV`/共享线扇出与全 NONE 记 unclaimed/独占与共享混挂 `-EBUSY`/
   同 `dev_id` 重复挂 `-EBUSY`/线程化排队与合并/`ONESHOT` 关线到泵跑完才开/
   只有下半部时强制 `IRQF_ONESHOT`/释放清掉未跑的下半部/`wake_no_thread` 计数/
   devm 线程化版本共用 `res_irq[]`）、**gpiod**（两格解析/极性/逻辑与 raw 相反/legacy 撞车
   `-EBUSY`/put 后 `-EBADF`/索引与越界/`gpiod_count`/optional 折 NULL/`-ENODEV`/
   半格 `-ENOENT`/超长 con_id `-EINVAL`/未知 flags 回卷/池耗尽 `-ENOMEM`/devm 自动
   放线与显式 `devm_gpiod_put`）、**regmap**（32/16/8 位值宽往返、stride 与
   max_register 上界、flag mask 或进地址、readable/writeable 过滤、update_bits 掩码与
   无变化不写、bulk 紧排与越界、null/非法配置拒绝、devm 登记与表满 `-ENOMEM`）、
   **pinctrl**（`pinctrl-names` 切分与最多 4 态、超量 `-E2BIG`、空名/缺末尾 NUL
   `-EINVAL`、缺属性 `-ENOENT`、未知状态 `-ENODEV`、无板级钩子 `-ENOTSUP`、状态不属
   该句柄 `-EINVAL`、装/卸回调、devm 复用 `res[]` 与显式 put 摘登记）、
   **DMA**（无 ops 时 alloc/map 失败与哨兵、参数/方向校验、identity 透传、
   sync 的 `to_cpu` 方向、unmap/sync 跳过无效映射、dmam 登记表满退回、显式
   free 摘登记与 release_all 收尾、掩码协商）、**scatterlist**（建表打 END/
   `sg_nents`/`sg_next` 越界/`sg_virt` 偏移/空段无 virt/NULL 安全、逐段派发与零长
   段跳过、`dma_len` 与地址、参数关四连、sync 各两次且 `to_cpu` 正确、unmap 清字段
   且之后再 sync 为 0、坏段整表回卷与已映射段解掉）、**dma_pool**（create 参数关
   六连且不碰板级、不预分配、对齐与边界挑偏移、复用不回头找板级、重复/外来释放
   不动状态、活跃块下 destroy `-EBUSY` 且零退回、无 ops/板级失败时 NULL+哨兵、
   池表满第 9 个 NULL 且槽位可复用）、**DMA 掩码与 dmam 池**（无 `dma_mask`
   指针 `-EIO`/掩码 0 `-EINVAL` 分开、掩码写到设备上并被 required mask 读回、
   required 不低于 32 位、`and_coherent` 失败不动任何一个、`max_mapping_size`/
   `max_seg_size` 默认值；devm 池参数关三连、登记表 2 项、表满不登记、
   普通 destroy 仍 `-EBUSY` 不计强收、显式 devm_destroy 强收一块并记账、
   卸载 release_all 再强收一块且块只退回板级一次）、**clk**（无 ops 时句柄照发、rate 0、set/round
   `-ENOTSUP`；同 `(dev,id)` 复用与回收；prepare/enable 两套深度与不平衡记账；池满
   4+1；板级 ops 的 rate/set/round 派发；板级不认识时钟 rate 0 与 optional 折 NULL；
   devm 两行两 put；登记表满 `-ENOMEM` 且句柄回卷）、**sysfs**（同名 `-EEXIST`/
   表满 `-ENOSPC`/超长名 `-ENAMETOOLONG`/空指针 `-EINVAL`；分组前缀、重复组
   `-EEXIST`、只摘自己、建组中途表满整组回卷且回卷后不可达；派发的 show 长度/
   内容/store 错误传播/`-EACCES`/`-EIO`/`-ENOENT`/短缓冲截断；`sysfs_emit` 一页
   截断与 NUL、`emit_at` 三个越界位；`streq` 六种组合；devm 组登记/重复/表满/
   卸载回卷；非 devm 属性卸载被丢弃并计数）、**debugfs**（目录与父前缀拼路径、
   重名/外来句柄/父非目录/空参数分别记账、u8..u64 十进制与 x8..x64 补零十六进制
   读、bool `Y`/`N`、十进制与 `0x` 写与一个行尾换行、按位宽 `-ERANGE`、目录读写
   `-EISDIR`、`-ENOENT`、`-EACCES`、递归摘除、stats 账本、表满与 reset 清空）、
   **dmaengine**（无引擎/超通道数/注销清账；按名与空名取通道、独占、无空闲、
   有占用时换引擎 `-ERR_STATE`；`slave_config` 参数四关与无回调 `-ENOTSUP`；
   memcpy 与 sg 两条提交路径、在途/完成/残留量回放、回调只在
   `DMA_PREP_INTERRUPT`、错 cookie 与迟到完成记 stray、队列满与描述符表满分别
   记账、start 失败不回调不留在途、terminate 停引擎并收回预好未提交的描述符、
   release 与注销）、**i2c**（无适配器 `-ENODEV`、参数关记账、无 `master_xfer`
   `-EOPNOTSUPP`、写读回、控制器 `-EIO`/0/部分完成归一、重入 `-EBUSY`、
   `master_send`/`master_recv`、地址范围与重名、客户端表满、驱动登记即 probe、
   probe 失败 devres 回卷、`i2c_del_driver` 调 remove、晚注册驱动认领已有客户端、
   SMBus 8 跳计数与 swapped 只算一跳、有客户端时 `i2c_del_adapter` 被拒、
   适配器表满 `-ENOMEM`、`i2c_get_adapter()` 按号取/取不到回 NULL、reset 清账）、
   **iommu**（无 ops 不造域且 `map` 回 `-ENODEV`、越窗/未对齐/零长/零权限 `-EINVAL`、
   重叠 `-EEXIST`、`iova_to_phys` 命中与未命中、半撤不认、整条撤销回 size、
   重复 attach `-EBUSY`、缺页无处理函数 `-EINVAL`、处理函数回调与未处理计数、
   账本重算与 `phys_mismatch`、domain_free 逐条还给板级并摘设备、reset 清账）、
   **spi**（控制器缺 name/片选/`transfer_one` 与总线号重复分开拒、`spi_busnum_to_master`
   按号取与取不到回 NULL、模态名超长不截断、片选越界/同片选重复、mode 位/位宽/
   min-max 速率硬校验（不静默钳位）、默认位宽 8 与速率取控制器上限、驱动晚到即
   probe 与 `drvdata` 往返、probe 失败 devres 回卷且不计成功、两段消息的
   `actual_length`/CS 拉放/`delay_usecs` 走端口钩子、`spi_write`/`spi_read`/
   `spi_write_then_read`/`spi_w8r8`/`spi_w8r16`（大端）、空消息/零长段/无缓冲段/
   段级速率与位宽越界、段数组满 `-ENOSPC`（不静默丢段）、`transfer_one` 回 1
   停消息不算错、回负 errno 计错、重入 `-EBUSY`、`cs_change` 翻转 CS、还有设备
   时摘控制器 `-EBUSY`、驱动注销调 remove 并解绑、设备表满、reset 清账）、
   `printf`（`%08x`/`%08lx`/`%-8s`/`%08d` 符号位/
   `%p`/`%%`/行尾只补一个换行）；
4. **第二平台宿主用例** `kernelsrc/tests/test_ldrv_stm32gpio_host.c`：87 条断言，
   11 个 bank + EXTI + SYSCFG 三块 RAM 窗口跑真的 `probe()` 到级联分发（§4.22），
   要求输出 `LDRV-STM32GPIO-HOST OK`；
5. **Cortex-M4 编译档**：同一份 STM32 驱动用 `arm-none-eabi-gcc -mcpu=cortex-m4
   -mthumb -Wall -Wextra -Werror` 只编不链 —— 目标是块 M4，不能只有 A7 能编过；
6. **QEMU 逐行对账**：5 路 GPIO 探测与 I2C1 适配器基址从 `board/imx6ull_100ask/arkrtos_board.c` 的
   `IMX6UL_GPIO_BASE(n)` / `IMX6UL_GPIO_NUM` 求出、每控制器线数从
   `MXC_GPIO_NR_LINES` 求出、合并中断号从 `IMX6UL_GPIO_IRQ(n)` 求出，不抄常数；
   `gpio_to_irq` 的期望值按这套编号现算，且旧降级行 `no interrupt described`
   断言不得再出现（资源丢了必须响亮）；外加负向探测 `rc=-5`、gpiolib 读数、账本
   行（`heap_used=728 peak=768 devres=12`）、27 行 `[I2C]`、15 行 `[GPIOD]` + 11 行 `[REGMAP]` +
   14 行 `[PINCTRL]` + 16 行 `[DMA]` + 17 行 `[SG]` + 29 行 `[DMAPOOL]` +
   21 行 `[DMAMASK]` + 36 行 `[SPI]` + 9 行 `[GPIOARR]` + 9 行 `[DEBOUNCE]` + 10 行 `[HOG]` +
   7 行 `[IRQSHARE]` + 11 行 `[IRQTHREAD]` + 19 行 `[CLK]` + 49 行 `[SYSFS]` +
   34 行 `[DBGFS]` + 36 行 `[DMAENG]` + 44 行 `[IOMMU]` + 30 行 `[GPIOIRQ]`
   读数与二十二个 `PASS`
   （`[DMA]` 那段多一行 `mask_noptr`），且不得出现
   `FAIL`/`A7 FATAL`/`A7 FAULT`/`STK`。**同一颗内核再建一次 `LDRVFS=1`**，
   跑第二个 QEMU 并逐行核对 34 行 `[LDRVFS]` + `[LDRVFS] PASS`（上面那批行必须
   一字不变）；`LDRVFS=0` 的档里出现任何一行 `[LDRVFS]` 直接判红。

门禁自带 `self_check()`：合成两份好日志（`LDRVFS=0/1`）必须全过；200 类坏日志（缺 `[LDRV] PASS`、
基址错、探测数错、devres 未回卷、heap 数错、errno 错、编号边界错、GPIO 中断号丢失、
bank1 借用 bank0 的合并号、最后一线不加偏移、probe 摘要漏 `irq=`、
负向 rc 错、漏进 `FAIL`、漏进 `A7 FATAL`、gpiod 中断号映射丢失、gpiod noent 错、
gpiod 请求泄漏、缺 `[GPIOD] PASS`、regmap 越界放行、regmap 读到缓存而非硬件、
   regmap devm 泄漏、缺 `[REGMAP] PASS`、pinctrl 无钩子却假报成功、pinctrl 状态名送错、
   pinctrl devm 泄漏、缺 `[PINCTRL] PASS`、DMA 无 ops 却假报分配成功、DMA 方向丢失、
   dmam 泄漏、掩码 0 被接受、缺 `[DMA] PASS`、零长段也派发、段偏移丢失、
   同步碰到未映射段、解映射漏掉一段、坏段没整表回卷、回卷泄漏已映射段、
   缺 `[SG] PASS`、池在 create 时预分配、池对齐丢失、池复用却回头找板级、
   活跃块下 destroy 强行释放、池销毁漏退一块、边界块跨窗口、
   无 ops 却假报池分配成功、边界比块小也放行、缺 `[DMAPOOL] PASS`、
   数组半途失败却没回卷、数组 `ndescs` 错、
   无钩子却假报消抖成功、消抖微秒数丢失、hog 半途失败留下占用线、hog 失败后 chip 没回卷、
   hog 的 active-low 没取反、共享线扇出在第一条 NONE 处就停、共享线过早摘线、
   共享线最后一条 free 后泄漏、下半部在中断上下文里跑、`ONESHOT` 没关线、
   下半部跑完没开线、泵空转、clk 无 ops 却假报频率、clk 无 ops 却静默接受设频、
   clk 无 ops 却假报取整、clk 板级设频没派发、clk 不平衡没记账、clk 句柄未复用、
   clk devm 登记泄漏、缺 `[CLK] PASS`、
   掩码无指针也接受、required mask 凭空出现、掩码 0 被接受、掩码没记到设备上、
   required mask 低于 32 位、and_coherent 失败却改了掩码、段长默认值丢失、
   devm 池没登记、普通 destroy 强收、devm 登记泄漏、卸载没强收活跃块、
   强收的块没退回板级、缺 `[DMAMASK] PASS`、
   sysfs 同名不拒、sysfs 空指针放行、sysfs 超长名截断、sysfs 组前缀丢失、
   sysfs 重复组放行、sysfs 建组失败留下半个接口、sysfs 摘组带走别人的属性、
   sysfs 只读属性可写、sysfs 只写属性可读、sysfs 缺 store 静默成功、
   sysfs emit 不按页截断、sysfs emit_at 越界照写、sysfs streq 多吃一个换行、
   sysfs devm 登记泄漏、sysfs 遗留属性不计数、sysfs 卸载后仍可达、
   缺 `[SYSFS] PASS`、
   debugfs 重名目录照建、debugfs 父前缀丢失、debugfs 外来句柄照用、
   debugfs 父非目录照建、debugfs 空值指针放行、debugfs u32 格式错、
   debugfs u64 截成 32 位、debugfs x32 不补零、debugfs bool 读非 Y/N、
   debugfs `0x` 前缀丢失、debugfs 溢出放行、debugfs 非法值放行、
   debugfs bool 清错、debugfs 目录可读、debugfs remove 不递归、
   debugfs 外来句柄不计数、debugfs stats 不记、缺 `[DBGFS] PASS`、
   dmaengine 无引擎照发通道、同通道发两次、cookie 不从 1 起、提交后不在途、
   完成不报、memcpy 没搬字节、在途残留量凭空出现、sg 段互相覆盖、队列满静默丢、
   terminate 不停引擎、terminate 留队列、被丢 cookie 报 COMPLETE、start 失败仍
   在途、失败描述符不回收也不记账、描述符表越界、表满不记账、terminate 漏回收
   预好描述符、注销不清账、注销后照发通道、缺 `[DMAENG] PASS`、
   i2c 阈值没到器件（只改缓存）、SMBus 读丢值、缺 `[I2C] PASS`、
   iommu 无 ops 却造出域、iommu 未对齐 iova 放行、iommu 半撤报成整撤、
   释放域后映射还在、iommu 页表与账本不一致、缺 `[IOMMU] PASS`、
   ldrvfs 根列表少一项、ldrvfs 合成目录报成文件、ldrvfs 没从登记表列设备、
   ldrvfs 已注销设备仍可见、ldrvfs stat 不报目录、ldrvfs 探针设备不可见、
   ldrvfs 属性漏列、ldrvfs 属性报成目录、ldrvfs 读没到 show、
   ldrvfs 读长度不是渲染页、ldrvfs 写没到 store、ldrvfs store 收到换行、
   ldrvfs 读回编造旧值、ldrvfs 只读属性接受写、ldrvfs 不存在的属性被编出来、
   ldrvfs 目录被 open 成文件、ldrvfs debugfs 子目录列两次、
   ldrvfs debugfs 值报成目录、ldrvfs debugfs 写没解码、ldrvfs debugfs 读回陈旧、
   ldrvfs 未知 debugfs 键被编出来、ldrvfs 摘掉的设备仍可见、缺 `[LDRVFS] PASS`、
   关档日志里漏进 `[LDRVFS]` 行、
   缺 `[IRQSHARE]`/`[IRQTHREAD] PASS`）必须各自被抓到
   —— 判据退化了要当场暴露。

它登记为 `ci_gate` 的 `ldrv` 项。

另有 **`tools/hw_decoupling_gate.py`**（`ci_gate` 的 `hw-decoupling` 项）盯的是
"芯片驱动有没有住进内核核心"：注释/字符串剥掉后 `kernelsrc/src` + `kernelsrc/include`
不许出现芯片标识符；内核核心不许反向 `#include` 板级头；提到
`ARKRTOS_USE_LINUX_DRV` 的 example 必须真的把 `board/<b>/` 下定义了钩子的源文件编进
`SRCS_C`。脚本自带 9 组合成样本自检（该抓的抓、不该抓的不抓），抓不到就判红。
控制台的五个函数与可选 `reboot` 只在 `arkrtos_hal.h` 的板级层声明一次，各板
`arkrtos_board.h` 只留自己的扩展 —— 内核核心因此一个板级头都不 include。

## 8 踩过的坑（都是真坑，不是想象）

1. **`compatible` 按逗号切分** → 永远匹配不上；宿主用例抓的（§4.1）。
2. **写 0x24（DR_SET）** → QEMU 数据中止；窗口只有 0x20 字节，这一代没有该寄存器（§3）。
3. **`get` 读 PSR** → 仿真恒 0 的假绿；改读 DR 并写明代价（§3.1）。
4. **`MAX_CHIP = 4`** → 第 5 路控制器 `-ENOSPC`；一颗 i.MX6UL 就有 5 路，改成 8。
5. **`platform_device_register` 用 `pdev->name` 覆盖 `dev.init_name`** → 5 个控制器
   都叫 `imx6ul-gpio`，读数分不清是谁；改为仅在 `init_name` 为空时回填。
6. **`mxc_gpio_get_direction` 语义反了** → chip 回调约定 1=输入、0=输出，原实现反着
   返回；订正为 `(GDIR & BIT) ? 0 : 1`。
7. **`%08lx` 原样输出** → 格式化器重写，支持 `0`/`-` 标志与十进制宽度（`%08d` 的
   `-5` → `-0000005`）。
8. **regmap 探针用 DR 读回** → QEMU 的 `imx.gpio` 读 DR 会按 GDIR 混算 PSR（输入脚读回
   pad 状态），写进去的 bit 读不回来；改用 GDIR（纯状态寄存器）当被测寄存器，并在用例
   代码里写明原因（§4.4 / §6）。
9. **GIC 使能只写 word 0** → 所有 INTID ≥ 32 的线（GPIO 合并中断在 98..108）从来没被
   真正使能过。症状极具欺骗性：`arkrtos_irq_dispatch(98)` 单独调能跑，整机永远不进来。
   `GICD_ISENABLER`/`IGROUPR`/`ICENABLER`/`ISPENDR` 都是**每 32 条一个字**，按
   `INTID/32` 索引（§4.21）。
10. **`[IRQ] handled` 拿绝对值当判据** → GPIO 演示经 `generic_handle_irq` 也记 handled，
    绝对值从 4 变 8，判据当场红。改为**相对入口基线**（`hdelta=`）；仪器不该因为多了
    一个常驻消费者就判驱动泄漏（§6）。
11. **级联父线的 desc 与父控制器都没还** → 宿主用例末尾 `arkrtos_irq_reset()` 以
    `-5`（STATE）拒绝，报错点离真正的漏点隔了一个用例。两处都补：裸父线的临时 desc
    在摘处理器时还回池子、假父控制器显式 `arkrtos_irq_chip_unregister()`；同时
    `arkrtos_ldrv_reset()` 把中断申请表一起复位（有活 action 时守卫拒绝）。

## 9 边界与后续

- **仿真边界**：QEMU 的 `imx.gpio` 只有 0x20 字节窗口、没有 DR_SET、不回灌 PSR；
  它的线路中断只在 **GDIR=1** 时评估（与真硅的「输入才上报」相反），所以演示用
  `gpio_direction_output(pin, 0)` 当片上电平源（§4.21）。这些是实测事实，门禁按它们
  判；真机上要再核一遍 DR 读回、`direction_input` 的中断路径与边沿触发。
- **已落地的控制器与客户端**：`gpio-mxc`（§3）、`i2c-imx`+`tmp105`（§4.17）、
  `imx-ecspi`+`spi-nor-lite`（§4.20）、GPIO 中断链（§4.21）与**第二块板子的**
  `drvgpio_stm32`（§4.22）是当前这批，说明"Linux 写法能落地、且不是只对一种控制器
  形状成立"；每加一条总线只需补对应 shim（`i2c_adapter`/`spi_controller`），框架与
  驱动都不改。uart 与其余 SoC 驱动仍在 `docs/欠账盘点.md` 里单列。
- **STM32F427 驱动的证据只到"宿主全链 + Cortex-M4 编译"**（§4.22）：本板没有开
  `ARKRTOS_USE_LINUX_DRV`（那个开关要求 `ARKRTOS_USE_IRQ=1`，而该 port 还没有中断
  控制器的 bring-up），所以它的 `probe()` 现在没有量产路径会调到；真板上板要补
  NVIC 向量表与 `arkrtos_irq_chip_register()`、SYSCFG 时钟、边沿型实测。
- **SPI 只支持 8 位字宽**：`bits_per_word_mask = SPI_BPW_MASK(8)`，16 位请求在设备
  登记/段校验处就被 `-EOPNOTSUPP` 挡掉——1 MiB NOR 与 tmp105 这类器件用不到 16 位，
  按"最小可信面"砍掉，等有 16 位器件再补（补时只需在板级按 `bits_per_word` 分派）。
- **GPIO 中断只验电平链**：QEMU 的 `imx.gpio` 没有可编程的电平跳变源，边沿型
  （`EDGE_SEL` + `handle_edge_irq`）只在宿主用例里验语义，上板再验；没有 `pinctrl`
  的唤醒配置（`irq_set_wake`）、没有 per-line 优先级与亲和性（§4.21）。
- **中断域只有线性一种**：`size ≤ 64`、没有 `xlate`/phandle、没有域树；`irq_domain_remove()`
  返回 `int`（注销失败必须看得见）。desc 表 192 条是定长池，裸父线的临时 desc 在摘
  处理器时回收 —— 反复加载/卸载控制器不会耗尽（§4.21）。
- **`spi-nor-lite` 不是 MTD**：它只做 `jedec_id`/`status`/`partname` 三个只读属性，
  没有擦写、没有坏块、没有 `/dev/mtd*`——目的是验证"SPI 客户端经总线框架真的换到
  了字节"，不是替代 MTD 子系统。要 MTD 得先有 `mtd_info` 抽象，本层不欠这个。
- **`spi_async` 目前等价于 `spi_sync`**：消息泵是同步驱动的，回调在传输完成后
  立即调用；真要异步得引入完成队列与中断收尾，等 dmaengine/中断链路补齐再说，
  驱动侧按 Linux 语义调用两者都不会错。
- **SPI 的 QEMU 六条仿真边界**（§4.20，均实测，非猜测）：①EN=0 时 `imx_spi` 丢
  TXDATA 写；②RX FIFO 每字节一个 32 位 word，必须逐字节排空；③`JEDEC_READ` 返回
  6 字节而非 3；④`RDSR` 进入连续读循环，CS 只能靠 `m25p80_cs(false)` 退出，而
  QEMU 未连 cs gpio ⇒ 每条 RDSR 都是"最后一次"，probe 只读 RDID、`status` 排到
  demo 最后；⑤`imx_spi` 的 `set_cs` 只被框架记账、不改器件状态；⑥m25p80 只支持
  8 位。真机上①②⑤⑥照旧成立，③④是模型差异，上板要按真实器件时序复测。
- **LA64**：设备树将来若开 `ARKRTOS_USE_FDT`，可由一个桥把解析出的 blob 填成同一张
  C 表，驱动一行不改；本层不依赖它。
- **`gpio-hog` 是属性而不是子节点**：静态表没有子节点遍历，所以一条 hog 只能挂在
  控制器节点上、且以"组"的形式给出；Linux 的 `gpio-hog { gpios = <...>; line-name = ...; }`
  子节点形状在开 FDT 之前不复刻（语义一致：申请 + 锁方向 + 可选 `line-name` 没有对应
  消费者 API，驱动的确用不到）。
- **`devm_*` 只回收内存与 MMIO 登记**，没有 `devm_add_action` 之类通用析构链。
- **`sysfs` 的 VFS 层只做了 `/sys` 一个挂载点**（§4.19，`ARKRTOS_USE_LDRVFS`）：
  `devices/<dev>/<attr>` 与 `kernel/debug/<key>` 两条路径、读走 `show` 写走
  `store`、现读现生成。**没做**：`inode`/目录项缓存、`poll()`/`mmap`、
  `bin_attribute`、`is_visible()`、`/sys/class` 与 `/sys/bus` 的符号链接、权限位与
  属主、`uevent`。要复刻这些得先有 inode 层，届时把"按名找属性"换成"按 inode
  找属性"，语义层不用改。
