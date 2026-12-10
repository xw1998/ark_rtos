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
    py -3 tools/qemu_a7_kernel_gate.py --qemu "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe"
    py -3 tools/qemu_a7_kernel_gate.py --toolchain "D:/AItools/msys2/msys64/ucrt64/bin" --keep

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
# BUILD 会作为 make 变量传给 sh（$(shell mkdir -p $(BUILD) && printf ... >
# $(CFG_STAMP))）。若用 os.path.join，Windows 上得到 `build\qemu_...`，
# sh 把反斜杠当转义，戳文件写到另一个名字上，随后 make 报
# "No rule to make target 'build\\qemu_.../.cflags.stamp'"。固定用正斜杠，
# Windows 与 Linux 的 make/sh 都认。
PRIV_BUILD_REL = "build/qemu_imx6ull_ark_priv"
PRIV_ELF_REL = PRIV_BUILD_REL + "/ark_imx6ull_kernel.elf"
IRQ_ELF_REL = "build/qemu_imx6ull_ark_irq/ark_imx6ull_kernel.elf"

DEFAULT_ARMGCC = "D:/AItools/msys2/msys64/ucrt64/bin"
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe",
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
MIN_K_ROWS = 3          # 至少 3 条 [K] 内核侧代读行（用户态读数的唯一来源）
# imx6ull_100ask 分区：CHIP_RAM_BASE = 0x80200000，KERNEL_RAM_BASE = +SHARE(8KB)。
# 用来判「task_f 读的那个地址确实落内核 RAM」，不是随便哪个地址。
A7_KERNEL_RAM_BASE = 0x80202000
MIN_F_ALIVE = 2         # 故障回收档至少要看到 2 次 [F] alive（任务真活过来了）
MIN_V_ROUNDS = 5        # 浮点现场保存档至少 5 轮 [V] 校验（全部 ok）
MIN_W_ROUNDS = 5        # 且至少 5 次 [W] 破坏（证明校验窗口里真有人写过寄存器）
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
        lines.append("[A7 FATAL] dabt pc=0x8000AD8C psr=0x60000113 "
                     "lr=0x8000AD88 r0=0x00000000 depth=1")
    if stk:
        lines.append("[STK] context stack low margin low=0x80204b18 margin=12B")
    return "\n".join(lines) + "\n"


def judge_priv(text):
    """判用户态档（PRIV=1）串口文本。返回问题列表（空 = 全中）。

    先复跑内核档的全部判据（A/B/节拍/SVC/无致命），再判用户态三组：

    1) 用户态任务本身：`[U]` 行轮数、毫秒单调；`[K]` 行（内核侧代读）里
       **本任务** 的 SVC 分桶单调且末值够、异常栈水位线在 (0, 4096) 内、
       页面里的轮次与 `[U]` 行对得上；
    2) 按任务页表（ARKRTOS_USE_MMU_PER_TASK）：`[ark] mmu on=1` 横幅给出两个
       用户页、一个用户只读页与内核标记地址 —— 页必须 4 KB 对齐、互不相同、
       落在 SLOT_RAM 池内；kmark 必须在内核 RAM 且低于 SLOT_RAM 池。task_f 第一
       趟从用户态读它，必须打出 **DABT(kind=4)** 且 `far == kmark`、`fsr` 是权限
       中止而不是转换中止（转换中止 = 映射没建，权限中止 = 映射建了但 PL0 无权）；
       第二趟读只读页必须成功（不许出现 `[F] ro magic BAD`），写同一页必须再打
       一条 **DABT(kind=4)**、`far == ro`、`fsr` 是**写**权限中止（WnR=1）——
       这条证明同一地址空间里能同时存在可写页与只读页（多段权限）；
    3) 故障回收：三趟踩雷（DABT + DABT + UNDEF）各自恰好一条 `[A7 FAULT]`、kind
       顺序为 4 → 4 → 1、psr 模式位都是 User，任务每次都重跑并最终常驻
       `[F] alive pass=4`（`[K] f_pass` 同步定格 4）。

    4) 浮点现场保存（ARKRTOS_USE_A7_FPU）：`[ark] fpu on=1` 时必须有 `[V] round=N ok`
       至少 MIN_V_ROUNDS 条、**一条 BAD 都不许有**，且 `[W] clobber round=N` 至少
       MIN_W_ROUNDS 条 —— BAD 的具体形态是 `[V] ... got=DEAD....`，也就是
       「验证方睡一觉回来发现寄存器里是破坏方写的垃圾」；`[W]` 少说明校验窗口
       里根本没人写过，那样的 `[V] ok` 是空判。`fpu on=0` 时这两组行都不许出现。

    MMU 没打开（`mmu on=0`）时第 2 组按「不隔离」的诚实读数判：必须有且仅有一条
    `[F] no fault on kmark read (isolation off)`、不得出现只读页那趟的行，也不许
    出现任何 `[A7 FAULT]` —— 后两趟踩雷（写只读页、udf 回收）的前提是「越权会
    被拒」，不隔离时它们只会白造故障，而 Linux 可执行文件档正是拿「本档没有
    用户态故障」当红线。这样两档各自判各自的结论，不会把「没开」当成「开了」。
    """
    problems = judge(text)
    tag = "user-task: "

    # ---- 横幅：用户页与内核标记 ----
    mmu_on = False
    kmark = None
    ro_pg = None
    bm = re.search(r"\[ark\] mmu on=(\d+) u=([0-9A-Fa-f]+)"
                   r"(?: f=([0-9A-Fa-f]+))?(?: ro=([0-9A-Fa-f]+))?"
                   r" kmark=([0-9A-Fa-f]+)"
                   r" slot_base=([0-9A-Fa-f]+) slot_total=([0-9A-Fa-f]+)", text)
    if not bm:
        problems.append("缺 `[ark] mmu` 横幅（用户页/内核标记地址没有证据）")
    else:
        mmu_on = bm.group(1) == "1"
        u_pg = int(bm.group(2), 16)
        f_pg = int(bm.group(3), 16) if bm.group(3) else None
        ro_pg = int(bm.group(4), 16) if bm.group(4) else None
        kmark = int(bm.group(5), 16)
        sbase = int(bm.group(6), 16)
        stot = int(bm.group(7), 16)
        if stot == 0:
            problems.append(tag + "slot_total=0（SLOT_RAM 池没有容量）")
        seen = {}
        for name, pg in (("u", u_pg), ("f", f_pg), ("ro", ro_pg)):
            if pg is None:
                continue
            if pg % 4096 != 0:
                problems.append(tag + "用户页 %s=%08X 不是 4 KB 对齐" % (name, pg))
            if pg < sbase or pg + 4096 > sbase + stot:
                problems.append(tag + "用户页 %s=%08X 不在 SLOT_RAM 池 "
                                      "[%08X, %08X) 内" % (name, pg, sbase, sbase + stot))
            if pg in seen:
                problems.append(tag + "用户页 %s 与 %s 是同一页 %08X（页隔离失效）"
                                % (seen[pg], name, pg))
            seen[pg] = name
        if mmu_on and ro_pg is None:
            problems.append(tag + "横幅缺 ro=（只读页地址没有证据，多段权限判不了）")
        if not (A7_KERNEL_RAM_BASE <= kmark < sbase):
            problems.append(tag + "kmark=%08X 不在内核 RAM [%08X, %08X) 内"
                            "（读它就不是「越权读内核数据」了）"
                            % (kmark, A7_KERNEL_RAM_BASE, sbase))

    # ---- [U]：用户任务自己的行 ----
    rows = re.findall(r"\[U\] round=(\d+) mode=user ms=(\d+)", text)
    if len(rows) < MIN_U_ROUNDS:
        problems.append(tag + "[U] 打印只有 %d 轮 < %d（User 任务没跑够窗口）"
                        % (len(rows), MIN_U_ROUNDS))
        return problems
    rounds = [int(r) for r, _ in rows]
    mss = [int(v) for _, v in rows]
    if rounds != list(range(len(rows))):
        problems.append(tag + "轮次不连续：%s" % rounds[:8])
    if mss != sorted(mss):
        problems.append(tag + "ms 读数不单调：%s" % mss[:8])
    if mss[-1] <= 0:
        problems.append(tag + "ms 读数全为 0（SVC 时间没取到）")

    # ---- [K]：内核侧代读的行 ----
    # [K] svc_user= svc_u= tstk_u= [svc_f= tstk_f= faults= f_pass=] u_round=
    ks = re.findall(r"\[K\] svc_user=(\d+) svc_u=(\d+) tstk_u=(\d+)"
                    r"(?: svc_f=(\d+) tstk_f=(\d+) faults=(\d+) f_pass=(\d+))?"
                    r" u_round=(\d+)", text)
    if len(ks) < MIN_K_ROWS:
        problems.append(tag + "`[K]` 行只有 %d 条 < %d（用户态读数没有内核侧证据）"
                        % (len(ks), MIN_K_ROWS))
        return problems

    gsvc  = [int(k[0]) for k in ks]
    usvc  = [int(k[1]) for k in ks]
    utstk = [int(k[2]) for k in ks]
    u_round = [int(k[7]) for k in ks]

    if gsvc != sorted(gsvc):
        problems.append(tag + "[K] svc_user 不单调：%s" % gsvc[:8])
    if usvc != sorted(usvc):
        problems.append(tag + "[K] svc_u 不单调：%s" % usvc[:8])
    elif gsvc[-1] < usvc[-1]:
        problems.append(tag + "[K] 全局 svc_user=%d < 本任务 svc_u=%d（分桶写错）"
                        % (gsvc[-1], usvc[-1]))
    if u_round != sorted(u_round):
        problems.append(tag + "[K] u_round 不单调：%s" % u_round[:8])
    elif u_round[-1] < len(rows) - 1:
        problems.append(tag + "[K] u_round 末值 %d < [U] 行数-1=%d（页面计数丢了）"
                        % (u_round[-1], len(rows) - 1))

    # 本任务每轮至少两次用户态 SVC（打印 + 阻塞），页面轮次为 n 则分桶 ≥ 2n。
    need = 2 * max(u_round[-1] - 1, 0)
    if usvc[-1] < need:
        problems.append(tag + "[K] svc_u 末值 %d < %d（本任务的用户态 SVC 次数不够）"
                        % (usvc[-1], need))

    # 水位线是历史最深用量：首条 [K]（u_round=0）必然为 0 —— 那时用户任务还
    # 没跑过，不算「异常栈没被用」。判的是整段窗口的最大值，以及它单调。
    utstk_max = max(utstk)
    if utstk_max <= 0:
        problems.append(tag + "[K] tstk_u 全程为 0（本任务的异常栈没被用过）")
    elif utstk_max >= TRAP_STACK_BYTES:
        problems.append(tag + "[K] tstk_u 顶到 %d（>= %d，异常栈可能已溢出）"
                        % (utstk_max, TRAP_STACK_BYTES))
    if utstk != sorted(utstk):
        problems.append(tag + "[K] tstk_u 水位线不单调：%s" % utstk[:8])

    has_fault_cols = ks[0][5] is not None
    if has_fault_cols:
        ftstk = [int(k[4]) for k in ks]
        faults = [int(k[5]) for k in ks]
        fpass  = [int(k[6]) for k in ks]
        ftstk_max = max(ftstk)
        if ftstk_max <= 0:
            problems.append(tag + "[K] tstk_f 全程为 0（故障路径的异常栈没被用过）")
        elif ftstk_max >= TRAP_STACK_BYTES:
            problems.append(tag + "[K] tstk_f 顶到 %d（>= %d，异常栈可能已溢出）"
                            % (ftstk_max, TRAP_STACK_BYTES))
        if faults != sorted(faults):
            problems.append(tag + "[K] faults 计数倒退：%s（回收计数被清零）"
                            % faults[:8])
        want_faults = 3 if mmu_on else 0
        if faults[-1] != want_faults:
            problems.append(tag + "[K] faults 终值 %d != %d（%s）"
                            % (faults[-1], want_faults,
                               "DABT+DABT+UNDEF 三次回收" if mmu_on
                               else "不隔离档一次都不许造故障"))
        if fpass[-1] != 4:
            problems.append(tag + "[K] f_pass=%d（应在 4 = 三趟踩雷跑完并常驻）"
                            % fpass[-1])
    elif mmu_on:
        problems.append(tag + "[K] 缺 svc_f/tstk_f/faults 列（故障回收用例没编进来）")

    # ---- [F]：三趟踩雷 ----
    if text.count("[F] enter pass=1") != 1:
        problems.append(tag + "`[F] enter pass=1` 出现 %d 次 != 1"
                        % text.count("[F] enter pass=1"))
    ro_lines = text.count("[F] pass=2 ro")
    want_ro = 1 if mmu_on else 0
    if ro_lines != want_ro:
        problems.append(tag + "`[F] pass=2 ro` 出现 %d 次 != %d"
                        % (ro_lines, want_ro))
    want_udf = 1 if mmu_on else 0
    if text.count("[F] pass=3 udf") != want_udf:
        problems.append(tag + "`[F] pass=3 udf` 出现 %d 次 != %d"
                        % (text.count("[F] pass=3 udf"), want_udf))
    alive = len(re.findall(r"\[F\] alive pass=4", text))
    if alive < MIN_F_ALIVE:
        problems.append(tag + "[F] alive pass=4 只有 %d 行 < %d（回收后任务没在跑）"
                        % (alive, MIN_F_ALIVE))

    # ---- [A7 FAULT]：两次踩雷各自恰好一条，且是「权限中止 + 正确地址」 ----
    # 十六进制字段一律接受可选 `0x` 前缀：`a7_puthex()` 自 702b541 起打印
    # `0x%08x`（八板一份契约），这里两种形态都认，免得契约变了判据就哑掉。
    _hx = r"(?:0x)?([0-9A-Fa-f]+)"
    faults = re.findall(r"\[A7 FAULT\] task=(\d+) kind=(\d+) pc=" + _hx +
                        r" psr=" + _hx + r" lr=" + _hx + r" usp=" + _hx +
                        r"(?: fsr=" + _hx + r" far=" + _hx + r")?", text)
    want_kinds = ["4", "4", "1"] if mmu_on else []
    if len(faults) != len(want_kinds):
        problems.append(tag + "[A7 FAULT] 行数为 %d != %d（少了 = 故障被当致命停机，"
                              "多了 = 任务在无限重启）" % (len(faults), len(want_kinds)))
    else:
        kinds = [f[1] for f in faults]
        if kinds != want_kinds:
            problems.append(tag + "[A7 FAULT] kind 序列 %s != %s（%s）"
                            % (kinds, want_kinds,
                               "应先 DABT(4)、再 DABT(4)、最后 UNDEF(1)"
                               if mmu_on else "不隔离档一次都不许有"))
        tids = set(f[0] for f in faults)
        if faults and len(tids) != 1:
            problems.append(tag + "[A7 FAULT] 故障来自多个任务 %s（不是同一个用例）"
                            % sorted(tids))
        for f in faults:
            psr = int(f[3], 16)
            if psr & 0x1F != 0x10:
                problems.append(tag + "[A7 FAULT] psr=%s 的模式位不是 User"
                                      "（故障不是从用户态来的）" % f[3])
                break
        if mmu_on:
            dabt = faults[0]
            fsr = int(dabt[6], 16) if dabt[6] else None
            far = int(dabt[7], 16) if dabt[7] else None
            if far is None:
                problems.append(tag + "[A7 FAULT] DABT 行缺 far（越权地址没有证据）")
            elif kmark is not None and far != kmark:
                problems.append(tag + "[A7 FAULT] far=%08X != kmark=%08X"
                                      "（不是读内核标记那一条指令）" % (far, kmark))
            if fsr is not None and (fsr & 0x0F) not in (0x0D, 0x0F):
                problems.append(tag + "[A7 FAULT] fsr=%02X 不是权限中止"
                                      "（0xD/0xF；转换中止 = 页表没建好）" % fsr)
            # 第二条 DABT 必须是「写只读页」：far == ro，且 WnR(bit11)=1。
            if len(faults) >= 2:
                dabt2 = faults[1]
                fsr2 = int(dabt2[6], 16) if dabt2[6] else None
                far2 = int(dabt2[7], 16) if dabt2[7] else None
                if far2 is None:
                    problems.append(tag + "[A7 FAULT] 第二条 DABT 缺 far"
                                          "（只读页越权地址没有证据）")
                elif ro_pg is not None and far2 != ro_pg:
                    problems.append(tag + "[A7 FAULT] 第二条 DABT far=%08X != "
                                          "ro=%08X（不是写只读页那一条指令）"
                                    % (far2, ro_pg))
                if fsr2 is not None and (fsr2 & 0x0F) not in (0x0D, 0x0F):
                    problems.append(tag + "[A7 FAULT] 第二条 DABT fsr=%02X 不是"
                                          "权限中止（0xD/0xF）" % fsr2)
                if fsr2 is not None and (fsr2 & 0x800) == 0:
                    problems.append(tag + "[A7 FAULT] 第二条 DABT fsr=%02X 的 WnR=0"
                                          "（不是写访问，只读权限没被判到）" % fsr2)

    if "[A7 FAULT] recover failed" in text:
        problems.append(tag + "出现 recover failed（内核没接住这次故障）")

    # 不隔离档：必须有且仅有一条「读内核标记没 fault」的诚实读数。
    nofault = text.count("[F] no fault on kmark read (isolation off)")
    if mmu_on and nofault != 0:
        problems.append(tag + "按任务页表开着，却出现 `no fault on kmark read`")
    if (not mmu_on) and nofault != 1:
        problems.append(tag + "MMU 未开时 `no fault on kmark read` 出现 %d 次 != 1"
                        % nofault)
    if mmu_on:
        if "[F] ro magic BAD" in text:
            problems.append(tag + "只读页 magic 读错（读这一页本身就失败，"
                                  "说明映射或权限搭错，不是越权写）")
        if "[F] ro write did not fault" in text:
            problems.append(tag + "写只读页没有 fault（只读权限没生效）")
    else:
        if "[F] ro magic BAD" in text or "[F] ro write did not fault" in text:
            problems.append(tag + "MMU 未开却出现只读页那趟的行（口径串了）")

    # ---- 浮点现场保存（[ark] fpu on=） ----
    fm = re.search(r"\[ark\] fpu on=(\d+)(?: v=(\d+) w=(\d+))?", text)
    fpu_on = False
    if not fm:
        problems.append("缺 `[ark] fpu` 横幅（浮点现场保存没有口径）")
    else:
        fpu_on = fm.group(1) == "1"
        vrows = re.findall(r"\[V\] round=(\d+) ok", text)
        vbad = re.findall(r"\[V\] round=(\d+) BAD i=(\d+) want=([0-9A-Fa-f]+) "
                          r"got=([0-9A-Fa-f]+)", text)
        wrows = re.findall(r"\[W\] clobber round=(\d+)", text)
        if fpu_on:
            if fm.group(2) is None or fm.group(3) is None:
                problems.append(tag + "fpu on=1 但横幅缺 v=/w= 任务号")
            elif fm.group(2) == fm.group(3):
                problems.append(tag + "浮点两个夹具任务号相同 %s" % fm.group(2))
            if vbad:
                problems.append(tag + "[V] 有 %d 条 BAD（首条 want=%s got=%s："
                                      "切换没把 s0-s31 交接回来）"
                                % (len(vbad), vbad[0][2], vbad[0][3]))
            if len(vrows) < MIN_V_ROUNDS:
                problems.append(tag + "[V] ok 只有 %d 条 < %d（浮点校验没跑够窗口）"
                                % (len(vrows), MIN_V_ROUNDS))
            if len(wrows) < MIN_W_ROUNDS:
                problems.append(tag + "[W] clobber 只有 %d 条 < %d（没有破坏方，"
                                      "校验是空判）" % (len(wrows), MIN_W_ROUNDS))
        else:
            if vrows or vbad:
                problems.append(tag + "fpu on=0 却出现 [V] 校验行（把没开当成开了）")
            if wrows:
                problems.append(tag + "fpu on=0 却出现 [W] 破坏行")

    return problems

def _synthetic_priv(u_rounds=8, ms_base=12, drop_u=False, drop_k=False,
                    drop_banner=False, ms_desc=False, mmu_on=True,
                    u_page=0x809F1000, f_page=0x809F0000,
                    ro_page=0x809F2000, ro_far=None, ro_fsr="0000080F",
                    ro_lines=1, ro_magic_bad=False, ro_nofault=False,
                    kmark=0x80202030, slot_base=0x809F0000, slot_total=0x10000,
                    svc_u_step=3, svc_u_stall=False, tstk_u=188, tstk_f=248,
                    final_faults=None, final_fpass=4, enter_lines=1,
                    udf_lines=1, alive_lines=8, fault_kinds=None,
                    fault_psr="60000010", far=None, fsr="0000000D",
                    no_fault_line=None, recover_failed=False, fatal=False,
                    fpu_on=True, drop_fpu_banner=False, v_rows=6, w_rows=6,
                    v_bad=False, force_fpu_rows=False):
    text = _synthetic(a_rounds=u_rounds, b_wakes=u_rounds - 1, fatal=fatal)
    if drop_u:
        return text
    lines = text.splitlines()
    lines = [ln for ln in lines if not ln.startswith("[ark] tstack")]
    lines.append("[ark] tstack a=%08X b=%08X u=%08X f=%08X idle=%08X"
                 % (0x8020A000, 0x8020B000, 0x8020C000, 0x8020D000, 0x80209000))
    if not drop_banner:
        lines.append("[ark] mmu on=%d u=%08X f=%08X%s kmark=%08X slot_base=%08X "
                     "slot_total=%08X"
                     % (1 if mmu_on else 0, u_page, f_page,
                        (" ro=%08X" % ro_page) if (mmu_on and ro_page is not None) else "",
                        kmark, slot_base, slot_total))
    if not drop_fpu_banner:
        lines.append("[ark] fpu on=%d%s"
                     % (1 if fpu_on else 0,
                        (" v=5 w=6" if fpu_on else "")))
    if fpu_on or force_fpu_rows:
        for r in range(v_rows):
            lines.append("[V] round=%d ok" % r)
        if v_bad:
            lines.append("[V] round=%d BAD i=0 want=5A5A0000 got=DEAD0100" % v_rows)
        for r in range(w_rows):
            lines.append("[W] clobber round=%d" % r)
    if mmu_on:
        far = kmark if far is None else far
        rfar = ro_far if ro_far is not None else (
            ro_page if ro_page is not None else 0x809F2000)
        kinds = fault_kinds if fault_kinds is not None else [4, 4, 1]
    else:
        kinds = fault_kinds if fault_kinds is not None else []
    want_faults = len(kinds)
    if final_faults is None:
        final_faults = want_faults

    order = []
    dabt_n = 0
    for k in kinds:
        if k == 4:
            if dabt_n == 0:
                order.append(("fault", "[A7 FAULT] task=4 kind=4 pc=0x%08x "
                                      "psr=0x%s lr=0x%08x usp=0x%08x "
                                      "fsr=0x%s far=0x%08x"
                              % (0x8000BBC0, fault_psr, 0x8000BBB0,
                                 f_page + 0xFF0, fsr, far)))
            else:
                order.append(("fault", "[A7 FAULT] task=4 kind=4 pc=0x%08x "
                                      "psr=0x%s lr=0x%08x usp=0x%08x "
                                      "fsr=0x%s far=0x%08x"
                              % (0x8000C21C, fault_psr, 0x8000C210,
                                 f_page + 0xFF0, ro_fsr, rfar)))
            dabt_n += 1
        else:
            order.append(("fault", "[A7 FAULT] task=4 kind=1 pc=0x%08x "
                                  "psr=0x%s lr=0x%08x usp=0x%08x"
                          % (0x8000BC98, fault_psr, 0x8000BC98,
                             f_page + 0x1000)))
    # 只读页那趟的可观测行插在第一条 DABT 之后（真实串口就是这个顺序）。
    if mmu_on:
        pos = 0
        for i, (knd, _) in enumerate(order):
            if knd == "fault":
                pos = i + 1
                break
        extra = ["[F] pass=2 ro"] * ro_lines
        if ro_magic_bad:
            extra.append("[F] ro magic BAD")
        if ro_nofault:
            extra.append("[F] ro write did not fault (isolation off)")
        for j, ln in enumerate(extra):
            order.insert(pos + j, ("ro", ln))
    for _ in range(enter_lines):
        order.insert(0, ("enter", "[F] enter pass=1"))
    for _ in range(udf_lines if mmu_on else 0):
        order.append(("udf", "[F] pass=3 udf"))
    if recover_failed:
        order.append(("pfail", "[A7 FAULT] recover failed"))
    for _ in range(alive_lines):
        order.append(("alive", "[F] alive pass=4"))
    nf = (0 if mmu_on else 1) if no_fault_line is None else no_fault_line
    for _ in range(nf):
        order.append(("nofault", "[F] no fault on kmark read (isolation off)"))
    for _, ln in order:
        lines.append(ln)

    if not drop_k:
        for r in range(u_rounds - 1):
            u_usvc = (0 if svc_u_stall else r * svc_u_step)
            gsvc = u_usvc + 2
            cols = ""
            if mmu_on or final_faults >= 0:
                cols = " svc_f=%d tstk_f=%d faults=%d f_pass=%d" % (
                    4 + r, tstk_f, final_faults, final_fpass)
            lines.append("[K] svc_user=%d svc_u=%d tstk_u=%d%s u_round=%d"
                         % (gsvc, u_usvc, tstk_u, cols, r + 1))
    for r in range(u_rounds):
        ms = (u_rounds - r) * 507 if ms_desc else r * 507
        lines.append("[U] round=%d mode=user ms=%d" % (r, ms + ms_base))
    return "\n".join(lines) + "\n"

def _synthetic_irq(drop=(), stats=None, boot=True, banner=True, quiet=False):
    """IRQ 档的合成日志：默认是「全中」的那份，参数用来做退化变体。"""
    rows = []
    if banner:
        rows.append("[a7] irq core rc=0 lines=160")
    if not quiet:
        rows += [
            "[IRQ] core max=320 attach=0",
            "[IRQ] raise hits=1 arg=1 last=3",
            "[IRQ] again hits=2",
            "[IRQ] sgi_rao_wi disable=0 masked=1 hits=3",
            "[IRQ] enable enable=0 masked=0 hits=4",
            "[IRQ] over_enable=4294967291",
            "[IRQ] orphan detach=0 attached=0 unclaimed+=1",
            "[IRQ] neg range=4294967294 null=4294967295 unbound=4294967291",
            stats or ("[IRQ] stats chips=1 lines=160 attached=0 dispatches=5 "
                      "handled=4 unclaimed=1 bad=0 enable_fail=0"),
            "[IRQ] PASS",
        ]
    rows = [r for r in rows if not any(d in r for d in drop)]
    if boot:
        rows.append("[ark] mcimx6ul-evk cortex-a7 bring-up")
        rows.append("[ark] task_a=1 task_b=2 sem=3 sysclk=528000000 tick_us=500")
    return "\n".join(rows) + "\n"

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

    # 用户态档：好日志（页表开 / 关两档）都必须过，各类退化必须各自判红。
    for name, text in (("MMU 开", _synthetic_priv()),
                       ("MMU 关", _synthetic_priv(mmu_on=False))):
        if judge_priv(text):
            bad("self-check(priv/%s): 好日志被判 FAIL（%s）"
                % (name, "; ".join(judge_priv(text))))
            return False
    # 回归保护：svc_user（全局）被同一镜像里其它用户任务搅动是正常的，判据
    # 只看「不倒退、不小于本任务分桶」；若退化成看全局步长，这里先红。
    if judge_priv(_synthetic_priv(svc_u_step=3)):
        bad("self-check(priv): 全局 svc_user 步长 > 本任务就被判红（判据写错）")
        return False
    priv_cases = [
        ("用户态档没有 [U]", _synthetic_priv(drop_u=True)),
        ("用户态档没有 [K]", _synthetic_priv(drop_k=True)),
        ("缺 mmu 横幅", _synthetic_priv(drop_banner=True)),
        ("ms 不单调", _synthetic_priv(ms_desc=True)),
        ("用户态档出现致命异常", _synthetic_priv(fatal=True)),
        ("svc_u 不随轮增长", _synthetic_priv(svc_u_stall=True)),
        ("tstk_u 为 0（异常栈没被用）", _synthetic_priv(tstk_u=0)),
        ("tstk_u 顶满", _synthetic_priv(tstk_u=TRAP_STACK_BYTES)),
        ("tstk_f 为 0", _synthetic_priv(tstk_f=0)),
        ("faults 终值不足（少一次回收）", _synthetic_priv(final_faults=1)),
        ("正文没有 [F] enter pass=1", _synthetic_priv(enter_lines=0)),
        ("正文没有 [F] pass=3 udf", _synthetic_priv(udf_lines=0)),
        ("回收后任务没活", _synthetic_priv(alive_lines=0)),
        ("缺 DABT（只有 UNDEF）", _synthetic_priv(fault_kinds=[1])),
        ("kind 顺序反（先 UNDEF 后 DABT）", _synthetic_priv(fault_kinds=[1, 4])),
        ("只读页那趟没写（少一条 DABT）", _synthetic_priv(fault_kinds=[4, 1])),
        ("只读页那趟没有 [F] pass=2 ro", _synthetic_priv(ro_lines=0)),
        ("只读页 magic 读错", _synthetic_priv(ro_magic_bad=True)),
        ("写只读页没有 fault", _synthetic_priv(ro_nofault=True)),
        ("第二条 DABT far 不等于 ro", _synthetic_priv(ro_far=0x809F3000)),
        ("第二条 DABT fsr 的 WnR=0（看着像读）", _synthetic_priv(ro_fsr="0000000D")),
        ("第二条 DABT fsr 是转换中止", _synthetic_priv(ro_fsr="00000805")),
        ("只读页未 4 KB 对齐", _synthetic_priv(ro_page=0x809F2800)),
        ("只读页与可写页同一页", _synthetic_priv(ro_page=0x809F1000)),
        ("横幅缺 ro=", _synthetic_priv(ro_page=None)),
        ("f_pass 停在 3", _synthetic_priv(final_fpass=3)),
        ("故障 psr 不是 User", _synthetic_priv(fault_psr="60000013")),
        ("far 不等于 kmark", _synthetic_priv(far=0x80202100)),
        ("fsr 是转换中止而非权限中止", _synthetic_priv(fsr="00000005")),
        ("kmark 落在 SLOT_RAM 里", _synthetic_priv(kmark=0x809F2000)),
        ("用户页未 4 KB 对齐", _synthetic_priv(u_page=0x809F1800)),
        ("两个用户任务同一页", _synthetic_priv(f_page=0x809F1000)),
        ("用户页越出 SLOT_RAM 池", _synthetic_priv(u_page=0x80A00000)),
        ("开着页表却出现 no fault 行", _synthetic_priv(no_fault_line=1)),
        ("页表关却没有 no fault 行", _synthetic_priv(mmu_on=False, no_fault_line=0)),
        ("recover failed", _synthetic_priv(recover_failed=True)),
        ("缺 fpu 横幅", _synthetic_priv(drop_fpu_banner=True)),
        ("浮点校验出现 BAD", _synthetic_priv(v_bad=True)),
        ("[V] ok 行不够", _synthetic_priv(v_rows=2)),
        ("[W] 破坏方行不够", _synthetic_priv(w_rows=2)),
        ("fpu on=0 却有 [V] 行", _synthetic_priv(fpu_on=False, force_fpu_rows=True)),
    ]
    caught = sum(1 for _, text in priv_cases if judge_priv(text))
    if caught != len(priv_cases):
        missing = [n for n, text in priv_cases if not judge_priv(text)]
        bad("self-check(priv): 只抓住 %d/%d 类退化，漏：%s"
            % (caught, len(priv_cases), ", ".join(missing)))
        return False

    # --- IRQ 档 ---------------------------------------------------------
    if judge_irq(_synthetic_irq()):
        bad("self-check(irq): 好日志被判 FAIL（%s）"
            % "; ".join(judge_irq(_synthetic_irq())))
        return False
    irq_cases = [
        ("完全没有 [IRQ] 行", _synthetic_irq(quiet=True)),
        ("GIC 没登记成控制器", _synthetic_irq(banner=False)),
        ("第一次投递没走通", _synthetic_irq(drop=("raise hits=1",))),
        ("第二次投递丢了", _synthetic_irq(drop=("again hits=2",))),
        ("屏蔽账本没记上 / RAO-WI 行为变了", _synthetic_irq(drop=("sgi_rao_wi",))),
        ("复使能没回到未屏蔽", _synthetic_irq(drop=("enable enable=0",))),
        ("enable 失衡没报 -5", _synthetic_irq(drop=("over_enable",))),
        ("orphan 没被记成无人认领", _synthetic_irq(drop=("orphan",))),
        ("负向三连不对", _synthetic_irq(drop=("neg range",))),
        ("stats 行缺失", _synthetic_irq(drop=("stats chips=1",))),
        ("dispatches 与 handled+unclaimed 不自洽",
         _synthetic_irq(stats="[IRQ] stats chips=1 lines=160 attached=0 "
                             "dispatches=4 handled=4 unclaimed=1 bad=0 enable_fail=0")),
        ("unclaimed 没涨（应答没做）",
         _synthetic_irq(stats="[IRQ] stats chips=1 lines=160 attached=0 "
                             "dispatches=4 handled=4 unclaimed=0 bad=0 enable_fail=0")),
        ("自证段自己判 FAIL", _synthetic_irq(drop=("[IRQ] PASS",))),
        ("IRQ 段之后内核卡死", _synthetic_irq(boot=False)),
    ]
    irq_caught = sum(1 for _, text in irq_cases if judge_irq(text))
    if irq_caught != len(irq_cases):
        missing = [n for n, text in irq_cases if not judge_irq(text)]
        bad("self-check(irq): 只抓住 %d/%d 类退化，漏：%s"
            % (irq_caught, len(irq_cases), ", ".join(missing)))
        return False
    return True


IRQ_BUILD_REL = "build/qemu_imx6ull_ark_irq"

# [IRQ] 一档的判据。数字全部写死：它们是**契约**，不是"大概这个量级"。
# 任何一条对不上，都说明链路上少了一跳（见 example/qemu_imx6ull_ark/main.c
# 里 irq_demo() 的注释：哪一跳断了、读数会变成什么）。
IRQ_EXPECT = [
    ("core max=320 attach=0",
     "内核账本长度不对：应为 320 = GIC 的 160 条（A7_GIC_IRQ_LINES）"
     "+ 线性 irq domain 的 160 条（ARKRTOS_IRQ_DOMAIN_BASE 起，5 路 GPIO × 32）；"
     "或 attach 失败（失败时这里会是 -3/-4）"),
    ("raise hits=1 arg=1 last=3",
     "第一次真投递没走通：GIC 没投递 / 异常入口没分发 / 处理器没拿到正确参数"),
    ("again hits=2",
     "同一处理器不能被重复叫起来（要么只认第一次，要么应答没做）"),
    ("sgi_rao_wi disable=0 masked=1 hits=3",
     "屏蔽账本没记上（masked 应为 1），或 SGI 的 RAO/WI 行为与预期不同"),
    ("enable enable=0 masked=0 hits=4",
     "复使能没回到未屏蔽态，或复使能之后再收不到中断"),
    ("over_enable=",   # 具体负值随实现，见下一条断言
     None),
    ("orphan detach=0 attached=0 unclaimed+=1",
     "摘掉处理器后投递必须被记为「无人认领」且仍被应答（不吞中断）"),
    ("stats chips=1 lines=160 attached=0",
     "控制器/线号的账不对：应该恰好 1 个控制器、160 条线、收尾时 0 条挂着"),
    ("[IRQ] PASS", "自证段自己判失败（前缀行里任一断言不成立）"),
]

def judge_irq(txt):
    problems = []
    rows = [ln.strip() for ln in txt.splitlines() if ln.strip().startswith("[IRQ]")]

    if not rows:
        return ["没有任何 [IRQ] 行（IRQ=1 档没起来，或串口读数被截断）"]
    if not any("irq core rc=0 lines=160" in ln for ln in txt.splitlines()):
        problems.append("没有 `[a7] irq core rc=0 lines=160`：GIC 没登记成控制器")

    joined = "\n".join(rows)
    for want, why in IRQ_EXPECT:
        if want.startswith("[IRQ] "):
            needle = want
        else:
            needle = "[IRQ] " + want
        if needle not in joined:
            problems.append("缺 `%s`%s" % (needle, ("：" + why) if why else ""))

    # over_enable / neg 三连的负值：只认 -5 / -2 / -1 的 uint32 写法
    if "[IRQ] over_enable=4294967291" not in joined:
        problems.append("enable 多于 disable 必须报 -5（4294967291），否则「忘了 disable」永远看不见")
    if "[IRQ] neg range=4294967294 null=4294967295 unbound=4294967291" not in joined:
        problems.append("负向三连必须分别是 -2（越界）/ -1（空处理器）/ -5（未挂）")

    # dispatches = handled + unclaimed：账必须自洽
    st = [ln for ln in rows if ln.startswith("[IRQ] stats")]
    if st:
        kv = {}
        for tok in st[-1].split():
            if "=" in tok:
                k, v = tok.split("=", 1)
                kv[k] = v
        try:
            if int(kv["dispatches"]) != int(kv["handled"]) + int(kv["unclaimed"]):
                problems.append("stats 不自洽：dispatches != handled + unclaimed")
            if int(kv["handled"]) != 4:
                problems.append("handled 应为 4（raise/again/rao_wi/enable 各一次），实为 %s"
                                % kv["handled"])
            if int(kv["unclaimed"]) != 1:
                problems.append("unclaimed 应为 1（orphan 那一次），实为 %s" % kv["unclaimed"])
            if int(kv["bad"]) != 0 or int(kv["enable_fail"]) != 0:
                problems.append("bad/enable_fail 应为 0，实为 %s/%s"
                                % (kv["bad"], kv["enable_fail"]))
        except (KeyError, ValueError):
            problems.append("stats 行缺字段或不是数字：%r" % st[-1])

    # orphan 之后必须还能继续往下跑：SGI 是边沿型不会活锁，但「应答没做」
    # 这类错若落在 SPI 上就是整机卡死；这里用「后面还有内核启动行」当探针。
    idx = next((i for i, ln in enumerate(txt.splitlines())
                if ln.strip().startswith("[IRQ] stats")), None)
    if idx is None:
        problems.append("没有 [IRQ] stats 行")
    else:
        tail = "\n".join(txt.splitlines()[idx:])
        if "[ark] task_a=" not in tail:
            problems.append("IRQ 段之后内核没继续启动（应答/分发可能死循环）")
    return problems

def build(toolchain, outdir, priv=0, irq=0):
    env = dict(os.environ)
    env["TOOLCHAIN"] = toolchain
    args = ["make", "-f", MAKEFILE]
    if priv:
        args += ["PRIV=1", "BUILD=" + PRIV_BUILD_REL]
    if irq:
        # 中断核心一档：单独一个构建目录，免得和默认档的 .o 混在一起
        args += ["IRQ=1", "BUILD=" + IRQ_BUILD_REL]
    r = subprocess.run(args, cwd=ROOT, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1800)
    if r.returncode != 0:
        bad("build failed: %s" % r.stdout.decode("utf-8", "replace")[-500:])
        return None
    elf_rel = IRQ_ELF_REL if irq else (PRIV_ELF_REL if priv else ELF_REL)
    elf = os.path.join(ROOT, elf_rel)
    if not os.path.isfile(elf):
        bad("build 没产出 %s" % elf_rel)
        return None
    # -kernel 只吃裸文件名：含中文的绝对路径 QEMU 打不开，所以拷进临时目录跑。
    name = ("ark_imx6ull_kernel_irq.elf" if irq else
            "ark_imx6ull_kernel_priv.elf" if priv else
            "ark_imx6ull_kernel.elf")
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
        ok("[U] round>=%d mode=user, [K] svc_u/tstk ok, per-task page tables "
           "(DABT far==kmark; 写只读页 DABT far==ro 且 WnR=1), 3 faults "
           "recovered, [V]>=%d ok / [W]>=%d (VFP ctx save), no FATAL/STK on %s"
           % (MIN_U_ROUNDS, MIN_V_ROUNDS, MIN_W_ROUNDS, MACHINE),
           tag="imx6ul-user")
        # 档 3：IRQ=1，内核中断核心跑在真 GIC 上 —— SGI 真投递、真应答。
        elf = build(toolchain, outdir, irq=1)
        if not elf:
            print("\nQEMU-A7-KERNEL-GATE FAIL (build irq)")
            return 1
        txt = run_qemu(qemu, outdir, "ark_imx6ull_kernel_irq.elf")
        problems = judge_irq(txt)
        if problems:
            bad("serial reading: %s | got: %r"
                % ("; ".join(problems), txt[-600:]), tag="imx6ul-irq")
            print("\nQEMU-A7-KERNEL-GATE FAIL (reading irq)")
            return 1
        ok("IRQ core: GIC 登记 lines=160, SGI 真投递 hits=4/4, SGI 是 RAO/WI"
           "（不可屏蔽，如实记）, orphan 无人认领=1 且仍应答, 段后内核继续启动",
           tag="imx6ul-irq")
    finally:
        if args.keep:
            print("run dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    print("QEMU-A7-KERNEL-GATE OK (kernel bring-up + user mode on %s)" % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
