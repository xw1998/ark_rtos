#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""在自建的 qemu-system-loongarch32（机器 ls3a5k32）上真跑 LA32 示例镜像。

用法（仓库根目录）：
    python tools/la32_run.py <elf> [qemu]

    <elf>   build/qemu_loongarch32/ark_qemu_loongarch32.elf
    [qemu]  显式指定 qemu 可执行文件；省略时按内置候选表搜索

为什么单独成脚本、而不是写在 Makefile 的 recipe 里：
    Windows 版 GNU make（MinGW 3.82）把含中文全角括号与 `§`、并带 `| && { } >`
    的整行 recipe 交给 `sh -c` 时会截断引号，报
    `unexpected EOF while looking for matching '"'`。同一段命令用 sh 单独执行
    完全正常，属于 make 侧的传参问题。把逻辑放到 Python 里既绕开这个坑，也让
    「载体在哪、怎么调」只有一处定义。

载体的构建方法见 docs/QEMU模拟器移植与验证.md §6.1；二进制不入库，
默认位置 D:/env/tools/qemu/la32/mingw64/bin/。
"""

import os
import shutil
import sys

# 与 example/qemu_loongarch32/Makefile 的 QEMU_CANDIDATES 保持一致。
QEMU_CANDIDATES = [
    os.environ.get("ARKRTOS_LA32_QEMU", ""),
    "D:/AItools/qemu/la32/mingw64/bin/qemu-system-loongarch32.exe",
    "D:/env/tools/qemu/la32/mingw64/bin/qemu-system-loongarch32.exe",
    "qemu-system-loongarch32",
]

MACHINE = "ls3a5k32"
MEM = "128M"


def _setup_stdio():
    """Windows 控制台默认 GBK，中文提示容易炸；这里统一按 UTF-8 输出并容错。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass


def find_qemu(explicit):
    """返回可用的 qemu 路径；找不到返回 None。"""
    for cand in ([explicit] if explicit else []) + QEMU_CANDIDATES:
        if not cand:
            continue
        path = shutil.which(cand) or (cand if os.path.isfile(cand) else None)
        if path:
            return path
    return None


def main(argv):
    _setup_stdio()
    if len(argv) < 2 or not argv[1]:
        sys.stderr.write("usage: python tools/la32_run.py <elf> [qemu]\n")
        return 2

    elf = argv[1]
    if not os.path.isfile(elf):
        sys.stderr.write("ELF 不存在: %s（先执行 make -f example/qemu_loongarch32/Makefile）\n" % elf)
        return 1

    qemu = find_qemu(argv[2] if len(argv) > 2 else "")
    if not qemu:
        sys.stderr.write(
            "找不到 qemu-system-loongarch32。\n"
            "  上游 QEMU 没有 loongarch32 系统模拟器，需自建（MSYS2 + mingw64，"
            "源 gitee.com/loongson-edu/la32r-QEMU，分支 la32_debug）。\n"
            "  构建步骤见 docs/QEMU模拟器移植与验证.md 第 6.1 节；\n"
            "  或显式指定：make -f example/qemu_loongarch32/Makefile run "
            "QEMU=<qemu-system-loongarch32 的完整路径>\n"
        )
        return 1

    cmd = [qemu, "-M", MACHINE, "-m", MEM, "-kernel", elf,
           "-display", "none", "-serial", "stdio"]
    sys.stderr.write("qemu: %s\n" % " ".join(cmd))
    sys.stderr.flush()
    os.execv(qemu, cmd)  # 不返回
    return 1  # pragma: no cover


if __name__ == "__main__":
    sys.exit(main(sys.argv))
