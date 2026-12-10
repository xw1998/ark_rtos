#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Linux 可执行文件兼容度记分板：asm-generic 号表 vs 本内核已实现的号。

为什么要有这一道
----------------
"100% 兼容 Linux 可执行文件" 是个可以被口号化的目标。能用读数替换口号的只有
一件事：**Linux UAPI 的 syscall 号表有多少条是真的实现了**。本脚本把 LA64 /
ARM（asm-generic 号表）当成唯一基准：

  - 基准来自 Linux 内核源码的 `arch/*/include/uapi/asm-generic/unistd.h`，
    快照落在 `tools/data/linux_abi_asm_generic.json`（随仓库走，不依赖外部路径）；
  - 实现来自 `kernelsrc/src/arkrtos_linux_abi.c` 里的 `#define LX_SYS_* (NNNu)`；
  - 判据按**号**对账（不是按名字），因为名字在两边写法不同（`__NR_newfstatat`
    vs `LX_SYS_NEWFSTATAT`），号才是程序真正传进来的东西。

读数口径
--------
  total        号表里 `__NR_*` 的条数（含 `__NR_syscalls` 哨兵，见下）
  implemented  号表里已被 `LX_SYS_*` 覆盖的条数
  extra        实现里有、号表里没有的号（自有扩展/私有号，单独列出，不粉饰）
  missing      号表里有、实现里没有的号（这就是欠账清单）
  coverage     implemented / (total - 哨兵)

`__NR_syscalls` 只是"个数"哨兵，不是可调用号，不计入分母。

用法
----
  python tools/linux_abi_coverage.py                 # 打读数 + 欠账清单（前 40 条）
  python tools/linux_abi_coverage.py --all           # 欠账清单全打
  python tools/linux_abi_coverage.py --check 60      # 覆盖率低于 60% 就退 1（门禁用）
  python tools/linux_abi_coverage.py --json out.json # 机器可读结果
  python tools/linux_abi_coverage.py --update [HDR]  # 用真头文件刷新快照

  HDR 缺省为 D:/AItools/src/la32r-qemu/linux-headers/asm-generic/unistd.h

本脚本只读源码、只写自己的快照，不改门禁判据；`--check` 是给以后"覆盖率只许
上提"用的（基线写进 ci_gate 或文档时用它卡下限）。
"""

import argparse
import io
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DATA = os.path.join(HERE, "data", "linux_abi_asm_generic.json")
SRC = os.path.join(ROOT, "kernelsrc", "src", "arkrtos_linux_abi.c")
DEFAULT_HDR = "D:/AItools/src/la32r-qemu/linux-headers/asm-generic/unistd.h"

SENTINEL = "syscalls"          # __NR_syscalls：个数哨兵，不是可调用号

RE_DEF = re.compile(r"^#define\s+__NR(\d*)_(\w+)\s+(\d+)\s*$")
RE_ALIAS = re.compile(r"^#define\s+__NR(\d*)_(\w+)\s+__NR(\d*)_(\w+)\s*$")
RE_LX = re.compile(r"^#define\s+LX_SYS_(\w+)\s+\((\d+)u?\)")


def _norm(name):
    """比对用的名字归一：fcntl64/fcntl、clock_getres_time64/clock_getres 算同名。"""
    n = name.lower()
    n = re.sub(r"_time64$", "", n)
    n = re.sub(r"64$", "", n)
    return n


def parse_header(path):
    """从 asm-generic/unistd.h 抽出 {名字: 号}。

    两张表都要吃：`#define __NR_x 25`（直接给号）和
    `#define __NR_fcntl __NR3264_fcntl`（符号别名，号在 __NR3264_* 里）。
    别名不解析的话，fcntl/truncate/lseek/newfstatat/fstat/mmap 这几条会被
    误判成"没实现"——它们恰好也是 32/64 位宽度不同的那几条。
    """
    num = {}
    alias = {}
    with io.open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.rstrip("\r\n")
            m = RE_ALIAS.match(line)
            if m is not None:
                alias[(m.group(1), m.group(2))] = (m.group(3), m.group(4))
                continue
            m = RE_DEF.match(line)
            if m is not None:
                num[(m.group(1), m.group(2))] = int(m.group(3))
    for dst in list(alias):
        src = alias[dst]
        if src in num:
            num[dst] = num[src]

    table = {}
    for (width, name), nr in num.items():
        if width != "":
            continue          # __NR3264_* 只是宽度别名，统一用 __NR_* 名字记
        table[name] = nr
    return table


def parse_impl(path):
    """从 arkrtos_linux_abi.c 抽出 {LX 名字: 号}。"""
    table = {}
    with io.open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = RE_LX.match(line)
            if m is not None:
                table[m.group(1)] = int(m.group(2))
    return table


def load_snapshot(path):
    with io.open(path, encoding="utf-8") as f:
        return json.load(f)


def save_snapshot(path, table, header_path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    body = {
        "source": os.path.basename(os.path.dirname(os.path.dirname(header_path)))
                  + "/include/uapi/asm-generic/unistd.h",
        "note": "asm-generic syscall 号表快照；--update 刷新，不要手改",
        "syscalls": dict(sorted(table.items(), key=lambda kv: kv[1])),
    }
    with io.open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(body, f, ensure_ascii=False, indent=1)
        f.write("\n")


def measure():
    snap = load_snapshot(DATA)
    ref = snap["syscalls"]
    impl = parse_impl(SRC)

    ref_nr = {}
    alias = {}
    for name, nr in ref.items():
        ref_nr.setdefault(nr, name)
        # 同一个号在头文件里可能有多个名字（81/84 这类别名），比对时任何一个
        # 都算对上；否则 lxstat 会用「别名不是规范名」报一次假的不匹配。
        alias.setdefault(nr, set()).add(_norm(name))
    # 同一号有多个名字时（fcntl/fcntl64 都指 25），优先用不带 64 的规范名
    for name, nr in sorted(ref.items(), key=lambda kv: len(kv[0])):
        if nr in ref_nr and _norm(ref_nr[nr]) == _norm(name):
            ref_nr[nr] = name
    impl_nr = {}
    for name, nr in impl.items():
        impl_nr.setdefault(nr, name)

    denom = [nr for nr in ref_nr if ref_nr[nr] != SENTINEL]
    done = [nr for nr in denom if nr in impl_nr]
    missing = sorted((nr, ref_nr[nr]) for nr in denom if nr not in impl_nr)
    extra = sorted((nr, impl_nr[nr]) for nr in impl_nr if nr not in ref_nr)

    # 号一样名字不一样，说明抄错了号：名字对不上但号在表里，是最难抓的一类
    renamed = []
    for nr in done:
        if _norm(impl_nr[nr]) not in alias.get(nr, set()):
            renamed.append((nr, ref_nr[nr], impl_nr[nr]))

    pct = 100.0 * len(done) / len(denom) if denom else 0.0
    return {
        "total": len(denom),
        "implemented": len(done),
        "missing": missing,
        "extra": extra,
        "renamed": renamed,
        "coverage": pct,
        "impl_count": len(impl),
    }


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--update", nargs="?", const=DEFAULT_HDR, default=None)
    ap.add_argument("--check", type=float, default=None)
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--json", default=None)
    args = ap.parse_args(argv)

    if args.update is not None:
        if not os.path.isfile(args.update):
            print("FAIL: 头文件不存在 %s" % args.update)
            return 2
        table = parse_header(args.update)
        save_snapshot(DATA, table, args.update)
        print("OK 快照已刷新：%s 条 -> %s" % (len(table), DATA))
        return 0

    if not os.path.isfile(DATA):
        print("FAIL: 快照缺失 %s（先跑 --update）" % DATA)
        return 2

    r = measure()
    print("linux-abi 号表覆盖率（基准 asm-generic，移植档 LA64/ARM）")
    print("  total       %d" % r["total"])
    print("  implemented %d  (LX_SYS_* 共 %d 条，含私有号 %d)"
          % (r["implemented"], r["impl_count"], len(r["extra"])))
    print("  missing     %d" % len(r["missing"]))
    print("  coverage    %.2f%%" % r["coverage"])

    if r["renamed"]:
        print("\n号对上、名字对不上（抄错号的高发区，逐个核）：")
        for nr, refname, implname in r["renamed"]:
            print("  %3d  %-22s != LX_SYS_%s" % (nr, refname, implname))

    if r["extra"]:
        print("\n有实现但号表里没有（自有扩展）：")
        for nr, name in r["extra"]:
            print("  %3d  LX_SYS_%s" % (nr, name))

    if r["missing"]:
        print("\n欠账（号表里有、实现里没有）：")
        show = r["missing"] if args.all else r["missing"][:40]
        for nr, name in show:
            print("  %3d  %s" % (nr, name))
        if not args.all and len(r["missing"]) > len(show):
            print("  ... 还有 %d 条（--all 看全）"
                  % (len(r["missing"]) - len(show)))

    if args.json:
        with io.open(args.json, "w", encoding="utf-8", newline="\n") as f:
            json.dump(r, f, ensure_ascii=False, indent=1)
            f.write("\n")
        print("\n已写 %s" % args.json)

    if args.check is not None:
        if r["coverage"] + 1e-9 < args.check:
            print("\nLINUX-ABI-COVERAGE FAIL %.2f%% < 下限 %.2f%%"
                  % (r["coverage"], args.check))
            return 1
        print("\nLINUX-ABI-COVERAGE OK %.2f%% >= 下限 %.2f%%"
              % (r["coverage"], args.check))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
