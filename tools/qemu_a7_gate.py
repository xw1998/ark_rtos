#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""i.MX6ULL（Cortex-A7，`mcimx6ul-evk`）载体门禁：机器在不在、探针能不能出串口。

为什么需要这一道
----------------
`docs/QEMU模拟器移植与验证.md` §14 记的是「本机 QEMU 能起 Cortex-A7 并打出串口」
这份读数。它是后面 `kernelsrc/port/arm/cortex-a7` 全部工作的前提，但**没有任何
东西会替它盯着**：QEMU 升级、工具链换路径、探针里那个栈顶常量写错、UART 基址
按别的 i.MX 型号抄——这些都能在「别的门禁全绿」的情况下静默退化，直到有人真去
起 A7 才发现串口一个字都没有。

所以这道门禁只看三件可证伪的事：

  1. `qemu-system-arm -M help` 里真有 `mcimx6ul-evk`，`-cpu help` 里真有 `cortex-a7`
     （机器名不是我们编的，是上游 QEMU 定的；换版本就可能没有）；
  2. `tools/imx6ul_probe/` 三个文件用 `arm-none-eabi-gcc -mcpu=cortex-a7 -marm`
     能编出 ELF（不开 MMU、不链 libc）；
  3. 在 QEMU 里真跑起来，串口打出三行判据：
       `hello from mcimx6ul-evk cortex-a7`
       `probe: uart1=0x02020000 sp=0x9ff00000`
       `1611469364`（= 0x600D1234 的十进制）

第三段是自检：把合成的好坏日志喂给同一个判定函数，缺任一行都必须判 FAIL。
没有这一段，判定写松了（比如只 grep 一个 `hello`）也照样全绿。

边界（不许读过头）
------------------
- **QEMU 不是真硅。** 这一档是 L2 载体，不是板级读数，不能升 L3
  （见 `docs/验证载体分级.md`）。
- 它证明的是「载体会出字」，**不是** Ark 能跑在 i.MX6ULL 上，也不是 Linux
  `zImage` + `rootfs.img` 能起。
- 上游 9.2.3 没有 LCD / 触摸 / LED / at24cxx / 网卡模型（100ask 那一份才有），
  这一档不覆盖任何可视化外设。

用法
----
    py -3 tools/qemu_a7_gate.py
    py -3 tools/qemu_a7_gate.py --qemu "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe"
    py -3 tools/qemu_a7_gate.py --keep      # 保留构建目录

退出码 0 = 全过；1 = 机器/CPU 缺、编译失败、读数不符、自检没抓住坏日志。
缺工具链或 QEMU 一律 FAIL，不跳过——跳过会把「没验」写成「通过」。
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

PROBE_DIR = os.path.join(HERE, "imx6ul_probe")
PROBE_SRC = ("start.S", "probe.c", "link.ld")

DEFAULT_ARMGCC = "D:/AItools/msys2/msys64/ucrt64/bin"
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe",
    "C:/Program Files/qemu/qemu-system-arm.exe",
)

MACHINE = "mcimx6ul-evk"
CPU = "cortex-a7"
RUN_SECONDS = 6

EXPECT = (
    "hello from mcimx6ul-evk cortex-a7",
    "probe: uart1=0x02020000 sp=0x9ff00000",
    "1611469364",
)

FAILURES = []


def ok(detail):
    print("ok   imx6ul-a7  %s" % detail)


def bad(detail):
    FAILURES.append(detail)
    print("FAIL imx6ul-a7  %s" % detail)


def find_qemu(explicit):
    if explicit:
        return explicit if os.path.isfile(explicit) else None
    for cand in QEMU_CANDIDATES:
        if os.path.isfile(cand):
            return cand
    found = shutil.which("qemu-system-arm")
    return found


def find_tool(name):
    exe = name + (".exe" if os.name == "nt" else "")
    cand = os.path.join(DEFAULT_ARMGCC, exe)
    if os.path.isfile(cand):
        return cand
    return shutil.which(name)


def judge(text):
    """判串口文本。返回缺失的行列表（空 = 全中）。这段被自检复用。"""
    missing = [line for line in EXPECT if line not in text]
    return missing


def self_check():
    """判定函数必须能抓住每一种缺行；写松了这里先红。"""
    good = "\n".join(EXPECT) + "\n"
    if judge(good):
        bad("self-check: 好日志被判 FAIL，判定写反了")
        return False
    caught = 0
    for i in range(len(EXPECT)):
        broken = "\n".join(l for j, l in enumerate(EXPECT) if j != i) + "\n"
        if judge(broken):
            caught += 1
    if caught != len(EXPECT):
        bad("self-check: 只抓住 %d/%d 种缺行" % (caught, len(EXPECT)))
        return False
    return True


def check_machine_and_cpu(qemu):
    for sub, want, what in ((("-M", "help"), MACHINE, "machine"),
                            (("-cpu", "help"), CPU, "cpu")):
        try:
            r = subprocess.run([qemu] + list(sub), stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, timeout=60)
        except Exception as exc:                    # noqa: BLE001
            bad("%s list failed: %s" % (what, exc))
            return False
        txt = r.stdout.decode("utf-8", "replace")
        if want not in txt:
            bad("%s '%s' not offered by %s" % (what, want, os.path.basename(qemu)))
            return False
    return True


def build(gcc, outdir):
    for name in PROBE_SRC:
        if not os.path.isfile(os.path.join(PROBE_DIR, name)):
            bad("missing source tools/imx6ul_probe/%s" % name)
            return None
    elf = os.path.join(outdir, "probe.elf")
    cmd = [gcc, "-mcpu=" + CPU, "-marm", "-nostdlib", "-nostartfiles",
           "-ffreestanding", "-O1", "-T", os.path.join(PROBE_DIR, "link.ld"),
           os.path.join(PROBE_DIR, "start.S"),
           os.path.join(PROBE_DIR, "probe.c"), "-o", elf]
    try:
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=180)
    except Exception as exc:                        # noqa: BLE001
        bad("compile failed: %s" % exc)
        return None
    if r.returncode != 0 or not os.path.isfile(elf):
        bad("compile failed: %s" % r.stdout.decode("utf-8", "replace")[-300:])
        return None
    return elf


def run_qemu(qemu, elf, outdir):
    # QEMU 的窄字符路径 API 吃不下含中文的绝对路径，所以 cd 进构建目录传裸文件名。
    try:
        r = subprocess.run([qemu, "-M", MACHINE, "-m", "512M", "-kernel", "probe.elf",
                            "-display", "none", "-serial", "stdio"],
                           cwd=outdir, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=RUN_SECONDS)
        txt = r.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as exc:
        # 探针以死循环收尾，超时是正常路径；把它已经吐出来的部分收下。
        raw = exc.output or b""
        txt = raw.decode("utf-8", "replace") if isinstance(raw, bytes) else str(raw)
    return txt


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)

    if not self_check():
        print("\nQEMU-A7-GATE FAIL (parser self-check)")
        return 1

    qemu = find_qemu(args.qemu)
    gcc = find_tool("arm-none-eabi-gcc")
    if not qemu:
        bad("qemu-system-arm not found (tried %s)" % ", ".join(QEMU_CANDIDATES))
    if not gcc:
        bad("arm-none-eabi-gcc not found (tried %s)" % DEFAULT_ARMGCC)
    if FAILURES:
        print("\nQEMU-A7-GATE FAIL (toolchain missing)")
        return 1

    if not check_machine_and_cpu(qemu):
        print("\nQEMU-A7-GATE FAIL")
        return 1

    outdir = tempfile.mkdtemp(prefix="imx6ul_a7_gate_")
    try:
        elf = build(gcc, outdir)
        if not elf:
            print("\nQEMU-A7-GATE FAIL (build)")
            return 1
        txt = run_qemu(qemu, elf, outdir)
        missing = judge(txt)
        if missing:
            bad("serial reading incomplete, missing: %s | got: %r"
                % (missing, txt[-300:]))
            print("\nQEMU-A7-GATE FAIL (reading)")
            return 1
    finally:
        if args.keep:
            print("build dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    ok("machine/cpu offered, probe builds, %d s QEMU run prints all 3 UART lines"
       % RUN_SECONDS)
    print("QEMU-A7-GATE OK (machine + cpu + bare-metal probe on %s)" % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))