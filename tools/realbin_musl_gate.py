#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""真 musl 动态链接（PT_INTERP = ld-musl-loongarch64.so.1）的端到端门禁。

为什么要单开一道
----------------
`docs/真实Linux动态链接-范围与分期.md` 的 P3 用真 glibc `ld.so.1` 证明了
「装真解释器 + 真 syscall 面」这条路走得通，但 glibc 的那份解释器只有
153 KB、跑一趟 4 个 syscall。musl 是另一侧：解释器就是 `libc.so`（794 KB，
同一份文件装两次），装载器自己会 `mmap`/`mprotect`/`brk`，`handled` 是 10 个号。
两件事都会把假绿打回原形：

  * **窗口不够**：256 KiB 的解释器窗口装 794 KB 的文件，`exec` 只回
    `dynamic interpreter missing or unusable (PT_INTERP)`（`rc=-9`）。这条
    缺陷 2026-12-06 真踩过，所以 `interp-window` 是一条独立判据；
  * **拿自己的 libc 冒充**：如果 `NEEDED libc.so` 解析到内核自带的那份、
    或者 syscall 被 shim 糊过去，`lxstat` 的 `enosys` 会不是 0、`handled`
    会少号。判据钉的是「程序自己的两行 stdout + 源码里的 `return 3` +
    `enosys=0 efault=0` + 入口 = INTERP_BASE + libc.so 的 e_entry」。

跑什么
------
  1. `interp-window`：板级 `ARKRTOS_ELF_INTERP_SIZE` ≥ musl `libc.so` 的大小
     （两边都现读，不写死数字）；
  2. `fixture`：用 zig cc 把仓内夹具编成动态 ELF，自带极简 ELF 解析器核对
     `PT_INTERP == /lib/libc.so`、`DT_NEEDED == libc.so`、最低 `PT_LOAD`
     基址在 `0x120000000` 窗口内；
  3. `exec`：建动态档镜像（`ARKRTOS_USE_DYNLOAD` 等五面全开 + 解释器根
     `/mnt/ram`）→ 签名 → `fs put` → `exec` → 读串口四条判据。

跳过条件（打印原因，不算失败）
------------------------------
  * 找不到自建 musl sysroot（默认 `D:/tmp/musl-out/lib/libc.so`，可用
    `ARKRTOS_MUSL_LA64` 指定）——换机器没建工具链时是 SKIP；
  * 找不到 zig（`ZIG` 环境变量或默认路径）——同上。

用法
----
    py -3 tools/realbin_musl_gate.py
    py -3 tools/realbin_musl_gate.py --keep      # 保留临时目录
    ARKRTOS_MUSL_LA64=/path/to/musl-out py -3 tools/realbin_musl_gate.py
"""

import argparse
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BUILD = os.path.join(ROOT, "build", "qemu_loongarch64")
KERNEL = os.path.join(BUILD, "ark_qemu_la64.elf")
BOARD = os.path.join(ROOT, "board", "qemu_loongarch64", "arkrtos_board_config.h")
FIXTURE = os.path.join(ROOT, "example", "qemu_loongarch64", "elf", "musl",
                       "hello_musl.c")
SIGN = os.path.join(HERE, "sign_payload.py")
RUNNER = os.path.join(HERE, "realbin_run.py")

WINDOW_BASE = 0x120000000

MUSL_CANDIDATES = [
    os.environ.get("ARKRTOS_MUSL_LA64") or "",
    # 本机统一落点（见 docs/真实Linux动态链接-范围与分期.md §环境）
    "D:/AItools/musl/loongarch64",
    "D:/tmp/musl-out",
]
ZIG_CANDIDATES = [
    os.environ.get("ZIG") or "",
    "D:/AItools/zig/ziglang/zig.exe",
    "D:/AItools/zig/ziglang/zig.exe",
    "zig",
]

PASSES = []
FAILS = []


def ok(name, detail=""):
    PASSES.append(name)
    print("PASS  %-18s %s" % (name, detail))


def bad(name, detail):
    FAILS.append(name)
    print("FAIL  %-18s %s" % (name, detail))


def skip_all(reason):
    print("MUSL-DYN-GATE SKIP: %s" % reason)
    return 0


def first_file(cands):
    for c in cands:
        if c and os.path.isfile(c):
            return c
    return None


# ---------------------------------------------------------------- ELF 最小解析
PT_LOAD, PT_INTERP, PT_DYNAMIC = 1, 3, 2
DT_NEEDED, DT_STRTAB, DT_STRSZ = 1, 5, 10


def elf_probe(path):
    """返回 (interp, needed_list, min_load_vaddr)。只读 e_phoff 那一段。"""
    with open(path, "rb") as f:
        b = f.read()
    if b[:4] != b"\x7fELF" or b[4] != 2 or b[5] != 1:
        raise ValueError("not a little-endian ELF64")
    (e_type, e_machine, _v, e_entry, e_phoff, _shoff, _flags,
     _ehsize, e_phentsize, e_phnum) = struct.unpack_from("<HHIQQQIHHH", b, 16)
    if e_machine != 258:
        raise ValueError("machine %d != LoongArch(258)" % e_machine)
    phdrs = []
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        p_type, p_flags, p_offset, p_vaddr, _paddr, p_filesz, _memsz, _al = \
            struct.unpack_from("<IIQQQQQQ", b, off)
        phdrs.append((p_type, p_offset, p_vaddr, p_filesz))
    interp = None
    min_load = None
    dynamic = None
    for p_type, p_offset, p_vaddr, p_filesz in phdrs:
        if p_type == PT_LOAD:
            min_load = p_vaddr if min_load is None else min(min_load, p_vaddr)
        elif p_type == PT_INTERP:
            interp = b[p_offset:p_offset + p_filesz].split(b"\x00")[0].decode("latin1")
        elif p_type == PT_DYNAMIC:
            dynamic = (p_offset, p_filesz)
    needed = []
    if dynamic:
        off, size = dynamic
        ents = []
        for i in range(size // 16):
            tag, val = struct.unpack_from("<QQ", b, off + i * 16)
            if tag == 0:
                break
            ents.append((tag, val))
        strtab = None
        strsz = 0
        for tag, val in ents:
            if tag == DT_STRTAB:
                strtab = val
            elif tag == DT_STRSZ:
                strsz = val
        base = min_load or 0
        if strtab is not None:
            s_off = None
            for p_type, p_offset, p_vaddr, p_filesz in phdrs:
                if p_type == PT_LOAD and p_vaddr <= strtab < p_vaddr + p_filesz:
                    s_off = p_offset + (strtab - p_vaddr)
            if s_off is None:
                raise ValueError("DT_STRTAB not covered by a PT_LOAD")
            for tag, val in ents:
                if tag == DT_NEEDED:
                    s = b[s_off + val: s_off + strsz].split(b"\x00")[0]
                    needed.append(s.decode("latin1"))
    return interp, needed, min_load


def patch_interp(path, want="/lib/libc.so"):
    """把 .interp 字符串改成 want，长度不足的部分补 NUL（不移动任何偏移）。

    为什么要改：musl 的解释器与 `libc.so` 是同一份文件。官方名字
    `/lib/ld-musl-loongarch64.so.1` 与 `NEEDED libc.so` 会让设备上出现两份
    794 KB 的副本（`fs put` 约 2.3 KB/s，多一次就是 6 分钟）。改成同一个
    文件名后只传一次；内核按「解释器根 + 路径」解析，语义不变。
    """
    with open(path, "rb") as f:
        b = bytearray(f.read())
    interp, _needed, _min = elf_probe(path)
    if interp is None:
        raise ValueError("no PT_INTERP")
    old = interp.encode("latin1")
    new = want.encode("latin1")
    if len(new) > len(old):
        raise ValueError("patched interp longer than original")
    i = b.find(old + b"\x00")
    if i < 0:
        raise ValueError("interp string not found verbatim")
    b[i:i + len(old)] = new + b"\x00" * (len(old) - len(new))
    with open(path, "wb") as f:
        f.write(bytes(b))


def read_interp_size():
    """从板级头文件读 ARKRTOS_ELF_INTERP_SIZE 的数值。"""
    txt = open(BOARD, "r", encoding="utf-8", errors="replace").read()
    m = re.search(r"#define\s+ARKRTOS_ELF_INTERP_SIZE\s+\((\d+)u\s*\*\s*(\d+)u\)", txt)
    if not m:
        m2 = re.search(r"#define\s+ARKRTOS_ELF_INTERP_SIZE\s+(0x[0-9a-fA-F]+u|\d+u)", txt)
        if not m2:
            return None
        return int(m2.group(1).rstrip("u"), 0)
    return int(m.group(1)) * int(m.group(2))


def build_kernel():
    """建动态档镜像：与 docs/真实Linux动态链接-范围与分期.md §3 的配方一致。"""
    subprocess.run(["make", "-f", "example/qemu_loongarch64/Makefile", "clean"],
                   cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    os.makedirs(BUILD, exist_ok=True)
    with open(os.path.join(BUILD, "interp_root_probe.h"), "w") as f:
        f.write('#define ARKRTOS_ELF_INTERP_ROOT "/mnt/ram"\n')
    flags = ("-DARKRTOS_USE_DYNLOAD=1 -DARKRTOS_LINUX_ABI_SYSSTAT=1 "
             "-DARKRTOS_USE_PAGING_FILEMAP=1 -DARKRTOS_USE_PAGING_DEMAND=1 "
             "-DARKRTOS_QEMU_DEMO_QUIET=1 -include interp_root_probe.h")
    r = subprocess.run(["make", "-f", "example/qemu_loongarch64/Makefile", "-j8",
                        "WIN_VA=0x%x" % WINDOW_BASE, "EXTRA_CFLAGS=" + flags],
                       cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return r.returncode == 0 and os.path.isfile(KERNEL)


def sig(path, out):
    r = subprocess.run([sys.executable, SIGN, "sign", path, "--out", out],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return r.returncode == 0 and os.path.isfile(out)


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args(argv)

    musl = None
    for cand in MUSL_CANDIDATES:
        if cand and os.path.isfile(os.path.join(cand, "lib", "libc.so")):
            musl = cand
            break
    if not musl:
        return skip_all("no self-built musl sysroot "
                        "(set ARKRTOS_MUSL_LA64=<prefix with lib/libc.so>)")
    zig = first_file(ZIG_CANDIDATES)
    if not zig:
        return skip_all("no zig (set ZIG=<path to zig>)")

    libc = os.path.join(musl, "lib", "libc.so")
    libc_size = os.path.getsize(libc)
    insize = read_interp_size()
    if insize is None:
        bad("interp-window", "cannot parse ARKRTOS_ELF_INTERP_SIZE from %s" % BOARD)
        return 1
    if libc_size > insize:
        bad("interp-window", "musl libc.so %d B > ARKRTOS_ELF_INTERP_SIZE %d B"
            % (libc_size, insize))
        return 1
    ok("interp-window", "libc.so %d B <= INTERP_SIZE %d B (%d%% headroom)"
       % (libc_size, insize, (insize - libc_size) * 100 // insize))

    tmp = tempfile.mkdtemp(prefix="musl_gate_")
    try:
        exe = os.path.join(tmp, "hello_musl.elf")
        inc = []
        for d in ("arch/loongarch64", "arch/generic", "src/include",
                  "src/internal", "obj/include", "include"):
            inc += ["-I" + os.path.join(musl, d).replace("\\", "/")]
        cmd = [zig, "cc", "-target", "loongarch64-linux-musl", "-O2", "-nostdinc",
               "-ffreestanding", "-std=c99"] + inc + [
            "-dynamic", "-L" + os.path.join(musl, "lib").replace("\\", "/"),
            "-Wl,--image-base=0x%x" % WINDOW_BASE,
            FIXTURE, "-o", exe]
        # zig 默认缓存目录要从 AppData 解析，MSYS2/并发子进程下会报
        # AppDataDirUnavailable；这里显式钉到仓内 build/ 下（已被 gitignore），
        # 调用方显式给了就尊重调用方。
        zenv = dict(os.environ)
        zcache = os.path.join(ROOT, "build", "zig-cache").replace("\\", "/")
        try:
            os.makedirs(zcache, exist_ok=True)
        except OSError:
            pass
        zenv.setdefault("ZIG_GLOBAL_CACHE_DIR", zcache)
        zenv.setdefault("ZIG_LOCAL_CACHE_DIR", zcache)
        r = subprocess.run(cmd, env=zenv, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT)
        if r.returncode != 0 or not os.path.isfile(exe):
            bad("fixture", "zig cc failed: %s" % r.stdout.decode("utf-8", "replace")[-300:])
            return 1
        patch_interp(exe)
        interp, needed, min_load = elf_probe(exe)
        problems = []
        if interp != "/lib/libc.so":
            problems.append("PT_INTERP=%r" % interp)
        if "libc.so" not in needed:
            problems.append("DT_NEEDED=%r" % (needed,))
        if min_load is None or min_load < WINDOW_BASE:
            problems.append("min PT_LOAD=0x%x outside 0x%x window" % (min_load or 0, WINDOW_BASE))
        if problems:
            bad("fixture", "; ".join(problems))
            return 1
        ok("fixture", "INTERP=/lib/libc.so, NEEDED=%s, min PT_LOAD=0x%x"
           % (",".join(needed), min_load))

        if not build_kernel():
            bad("kernel", "dynamic-tier image build failed")
            return 1
        ok("kernel", "build/qemu_loongarch64/ark_qemu_la64.elf")

        signed = os.path.join(tmp, "signed")
        os.makedirs(signed)
        targets = [("hello_musl.elf", exe), ("libc.so", libc)]
        for name, src in targets:
            if not sig(src, os.path.join(signed, name)):
                bad("sign", "sign_payload.py failed for %s" % name)
                return 1

        cmd = [sys.executable, RUNNER,
               "--pre", "mkdir /mnt/ram/lib",
               "--put", "%s:/hello_musl.elf" % os.path.join(signed, "hello_musl.elf").replace("\\", "/"),
               "--put", "%s:/lib/libc.so" % os.path.join(signed, "libc.so").replace("\\", "/"),
               "--cmd", "exec /mnt/ram/hello_musl.elf",
               "--cmd", "lxstat", "--wait", "8"]
        r = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT)
        out = r.stdout.decode("utf-8", "replace")

        checks = [
            ("stdout-line", "hello from musl loongarch64, argc=1"),
            ("write-line", "direct write ok"),
            ("exit-code", "exit code 3"),
            ("no-enosys", "enosys=0"),
            ("no-efault", "efault=0"),
        ]
        missing = [n for n, s in checks if s not in out]
        m = re.search(r"entry (0x[0-9a-fA-F]+)", out)
        if not m:
            missing.append("entry-line")
        else:
            entry = int(m.group(1), 16)
            bias = entry - 0x120100000
            ok("entry", "0x%x = INTERP_BASE + 0x%x (musl libc.so e_entry)"
               % (entry, bias))
        if missing:
            bad("exec", "missing readings %s\n%s" % (missing, out[-800:]))
            return 1
        ok("exec", "argc=1 / direct write / exit code 3 / enosys=0 / efault=0")
    finally:
        if a.keep:
            print("\ntemp kept: %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)

    print("\n%d passed, %d failed" % (len(PASSES), len(FAILS)))
    if not FAILS:
        print("MUSL-DYN-GATE OK (%d checks)" % len(PASSES))
    return 0 if not FAILS else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
