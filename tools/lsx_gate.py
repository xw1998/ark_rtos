#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""LoongArch LSX 向量寄存器上下文（ARKRTOS_USE_LSX）的门禁。

为什么需要这一道
----------------
LSX 的 32 个向量寄存器（$vr0..$vr31，每个 128 位）在 FPU 档里**只存了低
64 位**（那部分是 $f0..$f31）。打开 EUEN.SXE 之后，用户态一用向量指令就
会在物理寄存器上留下活值；如果 trap 帧不保存高 64 位，另一个任务用同一组
寄存器，被打断的那个任务回来读到的就是**别人的数据**——这类错误不抛异常、
不改控制流，只让结果安静地错。所以这一类功能有三处典型假绿：

  1. 开关没接线：EUEN.SXE 没打开，vld/vst 直接落 Ecode=13 INE，看上去
     像"没实现"而不是"没保存"；
  2. 存了但没恢复：帧里有数据、恢复序列忘了写回，读数与"没存"一模一样；
  3. 夹具自己就是错的：vld/vst 的基址寻址写错（si12 偏移用了没装载的
     寄存器），或者两个任务用同一份图案——"都相同"什么也证明不了。
     本门禁因此要求**同一条路径上的前置对照**（装完立刻存、不经切换，
     必须 bad=0）与**两份不同图案**（任一任务被对方覆盖就必然不符）。

判据（全过才 0，共 7 项）
------------------------
  A1. `switch-default`：`arkrtos_config.h` 里 `ARKRTOS_USE_LSX` 裸默认 0，
      且有「LSX=1 需要 FPU=1」的 `#error`（没有 FPR 区就没有地方挂向量区）。
  A2. `board-enable`：qemu_loongarch64 板级默认开——defconfig 有
      `ARKRTOS_USE_LSX=y`、Kconfig 有 `config ARKRTOS_USE_LSX`、生成的
      `arkrtos_board_config.h` 是 guard 形式（`#ifndef` / `#define ... 1` /
      `#endif`，命令行 `-DARKRTOS_USE_LSX=0` 仍能压回），且
      `genboard.py --board qemu_loongarch64 --check` 通过。
  B. `frame-size`：`arkrtos_context.S` 在开档时 `LA_FRAME_BYTES 1040`、
     `arkrtos_port.c` 对应 `LA_FR_SIZE (1040u)` / `LA_FR_WORDS (130u)`；
     两个文件的向量区偏移都必须是 `528 + 16*i`（i=0..31）各 32 条，
     即「保存」与「恢复」覆盖同一组槽位（槽位对不上就是第 2 类假绿）。
  C. `euen`：`start.S` 在开关下置 EUEN 的 bit1（SXE），且**不置 bit2**
     （ASXE）——帧里没有 $xr，开 ASXE 会变成静默算错。
  D. `default-build`：默认档（无 EXTRA_CFLAGS）全量重建 + QEMU 实跑，
     读数为两条 `[lsx] pre bad=0`（A/B 各一，前置对照）、
     一条 `[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS`，
     且 `[fcsr]` 的 PASS 行仍在（新功能不许搞坏邻居）。
  E. `off-build`：`EXTRA_CFLAGS="-DARKRTOS_USE_LSX=0 -DARKRTOS_USE_LASX=0"`
     全量重建 + QEMU
     实跑，日志里**一条 `[lsx]` 都不许有**（反向对照：证明 `[lsx]` 行
     确实来自开关而不是夹具无条件编入），同时 `[fcsr]` 的 PASS 行仍在。
  F. 解析器自检：把好日志按四种坏法改动（删 PASS 行、rounds 50->49、
     bad=0->bad=1、删掉一条 pre 行），每种都必须被判红；关档解析器
     `judge_off` 同步自检（好日志判绿，掺一条 `[lsx]` 或删 `[fcsr]`
     PASS 判红）。

T107 起本门禁同时覆盖 LASX（$xr0..$xr31，32 x 256 位）：
  A3. `lasx-switch`：`ARKRTOS_USE_LASX` 裸默认 0，且有「LASX=1 需要 LSX=1」
      的 `#error`；板级默认开（Kconfig 符号 + defconfig=y + 生成头 guard 1）。
  B2. `lasx-frame`：帧长 2080（260 words），32 条 `xvst` + 32 条 `xvld`
      偏移 32*i（i=0..31），槽区起点按 32 字节对齐由 `$t0` 现场算
      （base+1056 向下取整到 32 -> 1040/1056），保存与恢复同一套算式。
  C2. `lasx-euen`：`start.S` 与次核入口在 `ARKRTOS_USE_LASX` 段置
      EUEN.ASXE（bit2，ori 0x4）；LSX 段仍只置 SXE、不置 ASXE。
  D2. 默认档 QEMU 读数增加两条 `[lasx] pre bad=0` 与一条
      `[lasx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS`。
  E2. 关 LASX 档（`-DARKRTOS_USE_LASX=0`）反向对照：0 条 `[lasx]`，
      同时 `[lsx]` 的 pre/verdict 与 `[fcsr]` PASS 仍在（证明 `[lasx]`
      来自开关，且关 LASX 不影响 LSX）。

不覆盖：真机。本机只有 QEMU，`vld/vst` 的 16 字节与 `xvld/xvst` 的 32 字节
对齐语义、dbar/ibar 只有真机能证。

用法
----
    py -3 tools/lsx_gate.py
    py -3 tools/lsx_gate.py --no-build      # 用构建目录里现成的镜像跑 QEMU
    py -3 tools/lsx_gate.py --seconds 30

退出码 0 = 全过；1 = 任一判据不成立 / 缺工具链与 QEMU（缺工具是 FAIL）。
"""

import argparse
import os
import re
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BUILD_DIR = os.path.join(ROOT, "build", "qemu_loongarch64")
ELF_NAME = "ark_qemu_la64.elf"
MK = "example/qemu_loongarch64/Makefile"
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-loongarch64.exe",
)
ROUNDS = 50
LASX_ROUNDS = 50
WINDOW = "528 + 16*i"
WINDOW_LASX = "32*i (xr0..xr31, 32-byte slots)"

FAILS = []
PASSES = []


def ok(name, detail):
    PASSES.append(name)
    print("PASS  %-24s %s" % (name, detail))


def bad(name, detail):
    FAILS.append(name)
    print("FAIL  %-24s %s" % (name, detail))


def read_text(path):
    with open(path, "rb") as f:
        raw = f.read()
    for enc in ("utf-8", "gbk"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return raw.decode("utf-8", "replace")


def run(cmd, cwd=ROOT, env=None):
    e = dict(os.environ)
    e.pop("PYTHONHOME", None)
    e.pop("PYTHONPATH", None)
    if env:
        e.update(env)
    r = subprocess.run(cmd, cwd=cwd, env=e,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return r.returncode, read_text_bytes(r.stdout or b"")


def read_text_bytes(raw):
    for enc in ("utf-8", "gbk"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return raw.decode("utf-8", "replace")


# ---------------------------------------------------------------- A 开关默认

def check_switch_default():
    path = "kernelsrc/include/arkrtos_config.h"
    text = read_text(path)
    m = re.search(r"#ifndef ARKRTOS_USE_LSX\s*\n#define ARKRTOS_USE_LSX\s+(\d+)", text)
    if not m:
        bad("switch-default", "config 头里找不到 ARKRTOS_USE_LSX 的默认值定义")
        return
    default = m.group(1)
    guard = ("ARKRTOS_USE_LSX == 1" in text) and ("ARKRTOS_USE_FPU == 0" in text) \
        and ("#error" in text)
    m2 = re.search(r"#ifndef ARKRTOS_USE_LASX\s*\n#define ARKRTOS_USE_LASX\s+(\d+)", text)
    lasx_guard = ("ARKRTOS_USE_LASX == 1" in text) and ("ARKRTOS_USE_LSX == 0" in text) \
        and ("#error" in text)
    if default != "0":
        bad("switch-default", "LSX 默认值是 %s（应为 0，默认档必须零变化）" % default)
    elif not guard:
        bad("switch-default", "缺「LSX=1 需要 FPU=1」的 #error 依赖检查")
    elif not m2:
        bad("switch-default", "config 头里找不到 ARKRTOS_USE_LASX 的默认值定义")
    elif m2.group(1) != "0":
        bad("switch-default", "LASX 默认值是 %s（应为 0）" % m2.group(1))
    elif not lasx_guard:
        bad("switch-default", "缺「LASX=1 需要 LSX=1」的 #error 依赖检查")
    else:
        ok("switch-default", "LSX/LASX 默认 0 + 两条 #error 依赖检查都在")

# ---------------------------------------------------------- A2 板级默认开

def check_board_enable():
    kconf = read_text("config/kconfig/board/Kconfig.qemu_loongarch64")
    if not re.search(r"^config\s+ARKRTOS_USE_LSX\b", kconf, re.M):
        bad("board-enable", "Kconfig.qemu_loongarch64 里没有 config ARKRTOS_USE_LSX")
        return
    defcfg = read_text("config/qemu_loongarch64_defconfig")
    if not re.search(r"^ARKRTOS_USE_LSX=y\s*$", defcfg, re.M):
        bad("board-enable", "qemu_loongarch64_defconfig 里没有 ARKRTOS_USE_LSX=y")
        return
    hdr = read_text("board/qemu_loongarch64/arkrtos_board_config.h")
    m = re.search(
        r"#ifndef ARKRTOS_USE_LSX\s*\n#define ARKRTOS_USE_LSX\s+(\d+)\s*\n#endif",
        hdr)
    if not m:
        bad("board-enable", "生成头不是 guard 形式的 ARKRTOS_USE_LSX（要 #ifndef/#define/#endif）")
        return
    if m.group(1) != "1":
        bad("board-enable", "生成头里板级默认值是 %s（应为 1）" % m.group(1))
        return
    if not re.search(r"^config\s+ARKRTOS_USE_LASX\b", kconf, re.M):
        bad("board-enable", "Kconfig.qemu_loongarch64 里没有 config ARKRTOS_USE_LASX")
        return
    if not re.search(r"^ARKRTOS_USE_LASX=y\s*$", defcfg, re.M):
        bad("board-enable", "qemu_loongarch64_defconfig 里没有 ARKRTOS_USE_LASX=y")
        return
    m2 = re.search(
        r"#ifndef ARKRTOS_USE_LASX\s*\n#define ARKRTOS_USE_LASX\s+(\d+)\s*\n#endif",
        hdr)
    if not m2:
        bad("board-enable", "生成头不是 guard 形式的 ARKRTOS_USE_LASX")
        return
    if m2.group(1) != "1":
        bad("board-enable", "生成头里 LASX 板级默认值是 %s（应为 1）" % m2.group(1))
        return
    rc, out = run([sys.executable, "tools/kconfig/genboard.py",
                   "--board", "qemu_loongarch64", "--check"])
    if rc != 0:
        bad("board-enable", "genboard --check 失败：\n%s" % out[-300:])
        return
    ok("board-enable", "Kconfig 符号 + defconfig=y（LSX 与 LASX）+ 生成头 guard 为 1 + genboard --check 通过")


# ---------------------------------------------------------------- B 帧布局

def check_frame_layout():
    asm = read_text("kernelsrc/port/loongarch/la64/arkrtos_context.S")
    port = read_text("kernelsrc/port/loongarch/la64/arkrtos_port.c")

    if not re.search(r"#if \(ARKRTOS_USE_LASX == 1\)\s*\n#define LA_FRAME_BYTES\s+2080\s*\n#elif \(ARKRTOS_USE_LSX == 1\)\s*\n#define LA_FRAME_BYTES\s+1040", asm):
        bad("frame-size", "context.S 里没有 LASX 2080 / LSX 1040 两档的 LA_FRAME_BYTES")
        return
    if not re.search(r"#define LA_FR_SIZE\s+\(2080u\)", port):
        bad("frame-size", "port.c 里没有 LASX 档的 LA_FR_SIZE (2080u)")
        return
    if not re.search(r"#define LA_FR_WORDS\s+\(260u\)", port):
        bad("frame-size", "port.c 里没有 LASX 档的 LA_FR_WORDS (260u)")
        return
    if not re.search(r"#define LA_FR_SIZE\s+\(1040u\)", port):
        bad("frame-size", "port.c 里没有 LSX 档的 LA_FR_SIZE (1040u)")
        return
    if not re.search(r"#define LA_FR_WORDS\s+\(130u\)", port):
        bad("frame-size", "port.c 里没有 LSX 档的 LA_FR_WORDS (130u)")
        return

    miss = []
    for mn in ("vst", "vld"):
        for i in range(32):
            insn = r"%s\s+\$vr%d,\s*\\base,\s*%d" % (mn, i, 528 + 16 * i)
            if not re.search(insn, asm):
                miss.append("%s $vr%d@%d" % (mn, i, 528 + 16 * i))
    if miss:
        bad("frame-size", "LSX 向量槽位缺 %d 条（示例 %s）" % (len(miss), miss[0]))
        return

    miss = []
    for mn in ("xvst", "xvld"):
        for i in range(32):
            insn = r"%s\s+\$xr%d,\s*\$t0,\s*%d" % (mn, i, 32 * i)
            if not re.search(insn, asm):
                miss.append("%s $xr%d@%d" % (mn, i, 32 * i))
    if miss:
        bad("frame-size", "LASX 槽位缺 %d 条（示例 %s）" % (len(miss), miss[0]))
        return
    align = len(re.findall(r"addi\.d\s+\$t0,\s*\\base,\s*1056\s*\n\s*srli\.d\s+\$t0,\s*\$t0,\s*5\s*\n\s*slli\.d\s+\$t0,\s*\$t0,\s*5", asm))
    if align < 2:
        bad("frame-size", "LASX 对齐算式只出现 %d 次（保存与恢复必须同一套，要 2 次）" % align)
        return
    ok("frame-size", "帧长 LASX 2080 / LSX 1040；vst/vld 各 32 条覆盖 %s；xvst/xvld 各 32 条覆盖 %s，对齐算式保存/恢复各 1 次" % (WINDOW, WINDOW_LASX))


# ---------------------------------------------------------------- C EUEN

def check_euen():
    text = read_text("example/qemu_loongarch64/start.S")
    m = re.search(r"#if \(ARKRTOS_USE_LSX == 1\)(.*?)#endif", text, re.S)
    if not m:
        bad("euen", "start.S 里没有 ARKRTOS_USE_LSX 的 EUEN 段")
        return
    blk = m.group(1)
    sxe = re.search(r"ori\s+\$t1,\s*\$zero,\s*0x2", blk) is not None
    asxe = re.search(r"ori\s+\$t1,\s*\$zero,\s*0x4", blk) is not None
    m2 = re.search(r"#if \(ARKRTOS_USE_LASX == 1\)(.*?)#endif", text, re.S)
    asxe2 = (m2 is not None) and \
        (re.search(r"ori\s+\$t1,\s*\$zero,\s*0x4", m2.group(1)) is not None)
    ctx = read_text("kernelsrc/port/loongarch/la64/arkrtos_context.S")
    # context.S 里有多个 ARKRTOS_USE_LASX 段（保存/恢复/次核入口），逐个看，
    # 只要有一个是「ori $t2, $zero, 0x4 + csrwr $t1, 0x2」（EUEN 写回）即算数。
    asxe3 = any(
        (re.search(r"ori\s+\$t2,\s*\$zero,\s*0x4", blk) is not None)
        and (re.search(r"csrwr\s+\$t1,\s*0x2", blk) is not None)
        for blk in re.findall(r"#if \(ARKRTOS_USE_LASX == 1\)(.*?)#endif", ctx, re.S)
    )
    if not sxe:
        bad("euen", "LSX 段没有置 EUEN.SXE（bit1，ori 0x2）")
    elif asxe:
        bad("euen", "LSX 段置了 ASXE（bit2）—— LASX 关档时帧里没有 $xr，会变成跨任务静默算错")
    elif not asxe2:
        bad("euen", "start.S 的 LASX 段没有置 EUEN.ASXE（bit2，ori 0x4）")
    elif not asxe3:
        bad("euen", "context.S 次核入口的 LASX 段没有置 EUEN.ASXE（bit2，ori 0x4）")
    else:
        ok("euen", "开机与次核入口：LSX 段只置 SXE、LASX 段置 ASXE")


# ---------------------------------------------------------------- D/E 构建与实跑

def find_qemu(given):
    if given:
        return given if os.path.isfile(given) else None
    for c in QEMU_CANDIDATES:
        if os.path.isfile(c):
            return c
    return None


def build(flags):
    rc, out = run(["make", "-f", MK, "clean"])
    if rc != 0:
        return rc, out
    env = {"EXTRA_CFLAGS": flags} if flags else {}
    return run(["make", "-f", MK, "-j8"], env=env)


def run_qemu(qemu, seconds, need_lsx=True, need_lasx=True):
    """串口走管道而不是 -serial file:：file 后端块缓冲，进程被 kill 时最后
    一个不满 4 KB 的块会丢，读数会变成抽签。"""
    cmd = [qemu, "-machine", "virt", "-kernel", ELF_NAME,
           "-nographic", "-monitor", "none"]
    p = subprocess.Popen(cmd, cwd=BUILD_DIR, stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    chunks = []

    def drain():
        while True:
            b = p.stdout.read(1024)
            if not b:
                break
            chunks.append(b)

    th = threading.Thread(target=drain)
    th.daemon = True
    th.start()

    deadline = time.time() + seconds
    fcsr_at = None
    while time.time() < deadline:
        joined = b"".join(chunks)
        if need_lsx:
            if joined.count(b"[lsx]") >= 1 and joined.count(b"[fcsr]") >= 1 and \
               ((not need_lasx) or joined.count(b"[lasx]") >= 1):
                break
        else:
            if b"[fcsr]" in joined:
                if fcsr_at is None:
                    fcsr_at = time.time()
                elif time.time() - fcsr_at > 1.5:
                    break
        time.sleep(0.05)
    time.sleep(0.6)
    p.kill()
    p.wait()
    th.join(timeout=5)
    data = b"".join(chunks)
    if not data:
        return None
    return read_text_bytes(data)


def judge_off(text):
    lines = text.splitlines()
    lsx = [ln for ln in lines if ln.startswith("[lsx]")]
    lasx = [ln for ln in lines if ln.startswith("[lasx]")]
    fcsr = [ln for ln in lines if ln.startswith("[fcsr]")]
    problems = []
    if lsx:
        problems.append("关档日志里有 %d 条 [lsx]（夹具没被开关包住）" % len(lsx))
    if lasx:
        problems.append("关档日志里有 %d 条 [lasx]（夹具没被开关包住）" % len(lasx))
    if not any("-> PASS" in ln for ln in fcsr):
        problems.append("关档 [fcsr] 没有 PASS 行（关档本身就不工作了）")
    return problems

def judge_lasx_off(text):
    """关 LASX 档（LSX 仍开）：0 条 [lasx]，[lsx] 判决与 [fcsr] 仍在。"""
    lines = text.splitlines()
    lasx = [ln for ln in lines if ln.startswith("[lasx]")]
    problems = []
    if lasx:
        problems.append("关 LASX 档日志里有 %d 条 [lasx]（夹具没被开关包住）" % len(lasx))
    problems.extend(judge_lsx(text, need_lasx=False))
    return problems


def judge_lsx(text, need_lasx=True):
    lines = text.splitlines()

    def count(pred):
        return sum(1 for ln in lines if pred(ln))

    pre = count(lambda s: re.match(r"^\[lsx\] pre bad=0 ", s) is not None)
    verdict = count(lambda s: re.match(
        r"^\[lsx\] A bad=0 rounds=%d \| B bad=0 rounds=%d -> PASS"
        % (ROUNDS, ROUNDS), s) is not None)
    any_lsx = count(lambda s: s.startswith("[lsx]"))
    lpre = count(lambda s: re.match(r"^\[lasx\] pre bad=0 ", s) is not None)
    lverdict = count(lambda s: re.match(
        r"^\[lasx\] A bad=0 rounds=%d \| B bad=0 rounds=%d -> PASS \(xr0\.\.xr31 per task across switches\)"
        % (LASX_ROUNDS, LASX_ROUNDS), s) is not None)
    any_lasx = count(lambda s: s.startswith("[lasx]"))
    fcsr = count(lambda s: s.startswith("[fcsr]") and "-> PASS" in s)

    problems = []
    if pre != 2:
        problems.append("[lsx] pre 行 = %d（要 2 条：A/B 各一条 bad=0 的前置对照）" % pre)
    if verdict != 1:
        problems.append("[lsx] 跨切换 PASS 行 = %d（要 1 条 bad=0 rounds=%d 两边）"
                        % (verdict, ROUNDS))
    if any_lsx != pre + 1:
        problems.append("[lsx] 行数 = %d，除 pre 与 A/B 判决外还有多余行" % any_lsx)
    if need_lasx:
        if lpre != 2:
            problems.append("[lasx] pre 行 = %d（要 2 条：A/B 各一条 bad=0 的前置对照）" % lpre)
        if lverdict != 1:
            problems.append("[lasx] 跨切换 PASS 行 = %d（要 1 条 bad=0 rounds=%d 两边）"
                            % (lverdict, LASX_ROUNDS))
        if any_lasx != lpre + 1:
            problems.append("[lasx] 行数 = %d，除 pre 与 A/B 判决外还有多余行" % any_lasx)
    if fcsr < 1:
        problems.append("[fcsr] 的 PASS 行没了（新功能把邻居搞坏了）")
    return problems


def check_builds(qemu, seconds, no_build):
    # D. 默认档（板级默认已开 LSX；--no-build 时直接用构建目录里的镜像）
    if not no_build:
        rc, out = build("")
        if rc != 0:
            bad("default-build", "默认档重建失败：\n%s" % out[-400:])
            return
    if not os.path.isfile(os.path.join(BUILD_DIR, ELF_NAME)):
        bad("default-build", "构建目录里没有 %s" % ELF_NAME)
        return
    text = run_qemu(qemu, seconds, need_lsx=True)
    if text is None:
        bad("default-build", "QEMU 没写出串口（%d 秒内）" % seconds)
    else:
        problems = judge_lsx(text)
        if problems:
            bad("default-build", problems[0])
        else:
            for ln in text.splitlines():
                if ln.startswith("[lsx]") or ln.startswith("[lasx]"):
                    print("      | %s" % ln)
            ok("default-build", "默认档 QEMU 实跑：LSX 与 LASX 各两条 pre bad=0 + 一条跨切换 PASS + [fcsr] PASS")

    # E. 关档（反向对照：-DARKRTOS_USE_LSX=0 压回 0）
    if no_build:
        return
    # LSX 关档必须连 LASX 一起压回 0：板级 guard 默认 LASX=1，只传 LSX=0 会
    # 命中 arkrtos_config.h 的「LASX=1 需要 LSX=1」#error（依赖检查本身是对的）。
    rc, out = build("-DARKRTOS_USE_LSX=0 -DARKRTOS_USE_LASX=0")
    if rc != 0:
        bad("off-build", "关档重建失败：\n%s" % out[-400:])
        return
    text = run_qemu(qemu, seconds, need_lsx=False)
    if text is None:
        bad("off-build", "QEMU 没写出串口（%d 秒内）" % seconds)
        return
    problems = judge_off(text)
    if problems:
        bad("off-build", problems[0])
        return
    ok("off-build", "关档 QEMU 实跑：0 条 [lsx]/[lasx]、[fcsr] PASS 仍在")

    # E2. 关 LASX 档（LSX 仍开）：反向对照，证明 [lasx] 来自开关且不影响 LSX
    rc, out = build("-DARKRTOS_USE_LASX=0")
    if rc != 0:
        bad("lasx-off-build", "关 LASX 档重建失败：\n%s" % out[-400:])
        return
    text = run_qemu(qemu, seconds, need_lsx=True, need_lasx=False)
    if text is None:
        bad("lasx-off-build", "QEMU 没写出串口（%d 秒内）" % seconds)
        return
    problems = judge_lasx_off(text)
    if problems:
        bad("lasx-off-build", problems[0])
        return
    ok("lasx-off-build", "关 LASX 档 QEMU 实跑：0 条 [lasx]、[lsx] PASS 与 [fcsr] PASS 仍在")


# ---------------------------------------------------------------- F 解析器自检

def check_parser_selfcheck():
    good = "\n".join([
        "[lsx] pre bad=0 out0=1 pat0=1 out16=2 pat16=2",
        "[lsx] pre bad=0 out0=3 pat0=3 out16=4 pat16=4",
        "[lasx] pre bad=0 out0=5 pat0=5 out32=6 pat32=6",
        "[lasx] pre bad=0 out0=7 pat0=7 out32=8 pat32=8",
        "[fcsr] A rm=1 bad=0 rounds=50 | B rm=2 bad=0 rounds=50 -> PASS (FCSR per task)",
        "[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (vr0..vr31 per task)",
        "[lasx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (xr0..xr31 per task across switches)",
        "",
    ])
    mutations = [
        ("删掉 LSX 跨切换 PASS 行", good.replace(
            "[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (vr0..vr31 per task)\n", "")),
        ("LSX rounds 50 -> 49", good.replace("[lsx] A bad=0 rounds=50 | B bad=0 rounds=50", "[lsx] A bad=0 rounds=49 | B bad=0 rounds=49")),
        ("LSX bad=0 -> bad=1", good.replace("[lsx] A bad=0", "[lsx] A bad=1")),
        ("删掉一条 LSX pre 行", good.replace(
            "[lsx] pre bad=0 out0=3 pat0=3 out16=4 pat16=4\n", "")),
        ("删掉 LASX 跨切换 PASS 行", good.replace(
            "[lasx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (xr0..xr31 per task across switches)\n", "")),
        ("LASX rounds 50 -> 49", good.replace("[lasx] A bad=0 rounds=50 | B bad=0 rounds=50", "[lasx] A bad=0 rounds=49 | B bad=0 rounds=49")),
        ("LASX bad=0 -> bad=1", good.replace("[lasx] A bad=0", "[lasx] A bad=1")),
        ("删掉一条 LASX pre 行", good.replace(
            "[lasx] pre bad=0 out0=7 pat0=7 out32=8 pat32=8\n", "")),
    ]
    miss = [name for name, text in mutations if not judge_lsx(text)]
    good_off = "\n".join([
        "[fcsr] A rm=1 bad=0 rounds=50 | B rm=2 bad=0 rounds=50 -> PASS (FCSR per task)",
        "",
    ])
    off_mutations = [
        ("关档日志掺一条 [lsx] pre", good_off + "[lsx] pre bad=0 out0=1 pat0=1 out16=2 pat16=2\n"),
        ("关档日志掺一条 [lsx] PASS", good_off +
         "[lsx] A bad=0 rounds=50 | B bad=0 rounds=50 -> PASS (vr0..vr31 per task)\n"),
        ("关档日志掺一条 [lasx] pre", good_off +
         "[lasx] pre bad=0 out0=5 pat0=5 out32=6 pat32=6\n"),
        ("关档日志删 [fcsr] PASS",
         "[fcsr] A rm=1 bad=0 rounds=50 | B rm=2 bad=0 rounds=50 -> FAIL\n"),
    ]
    miss_off = [name for name, text in off_mutations if not judge_off(text)]
    if judge_lsx(good):
        bad("parser-selfcheck", "好日志被判红了：%s" % judge_lsx(good)[0])
    elif judge_off(good_off):
        bad("parser-selfcheck", "好关档日志被判红了：%s" % judge_off(good_off)[0])
    elif miss:
        bad("parser-selfcheck", "这几种坏法没被判红：%s" % ", ".join(miss))
    elif miss_off:
        bad("parser-selfcheck", "关档这几种坏法没被判红：%s" % ", ".join(miss_off))
    else:
        ok("parser-selfcheck", "开档好日志判绿 + 8 种坏法全判红；关档好日志判绿 + 4 种坏法全判红")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--seconds", type=int, default=25)
    a = ap.parse_args()

    print("== LSX 上下文门禁（ARKRTOS_USE_LSX）==")
    check_switch_default()
    check_board_enable()
    check_frame_layout()
    check_euen()
    check_parser_selfcheck()

    qemu = find_qemu(a.qemu)
    if qemu is None:
        bad("toolchain", "找不到 qemu-system-loongarch64（用 --qemu 指定）")
    else:
        check_builds(qemu, a.seconds, a.no_build)

    print("-" * 60)
    print("%d passed, %d failed" % (len(PASSES), len(FAILS)))
    if FAILS:
        print("LSX-GATE FAIL: " + ", ".join(FAILS))
        return 1
    print("LSX-GATE OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
