#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""i.MX6ULL（Cortex-A7）**Linux 可执行文件档**门禁：ELF 装载 + Linux 系统调用 ABI。

为什么需要这一道
----------------
`imx6ul-kernel` 证明调度 / SVC / 每任务表；`imx6ul-paging` 证明分页后端把 App
窗口整段换成 4 KB 页。这两档都**没有**把「文件 → 装载 → 绑定空间 → 用户态取指 →
Linux 系统调用 → 退出码回收」这条整链路跑通。这一档（`LX=1`）才是：

  1) `arkrtos_vfs_init()` 起命名空间（/ = ramfs），
  2) 把夹具 ELF 写进 `/self.elf`（ramfs），
  3) `arkrtos_elf_exec()` 按路径装载：段写进帧池、绑到新空间、起降权任务，
  4) 程序以 ARM EABI 用户态发 `svc`，走 `arkrtos_linux_abi.c` 的号表，
  5) 程序 `exit` 后退回内核，退出码被 `elf_slot_live()` 观察并收进 `s_elf_info`。

这条链路上每一段都能「看着没崩、其实是错的」：

  * ramfs 的 `pos/size` 若还是 16 位，写 67 KB 的文件会在 64 KB 处截断（历史
    坑：memcpy 大文件在 64K 处停）→ 装载器读到半截镜像；
  * 装载器不把窗口 VA 绑到新空间，切表后取指就 DABT；
  * `e_machine` 若不是 40（EM_ARM），ARM 程序会被当成「不是给这台机器」拒掉；
  * 用户栈顶与内核异常帧若共用一个地址，每次 SVC 建帧都会把 `lx_main` 保存的
    返回地址踩坏 → `[LX] PASS` 后跳到一个垃圾 PC 循环（历史坑：`pc==psr==
    0x60000010`）。修法是把每任务的 18 字内核帧搬进专用区 `s_a7_user_frame`；
  * 退出码只有「任务死了、TCB 未复用」的那一次观察才落进 `s_elf_info`，装载
    时那份 `info` 快照读不到，`exit_set` 恒为 0。

所以判据不只看 `[LX] PASS`，而是把每一行读数逐条对账：

  [LX] vfs rc=0
  [LX] write rc=0 len=<ELF 文件字节数>
  [LX] exec rc=0
  [LX] pa=<hex> ph0=<hex> bytes=<n> segs=<n> sp=<hex>      （段真落进帧）
  [LX] walk ok=1 pa=<hex> ps=0000000C                      （4 KB 小页翻译）
  [LX] win cur=<n> last=<n> act=0 va=<win_base> first=<hex> entry@<hex>=<hex>
  [LX] hello from Linux ARM EABI, argc=1 argv0=self.elf    （用户态真跑了）
  [LX] uname sysname=ArkRTOS
  [LX] main-finish
  [LX] PASS pid=<n> sec=<n>
  [LX] done rc=0 waitms=<n> running=0 task=<n> bytes=<n> segs=<n> spaces=<n>
       last=<n> exit_set=1 exit=0

期望值从 `board/imx6ull_100ask/arkrtos_board_config.h` 的几何求出：
  - `win_base`   = ARKRTOS_A7_PG_WIN_BASE（0x40000000）
  - `win_size`   = ARKRTOS_A7_PG_WIN_SIZE（4 MB）
  - `sp_expected` = (win_base + win_size - ARGV_SIZE) & ~0xF
    其中 ARGV_SIZE / STACK_SIZE 不再写死：T127 起共享头 `arkrtos_elf.h` 按窗口
    几何自动伸缩（栈 = clamp((窗口/16)&~4095, 32 KB, 8 MB)、argv = clamp((栈/4)
    &~4095, 16 KB, 2 MB)；4 MB 窗口 -> 栈 256 KB / argv 64 KB，`argv_start`
    = `0x403F0000`）。门禁在这里**独立重算**同一公式（不 include 内核头，保持
    「门禁另算一份」），板级头显式定义 `ARKRTOS_ELF_STACK_SIZE`/`_ARGV_SIZE`
    时按 `#ifndef` 覆盖口优先。
  - `len_expected` = 构建产物 `$(BUILD)/linux_hello_arm.elf` 的真实字节数。

另有两份独立夹具（各自一份 ELF，挂了不遮住 hello 的读数）：
  - `linux_signal_arm.c`（`[SIG]` 前缀）：rt_sigaction / kill / handler /
    rt_sigreturn / 默认动作，21 条 check + 嵌套深度 2 + exit 138 / bysig=1；
  - `linux_compat_arm.c`（`[CMP]` 前缀，T149）：Linux ARM EABI 兼容面 102 条
    check（逐条计数 + 10 条必现锚点）—— 身份/系统信息、时钟与睡眠、
    brk/mmap2/mprotect/munmap、文件与目录（openat/statx/getdents64/dup3/
    fcntl）、管道、getrandom、错误面与档位边界（clone/futex/pselect6
    在 A7 LX 档未开开关时如实回 -ENOSYS），exit=0。

边界
----
- QEMU 是 L2 载体（`docs/验证载体分级.md`）。
- 夹具是**静态** ELF：没有动态链接、fork、mmap 真语义、ARM sigcontext；
  这些在 `docs/欠账盘点.md` 里单列，不在这一档判。`[CMP]` 夹具里的
  clone/futex/pselect6 断言验的是「未开这些子开关时回 -ENOSYS」的档位边界，
  不是它们在 A7 上可用。
- 这一档强制 `PAGING=1`：ELF 窗口 VA 只被分页后端映射；无分页时写窗口就是
  写空洞（数据中止）。`PAGING=1` 与 `MMU_PER_TASK=1` 互斥，故 MMU=0。

用法
----
    py -3 tools/qemu_a7_linux_gate.py
    py -3 tools/qemu_a7_linux_gate.py --qemu "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe"
    py -3 tools/qemu_a7_linux_gate.py --toolchain "D:/AItools/msys2/msys64/ucrt64/bin" --keep

退出码 0 = 全过；1 = 缺工具链、编译失败、读数不符、自检没抓住坏日志。
缺工具链或 QEMU 一律 FAIL，不跳过 —— 跳过会把「没验」写成「通过」。
"""

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

MAKEFILE = "example/qemu_imx6ull_ark/Makefile"
BUILD_REL = os.path.join("build", "qemu_imx6ull_ark_lx")
ELF_REL = os.path.join(BUILD_REL, "ark_imx6ull_kernel.elf")
FIXTURE_REL = os.path.join(BUILD_REL, "linux_hello_arm.elf")
SIG_FIXTURE_REL = os.path.join(BUILD_REL, "linux_signal_arm.elf")
CMP_FIXTURE_REL = os.path.join(BUILD_REL, "linux_compat_arm.elf")

BOARD_HDR = os.path.join("board", "imx6ull_100ask", "arkrtos_board_config.h")

# T127 自适应几何的钳位区间（与 kernelsrc/include/arkrtos_elf.h 的口径同源，
# 这里独立重算一份，不从内核头读宏：门禁与实现一起错才测得出来是别处的事）。
ELF_STACK_MIN = 32 * 1024
ELF_STACK_MAX = 8 * 1024 * 1024
ELF_ARGV_MIN = 16 * 1024
ELF_ARGV_MAX = 2 * 1024 * 1024
# T127 之前的旧写死值：只在自检退化样本里用来造「按旧口径算出的 sp」。
ELF_LEGACY_ARGV_SIZE = 16 * 1024

# 信号夹具的 check 条数（linux_signal_arm.c 里每个 check() 一行）。
# 少一条就是有人悄悄删了考题，宁可红也不许它过。
SIG_CHECKS = 21

# 自检用的信号夹具长度（真实构建后由 main 换成实际字节数；自检只关心「对得上」）。
SIG_FIXTURE_LEN = 69132

# 第三份夹具（linux_compat_arm.c，T149）：Linux ARM EABI 兼容面的 check 条数。
# 每条 check() 一行 `[CMP] <name> = <got> ok`；少一条就是考题被悄悄删了，
# 宁可红也不许它过。
CMP_CHECKS = 102
# 自检用的兼容面夹具长度（真实构建后由 main 换成实际字节数）。
CMP_FIXTURE_LEN = 12792

# ELF 头第一段的第一条指令的默认值（自检用）。
# 真实构建后由 ELF 首段读出第一个字覆盖
# （不把特定编译器的序言写死：升级工具链会改变写入器用指定的指令）。
ELX_FIRST_INSN = 0xE92D40F0
# 4 KB 小页的 page-size 编码（A7PG 里 PS_4K）。
PS_4K = 0x0C

DEFAULT_ARMGCC = "D:/AItools/msys2/msys64/ucrt64/bin"
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe",
    "C:/Program Files/qemu/qemu-system-arm.exe",
)

MACHINE = "mcimx6ul-evk"
CPU = "cortex-a7"
ICOUNT = "shift=3"
# 程序跑完 exit 后内核停在 task_lx 的 1 s 等待里；60 s 足够且留足余量。
RUN_SECONDS = 60

FAILURES = []


def ok(detail, tag="imx6ul-linux"):
    print("ok   %-18s %s" % (tag, detail))


def bad(detail, tag="imx6ul-linux"):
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


def _header_num(text, name):
    """从板级头里取 `#define NAME <算术表达式>` 的值；支持十六进制（0x…）。

    只允许数字 / 十六进制 / 乘 / 括号；宏别名（如 `ARKRTOS_ELF_WINDOW_BASE
    ARKRTOS_A7_PG_WIN_BASE`）会因含字母标识符而 eval 失败，返回 None —— 调用
    方应改用底层那个纯数值宏。
    """
    m = re.search(r"#define\s+%s\s+([0-9a-fA-FxXuU()*+ \t]+)" % re.escape(name),
                  text)
    if not m:
        return None
    expr = m.group(1).strip()
    expr = expr.replace("u", "").replace("U", "").replace(" ", "").replace("\t", "")
    if not expr or not re.fullmatch(r"[0-9a-fA-FxX()*+]+", expr):
        return None
    try:
        return int(eval(expr, {"__builtins__": {}}, {}))
    except Exception:
        return None


def _adapt_stack(win_size):
    """T127：用户栈 = clamp((窗口/16) & ~4095, 32 KB, 8 MB)。"""
    v = (win_size // 16) & ~0xFFF
    if v < ELF_STACK_MIN:
        return ELF_STACK_MIN
    if v > ELF_STACK_MAX:
        return ELF_STACK_MAX
    return v

def _adapt_argv(stack_size):
    """T127：argv 区 = clamp((栈/4) & ~4095, 16 KB, 2 MB)。"""
    v = (stack_size // 4) & ~0xFFF
    if v < ELF_ARGV_MIN:
        return ELF_ARGV_MIN
    if v > ELF_ARGV_MAX:
        return ELF_ARGV_MAX
    return v

def load_geometry():
    """从板级头求期望几何；取不到就返回 None（门禁直接判红，不猜）。

    T127 之后默认栈/argv 随窗口几何自动伸缩；板级头若显式给了
    ARKRTOS_ELF_STACK_SIZE / ARKRTOS_ELF_ARGV_SIZE，按 #ifndef 覆盖口优先。
    """
    path = os.path.join(ROOT, BOARD_HDR)
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            text = fh.read()
    except OSError:
        return None
    win_base = _header_num(text, "ARKRTOS_A7_PG_WIN_BASE")
    win_size = _header_num(text, "ARKRTOS_A7_PG_WIN_SIZE")
    spaces = _header_num(text, "ARKRTOS_PAGING_APPS_MAX")
    if not win_base or not win_size or not spaces:
        return None
    stack_size = _header_num(text, "ARKRTOS_ELF_STACK_SIZE")
    if not stack_size:
        stack_size = _adapt_stack(win_size)
    argv_size = _header_num(text, "ARKRTOS_ELF_ARGV_SIZE")
    if not argv_size:
        argv_size = _adapt_argv(stack_size)
    if win_size <= argv_size + stack_size:
        return None
    sp_expected = (win_base + win_size - argv_size) & ~0xF
    return {
        "win_base": win_base,
        "win_size": win_size,
        "argv_size": argv_size,
        "stack_size": stack_size,
        "sp_expected": sp_expected,
        "spaces": spaces,
    }


def _one(regex, text):
    """取恰好一个匹配组；返回 (match_or_None, 次数)。"""
    found = re.findall(regex, text)
    return (found[0] if found else None), len(found)


def _hex(s):
    return int(s, 16)


def _elf_word_at_va(path, va):
    """从 ELF32 可执行文件里读「虚拟地址 va 处的第一个 32 位字」（小
    端）。装载器把 ELF 段放进页帧后，帧首就应该是这个字。"""
    data = open(path, "rb").read()
    phoff = struct.unpack_from("<I", data, 28)[0]
    phentsize = struct.unpack_from("<H", data, 42)[0]
    phnum = struct.unpack_from("<H", data, 44)[0]
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, p_offset, p_vaddr, _p_paddr, p_filesz = struct.unpack_from(
            "<IIIII", data, off)
        if p_type == 1 and p_vaddr <= va < p_vaddr + p_filesz:
            return struct.unpack_from("<I", data, p_offset + (va - p_vaddr))[0]
    return None

def judge(text, geo, expect_len, sig_len=None, cmp_len=None):
    """判串口文本。返回问题列表（空 = 全中）。被自检复用。

    expect_len 为夹具 ELF 的真实字节数（自检用固定值）；sig_len / cmp_len
    同理，分别是信号夹具与兼容面夹具（T149）的字节数。
    """
    problems = []

    if geo is None:
        problems.append("板级几何取不到（%s 里的窗口宏没解析出来）" % BOARD_HDR)
        return problems

    if "[ark] mcimx6ul-evk cortex-a7 bring-up" not in text:
        problems.append("缺内核 bring-up 横幅（镜像没跑到 main）")

    if "[A7 FATAL]" in text:
        m = re.search(r"\[A7 FATAL\][^\n]*", text)
        problems.append("出现致命异常：%s" % (m.group(0)[:120] if m else "[A7 FATAL]"))
    if re.search(r"\[A7 FAULT\]", text):
        m = re.search(r"\[A7 FAULT\][^\n]*", text)
        problems.append("出现用户态故障（故障恢复路径被触发）：%s"
                        % (m.group(0)[:120] if m else "[A7 FAULT]"))
    if "[STK]" in text:
        problems.append("栈守卫报警（[STK]）：上下文栈余量不足")

    # --- 1) vfs ---
    m, n = _one(r"\[LX\] vfs rc=(-?\d+)", text)
    if n != 1:
        problems.append("`[LX] vfs` 行数 %d != 1（探针没跑或跑了两次）" % n)
    elif int(m) != 0:
        problems.append("[LX] vfs rc=%s != 0（命名空间没站起来）" % m)

    # --- 2) write ---
    m, n = _one(r"\[LX\] write rc=(-?\d+) len=(\d+)", text)
    if n != 1:
        problems.append("`[LX] write` 行数 %d != 1" % n)
    else:
        rc, ln = int(m[0]), int(m[1])
        if rc != 0:
            problems.append("[LX] write rc=%d != 0（夹具没写进 ramfs）" % rc)
        if expect_len is not None and ln != expect_len:
            problems.append("[LX] write len=%d != %d（ramfs 写截断或夹具变了："
                            "历史坑是 pos/size 16 位在 64 KB 处截断）"
                            % (ln, expect_len))

    # --- 3) exec ---
    m, n = _one(r"\[LX\] exec rc=(-?\d+)", text)
    if n != 1:
        problems.append("`[LX] exec` 行数 %d != 1" % n)
    elif int(m) != 0:
        problems.append("[LX] exec rc=%s != 0（按路径装载失败）" % m)

    # --- 4) 段落进帧 ---
    m, n = _one(r"\[LX\] pa=([0-9A-Fa-f]+) ph0=([0-9A-Fa-f]+) "
                r"ph56c=([0-9A-Fa-f]+) bytes=(\d+) segs=(\d+) "
                r"sp=([0-9A-Fa-f]+)", text)
    if n != 1:
        problems.append("`[LX] pa/.../sp` 行数 %d != 1" % n)
    else:
        fpa = _hex(m[0])
        ph0 = _hex(m[1])
        nbytes = int(m[3])
        nsegs = int(m[4])
        sp = _hex(m[5])
        if fpa == 0:
            problems.append("[LX] pa=0（绑定空间没拿到帧）")
        if ph0 != ELX_FIRST_INSN:
            problems.append("[LX] ph0=0x%08X != 0x%08X（帧首不是 ELF 第一条指令："
                            "镜像没真的落到帧里）" % (ph0, ELX_FIRST_INSN))
        if nbytes <= 0:
            problems.append("[LX] bytes=0（装载器没报告装载字节数）")
        if nsegs < 1:
            problems.append("[LX] segs=%d < 1（没有可装载段）" % nsegs)
        if sp != geo["sp_expected"]:
            problems.append("[LX] sp=0x%08X != 0x%08X（用户初始 sp != argv_start："
                            "窗口布局或 ARGV/STACK 尺寸不对；窗口 0x%X 下按 T127 "
                            "口径 argv=0x%X stack=0x%X）"
                            % (sp, geo["sp_expected"], geo["win_size"],
                               geo["argv_size"], geo["stack_size"]))

    # --- 5) 4 KB 小页翻译 ---
    m, n = _one(r"\[LX\] walk ok=(\d+) pa=([0-9A-Fa-f]+) ps=([0-9A-Fa-f]+)", text)
    if n != 1:
        problems.append("`[LX] walk` 行数 %d != 1" % n)
    else:
        wok = int(m[0])
        wps = _hex(m[2])
        if wok != 1:
            problems.append("[LX] walk ok=0（窗口 VA 查不到翻译）")
        if wps != PS_4K:
            problems.append("[LX] walk ps=0x%X != 0x%X（不是 4 KB 小页："
                            "TEX 位或页大小编码错了）" % (wps, PS_4K))

    # --- 6) 窗口读数 ---
    m, n = _one(r"\[LX\] win cur=(\d+) last=(\d+) act=(-?\d+) va=([0-9A-Fa-f]+) "
                r"first=([0-9A-Fa-f]+) entry@([0-9A-Fa-f]+)=([0-9A-Fa-f]+)", text)
    if n != 1:
        problems.append("`[LX] win` 行数 %d != 1" % n)
    else:
        act = int(m[2])
        va = _hex(m[3])
        first = _hex(m[4])
        entry_f = _hex(m[6])
        if act != 0:
            problems.append("[LX] win act=%d != 0（装载空间激活失败）" % act)
        if va != geo["win_base"]:
            problems.append("[LX] win va=0x%08X != 0x%08X（窗口 VA 与板级几何不符）"
                            % (va, geo["win_base"]))
        if first == 0:
            problems.append("[LX] win first=0（切到装载空间后窗口首字为 0）")
        if entry_f == 0:
            problems.append("[LX] win entry@=0（入口 VA 在窗口里的取指读数为 0）")

    # --- 7) 用户态真跑了 ---
    if "[LX] hello from Linux ARM EABI, argc=1 argv0=self.elf" not in text:
        m = re.search(r"\[LX\] hello[^\n]*", text)
        problems.append("用户态 hello 行缺失或参数不符（期望 argc=1 argv0=self.elf）：%s"
                        % (repr(m.group(0)[:100]) if m else "缺 hello 行"))

    m, n = _one(r"\[LX\] uname sysname=(\S+)", text)
    if n != 1:
        problems.append("`[LX] uname` 行数 %d != 1（uname 系统调用没通）" % n)
    elif m != "ArkRTOS":
        problems.append("[LX] uname sysname=%s != ArkRTOS" % m)

    if "[LX] main-finish" not in text:
        problems.append("缺 `[LX] main-finish`（用户程序没走完主流程）")

    m, n = _one(r"\[LX\] PASS pid=(\d+) sec=(\d+)", text)
    if n != 1:
        problems.append("`[LX] PASS` 行数 %d != 1（程序未全绿或重复）" % n)
    elif int(m[0]) <= 0:
        problems.append("[LX] PASS pid=%s <= 0（getpid 没返回真号）" % m[0])

    # --- 8) 退出与回收 ---
    m, n = _one(r"\[LX\] done rc=(-?\d+) waitms=(\d+) running=(\d+) task=(\d+) "
                r"bytes=(\d+) segs=(\d+) spaces=(\d+) last=(-?\d+) "
                r"exit_set=(\d+) exit=(-?\d+)", text)
    if n != 1:
        problems.append("`[LX] done` 行数 %d != 1" % n)
    else:
        rc, running, task = int(m[0]), int(m[2]), int(m[3])
        nsegs, spaces = int(m[5]), int(m[6])
        exit_set, exit_code = int(m[8]), int(m[9])
        if rc != 0:
            problems.append("[LX] done rc=%d != 0（探针返回非零）" % rc)
        if running != 0:
            problems.append("[LX] done running=%d != 0（程序没退出，内核在超时后"
                            "放弃等待）" % running)
        if task <= 0:
            problems.append("[LX] done task=%d <= 0（没记录到任务号）" % task)
        if nsegs < 1:
            problems.append("[LX] done segs=%d < 1" % nsegs)
        if spaces < 1:
            problems.append("[LX] done spaces=%d < 1（没有空间）" % spaces)
        if exit_set != 1:
            problems.append("[LX] done exit_set=0（退出码没被回收：任务死后那次"
                            "观察没落进 s_elf_info）")
        if exit_code != 0:
            problems.append("[LX] done exit=%d != 0（程序退出码非 0）" % exit_code)

    # --- 9) 信号夹具（第二份 ELF）：rt_sigaction -> kill -> handler -> sigreturn ---
    # 这一段判的是**端口面**，不是兼容层：帧铺在用户栈上、handler 经异常返回
    # 进去、`bx lr` 落到 restorer 的 `svc #0`、rt_sigreturn 把整帧装回去。
    # 宿主用例只能读字节，这一跳只有真 CPU 能验。
    if sig_len is None:
        problems.append("信号夹具长度未提供（调用方漏传 sig_len）")
    else:
        m, n = _one(r"\[SIG\] write rc=(-?\d+) len=(\d+)", text)
        if n != 1:
            problems.append("`[SIG] write` 行数 %d != 1（信号夹具没写进 ramfs）" % n)
        else:
            if int(m[0]) != 0:
                problems.append("[SIG] write rc=%s != 0" % m[0])
            if int(m[1]) != sig_len:
                problems.append("[SIG] write len=%s != %d（信号夹具被截断或变了）"
                                % (m[1], sig_len))

        m, n = _one(r"\[SIG\] exec rc=(-?\d+)", text)
        if n != 1:
            problems.append("`[SIG] exec` 行数 %d != 1" % n)
        elif int(m) != 0:
            problems.append("[SIG] exec rc=%s != 0" % m)

        if "[SIG] start on Linux ARM EABI" not in text:
            problems.append("缺 `[SIG] start on Linux ARM EABI`（第二份夹具没跑起来）")

        n_ok = len(re.findall(r"^\[SIG\] [^\n]* ok$", text, re.M))
        if n_ok != SIG_CHECKS:
            problems.append("[SIG] ok 行数 %d != %d（夹具的判据少了或没全过）"
                            % (n_ok, SIG_CHECKS))
        if re.search(r"^\[SIG\] [^\n]*FAIL", text, re.M) is not None:
            mf = re.search(r"^\[SIG\] [^\n]*FAIL[^\n]*", text, re.M)
            problems.append("信号夹具报了 FAIL：%s" % mf.group(0)[:100])

        m, n = _one(r"\[SIG\] PASS pid=(\d+) depth=(\d+)", text)
        if n != 1:
            problems.append("`[SIG] PASS` 行数 %d != 1（信号夹具未全绿或重复）" % n)
        else:
            if int(m[0]) <= 0:
                problems.append("[SIG] PASS pid=%s <= 0" % m[0])
            if int(m[1]) != 2:
                problems.append("[SIG] PASS depth=%s != 2（handler 里再投递没有嵌套："
                                "内核没有在系统调用返回前投递，或屏蔽字没按期望维护）"
                                % m[1])

        if "[SIG] default action -> terminate" not in text:
            problems.append("缺 `[SIG] default action -> terminate`")

        # 两个读数必须同时在：exit=138 是 shell 口径（128+SIGUSR1），
        # bysig=1 是 wait4 口径（WIFSIGNALED）。只有一个说明内核把「被信号
        # 打死」和「自己 exit(138)」混成了同一件事。
        m, n = _one(r"\[SIG\] done waitms=(\d+) running=(\d+) task=(\d+) "
                    r"exit_set=(\d+) exit=(-?\d+) bysig=(\d+)", text)
        if n != 1:
            problems.append("`[SIG] done` 行数 %d != 1" % n)
        else:
            if int(m[1]) != 0:
                problems.append("[SIG] done running=%s != 0（信号夹具没退出）" % m[1])
            if int(m[2]) <= 0:
                problems.append("[SIG] done task=%s <= 0" % m[2])
            if int(m[3]) != 1:
                problems.append("[SIG] done exit_set=0（信号夹具的退出码没被回收）")
            if int(m[4]) != 138:
                problems.append("[SIG] done exit=%s != 138（默认动作应记 128+10）" % m[4])
            if int(m[5]) != 1:
                problems.append("[SIG] done bysig=%s != 1（默认动作没记「被信号杀死」，"
                                "wait4 会把它报成 WIFEXITED）" % m[5])

    # --- 10) 兼容面夹具（第三份 ELF，T149）：身份/系统信息、时钟与睡眠、
    # brk/mmap2/mprotect、文件/目录、管道、随机、错误面与档位边界。
    # 逐条计数 + 锚点 + 坏样本自检三重对账。
    if cmp_len is None:
        problems.append("兼容面夹具长度未提供（调用方漏传 cmp_len）")
    else:
        m, n = _one(r"\[CMP\] write rc=(-?\d+) len=(\d+)", text)
        if n != 1:
            problems.append("`[CMP] write` 行数 %d != 1（兼容面夹具没写进 ramfs）" % n)
        else:
            if int(m[0]) != 0:
                problems.append("[CMP] write rc=%s != 0" % m[0])
            if int(m[1]) != cmp_len:
                problems.append("[CMP] write len=%s != %d（兼容面夹具被截断或变了）"
                                % (m[1], cmp_len))

        m, n = _one(r"\[CMP\] exec rc=(-?\d+)", text)
        if n != 1:
            problems.append("`[CMP] exec` 行数 %d != 1" % n)
        elif int(m) != 0:
            problems.append("[CMP] exec rc=%s != 0" % m)

        if "[CMP] start on Linux ARM EABI" not in text:
            problems.append("缺 `[CMP] start on Linux ARM EABI`（第三份夹具没跑起来）")

        n_ok = len(re.findall(r"^\[CMP\] [^\n]* = -?\d+ ok$", text, re.M))
        if n_ok != CMP_CHECKS:
            problems.append("[CMP] ok 行数 %d != %d（兼容面夹具的判据少了或没全过）"
                            % (n_ok, CMP_CHECKS))
        if re.search(r"^\[CMP\] [^\n]*FAIL", text, re.M) is not None:
            mf = re.search(r"^\[CMP\] [^\n]*FAIL[^\n]*", text, re.M)
            problems.append("兼容面夹具报了 FAIL：%s" % mf.group(0)[:100])

        # 逐条锚点：只比总条数时「少一条 A、多一条 B」仍能凑出同一个数。
        for line in (
            "[CMP] uname sysname is ArkRTOS = 1 ok",
            "[CMP] uname machine is armv7l = 1 ok",
            "[CMP] read content matches = 1 ok",
            "[CMP] statx size == 4 = 4 ok",
            "[CMP] getdents sees ca and cb = 1 ok",
            "[CMP] pipe content matches = 1 ok",
            "[CMP] unknown nr 9999 == -ENOSYS = -38 ok",
            "[CMP] clone (fork tier off) == -ENOSYS = -38 ok",
            "[CMP] futex (futex tier off) == -ENOSYS = -38 ok",
            "[CMP] pselect6 (select tier off) == -ENOSYS = -38 ok",
        ):
            if len(re.findall("^" + re.escape(line) + "$", text, re.M)) != 1:
                problems.append("缺 `%s`（兼容面锚点，逐条校验）" % line)

        m, n = _one(r"\[CMP\] PASS compat checks all ok", text)
        if n != 1:
            problems.append("`[CMP] PASS` 行数 %d != 1（兼容面夹具未全绿或重复）" % n)

        m, n = _one(r"\[CMP\] done waitms=(\d+) running=(\d+) task=(\d+) "
                    r"exit_set=(\d+) exit=(-?\d+)", text)
        if n != 1:
            problems.append("`[CMP] done` 行数 %d != 1" % n)
        else:
            if int(m[1]) != 0:
                problems.append("[CMP] done running=%s != 0（兼容面夹具没退出）" % m[1])
            if int(m[2]) <= 0:
                problems.append("[CMP] done task=%s <= 0" % m[2])
            if int(m[3]) != 1:
                problems.append("[CMP] done exit_set=0（兼容面夹具的退出码没被回收）")
            if int(m[4]) != 0:
                problems.append("[CMP] done exit=%s != 0（兼容面夹具退出码非 0）" % m[4])

    return problems


def _synthetic(geo, expect_len, **kw):
    """造一份串口文本；默认全绿，kw 用来注入单点退化。"""
    g = geo
    vfs_rc = kw.get("vfs_rc", 0)
    n_vfs = kw.get("n_vfs", 1)
    write_rc = kw.get("write_rc", 0)
    write_len = kw.get("write_len", expect_len)
    exec_rc = kw.get("exec_rc", 0)
    pa = kw.get("pa", "89000000")
    ph0 = kw.get("ph0", "%08X" % ELX_FIRST_INSN)
    nbytes = kw.get("bytes", 1728)
    nsegs = kw.get("segs", 1)
    sp = kw.get("sp", "%08X" % g["sp_expected"])
    walk_ok = kw.get("walk_ok", 1)
    wps = kw.get("wps", "%08X" % PS_4K)
    act = kw.get("act", 0)
    va = kw.get("va", "%08X" % g["win_base"])
    first = kw.get("first", "%08X" % ELX_FIRST_INSN)
    entry = kw.get("entry", "400005A0")
    entry_word = kw.get("entry_word", "E59D0000")
    hello = kw.get("hello", "[LX] hello from Linux ARM EABI, argc=1 argv0=self.elf")
    uname = kw.get("uname", "ArkRTOS")
    n_uname = kw.get("n_uname", 1)
    main_finish = kw.get("main_finish", True)
    n_pass = kw.get("n_pass", 1)
    pass_pid = kw.get("pass_pid", 9)
    done_rc = kw.get("done_rc", 0)
    running = kw.get("running", 0)
    done_task = kw.get("done_task", 9)
    done_segs = kw.get("done_segs", 1)
    done_spaces = kw.get("done_spaces", g["spaces"])
    exit_set = kw.get("exit_set", 1)
    exit_code = kw.get("exit_code", 0)
    n_done = kw.get("n_done", 1)
    fatal = kw.get("fatal", False)
    fault = kw.get("fault", False)
    stk = kw.get("stk", False)
    banner = kw.get("banner", True)
    # 信号夹具（第二份 ELF）
    sig_len = kw.get("sig_len", SIG_FIXTURE_LEN)
    sig_write_rc = kw.get("sig_write_rc", 0)
    sig_exec_rc = kw.get("sig_exec_rc", 0)
    n_sig_start = kw.get("n_sig_start", 1)
    n_sig_ok = kw.get("n_sig_ok", SIG_CHECKS)
    sig_fail = kw.get("sig_fail", False)
    n_sig_pass = kw.get("n_sig_pass", 1)
    sig_pass_pid = kw.get("sig_pass_pid", 9)
    sig_depth = kw.get("sig_depth", 2)
    n_sig_term = kw.get("n_sig_term", 1)
    n_sig_done = kw.get("n_sig_done", 1)
    sig_running = kw.get("sig_running", 0)
    sig_task = kw.get("sig_task", 9)
    sig_exit_set = kw.get("sig_exit_set", 1)
    sig_exit = kw.get("sig_exit", 138)
    sig_bysig = kw.get("sig_bysig", 1)
    # 兼容面夹具（第三份 ELF，T149）
    cmp_len = kw.get("cmp_len", CMP_FIXTURE_LEN)
    cmp_write_rc = kw.get("cmp_write_rc", 0)
    cmp_exec_rc = kw.get("cmp_exec_rc", 0)
    n_cmp_start = kw.get("n_cmp_start", 1)
    n_cmp_ok = kw.get("n_cmp_ok", CMP_CHECKS)
    cmp_fail = kw.get("cmp_fail", False)
    n_cmp_pass = kw.get("n_cmp_pass", 1)
    n_cmp_done = kw.get("n_cmp_done", 1)
    cmp_running = kw.get("cmp_running", 0)
    cmp_task = kw.get("cmp_task", 9)
    cmp_exit_set = kw.get("cmp_exit_set", 1)
    cmp_exit = kw.get("cmp_exit", 0)
    cmp_machine = kw.get("cmp_machine", "armv7l")

    lines = []
    if banner:
        lines.append("[ark] mcimx6ul-evk cortex-a7 bring-up")
    lines.append("[ark] task_a=1 task_b=2 task_u=3 task_f=4 task_lx=7 "
                 "sem=19922944 sysclk=62500000 tick_us=500")
    for _ in range(n_vfs):
        lines.append("[LX] vfs rc=%d" % vfs_rc)
    lines.append("[LX] write rc=%d len=%d" % (write_rc, write_len))
    lines.append("[LX] exec rc=%d" % exec_rc)
    lines.append("[LX] pa=%s ph0=%s ph56c=E3530000 bytes=%d segs=%d sp=%s"
                 % (pa, ph0, nbytes, nsegs, sp))
    lines.append("[LX] walk ok=%d pa=00089000 ps=%s" % (walk_ok, wps))
    lines.append("[LX] win cur=0 last=0 act=%d va=%s first=%s entry@%s=%s"
                 % (act, va, first, entry, entry_word))
    lines.append(hello)
    for _ in range(n_uname):
        lines.append("[LX] uname sysname=%s" % uname)
    if main_finish:
        lines.append("[LX] main-finish")
    for _ in range(n_pass):
        lines.append("[LX] PASS pid=%d sec=0" % pass_pid)
    for _ in range(n_done):
        lines.append("[LX] done rc=%d waitms=50 running=%d task=%d bytes=%d "
                     "segs=%d spaces=%d last=0 exit_set=%d exit=%d"
                     % (done_rc, running, done_task, nbytes, done_segs,
                        done_spaces, exit_set, exit_code))
    if fault:
        lines.append("[A7 FAULT] task=9 kind=3 pc=0x60000010 psr=0x60000010 "
                     "lr=0x0000000f usp=0x403fc000 fsr=0x0000000d far=0x60000010")
    if fatal:
        lines.append("[A7 FATAL] dabt pc=0x8000AD8C psr=0x60000113 "
                     "lr=0x8000AD88 r0=0x00000000 depth=1")
    if stk:
        lines.append("[STK] context stack low margin low=0x80204b18 margin=12B")
    # 信号夹具：start -> N 条 ok -> PASS -> 默认动作 -> done
    lines.append("[SIG] write rc=%d len=%d" % (sig_write_rc, sig_len))
    lines.append("[SIG] exec rc=%d" % sig_exec_rc)
    for _ in range(n_sig_start):
        lines.append("[SIG] start on Linux ARM EABI")
    for _ in range(n_sig_ok):
        lines.append("[SIG] check-%d = 0 ok" % _)
    if sig_fail:
        lines.append("[SIG] check-x = 1 FAIL (want 0)")
    for _ in range(n_sig_pass):
        lines.append("[SIG] PASS pid=%d depth=%d" % (sig_pass_pid, sig_depth))
    for _ in range(n_sig_term):
        lines.append("[SIG] default action -> terminate")
    for _ in range(n_sig_done):
        lines.append("[SIG] done waitms=0 running=%d task=%d exit_set=%d "
                     "exit=%d bysig=%d" % (sig_running, sig_task, sig_exit_set,
                                           sig_exit, sig_bysig))
    # 兼容面夹具：write -> start -> 锚点 + 其余 check -> PASS -> done
    lines.append("[CMP] write rc=%d len=%d" % (cmp_write_rc, cmp_len))
    lines.append("[CMP] exec rc=%d" % cmp_exec_rc)
    for _ in range(n_cmp_start):
        lines.append("[CMP] start on Linux ARM EABI")
    anchors = [
        "uname sysname is ArkRTOS = 1 ok",
        "uname machine is %s = 1 ok" % cmp_machine,
        "read content matches = 1 ok",
        "statx size == 4 = 4 ok",
        "getdents sees ca and cb = 1 ok",
        "pipe content matches = 1 ok",
        "unknown nr 9999 == -ENOSYS = -38 ok",
        "clone (fork tier off) == -ENOSYS = -38 ok",
        "futex (futex tier off) == -ENOSYS = -38 ok",
        "pselect6 (select tier off) == -ENOSYS = -38 ok",
    ]
    for i in range(n_cmp_ok):
        if i < len(anchors):
            lines.append("[CMP] " + anchors[i])
        else:
            lines.append("[CMP] check-%d = 1 ok" % i)
    if cmp_fail:
        lines.append("[CMP] check-x = 1 FAIL (want 0)")
    for _ in range(n_cmp_pass):
        lines.append("[CMP] PASS compat checks all ok")
    for _ in range(n_cmp_done):
        lines.append("[CMP] done waitms=50 running=%d task=%d exit_set=%d exit=%d"
                     % (cmp_running, cmp_task, cmp_exit_set, cmp_exit))
    return "\n".join(lines) + "\n"


def self_check():
    """判定函数必须能抓住每一类退化；写松了这里先红。"""
    geo = load_geometry()
    if geo is None:
        bad("self-check: 板级几何取不到（%s）" % BOARD_HDR)
        return False
    expect_len = 67712

    good = _synthetic(geo, expect_len)
    if judge(good, geo, expect_len, SIG_FIXTURE_LEN, CMP_FIXTURE_LEN):
        bad("self-check: 好日志被判 FAIL，判定写反了（%s）"
            % "; ".join(judge(good, geo, expect_len, SIG_FIXTURE_LEN,
                              CMP_FIXTURE_LEN)))
        return False

    cases = [
        ("缺 bring-up 横幅", _synthetic(geo, expect_len, banner=False)),
        ("vfs 探针没跑", _synthetic(geo, expect_len, n_vfs=0)),
        ("vfs 失败", _synthetic(geo, expect_len, vfs_rc=-2)),
        ("write 失败", _synthetic(geo, expect_len, write_rc=-5)),
        ("write 长度被截断", _synthetic(geo, expect_len, write_len=65536)),
        ("exec 失败", _synthetic(geo, expect_len, exec_rc=-1)),
        ("绑定空间没拿到帧", _synthetic(geo, expect_len, pa="00000000")),
        ("帧首不是 ELF 首指令", _synthetic(geo, expect_len, ph0="00000000")),
        ("装载字节数为 0", _synthetic(geo, expect_len, bytes=0)),
        ("没有可装载段", _synthetic(geo, expect_len, segs=0)),
        ("用户 sp 按旧写死 16 KB argv 算（T127 前口径）",
         _synthetic(geo, expect_len,
                    sp="%08X" % ((geo["win_base"] + geo["win_size"]
                                 - ELF_LEGACY_ARGV_SIZE) & ~0xF))),
        ("窗口查不到翻译", _synthetic(geo, expect_len, walk_ok=0)),
        ("不是 4 KB 小页", _synthetic(geo, expect_len, wps="0000000A")),
        ("装载空间激活失败", _synthetic(geo, expect_len, act=-1)),
        ("窗口 VA 不符", _synthetic(geo, expect_len, va="80000000")),
        ("窗口首字为 0", _synthetic(geo, expect_len, first="00000000")),
        ("入口取指为 0", _synthetic(geo, expect_len, entry_word="00000000")),
        ("hello 参数不符", _synthetic(geo, expect_len,
                                      hello="[LX] hello from Linux ARM EABI, argc=0")),
        ("缺 hello 行", _synthetic(geo, expect_len, hello="[LX] nope")),
        ("uname 没通", _synthetic(geo, expect_len, n_uname=0)),
        ("uname 名字不对", _synthetic(geo, expect_len, uname="Linux")),
        ("缺 main-finish", _synthetic(geo, expect_len, main_finish=False)),
        ("PASS 没出现", _synthetic(geo, expect_len, n_pass=0)),
        ("PASS pid 为 0", _synthetic(geo, expect_len, pass_pid=0)),
        ("PASS 重复", _synthetic(geo, expect_len, n_pass=2)),
        ("done rc 非 0", _synthetic(geo, expect_len, done_rc=-3)),
        ("程序没退出", _synthetic(geo, expect_len, running=1)),
        ("done task 为 0", _synthetic(geo, expect_len, done_task=0)),
        ("done spaces 为 0", _synthetic(geo, expect_len, done_spaces=0)),
        ("退出码没回收", _synthetic(geo, expect_len, exit_set=0)),
        ("退出码非 0", _synthetic(geo, expect_len, exit_code=3)),
        ("done 重复", _synthetic(geo, expect_len, n_done=2)),
        ("用户态故障循环", _synthetic(geo, expect_len, fault=True)),
        ("出现致命异常", _synthetic(geo, expect_len, fatal=True)),
        ("栈守卫报警", _synthetic(geo, expect_len, stk=True)),
        ("缺信号夹具块", _synthetic(geo, expect_len, n_sig_start=0)),
        ("信号夹具写失败", _synthetic(geo, expect_len, sig_write_rc=-5)),
        ("信号夹具写截断", _synthetic(geo, expect_len, sig_len=65536)),
        ("信号夹具装载失败", _synthetic(geo, expect_len, sig_exec_rc=-1)),
        ("信号 check 少一条", _synthetic(geo, expect_len, n_sig_ok=SIG_CHECKS - 1)),
        ("信号 check 报 FAIL", _synthetic(geo, expect_len, sig_fail=True)),
        ("信号没有嵌套", _synthetic(geo, expect_len, sig_depth=1)),
        ("缺默认动作行", _synthetic(geo, expect_len, n_sig_term=0)),
        ("信号夹具没退出", _synthetic(geo, expect_len, sig_running=1)),
        ("信号退出码没回收", _synthetic(geo, expect_len, sig_exit_set=0)),
        ("信号退出码不是 138", _synthetic(geo, expect_len, sig_exit=10)),
        ("没记「被信号杀死」", _synthetic(geo, expect_len, sig_bysig=0)),
        ("缺兼容面夹具块", _synthetic(geo, expect_len, n_cmp_start=0)),
        ("兼容面夹具写失败", _synthetic(geo, expect_len, cmp_write_rc=-5)),
        ("兼容面夹具写截断", _synthetic(geo, expect_len, cmp_len=65536)),
        ("兼容面夹具装载失败", _synthetic(geo, expect_len, cmp_exec_rc=-1)),
        ("兼容面 check 少一条", _synthetic(geo, expect_len, n_cmp_ok=CMP_CHECKS - 1)),
        ("兼容面 check 报 FAIL", _synthetic(geo, expect_len, cmp_fail=True)),
        ("缺兼容面 PASS", _synthetic(geo, expect_len, n_cmp_pass=0)),
        ("兼容面夹具没退出", _synthetic(geo, expect_len, cmp_running=1)),
        ("兼容面退出码没回收", _synthetic(geo, expect_len, cmp_exit_set=0)),
        ("兼容面退出码非 0", _synthetic(geo, expect_len, cmp_exit=1)),
        ("兼容面机器名锚点被改", _synthetic(geo, expect_len, cmp_machine="armv6l")),
    ]
    caught = sum(1 for _, text in cases
                 if judge(text, geo, expect_len, SIG_FIXTURE_LEN, CMP_FIXTURE_LEN))
    if caught != len(cases):
        missing = [n for n, text in cases
                   if not judge(text, geo, expect_len, SIG_FIXTURE_LEN,
                                CMP_FIXTURE_LEN)]
        bad("self-check: 只抓住 %d/%d 类退化，漏：%s"
            % (caught, len(cases), ", ".join(missing)))
        return False
    return True


def build(toolchain, outdir):
    env = dict(os.environ)
    env["TOOLCHAIN"] = toolchain
    # make 的命令行参数必须是正斜杠：sh 里反斜杠会被当转义符。
    args = ["make", "-f", MAKEFILE, "PRIV=1", "PAGING=1", "LX=1",
            "BUILD=" + BUILD_REL.replace(os.sep, "/"),
            "TMP=D:\\AItools\\tmp", "TEMP=D:\\AItools\\tmp", "TMPDIR=D:\\AItools\\tmp"]
    r = subprocess.run(args, cwd=ROOT, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1800)
    if r.returncode != 0:
        bad("build failed: %s" % r.stdout.decode("utf-8", "replace")[-500:])
        return None, None, None, None
    elf = os.path.join(ROOT, ELF_REL)
    fixture = os.path.join(ROOT, FIXTURE_REL)
    if not os.path.isfile(elf):
        bad("build 没产出 %s" % ELF_REL)
        return None, None, None, None
    if not os.path.isfile(fixture):
        bad("build 没产出夹具 %s" % FIXTURE_REL)
        return None, None, None, None
    expect_len = os.path.getsize(fixture)
    sig_fixture = os.path.join(ROOT, SIG_FIXTURE_REL)
    if not os.path.isfile(sig_fixture):
        bad("build 没产出信号夹具 %s" % SIG_FIXTURE_REL)
        return None, None, None, None
    expect_sig_len = os.path.getsize(sig_fixture)
    cmp_fixture = os.path.join(ROOT, CMP_FIXTURE_REL)
    if not os.path.isfile(cmp_fixture):
        bad("build 没产出兼容面夹具 %s" % CMP_FIXTURE_REL)
        return None, None, None, None
    expect_cmp_len = os.path.getsize(cmp_fixture)
    # -kernel 只吃裸文件名：含中文的绝对路径 QEMU 打不开，所以拷进临时目录跑。
    name = "ark_imx6ull_kernel_lx.elf"
    dst = os.path.join(outdir, name)
    shutil.copyfile(elf, dst)
    return dst, expect_len, expect_sig_len, expect_cmp_len


def _norm(raw):
    """串口是 CRLF：判据里有 `ok$` 这类行尾锚点，先归一成 LF。
    （Windows 上 QEMU 的 stdio 串口逐行发 \r\n，不归一化会让 `ok$` 全部失配。）"""
    txt = raw.decode("utf-8", "replace") if isinstance(raw, bytes) else str(raw)
    return txt.replace("\r\n", "\n").replace("\r", "\n")

def run_qemu(qemu, outdir, elfname="ark_imx6ull_kernel_lx.elf"):
    try:
        r = subprocess.run([qemu, "-M", MACHINE, "-m", "512M",
                            "-display", "none", "-icount", ICOUNT,
                            "-serial", "stdio", "-kernel", elfname],
                           cwd=outdir, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=RUN_SECONDS)
        return _norm(r.stdout)
    except subprocess.TimeoutExpired as exc:
        # 内核是无限循环，超时是正常路径；收下它已经吐出来的部分。
        raw = exc.output or b""
        return _norm(raw) if isinstance(raw, bytes) else _norm(str(raw))


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--toolchain", default=DEFAULT_ARMGCC)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)

    if not self_check():
        print("\nQEMU-A7-LINUX-GATE FAIL (parser self-check)")
        return 1

    geo = load_geometry()
    if geo is None:
        bad("板级几何取不到（%s）" % BOARD_HDR)
        print("\nQEMU-A7-LINUX-GATE FAIL (board geometry)")
        return 1

    qemu = find_qemu(args.qemu)
    toolchain = find_gcc(args.toolchain)
    if not qemu:
        bad("qemu-system-arm not found (tried %s)" % ", ".join(QEMU_CANDIDATES))
    if not toolchain:
        bad("arm-none-eabi-gcc not found (tried %s)" % args.toolchain)
    if FAILURES:
        print("\nQEMU-A7-LINUX-GATE FAIL (toolchain missing)")
        return 1

    outdir = tempfile.mkdtemp(prefix="imx6ul_a7_linux_")
    try:
        elf, expect_len, expect_sig_len, expect_cmp_len = build(toolchain, outdir)
        if not elf:
            print("\nQEMU-A7-LINUX-GATE FAIL (build)")
            return 1
        # 框首寄存三字符取自朴次真实编出的夹具（不再硬编码指令的指纹）。
        global ELX_FIRST_INSN
        fw = _elf_word_at_va(os.path.join(ROOT, FIXTURE_REL), geo["win_base"])
        if fw is None:
            bad("夹具 ELF 找不到窗口首段（win_base=0x%08X）" % geo["win_base"])
            print("\nQEMU-A7-LINUX-GATE FAIL (fixture)")
            return 1
        ELX_FIRST_INSN = fw
        txt = run_qemu(qemu, outdir)
        problems = judge(txt, geo, expect_len, expect_sig_len, expect_cmp_len)
        if problems:
            bad("serial reading: %s | got: %r"
                % ("; ".join(problems), txt[-800:]))
            print("\nQEMU-A7-LINUX-GATE FAIL (reading)")
            return 1
        ok("ELF exec (len=%d) -> bind space -> user-mode svc (hello/uname/PASS) "
           "-> exit reclaimed (exit=0), win VA=0x%08X sp=0x%08X 4K-page walk ok; "
           "signal fixture (len=%d): %d checks + nested depth 2 + default action "
           "(exit=138, bysig=1); compat fixture (len=%d): %d checks "
           "(identity/time/memory/files/dirs/pipe/random/errors + tier boundary) "
           "exit=0 on %s"
           % (expect_len, geo["win_base"], geo["sp_expected"], expect_sig_len,
              SIG_CHECKS, expect_cmp_len, CMP_CHECKS, MACHINE))
    finally:
        if args.keep:
            print("run dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    print("QEMU-A7-LINUX-GATE OK (Linux ELF ABI end-to-end on %s)" % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
