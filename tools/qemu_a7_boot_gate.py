#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""i.MX6ULL（Cortex-A7）**平台层**自检门禁：MMU / GIC / 通用定时器真在跑。

为什么需要这一道
----------------
`example/qemu_imx6ull/` 是 `kernelsrc/port/arm/cortex-a7` 的平台层读数程序
（控制台 → 向量表 → MMU → GIC → GPT → 通用定时器 tick）。它比 `imx6ul-a7`
那道载体门禁（`tools/qemu_a7_gate.py`，只证明「载体会出字」）严格一档：

  1. 开 MMU 之后控制台还能继续打印（表错了第一条取指就进异常）；
  2. GIC 真把定时器那条 PPI 投递进来：IAR 读回 0x1d（PPI 29）、spurious = 0；
  3. tick 周期准：中断里打 CNTPCT 时间戳量出的相邻周期落在 62500 ± 64
     （1 kHz @ 62.5 MHz；`-icount shift=auto` 下实测 62521–62530）；
  4. i.MX GPT 的 free-run 计数器会走（两次读数不同）。

这四件事每一件都能在「别的门禁全绿」的情况下静默退化：GIC 分组配错的表现是
「pending 位竖着、IAR 回 1022、CPU 永不进异常」；tick 号抄成 PPI 30 的表现是
「ISENABLE 对不上、串口停在 tick reload 那一行」。所以必须有东西替它盯着。

为什么要 `-icount shift=auto`
------------------------------
不带它时 QEMU 的虚拟时钟按宿主机墙钟推进，定时器到期检查落在 TB 边界，实测
相邻 tick 间隔会在 1–5 个周期之间漂——那测的是宿主调度抖动，不是内核周期。
icount 把虚拟时间钉在指令数上，同一份 ELF 每次跑出的读数一致，才配当门禁。

自检
----
把合成的好/坏日志喂给同一个判定函数：缺任一行、周期越界、GPT 不走，都必须判
FAIL。没有这一段，判定写松了（比如只 grep `IMX6ULL-BOOT OK`）也照样全绿。

边界（不许读过头）
------------------
- QEMU 是 L2 载体，不是真硅（`docs/验证载体分级.md`）。
- 这一档没有 Ark 内核：没有任务切换、没有 SVC 语义、没有 syscall。它只证明地基。
- MMU 只开 SCTLR.M，D-cache/I-cache 全关（开 cache 属 M2）。

用法
----
    py -3 tools/qemu_a7_boot_gate.py
    py -3 tools/qemu_a7_boot_gate.py --qemu "D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-arm.exe"
    py -3 tools/qemu_a7_boot_gate.py --keep

退出码 0 = 全过；1 = 缺工具链、编译失败、读数不符、自检没抓住坏日志。
缺工具链或 QEMU 一律 FAIL，不跳过——跳过会把「没验」写成「通过」。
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

SRC_DIR = os.path.join(ROOT, "example", "qemu_imx6ull")
PLATFORM_DIR = os.path.join(ROOT, "kernelsrc", "port", "arm", "cortex-a7")
LINKER = os.path.join(SRC_DIR, "link.ld")
SOURCES = (
    os.path.join(PLATFORM_DIR, "arkrtos_a7_platform.c"),
    os.path.join(SRC_DIR, "main.c"),
    os.path.join(SRC_DIR, "start.S"),
)

DEFAULT_ARMGCC = "D:/env/tools/gnu_gcc/arm_gcc/bin"
QEMU_CANDIDATES = (
    "D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-arm.exe",
    "C:/Program Files/qemu/qemu-system-arm.exe",
)

MACHINE = "mcimx6ul-evk"
CPU = "cortex-a7"
RUN_SECONDS = 60
ELF_NAME = "ark_imx6ull.elf"

TICK_RELOAD = 62500          # 62.5 MHz / 1 kHz
TICK_TOL = 64                # 与 example/qemu_imx6ull/main.c 的 TICK_TOL 一致

REQUIRED = (
    "[imx6ull] mmu: on",
    "gic: dist=0xa01000 cpu=0xa02000 enabled",
    "[imx6ull] cntfrq = 62500000",
    "[imx6ull] tick reload = %d" % TICK_RELOAD,
    "[imx6ull] irq: last iar = 0x1d",
    "[imx6ull] irq: spurious = 0",
    "[imx6ull] tick: ppi = 29",
    "[imx6ull] IMX6ULL-BOOT OK",
)

FAILURES = []


def ok(detail):
    print("ok   imx6ul-boot  %s" % detail)


def bad(detail):
    FAILURES.append(detail)
    print("FAIL imx6ul-boot  %s" % detail)


def find_qemu(explicit):
    if explicit:
        return explicit if os.path.isfile(explicit) else None
    for cand in QEMU_CANDIDATES:
        if os.path.isfile(cand):
            return cand
    return shutil.which("qemu-system-arm")


def find_gcc():
    exe = "arm-none-eabi-gcc" + (".exe" if os.name == "nt" else "")
    cand = os.path.join(DEFAULT_ARMGCC, exe)
    if os.path.isfile(cand):
        return cand
    return shutil.which("arm-none-eabi-gcc")


def _num(text, pattern):
    m = re.search(pattern, text)
    if not m:
        return None
    raw = m.group(1)
    return int(raw, 16) if raw.lower().startswith("0x") else int(raw)


def judge(text):
    """判串口文本。返回问题列表（空 = 全中）。这段被自检复用。"""
    problems = [line for line in REQUIRED if line not in text]

    count = _num(text, r"irq: count = (\d+)")
    if count is None:
        problems.append("irq: count 行缺失或不是十进制")
    elif count < 21:
        problems.append("irq: count = %d < 21（20 次目标中断没等够）" % count)

    dmin = _num(text, r"counts/tick min = (\d+)")
    dmax = _num(text, r"counts/tick max = (\d+)")
    if dmin is None or dmax is None:
        problems.append("tick 周期读数缺失")
    else:
        if dmin < TICK_RELOAD - TICK_TOL:
            problems.append("counts/tick min = %d 小于 %d（周期短于 1 kHz）"
                            % (dmin, TICK_RELOAD - TICK_TOL))
        if dmax > TICK_RELOAD + TICK_TOL:
            problems.append("counts/tick max = %d 大于 %d（周期长于 1 kHz）"
                            % (dmax, TICK_RELOAD + TICK_TOL))

    ga = _num(text, r"gpt: cnt a = (0x[0-9a-fA-F]+)")
    gb = _num(text, r"gpt: cnt b = (0x[0-9a-fA-F]+)")
    if ga is None or gb is None:
        problems.append("GPT 计数器读数缺失")
    elif ga == gb:
        problems.append("GPT 计数器没走（两次读数都是 0x%x）" % ga)

    if "[imx6ull] IMX6ULL-BOOT FAIL" in text:
        problems.append("串口自己判了 FAIL")
    return problems


def _synthetic(count=21, dmin=62521, dmax=62530, ga="0x384b", gb="0x1e270",
               boot="OK", mmu=True):
    lines = [
        "[imx6ull] Ark platform bring-up (Cortex-A7, mcimx6ul-evk)",
        "[imx6ull] vbar = 0x80000000",
        "[imx6ull] sctlr = 0xc50079",
        "[imx6ull] mmu: on" if mmu else "[imx6ull] mmu: OFF (fatal)",
        "gic: dist=0xa01000 cpu=0xa02000 enabled, se=1",
        "gpt: cnt a = " + ga,
        "gpt: cnt b = " + gb,
        "[imx6ull] cntfrq = 62500000",
        "[imx6ull] tick reload = %d" % TICK_RELOAD,
        "[imx6ull] irq: count = %d" % count,
        "[imx6ull] irq: last iar = 0x1d",
        "[imx6ull] irq: spurious = 0",
        "[imx6ull] tick: ppi = 29",
        "[imx6ull] tick: counts/tick min = %d" % dmin,
        "[imx6ull] tick: counts/tick max = %d" % dmax,
        "[imx6ull] IMX6ULL-BOOT " + boot,
    ]
    return "\n".join(lines) + "\n"


def self_check():
    """判定函数必须能抓住每一类退化；写松了这里先红。"""
    if judge(_synthetic()):
        bad("self-check: 好日志被判 FAIL，判定写反了（%s）"
            % "; ".join(judge(_synthetic())))
        return False

    cases = [
        ("tick 周期短于 1 kHz", _synthetic(dmin=TICK_RELOAD - TICK_TOL - 1)),
        ("tick 周期长于 1 kHz", _synthetic(dmax=TICK_RELOAD + TICK_TOL + 1)),
        ("中断次数不够", _synthetic(count=3)),
        ("GPT 计数器不走", _synthetic(ga="0x1234", gb="0x1234")),
        ("串口自己判 FAIL", _synthetic(boot="FAIL")),
        ("MMU 没开", _synthetic(mmu=False)),
    ]
    caught = sum(1 for _, text in cases if judge(text))
    if caught != len(cases):
        bad("self-check: 只抓住 %d/%d 类退化" % (caught, len(cases)))
        return False
    return True


def build(gcc, outdir):
    for path in SOURCES + (LINKER,):
        if not os.path.isfile(path):
            bad("missing source %s" % os.path.relpath(path, ROOT))
            return None
    elf = os.path.join(outdir, ELF_NAME)
    common = ["-mcpu=" + CPU, "-marm", "-mfloat-abi=soft", "-g", "-O1",
              "-ffreestanding", "-fno-common", "-nostdlib", "-nostartfiles",
              "-fno-builtin", "-ffunction-sections", "-fdata-sections",
              "-Wall", "-Wextra", "-I" + PLATFORM_DIR, "-I" + SRC_DIR,
              "-I" + os.path.join(ROOT, "board", "imx6ull_100ask"),
              # 平台层只需要分区几何（ARKRTOS_TASK_MAX_NUM / CHIP_FLASH_*）；
              # 它是 config/arkrtos_partition.h，不是内核全局配置。
              "-I" + os.path.join(ROOT, "config")]
    objs = []
    try:
        for src in SOURCES:
            obj = os.path.join(outdir, os.path.basename(src) + ".o")
            asm = src.endswith(".S")
            cmd = [gcc] + common + (["-x", "assembler-with-cpp"] if asm else []) \
                + ["-c", src, "-o", obj]
            r = subprocess.run(cmd, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, timeout=300)
            if r.returncode != 0:
                bad("compile failed on %s: %s"
                    % (os.path.basename(src),
                       r.stdout.decode("utf-8", "replace")[-400:]))
                return None
            objs.append(obj)
        r = subprocess.run([gcc, "-mcpu=" + CPU, "-marm", "-mfloat-abi=soft",
                            "-T", LINKER, "-Wl,--gc-sections", "-nostdlib",
                            "-nostartfiles", "-o", elf] + objs + ["-lgcc"],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=300)
    except Exception as exc:                        # noqa: BLE001
        bad("build failed: %s" % exc)
        return None
    if r.returncode != 0 or not os.path.isfile(elf):
        bad("link failed: %s" % r.stdout.decode("utf-8", "replace")[-400:])
        return None
    return elf


def run_qemu(qemu, outdir):
    # -kernel 只吃裸文件名：含中文的绝对路径 QEMU 打不开，所以 cd 进构建目录。
    try:
        r = subprocess.run([qemu, "-M", MACHINE, "-m", "512M",
                            "-display", "none", "-icount", "shift=auto",
                            "-serial", "stdio", "-kernel", ELF_NAME],
                           cwd=outdir, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=RUN_SECONDS)
        return r.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as exc:
        # 自检程序以 wfi 死循环收尾，超时是正常路径；收下它已经吐出来的部分。
        raw = exc.output or b""
        return raw.decode("utf-8", "replace") if isinstance(raw, bytes) else str(raw)


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)

    if not self_check():
        print("\nQEMU-A7-BOOT-GATE FAIL (parser self-check)")
        return 1

    qemu = find_qemu(args.qemu)
    gcc = find_gcc()
    if not qemu:
        bad("qemu-system-arm not found (tried %s)" % ", ".join(QEMU_CANDIDATES))
    if not gcc:
        bad("arm-none-eabi-gcc not found (tried %s)" % DEFAULT_ARMGCC)
    if FAILURES:
        print("\nQEMU-A7-BOOT-GATE FAIL (toolchain missing)")
        return 1

    outdir = tempfile.mkdtemp(prefix="imx6ul_a7_boot_")
    try:
        elf = build(gcc, outdir)
        if not elf:
            print("\nQEMU-A7-BOOT-GATE FAIL (build)")
            return 1
        txt = run_qemu(qemu, outdir)
        problems = judge(txt)
        if problems:
            bad("serial reading: %s | got: %r"
                % ("; ".join(problems), txt[-400:]))
            print("\nQEMU-A7-BOOT-GATE FAIL (reading)")
            return 1
    finally:
        if args.keep:
            print("build dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    ok("MMU on + GIC delivers PPI 29 + 1 kHz tick (62500±%d counts) + GPT runs"
       % TICK_TOL)
    print("QEMU-A7-BOOT-GATE OK (platform layer on %s)" % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))