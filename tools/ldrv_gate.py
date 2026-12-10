#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Linux 驱动源码级移植档（`LDRV=1`）门禁：shim 能不能真的把 Linux 写法驱动跑起来。

为什么需要这一道
----------------
`imx6ul-linux` 证明的是 **Linux 可执行文件**（ELF + 系统调用）能跑；这一档证明
的是另一半：**Linux 驱动源码**（`platform_driver` + `probe` + `gpio_chip` +
`readl/writel` + `of_*`）能在 Ark 上原样编进来、原样注册、原样操作寄存器。

这条链上每一段都能「看着跑起来了、其实是错的」，而且错法都是**静默**的：

  * `compatible` 匹配按逗号切分（第一版就是），"fsl,imx6ul-gpio" 被切成
    "fsl" 与 "imx6ul-gpio"，永远匹配不上；目标上没暴露，是因为平台设备名
    恰好与驱动名相同，走的是 name 兜底。宿主用例 test_ldrv_host.c 抓到的。
  * 输出走位带别名 `DR_SET`（0x24）—— 这一代 i.MX GPIO 没有这个寄存器，
    QEMU 的 `imx.gpio` 也只映射 0x20 字节；写进去是数据中止（历史坑：
    `[A7 FATAL] dabt ... far=0209C024`）。
  * `get` 读 PSR —— QEMU 模型不把输出回灌 PSR，读数恒 0，判据假绿。
  * probe 失败不回卷 devres —— `heap_used` / `devres_live` 的账看着平，
    实际上每次失败探测都漏一块。
  * 关档（`LDRV=0`）没真的变空 —— 头文件搜索路径漏进来时 `#include <linux/...>`
    仍然编得过，"功能没开却编过了"。

所以判据分四块：关档零符号（`nm`）、开关与 Kconfig 一致、宿主用例全过、
QEMU 串口逐行对账（5 路 GPIO 探测 + 负向探测 + gpiolib 读数 + 账本）。

期望值不抄常数：
  - GPIO 控制器基址/数量从 `board/imx6ull_100ask/arkrtos_board.c` 的
    `IMX6UL_GPIO_BASE(n)` / `IMX6UL_GPIO_NUM` 求出；
  - 每个控制器的线数从板级驱动 `board/imx6ull_100ask/drvgpio_mxc.c` 的
    `MXC_GPIO_NR_LINES` 求出（芯片驱动在板级目录，内核核心不含芯片名）。

边界
----
- 这一档只覆盖 shim 与 **一个** 真驱动（gpio-mxc）；中断子系统、sysfs 与
  debugfs 只做「框架语义」不做硬件后端/文件系统；dmaengine 只做**框架层**
  （描述符/cookie/提交队列/完成回调/terminate），引擎寄存器与 cache 维护在
  板级 ops 里，QEMU 的"引擎"是 CPU 拷贝。`gpiod_*` 描述符层（消费侧 API + 两格 `<编号,标志>` 约定）、regmap
  （MMIO 寄存器映射）、pinctrl（状态名 + 板级 apply 回调）、DMA 映射（分配与
  cache 维护交板级 ops）、sysfs 属性表（登记 + 分组前缀 + 按名派发 + emit 截断，
  不做 VFS）与 debugfs 值表（目录前缀 + u8..u64/x8..x64/bool 按名读写，不做
  file_operations）与 dmaengine 框架（描述符 + cookie + 提交队列 + 完成回调 +
  terminate，引擎在板级 ops）与 GPIO 中断链（`irq_chip` + `irq_domain` +
  `generic_handle_irq` + `gpiochip_set_chained_irqchip` 级联，客户端是
  gpio-keys 写法）已落地，判据在 [GPIOD] / [REGMAP] / [PINCTRL] / [DMA] /
  [SYSFS] / [DBGFS] / [DMAENG] / [GPIOIRQ] 段（见
  docs/Linux驱动源码级移植-shim.md）。
- QEMU 的 imx GPIO 模型有两个边界，门禁按实测事实判：不把输出回灌 PSR；
  中断只在 **GDIR=1**（模型当成"方向已设置"）时才评估，与真硅语义相反。
  所以 [GPIOIRQ] 用 `gpio_direction_output(gpio, 0)` 做「片上可控电平源」，
  被测对象是**中断链**而不是按键语义（见 docs 里 §4.21）。
- 不做 `.ko` 加载：Ark 自研 ABI，`.ko` 已移出范围。

用法
----
    py -3 tools/ldrv_gate.py
    py -3 tools/ldrv_gate.py --qemu "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe"
    py -3 tools/ldrv_gate.py --toolchain "D:/AItools/msys2/msys64/ucrt64/bin" --keep

退出码 0 = 全过；1 = 缺工具链 / 编译失败 / 关档漏符号 / 宿主用例失败 /
读数不符 / 自检没抓住坏日志。缺工具链一律 FAIL，不跳过。
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

MAKEFILE_REL = "example/qemu_imx6ull_ark/Makefile"
BOARD_C_REL = os.path.join("board", "imx6ull_100ask", "arkrtos_board.c")
MXC_C_REL = os.path.join("board", "imx6ull_100ask", "drvgpio_mxc.c")
LDRV_H_REL = os.path.join("kernelsrc", "include", "arkrtos_ldrv.h")
IRQ_H_REL = os.path.join("kernelsrc", "include", "arkrtos_irq.h")
LDRV_C_REL = os.path.join("kernelsrc", "src", "arkrtos_ldrv.c")
FEATURES_REL = os.path.join("kernelsrc", "include", "arkrtos_features.h")
KCONFIG_REL = os.path.join("config", "kconfig", "Kconfig.features")

BUILD_ON = "build/qemu_imx6ull_ark_ldrv"
BUILD_OFF = "build/qemu_imx6ull_ark_ldrvoff"
# /sys（ldrvfs）要 VFS，单独一个构建：同一份内核再开 LDRVFS=1。
BUILD_FS = "build/qemu_imx6ull_ark_ldrvfs"
ELF_ON_REL = os.path.join(BUILD_ON, "ark_imx6ull_kernel.elf")
ELF_OFF_REL = os.path.join(BUILD_OFF, "ark_imx6ull_kernel.elf")
ELF_FS_REL = os.path.join(BUILD_FS, "ark_imx6ull_kernel.elf")

HOST_TEST_REL = os.path.join("kernelsrc", "tests", "test_ldrv_host.c")
HOST_SRC_REL = os.path.join("kernelsrc", "src", "arkrtos_ldrv.c")
HOST_IRQ_SRC_REL = os.path.join("kernelsrc", "src", "arkrtos_irq.c")
HOST_INCS = [
    "-Ikernelsrc/include",
    "-Ikernelsrc/linuxshim/include",
    "-Iconfig",
]

# 第二块板子（STM32F427）的 GPIO + EXTI 驱动器：形状与 i.MX 完全不同
# （16 线一片 × 11 片、EXTI 线全片共享 + SYSCFG 路由、7 条 NVIC 向量、
# PR 写 1 清零）。它存在的意义是反驳"shim 其实是按 i.MX 的形状写死的"。
HOST_STM32_TEST_REL = os.path.join("kernelsrc", "tests",
                                   "test_ldrv_stm32gpio_host.c")
STM32_DRV_REL = os.path.join("board", "stm32f427", "drvgpio_stm32.c")
# 内核驱动层本体：与板级驱动分开编，验证 shim 与 ldrv.c 也能过 M4 的 ABI。
LDRV_CORE_REL = os.path.join("kernelsrc", "src", "arkrtos_ldrv.c")
STM32_INCS = ["-Iboard/stm32f427"]
STM32_HOST_OK = "LDRV-STM32GPIO-HOST OK"
# 同一份驱动按 Cortex-M4 的 ABI 编一遍（只编不链）：目标上它是 M4 的代码，
# 宿主用例只证明"语义对"，这里证明"这份代码不是 A7 专属"。
STM32_CM4_CFLAGS = [
    "-mcpu=cortex-m4", "-mthumb", "-std=gnu11",
    "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
    "-DARKRTOS_USE_LINUX_DRV=1", "-DARKRTOS_USE_IRQ=1",
]
HOST_CFLAGS = [
    "-std=gnu11",
    "-D__USE_MINGW_ANSI_STDIO=1",
    "-DARKRTOS_USE_LINUX_DRV=1",
    # request_irq 挂在内核中断账本上（arkrtos_irq.c）；features.h 里有 #error
    # 兜住这条依赖，宿主用例也要按同样的组合编。
    "-DARKRTOS_USE_IRQ=1",
    "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
]

DEFAULT_ARMGCC = "D:/AItools/msys2/msys64/ucrt64/bin"
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe",
    "C:/Program Files/qemu/qemu-system-arm.exe",
)
GCC_FALLBACKS = [
    # 显式配置的宿主 gcc 最先：内核宿主档按 ILP32 建模（unsigned long
    # 与指针同宽），而 PATH 上的 `gcc` 可能是 x86_64 的 ucrt64 —— 那个
    # 编出来的 unsigned long 只有 4 字节而指针 8 字节，用例里
    # 「指针存进 uint32」的地方会截断成野地址（2026-12-09 实测：
    # fi / rollback 的 ON 用例在 64 位宿主上直接段错误）。
    os.environ.get("ARKRTOS_HOST_CC", ""),
    r"D:\mingw\MinGW\bin\gcc.exe",
    r"C:\mingw64\bin\gcc.exe",
    "gcc",
]

MACHINE = "mcimx6ul-evk"
ICOUNT = "shift=3"
RUN_SECONDS = 45

FAILURES = []


def ok(detail, tag="ldrv"):
    print("ok   %-16s %s" % (tag, detail))


def bad(detail, tag="ldrv"):
    FAILURES.append("%s: %s" % (tag, detail))
    print("FAIL %-16s %s" % (tag, detail))


def skip(detail, tag="ldrv"):
    print("skip %-16s %s" % (tag, detail))


# ----------------------------------------------------------------------
# 工具链 / QEMU 发现
# ----------------------------------------------------------------------
def find_qemu(explicit):
    if explicit:
        return explicit if os.path.isfile(explicit) else None
    for cand in QEMU_CANDIDATES:
        if os.path.isfile(cand):
            return cand
    return shutil.which("qemu-system-arm")


def find_armgcc(toolchain):
    exe = "arm-none-eabi-gcc" + (".exe" if os.name == "nt" else "")
    cand = os.path.join(toolchain, exe)
    return toolchain if os.path.isfile(cand) else None


def find_armnm(toolchain):
    exe = "arm-none-eabi-nm" + (".exe" if os.name == "nt" else "")
    cand = os.path.join(toolchain, exe)
    return cand if os.path.isfile(cand) else None


def find_hostgcc(explicit):
    if explicit:
        return explicit if os.path.isfile(explicit) else None
    for cand in GCC_FALLBACKS:
        if os.path.isfile(cand):
            return cand
    return shutil.which("gcc")


def mingw_prefix(cc):
    """MinGW 的 gcc 要 -B<dir> 才找得到自己的 cc1as / 运行库（否则 `CreateProcess`
    报错）。GCC 4.8 i686 实测必需。"""
    if "mingw" in cc.replace("\\", "/").lower():
        return ["-B" + os.path.dirname(cc)]
    return []


def decode(raw):
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("gbk", "replace")


# ----------------------------------------------------------------------
# 期望几何（从源码求，不抄常数）
# ----------------------------------------------------------------------
def _read(path):
    with open(os.path.join(ROOT, path), "r", encoding="utf-8", errors="replace") as fh:
        return fh.read()


def _eval_int(expr):
    # 先去类型转换（"uint32" 里有 'u'，必须先去转换再去 'u' 后缀），再去 u/U 后缀。
    expr = expr.replace("(uint32)", "").replace("(int32)", "").replace("(int)", "")
    expr = expr.replace("u", "").replace("U", "")
    if not re.fullmatch(r"[0-9a-fA-FxX()*+ \t]+", expr):
        return None
    try:
        return int(eval(expr, {"__builtins__": {}}, {}))
    except Exception:
        return None


def load_geometry():
    """GPIO 控制器基址列表与线数；取不到返回 None（门禁直接判红，不猜）。"""
    try:
        board = _read(BOARD_C_REL)
        mxc = _read(MXC_C_REL)
        ldrv_h = _read(LDRV_H_REL)
        irq_h = _read(IRQ_H_REL)
        ldrv_c = _read(LDRV_C_REL)
    except OSError:
        return None

    m_num = re.search(r"#define\s+IMX6UL_GPIO_NUM\s+([0-9]+)[uU]?", board)
    m_base = re.search(r"#define\s+IMX6UL_GPIO_BASE\(n\)\s+(.+)$", board, re.M)
    m_lines = re.search(r"#define\s+MXC_GPIO_NR_LINES\s+([0-9]+)[uU]?", mxc)
    m_irq = re.search(r"#define\s+IMX6UL_GPIO_IRQ\(n\)\s+(.+)$", board, re.M)
    m_desc = re.search(r"#define\s+ARK_LDRV_DMA_DESC_MAX\s+([0-9]+)[uU]?\s*$",
                       ldrv_h, re.M)
    m_dbase = re.search(r"#define\s+ARKRTOS_IRQ_DOMAIN_BASE\s+([0-9]+)[uU]?",
                        irq_h)
    m_dmax = re.search(r"#define\s+ARK_LDRV_IRQ_DESC_MAX\s+([0-9]+)[uU]?",
                       ldrv_c)
    if not (m_num and m_base and m_lines and m_irq and m_desc and
            m_dbase and m_dmax):
        return None

    num = int(m_num.group(1))
    lines = int(m_lines.group(1))
    bases = []
    irqs = []
    for i in range(num):
        # 只替换独立标识符 n（"uint32" 里也有 n，字符串替换会把类型名打烂）。
        expr = re.sub(r"\bn\b", "(%d)" % i, m_base.group(1))
        v = _eval_int(expr)
        if v is None:
            return None
        bases.append(v)
        e2 = re.sub(r"\bn\b", "(%d)" % i, m_irq.group(1))
        v2 = _eval_int(e2)
        if v2 is None:
            return None
        irqs.append(v2)
    return {"num": num, "lines": lines, "bases": bases, "irqs": irqs,
            "dma_desc_max": int(m_desc.group(1)),
            "domain_base": int(m_dbase.group(1)),
            "irq_desc_max": int(m_dmax.group(1))}


# ----------------------------------------------------------------------
# 判读
# ----------------------------------------------------------------------
def judge(text, geo, ldrvfs=False):
    """判串口文本，返回问题列表（空 = 全中）。自检复用同一套。

    ldrvfs=True 时同一份内核还带 /sys（LDRVFS=1），额外逐行核对
    sysfs/debugfs 的 VFS 视图；ldrvfs=False 时要求这些行一行都不出现，
    那是"开关关掉就真的没这段代码"的软证据（硬证据是 nm）。
    """
    text = text.replace("\r", "")     # QEMU 串口是 CRLF；按行判前统一去掉 \r
    problems = []
    num = geo["num"]
    lines = geo["lines"]
    total_gpios = num * lines
    devices = num + 4       # 5 路 GPIO + I2C1 + ECSPI4 + gpio-key + 负向设备
    drivers = 5             # gpio-mxc + imx_i2c + imx_ecspi + gpio-key + 负向驱动
    dbase = geo["domain_base"]              # 域分配出去的 virq 从这条线起算
    # gpio 8 是 gpio-key 的按键线（drvgpiokey.c 按真机写法配成**输入**：
    # QEMU 输入引脚的 PSR 恒为 0，等于一路常低电平），所以 bank0 的 GDIR
    # 里只有演示自己开的 bit5 —— 按键线是输入，GDIR bit8 必须是 0。

    def need(pattern, what, count=1):
        found = re.findall(pattern, text, re.M)
        if len(found) != count:
            problems.append("%s: want %d hit(s), got %d" % (what, count, len(found)))
        return found

    # --- 每路控制器的探测：probe 一行带出基址/线数/合并中断号（中断号来自
    #     板级资源，不是驱动里的常数），且不再出现"没描述中断"的降级行 ---
    for i, base in enumerate(geo["bases"]):
        need(r"imx6ul-gpio\.%d: imx6ul-gpio base=0x%x ngpio=%d irq=%d "
             r"irq_hi=%d gdir=0x[0-9a-f]{8} dr=0x[0-9a-f]{8} psr=0x[0-9a-f]{8}"
             % (i, base, lines, geo["irqs"][i], geo["irqs"][i] + 1),
             "gpio.%d probe summary (base=0x%x irq=%d/%d)"
             % (i, base, geo["irqs"][i], geo["irqs"][i] + 1))
    if "no interrupt described" in text:
        problems.append("gpio probe fell back to irq-disabled although the "
                        "board provides an IRQ resource")

    # --- 负向探测：必须真失败，且 rc 与驱动返回值一致（-EIO = -5） ---
    need(r"ark-ldrv-probe-fail\.0: intentional failure \(negative probe\)",
         "negative probe entered")
    need(r"\[ldrv\] ark-ldrv-probe-fail: probe failed rc=-5",
         "negative probe failed with -EIO")

    # --- 总线账本 ---
    need(r"^\[LDRV\] init=0$", "init rc=0")
    need(r"^\[LDRV\] bus devices=%d probed=%d failed=1$"
         % (devices, num + 3),
         "bus counts (devices=%d probed=%d failed=1)" % (devices, num + 3))

    # --- 编号边界：0..(total-1) 有效，total 无效 ---
    valid_str = "[LDRV] valid 0=1 31=1 %d=1 %d=1 %d=0" % (
        lines, total_gpios - 1, total_gpios)
    need(r"^" + re.escape(valid_str) + r"$",
         "gpio numbering boundary (0/31/%d/%d valid, %d invalid)"
         % (lines, total_gpios - 1, total_gpios))

    # --- gpiolib 读数 ---
    need(r"^\[LDRV\] get1=1$", "get after set 1")
    need(r"^\[LDRV\] get0=0$", "get after set 0")
    need(r"^\[LDRV\] dir_in=1$", "get_direction = 1 (input)")
    need(r"^\[LDRV\] req_dup=-16$", "duplicate request -> -EBUSY")
    need(r"^\[LDRV\] req_bad=-22$", "bad gpio -> -EINVAL")
    need(r"^\[LDRV\] noreq=-1$", "no-request op -> -EPERM")
    need(r"^\[LDRV\] to_irq=%d$" % (dbase + 5),
         "gpio_to_irq = irq_domain virq base + line offset")
    need(r"^\[LDRV\] to_irq_b1=%d$" % (dbase + lines + 5),
         "gpio_to_irq on bank 1 lands in that bank's own 32-virq window")
    need(r"^\[LDRV\] to_irq_end=%d$"
         % (dbase + (num - 1) * lines + lines - 1),
         "last line of the last bank = base + (num-1)*lines + lines-1")

    # --- 寄存器读数：输出走 DR 读改写（窗口只有 0x20 字节，没有 DR_SET） ---
    # GDIR 只有演示自己的 bit5：按键线 8 是**输入**（GDIR=0），不再有常驻的
    # 「片上输出低」占位；PSR 读的是 psr & ~gdir，输出位被掩掉、输入位 psr=0。
    need(r"^\[LDRV\] regs out1 gdir=00000020 dr=00000020 psr=00000000$",
         "regs out1 (gdir=bit5 only, dr=bit5, psr stays 0 in QEMU)")
    need(r"^\[LDRV\] regs set0 gdir=00000020 dr=00000000 psr=00000000$",
         "regs set0 (dr cleared, direction kept)")
    need(r"^\[LDRV\] regs after-free gdir=00000000 dr=00000000 psr=00000000$",
         "regs after free (every line handed back resets to input)")

    # --- 账本：heap_used/peak 是定值的证明（arena 记账正确才等于这两个数），
    #     devres=12 证明负向探测的 1 块已回卷（13 条登记 - 1 条失败回卷）。 ---
    # requests=1：gpio-key 常驻占着一条线（其余演示各自回卷干净）；
    # heap_used/peak 仍是定值 —— 证明新加的 key 设备没从 arena 额外要块。
    # 2026-12-02：`struct irq_desc` 增 4 字节 `wake_depth`，此刻恰好 10 条
    # desc（5 bank × 2 条合并父线）已分配 ⇒ 688+40 / 728+40。数值变化本身
    # 就是「描述符表按线真实分配」的旁证，不是随手换了一个魔数。
    need(r"^\[LDRV\] stats devices=%d drivers=%d probed=%d failed=1 chips=%d "
         r"gpios=%d requests=1 heap_used=728 peak=768 fail=0 devres=12$"
         % (devices, drivers, num + 3, num, total_gpios),
         "stats line (requests=1 heap_used=728 peak=768 devres=12)")

    need(r"^\[LDRV\] PASS$", "PASS")

    # --- gpiod 描述符层：两格 <编号,标志>，active-low 逻辑/raw 相反，
    #     与 legacy 共用记账（put 后 requests=0），to_irq 不猜，devm 自动放线 ---
    need(r"^\[GPIOD\] count_null=1$", "gpiod_count(NULL) = 1")
    need(r"^\[GPIOD\] count_reset=1$", "gpiod_count(reset) = 1")
    need(r"^\[GPIOD\] get_hi_err=0$", "gpiod_get(gpios) ok")
    need(r"^\[GPIOD\] get_lo_err=0$", "gpiod_get(reset) ok")
    need(r"^\[GPIOD\] lo_active_low=1$", "reset desc active-low from flags cell")
    need(r"^\[GPIOD\] out_low_raw=1$", "active-low OUT_LOW -> raw 1")
    need(r"^\[GPIOD\] out_low_logic=0$", "active-low OUT_LOW -> logic 0")
    need(r"^\[GPIOD\] set1_raw=0$", "set_value(1) -> raw 0")
    need(r"^\[GPIOD\] set1_logic=1$", "set_value(1) -> logic 1")
    need(r"^\[GPIOD\] to_irq=%d$" % (dbase + 7),
         "gpiod_to_irq resolves through the descriptor's chip + domain")
    need(r"^\[GPIOD\] noent=-2$", "missing property -> -ENOENT")
    need(r"^\[GPIOD\] requests_after_put=1$",
         "gpiod_put releases its own line (the gpio-key line stays requested)")
    need(r"^\[GPIOD\] devm_err=0$", "devm_gpiod_get ok")
    need(r"^\[GPIOD\] devm_requests=2$", "devm request counted on top of the key line")
    need(r"^\[GPIOD\] devm_after_release=1$",
         "devres release_all frees the devm line, key line survives")
    need(r"^\[GPIOD\] PASS$", "GPIOD PASS")

    # --- regmap（MMIO）：写穿透（无寄存器缓存）、update_bits 只动掩码位、
    #     max_register 按寄存器号上界、devm 复用 res[] 卸载即释放 ---
    need(r"^\[REGMAP\] init_err=0$", "regmap_init_mmio ok")
    need(r"^\[REGMAP\] read_gdir=0$", "regmap_read ok")
    need(r"^\[REGMAP\] write_bit5=0$", "regmap_write ok")
    need(r"^\[REGMAP\] gdir_bit5_set=32$", "write readable back from hardware")
    need(r"^\[REGMAP\] update_clr=0$", "regmap_update_bits ok")
    need(r"^\[REGMAP\] gdir_bit5_clr=0$", "update_bits clears only masked bit")
    need(r"^\[REGMAP\] oob=-5$", "reg > max_register -> -EIO")
    need(r"^\[REGMAP\] devm_err=0$", "devm_regmap_init_mmio ok")
    need(r"^\[REGMAP\] devm_used=1$", "devm map registered in devres")
    need(r"^\[REGMAP\] devm_after=0$", "devres release_all drops map")
    need(r"^\[REGMAP\] PASS$", "REGMAP PASS")

    # --- pinctrl：只做「状态名 + 板级 apply」，未注册板级回调必须 -ENOTSUP
    #     （不假装引脚已复用），状态名只从 pinctrl-names 来，devm 复用 res[]
    #     且显式 put 会摘掉自己的登记 ---
    need(r"^\[PINCTRL\] get_err=0$", "pinctrl_get ok")
    need(r"^\[PINCTRL\] lookup_default=0$", "lookup default state ok")
    need(r"^\[PINCTRL\] lookup_sleep=0$", "lookup sleep state ok")
    need(r"^\[PINCTRL\] lookup_nope=-19$", "unknown state -> -ENODEV")
    need(r"^\[PINCTRL\] select_nohook=-95$",
         "no board hook -> -ENOTSUP (not silent success)")
    need(r"^\[PINCTRL\] apply_default=0$", "select default via board hook")
    need(r"^\[PINCTRL\] hook_default=1$", "hook receives 'default'")
    need(r"^\[PINCTRL\] apply_sleep=0$", "select sleep via board hook")
    need(r"^\[PINCTRL\] hook_sleep=1$", "hook receives 'sleep'")
    need(r"^\[PINCTRL\] hook_calls=2$", "hook called exactly twice")
    need(r"^\[PINCTRL\] devm_err=0$", "devm_pinctrl_get ok")
    need(r"^\[PINCTRL\] devm_used=1$", "devm pinctrl registered in devres")
    need(r"^\[PINCTRL\] devm_after_put=0$",
         "devm_pinctrl_put drops its devres entry")
    need(r"^\[PINCTRL\] PASS$", "PINCTRL PASS")

    # --- DMA：没有板级 ops 时 alloc/map 必须**响亮失败**（NULL / 映射错误哨兵），
    #     有 ops 时方向与 to_cpu 透传、dmam 走设备自己的登记表 ---
    need(r"^\[DMA\] ops_prev_null=1$", "first set_ops returns NULL")
    need(r"^\[DMA\] noops_alloc_null=1$", "no board ops -> alloc NULL")
    need(r"^\[DMA\] noops_map_err=1$", "no board ops -> map returns error sentinel")
    need(r"^\[DMA\] alloc_err=0$", "coherent alloc ok via board ops")
    need(r"^\[DMA\] handle_identity=1$", "bus address is the board-reported handle")
    need(r"^\[DMA\] map_identity=1$", "map returns identity bus address")
    need(r"^\[DMA\] dir_to_device=0$", "direction passed through to board")
    need(r"^\[DMA\] sync_dev=1$", "sync_for_device dispatched once")
    need(r"^\[DMA\] sync_cpu=1$", "sync_for_cpu dispatched once")
    need(r"^\[DMA\] unmap=1$", "unmap dispatched once")
    need(r"^\[DMA\] dmam_used=1$", "dmam registers in the device DMA table")
    need(r"^\[DMA\] dmam_full_err=1$", "dmam table full -> explicit NULL")
    need(r"^\[DMA\] dmam_after=1$", "explicit dmam_free drops one entry")
    need(r"^\[DMA\] mask_noptr=-5$",
         "dma_set_mask without a dma_mask pointer -> -EIO")
    need(r"^\[DMA\] mask_bad=-22$", "dma_set_mask(0) -> -EINVAL")
    need(r"^\[DMA\] PASS$", "DMA PASS")

    # --- scatterlist 多段映射：末项标记与段内偏移、逐段派发（零长段不派发）、
    #     映射地址带段偏移、sync/unmap 只动已映射段、坏段整表回卷 ---
    need(r"^\[SG\] nents=3$", "sg: sg_nents counts to the END mark")
    need(r"^\[SG\] last=1$", "sg: sg_init_table marks the last entry")
    need(r"^\[SG\] next_null=1$", "sg: sg_next past the end is NULL")
    need(r"^\[SG\] virt_off=1$", "sg: sg_virt applies the segment offset")
    need(r"^\[SG\] empty_len=0$", "sg: the trailing segment stays empty")
    need(r"^\[SG\] map=3$", "sg: dma_map_sg reports every entry")
    need(r"^\[SG\] maps=2$", "sg: zero-length segment is not dispatched")
    need(r"^\[SG\] addr0=1$", "sg: segment 0 maps to its own address")
    need(r"^\[SG\] addr1=1$", "sg: segment 1 maps with the offset applied")
    need(r"^\[SG\] len0=8$", "sg: dma_len mirrors the segment length")
    need(r"^\[SG\] len2=0$", "sg: empty segment stays unmapped")
    need(r"^\[SG\] sync_dev=2$", "sg: sync_for_device touches mapped segments only")
    need(r"^\[SG\] sync_cpu=2$", "sg: sync_for_cpu touches mapped segments only")
    need(r"^\[SG\] unmap=2$", "sg: unmap_sg releases mapped segments")
    need(r"^\[SG\] rollback=0$", "sg: one bad segment fails the whole table")
    need(r"^\[SG\] rollback_unmap=1$", "sg: the mapped segment is unwound")
    need(r"^\[SG\] left=0$", "sg: nothing is left mapped after rollback")
    need(r"^\[SG\] PASS$", "SG PASS")

    # --- dma_pool 定长块池：create 不预分配、对齐/边界在块内挑、复用不打扰
    #     板级、活跃块下 destroy 回 -EBUSY 且一块不放、没 ops 时 alloc 响亮失败 ---
    need(r"^\[DMAPOOL\] noops_create=1$", "pool: create works without board ops")
    need(r"^\[DMAPOOL\] noops_alloc=1$",
         "pool: no ops -> alloc fails loudly")
    need(r"^\[DMAPOOL\] noops_handle=1$", "pool: no ops -> sentinel handle")
    need(r"^\[DMAPOOL\] noops_destroy=0$", "pool: empty pool destroys cleanly")
    need(r"^\[DMAPOOL\] create=1$", "pool: create succeeds")
    need(r"^\[DMAPOOL\] create_board_calls=0$",
         "pool: create does not preallocate")
    need(r"^\[DMAPOOL\] alloc=1$", "pool: first block allocated")
    need(r"^\[DMAPOOL\] align_ok=1$", "pool: dma honours the alignment")
    need(r"^\[DMAPOOL\] dma0=4128$",
         "pool: aligned block starts at the first aligned address")
    need(r"^\[DMAPOOL\] cpu_bump=1$",
         "pool: cpu pointer carries the same offset")
    need(r"^\[DMAPOOL\] total1=1$", "pool: total counts one board block")
    need(r"^\[DMAPOOL\] total2=2$", "pool: second block grows total")
    need(r"^\[DMAPOOL\] board2=2$", "pool: second block asks the board")
    need(r"^\[DMAPOOL\] reuse=1$", "pool: reused block is the freed one")
    need(r"^\[DMAPOOL\] reuse_dma=1$", "pool: reused block keeps its dma")
    need(r"^\[DMAPOOL\] reuse_board=2$",
         "pool: reuse never goes back to the board")
    need(r"^\[DMAPOOL\] reuse_total=2$", "pool: reuse does not grow total")
    need(r"^\[DMAPOOL\] busy_destroy=-16$",
         "pool: destroy with live blocks -> -EBUSY")
    need(r"^\[DMAPOOL\] busy_live=2$", "pool: busy destroy keeps the blocks")
    need(r"^\[DMAPOOL\] busy_frees=0$",
         "pool: busy destroy releases nothing to the board")
    need(r"^\[DMAPOOL\] after_free_live=0$", "pool: all blocks returned")
    need(r"^\[DMAPOOL\] destroy=0$", "pool: destroy after free returns 0")
    need(r"^\[DMAPOOL\] board_free=2$",
         "pool: destroy returns every block to the board")
    need(r"^\[DMAPOOL\] b_create=1$", "pool: boundary pool created")
    need(r"^\[DMAPOOL\] b_alloc=1$", "pool: boundary block allocated")
    need(r"^\[DMAPOOL\] b_dma=8224$",
         "pool: boundary pool skips past the crossing window")
    need(r"^\[DMAPOOL\] b_window=1$",
         "pool: block does not cross the boundary")
    need(r"^\[DMAPOOL\] b_destroy=0$", "pool: boundary pool destroyed")
    need(r"^\[DMAPOOL\] bad_boundary=1$",
         "pool: boundary smaller than size is rejected")
    need(r"^\[DMAPOOL\] PASS$", "DMAPOOL PASS")

    # --- DMA 掩码协商 + dmam 池：设备没挂 dma_mask 指针时设置必须 -EIO（Linux
    #     同口径），掩码一定要记到设备上并成为 required mask 的读数来源，required
    #     永远不低于 32 位；dmam 池在设备卸载时把活跃块强制退回并计数 ---
    need(r"^\[DMAMASK\] no_ptr=-5$",
         "mask: no dma_mask pointer -> -EIO (not -EINVAL)")
    need(r"^\[DMAMASK\] unknown=1$", "mask: required mask is unknown before any set")
    need(r"^\[DMAMASK\] zero=-22$", "mask: zero mask -> -EINVAL")
    need(r"^\[DMAMASK\] set32=0$", "mask: 32-bit mask accepted")
    need(r"^\[DMAMASK\] req32=1$", "mask: required mask reads the device mask")
    need(r"^\[DMAMASK\] set24=0$", "mask: narrower mask accepted")
    need(r"^\[DMAMASK\] req_never_below32=1$",
         "mask: required mask never falls below 32 bits")
    need(r"^\[DMAMASK\] and64=0$", "mask: set_mask_and_coherent ok")
    need(r"^\[DMAMASK\] req64=1$", "mask: required mask follows the coherent mask")
    need(r"^\[DMAMASK\] and_zero=-22$", "mask: and_coherent with 0 -> -EINVAL")
    need(r"^\[DMAMASK\] req_kept=1$",
         "mask: a failed and_coherent leaves the masks alone")
    need(r"^\[DMAMASK\] max_seg=65536$",
         "mask: max segment size defaults to 64 KiB")
    need(r"^\[DMAMASK\] dmam_create=1$", "dmam pool: created")
    need(r"^\[DMAMASK\] dmam_reg=1$", "dmam pool: registered in the device table")
    need(r"^\[DMAMASK\] dmam_alloc=1$", "dmam pool: serves a block")
    need(r"^\[DMAMASK\] dmam_busy=-16$",
         "dmam pool: raw destroy still refuses while busy")
    need(r"^\[DMAMASK\] dmam_forced0=0$",
         "dmam pool: raw destroy forces nothing")
    need(r"^\[DMAMASK\] dmam_release_reg=0$",
         "dmam pool: release_all drains the pool table")
    need(r"^\[DMAMASK\] dmam_release_forced=1$",
         "dmam pool: release_all forces the live block out and counts it")
    need(r"^\[DMAMASK\] dmam_release_free=1$",
         "dmam pool: the forced block goes back to the board exactly once")
    need(r"^\[DMAMASK\] PASS$", "DMAMASK PASS")

    # --- gpiod 数组：一次取全部描述符、active-low 从标志格来、put 后记账回 0；
    #     坏档里第二个编号越界必须整组回卷（-ENODEV 且 requests 留 0） ---
    need(r"^\[GPIOARR\] count=2$", "array: gpiod_count=2")
    need(r"^\[GPIOARR\] ndescs=2$", "array: ndescs=2")
    need(r"^\[GPIOARR\] desc0_low=0$", "array: [0] active high")
    need(r"^\[GPIOARR\] desc1_low=1$", "array: [1] active low")
    need(r"^\[GPIOARR\] requests=3$", "array: both lines requested (2 + key line)")
    need(r"^\[GPIOARR\] after_put=1$", "array: put releases every line it took")
    need(r"^\[GPIOARR\] bad=-19$", "array: invalid cell -> -ENODEV")
    need(r"^\[GPIOARR\] bad_left=1$",
         "array: partial array unwound (only the key line is left)")
    need(r"^\[GPIOARR\] PASS$", "GPIOARR PASS")

    # --- 硬件消抖：没有板级钩子必须 -ENOTSUP（不假装消抖），装了才派发、
    #     卸掉又回到 -ENOTSUP，usec=0 表示关闭 ---
    need(r"^\[DEBOUNCE\] nohook=-95$", "debounce: no hook -> -ENOTSUP")
    need(r"^\[DEBOUNCE\] hook_rc=0$", "debounce: hook accepted")
    need(r"^\[DEBOUNCE\] hook_gpio=6$", "debounce: hook sees the descriptor's gpio")
    need(r"^\[DEBOUNCE\] hook_usec=1000$", "debounce: usec passed through")
    need(r"^\[DEBOUNCE\] calls=1$", "debounce: hook called once")
    need(r"^\[DEBOUNCE\] off_rc=0$", "debounce: 0 disables")
    need(r"^\[DEBOUNCE\] off_usec=0$", "debounce: disable passes usec 0")
    need(r"^\[DEBOUNCE\] unhook=-95$", "debounce: hook removed -> -ENOTSUP")
    need(r"^\[DEBOUNCE\] PASS$", "DEBOUNCE PASS")

    # --- gpio-hog：控制器登记时自动申请两条线并锁方向；active-low 那条 raw
    #     电平取反；chip 注销后 requests 回 0；越界 offset 让整个 chip 注册
    #     回卷（-EINVAL、requests 0、该区间不再有主人） ---
    need(r"^\[HOG\] add=0$", "hog: gpiochip_add_data with hog ok")
    need(r"^\[HOG\] requests=3$", "hog: both lines requested automatically (+ key)")
    need(r"^\[HOG\] gdir2=0$", "hog: offset 2 driven as output")
    need(r"^\[HOG\] dr2=1$", "hog: output-high drives raw 1")
    need(r"^\[HOG\] dr5=0$", "hog: active-low + output-high drives raw 0")
    need(r"^\[HOG\] after_remove=1$", "hog: requests cleared with the chip")
    need(r"^\[HOG\] oob=-22$", "hog: offset past ngpio -> -EINVAL")
    need(r"^\[HOG\] oob_left=1$", "hog: no partial hog left behind")
    need(r"^\[HOG\] oob_valid=0$", "hog: chip registration rolled back")
    need(r"^\[HOG\] PASS$", "HOG PASS")

    # --- 共享线：一条线上两条 action，扇出按登记顺序**全部**调到；第一条说
    #     IRQ_NONE 不许影响第二条；只剩一条 action 时线不许摘 ---
    need(r"^\[IRQSHARE\] req_a=0$", "shared: action A registered")
    need(r"^\[IRQSHARE\] req_b=0$", "shared: action B registered on the same line")
    need(r"^\[IRQSHARE\] a=1$", "shared: A called for a real GIC injection")
    need(r"^\[IRQSHARE\] b=1$", "shared: B called even though A said IRQ_NONE")
    need(r"^\[IRQSHARE\] wrong=0$", "shared: both actions got the right irq/dev_id")
    need(r"^\[IRQSHARE\] after_one=1$", "shared: line stays attached while one action remains")
    need(r"^\[IRQSHARE\] after_all=0$", "shared: last free_irq detaches the line")
    need(r"^\[IRQSHARE\] PASS$", "IRQSHARE PASS")

    # --- 线程化下半部：硬处理器只排队（soft_before=0），ONESHOT 关线，
    #     任务上下文的泵跑完才开线；账本读数全对 ---
    need(r"^\[IRQTHREAD\] req=0$", "threaded: request_threaded_irq ok")
    need(r"^\[IRQTHREAD\] hard=1$", "threaded: hard handler ran in IRQ context")
    need(r"^\[IRQTHREAD\] soft_before=0$",
         "threaded: thread_fn did NOT run in IRQ context")
    need(r"^\[IRQTHREAD\] masked=1$", "threaded: IRQF_ONESHOT masks the line while pending")
    need(r"^\[IRQTHREAD\] pending=1$", "threaded: one bottom half queued")
    need(r"^\[IRQTHREAD\] ran=1$", "threaded: the task-context pump ran it")
    need(r"^\[IRQTHREAD\] soft_after=1$", "threaded: thread_fn ran exactly once")
    need(r"^\[IRQTHREAD\] masked_after=0$", "threaded: line re-enabled after the thread")
    need(r"^\[IRQTHREAD\] pending_after=0$", "threaded: queue drained")
    need(r"^\[IRQTHREAD\] runs=1$", "threaded: runs ledger counts one")
    need(r"^\[IRQTHREAD\] after_free=0$", "threaded: free_irq detaches the line")
    need(r"^\[IRQTHREAD\] PASS$", "IRQTHREAD PASS")

    # --- clk：句柄/引用计数与 prepare-enable 深度在 shim，速率与门控交板级；
    #     没有板级 ops 时频率必须是 0（不知道），设频/取整必须响亮失败，
    #     不许编一个假频率出来 ---
    need(r"^\[CLK\] noops_get=1$", "clk: handle handed out even without board ops")
    need(r"^\[CLK\] noops_rate=0$", "clk: no ops -> rate 0 (unknown, not faked)")
    need(r"^\[CLK\] noops_set=-95$", "clk: no ops -> clk_set_rate -ENOTSUP")
    need(r"^\[CLK\] noops_round=-95$", "clk: no ops -> clk_round_rate -ENOTSUP")
    need(r"^\[CLK\] name_ok=1$", "clk: clk_get_name round-trips the id")
    need(r"^\[CLK\] same=1$", "clk: same (dev,id) reuses the handle")
    need(r"^\[CLK\] prep=0$", "clk: clk_prepare_enable ok")
    need(r"^\[CLK\] enabled1=1$", "clk: enabled after prepare_enable")
    need(r"^\[CLK\] enabled0=0$", "clk: disabled after a balanced disable")
    need(r"^\[CLK\] unbal=2$", "clk: extra disable+unprepare counted as unbalanced, state untouched")
    need(r"^\[CLK\] rate=24000000$", "clk: board get_rate dispatched")
    need(r"^\[CLK\] set=0$", "clk: board set_rate accepted")
    need(r"^\[CLK\] set_calls=1$", "clk: set_rate reached the board exactly once")
    need(r"^\[CLK\] rate_after=48000000$", "clk: rate reflects the board after set")
    need(r"^\[CLK\] round=1008$", "clk: round_rate dispatched to the board")
    need(r"^\[CLK\] unknown_rate=0$", "clk: board-unknown clock -> rate 0")
    need(r"^\[CLK\] optional_null=1$", "clk: devm_clk_get_optional -> NULL for a board-unknown clock")
    need(r"^\[CLK\] devm_rows=1$", "clk: devm_clk_get registered one row")
    need(r"^\[CLK\] devm_after=0$", "clk: devres release put the handle back")
    need(r"^\[CLK\] PASS$", "CLK PASS")

    # --- sysfs：本层只做属性表的语义（登记 / 分组前缀 / mode 判权 / 按名派发 /
    #     emit 按页截断），不做 /sys 文件系统；每条 errno 都是**不同事实**，
    #     不许合并成一个负数，更不许静默成功 ---
    need(r"^\[SYSFS\] create=0$", "sysfs: single attribute registered")
    need(r"^\[SYSFS\] count1=1$", "sysfs: registry counts the attribute")
    need(r"^\[SYSFS\] name0=1$", "sysfs: registered name is the attribute name")
    need(r"^\[SYSFS\] dup=-17$", "sysfs: duplicate name -> -EEXIST")
    need(r"^\[SYSFS\] null=-22$", "sysfs: NULL attribute -> -EINVAL")
    need(r"^\[SYSFS\] toolong=-36$", "sysfs: name too long -> -ENAMETOOLONG (no truncation)")
    need(r"^\[SYSFS\] removed=0$", "sysfs: remove leaves the table empty")
    need(r"^\[SYSFS\] group=0$", "sysfs: attribute group created")
    need(r"^\[SYSFS\] gcount=2$", "sysfs: group registered both attributes")
    need(r"^\[SYSFS\] gname0=1$", "sysfs: group prefix applied to the first name")
    need(r"^\[SYSFS\] gname1=1$", "sysfs: group prefix applied to the second name")
    need(r"^\[SYSFS\] gdup=-17$", "sysfs: duplicate group -> -EEXIST")
    need(r"^\[SYSFS\] gdup_count=2$", "sysfs: failed group left the table untouched")
    need(r"^\[SYSFS\] g2=0$", "sysfs: second group created")
    need(r"^\[SYSFS\] g2count=4$", "sysfs: both groups coexist")
    need(r"^\[SYSFS\] g2gone=2$", "sysfs: remove_group drops only its own attributes")
    need(r"^\[SYSFS\] read_len=2$", "sysfs: read returns the show length")
    need(r"^\[SYSFS\] read_zero=1$", "sysfs: read content comes from the show callback")
    need(r"^\[SYSFS\] write=3$", "sysfs: write returns the store count")
    need(r"^\[SYSFS\] wrote_val=321$", "sysfs: store callback saw the value")
    need(r"^\[SYSFS\] read_back=4$", "sysfs: read back the stored value")
    need(r"^\[SYSFS\] read_back_val=1$", "sysfs: value round-trips through the page")
    need(r"^\[SYSFS\] store_err=-22$", "sysfs: store error is propagated")
    need(r"^\[SYSFS\] ro_write=-13$", "sysfs: write to a read-only attribute -> -EACCES")
    need(r"^\[SYSFS\] missing=-2$", "sysfs: unknown name -> -ENOENT")
    need(r"^\[SYSFS\] small=-22$", "sysfs: buffer smaller than the content -> -EINVAL")
    need(r"^\[SYSFS\] trunc_len=2$", "sysfs: short buffer truncates visibly")
    need(r"^\[SYSFS\] trunc_val=1$", "sysfs: truncated read keeps the prefix")
    need(r"^\[SYSFS\] wo_add=0$", "sysfs: write-only attribute registered")
    need(r"^\[SYSFS\] wo_read=-13$", "sysfs: read of a write-only attribute -> -EACCES")
    need(r"^\[SYSFS\] eio_add=0$", "sysfs: 0644 attribute without a store registered")
    need(r"^\[SYSFS\] eio_write=-5$", "sysfs: missing store -> -EIO (not a silent success)")
    need(r"^\[SYSFS\] emit_len=14$", "sysfs_emit: formatting length")
    need(r"^\[SYSFS\] emit_val=1$", "sysfs_emit: formatting content")
    need(r"^\[SYSFS\] emit_trunc=4095$", "sysfs_emit: truncates at one page - 1")
    need(r"^\[SYSFS\] emit_at_oob=0$", "sysfs_emit_at: past the page writes nothing")
    need(r"^\[SYSFS\] emit_at_neg=0$", "sysfs_emit_at: negative offset writes nothing")
    need(r"^\[SYSFS\] streq_nl=1$", "sysfs_streq: one trailing newline tolerated")
    need(r"^\[SYSFS\] streq_2nl=0$", "sysfs_streq: two newlines differ")
    need(r"^\[SYSFS\] devm_add=0$", "sysfs: devm group registered")
    need(r"^\[SYSFS\] devm_rows=1$", "sysfs: one devres row")
    need(r"^\[SYSFS\] devm_count=2$", "sysfs: devm group attributes exist")
    need(r"^\[SYSFS\] devm_dup=-17$", "sysfs: same devm group twice -> -EEXIST")
    need(r"^\[SYSFS\] leftover_add=0$", "sysfs: non-devm attribute registered")
    need(r"^\[SYSFS\] devm_after=0$", "sysfs: devres rows cleared")
    need(r"^\[SYSFS\] teardown_count=0$", "sysfs: teardown clears the table")
    need(r"^\[SYSFS\] leftover=1$", "sysfs: leftover attribute counted, not silently dropped")
    need(r"^\[SYSFS\] after_read=-2$", "sysfs: leftover entry unreachable after teardown")
    need(r"^\[SYSFS\] PASS$", "SYSFS PASS")
    # --- debugfs：值表登记与按名读写（不做 file_operations / 文件系统）---
    need(r"^\[DBGFS\] dir=1$", "debugfs: root directory created")
    need(r"^\[DBGFS\] count1=1$", "debugfs: registry counts the directory")
    need(r"^\[DBGFS\] name0=1$", "debugfs: root directory name")
    need(r"^\[DBGFS\] dup=0$", "debugfs: duplicate dir -> NULL")
    need(r"^\[DBGFS\] nested_name=1$", "debugfs: parent prefix joined with '/'")
    need(r"^\[DBGFS\] stray=0$", "debugfs: foreign dentry handle rejected")
    need(r"^\[DBGFS\] badparent=0$", "debugfs: non-dir parent rejected")
    need(r"^\[DBGFS\] badparam=0$", "debugfs: NULL value pointer rejected")
    need(r"^\[DBGFS\] u32_len=11$", "debugfs: u32 read length")
    need(r"^\[DBGFS\] u32_val=1$", "debugfs: u32 read is decimal")
    need(r"^\[DBGFS\] u64_len=20$", "debugfs: u64 read length")
    need(r"^\[DBGFS\] u64_val=1$", "debugfs: u64 read uses all 64 bits")
    need(r"^\[DBGFS\] x8_val=1$", "debugfs: x8 read is zero-padded hex")
    need(r"^\[DBGFS\] x32_val=1$", "debugfs: x32 read is zero-padded hex")
    need(r"^\[DBGFS\] bool_Y=1$", "debugfs: bool read is Y when set")
    need(r"^\[DBGFS\] write=3$", "debugfs: write returns the count")
    need(r"^\[DBGFS\] wrote=123$", "debugfs: decimal value stored")
    need(r"^\[DBGFS\] hex_write=4$", "debugfs: 0x prefix accepted")
    need(r"^\[DBGFS\] hex_val=16$", "debugfs: hex value stored")
    need(r"^\[DBGFS\] overflow=-34$", "debugfs: u8 overflow -> -ERANGE")
    need(r"^\[DBGFS\] invalid=-22$", "debugfs: non-numeric -> -EINVAL")
    need(r"^\[DBGFS\] bool_clear=1$", "debugfs: bool write 'n'")
    need(r"^\[DBGFS\] bool_val=0$", "debugfs: bool cleared by 'n'")
    need(r"^\[DBGFS\] eisdir=-21$", "debugfs: read a directory -> -EISDIR")
    need(r"^\[DBGFS\] noent=-2$", "debugfs: unknown name read -> -ENOENT")
    need(r"^\[DBGFS\] missing2=-2$", "debugfs: unknown name write -> -ENOENT")
    need(r"^\[DBGFS\] removed=0$", "debugfs: remove drops dir and children recursively")
    need(r"^\[DBGFS\] stats=0$", "debugfs: stats readable")
    need(r"^\[DBGFS\] stats_dup=1$", "debugfs: stats duplicate counted")
    need(r"^\[DBGFS\] stats_stray=1$", "debugfs: stats foreign handle counted")
    need(r"^\[DBGFS\] stats_badparent=1$", "debugfs: stats bad parent counted")
    need(r"^\[DBGFS\] stats_badparam=1$", "debugfs: stats bad param counted")
    need(r"^\[DBGFS\] stats_eisdir=1$", "debugfs: stats directory access counted")
    need(r"^\[DBGFS\] PASS$", "DBGFS PASS")

    # --- dmaengine：描述符/cookie/提交队列/完成回调/terminate（引擎在板级）---
    need(r"^\[DMAENG\] noeng_errno=-19$", "dmaengine: no engine -> -ENODEV")
    need(r"^\[DMAENG\] register=0$", "dmaengine: engine registered")
    need(r"^\[DMAENG\] req_ok=1$", "dmaengine: two channels by name and by NULL name")
    need(r"^\[DMAENG\] exclusive=1$", "dmaengine: a channel is handed out once")
    need(r"^\[DMAENG\] nofree_errno=-19$", "dmaengine: no free channel -> -ENODEV")
    need(r"^\[DMAENG\] config_rc=0$", "dmaengine: slave config accepted")
    need(r"^\[DMAENG\] config_cb=1$", "dmaengine: board config callback ran")
    need(r"^\[DMAENG\] prep_memcpy=1$", "dmaengine: memcpy descriptor prepared")
    need(r"^\[DMAENG\] cookie1=1$", "dmaengine: cookies start at 1")
    need(r"^\[DMAENG\] status_queued=1$", "dmaengine: submitted -> IN_PROGRESS")
    need(r"^\[DMAENG\] status_done=0$", "dmaengine: completion -> DMA_COMPLETE")
    need(r"^\[DMAENG\] memcpy_data=1$", "dmaengine: memcpy moved the bytes")
    need(r"^\[DMAENG\] residue=0$", "dmaengine: synchronous engine reports no residue")
    need(r"^\[DMAENG\] prep_sg=1$", "dmaengine: slave_sg descriptor prepared")
    need(r"^\[DMAENG\] sg_cookie=2$", "dmaengine: per-channel counter keeps going")
    need(r"^\[DMAENG\] sg_residue=5$", "dmaengine: in-flight residue is the requested length")
    need(r"^\[DMAENG\] sg_status=0$", "dmaengine: sg completion -> DMA_COMPLETE")
    need(r"^\[DMAENG\] sg_data=1$", "dmaengine: segments land back to back at the configured address")
    need(r"^\[DMAENG\] queue_full=0$", "dmaengine: queue full -> cookie 0, not a silent drop")
    need(r"^\[DMAENG\] pending4=4$", "dmaengine: queue depth is what was submitted")
    need(r"^\[DMAENG\] terminate_rc=0$", "dmaengine: terminate succeeds")
    need(r"^\[DMAENG\] stops=1$", "dmaengine: terminate calls the board stop once")
    need(r"^\[DMAENG\] pending0=0$", "dmaengine: terminate drops the queue")
    need(r"^\[DMAENG\] terminated_status=3$", "dmaengine: a dropped cookie reports DMA_ERROR")
    need(r"^\[DMAENG\] fail_status=3$", "dmaengine: failed start reports DMA_ERROR")
    need(r"^\[DMAENG\] fail_pending=0$", "dmaengine: failed start leaves no descriptor behind")
    need(r"^\[DMAENG\] stats_start_errors=1$", "dmaengine: stats start error counted")
    need(r"^\[DMAENG\] desc_max=%d$" % geo["dma_desc_max"],
         "dmaengine: the descriptor table caps prep")
    need(r"^\[DMAENG\] stats_desc_full=1$", "dmaengine: stats descriptor-table full counted")
    need(r"^\[DMAENG\] desc_reclaim=1$", "dmaengine: terminate hands prepared descriptors back")
    need(r"^\[DMAENG\] stats_ok=0$", "dmaengine: stats readable")
    need(r"^\[DMAENG\] stats_releases=2$", "dmaengine: releases counted")
    need(r"^\[DMAENG\] unregister=0$", "dmaengine: engine unregistered")
    need(r"^\[DMAENG\] stats_cleared=0$", "dmaengine: unregister clears the ledger")
    need(r"^\[DMAENG\] noeng_again=-19$", "dmaengine: no engine after unregister")
    need(r"^\[DMAENG\] PASS$", "DMAENG PASS")

    # --- I2C：适配器/客户端/驱动匹配/传输派发/SMBus 助手（控制器在板级）---
    need(r"^\[I2C\] adapter=1$", "i2c: adapter from the board's platform probe")
    need(r"^\[I2C\] unknown_bus=1$", "i2c: unknown bus number -> NULL")
    need(r"^\[I2C\] bad_addr=1$", "i2c: out-of-range address -> NULL")
    need(r"^\[I2C\] client=1$", "i2c: client created")
    need(r"^\[I2C\] stats_ok=0$", "i2c: stats readable")
    need(r"^\[I2C\] adapters=1$", "i2c: one adapter")
    need(r"^\[I2C\] clients=1$", "i2c: one client")
    need(r"^\[I2C\] probes=1$", "i2c: client driver probed on registration")
    need(r"^\[I2C\] probe_failures=0$", "i2c: probe did not fail")
    need(r"^\[I2C\] read_rc=1$", "i2c: sysfs temp1_input readable")
    need(r"^\[I2C\] temp_milli=0$", "i2c: temperature register read (tmp105 reset 0 C)")
    need(r"^\[I2C\] tlow_raw=19200$",
         "i2c: T_LOW raw word read back through SMBus (75.0 C)")
    need(r"^\[I2C\] tlow_milli=75000$", "i2c: T_LOW millidegree via sysfs")
    need(r"^\[I2C\] smbus_temp_raw=0$", "i2c: temperature via SMBus helper")
    need(r"^\[I2C\] write_rc=6$", "i2c: sysfs temp1_max store accepted")
    need(r"^\[I2C\] max_rc=1$", "i2c: sysfs temp1_max readable")
    need(r"^\[I2C\] max_milli=60000$", "i2c: stored limit read back")
    need(r"^\[I2C\] max_raw=15360$",
         "i2c: the limit really reached the device register")
    need(r"^\[I2C\] write_range=-22$", "i2c: out-of-range store -> -EINVAL")
    need(r"^\[I2C\] max_milli2=60000$", "i2c: rejected store keeps the old value")
    need(r"^\[I2C\] transfers=7$", "i2c: transfer count")
    need(r"^\[I2C\] msgs=13$", "i2c: message count (reads 2 msgs, word write 1)")
    need(r"^\[I2C\] smbus=7$", "i2c: smbus helper count")
    need(r"^\[I2C\] xfer_errors=0$", "i2c: no failed transfer")
    need(r"^\[I2C\] clients_after=0$", "i2c: unregister drops the client")
    need(r"^\[I2C\] gone=1$", "i2c: sysfs group removed on unregister")
    need(r"^\[I2C\] PASS$", "I2C PASS")

    # --- SPI：控制器/设备/驱动表 + 消息泵 + 控制器真寄存器读数（ECSPI4）---
    need(r"^\[SPI\] ctlr=1$", "spi: controller from the board's platform probe")
    need(r"^\[SPI\] unknown_bus=1$", "spi: unknown bus number -> NULL")
    need(r"^\[SPI\] bad_cs=1$", "spi: out-of-range chip select -> NULL")
    need(r"^\[SPI\] bad_speed=1$", "spi: speed above the controller max refused")
    need(r"^\[SPI\] bad_name=1$",
         "spi: over-long modalias refused (not truncated)")
    need(r"^\[SPI\] device=1$", "spi: client device created and probed")
    need(r"^\[SPI\] stats_ok=0$", "spi: stats readable")
    need(r"^\[SPI\] controllers=1$", "spi: one controller")
    need(r"^\[SPI\] devices=1$", "spi: one device")
    need(r"^\[SPI\] drivers=1$", "spi: one driver")
    need(r"^\[SPI\] probes=1$", "spi: client probed on registration")
    need(r"^\[SPI\] probe_failures=0$", "spi: probe did not fail")
    need(r"^\[SPI\] cs_conflict=1$", "spi: duplicate chip select refused")
    need(r"^\[SPI\] jedec_rc=1$", "spi: sysfs jedec_id readable")
    need(r"^\[SPI\] jedec=2105364$",
         "spi: JEDEC id read through the bus (Micron M25P80, 0x202014)")
    need(r"^\[SPI\] partname_rc=1$", "spi: sysfs partname readable")
    need(r"^\[SPI\] partname=1$", "spi: partname lookup says m25p80")
    need(r"^\[SPI\] rdid_rc=0$", "spi: direct write_then_read rdid succeeded")
    need(r"^\[SPI\] rdid=2105364$",
         "spi: direct and sysfs reads agree (no shortcut behind sysfs)")
    need(r"^\[SPI\] status_rc=1$", "spi: status register read (last bus op)")
    need(r"^\[SPI\] status=0$", "spi: status register is clean")
    need(r"^\[SPI\] ecspi_stat_rc=0$", "spi: controller register readout")
    need(r"^\[SPI\] cs_asserts=4$", "spi: chip select really asserted per message")
    need(r"^\[SPI\] ecspi_bytes=23$",
         "spi: byte count matches the message ledger (4 tx + 19 rx)")
    need(r"^\[SPI\] conreg_en=1$",
         "spi: ECSPI CONREG kept EN set (EN=0 drops TXDATA)")
    need(r"^\[SPI\] conreg_chmode0=1$", "spi: channel 0 master mode kept")
    need(r"^\[SPI\] statreg_tc=0$", "spi: transfer-complete flag was cleared")
    need(r"^\[SPI\] stats_ok2=0$", "spi: stats readable after transfers")
    need(r"^\[SPI\] messages=4$", "spi: message count")
    need(r"^\[SPI\] transfers=8$", "spi: transfer-segment count")
    need(r"^\[SPI\] tx_bytes=4$", "spi: tx byte count")
    need(r"^\[SPI\] rx_bytes=19$", "spi: rx byte count")
    need(r"^\[SPI\] xfer_errors=0$", "spi: no failed transfer")
    need(r"^\[SPI\] devices_after=0$", "spi: unregister drops the device")
    need(r"^\[SPI\] gone=1$", "spi: sysfs group removed on unregister")
    need(r"^\[SPI\] PASS$", "SPI PASS")

    # --- IOMMU：域/设备绑定/映射账本（页表与 TLB 在板级 ops）---
    need(r"^\[IOMMU\] ops_prev_null=1$", "iommu: no board ops installed yet")
    need(r"^\[IOMMU\] noops_domain=1$",
         "iommu: no ops -> domain_alloc is NULL (no fake identity)")
    need(r"^\[IOMMU\] domain=1$", "iommu: domain allocated with board ops")
    need(r"^\[IOMMU\] past_window=-22$", "iommu: iova past the window refused")
    need(r"^\[IOMMU\] unaligned=-22$", "iommu: unaligned iova refused")
    need(r"^\[IOMMU\] prot_zero=-22$", "iommu: no access bits refused")
    need(r"^\[IOMMU\] bad_rejected=1$",
         "iommu: rejected requests never reached the board")
    need(r"^\[IOMMU\] map1=0$", "iommu: map succeeds")
    need(r"^\[IOMMU\] map2=0$", "iommu: second disjoint map succeeds")
    need(r"^\[IOMMU\] pa_off=1$",
         "iommu: iova_to_phys keeps the offset inside the mapping")
    need(r"^\[IOMMU\] pa_absent=1$", "iommu: unmapped iova reads 0")
    need(r"^\[IOMMU\] overlap=-17$", "iommu: overlapping iova refused (-EEXIST)")
    need(r"^\[IOMMU\] unmap_half=0$", "iommu: partial unmap is refused")
    need(r"^\[IOMMU\] unmap_whole=8192$", "iommu: whole entry unmapped returns size")
    need(r"^\[IOMMU\] attach=0$", "iommu: device attached to the domain")
    need(r"^\[IOMMU\] attach_twice=-16$", "iommu: second attach refused (-EBUSY)")
    need(r"^\[IOMMU\] for_dev=1$", "iommu: get_domain_for_dev returns the domain")
    need(r"^\[IOMMU\] fault_nohandler=-22$",
         "iommu: fault without a handler is refused")
    need(r"^\[IOMMU\] fault_rc=0$", "iommu: handled fault returns 0")
    need(r"^\[IOMMU\] fault_calls=1$", "iommu: handler called once")
    need(r"^\[IOMMU\] fault_iova=1$", "iommu: handler sees the fault address")
    need(r"^\[IOMMU\] domains=1$", "iommu: one domain live")
    need(r"^\[IOMMU\] mappings=1$", "iommu: one mapping live after the unmap")
    need(r"^\[IOMMU\] mapped_bytes=4096$", "iommu: mapped bytes accounted")
    need(r"^\[IOMMU\] attached=1$", "iommu: one device attached")
    need(r"^\[IOMMU\] maps=2$", "iommu: successful maps counted")
    need(r"^\[IOMMU\] unmaps=1$", "iommu: unmaps counted")
    need(r"^\[IOMMU\] unmap_misses=1$", "iommu: partial unmap counted as a miss")
    need(r"^\[IOMMU\] bad_param=3$", "iommu: bad_param counts the three refusals")
    need(r"^\[IOMMU\] overlap_n=1$", "iommu: overlap counted")
    need(r"^\[IOMMU\] no_ops=1$", "iommu: no_ops counted")
    need(r"^\[IOMMU\] tlb_syncs=3$",
         "iommu: tlb_sync called after each map and unmap")
    need(r"^\[IOMMU\] faults=2$", "iommu: faults counted")
    need(r"^\[IOMMU\] faults_handled=1$", "iommu: handled faults counted")
    need(r"^\[IOMMU\] faults_unhandled=1$", "iommu: unhandled faults counted")
    need(r"^\[IOMMU\] phys_mismatch=0$",
         "iommu: page table agrees with the ledger")
    need(r"^\[IOMMU\] after_domains=0$", "iommu: domain freed")
    need(r"^\[IOMMU\] after_mappings=0$", "iommu: freeing the domain drops mappings")
    need(r"^\[IOMMU\] after_attached=0$", "iommu: freeing the domain detaches devices")
    need(r"^\[IOMMU\] unmap_calls=2$",
         "iommu: the board's unmap saw the explicit unmap and the domain free")
    need(r"^\[IOMMU\] domain_frees=1$", "iommu: domain_free reached the board")
    need(r"^\[IOMMU\] freed_map=-22$", "iommu: a freed domain refuses maps")
    need(r"^\[IOMMU\] dma_domain=1$", "iommu: a DMA-type domain allocates too")
    need(r"^\[IOMMU\] PASS$", "IOMMU PASS")

    # --- GPIO 中断链：一条真设备的低电平从「片上输出低」→ ICR 编程 →
    #     ISR 置位 → 合并线 → 级联父线(98) → GIC → generic_handle_irq →
    #     子线处理器 → disable_irq_nosync。四类证据各管一段：
    #       · probe 行 + regs：连线与触发类型落到了寄存器上；
    #       · GIC 的 pend/enab：合并线真的进了控制器、这条 SPI 真的使能；
    #       · count/need_rearm：处理器真被叫到，且中断被关掉等 rearm；
    #       · domains/maps/descs/generic/chained：走的是域层+级联，不是直接
    #         调函数（chained==2 说明两条中断各过一次父线）。
    need(r"^ark-gpio-key\.0: gpio-key gpio=8 virq=%d level=low"
         % (dbase + 8), "gpio-key bound line 8 to its domain virq")
    need(r"^\[GPIOIRQ\] gpio=8$", "gpioirq: handler reports gpio 8")
    need(r"^\[GPIOIRQ\] virq=%d$" % (dbase + 8),
         "gpioirq: virq = domain base + 8")
    need(r"^\[GPIOIRQ\] virq_base=%d$" % dbase, "gpioirq: domain base")
    need(r"^\[GPIOIRQ\] count1=1$", "gpioirq: first interrupt reached the handler")
    need(r"^\[GPIOIRQ\] need_rearm1=1$",
         "gpioirq: handler disabled its own line (level source would re-fire)")
    need(r"^\[GPIOIRQ\] rearm=0$", "gpioirq: rearm accepted")
    need(r"^\[GPIOIRQ\] count2=2$", "gpioirq: rearm re-armed the same line")
    need(r"^\[GPIOIRQ\] need_rearm2=1$", "gpioirq: second interrupt handled too")
    need(r"^\[GPIOIRQ\] gic_enab98=1$",
         "gpioirq: the merge SPI (INTID 98) is enabled in GICD_ISENABLER word 3")
    need(r"^\[GPIOIRQ\] gic_pend98=0$",
         "gpioirq: the merge line is no longer pending (it was acknowledged)")

    # 寄存器面：ICR 上 line 8 的两位必须是 00（低电平）；ISR 的 bit8 必须还
    # 立着（QEMU 的电平型 ISR 只置不清，处理器关掉 IMR 后就停在那儿）。
    for tag in ("before", "after1", "after2"):
        m = re.search(r"^\[GPIOIRQ\] regs %s icr1=([0-9A-Fa-f]{8}) "
                      r"icr2=([0-9A-Fa-f]{8}) imr=([0-9A-Fa-f]{8}) "
                      r"isr=([0-9A-Fa-f]{8})$" % tag, text, re.M)
        if not m:
            problems.append("gpioirq: missing/incomplete regs %s line" % tag)
            continue
        icr1 = int(m.group(1), 16)
        isr = int(m.group(4), 16)
        if ((icr1 >> 16) & 0x3) != 0:
            problems.append("gpioirq: regs %s: line 8 is not coded as low level "
                            "(icr1=%08x)" % (tag, icr1))
        if (isr & 0x100) == 0:
            problems.append("gpioirq: regs %s: ISR bit8 not set (isr=%08x) — "
                            "the pin level never latched" % (tag, isr))

    need(r"^\[GPIOIRQ\] domains=%d$" % num,
         "gpioirq: one irq_domain per controller")
    need(r"^\[GPIOIRQ\] maps=%d$" % (num * lines),
         "gpioirq: every line got a mapping")
    need(r"^\[GPIOIRQ\] descs=%d$" % (num * lines + 2 * num),
         "gpioirq: desc table = %d domains x %d + %d parent lines x 2"
         % (num, lines, num))
    need(r"^\[GPIOIRQ\] generic=2$",
         "gpioirq: two interrupts went through generic_handle_irq")
    need(r"^\[GPIOIRQ\] chained=2$",
         "gpioirq: two interrupts came through the chained parent line")
    need(r"^\[GPIOIRQ\] bad=0$", "gpioirq: no bad domain/chip calls")
    need(r"^\[GPIOIRQ\] type_missing=0$",
         "gpioirq: trigger type was programmed for both requests")
    # 唤醒源与亲和性（2026-12-02）：这两块的价值全在「答不上来时怎么拒绝」，
    # 所以判据是**具体的拒绝码**而不是「调用过」：
    #   - 本档 irq_chip 没有 irq_set_wake（i.MX6UL 的唤醒在 GPC）⇒ -EOPNOTSUPP(95)；
    #   - 拒绝之后 wake_depth 必须还是 0（fail-closed，不替控制器答应）；
    #   - 亲和性带 CPU0 接受，空掩码 / CPU1 一律 -EINVAL(22)，且不被悄悄改写。
    need(r"^\[GPIOIRQ\] wake_rc=-95$",
         "gpioirq: wake on a chip without irq_set_wake must be -EOPNOTSUPP")
    need(r"^\[GPIOIRQ\] wake_depth=0$",
         "gpioirq: a refused wake must not be accounted")
    need(r"^\[GPIOIRQ\] aff_hint_rc=0$", "gpioirq: hint with CPU0 accepted")
    need(r"^\[GPIOIRQ\] aff_empty_rc=-22$", "gpioirq: empty mask refused")
    need(r"^\[GPIOIRQ\] aff_cpu1_rc=-22$",
         "gpioirq: a mask without CPU0 refused, not rewritten")
    need(r"^\[GPIOIRQ\] wake_lines=0$", "gpioirq: no line left armed")
    need(r"^\[GPIOIRQ\] wake_refused=1$", "gpioirq: one wake refusal counted")
    need(r"^\[GPIOIRQ\] affinity_set=1$", "gpioirq: one affinity accepted")
    need(r"^\[GPIOIRQ\] affinity_refused=2$",
         "gpioirq: two affinity refusals counted")
    need(r"^\[GPIOIRQ\] PASS$", "GPIOIRQ PASS")

    if "wait1_timeout" in text or "wait2_timeout" in text:
        problems.append("gpioirq: the handler never ran (wait timed out)")

    # --- /sys（ldrvfs）：sysfs 属性表与 debugfs 值表在 VFS 下的只读视图。
    #     路径相对 /sys：devices/<dev>/<attr>、kernel/debug/<key>。要求列出来的
    #     名字都在登记表里（不编）、读出来的值与 show 输出一致（现读现生成）、
    #     写走 store、只读属性 -EROFS、不存在的 -ENOENT、目录不能 open 当文件、
    #     设备注销后立刻从 /sys 消失。 ---
    if ldrvfs:
        need(r"^\[LDRVFS\] vfs_init=0$", "ldrvfs: vfs mounted")
        need(r"^\[LDRVFS\] root_count=2$", "ldrvfs: /sys has two entries")
        need(r"^\[LDRVFS\] root_dirs=2$",
             "ldrvfs: devices and kernel are both directories")
        need(r"^\[LDRVFS\] root_devices=1$",
             "ldrvfs: /sys/devices listed from the registry")
        need(r"^\[LDRVFS\] root_kernel=1$", "ldrvfs: /sys/kernel listed")
        need(r"^\[LDRVFS\] stale_dev=0$",
             "ldrvfs: unregistered device no longer listed (no shell device)")
        need(r"^\[LDRVFS\] dev_is_dir=%d$" % devices,
             "ldrvfs: stat says directory for /sys/devices (S_IFDIR)")
        need(r"^\[LDRVFS\] add_rw=0$", "ldrvfs: probe device created")
        need(r"^\[LDRVFS\] add_ro=0$", "ldrvfs: its attributes added")
        need(r"^\[LDRVFS\] probe_dir=1$",
             "ldrvfs: /sys/devices/ldrvfs-probe appears")
        need(r"^\[LDRVFS\] attr_count=2$",
             "ldrvfs: both attributes listed")
        need(r"^\[LDRVFS\] attr_files=2$",
             "ldrvfs: attributes are files, not directories")
        need(r"^\[LDRVFS\] attr_val=1$", "ldrvfs: ldrvfs_val listed")
        need(r"^\[LDRVFS\] val_len=2$",
             "ldrvfs: read length = rendered page")
        need(r"^\[LDRVFS\] val_read=1$", "ldrvfs: show callback reached via read")
        need(r"^\[LDRVFS\] val_write=2$", "ldrvfs: write went to the store")
        need(r"^\[LDRVFS\] val_word=61$",
             "ldrvfs: store received the bytes without a trailing newline")
        need(r"^\[LDRVFS\] val_readback=1$",
             "ldrvfs: read-back renders the stored value")
        need(r"^\[LDRVFS\] ro_write=-9$",
             "ldrvfs: read-only attribute refused with -EROFS")
        need(r"^\[LDRVFS\] noent=-1$",
             "ldrvfs: unknown attribute is -ENOENT, never invented")
        need(r"^\[LDRVFS\] open_dir=-1$",
             "ldrvfs: opening a directory for read is refused")
        need(r"^\[LDRVFS\] dbg_dir=1$", "ldrvfs: debugfs dir listed")
        need(r"^\[LDRVFS\] dbg_add=1$", "ldrvfs: debugfs value added")
        need(r"^\[LDRVFS\] dbg_root=0$",
             "ldrvfs: /sys/kernel/debug lists from the value registry")
        need(r"^\[LDRVFS\] dbg_sub_count=1$",
             "ldrvfs: subdirectory listed once (no duplicates)")
        need(r"^\[LDRVFS\] dbg_sub_file=1$",
             "ldrvfs: the value inside the subdirectory is a file")
        need(r"^\[LDRVFS\] dbg_len=2$", "ldrvfs: debugfs read length")
        need(r"^\[LDRVFS\] dbg_val=1$", "ldrvfs: debugfs value read back")
        need(r"^\[LDRVFS\] dbg_write=2$",
             "ldrvfs: debugfs write accepted the decimal")
        need(r"^\[LDRVFS\] dbg_word=42$", "ldrvfs: debugfs value decoded to 42")
        need(r"^\[LDRVFS\] dbg_readback=1$",
             "ldrvfs: debugfs read-back renders the new value")
        need(r"^\[LDRVFS\] dbg_noent=-1$",
             "ldrvfs: unknown debugfs key is -ENOENT")
        need(r"^\[LDRVFS\] drop_dev=0$", "ldrvfs: probe device removed")
        need(r"^\[LDRVFS\] drop_path=-1$",
             "ldrvfs: removed device disappears from /sys at once")
        need(r"^\[LDRVFS\] PASS$", "LDRVFS PASS")
    else:
        if re.search(r"^\[LDRVFS\]", text, re.M):
            problems.append("LDRVFS lines present although the switch is 0")

    # --- 任何失败/中止都不能出现 ---
    for bad_tok in ("FAIL", "A7 FATAL", "A7 FAULT", "A7 USER FAULT", "STK"):
        if bad_tok in text:
            problems.append("unexpected %r in serial output" % bad_tok)

    return problems


# ----------------------------------------------------------------------
# 自检：好日志必过，坏日志必被抓
# ----------------------------------------------------------------------
def _synthetic(geo, **over):
    num = geo["num"]
    lines = geo["lines"]
    total = num * lines
    heap_used = over.get("heap_used", 728)
    peak = over.get("peak", 768)
    devres = over.get("devres", 12)
    dbase = geo["domain_base"]
    rows = []
    for i, base in enumerate(geo["bases"]):
        rows.append("imx6ul-gpio.%d: imx6ul-gpio base=0x%x ngpio=%d irq=%d "
                    "irq_hi=%d gdir=0x%08x dr=0x%08x psr=0x%08x"
                    % (i, over.get("base_%d" % i, base), lines,
                       over.get("irq_%d" % i, geo["irqs"][i]),
                       over.get("irqhi_%d" % i, geo["irqs"][i] + 1), 0, 0, 0))
    rows += [
        "ark-ldrv-probe-fail.0: intentional failure (negative probe)",
        "[ldrv] ark-ldrv-probe-fail: probe failed rc=-%d" % over.get("fail_rc", 5),
        "[LDRV] init=%d" % over.get("init", 0),
        "[LDRV] bus devices=%d probed=%d failed=1"
        % (over.get("devices", num + 4), over.get("probed", num + 3)),
        "[LDRV] valid 0=1 31=1 %d=1 %d=1 %d=0"
        % (lines, total - 1, over.get("valid_total", total)),
        "[LDRV] req=%d" % over.get("req", 0),
        "[LDRV] out1=%d" % over.get("out1", 0),
        "[LDRV] regs out1 gdir=%08x dr=00000020 psr=00000000" % 0x20,
        "[LDRV] get1=%d" % over.get("get1", 1),
        "[LDRV] regs set0 gdir=%08x dr=00000000 psr=00000000" % 0x20,
        "[LDRV] get0=%d" % over.get("get0", 0),
        "[LDRV] in=0",
        "[LDRV] dir_in=%d" % over.get("dir_in", 1),
        "[LDRV] req_dup=%d" % over.get("req_dup", -16),
        "[LDRV] req_bad=%d" % over.get("req_bad", -22),
        "[LDRV] noreq=%d" % over.get("noreq", -1),
        "[LDRV] to_irq=%d" % over.get("to_irq", dbase + 5),
        "[LDRV] to_irq_b1=%d" % over.get("to_irq_b1", dbase + lines + 5),
        "[LDRV] to_irq_end=%d"
        % over.get("to_irq_end",
                   dbase + (num - 1) * lines + lines - 1),
        "[LDRV] regs after-free gdir=%08x dr=00000000 psr=00000000" % over.get("relay", 0),
        "[LDRV] stats devices=%d drivers=5 probed=%d failed=1 chips=%d "
        "gpios=%d requests=1 heap_used=%d peak=%d fail=0 devres=%d"
        % (over.get("devices", num + 4), over.get("probed", num + 3), num,
           total, heap_used, peak, devres),
    ]
    if over.get("pass", True):
        rows.append("[LDRV] PASS")
    rows += [
        "[GPIOD] count_null=1",
        "[GPIOD] count_reset=1",
        "[GPIOD] get_hi_err=0",
        "[GPIOD] get_lo_err=0",
        "[GPIOD] lo_active_low=1",
        "[GPIOD] out_low_raw=1",
        "[GPIOD] out_low_logic=0",
        "[GPIOD] set1_raw=0",
        "[GPIOD] set1_logic=1",
        "[GPIOD] to_irq=%d" % over.get("gpiod_to_irq", dbase + 7),
        "[GPIOD] noent=%d" % over.get("gpiod_noent", -2),
        "[GPIOD] requests_after_put=%d" % over.get("gpiod_req", 1),
        "[GPIOD] devm_err=0",
        "[GPIOD] devm_requests=%d" % over.get("gpiod_devm", 2),
        "[GPIOD] devm_after_release=%d" % over.get("gpiod_devm_after", 1),
    ]
    if over.get("gpiod_pass", True):
        rows.append("[GPIOD] PASS")
    rows += [
        "[REGMAP] init_err=%d" % over.get("rm_init", 0),
        "[REGMAP] read_gdir=%d" % over.get("rm_read", 0),
        "[REGMAP] write_bit5=%d" % over.get("rm_write", 0),
        "[REGMAP] gdir_bit5_set=%d" % over.get("rm_bit5", 32),
        "[REGMAP] update_clr=%d" % over.get("rm_upd", 0),
        "[REGMAP] gdir_bit5_clr=%d" % over.get("rm_bit5c", 0),
        "[REGMAP] oob=%d" % over.get("rm_oob", -5),
        "[REGMAP] devm_err=0",
        "[REGMAP] devm_used=%d" % over.get("rm_devm", 1),
        "[REGMAP] devm_after=%d" % over.get("rm_after", 0),
    ]
    if over.get("regmap_pass", True):
        rows.append("[REGMAP] PASS")
    rows += [
        "[PINCTRL] get_err=%d" % over.get("pnc_get", 0),
        "[PINCTRL] lookup_default=%d" % over.get("pnc_lud", 0),
        "[PINCTRL] lookup_sleep=%d" % over.get("pnc_lus", 0),
        "[PINCTRL] lookup_nope=%d" % over.get("pnc_lun", -19),
        "[PINCTRL] select_nohook=%d" % over.get("pnc_nohook", -95),
        "[PINCTRL] apply_default=%d" % over.get("pnc_apd", 0),
        "[PINCTRL] hook_default=%d" % over.get("pnc_hkd", 1),
        "[PINCTRL] apply_sleep=%d" % over.get("pnc_aps", 0),
        "[PINCTRL] hook_sleep=%d" % over.get("pnc_hks", 1),
        "[PINCTRL] hook_calls=%d" % over.get("pnc_calls", 2),
        "[PINCTRL] devm_err=0",
        "[PINCTRL] devm_used=%d" % over.get("pnc_devm", 1),
        "[PINCTRL] devm_after_put=%d" % over.get("pnc_after", 0),
    ]
    if over.get("pinctrl_pass", True):
        rows.append("[PINCTRL] PASS")
    rows += [
        "[DMA] ops_prev_null=%d" % over.get("dma_prev", 1),
        "[DMA] noops_alloc_null=%d" % over.get("dma_noalloc", 1),
        "[DMA] noops_map_err=%d" % over.get("dma_nomap", 1),
        "[DMA] alloc_err=%d" % over.get("dma_alloc", 0),
        "[DMA] handle_identity=%d" % over.get("dma_handle", 1),
        "[DMA] map_identity=%d" % over.get("dma_map", 1),
        "[DMA] dir_to_device=%d" % over.get("dma_dir", 0),
        "[DMA] sync_dev=%d" % over.get("dma_sdev", 1),
        "[DMA] sync_cpu=%d" % over.get("dma_scpu", 1),
        "[DMA] unmap=%d" % over.get("dma_unmap", 1),
        "[DMA] dmam_used=%d" % over.get("dma_used", 1),
        "[DMA] dmam_full_err=%d" % over.get("dma_full", 1),
        "[DMA] dmam_after=%d" % over.get("dma_after", 1),
        "[DMA] mask_noptr=%d" % over.get("dma_mask_noptr", -5),
        "[DMA] mask_bad=%d" % over.get("dma_mask", -22),
    ]
    if over.get("dma_pass", True):
        rows.append("[DMA] PASS")
    rows += [
        "[SG] nents=%d" % over.get("sg_nents", 3),
        "[SG] last=%d" % over.get("sg_last", 1),
        "[SG] next_null=%d" % over.get("sg_nextnull", 1),
        "[SG] virt_off=%d" % over.get("sg_virtoff", 1),
        "[SG] empty_len=%d" % over.get("sg_emptylen", 0),
        "[SG] map=%d" % over.get("sg_map", 3),
        "[SG] maps=%d" % over.get("sg_maps", 2),
        "[SG] addr0=%d" % over.get("sg_addr0", 1),
        "[SG] addr1=%d" % over.get("sg_addr1", 1),
        "[SG] len0=%d" % over.get("sg_len0", 8),
        "[SG] len2=%d" % over.get("sg_len2", 0),
        "[SG] sync_dev=%d" % over.get("sg_syncdev", 2),
        "[SG] sync_cpu=%d" % over.get("sg_synccpu", 2),
        "[SG] unmap=%d" % over.get("sg_unmap", 2),
        "[SG] rollback=%d" % over.get("sg_rollback", 0),
        "[SG] rollback_unmap=%d" % over.get("sg_rollunmap", 1),
        "[SG] left=%d" % over.get("sg_left", 0),
    ]
    if over.get("sg_pass", True):
        rows.append("[SG] PASS")
    rows += [
        "[DMAPOOL] noops_create=%d" % over.get("dp_noops_create", 1),
        "[DMAPOOL] noops_alloc=%d" % over.get("dp_noops_alloc", 1),
        "[DMAPOOL] noops_handle=%d" % over.get("dp_noops_handle", 1),
        "[DMAPOOL] noops_destroy=%d" % over.get("dp_noops_destroy", 0),
        "[DMAPOOL] create=%d" % over.get("dp_create", 1),
        "[DMAPOOL] create_board_calls=%d" % over.get("dp_create_calls", 0),
        "[DMAPOOL] alloc=%d" % over.get("dp_alloc", 1),
        "[DMAPOOL] align_ok=%d" % over.get("dp_align", 1),
        "[DMAPOOL] dma0=%d" % over.get("dp_dma0", 4128),
        "[DMAPOOL] cpu_bump=%d" % over.get("dp_cpubump", 1),
        "[DMAPOOL] total1=%d" % over.get("dp_total1", 1),
        "[DMAPOOL] total2=%d" % over.get("dp_total2", 2),
        "[DMAPOOL] board2=%d" % over.get("dp_board2", 2),
        "[DMAPOOL] reuse=%d" % over.get("dp_reuse", 1),
        "[DMAPOOL] reuse_dma=%d" % over.get("dp_reuse_dma", 1),
        "[DMAPOOL] reuse_board=%d" % over.get("dp_reuse_board", 2),
        "[DMAPOOL] reuse_total=%d" % over.get("dp_reuse_total", 2),
        "[DMAPOOL] busy_destroy=%d" % over.get("dp_busy", -16),
        "[DMAPOOL] busy_live=%d" % over.get("dp_busy_live", 2),
        "[DMAPOOL] busy_frees=%d" % over.get("dp_busy_frees", 0),
        "[DMAPOOL] after_free_live=%d" % over.get("dp_after_live", 0),
        "[DMAPOOL] destroy=%d" % over.get("dp_destroy", 0),
        "[DMAPOOL] board_free=%d" % over.get("dp_board_free", 2),
        "[DMAPOOL] b_create=%d" % over.get("dp_b_create", 1),
        "[DMAPOOL] b_alloc=%d" % over.get("dp_b_alloc", 1),
        "[DMAPOOL] b_dma=%d" % over.get("dp_b_dma", 8224),
        "[DMAPOOL] b_window=%d" % over.get("dp_b_window", 1),
        "[DMAPOOL] b_destroy=%d" % over.get("dp_b_destroy", 0),
        "[DMAPOOL] bad_boundary=%d" % over.get("dp_bad_boundary", 1),
    ]
    if over.get("dmapool_pass", True):
        rows.append("[DMAPOOL] PASS")
        rows.append("[DMAMASK] no_ptr=%d" % over.get("dm_no_ptr", -5))
        rows.append("[DMAMASK] unknown=%d" % over.get("dm_unknown", 1))
        rows.append("[DMAMASK] zero=%d" % over.get("dm_zero", -22))
        rows.append("[DMAMASK] set32=%d" % over.get("dm_set32", 0))
        rows.append("[DMAMASK] req32=%d" % over.get("dm_req32", 1))
        rows.append("[DMAMASK] set24=%d" % over.get("dm_set24", 0))
        rows.append("[DMAMASK] req_never_below32=%d"
                    % over.get("dm_req_min32", 1))
        rows.append("[DMAMASK] and64=%d" % over.get("dm_and64", 0))
        rows.append("[DMAMASK] req64=%d" % over.get("dm_req64", 1))
        rows.append("[DMAMASK] and_zero=%d" % over.get("dm_and_zero", -22))
        rows.append("[DMAMASK] req_kept=%d" % over.get("dm_req_kept", 1))
        rows.append("[DMAMASK] max_seg=%d" % over.get("dm_max_seg", 0x10000))
        rows.append("[DMAMASK] dmam_create=%d" % over.get("dm_create", 1))
        rows.append("[DMAMASK] dmam_reg=%d" % over.get("dm_reg", 1))
        rows.append("[DMAMASK] dmam_alloc=%d" % over.get("dm_alloc", 1))
        rows.append("[DMAMASK] dmam_busy=%d" % over.get("dm_busy", -16))
        rows.append("[DMAMASK] dmam_forced0=%d" % over.get("dm_forced0", 0))
        rows.append("[DMAMASK] dmam_release_reg=%d" % over.get("dm_rel_reg", 0))
        rows.append("[DMAMASK] dmam_release_forced=%d"
                    % over.get("dm_rel_forced", 1))
        rows.append("[DMAMASK] dmam_release_free=%d" % over.get("dm_rel_free", 1))
        rows.append("[DMAMASK] PASS")
    rows += [
        "[GPIOARR] count=%d" % over.get("ga_count", 2),
        "[GPIOARR] ndescs=%d" % over.get("ga_ndescs", 2),
        "[GPIOARR] desc0_low=%d" % over.get("ga_low0", 0),
        "[GPIOARR] desc1_low=%d" % over.get("ga_low1", 1),
        "[GPIOARR] requests=%d" % over.get("ga_req", 3),
        "[GPIOARR] after_put=%d" % over.get("ga_after", 1),
        "[GPIOARR] bad=%d" % over.get("ga_bad", -19),
        "[GPIOARR] bad_left=%d" % over.get("ga_badleft", 1),
    ]
    if over.get("gpioarr_pass", True):
        rows.append("[GPIOARR] PASS")
    rows += [
        "[DEBOUNCE] nohook=%d" % over.get("db_nohook", -95),
        "[DEBOUNCE] hook_rc=%d" % over.get("db_rc", 0),
        "[DEBOUNCE] hook_gpio=%d" % over.get("db_gpio", 6),
        "[DEBOUNCE] hook_usec=%d" % over.get("db_usec", 1000),
        "[DEBOUNCE] calls=%d" % over.get("db_calls", 1),
        "[DEBOUNCE] off_rc=%d" % over.get("db_off", 0),
        "[DEBOUNCE] off_usec=%d" % over.get("db_offusec", 0),
        "[DEBOUNCE] unhook=%d" % over.get("db_unhook", -95),
    ]
    if over.get("debounce_pass", True):
        rows.append("[DEBOUNCE] PASS")
    rows += [
        "[HOG] add=%d" % over.get("hog_add", 0),
        "[HOG] requests=%d" % over.get("hog_req", 3),
        "[HOG] gdir2=%d" % over.get("hog_gdir", 0),
        "[HOG] dr2=%d" % over.get("hog_dr2", 1),
        "[HOG] dr5=%d" % over.get("hog_dr5", 0),
        "[HOG] after_remove=%d" % over.get("hog_after", 1),
        "[HOG] oob=%d" % over.get("hog_oob", -22),
        "[HOG] oob_left=%d" % over.get("hog_oobleft", 1),
        "[HOG] oob_valid=%d" % over.get("hog_oobvalid", 0),
    ]
    if over.get("hog_pass", True):
        rows.append("[HOG] PASS")
    if over.get("dmaeng_pass", True):
        rows += [
            "[DMAENG] noeng_errno=%d" % over.get("de_noeng", -19),
            "[DMAENG] register=%d" % over.get("de_reg", 0),
            "[DMAENG] req_ok=%d" % over.get("de_req", 1),
            "[DMAENG] exclusive=%d" % over.get("de_excl", 1),
            "[DMAENG] nofree_errno=%d" % over.get("de_nofree", -19),
            "[DMAENG] config_rc=%d" % over.get("de_cfg", 0),
            "[DMAENG] config_cb=%d" % over.get("de_cfg_cb", 1),
            "[DMAENG] prep_memcpy=%d" % over.get("de_prep", 1),
            "[DMAENG] cookie1=%d" % over.get("de_cookie1", 1),
            "[DMAENG] status_queued=%d" % over.get("de_queued", 1),
            "[DMAENG] status_done=%d" % over.get("de_done", 0),
            "[DMAENG] memcpy_data=%d" % over.get("de_data", 1),
            "[DMAENG] residue=%d" % over.get("de_residue", 0),
            "[DMAENG] prep_sg=%d" % over.get("de_prep_sg", 1),
            "[DMAENG] sg_cookie=%d" % over.get("de_sg_cookie", 2),
            "[DMAENG] sg_residue=%d" % over.get("de_sg_residue", 5),
            "[DMAENG] sg_status=%d" % over.get("de_sg_status", 0),
            "[DMAENG] sg_data=%d" % over.get("de_sg_data", 1),
            "[DMAENG] queue_full=%d" % over.get("de_qfull", 0),
            "[DMAENG] pending4=%d" % over.get("de_pending", 4),
            "[DMAENG] terminate_rc=%d" % over.get("de_term", 0),
            "[DMAENG] stops=%d" % over.get("de_stops", 1),
            "[DMAENG] pending0=%d" % over.get("de_pending0", 0),
            "[DMAENG] terminated_status=%d" % over.get("de_term_status", 3),
            "[DMAENG] fail_status=%d" % over.get("de_fail_status", 3),
            "[DMAENG] fail_pending=%d" % over.get("de_fail_pending", 0),
            "[DMAENG] stats_start_errors=%d" % over.get("de_start_err", 1),
            "[DMAENG] desc_max=%d" % over.get("de_desc_max", geo["dma_desc_max"]),
            "[DMAENG] stats_desc_full=%d" % over.get("de_desc_full", 1),
            "[DMAENG] desc_reclaim=%d" % over.get("de_reclaim", 1),
            "[DMAENG] stats_ok=%d" % over.get("de_stats", 0),
            "[DMAENG] stats_releases=%d" % over.get("de_releases", 2),
            "[DMAENG] unregister=%d" % over.get("de_unreg", 0),
            "[DMAENG] stats_cleared=%d" % over.get("de_cleared", 0),
            "[DMAENG] noeng_again=%d" % over.get("de_noeng2", -19),
            "[DMAENG] PASS",
        ]
    if over.get("i2c_pass", True):
        rows += [
            "[I2C] adapter=%d" % over.get("i2c_adapter", 1),
            "[I2C] unknown_bus=%d" % over.get("i2c_unknown", 1),
            "[I2C] bad_addr=%d" % over.get("i2c_badaddr", 1),
            "[I2C] client=%d" % over.get("i2c_client", 1),
            "[I2C] stats_ok=%d" % over.get("i2c_stats", 0),
            "[I2C] adapters=%d" % over.get("i2c_adapters", 1),
            "[I2C] clients=%d" % over.get("i2c_clients", 1),
            "[I2C] probes=%d" % over.get("i2c_probes", 1),
            "[I2C] probe_failures=%d" % over.get("i2c_probefail", 0),
            "[I2C] read_rc=%d" % over.get("i2c_read_rc", 1),
            "[I2C] temp_milli=%d" % over.get("i2c_temp", 0),
            "[I2C] tlow_raw=%d" % over.get("i2c_tlow", 19200),
            "[I2C] tlow_milli=%d" % over.get("i2c_tlowm", 75000),
            "[I2C] smbus_temp_raw=%d" % over.get("i2c_stemp", 0),
            "[I2C] write_rc=%d" % over.get("i2c_write", 6),
            "[I2C] max_rc=%d" % over.get("i2c_max_rc", 1),
            "[I2C] max_milli=%d" % over.get("i2c_max", 60000),
            "[I2C] max_raw=%d" % over.get("i2c_maxraw", 15360),
            "[I2C] write_range=%d" % over.get("i2c_range", -22),
            "[I2C] max_milli2=%d" % over.get("i2c_max2", 60000),
            "[I2C] stats_ok2=%d" % over.get("i2c_stats2", 0),
            "[I2C] transfers=%d" % over.get("i2c_transfers", 7),
            "[I2C] msgs=%d" % over.get("i2c_msgs", 13),
            "[I2C] smbus=%d" % over.get("i2c_smbus", 7),
            "[I2C] xfer_errors=%d" % over.get("i2c_xerr", 0),
            "[I2C] clients_after=%d" % over.get("i2c_after", 0),
            "[I2C] gone=%d" % over.get("i2c_gone", 1),
            "[I2C] PASS",
        ]
    if over.get("spi_pass", True):
        rows += [
            "[SPI] ctlr=%d" % over.get("spi_ctlr", 1),
            "[SPI] unknown_bus=%d" % over.get("spi_unknown", 1),
            "[SPI] bad_cs=%d" % over.get("spi_badcs", 1),
            "[SPI] bad_speed=%d" % over.get("spi_badspeed", 1),
            "[SPI] bad_name=%d" % over.get("spi_badname", 1),
            "[SPI] device=%d" % over.get("spi_device", 1),
            "[SPI] stats_ok=%d" % over.get("spi_stats", 0),
            "[SPI] controllers=%d" % over.get("spi_controllers", 1),
            "[SPI] devices=%d" % over.get("spi_devices", 1),
            "[SPI] drivers=%d" % over.get("spi_drivers", 1),
            "[SPI] probes=%d" % over.get("spi_probes", 1),
            "[SPI] probe_failures=%d" % over.get("spi_probefail", 0),
            "[SPI] cs_conflict=%d" % over.get("spi_csconflict", 1),
            "[SPI] jedec_rc=%d" % over.get("spi_jedec_rc", 1),
            "[SPI] jedec=%d" % over.get("spi_jedec", 0x202014),
            "[SPI] partname_rc=%d" % over.get("spi_part_rc", 1),
            "[SPI] partname=%d" % over.get("spi_part", 1),
            "[SPI] rdid_rc=%d" % over.get("spi_rdid_rc", 0),
            "[SPI] rdid=%d" % over.get("spi_rdid", 0x202014),
            "[SPI] status_rc=%d" % over.get("spi_status_rc", 1),
            "[SPI] status=%d" % over.get("spi_status", 0),
            "[SPI] ecspi_stat_rc=%d" % over.get("spi_ecspi_rc", 0),
            "[SPI] cs_asserts=%d" % over.get("spi_cs_asserts", 4),
            "[SPI] ecspi_bytes=%d" % over.get("spi_bytes", 23),
            "[SPI] conreg_en=%d" % over.get("spi_conreg_en", 1),
            "[SPI] conreg_chmode0=%d" % over.get("spi_chmode0", 1),
            "[SPI] statreg_tc=%d" % over.get("spi_tc", 0),
            "[SPI] stats_ok2=%d" % over.get("spi_stats2", 0),
            "[SPI] messages=%d" % over.get("spi_messages", 4),
            "[SPI] transfers=%d" % over.get("spi_transfers", 8),
            "[SPI] tx_bytes=%d" % over.get("spi_tx", 4),
            "[SPI] rx_bytes=%d" % over.get("spi_rx", 19),
            "[SPI] xfer_errors=%d" % over.get("spi_xerr", 0),
            "[SPI] devices_after=%d" % over.get("spi_after", 0),
            "[SPI] gone=%d" % over.get("spi_gone", 1),
            "[SPI] PASS",
        ]
    if over.get("iommu_pass", True):
        rows += [
            "[IOMMU] ops_prev_null=%d" % over.get("io_prev", 1),
            "[IOMMU] noops_domain=%d" % over.get("io_noops", 1),
            "[IOMMU] domain=%d" % over.get("io_domain", 1),
            "[IOMMU] past_window=%d" % over.get("io_window", -22),
            "[IOMMU] unaligned=%d" % over.get("io_unaligned", -22),
            "[IOMMU] prot_zero=%d" % over.get("io_prot0", -22),
            "[IOMMU] bad_rejected=%d" % over.get("io_badrej", 1),
            "[IOMMU] map1=%d" % over.get("io_map1", 0),
            "[IOMMU] map2=%d" % over.get("io_map2", 0),
            "[IOMMU] pa_off=%d" % over.get("io_paoff", 1),
            "[IOMMU] pa_absent=%d" % over.get("io_paabsent", 1),
            "[IOMMU] overlap=%d" % over.get("io_overlap", -17),
            "[IOMMU] unmap_half=%d" % over.get("io_unhalf", 0),
            "[IOMMU] unmap_whole=%d" % over.get("io_unwhole", 8192),
            "[IOMMU] attach=%d" % over.get("io_attach", 0),
            "[IOMMU] attach_twice=%d" % over.get("io_attach2", -16),
            "[IOMMU] for_dev=%d" % over.get("io_fordev", 1),
            "[IOMMU] fault_nohandler=%d" % over.get("io_faultnh", -22),
            "[IOMMU] fault_rc=%d" % over.get("io_faultrc", 0),
            "[IOMMU] fault_calls=%d" % over.get("io_faultcalls", 1),
            "[IOMMU] fault_iova=%d" % over.get("io_faultiova", 1),
            "[IOMMU] domains=%d" % over.get("io_domains", 1),
            "[IOMMU] mappings=%d" % over.get("io_mappings", 1),
            "[IOMMU] mapped_bytes=%d" % over.get("io_bytes", 4096),
            "[IOMMU] attached=%d" % over.get("io_attached", 1),
            "[IOMMU] maps=%d" % over.get("io_maps", 2),
            "[IOMMU] unmaps=%d" % over.get("io_unmaps", 1),
            "[IOMMU] unmap_misses=%d" % over.get("io_unmisses", 1),
            "[IOMMU] bad_param=%d" % over.get("io_badparam", 3),
            "[IOMMU] overlap_n=%d" % over.get("io_overlapn", 1),
            "[IOMMU] no_ops=%d" % over.get("io_noopsc", 1),
            "[IOMMU] tlb_syncs=%d" % over.get("io_tlbs", 3),
            "[IOMMU] faults=%d" % over.get("io_faults", 2),
            "[IOMMU] faults_handled=%d" % over.get("io_fhandled", 1),
            "[IOMMU] faults_unhandled=%d" % over.get("io_funhandled", 1),
            "[IOMMU] phys_mismatch=%d" % over.get("io_ptmismatch", 0),
            "[IOMMU] after_domains=%d" % over.get("io_afterdom", 0),
            "[IOMMU] after_mappings=%d" % over.get("io_aftermap", 0),
            "[IOMMU] after_attached=%d" % over.get("io_afteratt", 0),
            "[IOMMU] unmap_calls=%d" % over.get("io_unmapcalls", 2),
            "[IOMMU] domain_frees=%d" % over.get("io_domfrees", 1),
            "[IOMMU] freed_map=%d" % over.get("io_freedmap", -22),
            "[IOMMU] dma_domain=%d" % over.get("io_dmadom", 1),
            "[IOMMU] PASS",
        ]
    rows += [
    ]
    # GPIO 中断链：域层 + 级联父线 + 一条真设备低电平
    if over.get("gpioirq", True):
        gi_low = over.get("gi_level", "(片上输出低)")
        rows += [
            "ark-gpio-key.0: gpio-key gpio=8 virq=%d level=low%s"
            % (over.get("gi_virq", dbase + 8), gi_low),
            "[GPIOIRQ] regs before icr1=%s icr2=%s imr=%08x isr=%08x"
            % (over.get("gi_icr1", "00000000"), over.get("gi_icr2", "00000000"),
               over.get("gi_imr", 0), over.get("gi_isr", 0x1E0)),
            "[GPIOIRQ] gic_pend98=%d" % over.get("gi_pend", 0),
            "[GPIOIRQ] gic_enab98=%d" % over.get("gi_enab", 1),
            "[GPIOIRQ] gpio=%d" % over.get("gi_gpio", 8),
            "[GPIOIRQ] virq=%d" % over.get("gi_virq", dbase + 8),
            "[GPIOIRQ] virq_base=%d" % over.get("gi_vbase", dbase),
            "[GPIOIRQ] count1=%d" % over.get("gi_count1", 1),
            "[GPIOIRQ] need_rearm1=%d" % over.get("gi_need1", 1),
            "[GPIOIRQ] regs after1 icr1=%s icr2=%s imr=%08x isr=%08x"
            % (over.get("gi_icr1", "00000000"), over.get("gi_icr2", "00000000"),
               over.get("gi_imr", 0), over.get("gi_isr", 0x1E0)),
        ]
        if over.get("gi_timeout"):
            rows.append("[GPIOIRQ] wait1_timeout=1")
        rows += [
            "[GPIOIRQ] rearm=%d" % over.get("gi_rearm", 0),
            "[GPIOIRQ] count2=%d" % over.get("gi_count2", 2),
            "[GPIOIRQ] need_rearm2=%d" % over.get("gi_need2", 1),
            "[GPIOIRQ] regs after2 icr1=%s icr2=%s imr=%08x isr=%08x"
            % (over.get("gi_icr1", "00000000"), over.get("gi_icr2", "00000000"),
               over.get("gi_imr", 0), over.get("gi_isr2", 0x1C0)),
            "[GPIOIRQ] domains=%d" % over.get("gi_domains", num),
            "[GPIOIRQ] maps=%d" % over.get("gi_maps", total),
            "[GPIOIRQ] descs=%d" % over.get("gi_descs", total + 2 * num),
            "[GPIOIRQ] generic=%d" % over.get("gi_generic", 2),
            "[GPIOIRQ] chained=%d" % over.get("gi_chained", 2),
            "[GPIOIRQ] bad=%d" % over.get("gi_bad", 0),
            "[GPIOIRQ] type_missing=%d" % over.get("gi_type", 0),
            "[GPIOIRQ] wake_rc=%d" % over.get("gi_wake", -95),
            "[GPIOIRQ] wake_depth=%d" % over.get("gi_wakedepth", 0),
            "[GPIOIRQ] aff_hint_rc=%d" % over.get("gi_affhint", 0),
            "[GPIOIRQ] aff_empty_rc=%d" % over.get("gi_affempty", -22),
            "[GPIOIRQ] aff_cpu1_rc=%d" % over.get("gi_affcpu1", -22),
            "[GPIOIRQ] wake_lines=%d" % over.get("gi_wakelines", 0),
            "[GPIOIRQ] wake_refused=%d" % over.get("gi_wakeref", 1),
            "[GPIOIRQ] affinity_set=%d" % over.get("gi_affset", 1),
            "[GPIOIRQ] affinity_refused=%d" % over.get("gi_affref", 2),
        ]
        if over.get("gi_pass", True):
            rows.append("[GPIOIRQ] PASS")
    rows += [
        "[IRQSHARE] req_a=%d" % over.get("sh_reqa", 0),
        "[IRQSHARE] req_b=%d" % over.get("sh_reqb", 0),
        "[IRQSHARE] a=%d" % over.get("sh_a", 1),
        "[IRQSHARE] b=%d" % over.get("sh_b", 1),
        "[IRQSHARE] wrong=%d" % over.get("sh_wrong", 0),
        "[IRQSHARE] after_one=%d" % over.get("sh_after1", 1),
        "[IRQSHARE] after_all=%d" % over.get("sh_afterall", 0),
    ]
    if over.get("irqshare_pass", True):
        rows.append("[IRQSHARE] PASS")
    rows += [
        "[CLK] noops_get=%d" % over.get("clk_noops_get", 1),
        "[CLK] noops_rate=%d" % over.get("clk_noops_rate", 0),
        "[CLK] noops_set=%d" % over.get("clk_noops_set", -95),
        "[CLK] noops_round=%d" % over.get("clk_noops_round", -95),
        "[CLK] name_ok=%d" % over.get("clk_name_ok", 1),
        "[CLK] same=%d" % over.get("clk_same", 1),
        "[CLK] prep=%d" % over.get("clk_prep", 0),
        "[CLK] enabled1=%d" % over.get("clk_en1", 1),
        "[CLK] enabled0=%d" % over.get("clk_en0", 0),
        "[CLK] unbal=%d" % over.get("clk_unbal", 2),
        "[CLK] rate=%d" % over.get("clk_rate", 24000000),
        "[CLK] set=%d" % over.get("clk_set", 0),
        "[CLK] set_calls=%d" % over.get("clk_set_calls", 1),
        "[CLK] rate_after=%d" % over.get("clk_rate_after", 48000000),
        "[CLK] round=%d" % over.get("clk_round", 1008),
        "[CLK] unknown_rate=%d" % over.get("clk_unknown_rate", 0),
        "[CLK] optional_null=%d" % over.get("clk_optional_null", 1),
        "[CLK] devm_rows=%d" % over.get("clk_devm_rows", 1),
        "[CLK] devm_after=%d" % over.get("clk_devm_after", 0),
        "[SYSFS] create=%d" % over.get("sf_create", 0),
        "[SYSFS] count1=%d" % over.get("sf_count1", 1),
        "[SYSFS] name0=%d" % over.get("sf_name0", 1),
        "[SYSFS] dup=%d" % over.get("sf_dup", -17),
        "[SYSFS] null=%d" % over.get("sf_null", -22),
        "[SYSFS] toolong=%d" % over.get("sf_long", -36),
        "[SYSFS] removed=%d" % over.get("sf_removed", 0),
        "[SYSFS] group=%d" % over.get("sf_group", 0),
        "[SYSFS] gcount=%d" % over.get("sf_gcount", 2),
        "[SYSFS] gname0=%d" % over.get("sf_gname0", 1),
        "[SYSFS] gname1=%d" % over.get("sf_gname1", 1),
        "[SYSFS] gdup=%d" % over.get("sf_gdup", -17),
        "[SYSFS] gdup_count=%d" % over.get("sf_gdup_count", 2),
        "[SYSFS] g2=%d" % over.get("sf_g2", 0),
        "[SYSFS] g2count=%d" % over.get("sf_g2count", 4),
        "[SYSFS] g2gone=%d" % over.get("sf_g2gone", 2),
        "[SYSFS] read_len=%d" % over.get("sf_read_len", 2),
        "[SYSFS] read_zero=%d" % over.get("sf_read_zero", 1),
        "[SYSFS] write=%d" % over.get("sf_write", 3),
        "[SYSFS] wrote_val=%d" % over.get("sf_wrote", 321),
        "[SYSFS] read_back=%d" % over.get("sf_read_back", 4),
        "[SYSFS] read_back_val=%d" % over.get("sf_read_back_val", 1),
        "[SYSFS] store_err=%d" % over.get("sf_store_err", -22),
        "[SYSFS] ro_write=%d" % over.get("sf_ro_write", -13),
        "[SYSFS] missing=%d" % over.get("sf_missing", -2),
        "[SYSFS] small=%d" % over.get("sf_small", -22),
        "[SYSFS] trunc_len=%d" % over.get("sf_trunc_len", 2),
        "[SYSFS] trunc_val=%d" % over.get("sf_trunc_val", 1),
        "[SYSFS] wo_add=%d" % over.get("sf_wo_add", 0),
        "[SYSFS] wo_read=%d" % over.get("sf_wo_read", -13),
        "[SYSFS] eio_add=%d" % over.get("sf_eio_add", 0),
        "[SYSFS] eio_write=%d" % over.get("sf_eio_write", -5),
        "[SYSFS] emit_len=%d" % over.get("sf_emit_len", 14),
        "[SYSFS] emit_val=%d" % over.get("sf_emit_val", 1),
        "[SYSFS] emit_trunc=%d" % over.get("sf_emit_trunc", 4095),
        "[SYSFS] emit_at_oob=%d" % over.get("sf_emit_oob", 0),
        "[SYSFS] emit_at_neg=%d" % over.get("sf_emit_neg", 0),
        "[SYSFS] streq_nl=%d" % over.get("sf_streq_nl", 1),
        "[SYSFS] streq_2nl=%d" % over.get("sf_streq_2nl", 0),
        "[SYSFS] devm_add=%d" % over.get("sf_devm_add", 0),
        "[SYSFS] devm_rows=%d" % over.get("sf_devm_rows", 1),
        "[SYSFS] devm_count=%d" % over.get("sf_devm_count", 2),
        "[SYSFS] devm_dup=%d" % over.get("sf_devm_dup", -17),
        "[SYSFS] leftover_add=%d" % over.get("sf_leftover_add", 0),
        "[SYSFS] devm_after=%d" % over.get("sf_devm_after", 0),
        "[SYSFS] teardown_count=%d" % over.get("sf_teardown", 0),
        "[SYSFS] leftover=%d" % over.get("sf_leftover", 1),
        "[SYSFS] after_read=%d" % over.get("sf_after_read", -2),
    ]

    if over.get("clk_pass", True):
        rows.append("[CLK] PASS")
    if over.get("sysfs_pass", True):
        rows.append("[SYSFS] PASS")
    rows += [
        "[DBGFS] dir=%d" % over.get("dbg_dir", 1),
        "[DBGFS] count1=%d" % over.get("dbg_count1", 1),
        "[DBGFS] name0=%d" % over.get("dbg_name0", 1),
        "[DBGFS] dup=%d" % over.get("dbg_dup", 0),
        "[DBGFS] nested_name=%d" % over.get("dbg_nested", 1),
        "[DBGFS] stray=%d" % over.get("dbg_stray", 0),
        "[DBGFS] badparent=%d" % over.get("dbg_badparent", 0),
        "[DBGFS] badparam=%d" % over.get("dbg_badparam", 0),
        "[DBGFS] u32_len=%d" % over.get("dbg_u32_len", 11),
        "[DBGFS] u32_val=%d" % over.get("dbg_u32_val", 1),
        "[DBGFS] u64_len=%d" % over.get("dbg_u64_len", 20),
        "[DBGFS] u64_val=%d" % over.get("dbg_u64_val", 1),
        "[DBGFS] x8_val=%d" % over.get("dbg_x8_val", 1),
        "[DBGFS] x32_val=%d" % over.get("dbg_x32_val", 1),
        "[DBGFS] bool_Y=%d" % over.get("dbg_bool_y", 1),
        "[DBGFS] write=%d" % over.get("dbg_write", 3),
        "[DBGFS] wrote=%d" % over.get("dbg_wrote", 123),
        "[DBGFS] hex_write=%d" % over.get("dbg_hex_write", 4),
        "[DBGFS] hex_val=%d" % over.get("dbg_hex_val", 16),
        "[DBGFS] overflow=%d" % over.get("dbg_overflow", -34),
        "[DBGFS] invalid=%d" % over.get("dbg_invalid", -22),
        "[DBGFS] bool_clear=%d" % over.get("dbg_bool_clear", 1),
        "[DBGFS] bool_val=%d" % over.get("dbg_bool_val", 0),
        "[DBGFS] eisdir=%d" % over.get("dbg_eisdir", -21),
        "[DBGFS] noent=%d" % over.get("dbg_noent", -2),
        "[DBGFS] missing2=%d" % over.get("dbg_missing2", -2),
        "[DBGFS] removed=%d" % over.get("dbg_removed", 0),
        "[DBGFS] stats=%d" % over.get("dbg_stats", 0),
        "[DBGFS] stats_dup=%d" % over.get("dbg_stats_dup", 1),
        "[DBGFS] stats_stray=%d" % over.get("dbg_stats_stray", 1),
        "[DBGFS] stats_badparent=%d" % over.get("dbg_stats_badparent", 1),
        "[DBGFS] stats_badparam=%d" % over.get("dbg_stats_badparam", 1),
        "[DBGFS] stats_eisdir=%d" % over.get("dbg_stats_eisdir", 1),
    ]
    if over.get("debugfs_pass", True):
        rows.append("[DBGFS] PASS")
    rows += [
        "[IRQTHREAD] req=%d" % over.get("th_req", 0),
        "[IRQTHREAD] hard=%d" % over.get("th_hard", 1),
        "[IRQTHREAD] soft_before=%d" % over.get("th_soft0", 0),
        "[IRQTHREAD] masked=%d" % over.get("th_mask", 1),
        "[IRQTHREAD] pending=%d" % over.get("th_pend", 1),
        "[IRQTHREAD] ran=%d" % over.get("th_ran", 1),
        "[IRQTHREAD] soft_after=%d" % over.get("th_soft1", 1),
        "[IRQTHREAD] masked_after=%d" % over.get("th_mask2", 0),
        "[IRQTHREAD] pending_after=%d" % over.get("th_pend2", 0),
        "[IRQTHREAD] runs=%d" % over.get("th_runs", 1),
        "[IRQTHREAD] after_free=%d" % over.get("th_after", 0),
    ]
    if over.get("irqthread_pass", True):
        rows.append("[IRQTHREAD] PASS")
    if over.get("ldrvfs"):
        if over.get("fs_pass", True):
            rows += [
                "[LDRVFS] vfs_init=%d" % over.get("fs_init", 0),
                "[LDRVFS] root_count=%d" % over.get("fs_root_count", 2),
                "[LDRVFS] root_dirs=%d" % over.get("fs_root_dirs", 2),
                "[LDRVFS] root_devices=%d" % over.get("fs_root_dev", 1),
                "[LDRVFS] root_kernel=%d" % over.get("fs_root_kern", 1),
                "[LDRVFS] stale_dev=%d" % over.get("fs_stale", 0),
                "[LDRVFS] dev_is_dir=%d" % over.get("fs_dir", num + 4),
                "[LDRVFS] add_rw=%d" % over.get("fs_add_rw", 0),
                "[LDRVFS] add_ro=%d" % over.get("fs_add_ro", 0),
                "[LDRVFS] probe_dir=%d" % over.get("fs_probe", 1),
                "[LDRVFS] attr_count=%d" % over.get("fs_attr_count", 2),
                "[LDRVFS] attr_files=%d" % over.get("fs_attr_files", 2),
                "[LDRVFS] attr_val=%d" % over.get("fs_attr_val", 1),
                "[LDRVFS] val_len=%d" % over.get("fs_val_len", 2),
                "[LDRVFS] val_read=%d" % over.get("fs_val_read", 1),
                "[LDRVFS] val_write=%d" % over.get("fs_val_write", 2),
                "[LDRVFS] val_word=%d" % over.get("fs_val_word", 61),
                "[LDRVFS] val_readback=%d" % over.get("fs_val_back", 1),
                "[LDRVFS] ro_write=%d" % over.get("fs_ro_write", -9),
                "[LDRVFS] noent=%d" % over.get("fs_noent", -1),
                "[LDRVFS] open_dir=%d" % over.get("fs_open_dir", -1),
                "[LDRVFS] dbg_dir=%d" % over.get("fs_dbg_dir", 1),
                "[LDRVFS] dbg_add=%d" % over.get("fs_dbg_add", 1),
                "[LDRVFS] dbg_root=%d" % over.get("fs_dbg_root", 0),
                "[LDRVFS] dbg_sub_count=%d" % over.get("fs_dbg_sub", 1),
                "[LDRVFS] dbg_sub_file=%d" % over.get("fs_dbg_subfile", 1),
                "[LDRVFS] dbg_len=%d" % over.get("fs_dbg_len", 2),
                "[LDRVFS] dbg_val=%d" % over.get("fs_dbg_val", 1),
                "[LDRVFS] dbg_write=%d" % over.get("fs_dbg_write", 2),
                "[LDRVFS] dbg_word=%d" % over.get("fs_dbg_word", 42),
                "[LDRVFS] dbg_readback=%d" % over.get("fs_dbg_back", 1),
                "[LDRVFS] dbg_noent=%d" % over.get("fs_dbg_noent", -1),
                "[LDRVFS] drop_dev=%d" % over.get("fs_drop_dev", 0),
                "[LDRVFS] drop_path=%d" % over.get("fs_drop_path", -1),
                "[LDRVFS] PASS",
            ]
    if over.get("extra"):
        rows.append(over["extra"])
    return "\n".join(rows) + "\n"


def self_check():
    """好日志必须全过；每一类坏日志必须被抓到。抓不到就说明判据退化了。"""
    geo = load_geometry()
    if geo is None:
        print("self-check: geometry unavailable")
        return False

    good = _synthetic(geo)
    problems = judge(good, geo)
    if problems:
        print("self-check: synthetic good log rejected: %s" % problems)
        return False

    good_fs = _synthetic(geo, ldrvfs=True)
    problems = judge(good_fs, geo, ldrvfs=True)
    if problems:
        print("self-check: synthetic ldrvfs log rejected: %s" % problems)
        return False

    mutations = [
        ("missing PASS", {"pass": False}),
        ("wrong base", {"base_0": geo["bases"][0] + 0x4000}),
        ("probe count off", {"probed": geo["num"]}),
        ("devres not unwound", {"devres": 13}),
        ("heap_used wrong", {"heap_used": 448}),
        ("req_dup wrong errno", {"req_dup": -11}),
        ("valid boundary wrong", {"valid_total": geo["num"] * geo["lines"] + 1}),
        ("gpio irq numbering lost", {"to_irq": -38}),
        ("bank-1 irq uses bank-0 merge irq", {"to_irq_b1": geo["irqs"][0] + 5}),
        ("last-line irq not offset", {"to_irq_end": geo["irqs"][geo["num"] - 1]}),
        ("probe summary omits irq", {"irq_0": 0}),
        ("negative probe rc wrong", {"fail_rc": 22}),
        ("FAIL leaked", {"extra": "[LDRV] PASS FAIL"}),
        ("gpiod irq mapping lost", {"gpiod_to_irq": -38}),
        ("gpiod noent wrong", {"gpiod_noent": 0}),
        ("gpiod request leaked", {"gpiod_req": 2}),
        ("gpiod devm line never released", {"gpiod_devm_after": 2}),
        ("gpiod PASS missing", {"gpiod_pass": False}),
        ("regmap oob allowed", {"rm_oob": 0}),
        ("regmap cached not hardware", {"rm_bit5": 0}),
        ("regmap devm leaked", {"rm_after": 1}),
        ("regmap PASS missing", {"regmap_pass": False}),
        ("pinctrl nohook faked", {"pnc_nohook": 0}),
        ("pinctrl state name wrong", {"pnc_hkd": 0}),
        ("pinctrl devm leaked", {"pnc_after": 1}),
        ("pinctrl PASS missing", {"pinctrl_pass": False}),
        ("dma no-ops alloc faked", {"dma_noalloc": 0}),
        ("dma direction lost", {"dma_dir": 1}),
        ("dma dmam leaked", {"dma_after": 2}),
        ("dma mask accepted 0", {"dma_mask": 0}),
        ("i2c limit never reached the device", {"i2c_maxraw": 1200}),
        ("i2c smbus read lost its value", {"i2c_tlow": 0}),
        ("i2c PASS missing", {"i2c_pass": False}),
        ("iommu faked an identity domain without ops",
         {"io_noops": 0, "io_domain": 1}),
        ("iommu let an unaligned iova through", {"io_unaligned": 0}),
        ("iommu partial unmap reported as a whole", {"io_unhalf": 8192}),
        ("iommu freed domain kept its mapping", {"io_aftermap": 1}),
        ("iommu page table disagrees with the ledger", {"io_ptmismatch": 1}),
        ("iommu PASS missing", {"iommu_pass": False}),
        ("gpio irq handler never ran", {"gi_timeout": True}),
        ("chained parent line bypassed", {"gi_chained": 0}),
        ("child virq collides with the parent INTID", {"gi_virq": 98}),
        ("pin level never latched into ISR", {"gi_isr": 0x0E0}),
        ("trigger type left unprogrammed", {"gi_type": 1}),
        ("merge SPI left disabled in the GIC", {"gi_enab": 0}),
        ("merge line still pending after EOI", {"gi_pend": 1}),
        ("desc table too small for the domains", {"gi_descs": 160}),
        ("handler did not disable its own line", {"gi_need1": 0}),
        ("rearm dropped the line", {"gi_count2": 1}),
        ("domain missing for a controller", {"gi_domains": 4}),
        ("one line never mapped", {"gi_maps": 159}),
        ("handler reports the wrong pin", {"gi_gpio": 9}),
        ("wake refusal reported as success", {"gi_wake": 0}),
        ("refused wake still accounted", {"gi_wakedepth": 1, "gi_wakelines": 1}),
        ("affinity without CPU0 accepted", {"gi_affcpu1": 0}),
        ("empty affinity mask accepted", {"gi_affempty": 0}),
        ("GPIOIRQ PASS missing", {"gi_pass": False}),
        ("spi jedec read wrong", {"spi_jedec": 0}),
        ("spi sysfs and direct reads disagree", {"spi_rdid": 0xEF4016}),
        ("spi chip select never asserted", {"spi_cs_asserts": 0}),
        ("spi controller byte count lost a transfer", {"spi_bytes": 21}),
        ("spi controller EN dropped", {"spi_conreg_en": 0}),
        ("spi transfer segments miscounted", {"spi_transfers": 9}),
        ("spi rx byte count wrong", {"spi_rx": 18}),
        ("spi duplicate chip select accepted", {"spi_csconflict": 0}),
        ("spi PASS missing", {"spi_pass": False}),
        ("dma PASS missing", {"dma_pass": False}),
        ("sg zero-length segment dispatched", {"sg_maps": 3}),
        ("sg offset lost in mapping", {"sg_addr1": 0}),
        ("sg sync hits unmapped segment", {"sg_syncdev": 3}),
        ("sg unmap skips a mapped segment", {"sg_unmap": 1}),
        ("sg bad segment not rolled back", {"sg_rollback": 3, "sg_left": 8}),
        ("sg mapped segment leaked on rollback", {"sg_rollunmap": 0}),
        ("sg PASS missing", {"sg_pass": False}),
        ("pool preallocated at create", {"dp_create_calls": 1}),
        ("pool alignment lost", {"dp_align": 0, "dp_dma0": 4105}),
        ("pool reuse goes back to the board", {"dp_reuse_board": 3,
                                               "dp_reuse_total": 3}),
        ("pool busy destroy releases anyway", {"dp_busy": 0, "dp_busy_frees": 2}),
        ("pool destroy leaks a block", {"dp_board_free": 1}),
        ("pool block crosses the boundary", {"dp_b_dma": 8217, "dp_b_window": 0}),
        ("pool alloc faked without ops", {"dp_noops_alloc": 0, "dp_noops_handle": 1}),
        ("pool accepts tiny boundary", {"dp_bad_boundary": 0}),
        ("pool PASS missing", {"dmapool_pass": False}),
        ("mask accepted without a dma_mask pointer", {"dm_no_ptr": 0}),
        ("required mask invented before any set", {"dm_unknown": 0}),
        ("mask 0 accepted", {"dm_zero": 0}),
        ("set_mask did not store the mask", {"dm_req32": 0}),
        ("required mask below 32 bits", {"dm_req_min32": 0}),
        ("and_coherent faked the mask", {"dm_req64": 0}),
        ("failed and_coherent clobbered the mask", {"dm_req_kept": 0}),
        ("segment size default lost", {"dm_max_seg": 0}),
        ("dmam pool not registered", {"dm_reg": 0}),
        ("dmam busy destroy forced blocks", {"dm_forced0": 1}),
        ("dmam release leaked the registration", {"dm_rel_reg": 1}),
        ("dmam release did not force the live block", {"dm_rel_forced": 0}),
        ("dmam release block not returned to the board", {"dm_rel_free": 0}),
        ("array not unwound", {"ga_badleft": 0}),
        ("array ndescs wrong", {"ga_ndescs": 1}),
        ("debounce faked without hook", {"db_nohook": 0}),
        ("debounce usec lost", {"db_usec": 0}),
        ("hog partial left behind", {"hog_oobleft": 0}),
        ("hog chip not rolled back", {"hog_oobvalid": 1}),
        ("hog active-low not inverted", {"hog_dr5": 1}),
        ("shared fan-out stops at first NONE", {"sh_b": 0}),
        ("shared line detached too early", {"sh_after1": 0}),
        ("shared line leaked after last free", {"sh_afterall": 1}),
        ("threaded ran in IRQ context", {"th_soft0": 1}),
        ("threaded ONESHOT not masked", {"th_mask": 0}),
        ("threaded never re-enabled", {"th_mask2": 1}),
        ("threaded pump did nothing", {"th_ran": 0, "th_soft1": 0}),
        ("threaded PASS missing", {"irqthread_pass": False}),
        ("irqshare PASS missing", {"irqshare_pass": False}),
        ("clk rate faked without ops", {"clk_noops_rate": 24000000}),
        ("clk set silently accepted without ops", {"clk_noops_set": 0}),
        ("clk round faked without ops", {"clk_noops_round": 1008}),
        ("clk board set_rate not dispatched", {"clk_rate_after": 24000000}),
        ("clk unbalanced not counted", {"clk_unbal": 0}),
        ("clk same handle lost", {"clk_same": 0}),
        ("clk devm registration leaked", {"clk_devm_after": 1}),
        ("clk PASS missing", {"clk_pass": False}),
        ("sysfs duplicate name accepted", {"sf_dup": 0}),
        ("sysfs NULL attribute accepted", {"sf_null": 0}),
        ("sysfs long name truncated", {"sf_long": 0}),
        ("sysfs group prefix dropped", {"sf_gname0": 0}),
        ("sysfs duplicate group accepted", {"sf_gdup": 0}),
        ("sysfs failed group left attributes behind", {"sf_gdup_count": 3}),
        ("sysfs remove_group removed foreign attributes", {"sf_g2gone": 0}),
        ("sysfs read-only attribute writable", {"sf_ro_write": 3}),
        ("sysfs write-only attribute readable", {"sf_wo_read": 2}),
        ("sysfs missing store silently succeeded", {"sf_eio_write": 1}),
        ("sysfs emit not page-bounded", {"sf_emit_trunc": 5000}),
        ("sysfs emit_at out of bounds wrote", {"sf_emit_oob": 1}),
        ("sysfs streq ate two newlines", {"sf_streq_2nl": 1}),
        ("sysfs devm row leaked", {"sf_devm_after": 1}),
        ("sysfs leftover not counted", {"sf_leftover": 0}),
        ("sysfs leftover still reachable", {"sf_after_read": 2}),
        ("sysfs PASS missing", {"sysfs_pass": False}),
        ("debugfs duplicate dir accepted", {"dbg_dup": 1}),
        ("debugfs parent prefix dropped", {"dbg_nested": 0}),
        ("debugfs foreign handle accepted", {"dbg_stray": 1}),
        ("debugfs non-dir parent accepted", {"dbg_badparent": 1}),
        ("debugfs null value accepted", {"dbg_badparam": 1}),
        ("debugfs u32 format wrong", {"dbg_u32_val": 0}),
        ("debugfs u64 truncated to 32 bits", {"dbg_u64_val": 0}),
        ("debugfs x32 not zero-padded", {"dbg_x32_val": 0}),
        ("debugfs bool read not Y/N", {"dbg_bool_y": 0}),
        ("debugfs hex prefix ignored", {"dbg_hex_val": 0}),
        ("debugfs overflow allowed", {"dbg_overflow": 0}),
        ("debugfs invalid value accepted", {"dbg_invalid": 0}),
        ("debugfs bool cleared wrongly", {"dbg_bool_val": 1}),
        ("debugfs directory was readable", {"dbg_eisdir": 0}),
        ("debugfs remove not recursive", {"dbg_removed": 1}),
        ("debugfs stray not counted", {"dbg_stats_stray": 0}),
        ("debugfs stats not recorded", {"dbg_stats_dup": 0}),
        ("debugfs PASS missing", {"debugfs_pass": False}),
        ("dmaengine handed out a channel with no engine", {"de_noeng": 0}),
        ("dmaengine handed the same channel out twice", {"de_excl": 0}),
        ("dmaengine cookies did not start at 1", {"de_cookie1": 0}),
        ("dmaengine submitted cookie not in flight", {"de_queued": 0}),
        ("dmaengine completion not reported", {"de_done": 1}),
        ("dmaengine memcpy moved nothing", {"de_data": 0}),
        ("dmaengine in-flight residue invented", {"de_sg_residue": 0}),
        ("dmaengine sg segments overwrote each other", {"de_sg_data": 0}),
        ("dmaengine queue full silently dropped", {"de_qfull": 1, "de_pending": 4}),
        ("dmaengine terminate did not stop the engine", {"de_stops": 0}),
        ("dmaengine terminate left the queue behind", {"de_pending0": 4}),
        ("dmaengine dropped cookie reported COMPLETE", {"de_term_status": 0}),
        ("dmaengine failed start still reported in flight", {"de_fail_status": 1}),
        ("dmaengine failed start left a descriptor behind",
         {"de_fail_pending": 1, "de_start_err": 0}),
        ("dmaengine descriptor table overflowed", {"de_desc_max": 17}),
        ("dmaengine descriptor-table full not counted", {"de_desc_full": 0}),
        ("dmaengine terminate leaked prepared descriptors", {"de_reclaim": 0}),
        ("dmaengine unregister kept the ledger", {"de_cleared": 1}),
        ("dmaengine served a channel after unregister", {"de_noeng2": 0}),
        ("dmaengine PASS missing", {"dmaeng_pass": False}),
        ("fatal leaked", {"extra": "[A7 FATAL] dabt pc=80002260 far=0209C024"}),
        # 开关关掉时，日志里一行 [LDRVFS] 都不许有（说明代码真的没编进去）
        ("ldrvfs lines leaked with the switch off", {"ldrvfs": True}),
    ]
    ok_all = True
    for name, over in mutations:
        if not judge(_synthetic(geo, **over), geo):
            print("self-check: mutation %r not caught" % name)
            ok_all = False

    # /sys 视图的变异：一个好日志要全过，每一种坏日志都要被抓。
    fs_mutations = [
        ("ldrvfs root listing lost a node", {"fs_root_count": 1}),
        ("ldrvfs synthetic dir reported as file", {"fs_root_dirs": 1}),
        ("ldrvfs devices not listed from the registry", {"fs_root_dev": 0}),
        ("ldrvfs unregistered device still listed", {"fs_stale": 1}),
        ("ldrvfs stat did not say directory", {"fs_dir": 0}),
        ("ldrvfs probe device invisible", {"fs_probe": 0}),
        ("ldrvfs attribute missing from the listing", {"fs_attr_count": 1}),
        ("ldrvfs attribute reported as a directory", {"fs_attr_files": 1}),
        ("ldrvfs read did not reach show", {"fs_val_read": 0}),
        ("ldrvfs read length not the rendered page", {"fs_val_len": 0}),
        ("ldrvfs write did not reach store", {"fs_val_write": 1}),
        ("ldrvfs store got the newline", {"fs_val_word": 62}),
        ("ldrvfs read-back invented the old value", {"fs_val_back": 0}),
        ("ldrvfs read-only attribute accepted a write", {"fs_ro_write": 2}),
        ("ldrvfs missing attribute invented", {"fs_noent": 1}),
        ("ldrvfs open on a directory faked a file", {"fs_open_dir": 1}),
        ("ldrvfs debugfs subdirectory listed twice", {"fs_dbg_sub": 2}),
        ("ldrvfs debugfs value reported as a directory", {"fs_dbg_subfile": 0}),
        ("ldrvfs debugfs write not decoded", {"fs_dbg_word": 0}),
        ("ldrvfs debugfs read-back stale", {"fs_dbg_back": 0}),
        ("ldrvfs unknown debugfs key invented", {"fs_dbg_noent": 1}),
        ("ldrvfs removed device still visible", {"fs_drop_path": 0}),
        ("ldrvfs PASS missing", {"fs_pass": False}),
    ]
    for name, over in fs_mutations:
        over = dict(over)
        over["ldrvfs"] = True
        if not judge(_synthetic(geo, **over), geo, ldrvfs=True):
            print("self-check: mutation %r not caught" % name)
            ok_all = False
    return ok_all


# ----------------------------------------------------------------------
# 构建 / 运行
# ----------------------------------------------------------------------
def _make(args, what):
    env = dict(os.environ)
    r = subprocess.run(["make", "-f", MAKEFILE_REL] + args, cwd=ROOT, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1800)
    if r.returncode != 0:
        bad("%s build failed: %s" % (what, decode(r.stdout)[-500:]))
        return False
    return True


def check_off_symbols(toolchain):
    """关档必须真的没有 shim 符号：那是"功能没开、镜像逐字节不变"的硬证据。"""
    nm = find_armnm(toolchain)
    if nm is None:
        skip("off-symbols", "arm-none-eabi-nm not found")
        return
    if not os.path.isfile(os.path.join(ROOT, ELF_OFF_REL)):
        bad("off build produced no elf", "off-symbols")
        return
    r = subprocess.run([nm, ELF_OFF_REL], cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT)
    txt = decode(r.stdout)
    leaks = [ln for ln in txt.splitlines()
             if re.search(r"\b(arkrtos_ldrv_\w+|gpio_request|gpiochip_add_data|"
                          r"platform_driver_register|of_property_read_u32|"
                          r"spi_register_controller|spi_new_device|"
                          r"spi_write_then_read|imx_ecspi_stat|"
                          r"irq_set_wake|enable_irq_wake|irq_set_affinity)\b", ln)]
    if leaks:
        bad("LDRV=0 still defines shim symbols: %s" % leaks[:5], "off-symbols")
    else:
        ok("LDRV=0 image has zero shim symbols (nm)", "off-symbols")


def check_switch_consistency():
    """features.h 默认 0、Kconfig 有同名 bool —— 两处漏一处就是"开关装了没接线"。"""
    try:
        feats = _read(FEATURES_REL)
        kconf = _read(KCONFIG_REL)
    except OSError:
        bad("features.h / Kconfig.features unreadable", "switch")
        return
    if not re.search(r"#define\s+ARKRTOS_USE_LINUX_DRV\s+0\b", feats):
        bad("features.h has no ARKRTOS_USE_LINUX_DRV default 0", "switch")
    elif not re.search(r"^config\s+ARKRTOS_USE_LINUX_DRV\b", kconf, re.M):
        bad("Kconfig.features has no ARKRTOS_USE_LINUX_DRV", "switch")
    else:
        ok("switch default 0 in features.h + Kconfig entry", "switch")

    # /sys 这层是 LINUX_DRV 之上的可选件：默认也必须是 0，Kconfig 里也要有。
    if not re.search(r"#define\s+ARKRTOS_USE_LDRVFS\s+0\b", feats):
        bad("features.h has no ARKRTOS_USE_LDRVFS default 0", "switch")
    elif not re.search(r"^config\s+ARKRTOS_USE_LDRVFS\b", kconf, re.M):
        bad("Kconfig.features has no ARKRTOS_USE_LDRVFS", "switch")
    else:
        ok("ldrvfs switch default 0 + Kconfig entry (depends on LINUX_DRV/VFS)",
           "switch")


def run_host_test(cc, outdir):
    exe = os.path.join(outdir, "test_ldrv_host.exe" if os.name == "nt" else "test_ldrv_host")
    cmd = ([cc] + mingw_prefix(cc) + HOST_CFLAGS + HOST_INCS +
           [HOST_TEST_REL, HOST_SRC_REL, HOST_IRQ_SRC_REL, "-o", exe])
    r = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=600)
    out = decode(r.stdout)
    if r.returncode != 0:
        bad("host test build failed: %s" % out[-600:], "host")
        return
    r = subprocess.run([exe], cwd=outdir, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=120)
    out = decode(r.stdout)
    if r.returncode != 0 or "LDRV-HOST OK" not in out:
        bad("host test failed: %s" % out[-600:], "host")
        return
    m = re.search(r"checks=(\d+) fails=0", out)
    ok("host test %s checks (%s)" % (m.group(1) if m else "?",
                                     "arena/of/platform/devres/gpiolib/"
                                     "dma/sg/dma_pool/dma_mask/clk/sysfs/debugfs/dmaengine/i2c/iommu/printf"),
       "host")


def run_host_stm32(cc, outdir):
    """第二平台驱动：宿主寄存器模型跑全链（11 bank + EXTI + SYSCFG 三块窗口）。"""
    exe = os.path.join(outdir, "test_ldrv_stm32gpio.exe" if os.name == "nt"
                       else "test_ldrv_stm32gpio")
    cmd = ([cc] + mingw_prefix(cc) + HOST_CFLAGS + HOST_INCS + STM32_INCS +
           [HOST_STM32_TEST_REL, STM32_DRV_REL, HOST_SRC_REL, HOST_IRQ_SRC_REL,
            "-o", exe])
    r = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=600)
    out = decode(r.stdout)
    if r.returncode != 0:
        bad("stm32 host test build failed: %s" % out[-600:], "host-stm32")
        return
    r = subprocess.run([exe], cwd=outdir, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=120)
    out = decode(r.stdout)
    if r.returncode != 0 or STM32_HOST_OK not in out:
        bad("stm32 host test failed: %s" % out[-800:], "host-stm32")
        return
    m = re.search(r"LDRV-STM32GPIO-HOST OK\s+(\d+) checks", out)
    ok("stm32 host test %s checks (probe shape 13 MEM/7 IRQ, MODER/BSRR/IDR, "
       "EXTICR routing + refusal, RTSR/FTSR, 7-vector group masks, ack-before-"
       "handler, devres unbind)" % (m.group(1) if m else "?"), "host-stm32")


def compile_stm32_cm4(toolchain, outdir):
    """Cortex-M4 编译档：驱动是 M4 的代码，不能只有 A7 能编过。"""
    cc = os.path.join(toolchain, "arm-none-eabi-gcc"
                      + (".exe" if os.name == "nt" else ""))
    obj = os.path.join(outdir, "drvgpio_stm32_cm4.o")
    cmd = ([cc] + STM32_CM4_CFLAGS + HOST_INCS + STM32_INCS +
           ["-c", STM32_DRV_REL, "-o", obj])
    r = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=300)
    out = decode(r.stdout)
    if r.returncode != 0 or not os.path.isfile(obj):
        bad("cortex-m4 compile failed: %s" % out[-600:], "cm4")
        return
    ok("stm32 driver compiles for cortex-m4 (-Wall -Wextra -Werror)", "cm4")


def compile_ldrv_cm4(toolchain, outdir):
    """内核驱动层按 Cortex-M4 的 ABI 再编一遍（只编不链）。

    enum 的底层类型是 ABI 定的：ARM EABI 下 `enum dma_transfer_direction`
    是无符号，`dir < DMA_MEM_TO_MEM` 这类范围判断会被折成恒假，判据就没了，
    而宿主（MinGW/GCC x86）与 A7 都不报。只在 M4 档出现的告警必须由 M4
    档来守——2026-12-02 的两条 -Wtype-limits 就是这么漏过去的。
    """
    cc = os.path.join(toolchain, "arm-none-eabi-gcc"
                      + (".exe" if os.name == "nt" else ""))
    obj = os.path.join(outdir, "arkrtos_ldrv_cm4.o")
    cmd = ([cc] + STM32_CM4_CFLAGS + HOST_INCS +
           ["-c", LDRV_CORE_REL, "-o", obj])
    r = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=300)
    out = decode(r.stdout)
    if r.returncode != 0 or not os.path.isfile(obj):
        bad("cortex-m4 compile of arkrtos_ldrv.c failed: %s" % out[-600:], "cm4")
        return
    ok("driver core (arkrtos_ldrv.c) compiles for cortex-m4 "
       "(-Wall -Wextra -Werror)", "cm4")


def run_qemu(qemu, outdir, elf_rel=ELF_ON_REL,
             name="ark_imx6ull_kernel_ldrv.elf"):
    dst = os.path.join(outdir, name)
    shutil.copyfile(os.path.join(ROOT, elf_rel), dst)
    try:
        r = subprocess.run([qemu, "-M", MACHINE, "-m", "512M",
                            "-display", "none", "-icount", ICOUNT,
                            "-serial", "stdio",
                            # i2c-bus.0 是 I2C1；tmp105 是板上真实挂在 0x48 的
                            # 温度传感器，不挂它 I2C 段读到的全是 NAK。
                            "-device", "tmp105,bus=i2c-bus.0,address=0x48",
                            # m25p80 挂到 imx_spi 的匿名 SSI 总线上（QOM 名
                            # /machine/spi4/spi = ECSPI4 0x02014000）；SPI 段
                            # 读的就是这颗 Micron M25P80（JEDEC 0x202014）。
                            "-device", "m25p80,bus=spi",
                            "-kernel", name],
                           cwd=outdir, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=RUN_SECONDS)
        return decode(r.stdout)
    except subprocess.TimeoutExpired as exc:
        raw = exc.output or b""
        return decode(raw) if isinstance(raw, bytes) else str(raw)


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--toolchain", default=DEFAULT_ARMGCC)
    ap.add_argument("--hostcc", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)

    geo = load_geometry()
    if geo is None:
        print("LDRV-GATE FAIL (board geometry: %s / %s)" % (BOARD_C_REL, MXC_C_REL))
        return 1

    if not self_check():
        print("\nLDRV-GATE FAIL (parser self-check)")
        return 1

    qemu = find_qemu(args.qemu)
    toolchain = find_armgcc(args.toolchain)
    cc = find_hostgcc(args.hostcc)
    if not qemu:
        bad("qemu-system-arm not found (tried %s)" % ", ".join(QEMU_CANDIDATES))
    if not toolchain:
        bad("arm-none-eabi-gcc not found (%s)" % args.toolchain)
    if not cc:
        bad("host gcc not found (tried %s)" % ", ".join(GCC_FALLBACKS))
    if FAILURES:
        print("\nLDRV-GATE FAIL (toolchain missing)")
        return 1

    check_switch_consistency()

    outdir = tempfile.mkdtemp(prefix="ldrv_gate_")
    try:
        run_host_test(cc, outdir)
        run_host_stm32(cc, outdir)
        compile_stm32_cm4(toolchain, outdir)
        compile_ldrv_cm4(toolchain, outdir)

        print("... building LDRV=0 (must stay empty)")
        if _make(["BUILD=" + BUILD_OFF], "LDRV=0"):
            check_off_symbols(toolchain)

        print("... building LDRV=1")
        if not _make(["LDRV=1", "BUILD=" + BUILD_ON], "LDRV=1"):
            print("\nLDRV-GATE FAIL (build)")
            return 1

        txt = run_qemu(qemu, outdir)
        problems = judge(txt, geo)
        if problems:
            bad("serial reading: %s | got: %r"
                % ("; ".join(problems), txt[-800:]), "qemu")
            print("\nLDRV-GATE FAIL (reading)")
            return 1
        # --- 第二档：同一内核再开 VFS + LDRVFS，/sys 由 sysfs/debugfs 的
        #     登记表现读现生成。LDRV/GPIOD/... 那批行必须一字不变。---
        print("... building LDRV=1 VFS=1 LDRVFS=1")
        if not _make(["LDRV=1", "LDRVFS=1", "BUILD=" + BUILD_FS], "LDRVFS=1"):
            print("\nLDRV-GATE FAIL (build)")
            return 1
        txt_fs = run_qemu(qemu, outdir, ELF_FS_REL,
                          "ark_imx6ull_kernel_ldrvfs.elf")
        problems = judge(txt_fs, geo, ldrvfs=True)
        if problems:
            bad("ldrvfs serial reading: %s | got: %r"
                % ("; ".join(problems), txt_fs[-800:]), "ldrvfs")
            print("\nLDRV-GATE FAIL (ldrvfs reading)")
            return 1
        ok("LDRVFS=1 serial reading matches the /sys ledger", "ldrvfs")
        ok("%d gpio controllers @ %s (probe %d ok / 1 negative-unwound), "
           "gpiolib semantics, DR-readback, heap/devres ledger, gpiod descriptors "
           "(2-cell <num,flags>, active-low logic/raw, shared ledger, devm), "
           "regmap MMIO (write-through, update_bits mask, max_register bound, "
           "devm res[]), pinctrl (state names from pinctrl-names, board apply "
           "hook, -ENOTSUP without hook, devm res[]), DMA mapping (board ops "
           "required: alloc/map fail loudly without them, direction/to_cpu "
           "passed through, dmam device table), gpiod arrays (one-shot fetch, "
           "partial array unwound), hardware debounce (board hook or -ENOTSUP, "
           "usec 0 disables), gpio-hog (auto request + direction lock at chip "
           "registration, active-low inversion, rollback on bad offset), "
           "shared IRQ lines (action fan-out in registration order, IRQ_NONE does "
           "not stop the chain, line detaches only after the last action), "
           "threaded IRQ (hard handler queues only, IRQF_ONESHOT masks until the "
           "task-context pump runs the bottom half, wake hook, free purges "
           "pending), scatterlist (per-segment dispatch through the board ops, "
           "zero-length segments skipped, whole-table unwind on a bad segment), "
           "dma_pool (create does not preallocate, alignment/boundary picked "
           "inside a board block, reuse never returns to the board, destroy with "
           "live blocks is -EBUSY and releases nothing), gpio irq numbering "
           "(merge irq taken from the board IRQ resources, to_irq = merge + line "
           "offset, no legacy 'interrupt not described' fallback), dma mask "
           "(stored on the device, -EIO without a mask pointer, required mask "
           "never below 32 bits, dmam pool forced out at device removal), "
           "clk (handle/reference counting, prepare/enable depth with an "
           "unbalanced ledger, board-provided rate/set/round, no fake "
           "frequency without ops), sysfs (attribute registry with the same "
           "-EEXIST/-ENOSPC/-ENAMETOOLONG contract, group prefix and whole-"
           "group rollback, mode-checked dispatch -EACCES/-EIO/-ENOENT, page-"
           "bounded emit, devm unroll, leftover attributes counted), "
           "debugfs (dir/parent-prefix value registry, bad/foreign/non-dir "
           "parents and bad params counted, u8..u64 decimal and x8..x64 "
           "zero-padded hex reads, bool Y/N, decimal and 0x writes with one "
           "trailing newline, per-width -ERANGE, -EISDIR/-ENOENT/-EACCES, "
           "recursive remove, stats ledger), dmaengine (framework owns the "
           "descriptors/cookies/submit queue/completion callback/terminate "
           "while the board owns the engine, per-channel cookies from 1, "
           "exclusive channels, queue-full -> cookie 0 not a silent drop, "
           "in-flight residue is the requested length and the last reported "
           "residue is replayed after the descriptor is recycled, terminate "
           "stops the engine and hands prepared descriptors back, failed "
           "start reports DMA_ERROR without a callback, ledger cleared on "
           "re-register), i2c (adapter/client/driver tables and the SMBus "
           "helpers live in the shim while the register timing stays in the "
           "board master_xfer, clients come from a static pool, partial "
           "transfers normalise to -EIO, re-entry is -EBUSY, tmp105 client "
           "driver exposes temp1_input/max/min and a stored limit is read "
           "back from the device), iommu (domains/devices/mapping ledger live "
           "in the shim while the page tables and TLB stay in the board ops, "
           "4 KiB granularity, whole-entry unmap only, no ops means no domain "
           "instead of a fake identity, faults dispatched without detaching "
           "the device, page-table cross-check counted), "
           "spi (controller/device/driver tables with CS and speed/bit-width "
           "validated as hard errors rather than silent clamping, a message "
           "pump with fixed-size segment arrays, transfer_one returning 1 "
           "meaning stop-not-fail, re-entry -EBUSY, while the ECSPI registers "
           "and clock dividers stay in the board; a spi-nor-lite client "
           "driver reads the JEDEC id and status through the same bus the "
           "sysfs attributes use), "
           "ldrvfs (a /sys fsdrv driven by the shim's own registries: "
           "devices/<dev>/<attr> and kernel/debug/<key> resolved from the "
           "sysfs/debugfs tables and rendered on demand, never cached and "
           "never invented - unknown names are -ENOENT, read-only attributes "
           "refuse writes with -EROFS, a directory cannot be opened as a "
           "file, a removed device disappears at once, and the whole layer "
           "is compiled out when LDRVFS=0), "
           "gpio irq (irq_chip per bank + one 32-line irq_domain each, a "
           "level-low line on an input pin (idle-low) armed, ISR->merge "
           "line->chained parent->generic_handle_irq->child handler, the "
           "handler disabling its own line and a rearm re-arming it, while "
           "the shim's desc table is sized from the domain count), "
           "[LDRV]/[GPIOD]/[REGMAP]/[PINCTRL]/[DMA]/[SG]/[DMAPOOL]/[DMAMASK]/"
           "[CLK]/[SYSFS]/[DBGFS]/[DMAENG]/[I2C]/[SPI]/[IOMMU]/[GPIOIRQ]/"
           "[LDRVFS]/[GPIOARR]/[DEBOUNCE]/"
           "[HOG]/[IRQSHARE]/[IRQTHREAD] "
           "PASS on %s"
           % (geo["num"],
              ",".join("0x%08x" % b for b in geo["bases"]),
              geo["num"], MACHINE))
    finally:
        if args.keep:
            print("run dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    if FAILURES:
        print("\nLDRV-GATE FAIL")
        return 1
    print("LDRV-GATE OK (Linux driver source-level port on %s)" % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
