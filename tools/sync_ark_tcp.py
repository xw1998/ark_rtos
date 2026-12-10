# -*- coding: utf-8 -*-
"""把 ark_tcp 源仓库同步进 Ark RTOS 的 kernelsrc/components/ark_tcp。

与 sync_ark_vfs.py 同一套路：复制而不是 submodule，克隆者不需要第二步就能
编译；代价是两处副本会漂移，所以本脚本是唯一入口，并且：

  - 只复制编译需要的东西：`include/`（含 `include/arktcp/` 全部头）、`src/`、
    `port/arkrtos/`、`LICENSE`
  - **不复制 `test/`**：66 个测试文件只属于源仓库的宿主套件，进内核构建
    路径没有意义；本仓的集成判据是 `tools/arktcp_gate.py`
  - 不复制 `build/`、`*.gcno`、`docs/`、`examples/`、`tools/`、`Makefile`
  - 写 VENDOR.md 记录来源 commit 与文件清单
  - 默认 dry-run 提示差异，--apply 才落盘，--check 供 CI 判断是否漂移

用法：
  py -3 tools/sync_ark_tcp.py                 # 看差异
  py -3 tools/sync_ark_tcp.py --apply         # 落盘
  py -3 tools/sync_ark_tcp.py --check         # 漂移则退出码 2
  py -3 tools/sync_ark_tcp.py --src D:\\path\\to\\ark_tcp
"""
import argparse
import hashlib
import os
import subprocess
import sys
from datetime import date

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DST_ROOT = os.path.join(REPO, "kernelsrc", "components", "ark_tcp")

COPY_MAP = [
    ("include", "include"),
    ("src", "src"),
    ("port/arkrtos", "port"),
]

EXCLUDE_DIRS = {"build", "test", "tests", "docs", "examples", "tools",
                "testsupport", "__pycache__", ".git"}
EXCLUDE_NAMES = {"Makefile"}

# 内核侧文件：由本仓库维护，同步既不覆盖也不删除。
# arkrtos_arktcp.* 是接入层（net 任务 + shell），arkrtcp_glue.c 是泵浦层
# （与内核无关、宿主测试也编它）。它们与源仓库没有对应物，所以必须显式
# 豁免——否则下一次 --apply 会把它们当"源里已删除"清掉（踩过一次）。
KERNEL_OWNED = {"arkrtos_arktcp.h", "arkrtos_arktcp.c", "arkrtcp_glue.c"}
EXCLUDE_SUFFIX = (".gcno", ".gcda", ".gcov", ".o", ".exe", ".d")


def default_src():
    cand = os.path.join(os.path.dirname(REPO), "ark_tcp")
    return os.environ.get("ARK_TCP_SRC", cand)


def git(src, *args):
    try:
        return subprocess.check_output(["git", "-C", src] + list(args),
                                       stderr=subprocess.DEVNULL,
                                       text=True).strip()
    except Exception:
        return "unknown"


def collect(src):
    files = {}
    for rel_src, rel_dst in COPY_MAP:
        base = os.path.join(src, rel_src)
        if not os.path.isdir(base):
            print("缺少源目录：%s" % base)
            return None
        for root, dirs, names in os.walk(base):
            dirs[:] = [d for d in dirs if d not in EXCLUDE_DIRS]
            for name in sorted(names):
                if name in EXCLUDE_NAMES or name.endswith(EXCLUDE_SUFFIX):
                    continue
                if not name.endswith((".c", ".h")):
                    continue
                full = os.path.join(root, name)
                sub = os.path.relpath(full, base)
                files[os.path.join(rel_dst, sub).replace(os.sep, "/")] = full
    lic = os.path.join(src, "LICENSE")
    if os.path.isfile(lic):
        files["LICENSE"] = lic
    return files


def norm_eol(raw):
    """统一到 LF。

    源仓库的 `core.autocrlf=true`，工作区里 65 个文件是纯 CRLF、4 个文件还是
    混行（改过的行是 LF、没改过的是 CRLF）。直接 `copy2` 把这些混行搬进来，
    Ark RTOS 的 `mixed-eol` 门禁会红，而且一次小改动会变成全文件 diff。
    两边都先归一再比、再写，判定才是确定的。
    """
    return raw.replace(b"\r\n", b"\n")

def sha_norm(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        h.update(norm_eol(f.read()))
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=default_src())
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    src = os.path.abspath(args.src)
    if not os.path.isdir(src):
        print("找不到 ark_tcp 源仓库：%s" % src)
        print("用 --src 指定，或设环境变量 ARK_TCP_SRC")
        return 2
    if not os.path.isfile(os.path.join(src, "include", "arktcp.h")):
        print("%s 看起来不是 ark_tcp 仓库（缺 include/arktcp.h）" % src)
        return 2

    want = collect(src)
    if want is None:
        return 2

    have = set()
    if os.path.isdir(DST_ROOT):
        for root, dirs, names in os.walk(DST_ROOT):
            dirs[:] = [d for d in dirs if d not in EXCLUDE_DIRS]
            for name in names:
                if (name in EXCLUDE_NAMES) or (name == "VENDOR.md") \
                        or (name in KERNEL_OWNED):
                    continue
                if not (name.endswith((".c", ".h")) or name == "LICENSE"):
                    continue
                rel = os.path.relpath(os.path.join(root, name), DST_ROOT)
                have.add(rel.replace(os.sep, "/"))

    added, changed, same = [], [], []
    for rel in sorted(want):
        dst = os.path.join(DST_ROOT, rel.replace("/", os.sep))
        norm = rel.replace(os.sep, "/")
        if norm not in have:
            added.append(norm)
        elif sha_norm(dst) != sha_norm(want[rel]):
            changed.append(norm)
        else:
            same.append(norm)
    removed = sorted(have - set(r.replace(os.sep, "/") for r in want))

    print("源：%s（%s）" % (src, git(src, "rev-parse", "--short", "HEAD")))
    print("目标：%s" % DST_ROOT)
    for tag, items in (("新增", added), ("更新", changed), ("删除", removed)):
        for it in items:
            print("  %s  %s" % (tag, it))
    print("未变 %d 个 / 新增 %d / 更新 %d / 删除 %d"
          % (len(same), len(added), len(changed), len(removed)))

    if args.check:
        if added or changed or removed:
            print("组件与源仓库不一致：跑 --apply 同步")
            return 2
        print("一致")
        return 0

    if not args.apply:
        print("（dry-run，未落盘；加 --apply 执行）")
        return 0

    for rel in removed:
        os.remove(os.path.join(DST_ROOT, rel.replace("/", os.sep)))
    for rel in added + changed:
        dst = os.path.join(DST_ROOT, rel.replace("/", os.sep))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(want[rel], "rb") as f:
            raw = norm_eol(f.read())
        with open(dst, "wb") as f:
            f.write(raw)

    head = git(src, "rev-parse", "HEAD")
    dirty = git(src, "status", "--porcelain")
    lines = [
        "# ark_tcp（同步副本，勿手改）",
        "",
        "本目录由 `tools/sync_ark_tcp.py` 从 ark_tcp 源仓库复制而来。",
        "**不要在这里直接改代码**：改动会在下次同步时被覆盖。改源仓库，再跑同步。",
        "",
        "| 项 | 值 |",
        "|---|---|",
        "| 来源 | `%s` |" % src.replace("\\", "/"),
        "| 源 commit | `%s` |" % head,
        "| 工作区 | %s |" % ("有未提交改动" if dirty else "干净"),
        "| 同步日期 | %s |" % date.today().isoformat(),
        "| 文件数 | %d |" % len(want),
        "",
        "复制范围：`include/` → `include/`（含 `include/arktcp/`）、",
        "`src/` → `src/`、`port/arkrtos/` → `port/`、`LICENSE`。",
        "",
        "**不含** `test/`（66 个宿主测试文件只在源仓库里跑）、`build/`、",
        "`docs/`、`examples/`、`tools/`、`Makefile` 与全部 `*.gcno` 构建残留。",
        "",
        "## 内核侧依赖",
        "",
        "端口层用到 `arkrtos_kernel_get_tick()`、`arkrtos_sched_lock/unlock()`、",
        "`arkrtos_task_delay()`（`kernelsrc/include/arkrtos_task.h`、`arkrtos.h`）。",
        "集成适配层在 `kernelsrc/components/ark_tcp/arkrtos_arktcp.{h,c}`，",
        "不随同步覆盖。开关：Kconfig `ARKRTOS_USE_ARK_TCP`（默认 n）。",
        "",
    ]
    with open(os.path.join(DST_ROOT, "VENDOR.md"), "w", encoding="utf-8",
              newline="\n") as f:
        f.write("\n".join(lines))
    print("已同步，VENDOR.md 已更新（源 commit %s）" % head[:12])
    return 0


if __name__ == "__main__":
    sys.exit(main())
