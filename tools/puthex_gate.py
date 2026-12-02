#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""板级十六进制出口门禁：八块板同一份契约，且同一份可执行行为

为什么需要它
------------
`arkrtos_board_puthex()` 是板级 HAL 的出口之一（控制台读数的地址/掩码/
错误码都走它）。历史上八块板写了三种：

  * `qemu_loongarch64` / `qemu_loongarch32` / `qemu_riscv32`：`puts("0x")` + 小写表；
  * `imx6ull_100ask` / `qemu_mps2_an386`：**无** 0x 前缀 + 大写表（注释还写着
    「与其它 QEMU 板级同一约定」——事实相反）；
  * `stm32f401` / `stm32f427` / `stm32h743`：**没有实现**（链接期才发现）。

三种写法意味着同一行读数在不同板子上长得不一样，而门禁判据是按行首解析
的：换个板子就要改判据，这正是「多架构 RTOS」最不该有的耦合。契约现在钉
死在 `arkrtos_hal.h`：**"0x" + 8 位定宽小写十六进制，不抑制前导零**。

四条判据
--------
  A. 静态：八个 board/*/arkrtos_board.c 里都有 `arkrtos_board_puthex()`，
     且函数体不含大写表、不含前导零抑制（`started`），循环是
     `for(shift = 28; shift >= 0; shift -= 4)`，先 `puts("0x")`。
  B. 行为：把每块板的**真实函数体**从源码里切出来，配 `putc/puts` 桩编到
     宿主上真跑，对 0 / 1 / 0xABCDEF12 / 0xFFFFFFFF / 0x0000BEEF 五个值逐字符
     比对 `0x%08x`。静态 grep 只能证明「像」，这一条证明「是」。
  C. 自检：合成六种坏样式（大写表、缺 0x、抑制前导零、7 位、写死常量、
     函数缺失）必须全判红——防的是「检查器自己写瞎了还全绿」。
  D. `--qemu`：LA64 真跑一次，串口横幅 `uart=<值>` 必须等于
     `"0x%08x" % ARKRTOS_QEMU_UART_BASE`。默认不跑（全量 ci_gate 已有 QEMU，
     这一条是本轮手工留的证据口）。

用法：
    python tools/puthex_gate.py            # A + B + C
    python tools/puthex_gate.py --qemu     # 再加 D
"""

from __future__ import print_function

import io
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

BOARDS = [
    "board/imx6ull_100ask/arkrtos_board.c",
    "board/stm32f401/arkrtos_board.c",
    "board/stm32f427/arkrtos_board.c",
    "board/stm32h743/arkrtos_board.c",
    "board/qemu_loongarch64/arkrtos_board.c",
    "board/qemu_mps2_an386/arkrtos_board.c",
    "board/qemu_riscv32/arkrtos_board.c",
    "board/qemu_loongarch32/arkrtos_board.c",
]

SIG = "void arkrtos_board_puthex(uint32 value)"
VALUES = [0, 1, 0xABCDEF12, 0xFFFFFFFF, 0x0000BEEF]

problems = []


def bad(what, detail):
    problems.append("%s: %s" % (what, detail))


def read_text(path):
    with io.open(path, "rb") as f:
        b = f.read()
    return b.decode("utf-8", "replace").replace("\r\n", "\n")


def strip_comments(src):
    src = re.sub(r"/\*.*?\*/", " ", src, flags=re.S)
    src = re.sub(r"//[^\n]*", " ", src)
    return src


def cut_body(src, sig):
    """Return the text between the braces of the function named by sig."""
    i = src.find(sig)
    if i < 0:
        return None
    j = src.find("{", i)
    if j < 0:
        return None
    depth = 0
    k = j
    while k < len(src):
        if src[k] == "{":
            depth += 1
        elif src[k] == "}":
            depth -= 1
            if depth == 0:
                return src[j + 1:k]
        k += 1
    return None


# ------------------------------------------------------------------ A 静态
def check_static(texts):
    for rel, text in texts:
        body = cut_body(strip_comments(text), SIG)
        if body is None:
            bad(rel, "没有 arkrtos_board_puthex() 实现")
            continue
        if 'hex[] = "0123456789abcdef"' not in body:
            bad(rel, "nibble 表不是小写 0123456789abcdef")
        if 'puts("0x")' not in body:
            bad(rel, '没有先输出 "0x" 前缀')
        if "for(shift = 28; shift >= 0; shift -= 4)" not in body:
            bad(rel, "循环不是 32 位定宽（shift 28 -> 0，步长 4）")
        for marker in ("started", "skip", "nib == 0"):
            if marker in body:
                bad(rel, "含前导零抑制（%s）——契约要求定宽 8 位" % marker)
        if "ABCDEF" in body:
            bad(rel, "含大写 nibble 表")


# ------------------------------------------------------------------ B 行为
HARNESS = r"""
#include <stdio.h>
#include <string.h>

typedef unsigned int uint32;
typedef signed int int32;

static char g_out[64];
static unsigned g_n;

void arkrtos_board_putc(char c)
{
    if(g_n < sizeof(g_out) - 1u) { g_out[g_n++] = c; g_out[g_n] = 0; }
}

void arkrtos_board_puts(const char *s)
{
    while(*s) { arkrtos_board_putc(*s); s++; }
}

/* ===== 从板源码里切出来的真实实现 ===== */
void arkrtos_board_puthex(uint32 value)
{%BODY%
}

int main(void)
{
    static const unsigned vals[] = { %VALUES% };
    static const char *want[] = { %WANT% };
    unsigned i;
    for(i = 0u; i < sizeof(vals)/sizeof(vals[0]); i++)
    {
        g_n = 0u;
        g_out[0] = 0;
        arkrtos_board_puthex(vals[i]);
        if(strcmp(g_out, want[i]) != 0)
        {
            printf("MISMATCH %u: got [%s] want [%s]\n", (unsigned)vals[i], g_out, want[i]);
            return 1;
        }
    }
    printf("BEHAVIOUR OK %u values\n", (unsigned)i);
    return 0;
}
"""


def probe_cc():
    for exe in ("gcc", r"D:/mingw/MinGW/bin/gcc.exe"):
        try:
            r = subprocess.run([exe, "--version"], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
            if r.returncode == 0:
                return exe
        except OSError:
            continue
    return None


def check_behaviour(texts, cc):
    want = ['"0x%08x"' % v for v in VALUES]
    # fprintf-style formatting done in Python so the C literal is plain text
    want_c = []
    for v in VALUES:
        want_c.append('"0x%08x"' % v)
    body_list = []
    for rel, text in texts:
        body = cut_body(strip_comments(text), SIG)
        if body is None:
            continue
        body_list.append((rel, body))

    tmpdir = tempfile.mkdtemp(prefix="puthex_")
    for rel, body in body_list:
        src = (HARNESS
               .replace("%BODY%", body.replace("%BODY%", ""))
               .replace("%VALUES%", ", ".join("0x%08xu" % v for v in VALUES))
               .replace("%WANT%", ", ".join(want)))
        cpath = os.path.join(tmpdir, "case_%s.c" % re.sub(r"[^a-zA-Z0-9]", "_", rel))
        epath = cpath[:-2] + (".exe" if os.name == "nt" else "")
        with io.open(cpath, "w", encoding="utf-8", newline="\n") as f:
            f.write(src)
        r = subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-o", epath, cpath],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = (r.stdout or b"").decode("utf-8", "replace")
        if r.returncode != 0:
            bad(rel, "行为对拍编译失败: %s" % out.strip().splitlines()[-1:])
            continue
        r = subprocess.run([epath], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        out = (r.stdout or b"").decode("utf-8", "replace").strip()
        if r.returncode != 0 or "BEHAVIOUR OK" not in out:
            bad(rel, "行为对拍不对: %s" % out)
    print("behaviour: %d board(s) executed on the host" % len(body_list))
    return len(body_list)


# ------------------------------------------------------------------ C 自检
GOOD = """
void arkrtos_board_puthex(uint32 value)
{
    static const char hex[] = "0123456789abcdef";
    int32 shift;

    arkrtos_board_puts("0x");
    for(shift = 28; shift >= 0; shift -= 4)
    {
        arkrtos_board_putc(hex[(value >> (uint32)shift) & 0xFu]);
    }
}
"""

SYNTH = {
    "大写表": GOOD.replace('"0123456789abcdef"', '"0123456789ABCDEF"'),
    "缺 0x": GOOD.replace('    arkrtos_board_puts("0x");\n', ""),
    "抑制前导零": GOOD.replace(
        "    for(shift = 28; shift >= 0; shift -= 4)\n    {\n"
        "        arkrtos_board_putc(hex[(value >> (uint32)shift) & 0xFu]);\n    }",
        "    int32 started = 0;\n"
        "    for(shift = 28; shift >= 0; shift -= 4)\n    {\n"
        "        uint32 nib = (value >> (uint32)shift) & 0xFu;\n"
        "        if((started == 0) && (nib == 0u) && (shift != 0)) { continue; }\n"
        "        started = 1;\n"
        "        arkrtos_board_putc(hex[nib]);\n    }"),
    "只 7 位": GOOD.replace("shift = 28", "shift = 24"),
    "写死常量": GOOD.replace('puts("0x");', 'puts("0xdeadbeef");'),
    "函数缺失": "/* nothing here */\n",
}


def self_check():
    if cut_body(strip_comments(GOOD), SIG) is None:
        bad("self-check", "好样式切不出函数体")
    for name, text in SYNTH.items():
        body = cut_body(strip_comments(text), SIG)
        if body is None:
            if name == "函数缺失":
                continue          # 静态判据里 cut_body==None 就是 FAIL，见 check_static
            bad("self-check", "坏样式 %r 切不出函数体" % name)
            continue
        hits = []
        if 'hex[] = "0123456789abcdef"' not in body:
            hits.append("table")
        if 'puts("0x")' not in body:
            hits.append("prefix")
        if "for(shift = 28; shift >= 0; shift -= 4)" not in body:
            hits.append("width")
        for marker in ("started", "skip", "nib == 0"):
            if marker in body:
                hits.append("pad")
        if "ABCDEF" in body:
            hits.append("upper")
        if '0xdeadbeef' in body:
            hits.append("constant")
        if not hits:
            bad("self-check", "坏样式 %r 没有被判红" % name)
    ok_count = len(SYNTH)
    print("self-check: %d bad shape(s) refused" % ok_count)


# ------------------------------------------------------------------ D QEMU
def check_qemu():
    cfg = read_text(os.path.join(ROOT, "board/qemu_loongarch64/arkrtos_board_config.h"))
    m = re.search(r"#define\s+ARKRTOS_QEMU_UART_BASE\s+\(?0x([0-9A-Fa-f]+)u?\)?", cfg)
    if not m:
        bad("qemu", "读不到 ARKRTOS_QEMU_UART_BASE")
        return
    want = "uart=0x%08x" % int(m.group(1), 16)
    qemu = r"D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-loongarch64.exe"
    # -kernel 只吃相对名：仓库路径含非 ASCII 字符，QEMU 在该参数上用窄字符
    # API 打开绝对路径会直接失败（linux_abi_gate 同一个坑）。
    build_dir = os.path.join(ROOT, "build", "qemu_loongarch64")
    elf_name = "ark_qemu_la64.elf"
    if not os.path.isfile(qemu):
        print("qemu: SKIP (no %s)" % qemu)
        return
    if not os.path.isfile(os.path.join(build_dir, elf_name)):
        bad("qemu", "缺 %s（先构建 LA64）" % os.path.join(build_dir, elf_name))
        return
    cmd = [qemu, "-machine", "virt", "-kernel", elf_name,
           "-nographic", "-monitor", "none"]
    try:
        r = subprocess.run(cmd, cwd=build_dir, stdin=subprocess.DEVNULL,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=25)
        out = (r.stdout or b"").decode("utf-8", "replace")
    except subprocess.TimeoutExpired as exc:
        out = (exc.stdout or b"").decode("utf-8", "replace")
    if want in out:
        print("qemu: %s seen on the wire" % want)
    else:
        bad("qemu", "串口横幅里没有 %r" % want)


def main(argv):
    cc = probe_cc()
    if cc is None:
        bad("cc", "找不到宿主 gcc")
        return 1

    texts = []
    for rel in BOARDS:
        path = os.path.join(ROOT, rel)
        if not os.path.isfile(path):
            bad(rel, "文件不存在")
            continue
        texts.append((rel, read_text(path)))

    check_static(texts)
    check_behaviour(texts, cc)
    self_check()
    if "--qemu" in argv:
        check_qemu()

    if problems:
        for p in problems:
            print("FAIL " + p)
        print("PUTHEX-GATE FAILED (%d)" % len(problems))
        return 1
    print("PUTHEX-GATE OK: %d board(s) share one contract (0x + 8 lowercase nibbles), "
          "behaviour verified on the host" % len(texts))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
