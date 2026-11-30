#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""硬件解耦门禁：内核核心（kernelsrc/src + kernelsrc/include）里不许有芯片知识。

为什么需要这条门禁
------------------
这是一套**多架构** RTOS（Cortex-M3/M4/M7、Cortex-A7、RV32、LA64、LA32 各有 port）。
「换一块板子要不要动内核」这个问题不能靠自觉回答，只能靠结构约束回答：
芯片是谁、寄存器在哪、有几路线，全是**板级事实**，只允许出现在
`board/<chip>/`；内核核心只允许通过两个口子接触硬件——

  1. **能力层**：`arkrtos_board_config.h`（且只经 `ARKRTOS_BOARD_CONFIG` 传入，
     内核源码不直接 `#include` 它）；
  2. **契约层**：`arkrtos_hal.h` / `arkrtos_ldrv.h` 里声明的钩子，由 board 实现。

三道判据（任一不过即 FAIL）：

  A. **芯片标识符扫描**：注释与字符串剥掉之后，`kernelsrc/src/*.c` 与
     `kernelsrc/include/*.h` 里出现芯片/外设专有名字即失败
     （`imx6*`、`stm32*`、`mps2*`、`mxc_gpio`、`fsl,`、`HAL_*`、`GPIOA`、
     `USART1`、`SysTick_`、`NVIC_`、`SCB->`、`IWDG`、`RCC->` …）。
     剥注释是必须的：文件头解释「i.MX6UL 这一代没有 DR_SET」是有价值的
     记录，不算耦合；真正要禁的是**代码里**认芯片。

  B. **反向 include 扫描**：内核核心不许 `#include "arkrtos_board_config.h"`、
     `arkrtos_board.h`、`board/...`、`<stm32*.h>`、`<imx6*.h>`、`<core_cm*.h>`。
     内核碰能力层只有两条**正路**：
       - 构建系统 `-include arkrtos_board_config.h`（「板子告诉内核」，
         不是「内核去翻板子」）——这是配置，不算 include；
       - 契约头：控制台/复位写在 `arkrtos_hal.h` 的板级层，板子实现它。
     所以控制台那五个函数（console_init/putc/puts/putu/puthex）与可选的
     reboot 只在 `arkrtos_hal.h` 声明一次，各板 `arkrtos_board.h` 只留
     芯片自己的扩展（UART/DTB/故障输出），内核核心不再 include 任何板级头。

  C. **板级驱动归属 + 钩子一致**：
     - `kernelsrc/src/` 下不许有芯片驱动文件（文件名含 drv/mxc/stm32/imx/soc）；
     - 哪个 example 的 Makefile 提到 `ARKRTOS_USE_LINUX_DRV`（构建期开关
       在这里，不在板级配置里），它引用的 board/<b>/ 下就必须有源文件定义
       `arkrtos_ldrv_register_builtin_drivers`，且这个文件被真的编进 SRCS_C
       （漏编 = 链接期才发现；钩子若写成弱默认实现，就会变成「0 驱动」假绿，
       所以 `arkrtos_ldrv.h` 里故意不给弱默认）。

门禁自带 9 组合成样本自检（该抓的抓、不该抓的不抓），样本全在内存里造，
不落盘。
"""

import io
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

CORE_DIRS = (os.path.join("kernelsrc", "src"), os.path.join("kernelsrc", "include"))
BOARD_DIR = "board"
EXAMPLE_DIR = "example"

# 判据 A：代码（注释/字符串剥离后）里禁止出现的芯片/外设专有标识符。
# 全部大小写不敏感。前缀类（imx/stm32/…）**故意不在词尾卡 \b**：真实代码里
# 芯片名几乎总是带后缀（`IMX6UL_GPIO_BASE`、`stm32_rcc_read`、`mps2_an386`），
# 卡词尾反而一个都抓不到——自检样本就是这么暴露出来的。
CHIP_PATTERNS = [
    r"\bimx[0-9][a-z0-9_]*",
    r"\bs32k[0-9_]*",
    r"\bstm32[a-z0-9_]*",
    r"\bmps2",
    r"\bnrf5[0-9_]*",
    r"\bsamd[0-9_]*",
    r"\ballwinner\b",
    r"\brockchip\b",
    r"\bloongson\b",
    r"\bfsl,",
    r"\bmxc_gpio\b",
    r"\bmxc_gpio_port\b",
    r"\bhal_[a-z0-9_]+\b",
    r"\bgpio[a-k]\b",
    r"\busart[0-9]+\b",
    r"\bsystick_",
    r"\bnvic_",
    r"\bscb->",
    r"\biwdg\b",
    r"\brcc->",
    r"\bdcache_",
]

# 判据 B：内核核心禁止反向 include 的名字。
FORBIDDEN_INCLUDES = [
    r"arkrtos_board_config\.h",
    r"arkrtos_board\.h",
    r"\bboard/",
    r"<stm32[a-z0-9_]*\.h>",
    r"<imx[0-9a-z_]*\.h>",
    r"<core_cm[0-9a-z_]*\.h>",
    r"<cmsis[0-9a-z_]*\.h>",
    r"<hal\.h>",
]

# 判据 C：芯片驱动不该出现在内核核心里的文件名词根。
CHIP_DRIVER_NAME = re.compile(r"(^|_)(drv|mxc|stm32|imx|soc)([_.]|$)", re.IGNORECASE)

HOOK_SYMBOL = "arkrtos_ldrv_register_builtin_drivers"

_errors = []
_checks = 0


def bad(msg):
    _errors.append(msg)
    print("  FAIL %s" % msg)


def note(msg):
    print("  ok   %s" % msg)


def strip_comments_and_strings(src):
    """把 C 注释与字符串/字符字面量换成空格，保留换行以便报行号。

    手写状态机而不是正则：`"/*"` 出现在字符串里、`'"'` 出现在注释里这两种
    情况正则都会错，而这道门禁一旦误报就会被人为加白名单绕过，等于失效。
    """
    out = []
    i = 0
    n = len(src)
    state = "code"  # code | line | block | string | char
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if state == "code":
            if c == "/" and nxt == "/":
                state = "line"
                out.append("  ")
                i += 2
                continue
            if c == "/" and nxt == "*":
                state = "block"
                out.append("  ")
                i += 2
                continue
            if c == '"':
                state = "string"
                out.append(" ")
                i += 1
                continue
            if c == "'":
                state = "char"
                out.append(" ")
                i += 1
                continue
            out.append(c)
            i += 1
            continue
        if state == "line":
            if c == "\n":
                state = "code"
                out.append("\n")
            else:
                out.append(" ")
            i += 1
            continue
        if state == "block":
            if c == "*" and nxt == "/":
                state = "code"
                out.append("  ")
                i += 2
                continue
            out.append("\n" if c == "\n" else " ")
            i += 1
            continue
        # string / char
        if c == "\\" and nxt:
            out.append("  ")
            i += 2
            continue
        if (state == "string" and c == '"') or (state == "char" and c == "'"):
            state = "code"
            out.append(" ")
            i += 1
            continue
        out.append("\n" if c == "\n" else " ")
        i += 1
    return "".join(out)


def read_text(path):
    with io.open(path, "r", encoding="utf-8", errors="replace") as fh:
        return fh.read()


def iter_core_files():
    for rel in CORE_DIRS:
        d = os.path.join(ROOT, rel)
        if not os.path.isdir(d):
            continue
        for name in sorted(os.listdir(d)):
            if name.endswith((".c", ".h")):
                yield os.path.join(rel, name)


def check_chip_identifiers():
    """判据 A：代码里出现芯片/外设专有名字即失败（注释与字符串不算）。"""
    hits = []
    for rel in iter_core_files():
        text = strip_comments_and_strings(read_text(os.path.join(ROOT, rel)))
        for line_no, line in enumerate(text.split("\n"), 1):
            for pat in CHIP_PATTERNS:
                m = re.search(pat, line, re.IGNORECASE)
                if m:
                    hits.append((rel, line_no, m.group(0)))
    if hits:
        for rel, line_no, tok in hits[:12]:
            bad("chip knowledge in kernel core: %s:%d -> %r" % (rel, line_no, tok))
        if len(hits) > 12:
            bad("... and %d more chip-knowledge hit(s)" % (len(hits) - 12))
        return False
    note("no chip identifier in kernelsrc core code (comments/strings excluded)")
    return True


def check_reverse_includes():
    """判据 B：内核核心不许 include 板级/芯片头。"""
    hits = []
    for rel in iter_core_files():
        text = read_text(os.path.join(ROOT, rel))
        for line_no, line in enumerate(text.split("\n"), 1):
            if not re.match(r"\s*#\s*include\b", line):
                continue
            for pat in FORBIDDEN_INCLUDES:
                if re.search(pat, line, re.IGNORECASE):
                    hits.append((rel, line_no, line.strip()))
                    break
    if hits:
        for rel, line_no, line in hits[:12]:
            bad("reverse include: %s:%d -> %s" % (rel, line_no, line))
        return False
    note("kernel core never includes a board/chip header")
    return True


def check_driver_placement():
    """判据 C1：kernelsrc/src 下不许有芯片驱动；C2：开档板子必须有钩子实现。"""
    ok = True
    core_src = os.path.join(ROOT, "kernelsrc", "src")
    stray = []
    if os.path.isdir(core_src):
        for name in sorted(os.listdir(core_src)):
            if name.endswith((".c", ".h")) and CHIP_DRIVER_NAME.search(name):
                stray.append(name)
    if stray:
        for name in stray:
            bad("chip driver lives in kernel core: kernelsrc/src/%s (move to board/<chip>/)"
                % name)
        ok = False
    else:
        note("no chip driver file in kernelsrc/src")

    # C2：谁打开 ARKRTOS_USE_LINUX_DRV（构建期 -D，不是板级配置），谁就得把
    # 板级驱动源码真的编进镜像。开关在 Makefile 里，所以判据也落在 Makefile：
    # 支持这个档的 example 必须引用某个 board/<b>/ 下定义了钩子函数的 .c，
    # 否则链接期才炸（或者更糟：钩子被弱符号吃掉，变成 0 驱动假绿）。
    boards = []
    bdir = os.path.join(ROOT, BOARD_DIR)
    if os.path.isdir(bdir):
        boards = sorted(d for d in os.listdir(bdir)
                        if os.path.isdir(os.path.join(bdir, d)))
    hook_impl = {}      # board name -> relative posix path of impl file
    for b in boards:
        bdir_b = os.path.join(ROOT, BOARD_DIR, b)
        for name in sorted(os.listdir(bdir_b)):
            if not name.endswith(".c"):
                continue
            if re.search(r"\b%s\s*\(" % HOOK_SYMBOL,
                         read_text(os.path.join(bdir_b, name))):
                hook_impl[b] = "%s/%s/%s" % (BOARD_DIR, b, name)
                break
    edir = os.path.join(ROOT, EXAMPLE_DIR)
    examples = []
    if os.path.isdir(edir):
        examples = sorted(d for d in os.listdir(edir)
                          if os.path.isfile(os.path.join(edir, d, "Makefile")))
    for ex in examples:
        mk = os.path.join(ROOT, EXAMPLE_DIR, ex, "Makefile")
        text = read_text(mk).replace("\\", "/")
        if "ARKRTOS_USE_LINUX_DRV" not in text:
            continue
        used = [b for b in boards
                if re.search(r"board/%s/" % re.escape(b), text)]
        if not used:
            bad("example %s turns on ARKRTOS_USE_LINUX_DRV but references no board/"
                % ex)
            ok = False
            continue
        wired = [b for b in used if b in hook_impl and hook_impl[b] in text]
        if not wired:
            bad("example %s turns on ARKRTOS_USE_LINUX_DRV but compiles no %s() "
                "implementation (boards referenced: %s)"
                % (ex, HOOK_SYMBOL, ", ".join(used)))
            ok = False
        else:
            note("example %s: LDRV on, driver %s wired"
                 % (ex, ", ".join(hook_impl[b] for b in wired)))
    return ok


def _synth_check(src, expect_hit):
    stripped = strip_comments_and_strings(src)
    hit = any(re.search(p, stripped, re.IGNORECASE) for p in CHIP_PATTERNS)
    return hit == expect_hit


def self_check():
    """9 组合成样本：该抓的抓到、不该抓的不抓。抓不到就判红，不空转。"""
    samples = [
        ("code with chip name", 'static void f(void){ IMX6UL_GPIO_BASE(0); }', True),
        ("code with lowercase vendor", 'reg = stm32_rcc_read(0);', True),
        ("code with mxc struct", 'struct mxc_gpio_port *p = priv;', True),
        ("code with HAL call", 'HAL_GPIO_WritePin(a, b, c);', True),
        ("gpio port letter", 'PORT = GPIOA;', True),
        ("comment only (must not hit)",
         '/* i.MX6UL 这一代没有 DR_SET，见 RM 32.5 */\nint x;', False),
        ("string only (must not hit)",
         'static const char *s = "stm32f427 boot";\nint y;', False),
        ("escaped quote before comment (must not hit)",
         'const char *q = "a\\"b"; /* imx6ul */\nint z;', False),
        ("clean generic code", 'for (i = 0u; i < n; i++) { acc += v[i]; }', False),
    ]
    ok = True
    for name, src, expect in samples:
        if not _synth_check(src, expect):
            bad("self-check: sample %r expected hit=%s, got %s"
                % (name, expect, not expect))
            ok = False
    if ok:
        note("self-check 9/9 (code hits, comments/strings do not)")
    return ok


def main():
    print("hw-decoupling gate: kernel core must stay chip-free")
    if not os.path.isdir(os.path.join(ROOT, "kernelsrc")):
        print("HW-DECOUPLING-GATE FAIL (not in repo root)")
        return 1
    ok = True
    ok = self_check() and ok
    ok = check_chip_identifiers() and ok
    ok = check_reverse_includes() and ok
    ok = check_driver_placement() and ok
    if not ok:
        print("HW-DECOUPLING-GATE FAIL (%d problem(s))" % len(_errors))
        return 1
    print("HW-DECOUPLING-GATE OK (kernel core chip-free, board drivers wired)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
