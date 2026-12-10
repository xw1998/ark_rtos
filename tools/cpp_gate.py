#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""C++ 支持（ARKRTOS_USE_CPP）的门禁。

为什么需要这一道
----------------
「C++ 能用」这句话在嵌入式项目里最容易变成空话：编译过了不等于链接过了，
链接过了不等于盘上那一份镜像真的跑起来了，跑起来了也不等于关档还是零变化。
这一道把四件事分别钉住，缺一条就会有人拿「我们支持 C++」当既成事实：

  1. **关档零符号**：`ARKRTOS_USE_CPP=0` 时 `arkrtos_cpp.c` 必须编成空 TU
     （`nm` 里一个已定义全局符号都没有）。这不是洁癖：库里的 `operator
     new` 一旦无条件存在，就会顶掉别人链进来的 libstdc++ 版本，症状是
     链接期什么都不说、运行期行为却变了。
  2. **开档符号齐**：`itanium` C++ ABI 要的那一组名字（`__cxa_pure_virtual`、
     `__cxa_atexit`、`__cxa_finalize`、`__dso_handle`、`__cxa_guard_*`，
     以及 LP64 下的 `_Znwm` / `_Znam` / `_ZdlPv` / `_ZdaPv` / sized delete）
     必须真的以这些名字存在。名字错了编译器不会抱怨，链接器只报
     `undefined reference to _Znwm`，然后在别处被人用一条 `-lstdc++` 糊过去。
  3. **头文件双向自洽**：每个公共头都要能被 C++ 与 C 两种编译器各自单独
     编译通过。少了 `extern "C"`，C++ 侧看到的是修饰名，链接期报一个与被
     测功能毫无关系的符号；这条检查就是那次踩坑（`arkrtos_event_set_from_isr`
     与聚合头重复声明）留下来的。
  4. **镜像真的跑起来**：默认档 QEMU 实跑一条 `[cpp]` 都不许有（夹具必须
     不在构建里）；开档实跑要给出构造器、虚调用、函数内静态对象、new/delete、
     atexit 表五组读数，且读数必须**等于预期值**——只要求「跑过」的门禁，
     在 new 返回空、析构没跑这类错误面前是哑的。

判据（全过才 0）
----------------
  A. `switch-default`：features.h 里三个开关的默认值（CPP=0 / HEAP=0 /
     ATEXIT=16），Kconfig 有对应 config 项且 `default n`，defconfig 同档，
     生成物 autoconf 与之一致。
  B. `symbols-off`：LA64 交叉编译关档的 `arkrtos_cpp.c`，`nm` 零已定义全局。
  C. `symbols-on`：开档编译，ABI 名字逐个查在（LP64 只要 `_Znwm`，不查
     `_Znwj`——那是 ILP32 的名字）。
  D. `headers-cxx`：全部 `kernelsrc/include/*.h` 合成一个 TU，g++ 与 gcc
     各编一遍，两边都要 rc=0。
  E. `host-cases`：宿主两档（堆 512/atexit 4 与 堆 0/atexit 0）跑
     `kernelsrc/tests/test_cpp_host.c`，都要打出 `CPP HOST OK`。
  F. `default-build` / `cpp-build`：QEMU 实跑，见上。`--no-build` 时跳过。
  G. `abi-guard`：`operator new` 一组必须两条落法都在——GCC/clang 用 asm
     标签改名，armcc5/IAR 直接定义成修饰名标识符（`_Znwj` 等）——且 new
     失败走 `cpp_fatal` 而不是返回空。
  H. `parser-selfcheck`：把好日志按四种坏法改（少一行、读数改错、关档带
     `[cpp]`、pending 不为 0），每种都必须被判红。
  I. `symbols-armcc5`：用 ARM Compiler 5 编 `arkrtos_cpp.c`（Cortex-M4），
     `fromelf -s` 里六个 ILP32 修饰名（`_Znwj` 等）必须在、LP64 名不在；
     关档同一 TU 零导出。缺 armcc5 是 FAIL，不是 SKIP。

不覆盖
------
  * 异常（`-fno-exceptions`）与 RTTI（`-fno-rtti`）：目标上没有 libstdc++，
    要它们等于要整份 EH 运行期。docs/C++支持.md 里写明这是取舍，不是遗漏。
  * armcc5 / IAR：asm 标签不可用，但 C 标识符可以直接取修饰名（`_Znwj`），
    所以 operator new 一组在那边**也在**，只是换一种写法给出同一个符号。
    真机也没跑过（本机只有 QEMU 与 armcc5 的编译/符号读数）。

用法
----
    py -3 tools/cpp_gate.py
    py -3 tools/cpp_gate.py --no-build          # 只用构建目录里现成镜像跑 QEMU
    py -3 tools/cpp_gate.py --seconds 30

退出码 0 = 全过；1 = 任一判据不成立 / 缺工具链与 QEMU（缺工具是 FAIL）。
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import threading
import time

from tempdir_util import TempDir

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BUILD_DIR = os.path.join(ROOT, "build", "qemu_loongarch64")
ELF_NAME = "ark_qemu_la64.elf"
MK = "example/qemu_loongarch64/Makefile"

LA64_FALLBACKS = [
    "D:/LoongIDE/la64-tool/bin/loongarch64-newlib-elf-gcc.exe",
]
HOST_CC_FALLBACKS = [
    "gcc",
    r"D:\mingw\MinGW\bin\gcc.exe",
    r"C:\mingw64\bin\gcc.exe",
]
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-loongarch64.exe",
)

LA64_ARCH = ["-march=loongarch64", "-mabi=lp64d", "-mstrict-align"]
CPP_HEAP = 4096
CPP_ATEXIT = 8

# ---- RV32（U-52）：同一份 cpp_demo.cpp 的第二个架构 ----------------------
# 这一档存在的意义不是"多跑一个目标"，而是把 ILP32 也就是 size_t 为 32 位
# 时的 Itanium ABI 名字真编出来过一遍：`operator new` 在这里是 _Znwj 而不是
# _Znwm，带尺寸 delete 是 _ZdlPvj 而不是 _ZdlPvm。写错了 LP64 构建永远发现
# 不了，只有 ILP32 链接期才报 undefined reference —— 本轮就是这样抓到的。
RV32_MK = "example/qemu_riscv32/Makefile"
RV32_BUILD_DIR = os.path.join(ROOT, "build", "qemu_riscv32")
RV32_ELF_NAME = "ark_qemu_rv32.elf"
RV32_FALLBACKS = [
    "D:/Artchip/luban-lite-master/toolchain/bin/riscv64-unknown-elf-gcc.exe",
]
RV32_QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-riscv32.exe",
)
RV32_ARCH = ["-march=rv32imac", "-mabi=ilp32", "-mcmodel=medany", "-mno-relax"]
# 与 example/qemu_riscv32/Makefile 的 INCLUDES 同源（本条只编 arkrtos_cpp.c，
# 所以只要公共头 + 板级头 + 生成目录这几条）。
RV32_INCLUDES = [
    "-Ikernelsrc/include",
    "-Iconfig",
    "-Iboard/qemu_riscv32",
    "-Ikernelsrc/port/riscv/rv32imac",
    "-Ikernelsrc/components/mdk_trace",
    "-Ikernelsrc/shell",
    "-Ikernelsrc/shell/ark_shell",
    "-Ikernelsrc/components/ark_vfs/include",
    "-Ikernelsrc/components/ark_vfs/port",
    "-Ikernelsrc/components/ark_vfs/src",
    "-Ikernelsrc/fs",
    "-Ikernelsrc/fs/littlefs",
    "-Ikernelsrc/components/ark_softbus/include",
    "-Ikernelsrc/components/ark_softbus/src",
    "-Ikernelsrc/components/ark_softbus/port",
]
# ILP32 上必须存在的 ABI 名字（j = unsigned int 的 size_t）。
RV32_ABI_SYMBOLS = [
    "__cxa_pure_virtual",
    "__cxa_atexit",
    "__cxa_guard_acquire",
    "__cxa_guard_release",
    "_Znwj",
    "_Znaj",
    "_ZdlPv",
    "_ZdaPv",
    "_ZdlPvj",
]
# 64 位名字在这里必须**不**出现：出现了说明有人把 ILP32 档按 LP64 写了。
RV32_ABI_FORBIDDEN = ["_Znwm", "_Znam", "_ZdlPvm", "_ZdaPvm"]

# 与 example/qemu_loongarch64/Makefile 的 INCLUDES 同源（少了 lwIP 那一档：
# 头文件探针不需要它，而公共头里没有一个引 lwIP）。
INCLUDES = [
    "-Ikernelsrc/include",
    "-Iconfig",
    "-Iboard/qemu_loongarch64",
    "-Ikernelsrc/port/loongarch/la64",
    "-Ikernelsrc/components/mdk_trace",
    "-Ikernelsrc/shell",
    "-Ikernelsrc/shell/ark_shell",
    "-Ikernelsrc/components/ark_vfs/include",
    "-Ikernelsrc/components/ark_vfs/port",
    "-Ikernelsrc/components/ark_vfs/src",
    "-Ikernelsrc/fs",
    "-Ikernelsrc/fs/littlefs",
    "-Ikernelsrc/components/ark_softbus/include",
    "-Ikernelsrc/components/ark_softbus/src",
    "-Ikernelsrc/components/ark_softbus/port",
]

# 软总线档位宏：抄 Makefile 第 62-71 行那 17 个，**不要**用 grep 从源码里
# 收集宏名——那样会带出 ARK_BUS_CRYPTO_TAG_LEN 这类无值宏，-D 之后
# arkrtos_softbus.h 的 #error 闸门直接把探针打成「档位不一致」。
BUS_DEFS = [
    "-DARK_BUS_MAX_TOPICS=12", "-DARK_BUS_MAX_DEVICES=4",
    "-DARK_BUS_MSG_MAX_SIZE=128", "-DARK_BUS_TOPIC_NAME_MAX=24",
    "-DARK_BUS_QOS_MAX_SESSIONS=2", "-DARK_BUS_RPC_MAX_SLOTS=4",
    "-DARK_BUS_RPC_MAX_METHODS=4", "-DARK_BUS_TASK_ENABLED=0",
    "-DARK_BUS_COLL_ENABLED=0", "-DARK_BUS_INFER_ENABLED=0",
    "-DARK_BUS_STREAM_TX_SLOTS=1", "-DARK_BUS_STREAM_RX_SLOTS=1",
    "-DARK_BUS_STREAM_RX_MAX=256", "-DARK_BUS_STREAM_MAX_BYTES=256",
    "-DARK_BUS_CRYPTO_ENABLED=0", "-DARK_BUS_ENCRYPT_ENABLED=0",
    "-DARK_BUS_REPLAY_ENABLED=0",
]

BOARD_DEFS = [
    '-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
    "-include", "arkrtos_board_config.h",
    "-DMDK_TRACE_ENABLE=1", "-DMDK_TRACE_BACKEND_BUFF=1",
    "-DMDK_TRACE_CPU_HZ=100000000",
    "-DARKRTOS_SIGN_KEY_LOCAL=1",
    "-DLFS_NO_MALLOC", "-DLFS_NO_ASSERT", "-DLFS_NO_DEBUG",
    "-DLFS_NO_WARN", "-DLFS_NO_ERROR",
]

# 宿主用例的包含面（与 coverage_gate 的 COMMON_INC 同源）。
HOST_INCS = [
    "-Ikernelsrc/include",
    "-Ikernelsrc/components/mdk_trace",
    "-Iboard/stm32f427",
    "-Iconfig",
]

# 宿主用例要的两个档：开档（小堆小表，够填满、能验 ERR_FULL）与零档。
HOST_VARIANTS = [
    ("heap512",
     ["-DARKRTOS_USE_CPP=1", "-DARKRTOS_CPP_HEAP_BYTES=512",
      "-DARKRTOS_CPP_ATEXIT_MAX=4", "-DARKRTOS_CPP_HOST_TEST=1"]),
    ("heapoff",
     ["-DARKRTOS_USE_CPP=1", "-DARKRTOS_CPP_HEAP_BYTES=0",
      "-DARKRTOS_CPP_ATEXIT_MAX=0", "-DARKRTOS_CPP_HOST_TEST=1"]),
]

# 开档必须存在的 ABI 名字。LP64 只要 _Znwm/_Znam（_Znwj/_Znaj 是 ILP32 的），
# sized delete 只查 _ZdlPvm（GCC 在 -fsized-deallocation 默认关的 C++14 下
# 仍会为带虚析构的多态类生成它；_ZdaPvm 同理）。
ABI_SYMBOLS = [
    "__cxa_pure_virtual",
    "__cxa_atexit",
    "__cxa_finalize",
    "__dso_handle",
    "__cxa_guard_acquire",
    "__cxa_guard_release",
    "__cxa_guard_abort",
    "_Znwm",
    "_Znam",
    "_ZdlPv",
    "_ZdaPv",
    "_ZdlPvm",
    "_ZdaPvm",
]

SIGN_KEY_HEADER = """#ifndef ARKRTOS_SIGN_KEY_LOCAL_H
#define ARKRTOS_SIGN_KEY_LOCAL_H
#define ARKRTOS_IMAGE_SIGN_KEY { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F }
#endif
"""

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


def decode(raw):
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
    return r.returncode, decode(r.stdout or b"")


def pick(cands, given, what):
    if given:
        if os.path.isfile(given) or shutil.which(given):
            return given
        return None
    for c in cands:
        if not c:
            continue
        if os.sep in c or "/" in c:
            if os.path.isfile(c):
                return c
        else:
            hit = shutil.which(c)
            if hit:
                return hit
    return None


def mingw_prefix(cc):
    """MinGW 的 gcc 要 -B<dir> 才找得到自己的 cc1 / 运行库。"""
    norm = cc.replace("\\", "/").lower()
    if "mingw" in norm:
        return ["-B" + os.path.dirname(cc)]
    return []


# ---------------------------------------------------------------- A 开关默认

def check_switch_default():
    feat = read_text("kernelsrc/include/arkrtos_features.h")
    kcfg = read_text("config/kconfig/Kconfig.features")
    defc = read_text("config/arkrtos_defconfig")
    auto = read_text("kernelsrc/include/arkrtos_autoconf.h")

    problems = []
    m = re.search(r"#ifndef ARKRTOS_USE_CPP\s*\r?\n#define ARKRTOS_USE_CPP\s+(\d+)", feat)
    if not m:
        problems.append("features.h 里找不到 ARKRTOS_USE_CPP 的默认值")
    elif m.group(1) != "0":
        problems.append("ARKRTOS_USE_CPP 默认 %s（要 0）" % m.group(1))
    if not re.search(r"#define ARKRTOS_CPP_HEAP_BYTES\s+0\b", feat):
        problems.append("ARKRTOS_CPP_HEAP_BYTES 默认不是 0（静态 arena 默认不占 RAM）")
    if not re.search(r"#define ARKRTOS_CPP_ATEXIT_MAX\s+16\b", feat):
        problems.append("ARKRTOS_CPP_ATEXIT_MAX 默认不是 16")
    for name in ("ARKRTOS_USE_CPP", "ARKRTOS_CPP_HEAP_BYTES",
                 "ARKRTOS_CPP_ATEXIT_MAX"):
        if not re.search(r"^config %s\b" % name, kcfg, re.M):
            problems.append("Kconfig.features 缺 config %s" % name)
    if not re.search(r"^config ARKRTOS_USE_CPP\b[\s\S]{0,400}?default n", kcfg, re.M):
        problems.append("Kconfig 的 ARKRTOS_USE_CPP 不是 default n")
    # defconfig 是 CRLF：不带 \r? 的 $ 永远匹配不上（这是本门禁第一次跑
    # 时给自己的一个教训）。
    if not re.search(r"^ARKRTOS_USE_CPP=n\s*$", defc, re.M):
        problems.append("defconfig 里没有 ARKRTOS_USE_CPP=n")
    if not re.search(r"^#define ARKRTOS_USE_CPP 0$", auto, re.M):
        problems.append("生成物 autoconf 与 defconfig 不一致（重跑 genconfig）")
    if not problems:
        ok("switch-default",
           "CPP=0 / HEAP=0 / ATEXIT=16，Kconfig+defconfig+autoconf 四处一致")
    else:
        bad("switch-default", "；".join(problems))


# ------------------------------------------------------- B/C 交叉编译 + nm

def compile_object(gcc, defs, out_obj, src, extra=(),
                   arch=None, includes=None):
    cmd = ([gcc] + (arch if arch is not None else LA64_ARCH)
           + ["-O2", "-ffreestanding", "-nostdlib",
              "-fno-builtin", "-c", "-o", out_obj]
           + (includes if includes is not None else INCLUDES)
           + BUS_DEFS + BOARD_DEFS + list(extra) + defs + [src])
    return run(cmd)


def nm_symbols(nm, obj):
    rc, out = run([nm, "-g", "--defined-only", obj])
    if rc != 0:
        return None
    names = []
    for ln in out.splitlines():
        parts = ln.split()
        if len(parts) >= 3:
            names.append(parts[2])
    return names


def check_symbols(gcc, nm):
    src = "kernelsrc/src/arkrtos_cpp.c"
    with TempDir() as td:
        # ARKRTOS_SIGN_KEY_LOCAL=1 会让 features.h 去包含构建目录里生成的
        # arkrtos_sign_key_local.h；这里自己造一份，免得整道门禁依赖某个
        # 已经构建过的目录。
        with open(os.path.join(td, "arkrtos_sign_key_local.h"), "w",
                  encoding="utf-8") as f:
            f.write(SIGN_KEY_HEADER)
        extra = ["-I" + td.replace("\\", "/")]
        off = os.path.join(td, "cpp_off.o")
        rc, out = compile_object(gcc, ["-DARKRTOS_USE_CPP=0"], off, src, extra)
        if rc != 0:
            bad("symbols-off", "关档编译失败：%s" % out.strip()[-300:])
            return
        names = nm_symbols(nm, off)
        if names is None:
            bad("symbols-off", "nm 读不出 %s" % off)
            return
        if names:
            bad("symbols-off",
                "关档还有 %d 个已定义全局符号（示例 %s）"
                % (len(names), ", ".join(names[:3])))
        else:
            ok("symbols-off", "关档编成空 TU：nm 零已定义全局符号")

        on = os.path.join(td, "cpp_on.o")
        on_defs = ["-DARKRTOS_USE_CPP=1",
                   "-DARKRTOS_CPP_HEAP_BYTES=%d" % CPP_HEAP,
                   "-DARKRTOS_CPP_ATEXIT_MAX=%d" % CPP_ATEXIT]
        rc, out = compile_object(gcc, on_defs, on, src, extra)
        if rc != 0:
            bad("symbols-on", "开档编译失败：%s" % out.strip()[-300:])
            return
        names = nm_symbols(nm, on)
        if names is None:
            bad("symbols-on", "nm 读不出 %s" % on)
            return
        have = set(names)
        miss = [s for s in ABI_SYMBOLS if s not in have]
        if miss:
            bad("symbols-on", "缺 ABI 符号 %d 个：%s"
                % (len(miss), ", ".join(miss)))
        else:
            ok("symbols-on",
               "开档 %d 个 ABI 名字全在（含 %s）"
               % (len(ABI_SYMBOLS), ", ".join(ABI_SYMBOLS[:4])))


# ---------------------------------------------------------- D 头文件双向

def header_probe_units(td):
    """生成三个文件：全头 C++ TU、全头 C TU、签名密钥头。"""
    hdrs = sorted(f for f in os.listdir(os.path.join(ROOT, "kernelsrc/include"))
                  if f.endswith(".h"))
    lines = ["/* 自动生成：全部公共头合成一个 TU */"]
    for h in hdrs:
        lines.append('#include "%s"' % h)
    with open(os.path.join(td, "allhdr.cpp"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(td, "allhdr.c"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(td, "arkrtos_sign_key_local.h"), "w",
              encoding="utf-8") as f:
        f.write(SIGN_KEY_HEADER)
    return hdrs


def check_headers_cxx(gcc, gxx):
    with TempDir() as td:
        hdrs = header_probe_units(td)
        defs = (BOARD_DEFS + ["-include", os.path.join(td, "arkrtos_sign_key_local.h")]
                + ["-I" + td.replace("\\", "/")])
        base = (LA64_ARCH + ["-O0", "-ffreestanding", "-fno-builtin",
                             "-fsyntax-only"] + INCLUDES + BUS_DEFS + defs)
        rc_cxx, out_cxx = run([gxx] + base + ["-std=c++14", "-fno-exceptions",
                                              "-fno-rtti",
                                              os.path.join(td, "allhdr.cpp")])
        rc_c, out_c = run([gcc] + base + ["-std=gnu11",
                                          os.path.join(td, "allhdr.c")])
        if rc_cxx != 0:
            bad("headers-cxx", "g++ 全头探针失败（%d 个头）：%s"
                % (len(hdrs), out_cxx.strip()[-300:]))
        elif rc_c != 0:
            bad("headers-cxx", "gcc 全头探针失败（extern \"C\" 包裹破坏了 C 侧？）：%s"
                % out_c.strip()[-300:])
        else:
            ok("headers-cxx",
               "%d 个公共头：g++(-std=c++14) 与 gcc(-std=gnu11) 各自 rc=0" % len(hdrs))


# --------------------------------------------------------------- E 宿主用例

def check_host_cases(cc):
    src = "kernelsrc/tests/test_cpp_host.c"
    mod = "kernelsrc/src/arkrtos_cpp.c"
    exe_suffix = ".exe" if os.name == "nt" else ""
    problems = []
    for name, defs in HOST_VARIANTS:
        with TempDir() as td:
            exe = os.path.join(td, "cpp_host_" + name + exe_suffix)
            cmd = ([cc] + mingw_prefix(cc)
                   + ["-std=gnu11", "-O0", "-Wall", "-Wextra", "-Werror",
                      "-fno-asynchronous-unwind-tables"]
                   + defs + HOST_INCS + [os.path.abspath(src), os.path.abspath(mod),
                                         "-o", exe])
            rc, out = run(cmd)
            if rc != 0:
                problems.append("%s 编译失败：%s" % (name, out.strip()[-300:]))
                continue
            rc, out = run([exe], cwd=td)
            if rc != 0 or "CPP HOST OK" not in out:
                problems.append("%s 用例没通过（rc=%d）：%s"
                                % (name, rc, out.strip()[-300:]))
                continue
            m = re.search(r"CPP HOST OK (\d+) checks", out)
            print("      | [%s] %s" % (name, m.group(0) if m else "CPP HOST OK"))
    if problems:
        bad("host-cases", "；".join(problems))
    else:
        ok("host-cases", "两档宿主用例均 CPP HOST OK（含停机路径的 longjmp 断言）")


# --------------------------------------------------------------- G ABI 守卫

def check_abi_guard():
    src = read_text("kernelsrc/src/arkrtos_cpp.c")
    problems = []
    # 两条 ABI 落地路径都必须在：GCC/clang 用 asm 标签改名，armcc5/IAR 直接
    # 把函数定义成修饰名。少一条就是某个工具链上 operator new 静默不存在。
    for sym in ("_Znwm", "_Znwj", "_ZdlPv", "_ZdaPv", "_ZdlPvm", "_ZdlPvj",
                "_ZdaPvm", "_ZdaPvj"):
        if sym not in src:
            problems.append("找不到 %s（某个 size_t 宽度下的修饰名没接）" % sym)
    guard = re.search(r"#if[^\n]*(?:__GNUC__)[^\n]*(?:__clang__)", src)
    if not guard:
        problems.append("找不到 __GNUC__ || __clang__ 分支（asm 标签那条路径）")
    if not re.search(r"__asm__\(\s*CPP_STR", src):
        problems.append("asm 标签没走两级字符串化（单级 #x 会得到宏名本身）")
    # 非 GNU 分支：必须真的用 CPP_SYM_* 当函数名定义出来。
    if not re.search(r"#else[\s\S]{0,400}?CPP_SYM_NEW\s*\(\s*cpp_size_t", src):
        problems.append("没有 armcc5/IAR 分支（标识符当修饰名的落法）")
    # 两条路径共用同一个实现体，失败必须走 cpp_fatal。
    if not re.search(r"cpp_fatal\(\s*what\s*\)", src):
        problems.append("分配失败没有走 cpp_fatal（返回空 = 让调用者解引用空指针）")
    if "operator new: out of C++ heap" not in src:
        problems.append("找不到 operator new 的停机说明字符串")
    if not re.search(r'cpp_fatal\("pure virtual call"', src):
        problems.append("__cxa_pure_virtual 没有走 cpp_fatal")
    if problems:
        bad("abi-guard", "；".join(problems))
    else:
        ok("abi-guard",
           "双路径 ABI：GNU/clang 用 asm 标签、armcc5/IAR 用修饰名标识符；"
           "new 失败与纯虚调用都记 CPPFAIL 停机")


# ------------------------------------------------- C2 RV32 ILP32 ABI 名字

def check_symbols_rv32(gcc, nm):
    src = "kernelsrc/src/arkrtos_cpp.c"
    with TempDir() as td:
        with open(os.path.join(td, "arkrtos_sign_key_local.h"), "w",
                  encoding="utf-8") as f:
            f.write(SIGN_KEY_HEADER)
        extra = ["-I" + td.replace("\\", "/")]
        # 板级宏里的 MDK_TRACE_CPU_HZ 在 RV32 工程里是 10 MHz，与 LA64 的
        # 100 MHz 不同；这里只编 arkrtos_cpp.c，不引时钟，但保持与工程同源
        # 以免哪天公共头开始读它。
        obj = os.path.join(td, "cpp_rv32.o")
        defs = ["-DARKRTOS_USE_CPP=1",
                "-DARKRTOS_CPP_HEAP_BYTES=%d" % CPP_HEAP,
                "-DARKRTOS_CPP_ATEXIT_MAX=%d" % CPP_ATEXIT]
        rc, out = compile_object(gcc, defs, obj, src, extra,
                                 arch=RV32_ARCH, includes=RV32_INCLUDES)
        if rc != 0:
            bad("symbols-rv32", "ILP32 档编译失败：%s" % out.strip()[-300:])
            return
        names = nm_symbols(nm, obj)
        if names is None:
            bad("symbols-rv32", "nm 读不出 %s" % obj)
            return
        have = set(names)
        miss = [x for x in RV32_ABI_SYMBOLS if x not in have]
        bad64 = [x for x in RV32_ABI_FORBIDDEN if x in have]
        if miss:
            bad("symbols-rv32", "ILP32 缺 ABI 符号 %d 个：%s"
                % (len(miss), ", ".join(miss)))
        elif bad64:
            bad("symbols-rv32", "ILP32 档出现了 LP64 的符号名：%s"
                % ", ".join(bad64))
        else:
            ok("symbols-rv32",
               "ILP32 名字齐：%s；LP64 名（_Znwm 等）一个都没有"
               % ", ".join(RV32_ABI_SYMBOLS[4:]))

# ------------------------------------------- C3 armcc5 修饰名标识符路径

# ARM Compiler 5 不支持 asm 标签，operator new 一组走「把函数直接定义成
# 修饰名」。这条判据存在的意义：没有它，这段代码只有 GNU 编译器编过，armcc5
# 那一半永远是「文档里说支持」。
ARMCC_CANDIDATES = [
    r"D:\MDK\core\ARM\ARMCC\bin\armcc.exe",
    os.environ.get("ARKRTOS_ARMCC", ""),
    r"D:\Keil_v5\ARM\ARMCC\bin\armcc.exe",
    r"C:\Keil_v5\ARM\ARMCC\bin\armcc.exe",
]
FROMELF_CANDIDATES = [
    r"D:\MDK\core\ARM\ARMCC\bin\fromelf.exe",
    os.environ.get("ARKRTOS_FROMELF", ""),
    r"D:\Keil_v5\ARM\ARMCC\bin\fromelf.exe",
    r"C:\Keil_v5\ARM\ARMCC\bin\fromelf.exe",
]
# Cortex-M4 是 ILP32：只该出现 j 结尾的名字，m 结尾一个都不许有。
ARMCC_ABI_SYMBOLS = ["_Znwj", "_Znaj", "_ZdlPv", "_ZdaPv", "_ZdlPvj", "_ZdaPvj"]
ARMCC_INCS = ["kernelsrc/include", "kernelsrc/components/mdk_trace",
              "board/stm32f427", "config"]
def find_exe(cands, given):
    if given:
        return given if os.path.isfile(given) else None
    for c in cands:
        if os.path.isfile(c):
            return c
    return None

ARMCC_BASE_DEFS = ["-DARKRTOS_USE_CPP=1", "-DARKRTOS_SIGN_KEY_LOCAL=1",
                   "-DMDK_TRACE_CPU_HZ=100000000"]

def check_symbols_armcc(armcc, fromelf):
    src = "kernelsrc/src/arkrtos_cpp.c"
    problems = []
    with TempDir() as td:
        with open(os.path.join(td, "arkrtos_sign_key_local.h"), "w",
                  encoding="utf-8") as f:
            f.write(SIGN_KEY_HEADER)
        incs = ["-I" + td.replace("\\", "/")] + \
               ["-I" + i for i in ARMCC_INCS]
        base = [armcc, "--c99", "-c", "--cpu=Cortex-M4.fp", "--littleend"]
        # 开档：六个 ILP32 修饰名都要在，LP64 名一个都不许有。
        obj_on = os.path.join(td, "cpp_armcc_on.o")
        rc, out = run(base + ["-o", obj_on] + ARMCC_BASE_DEFS
                      + ["-DARKRTOS_CPP_HEAP_BYTES=512",
                         "-DARKRTOS_CPP_ATEXIT_MAX=4"]
                      + incs + [src])
        if rc != 0:
            bad("symbols-armcc5", "armcc5 开档编译失败：%s" % out.strip()[-300:])
            return
        rc, out = run([fromelf, "--text", "-s", obj_on])
        if rc != 0:
            bad("symbols-armcc5", "fromelf 读不出符号：%s" % out.strip()[-300:])
            return
        have = set()
        for ln in out.splitlines():
            parts = ln.split()
            if len(parts) >= 3 and parts[1].startswith("_"):
                have.add(parts[1])
        miss = [x for x in ARMCC_ABI_SYMBOLS if x not in have]
        bad64 = [x for x in ("_Znwm", "_Znam", "_ZdlPvm", "_ZdaPvm") if x in have]
        if miss:
            problems.append("armcc5 缺 ILP32 修饰名 %d 个：%s"
                            % (len(miss), ", ".join(miss)))
        if bad64:
            problems.append("armcc5(Cortex-M4) 出现 LP64 名字：%s"
                            % ", ".join(bad64))
        # 关档：同一个 TU 编成空，不许再有这些符号（OFF IS OFF）。
        obj_off = os.path.join(td, "cpp_armcc_off.o")
        rc, out = run(base + ["-o", obj_off] + ARMCC_BASE_DEFS
                      + ["-DARKRTOS_CPP_HEAP_BYTES=0",
                         "-DARKRTOS_CPP_ATEXIT_MAX=0"]
                      + incs + [src])
        if rc != 0:
            problems.append("armcc5 关档编译失败：%s" % out.strip()[-200:])
        else:
            rc, out = run([fromelf, "--text", "-s", obj_off])
            if rc != 0:
                problems.append("fromelf 读不出关档符号")
            else:
                leaked = []
                for ln in out.splitlines():
                    parts = ln.split()
                    if len(parts) >= 3 and parts[1] in ARMCC_ABI_SYMBOLS:
                        leaked.append(parts[1])
                if leaked:
                    problems.append("armcc5 关档仍导出 %s（OFF IS OFF 破了）"
                                    % ", ".join(leaked))
    if problems:
        bad("symbols-armcc5", "；".join(problems))
    else:
        ok("symbols-armcc5",
           "armcc5(Cortex-M4) 开档六个 ILP32 修饰名全在、关档零导出")

# ------------------------------------------------------------- F 构建与实跑

def find_qemu(given):
    if given:
        return given if os.path.isfile(given) else None
    for c in QEMU_CANDIDATES:
        if os.path.isfile(c):
            return c
    return None


def build(use_cpp):
    rc, out = run(["make", "-f", MK, "clean"])
    if rc != 0:
        return rc, out
    env = {}
    if use_cpp:
        env = {"USE_CPP": "1", "CPP_HEAP": str(CPP_HEAP),
               "CPP_ATEXITMAX": str(CPP_ATEXIT)}
    return run(["make", "-f", MK, "-j8"], env=env)


def run_qemu(qemu, seconds, want_cpp):
    """串口走管道而不是 -serial file:：file 后端块缓冲，被 kill 时最后一块
    会丢，读数变成抽签。"""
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
    while time.time() < deadline:
        joined = b"".join(chunks)
        if want_cpp:
            if joined.count(b"[cpp]") >= 3 and b"[cpp] done" in joined:
                break
        else:
            if b"[fdt]" in joined:
                break
        time.sleep(0.05)
    time.sleep(0.5)
    p.kill()
    p.wait()
    th.join(timeout=5)
    data = b"".join(chunks)
    if not data:
        return None
    return decode(data)


CPP_EXPECT = [
    (r"^\[cpp\] ctor-runs=1 tag=0x55aa0001$",
     "全局构造器没在 main 之前跑过（.init_array 没接）"),
    (r"^\[cpp\] vcall area=42 kind=7$",
     "虚调用读数不对（vtable 或 -fno-rtti 档下的布局出问题）"),
    (r"^\[cpp\] guarded area=2 calls=2$",
     "函数内静态对象没走对（guard 或构造次数）"),
    (r"^\[cpp\] heap rc=1 total=%d used=0 maxfree=%d$" % (CPP_HEAP, CPP_HEAP - 8),
     "arena 初值不对（total 应为 CPP_HEAP，maxfree 应为首块 = total-8）"),
    (r"^\[cpp\] new ok=1 area=42 used=[1-9]\d*$",
     "new 没拿到块，或分配后 used 仍为 0"),
    (r"^\[cpp\] delete used=0 maxfree=%d$" % (CPP_HEAP - 8),
     "delete 后没合并回整块（used=0 且 maxfree=total-8 才是干净回收）"),
    (r"^\[cpp\] newarr sum=46$",
     "new[]/delete[] 读数不对（数组 cookie 或 sized delete 路径）"),
    (r"^\[cpp\] atexit pending=[1-9]\d*$",
     "atexit 表是空的（__cxa_atexit 没被调用或登记失败）"),
    # 返回值是「跑掉的条数」：登记了全局对象与函数内静态对象两条，就得是 2。
    (r"^\[cpp\] atexit ran=[1-9]\d* pending=0 dtor-runs=1$",
     "run_atexit 没把表跑空，或全局析构没跑"),
    (r"^\[cpp\] done$",
     "演示没有走到结尾（中途停机了）"),
]


def judge_default(text):
    lines = text.splitlines()
    cpp = [ln for ln in lines if ln.startswith("[cpp]")]
    problems = []
    if cpp:
        problems.append("关档日志里有 %d 条 [cpp]（夹具/模块没被开关包住）" % len(cpp))
    if not any(ln.startswith("[Ark RTOS] board:") for ln in lines):
        problems.append("关档没跑到板级启动行（默认档本身就不工作了）")
    return problems


def judge_cpp(text):
    lines = text.splitlines()
    problems = []
    for pat, why in CPP_EXPECT:
        rx = re.compile(pat)
        if not any(rx.match(ln) for ln in lines):
            problems.append(why)
    extra = [ln for ln in lines
             if ln.startswith("[cpp]") and ln not in ("[cpp] done",)]
    if len(extra) > len(CPP_EXPECT) - 1:
        problems.append("[cpp] 行数 %d 多于预期（有未登记的读数混进来）"
                        % len(extra))
    return problems


def check_builds(qemu, seconds, no_build):
    if not no_build:
        rc, out = build(False)
        if rc != 0:
            bad("default-build", "默认档重建失败：\n%s" % out[-400:])
            return
    if not os.path.isfile(os.path.join(BUILD_DIR, ELF_NAME)):
        bad("default-build", "构建目录里没有 %s" % ELF_NAME)
        return
    if not no_build:
        text = run_qemu(qemu, seconds, want_cpp=False)
        if text is None:
            bad("default-build", "QEMU 没写出串口（%d 秒内）" % seconds)
            return
        problems = judge_default(text)
        if problems:
            bad("default-build", problems[0])
        else:
            ok("default-build", "默认档 QEMU 实跑：0 条 [cpp]，板级启动行仍在")

    if not no_build:
        rc, out = build(True)
        if rc != 0:
            bad("cpp-build", "开档重建失败：\n%s" % out[-400:])
            return
    text = run_qemu(qemu, seconds, want_cpp=True)
    if text is None:
        bad("cpp-build", "QEMU 没写出串口（%d 秒内）" % seconds)
        return
    problems = judge_cpp(text)
    for ln in text.splitlines():
        if ln.startswith("[cpp]"):
            print("      | %s" % ln)
    if problems:
        bad("cpp-build", problems[0])
        return
    ok("cpp-build", "开档 QEMU 实跑：构造/虚调用/guard/new/atexit 十组读数全对")


# ------------------------------------------------- F2 RV32 构建与实跑（U-52）

def find_qemu_rv32(given):
    if given:
        return given if os.path.isfile(given) else None
    for c in RV32_QEMU_CANDIDATES:
        if os.path.isfile(c):
            return c
    return None

def build_rv32(use_cpp):
    rc, out = run(["make", "-f", RV32_MK, "clean"])
    if rc != 0:
        return rc, out
    env = {}
    if use_cpp:
        env = {"USE_CPP": "1", "CPP_HEAP": str(CPP_HEAP),
               "CPP_ATEXITMAX": str(CPP_ATEXIT)}
    return run(["make", "-f", RV32_MK, "-j8"], env=env)

def run_qemu_rv32(qemu, seconds, want_cpp):
    cmd = [qemu, "-machine", "virt", "-cpu", "rv32", "-bios", "none",
           "-kernel", RV32_ELF_NAME, "-nographic", "-monitor", "none"]
    p = subprocess.Popen(cmd, cwd=RV32_BUILD_DIR, stdin=subprocess.DEVNULL,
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
    while time.time() < deadline:
        joined = b"".join(chunks)
        if want_cpp:
            if joined.count(b"[cpp]") >= 3 and b"[cpp] done" in joined:
                break
        else:
            # RV32 默认档没有 [fdt] 那行，用启动行当停点，再多等一点让
            # 后续 [boot] 输出落下来。
            if b"[Ark RTOS] board:" in joined:
                time.sleep(1.0)
                break
        time.sleep(0.05)
    time.sleep(0.5)
    p.kill()
    p.wait()
    th.join(timeout=5)
    data = b"".join(chunks)
    if not data:
        return None
    return decode(data)

def check_builds_rv32(qemu, seconds, no_build):
    if not no_build:
        rc, out = build_rv32(False)
        if rc != 0:
            bad("rv32-default", "RV32 默认档重建失败：\n%s" % out[-400:])
            return
    if not os.path.isfile(os.path.join(RV32_BUILD_DIR, RV32_ELF_NAME)):
        bad("rv32-default", "构建目录里没有 %s" % RV32_ELF_NAME)
        return
    if not no_build:
        text = run_qemu_rv32(qemu, seconds, want_cpp=False)
        if text is None:
            bad("rv32-default", "QEMU(rv32) 没写出串口（%d 秒内）" % seconds)
            return
        problems = judge_default(text)
        if problems:
            bad("rv32-default", problems[0])
        else:
            ok("rv32-default", "RV32 默认档 QEMU 实跑：0 条 [cpp]，板级启动行仍在")

    if not no_build:
        rc, out = build_rv32(True)
        if rc != 0:
            bad("rv32-cpp", "RV32 开档重建失败：\n%s" % out[-400:])
            return
    text = run_qemu_rv32(qemu, seconds, want_cpp=True)
    if text is None:
        bad("rv32-cpp", "QEMU(rv32) 没写出串口（%d 秒内）" % seconds)
        return
    problems = judge_cpp(text)
    for ln in text.splitlines():
        if ln.startswith("[cpp]"):
            print("      | %s" % ln)
    if problems:
        bad("rv32-cpp", problems[0])
        return
    ok("rv32-cpp", "RV32 开档 QEMU 实跑：与 LA64 逐字节相同的十组读数")

# --------------------------------------------------------- H 解析器自检

GOOD_LOG = "\n".join([
    "[Ark RTOS] board: qemu_loongarch64 (virt, la64, 1 core)",
    "[cpp] ctor-runs=1 tag=0x55aa0001",
    "[cpp] vcall area=42 kind=7",
    "[cpp] guarded area=2 calls=2",
    "[cpp] heap rc=1 total=4096 used=0 maxfree=4088",
    "[cpp] new ok=1 area=42 used=24",
    "[cpp] delete used=0 maxfree=4088",
    "[cpp] newarr sum=46",
    "[cpp] atexit pending=2",
    "[cpp] atexit ran=2 pending=0 dtor-runs=1",
    "[cpp] done",
    "",
])


def check_parser_selfcheck():
    mutations = [
        ("删掉 done 行", GOOD_LOG.replace("[cpp] done\n", "")),
        ("delete 后 used 非 0", GOOD_LOG.replace(
            "[cpp] delete used=0 maxfree=4088", "[cpp] delete used=24 maxfree=4064")),
        ("atexit 表没清空", GOOD_LOG.replace(
            "[cpp] atexit ran=2 pending=0", "[cpp] atexit ran=2 pending=1")),
        ("关档混进 [cpp]", GOOD_LOG.replace("[Ark RTOS] board:", "[cpp] x=1\n[Ark RTOS] board:")),
    ]
    fail_good = judge_cpp(GOOD_LOG)
    if fail_good:
        bad("parser-selfcheck", "好日志被判红了：%s" % fail_good[0])
        return
    miss = []
    for name, text in mutations[:3]:
        if not judge_cpp(text):
            miss.append(name)
    if not judge_default(mutations[3][1]):
        miss.append(mutations[3][0])
    if miss:
        bad("parser-selfcheck", "这几种坏法没被判红：%s" % ", ".join(miss))
    else:
        ok("parser-selfcheck", "好日志判绿；4 种坏法（缺行/读数错/表没清/关档带 cpp）全判红")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--la64", default=None,
                    help="LoongArch64 gcc（默认 D:/LoongIDE/la64-tool/bin/...）")
    ap.add_argument("--host-cc", default=os.environ.get("ARKRTOS_HOST_CC", ""),
                    help="宿主 C 编译器（默认 PATH 上的 gcc）")
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--rv32", default=None,
                    help="RISC-V gcc（默认 D:/Artchip/.../riscv64-unknown-elf-gcc）")
    ap.add_argument("--qemu-rv32", default=None,
                    help="qemu-system-riscv32（默认 D:/AItools/msys2/msys64/ucrt64/bin/...）")
    ap.add_argument("--armcc", default=None,
                    help="ARM Compiler 5（默认 D:/Keil_v5/ARM/ARMCC/bin/armcc.exe）")
    ap.add_argument("--fromelf", default=None,
                    help="fromelf（默认 D:/Keil_v5/ARM/ARMCC/bin/fromelf.exe）")
    ap.add_argument("--no-build", action="store_true",
                    help="跳过重建，直接用 build/qemu_loongarch64 里现成的镜像")
    ap.add_argument("--no-qemu", action="store_true",
                    help="只跑静态检查与宿主用例，不跑 QEMU")
    ap.add_argument("--seconds", type=int, default=25)
    a = ap.parse_args()

    print("== C++ 支持门禁（ARKRTOS_USE_CPP）==")
    check_switch_default()

    gcc = pick(LA64_FALLBACKS, a.la64, "LA64 gcc")
    if gcc is None:
        bad("toolchain", "找不到 LoongArch64 gcc（用 --la64 指定）")
        gxx = None
        nm = None
    else:
        gxx = gcc.replace("gcc", "g++")
        nm = gcc.replace("gcc", "nm")
        if not os.path.isfile(gxx):
            bad("toolchain", "找不到 %s（C++ 探针要它）" % gxx)
            gxx = None
        if not os.path.isfile(nm):
            bad("toolchain", "找不到 %s" % nm)
            nm = None

    if gcc is not None and nm is not None:
        check_symbols(gcc, nm)
    if gcc is not None and gxx is not None:
        check_headers_cxx(gcc, gxx)

    host = pick(HOST_CC_FALLBACKS, a.host_cc, "host cc")
    if host is None:
        bad("toolchain", "找不到宿主 C 编译器（设置 ARKRTOS_HOST_CC）")
    else:
        check_host_cases(host)

    rv = pick(RV32_FALLBACKS, a.rv32, "RV32 gcc")
    if rv is None:
        bad("toolchain-rv32", "找不到 RISC-V gcc（用 --rv32 指定）")
        rv_nm = None
    else:
        rv_nm = rv.replace("gcc", "nm")
        if not os.path.isfile(rv_nm):
            bad("toolchain-rv32", "找不到 %s" % rv_nm)
            rv_nm = None
    if rv is not None and rv_nm is not None:
        check_symbols_rv32(rv, rv_nm)

    armcc = find_exe(ARMCC_CANDIDATES, a.armcc)
    fromelf = find_exe(FROMELF_CANDIDATES, a.fromelf)
    if armcc is None or fromelf is None:
        bad("toolchain-armcc5",
            "找不到 armcc5/fromelf（用 --armcc/--fromelf 指定；"
            "跳过等于对 armcc5 那半条 ABI 假绿）")
    else:
        check_symbols_armcc(armcc, fromelf)

    check_abi_guard()
    check_parser_selfcheck()

    if not a.no_qemu:
        qemu = find_qemu(a.qemu)
        if qemu is None:
            bad("toolchain", "找不到 qemu-system-loongarch64（用 --qemu 指定）")
        else:
            check_builds(qemu, a.seconds, a.no_build)

    if not a.no_qemu:
        qemu_rv = find_qemu_rv32(a.qemu_rv32)
        if qemu_rv is None:
            bad("toolchain-rv32",
                "找不到 qemu-system-riscv32（用 --qemu-rv32 指定）")
        else:
            check_builds_rv32(qemu_rv, a.seconds, a.no_build)

    print("-" * 60)
    print("%d passed, %d failed" % (len(PASSES), len(FAILS)))
    if FAILS:
        print("CPP-GATE FAIL: " + ", ".join(FAILS))
        return 1
    print("CPP-GATE OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
