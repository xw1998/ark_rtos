#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 ark_vm 的合并产物同步进 Ark RTOS 的 components/arkvm。

与 sync_ark_softbus.py / sync_ark_vfs.py 同一套路：复制而不是 submodule，
克隆者不需要第二步就能编译；代价是两处副本会漂移，所以本脚本是唯一入口。

与别的组件不同的地方：ark_vm 进内核的不是它那棵源码树，而是
`tools/amalgamate.py` 生成的**两个文件**（`arkvm_amalgam.h` / `.c`）。
理由写在 docs/ark_vm虚拟化应用接入.md §3：内核工程不用 glob 收源，把
8 个 .c 挂进去要同步改 14 个 example 的 Makefile 与 Kconfig 的 compiled
列表；合并成两个文件后，落点只有一个目录。

因此本脚本的「源」不是文件树，而是**在源仓库里现跑一遍 amalgamate**：

  - 只同步 `arkvm_amalgam.h` / `arkvm_amalgam.c`（适配层 arkrtos_arkvm.*
    是 RTOS 自己写的，不在同步范围，保留原样）
  - 写 VENDOR.md 记录来源 commit、版本号与文件清单
  - 生成 kernelsrc/include/arkrtos_arkvm_sync.h，把来源 commit 与
    ABI 版本写成内核可直接引用的宏（控制台 `vm info` 打的就是它）
  - 默认 dry-run 提示差异，--apply 才落盘，--check 供 CI 判断是否漂移

行尾：仓库 core.autocrlf=true，工作区是 CRLF、index 是 LF。源产物是 LF，
落盘时按工作区惯例写成 CRLF；git add 时由 autocrlf 归一，diff 仍只含真
实改动。

用法：
  py -3 tools/sync_arkvm.py                 # 看差异
  py -3 tools/sync_arkvm.py --apply         # 落盘
  py -3 tools/sync_arkvm.py --check         # 漂移则退出码 2
  py -3 tools/sync_arkvm.py --src D:\\path\\to\\ark_vm
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from datetime import date

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DST_ROOT = os.path.join(REPO, "kernelsrc", "components", "arkvm")

# 合并产物文件名（源仓库 tools/amalgamate.py 的输出）
AMALGAM_FILES = ["arkvm_amalgam.h", "arkvm_amalgam.c"]

GEN_HEADER = os.path.join(REPO, "kernelsrc", "include",
                          "arkrtos_arkvm_sync.h")


def default_src():
    cand = os.path.join(os.path.dirname(REPO), "ark_vm")
    return os.environ.get("ARK_VM_SRC", cand)


def git(src, *args):
    try:
        out = subprocess.check_output(["git", "-C", src] + list(args),
                                      stderr=subprocess.DEVNULL, text=True)
        return out.strip()
    except Exception:
        return ""


def git_head(src):
    return git(src, "rev-parse", "HEAD") or "unknown"


def git_dirty(src):
    return git(src, "status", "--porcelain")


def src_version(src):
    """源仓库版本号：优先 VERSION 文件，其次 CHANGELOG 里最新一级标题。"""
    p = os.path.join(src, "VERSION")
    if os.path.isfile(p):
        with open(p, encoding="utf-8") as f:
            v = f.read().strip()
            if v:
                return v
    p = os.path.join(src, "CHANGELOG.md")
    if os.path.isfile(p):
        with open(p, encoding="utf-8") as f:
            for ln in f:
                m = re.match(r"^#+\s*\[?v?(\d+\.\d+\.\d+)", ln)
                if m:
                    return m.group(1)
    return "unknown"


def abi_version(src):
    """从源头的 include/arkvm_abi.h 读 ARKVM_ABI_VERSION（guest ABI 号）。"""
    p = os.path.join(src, "include", "arkvm_abi.h")
    try:
        with open(p, encoding="utf-8") as f:
            for ln in f:
                m = re.match(r"^#\s*define\s+ARKVM_ABI_VERSION\s+(\d+)", ln)
                if m:
                    return int(m.group(1))
    except OSError:
        pass
    return 0


def generate(src, outdir):
    """在源仓库里跑 amalgamate.py，产物落到 outdir。"""
    script = os.path.join(src, "tools", "amalgamate.py")
    if not os.path.isfile(script):
        print("%s 看起来不是 ark_vm 仓库（缺 tools/amalgamate.py）" % src)
        return False
    rc = subprocess.call([sys.executable, script, "-o", outdir], cwd=src)
    if rc != 0:
        print("amalgamate.py 失败（rc=%d）" % rc)
        return False
    for name in AMALGAM_FILES:
        if not os.path.isfile(os.path.join(outdir, name)):
            print("amalgamate.py 没产出 %s" % name)
            return False
    return True


def read_norm(path):
    """读成 LF 字节，用于跨行尾比较。"""
    with open(path, "rb") as f:
        return f.read().replace(b"\r\n", b"\n")


def sha_norm(path):
    return hashlib.sha256(read_norm(path)).hexdigest()


def render_header(head, dirty, version, abi):
    """把「来源 commit / 版本 / ABI」写成内核可直接引用的宏。

    为什么要有这个文件：控制台 `vm info` 要报「这层解释器是从哪份 ark_vm
    来的」。手工写在 arkrtos_arkvm.c 里，同步完就没人改它，显示出来的
    「权威版本号」会是假的——softbus 那边已经出过这种事（组件到 18c6ccf、
    控制台还报 915c4ac）。改成由同步工具写、内核只读，版本就只有一个来源。
    """
    return (
        "/* 由 tools/sync_arkvm.py 生成，勿手改；随组件一起提交。 */\n"
        "#ifndef __ARKRTOS_ARKVM_SYNC_H__\n"
        "#define __ARKRTOS_ARKVM_SYNC_H__\n"
        "\n"
        "#define ARKRTOS_ARKVM_COMMIT       \"%s\"\n"
        "#define ARKRTOS_ARKVM_COMMIT_FULL  \"%s\"\n"
        "#define ARKRTOS_ARKVM_DIRTY        %d\n"
        "#define ARKRTOS_ARKVM_VERSION      \"%s\"\n"
        "#define ARKRTOS_ARKVM_ABI_VERSION  %d\n"
        "\n"
        "#endif /* __ARKRTOS_ARKVM_SYNC_H__ */\n"
        % (head[:7], head, 1 if dirty else 0, version, abi))


def header_fields():
    """读回生成头里的完整 commit 与版本；文件不存在返回 (None, None, None)。"""
    vals = {}
    try:
        with open(GEN_HEADER, encoding="utf-8") as f:
            for ln in f:
                m = re.match(r'^#define\s+ARKRTOS_ARKVM_(\w+)\s+(.+)$', ln)
                if m:
                    vals[m.group(1)] = m.group(2).strip().strip('"')
    except OSError:
        pass
    return (vals.get("COMMIT_FULL"), vals.get("VERSION"),
            vals.get("ABI_VERSION"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=default_src())
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    src = os.path.abspath(args.src)
    if not os.path.isdir(src):
        print("找不到 ark_vm 源仓库：%s" % src)
        print("用 --src 指定，或设环境变量 ARK_VM_SRC")
        return 2
    if not os.path.isfile(os.path.join(src, "include", "arkvm_abi.h")):
        print("%s 看起来不是 ark_vm 仓库（缺 include/arkvm_abi.h）" % src)
        return 2

    tmp = tempfile.mkdtemp(prefix="arkvm_amalgam_")
    try:
        if not generate(src, tmp):
            return 2
        added, changed, same = [], [], []
        for name in AMALGAM_FILES:
            dst = os.path.join(DST_ROOT, name)
            if not os.path.isfile(dst):
                added.append(name)
            elif sha_norm(dst) != sha_norm(os.path.join(tmp, name)):
                changed.append(name)
            else:
                same.append(name)

        head = git_head(src)
        dirty = bool(git_dirty(src))
        version = src_version(src)
        abi = abi_version(src)

        print("源：%s（%s，%s%s）" % (src, version, head[:12],
                                     " 有未提交改动" if dirty else ""))
        print("目标：%s" % DST_ROOT)
        for tag, items in (("新增", added), ("更新", changed)):
            for it in items:
                print("  %s  %s" % (tag, it))
        print("未变 %d 个 / 新增 %d / 更新 %d" % (len(same), len(added),
                                                 len(changed)))

        if args.check:
            bad = bool(added or changed)
            hc, hv, ha = header_fields()
            if hc != head:
                print("生成头与源 commit 不一致：头=%s 源=%s（跑 --apply 同步）"
                      % (hc, head))
                bad = True
            if hv != version:
                print("生成头与源版本不一致：头=%s 源=%s" % (hv, version))
                bad = True
            if ha is None or int(ha) != abi:
                print("生成头与源 ABI 不一致：头=%s 源=%s" % (ha, abi))
                bad = True
            if bad:
                print("组件与源仓库不一致：跑 --apply 同步")
                return 2
            print("一致")
            return 0

        if not args.apply:
            print("（dry-run，未落盘；加 --apply 执行）")
            return 0

        os.makedirs(DST_ROOT, exist_ok=True)
        for name in added + changed:
            data = read_norm(os.path.join(tmp, name))
            data = data.replace(b"\n", b"\r\n")   # 工作区惯例 CRLF
            with open(os.path.join(DST_ROOT, name), "wb") as f:
                f.write(data)

        lines = [
            "# ark_vm（同步副本，勿手改）",
            "",
            "本目录的 `arkvm_amalgam.h` / `arkvm_amalgam.c` 由",
            "`tools/sync_arkvm.py` 从 ark_vm 源仓库生成并复制而来。",
            "**不要在这里直接改代码**：改动会在下次同步时被覆盖。改源仓库，再跑同步。",
            "",
            "| 项 | 值 |",
            "|---|---|",
            # 「来源」写成长期可引用的形式（仓库 + commit），同步时的临时检出
            # 路径单列一行：临时路径过几天就没了，把它当成本源会把读者带到空目录。
            "| 来源 | ark_vm 源仓库（`tools/amalgamate.py` 产物）@ `%s` |" % head[:12],
            "| 同步时检出路径 | `%s` |" % src.replace("\\", "/"),
            "| 源版本 | %s |" % version,
            "| guest ABI | %d |" % abi,
            "| 源 commit | `%s` |" % head,
            "| 工作区 | %s |" % ("有未提交改动" if dirty else "干净"),
            "| 同步日期 | %s |" % date.today().isoformat(),
            "| 文件数 | %d |" % len(AMALGAM_FILES),
            "",
            "复制范围：ark_vm 源仓库里 `python tools/amalgamate.py -o <tmp>`",
            "的产物 `arkvm_amalgam.h` + `arkvm_amalgam.c`。",
            "**不含**适配层 `arkrtos_arkvm.c/.h`——那是 Ark RTOS 自己写的",
            "（端口映射、任务/arena 管理、shell 命令），源仓库里没有对应物。",
            "",
            "## 内核侧依赖",
            "",
            "* 端口函数由 `board/<板>/arkrtos_arkvm_port*.c` 提供（见",
            "  `kernelsrc/include/arkrtos_arkvm_port.h`）。",
            "* 开关：Kconfig `ARKRTOS_USE_ARKVM`（默认 n，depends on VFS）。",
            "* 来源版本由生成头 `kernelsrc/include/arkrtos_arkvm_sync.h` 提供给",
            "  控制台 `vm info`，本表只是给人看的。",
            "",
        ]
        # 工作区惯例 CRLF（index 是 LF，git add 时由 autocrlf 归一）。
        with open(os.path.join(DST_ROOT, "VENDOR.md"), "w",
                  encoding="utf-8", newline="\r\n") as f:
            f.write("\n".join(lines))
        print("已同步，VENDOR.md 已更新（源 %s / %s）" % (version, head[:12]))

        with open(GEN_HEADER, "w", encoding="utf-8", newline="\r\n") as f:
            f.write(render_header(head, dirty, version, abi))
        print("已写 %s（ARKRTOS_ARKVM_COMMIT %s，版本 %s，ABI %d）"
              % (os.path.relpath(GEN_HEADER, REPO).replace(os.sep, "/"),
                 head[:7], version, abi))
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
