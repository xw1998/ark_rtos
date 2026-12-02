# Linux driver source-level port (shim): building Linux-style drivers unchanged on Ark RTOS

**[简体中文](Linux驱动源码级移植-shim.md) | English([Linux驱动源码级移植-shim.en.md](Linux驱动源码级移植-shim.en.md))**

*Condensed English edition. The Chinese page is normative; no new claims or readouts
are introduced here.*

## 0 In one sentence

Source code written the **Linux driver** way (`platform_driver` + `probe()` +
`gpio_chip` + `readl/writel` + `of_*` + `devm_*`) compiles, registers and runs
unchanged on Ark RTOS. The first driver is i.MX6UL `gpio-mxc` (5 controllers,
160 lines), and it reaches `[LDRV] PASS` under QEMU.

**Boundary up front:** this is **source-level** compatibility — the driver is
recompiled into this image. There is **no `.ko` loading** and no ELF relocation
(Ark has its own ABI; `.ko` is explicitly out of scope).

## 1 Why this layer exists

The route decision was "Ark has its own ABI, `.ko` is out of scope", which leaves
one viable path for "100% Linux drivers": **source-level porting**. A Linux
driver source should only need board wiring changes (which address, which line),
not driver-body changes. What a driver actually needs from the kernel is:

| Driver needs | Linux name | Ark approach |
|---|---|---|
| Where devices come from | `platform_device` + device tree | static C table (`device_node` + `ARK_LDRV_PROP_U32`) |
| How they match | `of_match_table` / name | same, compatible first, name fallback |
| Allocate freely, free on failure | `devm_kzalloc` / devres | 8-entry devres table + reverse unwind on probe failure |
| Register access | `readl` / `writel` | direct physical access (A7 MMIO identity map) |
| GPIO numbering and accounting | gpiolib (`gpio_chip` + `gpio_request`) | 8-slot chip table + 256-line bitmap |
| Logging | `dev_err` / `printk` | minimal formatter (`%08x`, `%08lx`, `%-8s`) |
| Clocks | `clk_get` / `clk_prepare_enable` / `clk_get_rate` | handle and depth here, rate and gating on the board (see 4.11) |
| Attribute tables | `DEVICE_ATTR_RW` / `sysfs_create_group` / `sysfs_emit` | registry + group prefix + dispatch by name; no VFS (see 4.13) |
| Debug value tables | `debugfs_create_u32` / `debugfs_create_bool` / `debugfs_remove` | value-pointer registry + per-width read/write by name; no file_operations (see 4.15) |
| Transfer engine | `dma_request_chan` / `dmaengine_submit` / `dmaengine_terminate_*` | descriptors, cookies, queue and callbacks in the core; registers and cache upkeep on board ops (see 4.16) |
| I2C bus | `i2c_add_adapter` / `i2c_transfer` / `i2c_smbus_*` | adapter/client/driver tables and the SMBus helpers in the core; register timing on the board's `master_xfer` (see 4.17) |
| IOMMU | `iommu_domain_alloc` / `iommu_map` / `iommu_attach_device` | domains/device bindings/mapping ledger and validation in the core; page tables and TLB on board ops (see 4.18) |
| GPIO interrupts | `gpiochip_irqchip_add` / `gpio_to_irq` / `irq_set_chained_handler_and_data` | linear `irq_domain` + `irq_chip` + flow handlers + chaining in the core; ICR/IMR/ISR bit layout on the board (see 4.21) |
| Wake source / affinity | `enable_irq_wake` / `irq_set_wake` / `irq_set_affinity_hint` | refcounting and single-core judgement in the core; the controller refuses "no wake path"; no PM subsystem (see 4.23) |

## 2 Composition

```
kernelsrc/linuxshim/include/linux/      27 thin headers, all self-written (no Linux source)
    types.h errno.h kernel.h io.h printk.h slab.h of.h device.h
    platform_device.h module.h clk.h gpio.h gpio/driver.h gpio/consumer.h
    interrupt.h irq.h irqdomain.h regmap.h pinctrl/consumer.h dma-mapping.h
    sysfs.h debugfs.h dmaengine.h i2c.h iommu.h spi.h cpumask.h
kernelsrc/include/arkrtos_ldrv.h        Ark-side ledger and entry points
kernelsrc/src/arkrtos_ldrv.c            ~8900 lines: arena/devres/DT/platform/gpiolib/gpiod/regmap/pinctrl/dma/clk/irq (incl. the linear domain and chaining)/printf/sysfs/debugfs/dmaengine/i2c/iommu/spi
board/imx6ull_100ask/drvgpio_mxc.c      first Linux-style driver: i.MX6UL GPIO1..5 (board-level, incl. `irq_chip` and the chained handler)
board/imx6ull_100ask/drvgpiokey.c       GPIO key client (`ark,gpio-key`; `gpiod_get` -> `request_irq`; board-level)
board/imx6ull_100ask/drvi2c_imx.c       i.MX6UL I2C1 controller driver (polled, board-level)
board/imx6ull_100ask/drvtmp105.c        TMP105 temperature client (sysfs attributes, board-level)
board/imx6ull_100ask/drvspi_imx.c       i.MX6UL ECSPI4 controller driver (polled, board-level)
board/imx6ull_100ask/drvspiflash.c      `spi-nor-lite` client (three read-only attributes, board-level)
```

**Why the chip driver is not under `kernelsrc/src/`**: every example Makefile picks up
sources with `$(wildcard kernelsrc/src/*.c)`, so keeping it in the kernel core would mean
every image compiles in this chip's register offsets, line count and compatible strings.
The driver therefore lives under `board/<chip>/` and the kernel keeps only a contract hook
declared in `arkrtos_ldrv.h`:

```c
int arkrtos_ldrv_register_builtin_drivers(void);   /* implemented by a board file */
```

`arkrtos_ldrv.c` calls that single function and never names a chip. Porting to another
SoC means copying `board/imx6ull_100ask/drvgpio_mxc.c`, editing the register layout and
adding one line to the board Makefile's `SRCS_C` — the kernel does not change. The hook
deliberately has **no weak default**: a missing driver must be a link error, not a silent
`0 drivers` green. Gate `hw-decoupling` pins all three properties.

`module_platform_driver(x)` expands to a named registration function
`arkrtos_ldrv_module_##x()` that `arkrtos_ldrv_init()`'s explicit table calls —
"writing `module_platform_driver` gets you registered" still holds at source
level; only the registration point moved from a linker section to a table.

## 3 The first driver: i.MX6UL GPIO (and a real register-map correction)

The first version implemented output through the bit-band alias registers
`DR_SET/DR_CLEAR/DR_TOGGLE` (0x24/0x28/0x2C). Under QEMU that is a data abort:

```
[A7 FATAL] dabt pc=80002260 ... far=0209C024 fsr=0808
```

Root cause was established with evidence, not guesswork: QEMU monitor
`info mtree -f` shows the `imx.gpio` window is only **0x20 bytes**
(`000000000209c000-000000000209c01f`), and the i.MX6UL/6ULL reference manual shows
this GPIO generation has **only 8 registers** — `DR GDIR PSR ICR1 ICR2 IMR ISR
EDGE_SEL`. **There is no DR_SET** (that belongs to i.MX8-class SoCs). Output was
switched to **DR read-modify-write**, matching Linux `gpio-mxc.c`'s
`mxc_gpio_set()`.

### 3.1 PSR does not read back: a measured emulation boundary

Linux's `mxc_gpio_get()` reads PSR. Measured: QEMU's `imx.gpio` model does **not**
feed internal output back into PSR — after `GDIR=0x20`, `DR=0x20`, PSR stays 0.
Copying Linux would give a readout that is always 0 in emulation. Per RM 32.5.1
the **DR read is direction-dependent** (output reads back the written value, input
reads the pad = PSR), so Ark's `get` reads **DR**: equivalent on silicon,
verifiable in emulation. The cost (you cannot see an external pull-against on an
output) is written in the driver comment.

## 4 Covered API and explicit non-goals

**Provided:** `platform_device_register/unregister`, `platform_driver_register/
unregister`, `platform_get_resource`, `platform_get_irq`,
`devm_ioremap_resource`/`devm_platform_ioremap_resource`, `devm_kzalloc`/
`devm_kfree`/`devres_release_all`, `kmalloc/kzalloc/kfree`, `of_property_read_u32
(_index)`/`of_property_read_bool`/`of_match_device`/`of_node_full_name`,
`request_irq`/`request_threaded_irq`/`free_irq`/`enable_irq`/`disable_irq(_nosync)`/
`irq_is_requested`/`devm_request_irq`/`devm_request_threaded_irq`, the **generic irq layer** `irq_chip`/`irq_data`/`irq_desc`/`irq_set_chip_and_handler`/`irq_set_chip_data`/
`irq_get_irq_data`/`irq_set_irq_type`/`generic_handle_irq`/`handle_level_irq`/
`handle_edge_irq`/`handle_simple_irq`/`irq_set_chained_handler_and_data`/
`chained_irq_enter`/`chained_irq_exit`, the **linear interrupt domain**
`irq_domain_add_linear`/`irq_domain_remove`/`irq_create_mapping`/`irq_find_mapping`,
and the **gpio interrupt** wrappers `gpiochip_irqchip_add`/
`gpiochip_set_chained_irqchip`/`gpiochip_irqchip_remove`/`gpiochip_get_data` (see 4.21), **shared lines**
(`IRQF_SHARED`; the action chain is fanned out in this layer) and **threaded
handlers** (`IRQF_ONESHOT`; the hard handler only queues, the board pumps the
thread side — see 4.8), all on the `ARKRTOS_USE_IRQ` kernel interrupt core (see 4.2),
`gpiochip_add_data`/`gpiochip_remove`/`gpiochip_get_base`, `gpio_request/free/
direction_input/direction_output/get_value/set_value/get_direction/to_irq/
is_valid/export(_cansleep)`, the **descriptor API** `gpiod_get/get_index/
get_optional/get_index_optional`, `gpiod_put`, `devm_gpiod_get(...)`,
`devm_gpiod_put`, `gpiod_direction_input/output`, `gpiod_get_value(_cansleep)`/
`gpiod_get_raw_value(_cansleep)`, `gpiod_set_value(_cansleep)`/
`gpiod_set_raw_value(_cansleep)`, `gpiod_to_irq`/`gpiod_is_active_low`/
`gpiod_cansleep`/`gpiod_count`, the **descriptor array** `gpiod_get_array`/
`gpiod_put_array`/`devm_gpiod_get_array`/`devm_gpiod_put_array`, **hardware
debounce** `gpiod_set_debounce` (board hook, `-ENOTSUP` without one), **`gpio-hog`**
(controller-node properties; `gpiochip_add_data` requests and locks the lines at
registration, see 4.7), the **register map** `regmap_init_mmio`/
`devm_regmap_init_mmio`/`regmap_exit`/`regmap_read`/`regmap_write`/
`regmap_update_bits`/`regmap_bulk_read`/`regmap_bulk_write` (see 4.4),
**pinctrl state selection** `pinctrl_get`/`devm_pinctrl_get`/`pinctrl_put`/
`devm_pinctrl_put`/`pinctrl_lookup_state`/`pinctrl_select_state` (see 4.5),
**DMA mapping** `dma_alloc_coherent`/`dma_free_coherent`/`dma_map_single`/
`dma_unmap_single`/`dma_sync_single_for_{cpu,device}`/`dma_mapping_error`/
`dmam_alloc_coherent`/`dmam_free_coherent`/`dma_set_mask`/`dma_set_coherent_mask`/
`dma_set_mask_and_coherent`/`dma_get_required_mask`/`dma_max_mapping_size`/
`dma_get_max_seg_size`,
the **scatterlist multi-segment mapping** `sg_init_table`/`sg_init_one`/
`sg_set_buf`/`sg_next`/`sg_nents`/`sg_virt`/`sg_is_last`/`for_each_sg`/
`dma_map_sg`/`dma_unmap_sg`/`dma_sync_sg_for_{cpu,device}` (see 4.6/4.9),
the **fixed-size block pool** `dma_pool_create`/`dma_pool_alloc`/`dma_pool_free`/
`dma_pool_destroy` and its devm form `dmam_pool_create`/`dmam_pool_destroy`
(blocks still come from the board's `alloc_coherent`, see 4.10; masks and the
devm teardown are in 4.12),
the **clock API** `clk_get`/`devm_clk_get`/`devm_clk_get_optional`/`clk_put`/
`clk_prepare`/`clk_unprepare`/`clk_enable`/`clk_disable`/`clk_prepare_enable`/
`clk_disable_unprepare`/`clk_is_enabled`/`clk_get_rate`/`clk_set_rate`/
`clk_round_rate`/`clk_get_name` (handle and depth here, rate and gating on the
board, see 4.11),
`printk`/`pr_*`/`dev_*`,
`readl/writel/readb/writeb/setbits_le32/clrbits_le32`.

**Explicit non-goals:** `.ko` loading / ELF relocation; **irq-domain trees** in
the interrupt subsystem (`irq_domain_add_tree`/`add_nomap`/`irq_domain_xlate_*`:
without a phandle there is no translation input), interrupt **priority
inheritance**, **real multi-core affinity** (single core only checks for CPU0,
see 4.23), and the power/wake **hardware** semantics of `irq_set_wake`
(accounting and callbacks live in the layer; GPC/pinmux wake configuration is
board business and this kernel has no PM subsystem); only the
**linear domain** plus chaining is implemented (see 4.21). `gpio_to_irq` on a
controller with no irqchip returns `-ENOSYS` and never guesses a number;
**this layer creates no threads** — scheduling a threaded bottom half is a board
decision, the pump is called from the board (see 4.8);
IOMMU's **page-table and TLB side** (domains, device binding, the mapping
ledger and validation exist in the core, see 4.18), and dmaengine's **controller
driver**
(registers, channel mapping and cache upkeep belong to the board; the framework
layer exists, see 4.16) — multi-segment mapping exists, see 4.9, the fixed-size
pool is 4.10; **no
`struct page` means no `sg_page`/`sg_set_page`/`sg_phys`**, and no
adjacent-segment merging (nents is returned verbatim); the pinctrl **driver
side** (`pinctrl_register`/`pinctrl_desc`/`pinctrl_map` tables, which belong to the
board and a specific IOMUX — the core only provides consumer semantics, see 4.5);
regmap's
register cache (regcache), `regmap_field`/`regmap_irq`/`regmap_bus`, I2C/SPI
backends, `regmap_read_poll_timeout` (see 4.4); power management; `sysfs` only
for the **semantics of the attribute table** (registry, groups, dispatch, emit)
and `debugfs` only for the **registration and read/write of values and
directories**, neither being a filesystem — no inodes, dentries, `poll()`,
`bin_attribute`, `is_visible()` or `file_operations` (see 4.13 / 4.15);
phandle / child-node traversal (1-cell `of_property_read_u32`
only); dynamic heap growth (a fixed 4 KB link-time arena, non-sleeping, `GFP_*`
ignored).

### 4.1 compatible is a single string, not a list

`struct device_node` has one `const char *compatible` and cannot express Linux's
prioritised compatible list. The first version split on commas and compared "any
item equal", so `"fsl,imx6ul-gpio"` became `"fsl"` and `"imx6ul-gpio"` and **never
matched** — the comma is the `vendor,device` separator, not a list separator. The
host test caught it (it did not surface on target because the platform device name
happened to equal the driver name, exercising the name fallback). Fixed to **whole
string exact compare**; to match several compatibles, write several `of_device_id`
entries in the driver and let the board fill the highest-priority one.

### 4.2 Interrupts go through the kernel interrupt core, not a private shim table

The `request_irq` family does **not** keep its own table: it attaches lines to the
kernel's `arkrtos_irq_*` core (`kernelsrc/include/arkrtos_irq.h`), which finds the
chip, calls the handler and acknowledges. Reasons: there is exactly **one answer
per line** (otherwise the port entry point would have to know the shim exists, and
the dependency runs backwards); the **controller is a hardware fact** (the A7 port
registers the GIC as an `arkrtos_irq_chip_t` with `base=0`, `lines=160`); a
**16-slot credential table** keyed on `(irq, dev_id)` reproduces Linux pairing
semantics (`free_irq` with a mismatched `dev_id` returns silently); shared lines
keep **one ledger entry plus a fan-out adapter**, threaded handlers keep an
action-identity queue (4.8). Both what is accepted and what is refused are stated
rather than guessed: mixing exclusive and `IRQF_SHARED` actions on one line →
`-EBUSY`, a second action with the same `dev_id` → `-EBUSY`, `IRQF_ONESHOT`
without `thread_fn` (a masked line with nothing to unmask it) → `-EINVAL`,
`thread_fn` without `IRQF_ONESHOT` (it would re-enter forever) → `-EINVAL`, both
handlers NULL → `-EINVAL`, out-of-range line → `-ERANGE`, no controller →
`-ENODEV` — instead of degrading to "treat it as a private line".
`devm_request_irq` uses a
**separate** `res_irq[]` table because `res[]` entries are `kfree`d while an IRQ
needs `free_irq(irq, dev_id)`, and release order is **detach first, free memory
second**. `ARKRTOS_USE_LINUX_DRV=1` forces `ARKRTOS_USE_IRQ=1` via a compile-time
`#error` and a Kconfig `depends on` — without the ledger `request_irq` would only
have `-ENOSYS`, i.e. the interface without the semantics.

Measured: kernel side `[IRQ] PASS` with `dispatches=5 handled=4 unclaimed=1`, plus
`[IRQSHARE] PASS` (one real GIC injection wakes both actions; `after_one=1`
`after_all=0`) and `[IRQTHREAD] PASS` (the bottom half never ran in IRQ context,
`masked=1` while queued, `masked_after=0` after the pump); the host test exercises
request/pairing/nesting/auto-unwind/stats/shared fan-out/threaded queueing. Note the hardware
fact that **GICv2 SGIs are RAO/WI** (always enabled; software cannot mask them),
so masking semantics are verified on a fake controller in the host test rather
than on target.

### 4.3 gpiod descriptors: two cells `<num, flags>`, no phandle

Drivers since Linux 4.5 should use `gpiod_*`: hold a descriptor; direction,
level and active-low travel with it, and the driver never touches global
numbers. Ark's MCU profile has no FDT and no phandle, so the `gpios` property
convention is **two cells per descriptor**:

```
<global number, flags>      flags 0 = active high, 1 = active low (same value as Linux GPIO_ACTIVE_LOW)
```

`con_id == NULL` reads `gpios`; `"reset"` reads `reset-gpios` (a name that
overflows 32 bytes returns `-EINVAL`). The shape is still Linux's
`<controller offset flags>` triple semantics — the first two cells are simply
compressed into one global number, so **with no phandle dereference there is no
"driver got the wrong node" class of bug**.

Hard rules:

- **Shared chip table and request ledger with `gpio_*`**: one line cannot be
  taken by `gpio_request` and `gpiod_get` separately — the second gets `-EBUSY`;
  after `gpiod_put`, `stats.requests` must return to 0.
- **Active-low lives on the descriptor, not in the driver**: on an active-low
  line `gpiod_direction_output(d, 0)` produces **raw=1**; `gpiod_get_value()`
  returns the logical value (`active_low ? !raw : !!raw`) while
  `gpiod_get_raw_value()` returns the physical level. Inverted, the driver would
  think a relay is energised while it is actually released.
- **`devm_gpiod_get` uses a third table** (`res_gpiod[4]` in `struct device`):
  `res[]` frees with `kfree`, `res_irq[]` with `free_irq`, gpiod with
  `gpiod_put` (which calls `gpio_free`). Release order is **gpiod → irq →
  kfree**: a gpiod `free` callback may reach the interrupt ledger and driver
  context, so both must precede the heap free.
- **No faked hardware semantics**: there is no open-drain path;
  `GPIOD_OUT_*_OPEN_DRAIN` is equivalent to the plain output and the header says
  so; `gpiod_cansleep()` is always 0; `gpiod_to_irq()` resolves through the
  descriptor's own chip and returns `-ENOSYS` only when that chip has no
  `to_irq` — it never guesses a number.
- **Deterministic errnos**: missing `of_node` / property / index → `-ENOENT`;
  number outside a registered chip → `-ENODEV`; descriptor pool exhausted →
  `-ENOMEM`; invalid flags → `-EINVAL`; released descriptor → `-EBADF` (hence
  `EBADF 9` was added to `errno.h`).

### 4.4 regmap: MMIO-only "base + address policy + value width"

`regmap_init_mmio(dev, base, cfg)` / `devm_regmap_init_mmio`; the base is passed
in by the driver and the layer knows no chip, so a new SoC changes only the base.

- **`reg_bits` accepts 32 only**: an MMIO register address is a **byte offset**;
  8/16-bit address buses are meaningless here, anything else is `-EINVAL`.
  `val_bits` accepts 8/16/32 (`readb/readw/readl`).
- **`reg_stride`** 0 means 1; byte offset = `reg × stride`, same as Linux
  (consecutive 32-bit registers need `reg_stride = 4`).
- **`max_register` is checked against the register number** (not the byte
  offset), out of range -> `-EIO`; 0 means unbounded.
- **`read_flag_mask`/`write_flag_mask` are OR'd into the register address**,
  matching Linux MMIO semantics.
- **Access filters**: `readable_reg`/`writeable_reg` returning false -> `-EIO`.
- **No register cache**: `volatile_reg`/`precious_reg` are accepted but unused —
  every read hits real hardware, always semantically right, only slower.
- **`regmap_update_bits`** reads, changes only masked bits, and **skips the write
  when the value is unchanged**.
- **`regmap_bulk_read/write`** go register by register through
  `regmap_read/write`, packed by `val_bits` (`u8[]`/`u16[]`/`u32[]`), reg +1 per
  element (times stride).
- **`devm_regmap_init_mmio` reuses `dev->res[]`**: `regmap_exit()` is exactly
  `kfree(map)`, so no fourth table; table full -> `-ENOMEM`.
- **Not done**: regcache, `regmap_field`/`regmap_irq`/`regmap_bus`, I2C/SPI
  backends, `regmap_read_poll_timeout`.

### 4.5 pinctrl: state names + a board-level apply callback

```c
struct pinctrl;                       /* opaque: a table of "state names" */
struct pinctrl_state;                 /* one name, compared, never parsed */
struct pinctrl *pinctrl_get(struct device *dev);
struct pinctrl *devm_pinctrl_get(struct device *dev);
void pinctrl_put(struct pinctrl *p);
void devm_pinctrl_put(struct pinctrl *p);
struct pinctrl_state *pinctrl_lookup_state(struct pinctrl *p, const char *name);
int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *state);
```

- **State selection only**: `pinctrl-names` is a NUL-separated blob
  (`"default\0sleep\0"`); this layer splits it into at most four states (more is
  `-E2BIG`). Names point into the static `device_node` property and are not
  copied — same lifetime as `compatible`, so no new free site.
- **The board writes the IOMUX**: `pinctrl_select_state()` hands the name to a
  board hook `int (*)(struct device *, const char *state)`
  (`arkrtos_ldrv_pinctrl_set_apply(fn)`, `fn=NULL` unregisters). The core knows
  no register offset; a new SoC only swaps the board apply.
- **No board hook -> `-ENOTSUP` (not 0)**: pretending success would let a driver
  believe pins are muxed while they are still at reset default — exactly the
  silent failure an aviation-grade RTOS must not tolerate. Returning "OK" here
  is deliberately avoided.
- **Edges**: missing `of_node` or no `pinctrl-names` -> `-ENOENT`; malformed
  (empty name / missing trailing NUL) -> `-EINVAL`; unknown state -> `-ENODEV`;
  a `state` from another handle -> `-EINVAL`.
- **devm reuses `dev->res[]`**: the release action for a `devm_pinctrl_get` entry
  is just `kfree(p)`, the same table as regmap; an explicit `devm_pinctrl_put()`
  must **remove** its own entry or `devres_release_all` would double-free.
- **Not done**: the pinctrl driver side (`pinctrl_register`/`pinctrl_desc`/
  `pinctrl_map` tables), `pinctrl_gpio_*`, `pinctrl_force_*`, and resolving state
  names into pinmux groups/functions.

### 4.6 DMA: API surface + dispatch, allocation and cache upkeep on the board

(The transfer-engine framework is 4.16; this section is single-address mapping
and allocation.)

```c
void *dma_alloc_coherent(struct device *dev, arkrtos_uptr_t size,
                         dma_addr_t *dma_handle, u32 gfp);
dma_addr_t dma_map_single(struct device *dev, void *cpu_addr,
                          arkrtos_uptr_t size, enum dma_data_direction dir);
void dma_sync_single_for_device(...);   /* CPU wrote: clean */
void dma_sync_single_for_cpu(...);      /* device wrote: invalidate */
int  dma_mapping_error(struct device *dev, dma_addr_t addr);
```

- **The core makes no address or cache assumption**: allocating memory, computing
  a bus address, and cache clean/invalidate all come from the board's
  `struct arkrtos_ldrv_dma_ops` (`arkrtos_ldrv_dma_set_ops()`). Those depend on
  the architecture (caches on or off, identity mapping or not, line size), which
  the core does not know; a new SoC only swaps the board ops.
- **No board ops -> loud failure**: `dma_alloc_coherent()` returns NULL with
  `*dma_handle = DMA_MAPPING_ERROR`; `dma_map_single()` returns
  `DMA_MAPPING_ERROR` and `dma_mapping_error()` is true. A driver's Linux-style
  `if (!buf) return -ENOMEM;` then exits. **Why not default identity mapping with
  empty flush**: the layer cannot know whether the memory is cacheable, and
  guessing wrong silently corrupts data (device sees a stale line, CPU sees an old
  value) — unacceptable for an aviation-grade RTOS.
- **Validation**: `size == 0`, `cpu_addr == NULL`, `dev == NULL`, `DMA_NONE` or an
  invalid direction all fail the map; `unmap`/`sync` only dispatch when the
  direction is valid and the address is not the sentinel.
- **`dmam_alloc_coherent` uses the device's own DMA table** (2 entries, release
  action `dma_free_coherent`): a full table returns the freshly allocated block to
  the board and returns NULL (no leak); an explicit `dmam_free_coherent()` removes
  its entry so `release_all` cannot double-free.
- **`dma_set_mask`/`dma_set_coherent_mask`/`dma_set_mask_and_coherent`** store the
  mask **on the device** (`dma_mask` pointer + `coherent_dma_mask`); a device with
  no `dma_mask` pointer gets `-EIO` (the Linux reading: not a bad argument, but
  "this device has no address width to negotiate"), a zero mask gets `-EINVAL`.
  `dma_get_required_mask()` reads back what was stored and never drops below 32
  bits (see 4.12).
- **Not done**: IOMMU. `sg_page`/`sg_set_page`/`sg_phys` are absent
  too — there is no `struct page` in this layer (multi-segment mapping is in 4.9,
  the fixed-size pool in 4.10, masks and the devm pool in 4.12).

### 4.7 The three gpiod extras: arrays, hardware debounce, gpio-hog

```c
struct gpio_descs {                 /* desc[] is a flexible array, one kmalloc */
    unsigned int      ndescs;
    struct gpio_desc *desc[];
};
struct gpio_descs *gpiod_get_array(struct device *dev, const char *con_id,
                                   enum gpiod_flags flags);
void gpiod_put_array(struct gpio_descs *descs);
struct gpio_descs *devm_gpiod_get_array(...);   /* fifth devres table */
void devm_gpiod_put_array(struct device *dev, struct gpio_descs *descs);

int gpiod_set_debounce(struct gpio_desc *desc, unsigned int usec);
```

- **An array is all-or-nothing**: `gpiod_get_array()` asks `gpiod_count()` for the
  cell count, does one `kmalloc(sizeof + ndescs * sizeof(ptr))`, then calls
  `gpiod_get_index()` per entry; on the first failure it **puts back every
  descriptor already taken** (last in, first out) and returns that error. A half
  array is never handed to a driver (half a chip-select group is harder to debug
  than none at all).
- **`devm_gpiod_get_array` uses the fifth table** (`res_gpiod_arr[2]`, release
  action `gpiod_put_array`): a separate table again because the release action
  differs; `devm_gpiod_put_array` drops its own entry first, then puts the array.
- **Debounce belongs to the board**: `gpiod_set_debounce()` only validates `desc`
  and dispatches to
  ```c
  typedef int32 (*arkrtos_ldrv_gpio_debounce_fn)(uint32 gpio, uint32 usec);
  void arkrtos_ldrv_gpio_debounce_set_apply(arkrtos_ldrv_gpio_debounce_fn fn);
  ```
  No hook -> `-ENOTSUP`; invalid `desc` -> `-EBADF`; `usec == 0` means **off** (as
  in Linux). **No software-delay fake debounce**: it would sleep in interrupt
  context and silently eat edges — the worst kind of "success".
- **`gpio-hog` is expressed with properties** (the static device tree has no child
  traversal, see `<linux/of.h>`): on the controller node, `gpio-hog` (bool, present
  means enabled) + `gpios` (N groups of `<controller offset, flags>`, flags bit0 =
  ACTIVE_LOW) + exactly one of `input` / `output-low` / `output-high` (none or two
  -> `-EINVAL`; the default direction is never guessed). `gpiochip_add_data()`
  applies it after registering; lines are requested under the `"gpio-hog"` label;
  any failure (out of range / request / direction) **releases every line already
  taken and makes the caller roll back the whole chip registration** — a
  half-hogged controller is worse than none. It lives in the core because that is
  the point of hogging: the driver stays completely unaware (reset pins, flash WP
  pins must be fixed from power-up), and a new board only changes device tree.
- **Ordering**: `arkrtos_ldrv_devres_release_all()` now releases arrays first, then
  single descriptors, then interrupts, then `kfree` — arrays and single descriptors
  share the slot table, but both must go before the heap.

### 4.8 Shared lines and threaded bottom halves: fan-out here, threads on the board

```c
int request_threaded_irq(unsigned int irq, irq_handler_t handler,
                         irq_handler_t thread_fn, unsigned long flags,
                         const char *name, void *dev_id);
int devm_request_threaded_irq(struct device *dev, unsigned int irq,
                              irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long flags, const char *name, void *dev_id);

/* board side: run bottom halves in task context; the wake hook is called in IRQ
   context and may only wake a task */
uint32 arkrtos_ldrv_irq_thread_run(void);
void   arkrtos_ldrv_irq_thread_wake_set(arkrtos_ldrv_irq_wake_fn fn);
int32  arkrtos_ldrv_irq_thread_stats(arkrtos_ldrv_irq_thread_stats_t *out);
```

- **Shared lines: the kernel ledger stays "one handler per line", the fan-out is
  here.** When the first action is attached, the line gets one adapter in the
  ledger (`arg` points at the line bookkeeping); the adapter walks **every**
  action in registration order, whoever returns `IRQ_HANDLED`/`IRQ_WAKE_THREAD`
  counts as claimed, and only when all return `IRQ_NONE` is it an unclaimed
  interrupt (same accounting as Linux's spurious detection on shared lines). The
  reason is **layering**: Linux's action chain lives in the generic irq layer and
  this shim is the stand-in for exactly that layer; the kernel core keeps
  "one handler per line", so native RTOS users and other ports are untouched by
  shared lines.
- **The line is detached only when the last action goes**: `free_irq` removes its
  own credential; only when the line table's `users` hits zero does it call
  `arkrtos_irq_detach()` — detaching early means "the other sharer silently lost
  its interrupt".
- **Threaded: this layer creates no threads.** When the hard handler returns
  `IRQ_WAKE_THREAD` (or when `handler == NULL`, the default hard handler) the
  action is queued in a fixed-size queue (**one entry per action**, the same
  coalescing as Linux's `IRQS_PENDING`) and the interrupt counts as claimed. The
  real `thread_fn` is run by the board in task context via
  `arkrtos_ldrv_irq_thread_run()` — thread creation, priority and stack are
  board/app decisions (the kernel guessing them would be wrong).
- **`IRQF_ONESHOT` masking is done here**: queueing calls `arkrtos_irq_disable()`
  (the ledger's nesting count) and the pump calls `enable_irq()` when the bottom
  half finishes. A level interrupt left unmasked re-enters immediately on the
  exception return and the bottom half never runs; the user's own
  `disable_irq()` nesting is unaffected.
- **Release leaves nothing behind**: `free_irq` also drops the action's not-yet-run
  queue entries — slots are reused by the next request, and a stale pointer would
  run the *next* driver's bottom half (crossed devices). Releasing from inside the
  bottom half itself is safe (the pump already holds the handle and simply stops
  touching the line afterwards).
- **Failures are loud**: `wake_no_thread` (a handler asks for a thread but none is
  registered) and `drops` (queue full; depth equals table depth, unreachable by
  construction) are visible in `arkrtos_ldrv_irq_thread_stats()` — nothing is
  dropped silently and nothing pretends to have been handled.

### 4.9 scatterlist: multi-segment mapping (table structure, per-segment dispatch, whole-table unwind)

```c
struct scatterlist {
    void      *buf;         /* start of the segment, CPU virtual address */
    u32        offset;      /* offset inside the segment */
    u32        length;
    dma_addr_t dma_address;
    u32        dma_length;  /* 0 = not mapped */
    u32        flags;       /* bit0 = SG_FLAG_LAST (Linux SG_END) */
};
int  dma_map_sg(struct device *dev, struct scatterlist *sg, int nents,
                enum dma_data_direction dir);
void dma_unmap_sg(...);                        /* unmaps every mapped segment */
void dma_sync_sg_for_cpu/_for_device(...);     /* touches mapped segments only */
```

- **The table does not copy Linux's `page_link`**: there is no `struct page`
  here, so a segment holds its CPU virtual address as `buf + offset` and Linux's
  `SG_END` magic becomes an explicit `flags` bit. **`sg_page`/`sg_set_page`/
  `sg_phys` are deliberately absent**: a driver that writes them fails to
  compile (a loud failure) instead of silently handing a virtual address to a
  device as a physical one.
- **Tables must be built with `sg_init_table()`**: it zeroes the table and marks
  the last entry with `SG_FLAG_LAST`, which is what `sg_nents`/`sg_next`/
  `for_each_sg` walk to. A hand-filled table without the mark runs off the end —
  this layer does not sniff magic numbers to guess who filled the table.
- **Per-segment dispatch, no merging**: `dma_map_sg()` calls the board's
  `map_single()` for every non-empty segment and returns **the nents it was
  given** (Linux may merge adjacent segments and return a smaller count; this
  layer does not, because "return value disagrees with the table" only bites at
  the edges, and an aviation-grade system does not gamble on that).
- **Zero-length segments are skipped**: `length == 0` is neither dispatched nor
  given a `dma_address` (`dma_length` stays 0); `sync`/`unmap` only touch
  segments with `dma_length != 0`.
- **A bad segment unwinds the whole table**: a NULL `buf`, a zero `length` on a
  segment that asked to be mapped, an overflowing `offset + length`, or a board
  `map_single()` failure releases every segment already mapped, clears the
  fields and returns 0. A device handed half a table is silent data corruption;
  same rule as Linux.
- **No board ops -> 0** (table untouched, nothing dispatched): exactly like the
  single-buffer path, this layer knows nothing about addresses or caches and
  will not guess.

### 4.10 dma_pool: the fixed-size block pool

```c
struct dma_pool;
struct dma_pool *dma_pool_create(const char *name, struct device *dev,
                                 arkrtos_uptr_t size, arkrtos_uptr_t align,
                                 arkrtos_uptr_t boundary);
void  *dma_pool_alloc(struct dma_pool *pool, u32 gfp, dma_addr_t *handle);
void   dma_pool_free(struct dma_pool *pool, void *vaddr, dma_addr_t dma);
int    dma_pool_destroy(struct dma_pool *pool);   /* Linux returns void */
```

- **The pool owns no memory**: blocks still come from the board's
  `alloc_coherent`, one block at a time; the pool only picks an aligned,
  boundary-safe offset, recycles free blocks and hands everything back on
  destroy. Changing SoC still means changing board ops only — no new interface,
  and the pool knows nothing about addresses or caches.
- **create never preallocates and always succeeds** (given valid parameters):
  the first block is requested on the first `alloc`. So create can only fail on
  bad parameters or a full pool table (8), and a driver never has to tell
  "out of memory" apart from "bad argument".
- **Alignment and boundary are settled here**: the pool asks the board for
  `size + align - 1 + boundary - 1` bytes and picks an offset that is both
  aligned and keeps the block inside one boundary window; if no offset fits, the
  block goes straight back to the board and `alloc` returns NULL — it never
  hands out an address that violates the constraints. `align` must be a power of
  two (0 means 1); `boundary` must be a power of two and at least `size`.
- **Reuse never disturbs the board**: `free` only pushes the block onto the free
  list; the next `alloc` reuses it and `total` does not grow — that is the point
  of a pool. Both tables are bounded (8 pools x 32 blocks) and fail loudly when
  full rather than growing without limit.
- **`destroy` returns int (a deliberate deviation from Linux)**: with live
  blocks it returns `-EBUSY` and releases nothing — the device may still hold
  those addresses, and quietly taking them back hands it a dangling handle.
  Ignoring the return value still compiles, but a correct driver looks at it.
- **No board ops or a failed board allocation**: `alloc` returns NULL with
  `handle = DMA_MAPPING_ERROR` and neither `total` nor `live` moves; a `vaddr`/
  `dma` pair that does not belong to this pool, or a double free, leaves the state
  untouched.

### 4.11 clk: handle and depth here, rate and gating on the board

```c
struct clk;                                      /* opaque */
struct clk *clk_get(struct device *dev, const char *id);
struct clk *devm_clk_get(struct device *dev, const char *id);
struct clk *devm_clk_get_optional(struct device *dev, const char *id);
void clk_put(struct clk *clk);
int  clk_prepare/clk_enable/clk_prepare_enable(struct clk *clk);
void clk_unprepare/clk_disable/clk_disable_unprepare(struct clk *clk);
int  clk_is_enabled(struct clk *clk);
u32  clk_get_rate(struct clk *clk);
int  clk_set_rate(struct clk *clk, u32 hz);
int32 clk_round_rate(struct clk *clk, u32 hz);   /* negative = -errno */
const char *clk_get_name(const struct clk *clk);
```

Two ownership groups are easy to confuse, so state them plainly:

- **This layer owns**: the handle (`(dev,id)` unique, same pair reuses it and
  bumps the reference), the two-level `prepare`/`enable` depth (Linux keeps
  separate counters for `clk_prepare` and `clk_enable`), the `devm` table (every
  `devm_clk_get` takes one row, released row by row on detach), and a ledger
  (`get/put/prepared/prepares/unprepares/enables/disables/unbalanced/set_rates/
  round_rates`).
- **The board owns** (`arkrtos_ldrv_clk_ops`): `get_rate`/`set_rate`/`round_rate`
  — frequency and gating depend hard on the SoC's CCM/CRG, which this layer does
  not know and will not invent.

That yields four rules:

1. **Without board ops the rate is "unknown" = 0**, not a made-up number: a wrong
   rate used for a baud divisor or pixel clock is silently bad data, far worse
   than a loud failure; `set_rate`/`round_rate` return `-ENOTSUP` without ops.
   `clk_get` still hands out a handle (a driver may only `prepare_enable` and
   never ask for the rate).
2. **Unbalanced calls are only counted, never applied**: `clk_disable`/
   `clk_unprepare` are `void` and have no error path, so an extra disable is
   invisible to the caller — exactly where driver bugs hide, so every "already
   0, disabled again" is added to `unbalanced` for the gate to judge.
3. **`devm_clk_get` takes a row every time, no dedup**: this guarantees get and
   put pair up and the reference reaches zero; when the table is full (2 rows)
   it `clk_put`s the handle it just took and returns `-ENOMEM`.
4. **`clk_round_rate` returns `int32` with a negative errno (a deliberate
   deviation)**: Linux stuffs a negative into `unsigned long`; this layer gives a
   clean error path, written in the header comment.

The handle pool holds 4, names are capped at 16 bytes (`-ENAMETOOLONG`);
changing SoC means changing board ops only.

### 4.12 DMA mask negotiation and the devm pool teardown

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

Drivers use this family to size segments and divisors, so "accept and discard"
would be wrong: what the driver stored must be what it reads back.

- **The mask really lives on the device**: `dma_set_mask()` writes
  `*dev->dma_mask` (platform devices get it pointed at `dma_mask_store` at
  registration, the same default as Linux platform devices) and
  `dma_set_coherent_mask()` writes `coherent_dma_mask`;
  `dma_set_mask_and_coherent()` sets both and touches neither when the first
  fails.
- **No `dma_mask` pointer means `-EIO`, not `-EINVAL`**: in Linux that is "the
  device has no address width to negotiate", a different fact from "bad
  argument" — the readouts must be able to tell them apart.
- **`dma_get_required_mask()` never drops below 32 bits**: the coherent mask
  first, then the device mask; zero for both means "unknown"; a narrower value is
  reported as 32 bits, same as Linux (the allocator returns at least 32-bit
  aligned memory). This layer does not "optimise" it down to the device's real
  narrow mask.
- **`dma_max_mapping_size()` returns all ones, `dma_get_max_seg_size()` returns
  64 KiB**: this layer knows nothing about IOMMUs or device windows, so it gives
  Linux's defaults for an unrestricted bus / missing `dma_parms` instead of
  inventing a SoC number.
- **`dmam_pool_create()` is registration plus delegation**: it takes a slot in the
  device pool table (2 rows) and passes NULL straight through on bad parameters
  or a full table.
- **The devm teardown is a device teardown**: the plain `dma_pool_destroy()`
  returns `-EBUSY` and releases nothing while blocks are live (see 4.10), but the
  device is going away and nobody owns those blocks any more — honouring
  `-EBUSY` would leak board coherent memory and block-table slots for good. So
  the devm form (both explicit `dmam_pool_destroy()` and the unload path) **forces
  the reclaim** and counts "how many blocks were forced out" in
  `arkrtos_ldrv_dma_pool_forced()` — a driver that forgets to free on unload has
  that number speaking up instead of leaking silently.

### 4.13 sysfs: attribute-table semantics, not a filesystem

```c
int  sysfs_create_file (struct device *dev, const struct attribute *attr);
int  sysfs_create_group(struct device *dev, const struct attribute_group *grp);
int  devm_device_add_group(struct device *dev, const struct attribute_group *grp);
void sysfs_remove_group(struct device *dev, const struct attribute_group *grp);
int  sysfs_emit   (char *buf, const char *fmt, ...);
int  sysfs_emit_at(char *buf, int at, const char *fmt, ...);
bool sysfs_streq  (const char *s1, const char *s2);
```

`DEVICE_ATTR_RW()` is a **self-describing interface**: the static table says which
value is called what and who may read or write it, and show/store are callbacks.
With no VFS here, this layer only does the **semantics** of that table:

- **The registry hangs off `struct device`** (8 slots, names up to 31 bytes).
  Duplicate name `-EEXIST`, full table `-ENOSPC`, NULL `-EINVAL`, name too long
  `-ENAMETOOLONG` — and **no truncation**: truncating would make two attributes
  collide, which is far worse than an error.
- **Group names are prefixed** (`name.attr`), and a `sysfs_create_group()` that
  fails halfway removes everything it already created in that group before
  returning (same as Linux's `internal_create_group()`, otherwise a failed probe
  leaves half an interface behind); `remove_group()` drops only its own.
- **Dispatch by name is this layer's `cat`/`echo`**:
  `arkrtos_ldrv_sysfs_read/write()`. `show` gets a 4 KiB page (Linux `PAGESIZE`)
  and returns the length; writing a read-only attribute or reading a write-only
  one is `-EACCES` by `attr.mode` (Linux judges this in VFS `open()`, which does
  not exist here); an unknown name is `-ENOENT`; a missing `show`/`store` is
  `-EIO` (Linux `dev_attr_show/store`); a caller buffer too small for the content
  **truncates visibly** (smaller return value), never overruns.
- **`sysfs_emit()` reuses the same formatter** (via an output sink added to
  `ldrv_putc`) instead of a second snprintf — two formatters would drift apart,
  and "the driver source compiles as-is" is exactly what that subset is for.
  Overlong output truncates at one page (at most 4095 bytes plus NUL);
  `sysfs_emit_at()` past the page writes nothing.
- **`sysfs_streq()` tolerates one trailing `\n`** (`echo 1 > ...` adds it); two
  newlines differ.
- **devm groups roll back at device teardown**, and `release_all()` does sysfs
  first (sysfs → gpiod array → gpiod → clk → pool → IRQ → DMA → `res[]`): a
  user-facing entry left behind after the device goes away would call back into
  unloaded driver data. Attributes neither devm-registered nor explicitly removed
  are **force-dropped** at teardown and counted in
  `arkrtos_ldrv_sysfs_leftover()` — evidence of a driver leak, not a silent one.

### 4.14 `size_t` / `ssize_t` and table sizes

The shim provides `size_t`/`ssize_t` but yields to libc's guard macros
(`_SIZE_T_DEFINED` / `_SSIZE_T_` / `_SSIZE_T_DEFINED`): the host gate links MinGW
libc (i686, `unsigned int`/`int`), the target links no libc at all. The widths come
from `__SIZE_TYPE__`/`__PTRDIFF_TYPE__`, so both agree and the same test source
runs in the host gate and on target.

### 4.15 debugfs: value tables, not file_operations

```c
struct dentry *debugfs_create_dir  (const char *name, struct dentry *parent);
struct dentry *debugfs_create_u8 / u16 / u32 / u64(name, mode, parent, value);
struct dentry *debugfs_create_x8 / x16 / x32 / x64(name, mode, parent, value);
struct dentry *debugfs_create_bool (name, mode, parent, bool *value);
void debugfs_remove           (struct dentry *dentry);
void debugfs_remove_recursive (struct dentry *dentry);
```

`debugfs_create_u32("count", 0644, dir, &drv->count)` folds "name + width + read/
write format" into a **single call** with no callback, so this layer can be a
faithful small implementation: the value pointer goes into a table and reads/
writes format by width. Division of labour with sysfs: sysfs attributes are
statically defined by the driver with show/store callbacks; debugfs values are
pointers the layer owns, with no callback. Neither is a filesystem; both dispatch
by name ("cat"/"echo").

- **The table is global** (24 slots, 47-byte name limit, composed into a full
  `parent/name` path): a name that does not fit is `-ENAMETOOLONG` (never
  truncated — truncation would let two debug entries collide); same name
  `-EEXIST`; table full `-ENOSPC`; the parent handle must be a directory in this
  table (a foreign pointer is counted but never dereferenced, a value-file parent
  is `-ENOTDIR`); empty name / NULL value pointer `-EINVAL`.
- **Read format by width**: u8/u16/u32/u64 decimal `%u\n`/`%llu\n`,
  x8/x16/x32/x64 zero-padded hex (`%02x` / `%04x` / `%08x` / `%016llx`), bool
  `Y\n` / `N\n`. u64 goes through the new `%ll` branch of the formatter (64-bit
  counters are the norm on 32-bit targets).
- **Write** parses decimal or `0x` hex and tolerates one trailing newline; it
  checks the width (u8 > 0xff etc. → `-ERANGE`, value untouched), rejects
  non-digits/negatives with `-EINVAL`; bool accepts only `y/Y/1` and `n/N/0`.
- **`arkrtos_ldrv_debugfs_read/write()` is the layer's cat/echo**: mode-checked
  `-EACCES`, reading/writing a directory `-EISDIR`, unknown name `-ENOENT`;
  `debugfs_remove()` **recurses** over `parent` and every `parent/...` child
  (Linux semantics), `debugfs_remove_recursive()` is the same.
- **Every success and failure is recorded** in
  `arkrtos_ldrv_debugfs_stats()` (created/removed/dup/full/nametoolong/badparent/
  badparam/stray/noent/eisdir) — evidence of a driver mistake never disappears
  silently.
- **Not done**: `debugfs_create_file` (needs `file_operations`/`seq_file`),
  `blob`, `regset32`, `str`, `devm_*`, `debugfs_lookup` — only the most common
  handful.

### 4.16 dmaengine: framework in the core, engine on the board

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

**Split**: descriptor table, cookie numbering, submit queue, completion callback
and the `terminate` semantics live in `kernelsrc/src/arkrtos_ldrv.c`; **how the
registers are programmed, how channels map, how cache is maintained** lives in the
board's `struct arkrtos_ldrv_dmaengine_ops` (installed/removed through
`arkrtos_ldrv_dmaengine_set_engine()`). Changing SoC means changing board ops only
— the same shape as dma-mapping, clk and pinctrl.

- **Channels are exclusive**: one owner per `dma_request_chan()`; a second request
  (even with the same name) gets `ERR_PTR(-ENODEV)` and a `no_channel` count; with
  no engine at all it is `ERR_PTR(-ENODEV)` plus `no_engine`. **No waiting**: an
  RTOS core does not grow invisible wait queues.
- **Cookies start at 1 per channel** (0 is reserved as `DMA_TRANS_NONE`), wrapping
  past 0.
- **One transfer in flight per channel**: `start()` is not called again until the
  previous one completes; the queue is fixed (4 per channel, 16 descriptors in
  total) and a full queue makes `dmaengine_submit()` return 0 with `queue_full`
  counted — a loud failure, never a silent drop.
- **Descriptor table full**: `prep_*` returns NULL and `desc_full` is counted
  separately from `queue_full` (otherwise "table exhausted" and "queue full" bug
  classes cannot be told apart).
- **`slave_sg` never maps segments for the caller**: this layer knows nothing about
  buses or IOMMUs, and guessing means silent data corruption; segment addresses and
  direction come from `dmaengine_slave_config()` and the engine remembers them
  (same rule as 4.6).
- **`tx_status()`**: a cookie never submitted (above `last_used`) or dropped by
  terminate reports `DMA_ERROR` — `IN_PROGRESS` would make the caller wait forever.
  **In-flight `residue` is the requested length** (the framework does not know engine
  progress and does not invent an intermediate value); the completion residue comes
  from the engine and is **replayed from the channel state** (`last_residue`) once
  the descriptor has been recycled, so it never reads back as 0.
- **`terminate_async` ≡ `terminate_sync`**: there is no completion or wait queue
  here and `stop()` is contractually synchronous; `dmaengine_synchronize()` is a
  no-op (bad handles are still counted). `terminate` stops the engine, drops the
  queue **and returns prepared-but-never-submitted descriptors of that channel** —
  otherwise 16 prep calls would exhaust the table permanently (this layer has no
  driver-facing "free descriptor" API).
- **Callbacks run only with `DMA_PREP_INTERRUPT` and a non-NULL `tx->callback`**,
  and before the descriptor is recycled (so the callback can read `tx->cookie`). A
  descriptor whose `start()` failed **never fires the callback** (it was never given
  to the device); it is recycled and `start_errors` is counted.
- **Re-entrancy gate**: a synchronous engine completes inside `start()`, and
  `complete()` pumps the next descriptor; the `pumping`/`again` pair turns that
  recursion into iteration, so stack depth is independent of queue length.
- **Ledger** `arkrtos_ldrv_dmaengine_stats()`: requests/releases/configs/
  config_unsup/prep_memcpy/prep_sg/submits/queue_full/desc_full/started/
  start_errors/completes/callbacks/terminations/terminated/stray_complete/
  bad_cookie/no_engine/no_channel/bad_param; **unregistering an engine
  (`channels == 0` or `ops == NULL`) clears the whole ledger**.
- **Not done**: `dma_slave_caps`/`dma_get_slave_caps`, cyclic
  (`prep_dma_cyclic`), `dmaengine_get/put` global channel pool, the
  `dma_request_channel` filter callback, the `dmaengine_unmap` pool,
  `dma_set_residue`, and `slave_id` DT parsing.

### 4.17 i2c: adapters/clients/drivers in the core, register timing on the board

```c
int  i2c_add_adapter / i2c_add_numbered_adapter (struct i2c_adapter *adap);
void i2c_del_adapter (struct i2c_adapter *adap);
struct i2c_adapter *i2c_get_adapter (int nr);       /* no refcount, see below */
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

**Split**: the adapter table, the client table, driver matching plus probe/remove,
transfer dispatch and the SMBus helpers live in `kernelsrc/src/arkrtos_ldrv.c`;
**how the registers are programmed, how the controller waits, how the bus is
released** lives on the board in `struct i2c_algorithm::master_xfer` (this port's
implementation is `board/imx6ull_100ask/drvi2c_imx.c`). Changing SoC means
changing that one board file, the same route as GPIO/DMA/clk/pinctrl.

- **Clients come from a static pool** (`ARK_LDRV_I2C_CLIENT_MAX`, 8 by default):
  one `i2c_client` embeds a `struct device` with eight devres ledger tables, about
  620 bytes, while this port's arena is only 4 KiB — allocating the eighth client
  from the arena fails with `-ENOMEM`. The pool is deterministic and
  `i2c_unregister_device()` only marks the slot free, it never `kfree`s.
- **`i2c_transfer()` succeeds only when `rc == num`**: a controller returning 0 or
  a partial count is normalised to `-EIO` (returning 0 would let the caller treat
  "nothing went out" as success; Linux's contract is `num` too).
- **Re-entry is `-EBUSY`**: there is exactly one controller state machine, and this
  layer does neither `i2c_lock_bus()` nor bus recovery (a stuck SDA is left to the
  on-board profile).
- **SMBus always goes through `master_xfer`**: a controller need not implement
  `smbus_xfer`; the ABI is equivalent at the cost of one extra message.
  `read_word_swapped`/`write_word_swapped` only swap bytes and therefore count as
  one hop in the ledger.
- **Match order is the Linux one**: `of_match_table` → `id_table` → driver name. A
  driver registered after its clients claims them and probes immediately.
- **Removing an adapter requires removing its clients first**: it is refused
  (`-EBUSY` plus a log line), otherwise a client would point at a released
  adapter.
- **`i2c_get_adapter()` has no refcount**: there is no `i2c_put_adapter()`; the
  adapter's lifetime belongs to the board (which never unregisters it). This is
  stated in the header instead of being pretended away.
- **Ledger** `arkrtos_ldrv_i2c_stats()`: adapters/clients/drivers/transfers/msgs/
  xfer_errors/bad_msg/no_adapter/busy/addr_conflict/probes/probe_failures/smbus.
- **Not done**: the full `i2c_smbus_xfer` protocol family (only read/write
  byte/word and the swapped variants), 10-bit addresses (`I2C_M_TEN` returns
  `-EOPNOTSUPP`), `i2c_transfer_atomic`, mux/dummy/ancillary drivers,
  `i2c_register_board_info` tables, and `platform_data`/device-tree instantiation
  of clients (a client is created explicitly by the board or the caller with
  `i2c_new_device()`; this port's tmp105 is created by the demo).

### 4.18 IOMMU: domains/device binding/mapping ledger in the core, page tables and TLB on the board

```c
struct iommu_domain *iommu_domain_alloc (int type);   /* Linux takes (struct bus_type *) */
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

**Split**: the domain pool (2), the device-to-domain bindings (4 slots), the
mapping ledger (8 entries per domain), all parameter/alignment/window/overlap/prot
validation, whole-entry unmapping and fault dispatch live in
`kernelsrc/src/arkrtos_ldrv.c`; **how the page table is written, how the TLB is
invalidated, how the permission registers are programmed** lives on the board in
`struct arkrtos_ldrv_iommu_ops`. i.MX6UL has no IOMMU, so this port's board ops
are a "shadow page table + accounting" demo — they prove the framework's
decisions, not any hardware address translation; wiring a real IOMMU replaces
only that one file.

- **No ops, no domain**: `iommu_domain_alloc()` returns NULL and `iommu_map()`
  returns `-ENODEV`. Same reasoning as DMA mapping — this layer has no fact about
  "which address space the device sees", so an "identity map" default would only
  pretend there is isolation.
- **Granularity is fixed at 4 KiB** (Linux negotiates `pgsize_bitmap` per domain):
  `iova`/`paddr`/`size` must be multiples of 4096, otherwise `-EINVAL`. Finer
  granularity belongs in the board's domain ops.
- **Only whole-entry unmapping**: the range must hit one mapped entry exactly,
  otherwise 0 is returned and `unmap_misses` is counted. A partial unmap means
  splitting a page table and re-merging it; unmapping too much is an
  under-mapping and too little an over-mapping, and both are silent data
  corruption — the caller is asked to cut its mappings into the shapes it wants
  to unmap.
- **A board unmap that returns short does not rewrite the ledger**: on
  `!= size` the call is counted as `unmap_misses` and the entry is **kept**.
  Following the board would be cleaning up after it, and the next real free
  would hand out a page that is still mapped.
- **One domain per device**: a second attach is `-EBUSY` (Linux's semantics are
  also detach-first); `iommu_domain_free()` detaches every device bound to the
  domain (no dangling pointers).
- **Faults do not detach the device**: `arkrtos_ldrv_iommu_report_fault()` only
  dispatches to the handler installed by `iommu_set_fault_handler()`; a non-zero
  return counts `faults_unhandled`. Linux's default is to detach, but after a
  detach every transfer fails, and that decision belongs to the caller.
- **`iova_to_phys` trusts the ledger and cross-checks it**: when the board
  provides `iova_to_phys`, one page-table read-back is compared against the
  ledger and a mismatch counts `phys_mismatch` (evidence of a page table that was
  clobbered or a TLB flush that was skipped).
- **Ledger** `arkrtos_ldrv_iommu_stats()`: domains/mappings/attached/mapped_bytes/
  maps/map_failures/unmaps/unmap_misses/bad_param/overlap/no_ops/attach_busy/
  faults/faults_handled/faults_unhandled/tlb_syncs/phys_mismatch.
- **Not done**: `iommu_map_sg` / `iommu_map_pages` batch mapping, `iommu_group`
  and default domains, DMA-IOMMU's IOVA allocator (the address is picked by the
  caller), nested domains (`iommu_enable_nesting`), SVA/PASID.

### 4.19 ldrvfs: the `/sys` VFS layer is fed by the shim's own registries

Sections 4.13/4.14 built the **semantics** of the sysfs attribute table and the
debugfs value table (registry, dispatch, formatting). This section builds their
**view**: how `/sys` is walked, how names are listed, how files are read and
written.

```c
/* no new facade API: one fsdrv mounted at "/sys" */
extern const ark_vfs_fsdrv_t ark_vfs_arkrtos_ldrvfs;   /* name "ldrvfs" */
```

`ark_vfs_port_init()` mounts it when `ARKRTOS_USE_LDRVFS=1`:

```c
ark_vfs_mount("ldrvfs", "/sys", &ark_vfs_arkrtos_ldrvfs, NULL, 0u, NULL);
```

**Path grammar** (callbacks get a normalised path, relative to the mount point,
no leading `/`):

| Path | Contents |
| --- | --- |
| `""` | `devices` + `kernel` |
| `devices` | registered device names (platform devices + anything owning attributes) |
| `devices/<dev>` | that device's attribute names |
| `devices/<dev>/<attr>` | the attribute file: reads go to `show`, writes to `store` |
| `kernel` | `debug` |
| `kernel/debug` | debugfs top-level names (including synthetic subdirectories) |
| `kernel/debug/<key>` | a value file (`key` may contain `/`; directories are prefixes) |

- **Rendered on demand, never cached**: every `read` calls `show` again into a
  shared page; `stat` reports `ARK_SYSFS_PAGE_SIZE` (sysfs) or 0 (debugfs) —
  **`show` is never run from `stat`**. Linux/kernfs has the same contract: `ls -l`
  must not trigger a hardware read.
- **Names are never invented**: everything listed comes from a registry;
  `resolve()` reports `ARK_E_NOENT` when it misses. `/sys/devices` only lists
  devices that really own attributes — a device whose last attribute was removed
  leaves the owner table at once, so after `i2c_unregister_device()` it is gone.
- **First match wins for duplicate device names**: this layer does not mint
  unique names (that is the device model's job).
- **Read-only attributes refuse writes with `-EROFS`**, decided by the sysfs mode
  check, not by this layer.
- **A directory cannot be opened as a file**: the type is checked before the
  open, and `opendir` only accepts directories.
- **Synthetic directories by prefix**: a key such as `kernel/debug/a/b` has no
  directory record; listing `a/` relies on "has children", and duplicate children
  are collapsed once. Good enough — the whole tree is never listed at once and
  nothing is cached.
- **Not done**: kobject/uevent, `/sys/class`, `/sys/bus`, symlinks and permission
  bits, `poll`/`mmap`, segmented `store` buffering (one write is one `store`).

### 4.20 SPI: controllers/devices/drivers and the message pump in the kernel layer, ECSPI registers in the board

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

**Split of duties**: controller table (2), device table (4), driver table (2),
driver matching and probe/remove, the message pump (per-segment dispatch, CS
release, `cs_change`, inter-segment delays) and the hard validation of mode /
bits-per-word / speed live in section 15 of `kernelsrc/src/arkrtos_ldrv.c`;
**how the registers are programmed, how the FIFO is drained, how the clock is
divided and when CS is driven** live in the board's
`struct spi_controller::transfer_one()` (this build:
`board/imx6ull_100ask/drvspi_imx.c`, i.MX6UL ECSPI4). Porting to another SoC
replaces that one file.

The client is `board/imx6ull_100ask/drvspiflash.c` (`spi-nor-lite`), organised
like the read path of Linux `drivers/mtd/spi-nor/core.c`: `spi_driver` +
`probe()` + `spi_write_then_read()` + `DEVICE_ATTR_RO`, reading the JEDEC id and
the status register. What it proves is that "an SPI client really exchanged
bytes through the bus framework" -- not that Ark has MTD.

- **Segments in a message live in a fixed-size array** (`ARK_LDRV_SPI_XFER_MAX`
  = 8); Linux uses a list. `spi_message_add_tail()` returns `-ENOSPC` when full
  -- **segments are never dropped silently**. A driver that walks
  `msg->transfers` as a list cannot be ported; that boundary is stated.
- **No silent clamping**: mode bits outside `mode_bits`, a word size outside
  `bits_per_word_mask`, or a rate outside `min/max_speed_hz` all give `-EINVAL`.
  Quietly running a 50 MHz transfer at 1 MHz is "success that only looks like
  success", which an airworthiness-grade system must not accept.
- **`transfer_one()` returning 1 means "stop this message", not an error** (same
  as Linux): the pump stops, `actual_length` stops there, `status` stays 0. A
  negative errno counts as `errors`.
- **Re-entry is `-EBUSY`**: there is one controller state machine and no
  `spi_bus_lock()`.
- **`spi_async()` is `spi_sync()`**: no workqueue or message thread, so the
  `complete` callback is never invoked. A driver using async as "notify when
  done" must become synchronous.
- **`delay_usecs` goes through `arkrtos_port_delay_us()`**: there is no
  `usleep_range()`, and an inter-segment delay must not wake the scheduler
  (Linux's `spi_transfer_delay_exec()` busy-waits in atomic context too).
- **Clients come from a static pool**: a `spi_device` embeds `struct device` and
  the devres ledger; allocating from the 4 KiB arena would eat most of it.
  Pooled, and unregister does not `kfree`.
- **Ledger** `arkrtos_ldrv_spi_stats()`: controllers/devices/drivers/messages/
  transfers/tx_bytes/rx_bytes/errors/bad_arg/no_ctlr/busy/cs_conflict/
  setup_errors/probes/probe_failures.
- **Bus numbers are assigned by the board, never auto-allocated**: automatic
  allocation in a fixed table makes the readout order-dependent, and the gate
  cannot reconcile it line by line.

**Six QEMU simulation boundaries** (all measured, none guessed; none apply on
real silicon):

1. **ECSPI with EN=0 drops writes to TXDATA** (`qemu/hw/ssi/imx_spi.c`), so the
   board `setup()` must write CONREG with EN set **before** the first byte. The
   old order (TXDATA then CONREG) loses byte 0 and shows up as "JEDEC reads all
   zero".
2. **The RX FIFO pushes one 32-bit word per exchanged byte**: a TX-only segment
   that never reads RXDATA leaves the FIFO one entry ahead, so the next segment
   reads shifted bytes. The board reads RXDATA for **every** byte.
3. **`m25p80`'s JEDEC_READ(0x9F) returns 6 bytes** (3-byte JEDEC + 3-byte EID):
   the unread bytes stay in the command stream and the next command is eaten as
   data. The client reads all 6, matching Linux `SPI_NOR_MAX_ID_LEN`.
4. **`m25p80`'s RDSR(0x05) enters a continuous read loop** that only
   `m25p80_cs(false)` can leave; `fsl-imx6ul.c` never wires the imx_spi CS gpio
   to the device, so CS is permanently asserted and `imx_spi` has no CS register
   -- therefore **RDSR is a one-shot operation: after it, every command to that
   device is eaten as data**. Handling: `probe` reads only RDID (idempotent), and
   the `status` attribute reads on demand, scheduled as the demo's last bus
   operation. Real hardware has a real CS and no such limit.
5. **`set_cs()` only counts, it performs no MMIO**: `imx_spi` has no CS register,
   so the board just accumulates `cs_asserts` for cross-checking.
6. **8-bit words only**: the model rounds burst lengths up to a multiple of 8.
   Non-8-bit semantics must be verified on hardware; this layer rejects 16-bit
   requests outright via `bits_per_word_mask = SPI_BPW_MASK(8)` instead of
   letting them run as two 8-bit transfers.

### 4.21 GPIO interrupts: linear domain + `irq_chip` + chaining, nothing skipped

```c
/* controller side (who gets programmed) */
int  irq_set_chip_and_handler (unsigned int virq, struct irq_chip *chip,
                               irq_flow_handler_t handle);
void irq_set_chip_data (unsigned int virq, void *data);
struct irq_data *irq_get_irq_data (unsigned int virq);
int  irq_set_irq_type (unsigned int virq, unsigned int type);   /* 0 / -ENXIO / negative */
void generic_handle_irq (unsigned int virq);
void handle_level_irq / handle_edge_irq / handle_simple_irq (struct irq_desc *);

/* domain (the hwirq <-> virq translation table) */
struct irq_domain *irq_domain_add_linear (struct device_node *, unsigned int size,
                                          const struct irq_domain_ops *, void *host);
int           irq_domain_remove (struct irq_domain *);
unsigned int  irq_create_mapping / irq_find_mapping (struct irq_domain *, irq_hw_number_t);

/* chaining (parent line -> child controller) */
int  irq_set_chained_handler_and_data (unsigned int parent, irq_flow_handler_t, void *);
void chained_irq_enter / chained_irq_exit (struct irq_chip *, struct irq_desc *);

/* the gpio-layer wrappers (same names and signatures as Linux) */
int  gpiochip_irqchip_add (struct gpio_chip *, struct irq_chip *, unsigned int first_irq,
                           irq_flow_handler_t, unsigned int default_type);
int  gpiochip_set_chained_irqchip (struct gpio_chip *, struct irq_chip *,
                                   unsigned int parent_irq, irq_flow_handler_t);
void gpiochip_irqchip_remove (struct gpio_chip *);
void *gpiochip_get_data (struct gpio_chip *);
```

**Why this whole layer is required**: the `request_irq()` layer (§4.2/§4.8)
answers "who wants this line" — it hangs the handler on a line number in the
**kernel interrupt ledger** (`arkrtos_irq.h`). A GPIO controller then has 32
child lines, and the driver wants "when pin 8 has an event, run my handler".
Three things are missing in between: **number translation** (hwirq 8 → one
globally unique virq), **controller programming** (mask / ack / trigger type),
and **event-flow semantics** (mask first or ack first). Without any one of them
a driver can only use the pin number as a line number — precisely the previous
driver's mistake: `to_irq = merged interrupt number + offset`, where bank0's
66..97 and bank1's 67..98 overlap directly and two banks fight over the same
number on the non-zero entries (QEMU only read the number back then, so it
"looked right"). This section adds those three pieces and lets five controllers
really take interrupts at the same time.

**Where the numbering comes from (domain arithmetic)**:

- The kernel ledger's own body (the GIC) occupies `0..N-1` (`N=160` on the A7
  build); domains carve blocks **sequentially upward** from
  `ARKRTOS_IRQ_DOMAIN_BASE` (default **160**), each domain taking `size` lines,
  with `virq = base + hwirq`.
- Carving is **monotonic**: a removed domain does not give its numbers back.
  Reusing the virqs of a removed domain turns "the previous driver forgot
  `free_irq()`" into "the new driver's handler gets called by the old
  interrupt" — that kind of bug looks like randomness in a log and is not worth
  saving a few numbers.
- 5 GPIOs × 32 lines = **160 domain lines**, virq **160..319**; the `zero`-based
  numbering lands exactly on `ARKRTOS_IRQ_MAX=320`. Readout: `to_irq=165 /
  to_irq_b1=197 / to_irq_end=319` (bank0 line 5, bank1 line 5, bank4 line 31).
- **All 32 mappings are created when the domain is built** (Linux creates them
  lazily). This layer has no lazy "virq → desc" path, and `gpio_to_irq()` must
  answer at any moment; a static 32 × 5 ledger is cheaper than a runtime failure
  path. The desc table is 192 entries = 160 domain lines + 2 parent lines (the
  merged low/high 16-line interrupts) × 5 = 170, rounded up
  (`ARK_LDRV_IRQ_DESC_MAX`, overridable per board with `-D`; when the table is
  full `irq_set_chip_and_handler()` returns `-ENOMEM` instead of silently
  dropping the line).

**How an event travels (one real dispatch)**:

```
GIC receives GPIO1's merged interrupt (INTID 98)
  -> the port's exception exit arkrtos_irq_dispatch(98)
    -> the ledger finds the handler = ldrv_irq_chained_adapter (installed at parent attach)
      -> desc[98].handle_irq = mxc_gpio_irq_handler (board, drvgpio_mxc.c)
        -> pending = ISR & IMR; one bit at a time via __ffs
          -> generic_handle_irq(irq_find_mapping(domain, 8)) = virq 168
            -> desc[168].handle_irq = handle_level_irq
              -> chip->irq_mask (clear IMR bit8) -> chip->irq_ack (write 1 to ISR)
              -> ledger dispatch(168) -> fan out the action chain (the gpio-key handler)
              -> on exit: if not software-disabled, chip->irq_unmask (set IMR bit8)
```

Each of the three stages keeps its own ledger and the gate checks them
separately: `generic=2` (`generic_handle_irq` was called twice), `chained=2`
(the parent handler ran twice), and `count1/count2` (the client handler really
ran twice) — checking only one of them can be fooled by "just call the function
once directly".

**Flow semantics (three flow handlers, never mix them)**:

- `handle_level_irq`: **mask → ack → run handler → unmask**. A level line that is
  not masked first is asserted again before the handler finishes (QEMU's ISR
  only sets, never clears, so there it shows up as "re-armed immediately"; the
  same holds on real silicon).
- `handle_edge_irq`: **ack → run handler**. The ack comes before the work, so an
  edge arriving during the handler is cleared along with the original one.
- `handle_simple_irq`: just run, with no ordering assumption (for controllers
  that guarantee their own non-reentrancy).
- **Exit guard**: a handler that calls `disable_irq_nosync()` (every level-
  triggered key driver does, see `board/imx6ull_100ask/drvgpiokey.c`) must stay
  masked. The flow handler's exit path consults `arkrtos_irq_is_masked()` — the
  **software disable bit**, not the hardware state in `irq_data`; using the
  hardware state would re-open the line the handler just closed while the level
  is still asserted, which is a livelock.
- **The two acks are not a duplicate**: the flow handler acks (Linux semantics:
  clear the pending bit before running) *and* the kernel core acks once more
  before `dispatch()` returns (the core cannot assume a flow handler exists — an
  unclaimed line still has to be acknowledged). Re-writing a write-1-to-clear
  register is harmless.

**The board side (`board/imx6ull_100ask/drvgpio_mxc.c`) only touches
registers**:

- `irq_chip` = the four callbacks `mask/unmask/ack/set_type`, all computing the
  two ICR1/ICR2 bits, the one IMR/ISR bit and the `EDGE_SEL` override bit from
  the `hwirq` in `irq_data`.
- The order inside `set_irq_type()` is hard: **write ICR first, then write ISR to
  clear the stale pending bit**. QEMU's `imx_gpio_set_int_line()` only sets,
  never clears, so clearing before programming ICR would re-light the old level;
  for a level line, the moment ISR is written is also the moment the new
  configuration arms (a low level sets immediately, a high level clears
  immediately).
- `to_irq` goes through the domain (`irq_find_mapping`), not through addition.
- The parent-line handler `mxc_gpio_irq_handler()` has the same shape as Linux's
  `mxc_gpio_irq_handler`: `chained_irq_enter` → read `ISR & IMR` → one
  `generic_handle_irq` per bit → `chained_irq_exit`. It scans all 32 bits, so
  the hardware split of "low 16 lines on irq[0], high 16 on irq[1]" does not
  need to appear in the handler.
- The client `board/imx6ull_100ask/drvgpiokey.c` (`compatible = "ark,gpio-key"`)
  is organised the way Linux `gpio-keys` is: `gpiod_get` → `gpiod_to_irq` →
  `request_irq`, and the handler calls `disable_irq_nosync()` and sets
  `need_rearm`, with the demo re-arming it.

**Six measured boundaries (QEMU `mcimx6ul-evk`)**:

1. **`imx_gpio_set_int_line()` has `if (!extract32(s->gdir, line, 1)) return;`**:
   the model only evaluates an interrupt when GDIR=1, and on real silicon
   GDIR=1 means **output** — the opposite of "only inputs report". So the demo's
   level source uses `gpio_direction_output(gpio, 0)` (the chip pulls itself low):
   that satisfies both the model's guard and the silicon's electrical reality
   (ICR looks only at the level). The driver comment states that on real
   hardware it should be `direction_input`; narrowing the unit under test to the
   "interrupt chain" is the boundary, not writing the driver backwards to please
   the model.
2. **The ISR only sets, never clears**: after `ack` writes 1, the model re-sets
   immediately while the level still holds. Convergence comes from
   `handle_level_irq`'s "mask first, then ack", not from "writing ISR a few more
   times".
3. **The GIC's external inputs are flat INTIDs**: `imx6ul`'s `98+2n` already
   includes the SPI offset of 32 (GPIO1_LOW_IRQ=66 → INTID 98). Adding another
   32 to a "SPI number" elsewhere is off by 32 across the board.
4. **`GICD_ISENABLER`/`IGROUPR` are one word per 32 lines** (a real bug, fixed
   this round): the port used to write word 0 only, so no line with INTID ≥ 32
   (every GPIO merged interrupt is in 98..108) was ever really enabled — the
   symptom is highly deceptive: `arkrtos_irq_dispatch(98)` works when called
   directly, yet the machine never gets there. The readout `gic_enab98=1` is the
   evidence for this fix (reading `0x00A01000+0x100+12`).
5. **`gic_pend98=0` after the handler has run**: the level line was acknowledged
   and IMR is closed, so the model no longer pends it. The same readout proves
   both "the child line really finished its ack" and "the parent line left no
   pending bit".
6. **The edge type cannot be verified**: the model's `EDGE_SEL`/edge bits
   produce no events (there is no programmable level-transition source), so this
   build verifies the level chain only; the edge path (`handle_edge_irq` +
   `EDGE_SEL`) is verified semantically in the host tests and on silicon later.

**Differences from Linux (all stated)**: the domain is linear only, `size ≤ 64`
(one word of bitmap), and `revmap` goes one way; `irq_domain_remove()` returns
`int` (Linux returns `void`) because a failed unregister must be visible —
silently failing lets a new domain collide with an old desc when it reuses the
old virqs; if a chained parent line is a bare line (no domain, no `irq_chip`),
detaching the handler **returns that temporary desc to the pool** (Linux's desc
table is permanent; this layer's is a fixed pool of 192, and repeatedly
loading/unloading controllers would exhaust it); there is no `pinctrl` wake
configuration, no `IRQF_NO_AUTOEN`, and no per-line priority.

### 4.22 A second board: STM32F427 GPIO + EXTI (a driver of a completely different shape)

`board/stm32f427/drvgpio_stm32.c` exists for exactly one reason: **to refute
"the shim is secretly shaped like i.MX"**. Until now the only "real driver" was
`gpio-mxc`, so nothing in the tree could disprove "these interfaces only fit
that one controller". STM32F4 differs from it at every layer:

| Shape | i.MX6UL `gpio-mxc` | STM32F427 `drvgpio_stm32` |
|---|---|---|
| Lines per block | 32 | 16 |
| Blocks per chip | 5 | 11 (GPIOA..K) ⇒ 176 lines |
| Interrupt source | **2** merged lines per block (low/high 16) | 16 EXTI lines **shared chip-wide**; which block's pin reaches line *n* is chosen by the four-bit `SYSCFG_EXTICR` field |
| Parent/child | each block owns a child domain → its own parent lines | **one** 16-line child domain → **7** NVIC vectors (EXTI0..4 one each, 5..9 merged, 10..15 merged) |
| Pending bit | `ISR`, write 1 to clear | `EXTI_PR`, write 1 to clear |
| Trigger type | two-bit encoding in `ICR1/ICR2` | one bit each in `RTSR`/`FTSR` |
| Output register | direct `DR` write | `BSRR` (low 16 set / high 16 reset) |

**Why this is not "copy gpio-mxc and swap registers"**: `gpiochip_irqchip_add()`
fixes the domain size at `chip->ngpio`, but STM32 has 11 × 16 = 176 > 64 (the
linear-domain cap), and EXTI lines are shared chip-wide anyway — giving every
block its own domain would be wrong semantics. The split therefore follows Linux
`pinctrl-stm32.c` + `irq-stm32-exti.c`:

- **eleven plain `gpio_chip`s** (one per bank, no `irqdomain`) for direction/level;
- **one 16-line `irq_domain_add_linear()`**; `gpio_to_irq()` goes through
  `chip->to_irq`: `offset >= 16` is `-EINVAL`; reading the `EXTICR` nibble and
  finding it is not this bank yields `-ENXIO` (the line's hardware fact belongs
  to another block), otherwise `irq_find_mapping()`;
- **one grouped handler per parent line** (`stm32_exti_group0..6`), each scanning
  only its own `PR & IMR & range` slice and calling `generic_handle_irq()` per bit.

**Two deliberate semantic choices**:

1. **`to_irq()` never touches a register.** A query with configuration side
   effects bites exactly in "just look at it" callers like `gpiod_to_irq()`.
   Routing is the explicit `stm32_gpio_route_exti(bank, pin)`: stealing a line
   that someone else owns returns `-EBUSY` and **writes nothing** (no
   half-applied configuration). The software ownership table (`s_exti_owner[]`,
   `0xFF` = free) is kept apart from the hardware `EXTICR` readout: after reset
   the field reads 0, which always "looks like GPIOA owns it", so the register
   alone cannot tell "really in use" from "never configured".
2. **`irq_set_type()` accepts edges only** (`EDGE_RISING/FALLING/BOTH`); level
   types return `-EINVAL`. The flow handler is fixed at domain construction
   (`handle_edge_irq`, the EXTI semantics); level types would need a second
   flow handler plus an exit guard, i.e. a separate tier. `NONE` returns 0.

**Evidence tier (spelled out so "it compiles" is not read as "it ran on silicon")**:

- **Host, full chain**: `kernelsrc/tests/test_ldrv_stm32gpio_host.c` (87
  assertions) models the 11 bank + EXTI + SYSCFG windows as RAM and runs the real
  `probe()` → eleven `gpiochip_add_data()` → `irq_domain_add_linear()` →
  `request_irq()` → seven chained parents → `handle_edge_irq`. Assertions pin
  every register write (`MODER`/`BSRR`/`IDR`/`IMR`/`RTSR`/`FTSR`/`PR`/`EXTICR`),
  the refusal semantics of `gpio_to_irq`, "a failed route writes nothing", group
  masking (`EXTI0`'s vector does not serve line 3; `EXTI9_5` does), **ack before
  handler** (`PR` already holds the bit when the ISR runs), masked lines not
  dispatched, and rollback on unbind.
- **Cortex-M4 compile tier**: `arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -Wall
  -Wextra -Werror`, compile only, proving the code is not A7-specific.
- **Not done**: this board (`board/stm32f427/`) does **not** enable
  `ARKRTOS_USE_LINUX_DRV`. That switch hard-requires `ARKRTOS_USE_IRQ=1`, and
  the port has no interrupt-controller bring-up yet (NVIC only has exception
  entries), so enabling it would manufacture a "compiles but cannot run" green
  light. The driver's `probe()` therefore has no production caller today — a
  fact, not an "already on hardware" claim. On real silicon one still needs: the
  NVIC vector table plus `arkrtos_irq_chip_register()` (`base=0`, 64 lines),
  the SYSCFG clock, and edge-type measurement.

**Three framework fixes this driver forced (real defects, not configuration)**:

1. **`ARK_LDRV_DEVRES_MAX` 8 → 16**: an 11-bank controller needs 13
   `devm_ioremap_resource()` calls plus one `devm_kzalloc()`. The old 8 made the
   ninth mapping fail with `-ENOMEM` — the symptom is "probe mysteriously fails
   on the eighth window", which is neither a register nor a device-tree problem.
   The point is not that STM32 is greedy: the fixed-size default was sized for
   one board's shape.
2. **`ARKRTOS_LDRV_MAX_CHIP` 8 → 16**: the old value exactly fitted i.MX's five
   blocks; an 11-block chip failed with `-ENOSPC` at the ninth. Both macros are
   now `#ifndef`-overridable so tight boards can trim at build time.
3. **Unregister really unbinds now**: `platform_device_unregister()` used to
   only drop the device from the table and **never call `driver->remove()`** — a
   gap that only surfaced when a board unregisters an 11-block controller: the
   device is gone while eleven `gpio_chip`s and one `irq_domain` remain in the
   ledger with no path left to reclaim them. It now follows Linux's
   `device_release_driver()` order: **`remove()` first, devres after** (the other
   way round is a use-after-free, since `stm32_gpio_unwind()` needs
   `ctl->banks[]` to remove the chips); `platform_driver_unregister()` likewise
   unbinds the devices it had claimed. Three host assertions — `chips==0`,
   `irq_live==0`, and "every parent line was asked to disable" — are the proof.

**Gate**: `tools/ldrv_gate.py` gained two tiers — `host-stm32` (the 87
assertions above, requiring `LDRV-STM32GPIO-HOST OK`) and `cm4` (the Cortex-M4
compile). They sit next to the i.MX host tier and the QEMU readout tier; any one
of them red turns the whole gate red.


### 4.23 Interrupt wake sources and affinity: single-core semantics + fail-closed (2026-12-02)

In Linux both of these live in the "multi-core + power management" corner, and
this kernel has neither. But **they show up in driver source all the time**
(`enable_irq_wake()` is near-mandatory on suspend paths, `irq_set_affinity_hint()`
is common in receive-path drivers), so this layer's job is not "implement
scheduling and power" but **let the driver compile and run, and refuse loudly
when the answer is not ours to give**.

**Four entries, four semantics** (same names, same meanings as Linux):

| Entry | Semantics | Controller has no callback |
|---|---|---|
| `enable_irq_wake(irq)` | refcount +1, calls `irq_chip.irq_set_wake(data, 1)` **only on 0->1** | `-EOPNOTSUPP`, **nothing accounted** |
| `disable_irq_wake(irq)` | refcount -1, calls `irq_set_wake(data, 0)` only on 1->0; already 0 -> `-EINVAL` | controller refusal **rolls the count back** |
| `irq_set_wake(irq, on)` | no refcount, asks the controller directly (Linux's raw tier) | `-EOPNOTSUPP` |
| `irq_get_wake_depth(irq)` | current refcount; never-bound line -> `-ENXIO` | - |

Why the refcount only touches hardware at the two ends: when two drivers share a
line (see 4.2), a second `enable_irq_wake()` that rewrites the register may
clear pending bits on some chips — that is a **lost event**. Why a refused
disable rolls back: otherwise the driver believes "it is off" while the hardware
still wakes, and the next suspend sleeps with a line that should not wake it.

**Affinity only has a single-core answer**:

```c
irq_set_affinity_hint(irq, cpumask_of(0));   /* 0  */
irq_set_affinity_hint(irq, NULL);            /* 0  — Linux semantics: clear the hint */
irq_set_affinity(irq, cpumask_of(1));        /* -EINVAL — there is no CPU1 here */
```

- A mask containing CPU0 is **accepted**; an empty mask / a mask without CPU0 is
  **refused** (`-EINVAL`), **never rewritten**. Rewriting is the most dangerous
  shortcut here: a driver writing `cpumask_of(3)` means "only core 3 meets this
  line's latency", and quietly moving it to CPU0 lets it believe it is
  configured while running on the wrong core — a silent error is far worse than
  an explicit refusal.
- `struct cpumask` is **one word** (`ARKRTOS_CPU_NUM` capped at 8). A 33rd CPU
  would be caught by the compiler as a shift overflow in `1UL << cpu`, not
  silently miscomputed.
- `cpumask_of(cpu)` is a compound literal (C99): consume it immediately (pass it
  into the entries above), never store it across functions — this is written in
  the `linux/cpumask.h` file header.

**Ledger** (five new fields in `arkrtos_ldrv_irq_domain_stats_t`, printed live by
`[GPIOIRQ]`): `wake_lines` (lines with `wake_depth > 0`), `wake_depth` (summed
refcounts), `wake_refused`, `affinity_set`, `affinity_refused`. There is also
`wake_leaked`, which only appears at reset: `arkrtos_ldrv_reset()` does **not**
undo wakes for the driver (the controller may already be unregistered and those
registers no longer ours), it leaves the "still armed" line counted — evidence
that a driver forgot `disable_irq_wake` must be visible, not remembered.

**QEMU readout (`LDRV=1`, `mcimx6ul-evk`, inside the `[GPIOIRQ]` group of 4.21)**:

```
[GPIOIRQ] wake_rc=-95          # i.MX6UL GPIO has no wake bit (wake is in the GPC) => -EOPNOTSUPP
[GPIOIRQ] wake_depth=0         # nothing is accounted after a refusal
[GPIOIRQ] aff_hint_rc=0        # cpumask_of(0) accepted
[GPIOIRQ] aff_empty_rc=-22     # empty mask refused
[GPIOIRQ] aff_cpu1_rc=-22      # mask without CPU0 refused, not rewritten
[GPIOIRQ] wake_lines=0
[GPIOIRQ] wake_refused=1
[GPIOIRQ] affinity_set=1
[GPIOIRQ] affinity_refused=2
```

These nine lines are **deliberately pointing at failure**: nothing in this
profile can succeed at wake, because this SoC's GPIO has no wake bit and
"success" would be a fake reading. The host side uses three fake `irq_chip`s
(capable / not capable / capable but refusing) to cover the success path,
refcounting and rollback, in `test_irq_wake_affinity()` of `test_ldrv_host.c`
(40 assertions).

**Gate**: the `[GPIOIRQ]` block of `tools/ldrv_gate.py` gains nine line-by-line
reconciliations (including the concrete `-95` / `-22` codes) plus four mutations
— `wake_rc` 0, "refused but still accounted", `aff_cpu1_rc` 0, empty mask 0 —
each of which must turn the gate red. The OFF-profile `nm` blacklist also gains
`irq_set_wake`/`enable_irq_wake`/`irq_set_affinity`.

**Still not done** (stated boundaries, not omissions): real multi-core affinity
(this kernel is single-core, SMP is skeleton only), per-line priority and
priority inheritance (priorities are programmed at board level), and the
**hardware** half of `irq_set_wake` (GPC wake sources, pinmux wake
configuration, the suspend/resume state machine) — this kernel has no
power-management subsystem, so this layer only guarantees "a driver gets an
answer, and the answer is either it or an explicit refusal".

## 5 Switch and build

`ARKRTOS_USE_LINUX_DRV`, default **0** (`arkrtos_features.h` + `Kconfig.features`).
With it off, `arkrtos_ldrv.c` and `drvgpio_mxc.c` compile to **empty TUs** (`nm` shows
no `arkrtos_ldrv_*`/`gpio_*`, image byte-identical); the shim include directory is
on the search path **only when enabled**, so any `#include <linux/...>` must fail
when the feature is off.

```
make -f example/qemu_imx6ull_ark/Makefile LDRV=1 BUILD=build/qemu_imx6ull_ark_ldrv
```

The `/sys` layer has its own switch, `ARKRTOS_USE_LDRVFS`, **default 0**, which
requires `ARKRTOS_USE_LINUX_DRV=1` **and** `ARKRTOS_USE_VFS=1` (two `#error`s in
`arkrtos_config.h`; `LDRVFS=1` in the Makefile pulls in `BLK=1 VFS=1`). With it
off, `ark_vfs_ldrvfs.c` compiles to an empty TU: no `/sys`, and not one `[LDRVFS]`
line in the log.

```
make -f example/qemu_imx6ull_ark/Makefile LDRV=1 LDRVFS=1 BUILD=build/qemu_imx6ull_ark_ldrvfs
```

## 6 QEMU readout (`mcimx6ul-evk`, LDRV=1)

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
[CLK] devm_after=0
[CLK] PASS
[SPI] ctlr=1
[SPI] unknown_bus=1
[SPI] bad_cs=1
[SPI] bad_speed=1
[SPI] bad_name=1
[SPI] device=1
[SPI] stats_ok=0
[SPI] controllers=1
[SPI] devices=1
[SPI] drivers=1
[SPI] probes=1
[SPI] probe_failures=0
[SPI] cs_conflict=1
[SPI] jedec_rc=1
[SPI] jedec=2105364
[SPI] partname_rc=1
[SPI] partname=1
[SPI] rdid_rc=0
[SPI] rdid=2105364
[SPI] status_rc=1
[SPI] status=0
[SPI] ecspi_stat_rc=0
[SPI] cs_asserts=4
[SPI] ecspi_bytes=23
[SPI] conreg_en=1
[SPI] conreg_chmode0=1
[SPI] statreg_tc=0
[SPI] stats_ok2=0
[SPI] messages=4
[SPI] transfers=8
[SPI] tx_bytes=4
[SPI] rx_bytes=19
[SPI] xfer_errors=0
[SPI] devices_after=0
[SPI] gone=1
[SPI] PASS
```

`devres=12` (not 13) proves the failed probe's single allocation was unwound;
`psr=0` is the measured QEMU boundary from §3.1. The `irq=98 irq_hi=99` … `irq=106
irq_hi=107` fields are the five GPIO banks' two merged interrupts (low/high 16
lines) taken from the board's IRQ resources (RM table 3-2, same as the Linux DT),
not constants in the driver; these are **flat INTIDs** (the SPI offset 32 is
already folded in) and the driver only logs them. `to_irq=165` / `to_irq_b1=197` /
`to_irq_end=319` show `gpio_to_irq` resolving through a **linear irq_domain**
(base 160 + bank × 32 + line offset: bank0 line 5, bank1 line 5, last line of
bank4 line 31), and `[GPIOD] to_irq=167` shows a descriptor resolving through its
own chip's domain (bank0 line 7 → 160+7). The triggering side is wired too: see
the `[GPIOIRQ]` group below and §4.21. In the `[GPIOD]` block,
`lo_active_low=1` shows polarity came from the second cell (`7,1`), not from a
driver guess; `out_low_raw=1`/`out_low_logic=0` and `set1_raw=0`/`set1_logic=1`
show logical and physical levels stay opposite on an active-low line;
`noent=-2` is `-ENOENT` rather than NULL; `requests_after_put=1` and
`devm_after_release=1` show gpiod shares the ledger with the resident gpio-key
line and both put/release drop only their own line. In the `[REGMAP]` block, `gdir_bit5_set=32` shows write-through (no
register cache), `gdir_bit5_clr=0` shows `update_bits` touches only masked bits,
`oob=-5` shows an out-of-range register number is `-EIO` instead of reaching
hardware, and `devm_used=1`/`devm_after=0` show the devm map lives in `res[]`
and is dropped by `release_all`. In the `[PINCTRL]` block, `lookup_nope=-19`
shows an undeclared state is `-ENODEV` (not NULL), `select_nohook=-95` shows
`-ENOTSUP` without a board apply (never a silent success), `hook_default=1`/
`hook_sleep=1`/`hook_calls=2` show the board callback receives exactly the names
from `pinctrl-names`, one call per state, and `devm_used=1`/`devm_after_put=0`
show devm reuses `res[]` and an explicit put drops its own entry (no double free).
In the `[DMA]` block, `noops_alloc_null=1`/`noops_map_err=1` show allocation and
mapping fail loudly without board ops; `handle_identity=1`/`map_identity=1` show
the demo board ops return identity bus addresses (QEMU models no DMA controller);
`dir_to_device=0` shows the direction reaches the board; `sync_dev=1`/`sync_cpu=1`/
`unmap=1` show each post-step dispatched once with the right `to_cpu`; and
`dmam_full_err=1`/`dmam_after=1` show a full dmam table fails explicitly while an
explicit free drops one entry.
In the `[SG]` block, `nents=3`/`last=1`/`next_null=1` show a three-segment table
marked by `sg_init_table` (END flag, counted correctly, `sg_next` past the end is
NULL); `virt_off=1`/`empty_len=0` show `sg_virt` applies the in-segment offset and
the trailing empty segment stays empty; `map=3`/`maps=2` show the return value is
the nents passed in (no merging) while only two segments actually reached the
board (the zero-length one did not); `addr0=1`/`addr1=1`/`len0=8` show every
`dma_address` came from its own `map_single` (segment 1 with its offset) and
`dma_len` mirrors the segment length; `sync_dev=2`/`sync_cpu=2` show the two sync
steps touch mapped segments only; `unmap=2`/`left=0` show unmapping dispatches
only for mapped segments and clears their `dma_length`; and `rollback=0`/
`rollback_unmap=1` show the third segment (over the size cap) unwinds the whole
table — return 0 and the already-mapped segment is released, nothing leaked.
In the `[GPIOARR]` block, `ndescs=2`/`requests=3` show `gpios = <6 0; 7 1>` is
fetched in one shot, `bad=-19`/`bad_left=1` show the second cell (999) is out of
range and the first line is unwound anyway, and `after_put=1` shows
`gpiod_put_array` only drops its own lines (the gpio-key line stays). In `[DEBOUNCE]`, `nohook=-95` and
`unhook=-95` show `-ENOTSUP` without a board hook, `hook_gpio=6`/`hook_usec=1000`
show the hook receives the descriptor's gpio and microseconds, and `off_usec=0`
shows `usec == 0` disables. In `[HOG]`, `requests=3`/`dr5=0` show automatic
request plus active-low inversion of `output-high` into raw 0, `gdir2=0`/`dr2=1`
show offset 2 locked as output driving high, `after_remove=1` shows chip removal
drops its own three, and `oob=-22`/`oob_left=1`/`oob_valid=0` show a bad offset
rolls the whole chip registration back.
In `[IRQSHARE]`, `a=1`/`b=1`/`wrong=0` show one real GIC injection calls both
actions (A answering `IRQ_NONE` does not stop B) with the right arguments, and
`after_one=1`/`after_all=0` show the line survives freeing one action and is
detached only after the last. In `[IRQTHREAD]`, `hard=1`/`soft_before=0` show the
hard handler ran in interrupt context and the bottom half did **not**;
`masked=1`/`masked_after=0` show ONESHOT masks the line while queued and the pump
unmasks it; `pending=1` → `pending_after=0`/`runs=1` show one entry in, one
execution out; `after_free=0` shows `free_irq` left no dangling handler.
In `[DMAPOOL]`, `create_board_calls=0` shows `dma_pool_create` touches no memory,
`dma0=4128`/`cpu_bump=1` show the board base 0x1009 is skewed to 0x1020 by 23
bytes (the CPU pointer moves with it), `total1=1`/`total2=2`/`board2=2` show one
board block per allocation, and `reuse=1`/`reuse_board=2`/`reuse_total=2` show a
freed block comes back without touching the board. `busy_destroy=-16`/
`busy_frees=0` show destroy with live blocks refuses and releases nothing;
`after_free_live=0`/`destroy=0`/`board_free=2` show every block goes back to the
board once free. `b_dma=8224`/`b_window=1` show the boundary pool jumps from
0x2019 to 0x2020 so a 16-byte block stays inside one 32-byte window, and
`noops_alloc=1`/`noops_handle=1` show a loud failure without board ops.
In `[DMAMASK]`, `no_ptr=-5`/`zero=-22` show the two failure facts stay apart
(`-EIO` means "no address width to negotiate", `-EINVAL` means "bad mask");
`unknown=1`/`set32=0`/`req32=1` show the required mask is unknown before any set
and then reads back exactly what was stored; `set24=0`/`req_never_below32=1`
show a 24-bit device is still reported as 32 bits; `and64=0`/`req64=1`/
`and_zero=-22`/`req_kept=1` show `and_coherent` sets both masks and a failed one
touches neither; `max_seg=65536` is the documented default; `dmam_create=1`/
`dmam_reg=1`/`dmam_alloc=1` show the devm pool registers and serves a block;
`dmam_busy=-16`/`dmam_forced0=0` show the plain destroy still refuses a live pool
without forcing; and `dmam_release_forced=1`/`dmam_release_free=1` show the
unload path forces exactly one live block back to the board instead of leaking it.
In `[CLK]`, `noops_get=1`/`noops_rate=0` show a handle is still handed out
without board ops while the rate is "unknown" = 0 (never faked), and
`noops_set=-95`/`noops_round=-95` show set/round fail loudly with `-ENOTSUP`;
`same=1`/`name_ok=1` show the same `(dev,id)` reuses one handle and the name
round-trips; `prep=0`/`enabled1=1`/`enabled0=0` show a balanced
prepare-enable/disable cycle; `unbal=2` shows an extra disable and unprepare are
counted in the ledger without changing state; `rate=24000000`/`set=0`/
`set_calls=1`/`rate_after=48000000` show rate/set are dispatched to the board ops
and the rate reflects the new value; `round=1008` shows `clk_round_rate` reaches
the board's 16 Hz rounding; `unknown_rate=0`/`optional_null=1` show a board-unknown
clock reads 0 and `devm_clk_get_optional` folds to NULL; `devm_rows=1`/
`devm_after=0` show one row registered and the handle returned on release.
In `[SYSFS]`, `dup=-17`/`null=-22`/`toolong=-36` keep the three registration
failures apart and never truncate a name; `gname0=1`/`gname1=1`/`g2gone=2` show
the group prefix really lands in the attribute names and `remove_group` drops only
its own; `read_len=2`/`read_zero=1`/`read_back_val=1` show reads come from the
show callback through the 4 KiB page and a stored value round-trips;
`ro_write=-13`/`wo_read=-13`/`eio_write=-5` show mode-checked `-EACCES` and a
missing store as a loud `-EIO`; `missing=-2`/`small=-22`/`trunc_len=2` show
`-ENOENT`, `-EINVAL` and visible truncation; `emit_trunc=4095`/`emit_at_oob=0`
show page-bounded emit and an out-of-range offset writing nothing;
`streq_nl=1`/`streq_2nl=0` show the single-newline tolerance; `devm_rows=1`/
`devm_after=0`/`teardown_count=0` show a clean devm rollback; and
`leftover=1`/`after_read=-2` show a non-devm attribute force-dropped and counted,
unreachable afterwards.
In `[DBGFS]`, `nested_name=1`/`dup=0`/`stray=0` show the parent prefix really
lands in the full path, a duplicate dir returns NULL, and a foreign dentry handle
is rejected; `u32_val=1`/`u64_val=1`/`x32_val=1`/`bool_Y=1` show decimal u*
reads, u64 using all 64 bits, zero-padded hex x32, and `Y` for bool;
`write=3`/`hex_write=4`/`hex_val=16` show both decimal and `0x` writes parse and
the value lands in the pointer; `overflow=-34`/`invalid=-22`/`bool_val=0` show
per-width `-ERANGE`, `-EINVAL` on junk, and bool cleared by `n`;
`eisdir=-21`/`noent=-2`/`missing2=-2` show `-EISDIR` on a directory and
`-ENOENT` on unknown names for both read and write; `removed=0` shows
`debugfs_remove` recurses through `sub/leaf` and `sub/deep`; and
`stats_dup=1`/`stats_stray=1`/`stats_badparent=1`/`stats_badparam=1`/
`stats_eisdir=1` show every failure class is counted (a driver mistake is never
silent).

In `[DMAENG]`, `noeng_errno=-19`/`noeng_again=-19` show that no engine (including
after unregister) is always `ERR_PTR(-ENODEV)`, never a fake channel;
`register=0`/`req_ok=1`/`exclusive=1`/`nofree_errno=-19` show registration, one
channel by name and one by NULL name, exclusivity and the same refusal without a
free channel; `config_rc=0`/`config_cb=1` show `slave_config` reaches the board;
`prep_memcpy=1`/`cookie1=1`/`status_queued=1`/`status_done=0` show a memcpy
descriptor, cookies from 1, IN_PROGRESS after submit and COMPLETE afterwards;
`memcpy_data=1`/`residue=0` show the bytes really moved and a synchronous engine
reporting no residue; `sg_cookie=2`/`sg_residue=5`/`sg_status=0`/`sg_data=1` show
the per-channel counter continuing, in-flight residue equal to the requested
length, and two segments landing back to back at the configured address without
writing past the total; `queue_full=0`/`pending4=4` show a depth-4 queue and the
fifth submit returning `DMA_TRANS_NONE` instead of a silent drop;
`terminate_rc=0`/`stops=1`/`pending0=0`/`terminated_status=3` show terminate
calling the board stop once, draining the queue and the dropped cookie reporting
`DMA_ERROR`; `fail_status=3`/`fail_pending=0`/`stats_start_errors=1` show a failed
start reporting an error, leaving nothing in flight, recycling the descriptor and
counting it; `desc_max=16`/`stats_desc_full=1`/`desc_reclaim=1` show the table
capping at 16, the 17th prep returning NULL and being counted, and terminate
handing every prepared descriptor back (so a new prep works afterwards); and
`stats_ok=0`/`stats_releases=2`/`unregister=0`/`stats_cleared=0` show the ledger is
readable, releases are counted, unregister succeeds and clears the ledger.

### The GPIO interrupt-chain group (`[GPIOIRQ]`, see §4.21)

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

| Readout | What it proves |
|---|---|
| `regs before ... isr=000001E0` | `IMR=0` (no line enabled) yet `ISR` already has pending bits: they were set the moment `ICR` was programmed — the order must be "program type first, enable after" |
| `gic_enab98=1` | merged INTID 98 really is enabled in the GIC (`ISENABLER` word 3, not word 0); the previous port wrote word 0 only, so this line could never arrive |
| `gic_pend98=0` | no pending left on the parent after the handler ran: the child was acknowledged and `IMR` is closed, so the merged line no longer asserts |
| `gpio=8 virq=168 virq_base=160` | the client gets "domain base + line offset", not "merged irq + offset" |
| `count1=1 need_rearm1=1` | one level event really reached the client handler, which disabled its own line |
| `rearm=0` → `count2=2` | after the three-step rearm (high → low → `enable_irq`) the second event arrives too — proof it is not the echo of the first one |
| `regs after2 ... imr=00000000` | after the second event the line is closed again (the handler disabled itself), not auto-unmasked into a livelock |
| `domains=5 maps=160 descs=170` | five domains × 32 mappings built; descs = 160 domain lines + 10 parent lines |
| `generic=2 chained=2` | the event really went through "parent handler → `generic_handle_irq` → flow handler", not a direct call to the client |
| `bad=0 type_missing=0` | no bad calls, and `IRQF_TRIGGER_LOW` really reached `ICR` (it did not take the "controller cannot set type" path) |

### The extra `LDRVFS=1` group (same kernel, the `/sys` ledger)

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

(grouped for readability; the serial output is one value per line and the gate
matches line by line.)

- `stale_dev=0`: the tmp105 client unregistered inside `i2c_demo()` is **no
  longer** under `/sys/devices` — the owner entry is dropped as soon as the last
  attribute goes, so no empty shell device is left behind.
- `dev_is_dir=9`: all 9 entries under `/sys/devices` are directories
  (`value == count`, matching the platform device table).
- `val_word=61`: writing `a\n` reaches `store` as `a` (`0x61`) — one trailing
  newline is eaten.
- `ro_write=-9`: writing a read-only attribute is `-EROFS` (`ARK_E_ROFS = -9`),
  not a silent success.
- `open_dir=-1`: opening a directory for reading is `-ENOENT` (`ARK_E_NOENT`).
- `dbg_word=42`: after writing `42` to the debugfs value, reading it back renders
  `42`, and that happens on the `kernel/debug/<key>` path, not in the sysfs
  attribute table.
- `drop_path=-1`: once `device_remove_file()` removed the last attribute, the
  device's path is `-ENOENT` immediately.

In the `LDRVFS=0` build **not one of these lines may appear** — the gate treats
any occurrence as a failure; together with the `nm` symbol check that gives two
independent proofs that the switch really compiles the code out.

## 7 Gate `tools/ldrv_gate.py`

Six parts, all required: (1) `LDRV=0` has **zero** shim symbols under `nm`;
(2) switch default 0 consistent between `features.h` and `Kconfig`; (3) host test
`test_ldrv_host.c` — **1579** assertions across arena/devres/device-tree/platform/
gpiolib/gpiod/interrupt/printf/regmap/pinctrl/dma/scatterlist/dma-pool/dma-mask/
clk/sysfs/debugfs/dmaengine/i2c/spi/iommu/gpiod-array/shared-irq/threaded-irq;
(4) second-platform host test `test_ldrv_stm32gpio_host.c` — **87** assertions
driving the real `probe()` of `board/stm32f427/drvgpio_stm32.c` over eleven RAM
bank windows plus EXTI and SYSCFG, up to the seven-vector chained dispatch
(§4.22), required to print `LDRV-STM32GPIO-HOST OK`; (5) Cortex-M4 compile check —
the same driver built with `arm-none-eabi-gcc -mcpu=cortex-m4 -mthumb -Wall
-Wextra -Werror` (compile only), because the target is an M4 and "only A7 could
compile it" is not good enough; (6) QEMU line-by-line reconciliation — 5 controller bases derived
from `IMX6UL_GPIO_BASE(n)`/`IMX6UL_GPIO_NUM`, lines-per-controller from
`MXC_GPIO_NR_LINES`, and the merged IRQ numbers from `IMX6UL_GPIO_IRQ(n)` (no
hard-coded constants), with every `gpio_to_irq` expectation recomputed from that
numbering and the legacy `no interrupt described` degradation asserted absent;
plus the negative probe `rc=-5`,
gpiolib readouts, the `heap_used=728 peak=768 devres=12` ledger (40 bytes above the
old figure: `struct irq_desc` gained a 4-byte `wake_depth` and exactly 10 descs exist
at that point, 5 banks x 2 merged parent lines), 27 `[I2C]` + 15 `[GPIOD]` +
11 `[REGMAP]` + 14 `[PINCTRL]` + 16 `[DMA]` + 17 `[SG]` + 29 `[DMAPOOL]` +
21 `[DMAMASK]` + 36 `[SPI]` + 9 `[GPIOARR]` + 9 `[DEBOUNCE]` + 10 `[HOG]` + 7 `[IRQSHARE]` +
11 `[IRQTHREAD]` + 19 `[CLK]` + 49 `[SYSFS]` + 34 `[DBGFS]` + 36 `[DMAENG]` +
44 `[IOMMU]` + 30 `[GPIOIRQ]`
readouts and all twenty-two `PASS` lines,
with no
`FAIL`/`A7 FATAL`/`A7 FAULT`/`STK`. The **same kernel is then rebuilt with
`LDRVFS=1`**, a second QEMU run checks 34 `[LDRVFS]` lines plus `[LDRVFS] PASS`
line by line (the group above must stay byte-identical), and any `[LDRVFS]` line
in the `LDRVFS=0` run is a failure. The gate carries a `self_check()` that
fails if any of 200 bad-log mutations goes uncaught (including a channel handed
out with no engine, the same channel handed out twice, cookies not starting at 1,
a submission not in flight, a completion not reported, a memcpy that moved
nothing, an invented in-flight residue, sg segments overwriting each other, a
silently dropped full queue, a terminate that never stops the engine or leaves
the queue behind, a dropped cookie reported COMPLETE, a failed start still in
flight or leaking its descriptor, a descriptor table overflowing, a full table
not counted, terminated prepared descriptors leaked, an unregister that keeps the
ledger or keeps serving channels, an i2c limit that only changed the cache, an
SMBus read that lost its value, a missing `[I2C] PASS`, a SPI JEDEC read that came back zero, SPI sysfs and
``direct reads disagreeing, a chip select never asserted, a controller byte
count that lost a transfer, ECSPI with EN dropped, miscounted SPI segments, a
wrong rx byte count, a duplicate chip select accepted, a missing `[SPI] PASS`,
an iommu domain invented
without ops, an unaligned iova accepted, a partial unmap reported as a whole, a
freed domain keeping its mapping, a page table disagreeing with the ledger, a
missing `[IOMMU] PASS`, an unwound-less
partial array, a faked debounce without a hook, a hog with lines left behind, a
chip that failed to roll back, a non-inverted active-low hog, a shared fan-out
that stops at the first `IRQ_NONE`, a line detached too early or leaked after the
last free, a threaded handler that ran in IRQ context, ONESHOT not masked, never
re-enabled, a pump that does nothing, a zero-length segment dispatched, a lost
segment offset, a sync hitting an unmapped segment, an unmap that skips a mapped
segment, a bad segment not rolled back, a mapped segment leaked on rollback, a
pool preallocating at create, a pool losing alignment, a pool going back to the
board on reuse, a busy destroy releasing anyway, a destroy leaking a block, a
boundary-crossing block, a pool alloc faked without board ops, a boundary
smaller than the block being accepted, a mask accepted without a `dma_mask`
pointer, a required mask invented from nothing, a zero mask accepted, a mask not
stored on the device, a required mask below 32 bits, a failed `and_coherent`
clobbering a mask, a lost segment-size default, an unregistered devm pool, a
forced free from the plain destroy, a leaked devm pool registration, a live block
not forced out on unload, a forced block not returned to the board, a lost GPIO
IRQ numbering, a bank-1 line
reusing bank-0's merged number, a last-line mapping without the offset, a probe
summary omitting `irq=`, a gpiod IRQ mapping lost, a clk rate faked without ops, a
clk set silently accepted without ops, a clk round faked, a board set_rate not
dispatched, an uncounted clk imbalance, a lost clk handle, a leaked devm clk
registration, a `sysfs` duplicate name accepted, a NULL attribute accepted, a
long name truncated, a lost group prefix, a duplicate group accepted, a failed
group leaving attributes behind, a `remove_group` taking foreign attributes, a
read-only attribute writable, a write-only attribute readable, a missing store
succeeding silently, an unbounded `sysfs_emit`, an out-of-range `sysfs_emit_at`
writing anyway, a `sysfs_streq` eating two newlines, a leaked devm sysfs row, an
uncounted leftover attribute, or a leftover still reachable after teardown, or a
a debugfs feature that accepted a duplicate dir / a foreign handle / a non-dir
parent / a NULL value / a wrong u32 value / a truncated u64 / an unpadded x32 / a
non-Y/N bool / a lost `0x` prefix / an allowed overflow / an accepted bad value /
wrongly-cleared bool / a readable directory / a non-recursive remove / uncounted
stray or stats / a missing `[DBGFS] PASS`, missing `[CLK]`/`[SYSFS]`/`[DBGFS]`
`PASS`, a ldrvfs root listing that lost a node, a synthetic dir reported as a
file, devices not listed from the registry, an unregistered device still visible,
a stat that does not say directory, an invisible probe device, a missing
attribute, an attribute reported as a directory, a read that never reached
`show`, a read length that is not the rendered page, a write that never reached
`store`, a store that received the newline, a read-back inventing the old value,
a read-only attribute accepting a write, an invented missing attribute, a
directory opened as a file, a debugfs subdirectory listed twice, a debugfs value
reported as a directory, a debugfs write not decoded, a stale debugfs read-back,
an invented unknown debugfs key, a removed device still visible, a missing
`[LDRVFS] PASS`, or a `[LDRVFS]` line leaking into the switch-off log). It
registers as `ci_gate`'s `ldrv` item.

A second gate, **`tools/hw_decoupling_gate.py`** (`hw-decoupling` in `ci_gate`),
checks that no chip driver lives in the kernel core: after stripping
comments/strings, no chip identifier may appear in `kernelsrc/src` +
`kernelsrc/include`; the core must not `#include` any board header; and every
example that mentions `ARKRTOS_USE_LINUX_DRV` must compile a `board/<b>/` source
defining the hook into its `SRCS_C`. It self-checks on nine in-memory samples and
fails loudly if a rule degrades. The five console functions plus the optional
`reboot` are declared once, in the board layer of `arkrtos_hal.h`; each board's
`arkrtos_board.h` keeps only its own extensions, so the kernel core includes no
board header at all.

## 8 Pitfalls hit (all real)

comma-splitting `compatible`; writing 0x24 (DR_SET does not exist here, window is
0x20 bytes); `get` reading PSR (always 0 in emulation); `MAX_CHIP=4` (i.MX6UL has
5 controllers); `platform_device_register` overwriting `dev.init_name`; reversed
`get_direction` semantics; `%08lx` printed verbatim before the formatter rewrite;
a regmap probe on DR (QEMU mixes GDIR/PSR into DR reads, so GDIR is used).

Three more from the GPIO interrupt chain:

9. **The GIC was enabled in word 0 only** — every line with INTID ≥ 32 (the GPIO
   merged interrupts sit in 98..108) had never really been enabled. The symptom
   is highly deceptive: `arkrtos_irq_dispatch(98)` works when called directly,
   yet the machine never gets there. `GICD_ISENABLER`/`IGROUPR`/`ICENABLER`/
   `ISPENDR` are all **one word per 32 lines**, indexed by `INTID/32` (4.21).
10. **`[IRQ] handled` used an absolute value as the criterion** — the GPIO demo
    also counts through `generic_handle_irq`, so the absolute number went from 4
    to 8 and the check went red on the spot. Changed to a **baseline-relative
    delta** (`hdelta=`); instrumentation must not report a leak just because a
    resident consumer appeared (6).
11. **Neither the chained parent desc nor the fake parent controller was given
    back** — the host test's trailing `arkrtos_irq_reset()` refused with `-5`
    (STATE), one test case away from the real leak. Both were fixed: the bare
    parent's temporary desc is returned to the pool when the handler is
    detached, and the fake parent controller is explicitly
    `arkrtos_irq_chip_unregister()`ed; `arkrtos_ldrv_reset()` also resets the
    interrupt request ledger (refusing with a guard while live actions exist).

## 9 Boundaries and follow-ups

- **Emulation boundaries**: QEMU's `imx.gpio` has only a 0x20-byte window, no
  DR_SET, does not feed output back into PSR, and evaluates a line interrupt
  only when **GDIR=1** (the opposite of real silicon's "only inputs report"), so
  the demo uses `gpio_direction_output(pin, 0)` as the on-chip level source
  (4.21). These are measured facts and the gate judges against them; on silicon,
  re-confirm DR readback, the `direction_input` interrupt path, and edge
  triggering.
- **Controllers and clients in place**: `gpio-mxc` (section 3), `i2c-imx` +
  `tmp105` (4.17), `imx-ecspi` + `spi-nor-lite` (4.20), the GPIO interrupt chain
  (4.21) and the **second board's** `drvgpio_stm32` (4.22) are this batch, proving
  "Linux style really lands, and not only for one controller shape"; each new bus
  only needs its own shim (`i2c_adapter`/`spi_controller`), never a framework or
  driver change. uart and the remaining SoC drivers are tracked in
  `docs/欠账盘点.md`.
- **The STM32F427 driver's evidence stops at "host full chain + Cortex-M4
  compile"** (4.22): this board does not enable `ARKRTOS_USE_LINUX_DRV` (that
  switch requires `ARKRTOS_USE_IRQ=1`, and the port has no interrupt-controller
  bring-up yet), so its `probe()` has no production caller; on silicon one still
  needs the NVIC vector table plus `arkrtos_irq_chip_register()`, the SYSCFG
  clock, and edge-type measurement.
- **The GPIO interrupt chain verifies the level path only**: QEMU's `imx.gpio`
  has no programmable level-transition source, so the edge type (`EDGE_SEL` +
  `handle_edge_irq`) is verified semantically in the host tests and on silicon
  later; there is no `pinctrl` wake configuration (`irq_set_wake`) and no
  per-line priority or affinity (4.21).
- **There is one kind of interrupt domain, linear**: `size ≤ 64`, no `xlate` /
  phandle, no domain tree; `irq_domain_remove()` returns `int` (a failed
  unregister must be visible). The desc table is a fixed pool of 192, and a bare
  parent line's temporary desc is recycled when the handler is detached —
  repeatedly loading/unloading controllers does not exhaust it (4.21).

- **SPI is 8-bit only**: `bits_per_word_mask = SPI_BPW_MASK(8)`, so a 16-bit
  request is rejected with `-EOPNOTSUPP` at device registration / segment check.
  A 1 MiB NOR and a tmp105 never need 16-bit; the smallest trustworthy surface is
  kept until a real 16-bit part shows up (adding it only means dispatching on
  `bits_per_word` in the board layer).
- **`spi-nor-lite` is not MTD**: it exposes only three read-only attributes
  (`jedec_id`, `status`, `partname`) — no erase/write, no bad blocks, no
  `/dev/mtd*`. It proves a SPI client really exchanges bytes through the bus
  framework; it does not replace the MTD subsystem, which would need an
  `mtd_info` abstraction first.
- **`spi_async` currently equals `spi_sync`**: the message pump is synchronous and
  the callback fires as soon as the transfer completes. True async needs a
  completion queue plus interrupt teardown (dmaengine/IRQ follow-ups); drivers may
  call either API with Linux semantics and be correct.
- **Six QEMU SPI boundaries** (4.20, all measured, none guessed): (1) `imx_spi`
  drops TXDATA writes while EN=0; (2) the RX FIFO pushes one 32-bit word per byte,
  so it must be drained byte by byte; (3) `JEDEC_READ` returns 6 bytes, not 3;
  (4) `RDSR` enters a continuous-read loop that only `m25p80_cs(false)` can exit,
  and QEMU wires no cs gpio, so every `RDSR` is the *last* one — probe reads RDID
  only and `status` is deferred to the end of the demo; (5) `imx_spi`'s `set_cs`
  only updates framework bookkeeping, never device state; (6) m25p80 is 8-bit
  only. (1)(2)(5)(6) still hold on silicon; (3)(4) are model differences and must
  be re-timed against a real part on the board.

On LA64 a future `ARKRTOS_USE_FDT` bridge can fill
the same C table with parsed blobs without touching drivers. `devm_*` reclaims only
memory and MMIO registrations — there is no generic `devm_add_action` chain.
The `sysfs` VFS layer covers **one** mount point, `/sys` (4.19,
`ARKRTOS_USE_LDRVFS`): the `devices/<dev>/<attr>` and `kernel/debug/<key>` paths,
reads through `show`, writes through `store`, rendered on demand. **Not done**:
inode/dentry caches, `poll()`/`mmap`, `bin_attribute`, `is_visible()`,
`/sys/class` and `/sys/bus` symlinks, permission bits and ownership, `uevent`.
Reproducing those needs an inode layer first; at that point "find the attribute
by name" becomes "find it by inode" and the semantic layer stays unchanged.
