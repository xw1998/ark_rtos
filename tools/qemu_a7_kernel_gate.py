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

同一份源码编两档，两档都要跑（`PRIV=` 切档，见 `example/qemu_imx6ull_ark/Makefile`）：

  - **PRIV=0（内核档）**：A/B/idle 全在 SVC 模式，判上面四条；
  - **PRIV=1（用户态档）**：多一个 `task_u` 排在 User(0x10) 模式，每轮两次
    SVC（`arkrtos_get_time_ms` + `arkrtos_task_wait`）都从用户态发起。判据是
    `[U] round=… svc_self=` 里 **本任务分桶计数每轮 +2、末值 ≥ 2×(轮数-1)**：
    这是「r13_usr 逐任务搬家 + trap 帧 CPSR 模式位确实是 0x10」的硬证据，比
    「看起来没崩」可靠。判分桶而不是全局 `svc_from_user`，是因为同一镜像里
    `task_f`（故障回收用例）每秒一次 `task_wait` 也是一次用户态 SVC，全局数会
    被搅成 +2/+3 交替；全局数只判「不倒退、不小于本任务分桶」。A/B 的判据同样
    适用（两个内核任务仍在同一节拍下跑），所以用户态档复用到内核档的判定。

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
- MPU（A-profile 本来没有）/ MMU 按任务分页 / FPU / 文件系统全关（见
  `board/imx6ull_100ask/arkrtos_board_config.h`）——「这一档不测」不是「跑过了」。
- 每任务独立异常栈已在这一档判：横幅 `[ark] tstack` 报出每任务栈顶地址，门禁
  判「互不重复、8 字节对齐、区间不重叠」；`[U]/[F]` 行报各自的水位线，判
  「0 < 水位线 < 4096」。MMU 按任务页表（用户态内存隔离）与 VFP 现场保存
  仍是后续档，不在这里判。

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
PRIV_BUILD_REL = os.path.join("build", "qemu_imx6ull_ark_priv")
PRIV_ELF_REL = os.path.join(PRIV_BUILD_REL, "ark_imx6ull_kernel.elf")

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
MIN_U_ROUNDS = 5        # 用户态档至少 5 轮 [U] 打印
MIN_F_ALIVE = 2         # 故障回收档至少要看到 2 次 [F] alive（任务真活过来了）
TRAP_STACK_BYTES = 4096 # 每任务异常栈容量（arkrtos_port.c 的 A7_TRAP_STACK_WORDS*4）

FAILURES = []


def ok(detail, tag="imx6ul-kernel"):
    print("ok   %-18s %s" % (tag, detail))


def bad(detail, tag="imx6ul-kernel"):
    FAILURES.append("%s: %s" % (tag, detail))
    print("FAIL %-18s %s" % (tag, detail))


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

def _trap_stack_bases(text):
    """解析 `[ark] tstack a=.. b=.. u=.. f=.. idle=..`，返回 {key: 栈顶地址}；
    行不存在返回 None（= 没有证据，判红用）。"""
    m = re.search(r"\[ark\] tstack((?: [a-z]+=[0-9A-Fa-f]+)+)", text)
    if not m:
        return None
    return {k: int(v, 16) for k, v in re.findall(r"([a-z]+)=([0-9A-Fa-f]+)", m.group(1))}

def _trap_stack_problems(text):
    """每任务异常栈的结构判据（内核档/用户态档共用）。

    三类坏法都要判红：
      - 没有 `[ark] tstack` 行：等于没有证据，不能靠「看起来没崩」；
      - 地址重复：又退回「全局一块栈」，跨任务的 C 段仍会互相覆盖；
      - 地址未对齐 / 区间重叠：两块栈在物理上咬在一起，等于没有分开。
    """
    problems = []
    bases = _trap_stack_bases(text)
    if bases is None:
        problems.append("缺 [ark] tstack 行（每任务异常栈地址没有证据）")
        return problems
    if len(bases) < 3:
        problems.append("tstack 只报了 %d 块（至少 a/b/idle）" % len(bases))
    vals = [v for _, v in sorted(bases.items())]
    if len(set(vals)) != len(vals):
        problems.append("tstack 地址有重复（退回全局一块栈）：%s"
                        % ", ".join("%s=%08X" % kv for kv in sorted(bases.items())))
    for k, v in sorted(bases.items()):
        if v == 0:
            problems.append("tstack %s 地址为 0（没分配）" % k)
        elif v % 8 != 0:
            problems.append("tstack %s=%08X 不是 8 字节对齐（AAPCS 栈对齐被破坏）"
                            % (k, v))
    tops = sorted(vals)
    for lo, hi in zip(tops, tops[1:]):
        if hi - lo < TRAP_STACK_BYTES:
            problems.append("tstack 区间重叠：%08X 与 %08X 间距 %d < %d"
                            % (lo, hi, hi - lo, TRAP_STACK_BYTES))
    return problems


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

    problems.extend(_trap_stack_problems(text))

    return problems


def _synthetic(a_rounds=8, b_wakes=7, d_tick=1014, d_ms=507,
               mismatch=False, fatal=False, stk=False):
    lines = [
        "[a7] gic enabled, typer=00000404 timer ppi=29/30 vbar=80000080",
        "",
        "[ark] mcimx6ul-evk cortex-a7 bring-up",
        "[ark] task_a=1 task_b=2 sem=19922944 sysclk=62500000 tick_us=500",
        "[ark] tstack a=8020A000 b=8020B000 idle=80209000",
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


def judge_priv(text):
    """判用户态档（PRIV=1）串口文本。返回问题列表（空 = 全中）。

    先复跑内核档的全部判据（A/B/节拍/SVC/无致命），再加用户态专属两组：

    1) 用户态本身：[U] 轮数、**本任务** SVC 计数 svc_self 每轮 +2、ms 单调递增；
    2) 用户态故障回收（ARKRTOS_USE_A7_USER_FAULT，Makefile 里 UFAULT ?= PRIV）：
       任务 F 用一条 `udf #0` 故意踩雷，期望「恰好一条 `[A7 FAULT]`（kind=1、
       模式位 User）→ 任务在 User 态被重启 → `[F] alive faults=1` 持续打印」。
       判据写死三件事，任何一条不成立都说明回收链断了：
         - 故障行数 = 1（0 = 没判成用户故障直接停机；>1 = 无限重启）；
         - faults 恒为 1（restart 计数器没被重置，重启是真的）；
         - 没有 `recover failed`。
    """
    problems = judge(text)
    tag = "user-task: "

    rows = re.findall(r"\[U\] round=(\d+) mode=user svc_from_user=(\d+) "
                      r"svc_self=(\d+) tstack=(\d+) ms=(\d+)", text)
    if len(rows) < MIN_U_ROUNDS:
        problems.append(tag + "[U] 打印只有 %d 轮 < %d（User 任务没跑够窗口）"
                        % (len(rows), MIN_U_ROUNDS))
        return problems

    rounds = [int(r) for r, _, _, _, _ in rows]
    svcs = [int(v) for _, v, _, _, _ in rows]
    selfs = [int(v) for _, _, v, _, _ in rows]
    tstk = [int(v) for _, _, _, v, _ in rows]
    mss = [int(v) for _, _, _, _, v in rows]

    if rounds != list(range(len(rows))):
        problems.append(tag + "轮次不连续：%s" % rounds[:8])

    # 每轮两次 SVC（get_time_ms + task_wait），打印发生在两次之前；所以同一
    # 个任务的相邻两行必然差 2。判的是**本任务分桶**而不是全局总数：镜像里
    # 还有故障用例 task_f，它每秒一次 task_wait 也是一次用户态 SVC，会把
    # 全局数搅成 +2/+3 交替（曾经因此误判）。
    steps = sorted(set(b - a for a, b in zip(selfs, selfs[1:])))
    if steps != [2]:
        problems.append(tag + "svc_self 增量不是恒为 2：%s（本任务的 User 态 "
                              "SVC 没按轮发生）" % steps[:8])
    need = 2 * (len(rows) - 1)
    if selfs[-1] < need:
        problems.append(tag + "svc_self 末值 %d < %d（本任务的用户态 SVC 次数不够）"
                        % (selfs[-1], need))

    # 全局总数只需「不倒退、不小于本任务分桶」：它被别的用户任务搅动是正常的，
    # 但倒退说明计数被清零，小于分桶说明分桶在别的路径上被写错。
    if svcs != sorted(svcs):
        problems.append(tag + "svc_from_user 全局计数不单调：%s" % svcs[:8])
    elif svcs[-1] < selfs[-1]:
        problems.append(tag + "svc_from_user 全局 %d < 本任务 %d（分桶统计写错）"
                        % (svcs[-1], selfs[-1]))

    if mss != sorted(mss):
        problems.append(tag + "ms 读数不单调：%s" % mss[:8])
    if mss[-1] <= 0:
        problems.append(tag + "ms 读数全为 0（SVC 时间没取到）")

    # ---- 每任务异常栈的水位线（运行期证据，与横幅里的地址互补）----
    # tstack = 本任务那块 4 KB 异常栈的历史最深用量（字节）。0 = 从没用过
    # （trap C 段没跑在本任务自己的栈上），顶到 4096 = 可能已经溢出。
    if any(v <= 0 for v in tstk):
        problems.append(tag + "[U] tstack 出现非正值 %s（本任务的异常栈没被用过）"
                        % tstk[:8])
    elif any(v >= TRAP_STACK_BYTES for v in tstk):
        problems.append(tag + "[U] tstack 顶到 %d（>= %d，异常栈可能已溢出）"
                        % (max(tstk), TRAP_STACK_BYTES))
    if tstk != sorted(tstk):
        problems.append(tag + "[U] tstack 水位线不单调：%s" % tstk[:8])

    # task_f 的异常栈同理：故障回收的 C 段（含打印）必须跑在它自己那块上。
    ftstk = [int(v) for v in re.findall(
        r"\[F\] (?:enter faults=0|alive faults=\d+) tstack=(\d+)", text)]
    if not ftstk:
        problems.append(tag + "缺少 [F] 的 tstack 读数（故障路径的异常栈没证据）")
    elif any(v <= 0 or v >= TRAP_STACK_BYTES for v in ftstk):
        problems.append(tag + "[F] tstack 读数越界：%s（应在 0 < t < %d）"
                        % (ftstk[:8], TRAP_STACK_BYTES))

    # ---- 用户态故障回收 ----
    faults = re.findall(r"\[A7 FAULT\] task=(\d+) kind=(\d+) pc=([0-9A-Fa-f]+) "
                        r"psr=([0-9A-Fa-f]+)", text)
    if len(faults) != 1:
        problems.append(tag + "[A7 FAULT] 行数为 %d != 1（0 = 故障被当致命停机；"
                              ">1 = 任务在无限重启）" % len(faults))
    else:
        if faults[0][1] != "1":
            problems.append(tag + "[A7 FAULT] kind=%s 不是 1(UNDEF)"
                            % faults[0][1])
        if int(faults[0][3], 16) & 0x1F != 0x10:
            problems.append(tag + "[A7 FAULT] psr=%s 的模式位不是 User"
                                  "（故障不是从用户态来的）" % faults[0][3])

    if "[A7 FAULT] recover failed" in text:
        problems.append(tag + "出现 recover failed（内核没接住这次故障）")

    if text.count("[F] enter faults=0") != 1:
        problems.append(tag + "`[F] enter faults=0` 出现 %d 次 != 1"
                        % text.count("[F] enter faults=0"))

    alive = [int(v) for v in re.findall(r"\[F\] alive faults=(\d+)", text)]
    if len(alive) < MIN_F_ALIVE:
        problems.append(tag + "[F] alive 只有 %d 行 < %d（回收后任务没在跑）"
                        % (len(alive), MIN_F_ALIVE))
    elif set(alive) != {1}:
        problems.append(tag + "[F] alive faults 取值不是恒为 1：%s"
                        % sorted(set(alive))[:6])

    return problems


def _synthetic_priv(u_rounds=8, svc_step=2, ms_base=12, drop_u=False,
                    svc_global_step=3, svc_global_reset=False,
                    ms_desc=False, fatal=False, fault_count=1,
                    fault_psr="60000010", fault_kind=1, alive_lines=8,
                    alive_val=1, enter_lines=1, recover_failed=False,
                    tstack_dup=False, tstack_zero=False, tstack_full=False,
                    drop_tstack=False):
    text = _synthetic(a_rounds=u_rounds, b_wakes=u_rounds - 1, fatal=fatal)
    if drop_u:
        return text
    lines = text.splitlines()
    # 用户态档的横幅多两行读数：5 块异常栈地址（a/b/u/f/idle）。
    lines = [ln for ln in lines if not ln.startswith("[ark] tstack")]
    if not drop_tstack:
        a_addr, b_addr = 0x8020A000, 0x8020B000
        if tstack_dup:
            a_addr = b_addr
        lines.append("[ark] tstack a=%08X b=%08X u=%08X f=%08X idle=%08X"
                     % (a_addr, b_addr, 0x8020C000, 0x8020D000, 0x80209000))
    if enter_lines:
        lines.append("[F] enter faults=0 tstack=%d" % (0 if tstack_zero else 96))
    for _ in range(fault_count):
        lines.append("[A7 FAULT] task=4 kind=%d pc=8000B5AC psr=%s lr=8000B3E0 "
                     "usp=802068D0" % (fault_kind, fault_psr))
    if recover_failed:
        lines.append("[A7 FAULT] recover failed")
    for _ in range(alive_lines):
        lines.append("[F] alive faults=%d tstack=%d" % (alive_val,
                                                        0 if tstack_zero else 132))
    for r in range(u_rounds):
        ms = (u_rounds - r) * 507 if ms_desc else r * 507
        # svc_from_user 用与 svc_self 不同的步长：真实镜像里全局数被故障用例
        # task_f 的 task_wait 搅动，判据不能因此判红（这条就是回归保护）。
        gsvc = 0 if (svc_global_reset and r == u_rounds - 1) else r * svc_global_step
        # 水位线随轮次单调涨到 320 字节，封顶 4096（tstack_full 用来越界）。
        tw = 4096 if tstack_full else (88 + min(r, 4) * 58)
        if tstack_zero:
            tw = 0
        lines.append("[U] round=%d mode=user svc_from_user=%d svc_self=%d "
                     "tstack=%d ms=%d" % (r, gsvc, r * svc_step, tw, ms + ms_base))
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

    # 用户态档：好日志必须过，各类退化必须各自判红。
    if judge_priv(_synthetic_priv()):
        bad("self-check(priv): 好日志被判 FAIL（%s）"
            % "; ".join(judge_priv(_synthetic_priv())))
        return False
    # 回归保护：全局数被「同一镜像里其它用户任务」搅动（步长 != 本任务步长）
    # 是正常现象，判据若退化成看全局数，这里先红。
    if judge_priv(_synthetic_priv(svc_global_step=3)):
        bad("self-check(priv): 全局 svc_from_user 被搅动就判红（判据写错）")
        return False
    priv_cases = [
        ("用户态档没有 [U]", _synthetic_priv(drop_u=True)),
        ("本任务 svc_self 不按轮 +2", _synthetic_priv(svc_step=1)),
        ("全局 svc_from_user 计数被清零", _synthetic_priv(svc_global_reset=True)),
        ("用户态档出现致命异常", _synthetic_priv(fatal=True)),
        ("ms 不单调", _synthetic_priv(ms_desc=True)),
        ("用户故障没被回收（没有 FAULT 行）", _synthetic_priv(fault_count=0)),
        ("用户故障后无限重启（FAULT 行两条）", _synthetic_priv(fault_count=2)),
        ("故障 psr 不是 User", _synthetic_priv(fault_psr="60000013")),
        ("故障 kind 不是 UNDEF", _synthetic_priv(fault_kind=4)),
        ("回收后任务没活", _synthetic_priv(alive_lines=0)),
        ("faults 计数被重置", _synthetic_priv(alive_val=2)),
        ("recover failed", _synthetic_priv(recover_failed=True)),
        ("缺 tstack 横幅", _synthetic_priv(drop_tstack=True)),
        ("tstack 地址重复（退回全局一块）", _synthetic_priv(tstack_dup=True)),
        ("tstack 水位线为 0（栈没被用）", _synthetic_priv(tstack_zero=True)),
        ("tstack 水位线顶满", _synthetic_priv(tstack_full=True)),
    ]
    caught = sum(1 for _, text in priv_cases if judge_priv(text))
    if caught != len(priv_cases):
        bad("self-check(priv): 只抓住 %d/%d 类退化" % (caught, len(priv_cases)))
        return False
    return True


def build(toolchain, outdir, priv=0):
    env = dict(os.environ)
    env["TOOLCHAIN"] = toolchain
    args = ["make", "-f", MAKEFILE]
    if priv:
        args += ["PRIV=1", "BUILD=" + PRIV_BUILD_REL]
    r = subprocess.run(args, cwd=ROOT, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1800)
    if r.returncode != 0:
        bad("build failed: %s" % r.stdout.decode("utf-8", "replace")[-500:])
        return None
    elf_rel = PRIV_ELF_REL if priv else ELF_REL
    elf = os.path.join(ROOT, elf_rel)
    if not os.path.isfile(elf):
        bad("build 没产出 %s" % elf_rel)
        return None
    # -kernel 只吃裸文件名：含中文的绝对路径 QEMU 打不开，所以拷进临时目录跑。
    name = "ark_imx6ull_kernel_priv.elf" if priv else "ark_imx6ull_kernel.elf"
    dst = os.path.join(outdir, name)
    shutil.copyfile(elf, dst)
    return dst


def run_qemu(qemu, outdir, elfname="ark_imx6ull_kernel.elf"):
    try:
        r = subprocess.run([qemu, "-M", MACHINE, "-m", "512M",
                            "-display", "none", "-icount", ICOUNT,
                            "-serial", "stdio", "-kernel", elfname],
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
        # 档 1：PRIV=0，A/B/idle 全在内核态。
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
        ok("tick d_tick=%d±%d / d_ms=%d±%d, [B] woke>=%d, SVC ok (no "
           "mismatch), no FATAL/STK on %s"
           % (EXPECT_D_TICK, DT_TOL, ROUND_MS, DMS_TOL, MIN_B_WAKES, MACHINE))

        # 档 2：PRIV=1，多一个 User(0x10) 任务，SVC 从用户态发起。
        elf = build(toolchain, outdir, priv=1)
        if not elf:
            print("\nQEMU-A7-KERNEL-GATE FAIL (build priv)")
            return 1
        txt = run_qemu(qemu, outdir, "ark_imx6ull_kernel_priv.elf")
        problems = judge_priv(txt)
        if problems:
            bad("serial reading: %s | got: %r"
                % ("; ".join(problems), txt[-600:]), tag="imx6ul-user")
            print("\nQEMU-A7-KERNEL-GATE FAIL (reading priv)")
            return 1
        ok("[U] round>=%d all mode=user, svc_self +2/round, "
           "no FATAL/STK on %s" % (MIN_U_ROUNDS, MACHINE), tag="imx6ul-user")
    finally:
        if args.keep:
            print("run dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    print("QEMU-A7-KERNEL-GATE OK (kernel bring-up + user mode on %s)" % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
