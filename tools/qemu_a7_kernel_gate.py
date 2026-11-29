#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""i.MX6ULL（Cortex-A7）**Ark 内核** bring-up 门禁：节拍 / 任务切换 / SVC 真在跑。

为什么需要这一道
----------------
`imx6ul-a7`（`tools/qemu_a7_gate.py`）只证明「载体会出字」，
`imx6ul-boot`（`tools/qemu_a7_boot_gate.py`）只证明平台层（MMU/GIC/定时器）
出读数 —— 这两档里**没有 Ark 内核**：没有任务、没有切换、没有 SVC 语义。

`example/qemu_imx6ull_ark/` 才是内核本体：A-profile 没有 PendSV，任务切换走
「就地构造 64 字节帧 + rfeia」这条路（见 `arkrtos_context.S`）。这条路一旦写歪，
表现是 A/B/idle 三方轮转里某一方再也回不来、或者节拍读数漂 —— 而平台层的
四件读数照样全绿。所以必须有一道门禁真把内核跑起来并逐项对账：

  1. **节拍**：任务 A 每 500 ms 打印一次，`d_tick` 落在 1000 附近（±10%），
     `d_ms` 落在 500 附近（±6%）—— 周期准不准，不看单次读数看增量；
  2. **任务切换**：`[B] woke, round=N` 至少 5 次。B 只在 A post 之后才打印，
     所以每一行都是一次真实切换（A → B → idle → A）；
  3. **SVC 通路**：A 每轮调一次 `arkrtos_get_time_ms()` 走 SVC 进内核。两侧紧贴
     同一时刻取值，容差 ±1 ms；只要出现 `SVC_MISMATCH` 就判红（帧解析歪了）；
  4. **无致命异常**：串口里不许出现 `[A7 FATAL]`；栈守卫不许报 `[STK]`。

为什么用 `-icount shift=3` 而不是 `shift=auto`
---------------------------------------------
`shift=auto` 会按实测「每秒执行多少条指令」反推 shift，而本 guest 的空闲循环是
WFI —— icount 的 `sleep=on` 会把 WFI 的停顿也算进虚拟时间，auto 于是把 shift
估得极大（1 条指令 = 数百 µs 到整秒）。之后每条指令都跨过不止一个 500 µs 节拍，
CPU 变成「执行 1 条指令 → 进 1 次节拍中断」的活锁：带栈守卫时节拍体要扫整块栈，
一路恶化，最终在打印现场的代码上二次取数中止（实测 `[A7 FATAL] dabt`）。
同一镜像 `shift=3`（1 条 = 8 ns ≈ 125 MIPS，与 QEMU 上 A7 的实际速率同量级）
稳定跑出正确读数。这是观测口径问题，不是内核缺陷 —— 详见
`docs/QEMU模拟器移植与验证.md`。

自检
----
把合成的好/坏日志喂给同一个判定函数：出现 FATAL、出现 SVC_MISMATCH、
d_tick 越界、B 唤醒次数不够，四种坏法都必须判 FAIL。

边界
----
- QEMU 是 L2 载体，不是真硅（`docs/验证载体分级.md`）。
- 本档 MPU（A-profile 本来没有）/ MMU 按任务分页 / 特权分离 / FPU / 文件系统
  全关（见 `board/imx6ull_100ask/arkrtos_board_config.h`）——「这一档不测」不是
  「跑过了」。
- 任务暂跑 SVC 特权模式；User 模式 + 每任务 SVC 栈是后续档，不在这里判。

用法
----
    py -3 tools/qemu_a7_kernel_gate.py
    py -3 tools/qemu_a7_kernel_gate.py --qemu "D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-arm.exe"
    py -3 tools/qemu_a7_kernel_gate.py --toolchain "D:/env/tools/gnu_gcc/arm_gcc/bin" --keep

退出码 0 = 全过；1 = 缺工具链、编译失败、读数不符、自检没抓住坏日志。
缺工具链或 QEMU 一律 FAIL，不跳过 —— 跳过会把「没验」写成「通过」。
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

MAKEFILE = "example/qemu_imx6ull_ark/Makefile"
BUILD_REL = os.path.join("build", "qemu_imx6ull_ark")
ELF_REL = os.path.join(BUILD_REL, "ark_imx6ull_kernel.elf")

DEFAULT_ARMGCC = "D:/env/tools/gnu_gcc/arm_gcc/bin"
QEMU_CANDIDATES = (
    "D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-arm.exe",
    "C:/Program Files/qemu/qemu-system-arm.exe",
)

MACHINE = "mcimx6ul-evk"
CPU = "cortex-a7"
ICOUNT = "shift=3"
RUN_SECONDS = 60

# 注意两个「500」不是同一件事：
#   ROUND_MS     —— 任务 A 每隔 500 ms 打印一行，d_ms 的期望值就是它；
#   TICK_PERIOD_US —— 内核节拍周期 500 µs，所以一轮 500 ms ≈ 1000 个节拍，
#                     d_tick 的期望值是 ROUND_MS*1000/TICK_PERIOD_US = 1000。
ROUND_MS = 500
TICK_PERIOD_US = 500
EXPECT_D_TICK = ROUND_MS * 1000 // TICK_PERIOD_US
DT_TOL = 100            # d_tick 允许 1000 ± 100（±10%）
DMS_TOL = 30            # d_ms 允许 500 ± 30（±6%）
MIN_A_ROUNDS = 6        # 至少 6 轮 A 打印
MIN_B_WAKES = 5         # 至少 5 次真实切换

FAILURES = []


def ok(detail):
    print("ok   imx6ul-kernel  %s" % detail)


def bad(detail):
    FAILURES.append(detail)
    print("FAIL imx6ul-kernel  %s" % detail)


def find_qemu(explicit):
    if explicit:
        return explicit if os.path.isfile(explicit) else None
    for cand in QEMU_CANDIDATES:
        if os.path.isfile(cand):
            return cand
    return shutil.which("qemu-system-arm")


def find_gcc(toolchain):
    exe = "arm-none-eabi-gcc" + (".exe" if os.name == "nt" else "")
    cand = os.path.join(toolchain, exe)
    if os.path.isfile(cand):
        return toolchain
    return None


def _ints(text, pattern):
    return [int(v) for v in re.findall(pattern, text)]


def judge(text):
    """判串口文本。返回问题列表（空 = 全中）。这段被自检复用。"""
    problems = []

    if "[ark] mcimx6ul-evk cortex-a7 bring-up" not in text:
        problems.append("缺内核 bring-up 横幅（镜像没跑到 main）")

    if "[A7 FATAL]" in text:
        m = re.search(r"\[A7 FATAL\][^\n]*", text)
        problems.append("出现致命异常：%s" % (m.group(0)[:120] if m else "[A7 FATAL]"))

    if "[STK]" in text:
        problems.append("栈守卫报警（[STK]）：上下文栈余量不足")

    a_rounds = len(re.findall(r"\[A\] round=(\d+)", text))
    if a_rounds < MIN_A_ROUNDS:
        problems.append("[A] 打印只有 %d 轮 < %d（内核没跑够窗口）"
                        % (a_rounds, MIN_A_ROUNDS))

    b_wakes = len(re.findall(r"\[B\] woke, round=(\d+)", text))
    if b_wakes < MIN_B_WAKES:
        problems.append("[B] 唤醒只有 %d 次 < %d（任务切换没跑通）"
                        % (b_wakes, MIN_B_WAKES))

    mism = len(re.findall(r"SVC_MISMATCH", text))
    if mism > 0:
        problems.append("SVC 通路失配 %d 次（帧解析歪了）" % mism)
    n_ok = len(re.findall(r"svc_ok", text))
    if n_ok < MIN_B_WAKES:
        problems.append("svc_ok 只有 %d 次 < %d（SVC 通路没测到）"
                        % (n_ok, MIN_B_WAKES))

    # d_tick / d_ms 取所有非首轮读数（首轮 prev=0，增量必然等于绝对值）。
    dticks = [v for v in _ints(text, r"d_tick=(\d+)") if v != 0]
    if len(dticks) < MIN_A_ROUNDS - 1:
        problems.append("d_tick 读数不足（拿到 %d 个非零值）" % len(dticks))
    else:
        lo = EXPECT_D_TICK - DT_TOL
        hi = EXPECT_D_TICK + DT_TOL
        off = [v for v in dticks if v < lo or v > hi]
        if off:
            problems.append("d_tick 越界 %s，应在 [%d, %d]（节拍周期不准）"
                            % (off[:6], lo, hi))

    dms = [v for v in _ints(text, r"d_ms=(\d+)") if v != 0]
    if len(dms) < MIN_A_ROUNDS - 1:
        problems.append("d_ms 读数不足（拿到 %d 个非零值）" % len(dms))
    else:
        off = [v for v in dms if v < ROUND_MS - DMS_TOL or v > ROUND_MS + DMS_TOL]
        if off:
            problems.append("d_ms 越界 %s，应在 [%d, %d]（毫秒换算不准）"
                            % (off[:6], ROUND_MS - DMS_TOL, ROUND_MS + DMS_TOL))

    return problems


def _synthetic(a_rounds=8, b_wakes=7, d_tick=1014, d_ms=507,
               mismatch=False, fatal=False, stk=False):
    lines = [
        "[a7] gic enabled, typer=00000404 timer ppi=29/30 vbar=80000080",
        "",
        "[ark] mcimx6ul-evk cortex-a7 bring-up",
        "[ark] task_a=1 task_b=2 sem=19922944 sysclk=62500000 tick_us=500",
    ]
    for r in range(a_rounds):
        dt = 0 if r == 0 else d_tick
        dm = 0 if r == 0 else d_ms
        verdict = "SVC_MISMATCH" if (mismatch and r == 3) else "svc_ok"
        lines.append("[A] round=%d tick=%d d_tick=%d ms=%d d_ms=%d ms_svc=%d %s"
                     % (r, r * d_tick, dt, r * d_ms, dm, r * d_ms, verdict))
        if r < b_wakes:
            lines.append("[B] woke, round=%d tick=%d" % (r + 1, r * d_tick + 18))
    if fatal:
        lines.append("")
        lines.append("[A7 FATAL] dabt pc=8000AD8C psr=60000113 lr=8000AD88 "
                     "r0=00000000 depth=1")
    if stk:
        lines.append("[STK] context stack low margin low=0x80204b18 margin=12B")
    return "\n".join(lines) + "\n"


def self_check():
    """判定函数必须能抓住每一类退化；写松了这里先红。"""
    if judge(_synthetic()):
        bad("self-check: 好日志被判 FAIL，判定写反了（%s）"
            % "; ".join(judge(_synthetic())))
        return False

    cases = [
        ("出现致命异常", _synthetic(fatal=True)),
        ("SVC 失配", _synthetic(mismatch=True)),
        ("节拍周期不准", _synthetic(d_tick=1400)),
        ("毫秒换算不准", _synthetic(d_ms=700)),
        ("A 轮次不够", _synthetic(a_rounds=2, b_wakes=1)),
        ("B 唤醒不够", _synthetic(b_wakes=2)),
        ("栈守卫报警", _synthetic(stk=True)),
    ]
    caught = sum(1 for _, text in cases if judge(text))
    if caught != len(cases):
        bad("self-check: 只抓住 %d/%d 类退化" % (caught, len(cases)))
        return False
    return True


def build(toolchain, outdir):
    env = dict(os.environ)
    env["TOOLCHAIN"] = toolchain
    r = subprocess.run(["make", "-f", MAKEFILE], cwd=ROOT, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1800)
    if r.returncode != 0:
        bad("build failed: %s" % r.stdout.decode("utf-8", "replace")[-500:])
        return None
    elf = os.path.join(ROOT, ELF_REL)
    if not os.path.isfile(elf):
        bad("build 没产出 %s" % ELF_REL)
        return None
    # -kernel 只吃裸文件名：含中文的绝对路径 QEMU 打不开，所以拷进临时目录跑。
    dst = os.path.join(outdir, "ark_imx6ull_kernel.elf")
    shutil.copyfile(elf, dst)
    return dst


def run_qemu(qemu, outdir):
    try:
        r = subprocess.run([qemu, "-M", MACHINE, "-m", "512M",
                            "-display", "none", "-icount", ICOUNT,
                            "-serial", "stdio", "-kernel",
                            "ark_imx6ull_kernel.elf"],
                           cwd=outdir, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=RUN_SECONDS)
        return r.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as exc:
        # 内核是无限循环，超时是正常路径；收下它已经吐出来的部分。
        raw = exc.output or b""
        return raw.decode("utf-8", "replace") if isinstance(raw, bytes) else str(raw)


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--toolchain", default=DEFAULT_ARMGCC)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)

    if not self_check():
        print("\nQEMU-A7-KERNEL-GATE FAIL (parser self-check)")
        return 1

    qemu = find_qemu(args.qemu)
    toolchain = find_gcc(args.toolchain)
    if not qemu:
        bad("qemu-system-arm not found (tried %s)" % ", ".join(QEMU_CANDIDATES))
    if not toolchain:
        bad("arm-none-eabi-gcc not found (tried %s)" % args.toolchain)
    if FAILURES:
        print("\nQEMU-A7-KERNEL-GATE FAIL (toolchain missing)")
        return 1

    outdir = tempfile.mkdtemp(prefix="imx6ul_a7_kernel_")
    try:
        elf = build(toolchain, outdir)
        if not elf:
            print("\nQEMU-A7-KERNEL-GATE FAIL (build)")
            return 1
        txt = run_qemu(qemu, outdir)
        problems = judge(txt)
        if problems:
            bad("serial reading: %s | got: %r"
                % ("; ".join(problems), txt[-600:]))
            print("\nQEMU-A7-KERNEL-GATE FAIL (reading)")
            return 1
    finally:
        if args.keep:
            print("run dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    ok("tick d_tick=%d±%d / d_ms=%d±%d, [B] woke>=%d, SVC ok (no mismatch), "
       "no FATAL/STK on %s" % (EXPECT_D_TICK, DT_TOL, ROUND_MS, DMS_TOL,
                                MIN_B_WAKES, MACHINE))
    print("QEMU-A7-KERNEL-GATE OK (kernel bring-up on %s)" % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
