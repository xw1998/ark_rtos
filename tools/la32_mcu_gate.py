#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""LoongArch32 的 MCU 级运行取证：构建 + 在 qemu-system-loongarch32 上真跑。

为什么需要这一道
----------------
2026-12-02 之前，LA32 这个目标只有「编译 + 链接」一档读数：上游 QEMU 没有
loongarch32 系统模拟器，本机也没有 LA32 板子，所以 `example/qemu_loongarch32`
的六组链路（节拍 / 任务切换 / 信号量 / 阻塞唤醒 / 存储栈 / 控制台 Shell）全部
只到「能出 ELF」。那一段的文档写得很清楚，但它有一个副作用：任何人看
`readme.md` 的架构表时，都会把 LA32 读成「和 LA64 一样支持」——两件事其实
差一个量级。

2026-12-02 用户裁定 + 载体到位：LA32 市面上只有 MCU 级芯片（没有带 MMU 的
LA32），所以本目标的**支持面就是 MCU 级**（PLV0、无分页、无用户态），而执行
载体由本机自建的 `qemu-system-loongarch32`（源自 gitee.com/loongson-edu/
la32r-QEMU，机器 `ls3a5k32`）提供。于是这一档从 L1（编译面）升到 L2（QEMU
运行），本门禁负责把「升档」这件事钉成可复跑的判据。

本项判什么
----------
A. 源码 pin（防止悄悄换档后继续沿用这份读数）：
   1) 板级配置必须是 MCU 档：`ARKRTOS_USE_PRIV / MPU / FPU` 全为 0 —— 打开
      特权分离或分页就不再是「MCU 级」，这份读数也就不再覆盖它；
   2) 构建口径是 `-march=loongarch32 -mabi=ilp32d`（LA32 的 32 位 ABI）；
   3) 示例里六组读数的打印标记都在（少了哪一组就是悄悄删考题）；
B. 载体自证：`-M help` 必须列出 `ls3a5k32`。找不到 qemu 或工具链 = FAIL，
   不降级成「跳过」——没有载体就不能保留 L2 主张；
C. 运行取证（一条 QEMU 进程里跑完）：
   - 启动行 `[Ark RTOS] board: qemu_loongarch32`；
   - 节拍：`[A] round=` 至少 3 轮，每轮 `d_tick` 落在 1000±5%（500 us ×
     2 kHz），`d_ms` 与 `ms_svc` 同步增长且每行 `svc_ok`；
   - 任务切换 + 信号量 + 阻塞唤醒：`[B] woke, round=` 至少 3 轮；
   - 存储栈：`[FS] PASS`，且负对照 `overwrite-without-erase rc=4294967295`
     （NOR 只能 1→0）必须在；
   - 控制台 Shell：`Ark Shell v1.0`、`version   : 0.0.3`、
     `tasks: 5 used / 32 max`、`stack: check ok`（栈用量是实测值）；
   - 全文不许有 FATAL / FAIL / 未实现指令停机。

不覆盖：不判 QEMU 的时序精度（`-icount` 没开，`d_tick` 允许 5% 抖动），也不
判这份读数与真机的关系——LA32 没有带 MMU 的芯片，本档的上限就是 L2。

用法
----
    py -3 tools/la32_mcu_gate.py
    py -3 tools/la32_mcu_gate.py --qemu D:/path/qemu-system-loongarch32.exe
    py -3 tools/la32_mcu_gate.py --source-only     # 只跑源码 pin 与解析器自检

退出码 0 = 全过；1 = 任一判据不成立（缺载体也算 FAIL）。
"""

import argparse
import os
import re
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BOARD_CFG = os.path.join(ROOT, "board", "qemu_loongarch32", "arkrtos_board_config.h")
MAKEFILE = "example/qemu_loongarch32/Makefile"
BUILD_DIR = os.path.join(ROOT, "build", "qemu_loongarch32")
ELF = os.path.join(BUILD_DIR, "ark_qemu_loongarch32.elf")
MAIN_C = os.path.join(ROOT, "example", "qemu_loongarch32", "main.c")

QEMU_CANDIDATES = [
    "D:/env/tools/qemu/la32/mingw64/bin/qemu-system-loongarch32.exe",
    "qemu-system-loongarch32",
]
GCC_CANDIDATES = [
    "D:/LoongIDE/la32-tool/bin/loongarch32-newlib-elf-gcc.exe",
    "loongarch32-newlib-elf-gcc",
]

PORT = 45719

PASSES = []
FAILS = []


def read_text(path):
    with open(path, "rb") as f:
        return f.read().decode("utf-8", "replace")


def check(name, cond, detail_ok, detail_bad):
    if cond:
        PASSES.append(name)
        print("  ok   %-24s %s" % (name, detail_ok))
    else:
        FAILS.append(name)
        print("  FAIL %-24s %s" % (name, detail_bad))


# ---------------------------------------------------------------- A. 源码 pin

def macro_value(text, name):
    """取 `#define <name> <value>` 的数值（去掉 u/U 后缀）。没有就返回 None。"""
    m = re.search(r"^[ \t]*#[ \t]*define[ \t]+%s[ \t]+([0-9]+)[uUlL]*" % re.escape(name),
                  text, re.M)
    return int(m.group(1)) if m else None


def check_source():
    cfg = read_text(BOARD_CFG)
    tri = {n: macro_value(cfg, n) for n in
           ("ARKRTOS_USE_PRIV", "ARKRTOS_USE_MPU", "ARKRTOS_USE_FPU")}
    check("mcu-tier-flags",
          all(v == 0 for v in tri.values()),
          "板级配置是 MCU 档：PRIV/MPU/FPU 全 0（PLV0、无分页、无特权用户态）",
          "板级配置不再是 MCU 档：%r（打开分页/用户态后本档读数不再覆盖它）" % (tri,))

    mk = read_text(os.path.join(ROOT, MAKEFILE))
    check("arch-flags",
          "-march=loongarch32" in mk and "-mabi=ilp32d" in mk,
          "构建口径 -march=loongarch32 -mabi=ilp32d",
          "Makefile 的 ARCH_FLAGS 不是 LA32 / ilp32d")

    main_src = read_text(MAIN_C)
    marks = ('"[A] round=', '"[B] woke', '"[FS] blk', '"[FS] PASS')
    missing = [m for m in marks if m not in main_src]
    check("example-probes",
          not missing,
          "示例里六组读写数的打印标记都在（节拍/切换/信号量/阻塞唤醒/存储栈/Shell）",
          "示例里少了读数标记：%r（少了哪组就是悄悄删考题）" % (missing,))


# ------------------------------------------------------------ B. 解析器自检

TICK_RE = re.compile(r"\[A\] round=(\d+) tick=(\d+) d_tick=(\d+) ms=(\d+) "
                     r"d_ms=(\d+) ms_svc=(\d+)(.*)$", re.M)
B_RE = re.compile(r"\[B\] woke, round=(\d+)")


def judge(txt):
    """把 QEMU 串口全文变成问题列表（空 = 通过）。"""
    bad = []

    if "[Ark RTOS] board: qemu_loongarch32" not in txt:
        bad.append("没有看到启动行 `[Ark RTOS] board: qemu_loongarch32`")
    if "tick_period_us=500" not in txt:
        bad.append("启动行里没有 tick_period_us=500（节拍口径变了）")

    for pat, why in ((r"\[Ark RTOS\] FATAL:", "内核 FATAL"),
                     (r"Instruction Non-Existent", "未实现指令停机"),
                     (r"Page invalid exception", "缺页异常（不该开分页）"),
                     (r"SVC_MISMATCH", "SVC 读数与节拍换算对不上"),
                     (r"\[FS\] .*FAIL", "存储栈自检失败")):
        m = re.search(pat, txt)
        if m:
            line = txt[m.start():].splitlines()[0]
            bad.append("%s：%s" % (why, line[:80]))

    # round=0 是任务 A 的第一次打印：它没有「上一次读数」，d_tick/d_ms 天然是 0，
    # 不是缺陷。周期判据从 round>=1 起算。
    ticks = [r for r in TICK_RE.findall(txt) if int(r[0]) >= 1]
    if len(ticks) < 3:
        bad.append("`[A] round=` 只有 %d 轮（至少要 3 轮才看得出节拍稳定）"
                   % len(ticks))
    for r in ticks:
        d_tick = int(r[2])
        if not (950 <= d_tick <= 1050):
            bad.append("[A] round=%s 的 d_tick=%d，不在 1000±5%%（500 us 周期）"
                       % (r[0], d_tick))
            break
    for r in ticks:
        ms, d_ms, ms_svc = int(r[3]), int(r[4]), int(r[5])
        if d_ms not in (500, 501):
            bad.append("[A] round=%s 的 d_ms=%d，不是 500 ms 周期" % (r[0], d_ms))
            break
        if abs(ms_svc - ms) > 2:
            bad.append("[A] round=%s ms=%d 与 ms_svc=%d 差超过 2 ms" % (r[0], ms, ms_svc))
            break
        if r[6].strip() != "svc_ok":
            bad.append("[A] round=%s 的 SVC 尾标是 %r" % (r[0], r[6]))
            break

    b = [int(x) for x in B_RE.findall(txt)]
    if len(b) < 3:
        bad.append("`[B] woke, round=` 只有 %d 轮（信号量/唤醒链没跑够）" % len(b))

    if "[FS] PASS" not in txt:
        bad.append("没有 `[FS] PASS`（littlefs/VFS/procfs 这条链没跑到底）")
    if "overwrite-without-erase rc=4294967295" not in txt:
        bad.append("缺 NOR 负对照读数（不擦再写必须被拒，rc=-1）")

    if "Ark Shell v1.0" not in txt:
        bad.append("控制台 Shell 没起来（没有 `Ark Shell v1.0`）")
    if "version   : 0.0.3" not in txt:
        bad.append("shell 的 `version` 命令没回 `version   : 0.0.3`")
    if "tasks: 5 used / 32 max" not in txt:
        bad.append("shell 的 `task` 命令没回 `tasks: 5 used / 32 max`")
    m = re.search(r"stack: check ok - (\d+) task\(s\) measured, worst (\d+)%", txt)
    if not m:
        bad.append("shell 的 `stack check` 没回 `stack: check ok`（栈用量读数缺失）")
    elif not (1 <= int(m.group(1)) <= 32 and int(m.group(2)) <= 100):
        bad.append("stack check 的读数不合理：%s" % m.group(0))

    return bad


def self_check():
    head = (
        "[Ark RTOS] board: qemu_loongarch32 (generic la32, 1 core)\n"
        "[Ark RTOS] arch=loongarch uart=0x1fe001e0 timer=25000000Hz rdtime=100000000Hz\n"
        "[boot] sem=19922944 blk=1 fs=1 vfs=1 shell=5 log=1 utest=1 tick_period_us=500\n"
        "[B] woke, round=1 tick=1\n"
        "[FS] blk ram0 found=1 init=1 size=524288 erase=4096\n"
        "[FS] PASS\n"
        "[FS] overwrite-without-erase rc=4294967295 rejected=1\n"
        "Ark RTOS kernel shell - type 'help' for commands.\n"
        "Ark Shell v1.0\n"
        "version   : 0.0.3\n"
        "tasks: 5 used / 32 max  (ids 1..5)\n"
        "stack: check ok - 5 task(s) measured, worst 47% (task 5)\n"
    )

    def rounds(n):
        a = "".join("[A] round=%d tick=%d d_tick=1000 ms=%d d_ms=500 ms_svc=%d svc_ok\n"
                    % (i, i * 1000, i * 500, i * 500) for i in range(1, n + 1))
        b = "".join("[B] woke, round=%d tick=%d\n" % (i, i * 1000)
                    for i in range(2, n + 2))
        return a + b

    good = head + rounds(4)
    cases = [
        ("clean", good, 0),
        ("no-board-line",
         good.replace("[Ark RTOS] board: qemu_loongarch32", "[Ark RTOS] board: x"), 1),
        ("tick-drift",
         good.replace("round=1 tick=1000 d_tick=1000", "round=1 tick=1000 d_tick=1300"), 1),
        ("ms-drift",
         good.replace("ms=1000 d_ms=500", "ms=1000 d_ms=700"), 1),
        ("svc-mismatch",
         good.replace("ms_svc=1000 svc_ok", "ms_svc=1000 SVC_MISMATCH"), 2),
        ("fs-fail",
         good.replace("[FS] PASS", "[FS] FAIL"), 2),
        ("no-nor-negative",
         good.replace("[FS] overwrite-without-erase rc=4294967295 rejected=1\n", ""), 1),
        ("no-stack-check",
         good.replace("stack: check ok - 5 task(s) measured, worst 47% (task 5)\n", ""), 1),
        ("few-rounds", head + rounds(2), 1),
        ("fatal", good + "[Ark RTOS] FATAL: something\n", 1),
    ]
    # 个别样例故意命中两条判据（文本级 + 逐行级），两道都要报——重复不吞。
    for name, txt, want in cases:
        got = judge(txt)
        check("self-check-%s" % name,
              len(got) == want,
              "样例 %-16s 判定正确（%d 条问题）" % (name, len(got)),
              "样例 %-16s 期望 %d 条问题，实际 %d 条：%r"
              % (name, want, len(got), got[:2]))


# ------------------------------------------------------------ C. 构建 + 运行

def pick(cands, explicit, what):
    if explicit:
        return explicit if os.path.exists(explicit) else None
    for c in cands:
        if os.path.isabs(c):
            if os.path.exists(c):
                return c
        else:
            for d in os.environ.get("PATH", "").split(os.pathsep):
                p = os.path.join(d, c + (".exe" if os.name == "nt" and not c.endswith(".exe") else ""))
                if os.path.exists(p):
                    return p
    return None


def build():
    r = subprocess.run(["make", "-f", MAKEFILE, "clean"], cwd=ROOT,
                       capture_output=True, text=True)
    if r.returncode != 0:
        return "clean 失败：%s" % ((r.stderr or r.stdout)[-300:])
    r = subprocess.run(["make", "-f", MAKEFILE, "-j8"], cwd=ROOT,
                       capture_output=True, text=True)
    if r.returncode != 0:
        return "构建失败：%s" % (((r.stderr or "") + (r.stdout or ""))[-500:])
    if not os.path.exists(ELF):
        return "构建成功但没有产物：%s" % ELF
    return ""


def run_qemu(qemu, log_path, seconds):
    """TCP 串口起 QEMU，按拍发命令，收 seconds 秒全文。

    逐字符发（0.1 s 一个）：这台机器的 ns16550a 没开 FIFO，送得快会丢字节，
    而丢字节在串口上看起来就像「命令没执行」——那不是被测对象的缺陷。
    `wait=on`：QEMU 连上之前不启动客户机。开机那几行读数（板级行、[FS] 段）
    都发生在头 500 ms 内，先起机再连就会漏掉它们，而漏掉在判据里长得和
    「没跑」一样。
    """
    f = open(log_path, "wb")
    p = subprocess.Popen(
        [qemu, "-M", "ls3a5k32", "-m", "128M", "-kernel", ELF,
         "-display", "none", "-monitor", "none",
         "-serial", "tcp:127.0.0.1:%d,server=on,wait=on" % PORT],
        cwd=BUILD_DIR, stdin=subprocess.DEVNULL, stdout=f, stderr=subprocess.STDOUT)
    buf = b""
    try:
        s = socket.create_connection(("127.0.0.1", PORT), timeout=10)
        s.settimeout(0.2)
        t0 = time.time()
        script = ["version", "info", "task", "stack check"]
        idx = 0
        next_at = 2.0
        while time.time() - t0 < seconds:
            now = time.time() - t0
            if idx < len(script) and now >= next_at:
                for ch in script[idx] + "\n":
                    s.sendall(ch.encode())
                    time.sleep(0.1)
                idx += 1
                next_at = now + 0.8
            try:
                d = s.recv(65536)
                if d:
                    buf += d
            except socket.timeout:
                pass
        s.close()
    finally:
        p.kill()
        p.wait()
        f.write(b"\n===== TAIL =====\n" + buf)
        f.close()
    return buf.decode("utf-8", "replace")


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default="")
    ap.add_argument("--source-only", action="store_true")
    a = ap.parse_args(argv)

    print("[A] 源码 pin")
    check_source()

    print("[B] 解析器自检")
    self_check()

    if a.source_only:
        print("\n%d passed, %d failed (--source-only：未跑 QEMU)" % (len(PASSES), len(FAILS)))
        return 0 if not FAILS else 1

    print("[C] 构建 + QEMU 取证")
    gcc = pick(GCC_CANDIDATES, "", "la32 gcc")
    check("toolchain-present", gcc is not None,
          "找到 LoongArch32 交叉编译器：%s" % gcc,
          "找不到 loongarch32-newlib-elf-gcc（缺工具链是 FAIL：没有编译面就"
          "没有运行面）")

    qemu = pick(QEMU_CANDIDATES, a.qemu, "qemu-system-loongarch32")
    check("qemu-present", qemu is not None,
          "找到 qemu-system-loongarch32：%s" % qemu,
          "找不到 qemu-system-loongarch32（本仓库不带二进制；构建方法见 "
          "docs/QEMU模拟器移植与验证.md §6.1）")

    if gcc and qemu:
        r = subprocess.run([qemu, "-M", "help"], capture_output=True, text=True)
        check("machine-ls3a5k32", "ls3a5k32" in (r.stdout or ""),
              "载体自证：-M help 列出 ls3a5k32（确认这是 la32r-QEMU 而不是上游 QEMU）",
              "这个 qemu 没有 ls3a5k32 机器（不是 la32r-QEMU？）")

        err = build()
        if err:
            check("build", False, "", err)
        else:
            check("build", True, "LA32 镜像编得过（%d B）" % os.path.getsize(ELF), "")
            log = os.path.join(ROOT, "build", "la32_mcu_gate.log")
            txt = run_qemu(qemu, log, 20.0)
            problems = judge(txt)
            check("qemu-run", not problems,
                  "ls3a5k32 实跑 20 s：节拍/切换/信号量/唤醒/存储栈/Shell 六组读数齐全",
                  "; ".join(problems[:4]))
            print("     日志 = %s（build*/ 在 .gitignore 里，不会入库）" % log)

    print("\n%d passed, %d failed" % (len(PASSES), len(FAILS)))
    if not FAILS:
        print("LA32-MCU-GATE OK")
    return 0 if not FAILS else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
