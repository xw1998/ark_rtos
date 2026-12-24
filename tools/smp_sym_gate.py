#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""对称调度（ARKRTOS_USE_SMP_SYMMETRIC，BKL 路）的门禁。

为什么需要这一道
----------------
这个开关默认 0，而且它动的全是"两个核同时在内核里"才会踩到的路径：内核
入口拿锁、换任务时放锁并记账、次核跑 SVC、亲和性把特权任务钉在 CPU0。
默认档一个编译器都不经过这些代码，于是"改了但没验"可以与全绿长期共存。
这道门禁把三件事钉住：

  1. 静态锚点：port 的两个入口/两个出口、调度切换的四处簿记、运行时
     "别的核正在跑"的 +2 编码、`sms_plan_prepare` 的任务号→下标换算、
     config 的五条 #error、features 的默认 0、夹具的 `[sym]` 读数。每一条
     都做"抠掉必须报红"的自检 —— 只写在注释里没有代码，就是假绿。
  2. 对象级：`arkrtos_smp_symmetric.c` 开档必须导出 BKL 与运行登记符号，
     关档必须一个符号都不导出（默认镜像零足迹）；`arkrtos_smp_sched.c`
     也只有开档才有 `arkrtos_smp_sched_sym_stat`。
  3. 真跑：QEMU `-smp 2` 编一份完整镜像，读 `[sym] cpu1 user_in=N`——
     N >= 1 才说明**非特权任务真的被换到次核上执行过**，这是本档唯一
     不可伪造的证据；同时要求 `[FS] PASS`、`[hello] bye`、以及日志里没有
     `KERNEL refill` / `FATAL`（这两条正是 2026-12-07 五轮根因修复之前的
     症状）。解析器自带"喂坏日志必须判红"的自检。

边界（写进已知限制）
--------------------
* QEMU 只证明"两核都进了内核、状态对得上"，不证明真机上的内存序与竞态；
* BKL 不是可伸缩 SMP：它把"两核同时在内核"退化成"任何时刻只有一个核
  在内核"，吞吐随核数下降是设计事实，不是缺陷；
* 特权（内核态）任务永远在 CPU0 —— 它们直接调内核 API，BKL 盖不到。

用法
----
    python tools/smp_sym_gate.py
    python tools/smp_sym_gate.py --la64 D:/LoongIDE/la64-tool/bin/loongarch64-newlib-elf-gcc.exe ^
                                 --qemu D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-loongarch64.exe

退出码 0 = 全过；1 = 有断言失败（缺工具链是 FAIL，不是跳过）。

超时判据（T111）
----------------
等待串口的超时不是按墙钟，而是按**客端 tick 预算**（`--ticks`，默认 60000，
约 3.2× 历史 PASS 完成 tick 13531–18790）：宿主 CPU 饱和时 QEMU 主循环 timer
投递被饿住、guest 时间被拉慢 11–30×（T110 归因），旧墙钟口径会在 guest 仍在
推进时把门禁切掉造成假红；tick 预算下只要 guest 还在推进就继续等。只有
`--stall-seconds`（默认 90）墙钟内一个 tick 都不进（真停住 / tick 源缺失）
才按墙钟结束。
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

LA64_GCC_FALLBACKS = [
    r"D:\LoongIDE\la64-tool\bin\loongarch64-newlib-elf-gcc.exe",
]

QEMU_FALLBACKS = [
    r"D:\env\tools\qemu\qemu9\mingw64\bin\qemu-system-loongarch64.exe",
    "qemu-system-loongarch64",
]

MAKEFILE = "example/qemu_loongarch64/Makefile"
BOARD_DIR = "board/qemu_loongarch64"
PORT_DIR = "kernelsrc/port/loongarch/la64"
BUILD_REL = "build/qemu_la64_sym"
ELF_NAME = "ark_qemu_la64.elf"

# 等待判据（T111）：QEMU 串口等完成的超时按**客端 tick 预算**算，不按墙钟。
# 60000 tick 约为历史 4 次 PASS 完成读数（13531–18790 tick）的 3.2×；慢 tick 下
# 60 tick/s 时等待墙钟可达 ~1000 s 是有意为之（guest 仍在推进就不切）。
TICK_BUDGET = 60000
# 零推进看门狗：这么久墙钟内一个 tick 都没进才判真停（fail-safe，不判耗时）。
STALL_SECONDS = 90

# 完整对称档：四个开关一起开。CPU_NUM=2 是 QEMU `-smp 2` 的上限。
SYM_DEFS = [
    "-DARKRTOS_USE_SMP=1",
    "-DARKRTOS_CPU_NUM=2",
    "-DARKRTOS_USE_SMP_SCHED=1",
    "-DARKRTOS_USE_SMP_SYMMETRIC=1",
]

# 第二个 profile：完整演示档（与手工 [symtk] 实验同一组 19 个开关）。
# 第一档只证"非特权任务能被换到次核"，这一档还要证 Linux ABI 的全部档位
# 在该配置下仍然全绿，并且跨核 exit_group 拿到了**正向读数**。
SYMTK_DEFS = [
    "-DARKRTOS_USE_LINUX_FORK=1",
    "-DARKRTOS_USE_PAGING_DEMAND=1",
    "-DARKRTOS_USE_LINUX_SCHED=1",
    "-DARKRTOS_USE_SCHED_DEADLINE=1",
    "-DARKRTOS_USE_LINUX_SIGIO=1",
    "-DARKRTOS_USE_PAGING_COW=1",
    "-DARKRTOS_USE_PAGING_SHM=1",
    "-DARKRTOS_USE_LINUX_FUTEX=1",
    "-DARKRTOS_USE_PAGING_FILEMAP=1",
    "-DARKRTOS_USE_PAGING_MPROTECT=1",
    "-DARKRTOS_USE_LINUX_SELECT=1",
    "-DARKRTOS_USE_LINUX_SOCKET=1",
    "-DARKRTOS_USE_LWIP=1",
    "-DARKRTOS_USE_LINUX_THREAD=1",
    "-DARKRTOS_USE_SMP=1",
    "-DARKRTOS_CPU_NUM=2",
    "-DARKRTOS_USE_SMP_SCHED=1",
    "-DARKRTOS_USE_SMP_SYMMETRIC=1",
    "-DARKRTOS_USE_LINUX_SMP_KILL=1",
]
SYMTK_BUILD_REL = "build/qemu_la64_symtk"

LA64_INCLUDES = [
    "kernelsrc/include",
    "config",
    BOARD_DIR,
    PORT_DIR,
    "example/qemu_loongarch64",
    "kernelsrc/components/mdk_trace",
    "kernelsrc/shell",
    "kernelsrc/shell/ark_shell",
    "kernelsrc/components/ark_vfs/include",
    "kernelsrc/components/ark_vfs/port",
    "kernelsrc/components/ark_vfs/src",
    "kernelsrc/fs",
    "kernelsrc/fs/littlefs",
    "kernelsrc/components/ark_softbus/include",
    "kernelsrc/components/ark_softbus/src",
    "kernelsrc/components/ark_softbus/port",
]

LA64_GCC = os.path.join(ROOT, "kernelsrc", "port", "loongarch", "la64",
                        "arkrtos_port.c")
SYM_C = os.path.join(ROOT, "kernelsrc", "src", "arkrtos_smp_symmetric.c")
SCHED_C = os.path.join(ROOT, "kernelsrc", "src", "arkrtos_smp_sched.c")
TASK_C = os.path.join(ROOT, "kernelsrc", "src", "arkrtos_task.c")
CONFIG_H = os.path.join(ROOT, "kernelsrc", "include", "arkrtos_config.h")
FEATURES_H = os.path.join(ROOT, "kernelsrc", "include", "arkrtos_features.h")
MAIN_C = os.path.join(ROOT, "example", "qemu_loongarch64", "main.c")
ELF_C = os.path.join(ROOT, "kernelsrc", "src", "arkrtos_elf.c")
SYM_H = os.path.join(ROOT, "kernelsrc", "include", "arkrtos_smp_symmetric.h")

# ---- 静态锚点 ----------------------------------------------------------
# port：两处入口拿锁、两处出口放锁、主核出口恢复任务时补回入口层、
# 就地切换路径独立记账、次核 SYS 进同一份 SVC_Server。
PORT_MARKERS = [
    ("arkrtos_smp_bkl_enter();\n    sym_bkl_here = 1u;",
     "就地切换路径：入口拿锁并记住本路径那一层"),
    ("arkrtos_smp_sym_switch_in_task(arkrtos_current_task_id);",
     "就地切换出口：只恢复任务自己的深度（不补入口层）"),
    ("arkrtos_smp_bkl_enter();\n#endif\n\n    if(ecode == LA_ESTAT_ECODE_INT)",
     "次核 trap 入口拿锁"),
    ("arkrtos_smp_sym_switch_in(arkrtos_current_task_id);",
     "主核 trap 出口：恢复任务并补回入口层"),
    ("SVC_Server((void *)frame);",
     "SYS 分支进同一份 SVC_Server（主核 / 次核各一处）", 2),
    ("s_resched_trap_cpu[cpu] = 0u;",
     "次核重调度 trap：标志读后清零"),
    ("la_smp_trap_out:",
     "次核统一出口标签（所有路径都汇到这里放锁）"),
]

# 出口放锁必须恰好两处（主核 la_trap_c / 次核 la_smp_trap_c），少一处漏锁、
# 多一处提前放锁都会让"内核互斥"不成立。两处的空行排版不同，分别锚。
PORT_LEAVE_MAIN = "    arkrtos_smp_bkl_leave();\n#endif\n\n    s_in_trap--;"
# 次核出口自 2026-12-07 起拆成两段：la_smp_trap_c 的 la_smp_trap_out 放锁
# （此时 sp 还在本核静态 trap 栈上），s_in_trap-- 挪到汇编在 prepare 之后
# 调用的 arkrtos_port_smp_trap_leave()——prepare 的 C 帧也开在同一块静态栈
# 上，s_in_trap 提前归零会让 exit_critical 重开 IE、switch_task 走就地切换，
# 把 prepare 的 C 帧整块作废（实测 ertn 跳 1）。两条锚点各断一半。
PORT_LEAVE_SEC = "    arkrtos_smp_bkl_leave();\n#endif\n    /* **这里不减 s_in_trap。**"
PORT_LEAVE_SEC_LEAVE = ("void arkrtos_port_smp_trap_leave(void)\n{\n    s_in_trap--;",
                        "次核 trap 真正离开时归还 s_in_trap（prepare 之后、换 sp 之前）")

# 调度层：换任务时必须"放锁 + 把深度记到旧任务 + 打开启动门闩"。
TASK_MARKERS = [
    ("arkrtos_smp_sym_switch_out(old_id);",
     "换下任务：放锁并把深度记到旧任务", 2),
    ("arkrtos_smp_sym_go();",
     "首次激活任务后打开次核调度门闩", 2),
    ("arkrtos_smp_sym_busy_elsewhere((int32)i) == 0",
     "就绪选择跳过别的核正在跑的任务", 1),
    ("arkrtos_smp_sym_cpu_allowed((int32)i, cpu) != 0",
     "就绪选择按亲和性/特权边界过滤", 1),
]

SCHED_MARKERS = [
    ("sms_plan_prepare(cpu, (next > 0) ? (next - 1) : -1)",
     "任务号 → 下标换算（换帧窗口按正确的任务装）", 1),
    ("arkrtos_task_table[next].paging_bound == 0u",
     "消费侧守门：已进就绪集但还没绑空间的任务拒绝切", 1),
    ("s_user_in[cpu]++;",
     "读数：换上来的是非特权任务时自增（正常切换 + 故障续上两条路径）", 2),
    ("int32 arkrtos_smp_sched_sym_stat(uint32 cpu, uint32 *out)",
     "次核读数的公开接口（QEMU 夹具断的就是它）", 1),
    ("arkrtos_smp_sym_take_migrate(cpu) != 0",
     "亲和性自迁移：节拍里读后清零的标记", 1),
    ("arkrtos_smp_sym_set_running(cpu, -1);",
     "次核上线时登记「本核还没跑任何任务」", 1),
]

# 对称模块自己的口径：运行登记「任务号 + 1」的两处比对必须都是 +2
# （busy_elsewhere 与亲和性自迁移），深度表按任务号 1..MAX_NUM 开。
SYM_MARKERS = [
    ("((uint32)task_idx + 2u)",
     "运行登记是「任务号 + 1」，两处比对都按 下标 + 2", 2),
    ("static volatile uint32 s_depth_task[ARKRTOS_TASK_MAX_NUM + 1u];",
     "深度表按任务号 0..MAX_NUM 开（任务号与下标差 1）", 1),
    ("arkrtos_smp_sym_priv_pinned(task_idx) != 0) && ((mask & ~1u) != 0u)",
     "亲和性：特权任务带上任何次核位都拒绝", 1),
]

# 装载段：ELF 任务是在**任务上下文**里装配的（不在异常里），
# ARKRTOS_ENTER_CRITICAL() 只关本核中断。对称档下必须再加一把跨核内核锁，
# 否则另一颗核的 tick 能在这个「已进就绪集、还没绑空间」的窗口里把任务选走
# （2026-12-07 实测约 1/4 命中，帧读出全零 → ertn 跳 0 → INE 停机）。
ELF_MARKERS = [
    ("ARKRTOS_SMP_KERNEL_LOCK();\n    id = arkrtos_task_register(",
     "装载段：注册前拿跨核内核锁"),
    ("ARKRTOS_SMP_KERNEL_UNLOCK();\n    ARKRTOS_EXIT_CRITICAL(crit);\n\n    return id;",
     "装载段：成功路径先放锁再开中断"),
    ("ARKRTOS_SMP_KERNEL_UNLOCK();\n        ARKRTOS_EXIT_CRITICAL(crit);",
     "装载段：失败路径也不把锁带走"),
]

SCHED_MARKERS_END = None

FIXTURE_MARKERS = [
    "[sym] cpu1 user_in=%lu sw=%lu cur=%lu tick=%lu",
    "arkrtos_smp_sched_sym_stat(1u, ss)",
]

CONFIG_ERRORS = [
    "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_SMP=1",
    "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_SMP_SCHED=1",
    "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_SPINLOCK=1",
    "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_CPU_NUM >= 2",
    "ARKRTOS_USE_SMP_SYMMETRIC requires ARKRTOS_USE_PRIV=1",
]

FEATURE_DEFAULT = "#define ARKRTOS_USE_SMP_SYMMETRIC       0"

SYM_WANT = [
    "arkrtos_smp_bkl_enter",
    "arkrtos_smp_bkl_leave",
    "arkrtos_smp_bkl_release_all",
    "arkrtos_smp_bkl_restore",
    "arkrtos_smp_sym_set_running",
    "arkrtos_smp_sym_stat",
    "arkrtos_smp_sym_set_affinity",
    "arkrtos_smp_sym_priv_pinned",
    "arkrtos_smp_sym_go",
]

SCHED_WANT = ["arkrtos_smp_sched_sym_stat"]


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8", errors="replace") as f:
        return f.read().replace("\r\n", "\n")


def find_la64(explicit):
    if explicit:
        return explicit if os.path.exists(explicit) else None
    for cand in LA64_GCC_FALLBACKS:
        if os.path.exists(cand):
            return cand
    import shutil
    return shutil.which("loongarch64-newlib-elf-gcc")


def find_qemu(explicit):
    if explicit:
        return explicit if os.path.exists(explicit) else None
    import shutil
    for cand in QEMU_FALLBACKS:
        if os.sep in cand or "/" in cand:
            if os.path.exists(cand):
                return cand
        else:
            hit = shutil.which(cand)
            if hit:
                return hit
    return None


# ---------------------------------------------------------------- 静态

def _check_marker(text, path, marker, label, count, bad):
    n = text.count(marker)
    if n == 0:
        print("SMP-SYM-GATE FAIL: %s 缺少锚点（%s）" % (path, label))
        bad.append(1)
        return
    if n != count:
        print("SMP-SYM-GATE FAIL: %s 的锚点出现 %d 次，期望 %d 次（%s）"
              % (path, n, count, label))
        bad.append(1)
        return
    # 自检：把锚点替换掉之后判据必须消失。这里防的是"锚点写成了太泛的
    # 片段，删掉真代码它还命中"。
    if marker in text.replace(marker, "/* removed */"):
        print("SMP-SYM-GATE FAIL: %s 的锚点自检失败（%s）" % (path, label))
        bad.append(1)
        return
    print("ok: %s  %s" % (os.path.basename(path), label))


def pin_static():
    bad = []
    port = read("kernelsrc/port/loongarch/la64/arkrtos_port.c")
    for item in PORT_MARKERS:
        marker, label = item[0], item[1]
        cnt = item[2] if len(item) > 2 else 1
        _check_marker(port, "arkrtos_port.c", marker, label, cnt, bad)
    _check_marker(port, "arkrtos_port.c", PORT_LEAVE_MAIN,
                  "主核 trap 出口放锁一次", 1, bad)
    _check_marker(port, "arkrtos_port.c", PORT_LEAVE_SEC,
                  "次核 trap 出口放锁一次", 1, bad)
    _check_marker(port, "arkrtos_port.c", PORT_LEAVE_SEC_LEAVE[0],
                  PORT_LEAVE_SEC_LEAVE[1], 1, bad)

    elf = read("kernelsrc/src/arkrtos_elf.c")
    for marker, label, cnt in [(m[0], m[1], 1) for m in ELF_MARKERS]:
        _check_marker(elf, "arkrtos_elf.c", marker, label, cnt, bad)

    symh = read("kernelsrc/include/arkrtos_smp_symmetric.h")
    if "#define ARKRTOS_SMP_KERNEL_LOCK()      (void)arkrtos_smp_bkl_enter()" not in symh:
        print("SMP-SYM-GATE FAIL: arkrtos_smp_symmetric.h 缺少 ARKRTOS_SMP_KERNEL_LOCK 定义")
        bad.append(1)
    else:
        print("ok: arkrtos_smp_symmetric.h  跨核内核锁宏（开档= BKL，关档=空气）")

    task = read("kernelsrc/src/arkrtos_task.c")
    for marker, label, cnt in TASK_MARKERS:
        _check_marker(task, "arkrtos_task.c", marker, label, cnt, bad)

    sched = read("kernelsrc/src/arkrtos_smp_sched.c")
    for marker, label, cnt in SCHED_MARKERS:
        _check_marker(sched, "arkrtos_smp_sched.c", marker, label, cnt, bad)

    sym = read("kernelsrc/src/arkrtos_smp_symmetric.c")
    for marker, label, cnt in SYM_MARKERS:
        _check_marker(sym, "arkrtos_smp_symmetric.c", marker, label, cnt, bad)

    cfg = read("kernelsrc/include/arkrtos_config.h")
    for msg in CONFIG_ERRORS:
        if msg not in cfg:
            print("SMP-SYM-GATE FAIL: arkrtos_config.h 缺少前置检查：%r" % msg)
            bad.append(1)
        else:
            print("ok: arkrtos_config.h 前置检查在（%s...）" % msg[:46])

    feats = read("kernelsrc/include/arkrtos_features.h")
    if FEATURE_DEFAULT not in feats:
        print("SMP-SYM-GATE FAIL: arkrtos_features.h 的默认值不是 0")
        bad.append(1)
    else:
        # 自检：默认值改成 1 后判据必须消失（否则这条检查在到处都能命中）
        if FEATURE_DEFAULT in feats.replace(FEATURE_DEFAULT,
                                            "#define ARKRTOS_USE_SMP_SYMMETRIC 1"):
            print("SMP-SYM-GATE FAIL: 默认值检查自检失败")
            bad.append(1)
        else:
            print("ok: arkrtos_features.h 默认关（关档零足迹）")

    main_c = read("example/qemu_loongarch64/main.c")
    for m in FIXTURE_MARKERS:
        if m not in main_c:
            print("SMP-SYM-GATE FAIL: QEMU 夹具缺少读数（%r）" % m[:44])
            bad.append(1)
        else:
            print("ok: QEMU 夹具打印并可断言「用户任务在次核跑过」")

    return not bad


# ---------------------------------------------------------------- 对象级

def _sign_key_header(td):
    path = os.path.join(td, "arkrtos_sign_key_local.h")
    with open(path, "w", encoding="utf-8") as f:
        f.write("#ifndef ARKRTOS_SIGN_KEY_LOCAL_H\n"
                "#define ARKRTOS_SIGN_KEY_LOCAL_H\n"
                "#define ARKRTOS_IMAGE_SIGN_KEY { "
                + ", ".join("0x%02X" % i for i in range(32))
                + " }\n#endif\n")
    return path


def _compile(cc, td, src, defs, tag):
    obj = os.path.join(td, "%s_%s.o" % (os.path.basename(src)[:-2], tag))
    cmd = [cc,
           "-march=loongarch64", "-mabi=lp64d", "-std=c99", "-c",
           "-include", "arkrtos_board_config.h",
           "-DARKRTOS_SIGN_KEY_LOCAL=1",
           '-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"']
    cmd += defs
    cmd += ["-I" + os.path.join(ROOT, p) for p in LA64_INCLUDES]
    cmd += ["-I" + td, "-o", obj, src]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, encoding="utf-8",
                       errors="replace")
    if r.returncode != 0:
        print("SMP-SYM-GATE FAIL: %s 编不过（%s）\n%s"
              % (os.path.basename(src), tag,
                 ((r.stdout or "") + (r.stderr or "")).strip()[-900:]))
        return None
    return obj


def _symbols(cc, obj):
    nm = os.path.join(os.path.dirname(cc), "loongarch64-newlib-elf-nm.exe")
    if not os.path.exists(nm):
        nm = os.path.join(os.path.dirname(cc), "nm.exe")
    r = subprocess.run([nm, obj], capture_output=True, encoding="utf-8",
                       errors="replace")
    return (r.stdout or "") + (r.stderr or "")


def pin_object(cc):
    import tempfile

    td = tempfile.mkdtemp(prefix="arkrtos-smp-sym-")
    _sign_key_header(td)
    bad = []

    on = _compile(cc, td, SYM_C,
                  ["-DARKRTOS_USE_SMP_SYMMETRIC=1", "-DARKRTOS_USE_SMP=1",
                   "-DARKRTOS_CPU_NUM=2", "-DARKRTOS_USE_SMP_SCHED=1",
                   "-DARKRTOS_USE_SPINLOCK=1", "-DARKRTOS_USE_PRIV=1"], "on")
    off = _compile(cc, td, SYM_C, [], "off")
    if on is None or off is None:
        return False

    on_syms = _symbols(cc, on)
    off_syms = _symbols(cc, off)
    missing = [s for s in SYM_WANT if s not in on_syms]
    leaked = [s for s in SYM_WANT if s in off_syms]
    if missing:
        print("SMP-SYM-GATE FAIL: 开档缺符号：%s" % ", ".join(missing))
        bad.append(1)
    else:
        print("ok: 开档导出 BKL/运行登记/亲和性/门闩（%d 个符号）"
              % len(SYM_WANT))
    if leaked:
        print("SMP-SYM-GATE FAIL: 关档仍导出符号（默认镜像零足迹被破坏）：%s"
              % ", ".join(leaked))
        bad.append(1)
    else:
        print("ok: 关档一个符号都不导出（默认镜像逐位不变）")

    s_on = _compile(cc, td, SCHED_C,
                    ["-DARKRTOS_USE_SMP=1", "-DARKRTOS_CPU_NUM=2",
                     "-DARKRTOS_USE_SMP_SCHED=1",
                     "-DARKRTOS_USE_SMP_SYMMETRIC=1",
                     "-DARKRTOS_USE_SPINLOCK=1", "-DARKRTOS_USE_PRIV=1"], "on")
    s_off = _compile(cc, td, SCHED_C,
                     ["-DARKRTOS_USE_SMP=0", "-DARKRTOS_USE_SMP_SCHED=0"],
                     "off")
    if s_on is None or s_off is None:
        return False
    a = _symbols(cc, s_on)
    b = _symbols(cc, s_off)
    if "arkrtos_smp_sched_sym_stat" not in a:
        print("SMP-SYM-GATE FAIL: 对称档调度对象没有 sym_stat")
        bad.append(1)
    elif "arkrtos_smp_sched_sym_stat" in b:
        print("SMP-SYM-GATE FAIL: 关档调度对象仍有 sym_stat（应整段不编）")
        bad.append(1)
    else:
        print("ok: 调度层读数只在对称档编入")

    return not bad


# ---------------------------------------------------------------- QEMU

def build_image(build_rel=BUILD_REL, defs=None):
    if defs is None:
        defs = SYM_DEFS
    log = os.path.join(ROOT, build_rel, "build.log")
    os.makedirs(os.path.join(ROOT, build_rel), exist_ok=True)
    cmd = ["make", "-f", MAKEFILE, "BUILD=" + build_rel,
           "EXTRA_CFLAGS=" + " ".join(defs), "-j8"]
    with open(log, "wb") as f:
        r = subprocess.run(cmd, cwd=ROOT, stdout=f,
                           stderr=subprocess.STDOUT)
    if r.returncode != 0:
        with open(log, encoding="utf-8", errors="replace") as f:
            return False, f.read()[-1200:]
    return True, ""


def run_qemu(qemu, ticks=TICK_BUDGET, build_rel=BUILD_REL,
             stop_token=b"[sym] cpu1 user_in=", stop_all=None,
             stall_seconds=STALL_SECONDS):
    """用管道收串口（file 后端被 kill 时会丢最后一块，实测过）。

    stop_all 给一组 token 时，**全部到齐**才停（2026-12-07 修）：完整档里
    `[xc] cross-core exit_group ...` 这两行出现在 fork 演示的锁定段之后、
    但 `[fork] PASS` 还要再跑几十行才打出来——早先按单个 [xc] token 停机会
    在「0.5 s 尾巴」里把 PASS 行切掉，表现为偶发的「缺少 [fork] PASS」
    假红（串口里没有任何 FAIL）。

    超时判据（T111）：等的是客端 tick 预算（wait_serial），不是墙钟——宿主
    被压慢时 guest 仍在推进就不再被切；只有零推进看门狗按墙钟。
    """
    cwd = os.path.join(ROOT, build_rel)
    cmd = [qemu, "-machine", "virt", "-m", "128M", "-smp", "2",
           "-nographic", "-display", "none", "-monitor", "none",
           "-kernel", ELF_NAME]
    p = subprocess.Popen(cmd, cwd=cwd, stdin=subprocess.DEVNULL,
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

    # 注意：不能用 "[hello] bye" 当结束条件 —— 那是 hello 用户任务在开机早期
    # 就打出来的（实测出现在 tick 数百），此时点数的 [sym] 读数还要再等十几秒。
    # 早期版本按它退出，导致串口里根本没有 [sym] 行、门禁误判红。
    need = [stop_token] if stop_all is None else list(stop_all)
    done, tick_delta, reason = wait_serial(
        lambda: b"".join(chunks), need, ticks, stall_seconds)
    if not done:
        print("... qemu wait ended by %s at tick +%d (tick budget %d)"
              % (reason, tick_delta, ticks))
    time.sleep(0.5)
    p.kill()
    p.wait()
    th.join(timeout=5)
    return b"".join(chunks).decode("utf-8", "replace")


SYM_RE = re.compile(r"^\[sym\] cpu1 user_in=(\d+) sw=(\d+) cur=(\d+) "
                    r"tick=(\d+)$")


# ---- 等待判据（T111）：客端 tick 预算 + 零推进看门狗 --------------------
# 客端 tick 的第二个来源：主循环任务每 1000 tick 打一行 [A]。
TICK_A_RE = re.compile(r"^\[A\] round=\d+ tick=(\d+)\b", re.M)


def serial_tick(text):
    """取串口里最大的客端 tick 读数（bytes / str 都认），没有则 0。

    来源两条取 max：`[A] round=<n> tick=<t>`（每 1000 tick 一行）与
    `[sym] cpu1 user_in=... tick=<t>`（次核读数 6 行）。
    """
    if isinstance(text, (bytes, bytearray)):
        text = text.decode("utf-8", "replace")
    best = 0
    for m in TICK_A_RE.finditer(text):
        v = int(m.group(1))
        if v > best:
            best = v
    for ln in text.splitlines():
        m = SYM_RE.match(ln.strip())
        if m:
            v = int(m.group(4))
            if v > best:
                best = v
    return best


def wait_serial(blob_of, need, ticks=TICK_BUDGET,
                stall_seconds=STALL_SECONDS, clock=time.time,
                sleep=time.sleep, tick_of=None):
    """等串口收齐 need，超时判据是客端 tick 预算。返回 (done, tick_delta, reason)。

    reason ∈ {"ok", "ticks", "stall"}：
      * "ok"    —— 全部 token 到齐；
      * "ticks" —— 客端 tick 相对起始读数的推进 >= ticks（仍在推进但没等到）；
      * "stall" —— stall_seconds 墙钟内一个 tick 都没进（真停住 / tick 源缺失）。
    tick 源粒度 1000 tick（[A] 行）；起始读数记作基线 0。
    """
    if tick_of is None:
        tick_of = serial_tick
    tick0 = tick_of(blob_of())
    last_tick = tick0
    last_move = clock()
    while True:
        blob = blob_of()
        tk = tick_of(blob)
        if tk > last_tick:
            last_tick = tk
            last_move = clock()
        if all(t in blob for t in need):
            return True, last_tick - tick0, "ok"
        if last_tick - tick0 >= ticks:
            return False, last_tick - tick0, "ticks"
        if clock() - last_move >= stall_seconds:
            return False, last_tick - tick0, "stall"
        sleep(0.05)


def judge(text):
    """返回问题列表；空列表 = 通过。判据全部按行锚点，不猜子串顺序。"""
    problems = []
    syms = []
    for ln in text.splitlines():
        m = SYM_RE.match(ln.strip())
        if m:
            syms.append(tuple(int(g) for g in m.groups()))

    if not syms:
        problems.append("没有 [sym] cpu1 读数（夹具没跑到点数任务）")
    else:
        best = max(syms)
        if best[0] < 1:
            problems.append("次核从未切进非特权任务（user_in=%d）" % best[0])
        if best[1] < 1:
            problems.append("次核没有发生过换帧（sw=%d）" % best[1])
        if best[3] < 1:
            problems.append("次核节拍没推进（tick=%d）" % best[3])

    if "[FS] PASS" not in text:
        problems.append("缺少 [FS] PASS（文件系统链路没走完）")
    if "[hello] bye" not in text:
        problems.append("缺少 [hello] bye（用户任务没在次核上跑完 SVC 出口）")
    if "KERNEL refill" in text:
        problems.append("出现 KERNEL refill（帧/窗口恢复错误）")
    if "FATAL" in text:
        problems.append("出现 FATAL")
    return problems


SYMTK_LXKILL_RE = re.compile(r"^\[lxkill\] group exit victims=(\d+) "
                             r"waited=(\d+) skipped=(\d+)$")

# 跨核 exit_group 的回收产物（check() 打出的 `[fork] [xc] ... reaped -> <pid> ok`）
# 里那个号是**子任务号**，由本次启动到该夹具为止注册过多少个内核任务决定
# （T105 加了两个 LSX 演示任务后 16 变 18，T107 板级默认开 LASX 后多两个
# LASX 演示任务又变 20）。夹具自己已经 check(got == want == 子 pid)，门禁
# 只判「有一行、号为正、结果为 ok」，不得把运行时号写死成 16——否则夹具
# 全绿也会被门禁判缺读数。
SYMTK_XC_REAPED_RE = re.compile(
    r"^\[fork\] \[xc\] cross-core exit_group reaped -> (\d+) ok$")

# 完整档必须在串口里出现的行：判据（judge_symtk）与停机条件（run_qemu 的
# stop_all）共用同一份清单——两处各写一份，就会出现「停机等 A、判据要 B」
# 的错位假红（2026-12-07 实际踩过）。
SYMTK_REQUIRED = [
    ("[fork] PASS", "[fork] PASS"),
    ("[dup] PASS", "[dup] PASS"),
    ("[rseq] PASS", "[rseq] PASS"),
    ("[sig] PASS", "[sig] PASS"),
    ("[xc] thread really ran on cpu1 -> 1 ok",
     "[xc] 线程真的在次核上跑过"),
    ("[xc] cross-core exit_group code 8 -> 8 ok",
     "[xc] 跨核 exit_group 退出码"),
]
# 停机词：回收行用前缀（号不固定），其余与判据共用。
SYMTK_STOP = ([t for t, _ in SYMTK_REQUIRED]
              + ["[xc] cross-core exit_group reaped -> ",
                 "[lxkill] group exit victims="])

def judge_symtk(text):
    """第二个 profile：完整演示档的判据。空列表 = 通过。"""
    problems = []
    for token, label in SYMTK_REQUIRED:
        if token not in text:
            problems.append("缺少 %s" % label)

    reaped = [int(m.group(1))
              for m in (SYMTK_XC_REAPED_RE.match(ln.strip())
                        for ln in text.splitlines()) if m]
    if not reaped:
        problems.append("缺少 [xc] 跨核 exit_group 回收读数（"
                        "reaped -> <pid> ok）")
    elif max(reaped) < 1:
        problems.append("[xc] 跨核 exit_group 回收号不是正数（%d）"
                        % max(reaped))

    if "FAIL" in text:
        problems.append("串口出现 FAIL")
    if "FATAL" in text:
        problems.append("出现 FATAL")
    if "KERNEL refill" in text:
        problems.append("出现 KERNEL refill（帧/窗口恢复错误）")

    syms = [tuple(int(g) for g in SYM_RE.match(ln.strip()).groups())
            for ln in text.splitlines() if SYM_RE.match(ln.strip())]
    if not syms:
        problems.append("没有 [sym] cpu1 读数")
    elif max(syms)[0] < 1:
        problems.append("次核从未切进非特权任务（user_in=%d）" % max(syms)[0])

    kills = [tuple(int(g) for g in SYMTK_LXKILL_RE.match(ln.strip()).groups())
             for ln in text.splitlines() if SYMTK_LXKILL_RE.match(ln.strip())]
    if not kills:
        problems.append("没有 [lxkill] group exit 读数（跨核强杀没走到）")
    else:
        # 一次运行里可能有多条：既有线程档的 exit_group（受害者本来就在
        # CPU0，waited 可以是 0）与新夹具的跨核 exit_group（waited 必须 >=1）。
        # 判据是「至少有一条同时满足 victims>=1 / waited>=1 / skipped==0」，
        # 不能只挑一条看——否则两条顺序一变，结论就跟着变。
        good = [k for k in kills if (k[0] >= 1) and (k[1] >= 1) and (k[2] == 0)]
        if not good:
            v, w, sk = max(kills, key=lambda t: (t[1], t[0]))
            problems.append("[lxkill] 没有一条满足 victims>=1/waited>=1/"
                            "skipped==0（最好的一条 victims=%d waited=%d "
                            "skipped=%d）" % (v, w, sk))
    return problems

def judge_self_check():
    good = ("[FS] PASS\n"
            "[sym] cpu1 user_in=6 sw=12 cur=4294967295 tick=1185\n"
            "[hello] bye, exit code = argc\n")
    bad = []
    if judge(good):
        bad.append("正样本被判红：%s" % judge(good))
    cases = [
        ("user_in 归零", good.replace("user_in=6", "user_in=0")),
        ("缺 [FS] PASS", good.replace("[FS] PASS", "[FS] FAIL")),
        ("缺 [hello] bye", good.replace("[hello] bye, exit code = argc", "")),
        ("出现 KERNEL refill", good + "KERNEL refill (plv0) badv=0x0 -> fatal\n"),
        ("出现 FATAL", good + "FATAL\n"),
        ("没有 [sym] 行", "[FS] PASS\n[hello] bye\n"),
    ]
    for label, txt in cases:
        if not judge(txt):
            bad.append("坏样本没被判红：%s" % label)
    tk_good = ("[fork] PASS\n[dup] PASS\n[rseq] PASS\n[sig] PASS\n"
               "[sym] cpu1 user_in=9 sw=18 cur=4294967295 tick=6308\n"
               "[xc] thread really ran on cpu1 -> 1 ok\n"
               "[fork] [xc] cross-core exit_group reaped -> 16 ok\n"
               "[fork] [xc] cross-core exit_group code 8 -> 8 ok\n"
               "[lxkill] group exit victims=1 waited=1 skipped=0\n")
    if judge_symtk(tk_good):
        bad.append("symtk 正样本被判红：%s" % judge_symtk(tk_good))
    tk_cases = [
        ("waited 归零", tk_good.replace("waited=1", "waited=0")),
        ("skipped 非零", tk_good.replace("skipped=0", "skipped=1")),
        ("缺 [xc] 次核读数",
         tk_good.replace("[xc] thread really ran on cpu1 -> 1 ok\n", "")),
        ("缺 [xc] 回收读数",
         tk_good.replace("[fork] [xc] cross-core exit_group reaped -> 16 ok\n", "")),
        ("回收号非正数",
         tk_good.replace("reaped -> 16 ok", "reaped -> 0 ok")),
        ("缺 [lxkill]", tk_good.replace(
            "[lxkill] group exit victims=1 waited=1 skipped=0\n", "")),
        ("出现 FAIL", tk_good + "[fork] x -> 1 FAIL (want 0)\n"),
        ("user_in 归零", tk_good.replace("user_in=9", "user_in=0")),
    ]
    for label, txt in tk_cases:
        if not judge_symtk(txt):
            bad.append("symtk 坏样本没被判红：%s" % label)
    # 两条 [lxkill]：前一条是既有线程档（waited=0），后一条是跨核（waited=1）。
    # 判据必须认后一条，不能被前一条的 0 带偏，也不能被「取最大值」蒙对。
    tk_two = tk_good.replace(
        "[lxkill] group exit victims=1 waited=1 skipped=0\n",
        "[lxkill] group exit victims=1 waited=0 skipped=0\n"
        "[lxkill] group exit victims=1 waited=1 skipped=0\n")
    if judge_symtk(tk_two):
        bad.append("symtk 两条 [lxkill]（其一 waited=0）被判红：%s" %
                   judge_symtk(tk_two))
    if bad:
        print("SMP-SYM-GATE FAIL: 解析器自检失败：%s" % "; ".join(bad))
        return False
    print("ok: 解析器自检（6+6 个坏样本全部判红，两个正样本判绿）")
    return True

def wait_self_check():
    """等待判据自检（T111）：4 组——慢 tick 预算内完成 / tick 预算耗尽 /
    零推进看门狗 / serial_tick 解析。纯宿主，不起 QEMU。"""
    bad = []

    # ① 慢 tick：每步墙钟 +1 s、tick = 2*t；token 在 tick >= 400 出现。
    st = [0.0]

    def clk1():
        return st[0]

    def slp1(_dt):
        st[0] += 1.0

    done, delta, reason = wait_serial(
        lambda: (b"tok" if 2 * int(st[0]) >= 400 else b""),
        [b"tok"], 100000, 90, clk1, slp1,
        tick_of=lambda _b: 2 * int(st[0]))
    if (done, delta, reason) != (True, 400, "ok") or st[0] < 200.0:
        bad.append("慢 tick 样本：%r wall=%.0fs"
                   % ((done, delta, reason), st[0]))

    # ② tick 预算耗尽：每秒 +1000 tick，budget 5000 / stall 600 -> ticks。
    st2 = [0.0]

    def clk2():
        return st2[0]

    def slp2(_dt):
        st2[0] += 1.0

    done, delta, reason = wait_serial(
        lambda: b"", [b"tok"], 5000, 600, clk2, slp2,
        tick_of=lambda _b: int(1000 * st2[0]))
    if (done, delta, reason) != (False, 5000, "ticks") or st2[0] != 5.0:
        bad.append("tick 预算样本：%r wall=%.0fs"
                   % ((done, delta, reason), st2[0]))

    # ③ 零推进看门狗：串口固定不涨，stall 30 -> stall。
    st3 = [0.0]
    fixed = b"[A] round=0 tick=77 d_tick=1000 ms=0 svc_ok\n"

    def clk3():
        return st3[0]

    def slp3(_dt):
        st3[0] += 1.0

    done, delta, reason = wait_serial(
        lambda: fixed, [b"tok"], 100000, 30, clk3, slp3)
    if (done, delta, reason) != (False, 0, "stall"):
        bad.append("零推进样本：%r" % ((done, delta, reason),))

    # ④ serial_tick 解析。
    a = "[A] round=15 tick=15009 d_tick=1000 ms=7000 svc_ok\n"
    b = b"[sym] cpu1 user_in=6 sw=12 cur=4294967295 tick=16375\n"
    both = ("[A] round=4 tick=4321 d_tick=1000 ms=2000 svc_ok\n"
            "[sym] cpu1 user_in=1 sw=2 cur=4294967295 tick=100\n")
    for label, txt, want in (("[A] 行", a, 15009),
                             ("bytes [sym] 行", b, 16375),
                             ("两行取最大", both, 4321),
                             ("无 tick", "hello\n", 0)):
        got = serial_tick(txt)
        if got != want:
            bad.append("serial_tick %s: got %d want %d"
                       % (label, got, want))

    if bad:
        print("SMP-SYM-GATE FAIL: 等待判据自检失败：%s" % "; ".join(bad))
        return False
    print("ok: 等待判据自检（慢 tick 预算内完成 / tick 预算耗尽 / "
          "零推进看门狗 / tick 解析 4 组）")
    return True


def main():
    ap = argparse.ArgumentParser(description="Symmetrical SMP (BKL) gate")
    ap.add_argument("--la64", default=None)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--ticks", type=int, default=TICK_BUDGET)
    ap.add_argument("--stall-seconds", type=int, default=STALL_SECONDS)
    args = ap.parse_args()

    la = find_la64(args.la64)
    if not la:
        print("SMP-SYM-GATE FAIL: 找不到 LoongArch64 gcc（跳过＝假绿）")
        return 1
    qemu = find_qemu(args.qemu)
    if not qemu:
        print("SMP-SYM-GATE FAIL: 找不到 qemu-system-loongarch64（跳过＝假绿）")
        return 1
    print("la64: %s" % la)
    print("qemu: %s" % qemu)

    if not judge_self_check():
        return 1
    if not wait_self_check():
        return 1
    if not pin_static():
        return 1
    if not pin_object(la):
        return 1

    print("... building %s (SMP=1 CPU_NUM=2 SMP_SCHED=1 SMP_SYMMETRIC=1)"
          % BUILD_REL)
    okb, detail = build_image()
    if not okb:
        print("SMP-SYM-GATE FAIL: 镜像编不过\n%s" % detail)
        return 1

    print("... running qemu -smp 2 (<= %d ticks guest, stall %ds wall)"
          % (args.ticks, args.stall_seconds))
    text = run_qemu(qemu, args.ticks, stall_seconds=args.stall_seconds)
    problems = judge(text)
    if problems:
        print("SMP-SYM-GATE FAIL: 串口读数不达标：%s" % "; ".join(problems))
        print("---- tail ----")
        print(text[-1500:])
        return 1

    best = max(tuple(int(g) for g in SYM_RE.match(ln.strip()).groups())
               for ln in text.splitlines() if SYM_RE.match(ln.strip()))
    print("ok: [sym] cpu1 user_in=%d sw=%d cur=%d tick=%d"
          % best)
    print("ok: profile1 end tick=%d" % serial_tick(text))

    # ---- profile 2：完整演示档（19 开关）+ 跨核 exit_group 正向读数 ----
    print("... building %s (19-switch symmetric profile)" % SYMTK_BUILD_REL)
    okb, detail = build_image(SYMTK_BUILD_REL, SYMTK_DEFS)
    if not okb:
        print("SMP-SYM-GATE FAIL: 完整档镜像编不过\n%s" % detail)
        return 1
    print("... running qemu -smp 2 (%s, <= %d ticks guest, stall %ds wall)"
          % (SYMTK_BUILD_REL, args.ticks, args.stall_seconds))
    text2 = run_qemu(qemu, args.ticks, SYMTK_BUILD_REL,
                     stop_all=[t.encode() for t in SYMTK_STOP],
                     stall_seconds=args.stall_seconds)
    problems = judge_symtk(text2)
    if problems:
        print("SMP-SYM-GATE FAIL: 完整档读数不达标：%s" % "; ".join(problems))
        print("---- tail ----")
        print(text2[-1500:])
        return 1
    km = max(tuple(int(g) for g in SYMTK_LXKILL_RE.match(ln.strip()).groups())
             for ln in text2.splitlines() if SYMTK_LXKILL_RE.match(ln.strip()))
    print("ok: [lxkill] group exit victims=%d waited=%d skipped=%d"
          % km)
    print("ok: profile2 end tick=%d" % serial_tick(text2))
    print("SMP-SYM-GATE OK (static anchors + object symbols + QEMU -smp 2 "
          "user task on secondary core + cross-core exit_group)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
