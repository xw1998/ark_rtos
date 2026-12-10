#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""i.MX6ULL（Cortex-A7）**分页后端**门禁：每空间页表 / 4 KB 小页 / 帧池。

为什么需要这一道
----------------
`imx6ul-kernel`（`tools/qemu_a7_kernel_gate.py`）证明的是调度、SVC 与每任务
MMU 表；`imx6ul-paging` 这一档走的是**另一份 port**：`ARKRTOS_USE_PAGING=1`
时 `arkrtos_a7_paging.c` 接管 TTBR0，App 窗口 VA（0x40000000，4 MB）在每个
空间里整段换成 4 KB 小页，帧来自板级帧池（0x89000000 起 4096 帧）。这份
port 的每一处都容易「看起来没崩、其实翻译错了」：

  * 小页描述符的 TEX 位与段描述符**不在同一位置**（段 TEX@14:12，小页
    TEX@8:6）—— 写错会把 PA 第 12 位顶掉，整窗平移一页，读到的数据仍是
    「某个合法页面」，不产生异常；
  * 帧池记账错位（多算/少算一个窗口）不会立刻崩，只会在第二个空间激活
    时才把别人的帧分出去；
  * 释放空间若不还帧，跑几轮 exec 就把池子抽干；
  * 释放后的帧若不清零，下一个空间能读到上一个空间的字节（跨 App 泄漏）。

所以必须有一份「同一 VA、两个空间、写读对账」的串口证据，且门禁逐条判。
`example/qemu_imx6ull_ark/main.c` 的 `a7pg_probe()` 在开调度之前打六行
`[PG]`，本门禁把每一列与**板级几何求出来的期望值**对比（不是抄一串常数）：

  [PG] spaces=S pool=U0 pairs=P
  [PG] act0=RC wr_a=1
  [PG] act1=RC zero=1 wr_b=1
  [PG] iso=1 used0=U0 used1=U1
  [PG] rel=RC used2=U2 re=RC used3=U3 zero2=1 keep=1

期望值（`board/imx6ull_100ask/arkrtos_board_config.h`）：

  S  = ARKRTOS_PAGING_APPS_MAX
  P  = ARKRTOS_A7_PG_WIN_SIZE / 8192        （一对 = 2 个 4 KB 页）
  U0 = 0                                    （探针在任何激活之前读）
  U1 = 2 * ARKRTOS_A7_PG_WIN_SIZE / 4096    （两个空间各占满整窗）
  U2 = U1 / 2                               （释放一个空间：掉回一个窗口）
  U3 = U1                                   （重新激活：又拿回一整窗）

另外仍判「内核还在正常跑」的四条（A 轮次、B 唤醒、svc_ok、d_tick/d_ms），
因为页表装错时最先坏掉的往往不是探针本身，而是切表之后的内核代码取指。

边界
----
- QEMU 是 L2 载体，不是真硅（`docs/验证载体分级.md`）。
- 本档测的是**后端**（窗口/页表/帧池/释放），不是 App 装载：用户任务在
  这一档还没有绑定到空间（`arkrtos_paging_bind_task` 的调用点在 ELF 装载
  那一档），所以 `[U]`/`[F]` 的用户指针校验拒绝是**预期**行为，不在这一档判。
- MMU 按任务表（`ARKRTOS_USE_MMU_PER_TASK`）与 PAGING 互斥，本档强制
  `MMU=0`；那份 port 由 `imx6ul-kernel` 的第二档覆盖。

用法
----
    py -3 tools/qemu_a7_paging_gate.py
    py -3 tools/qemu_a7_paging_gate.py --qemu "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe"
    py -3 tools/qemu_a7_paging_gate.py --toolchain "D:/AItools/msys2/msys64/ucrt64/bin" --keep

退出码 0 = 全过；1 = 缺工具链、编译失败、读数不符、自检没抓住坏日志。
缺工具链或 QEMU 一律 FAIL，不跳过 —— 跳过会把「没验」写成「通过」。
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

MAKEFILE = "example/qemu_imx6ull_ark/Makefile"
BUILD_REL = os.path.join("build", "qemu_imx6ull_ark_pg")
ELF_REL = os.path.join(BUILD_REL, "ark_imx6ull_kernel.elf")

BOARD_HDR = os.path.join("board", "imx6ull_100ask", "arkrtos_board_config.h")
PAGE_BYTES = 4096           # A7PG_PAGE_SIZE
PAIR_BYTES = 2 * PAGE_BYTES # 一对 = ROM 页 + RAM 页

DEFAULT_ARMGCC = "D:/AItools/msys2/msys64/ucrt64/bin"
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe",
    "C:/Program Files/qemu/qemu-system-arm.exe",
)

MACHINE = "mcimx6ul-evk"
CPU = "cortex-a7"
ICOUNT = "shift=3"
RUN_SECONDS = 60

ROUND_MS = 500
TICK_PERIOD_US = 500
EXPECT_D_TICK = ROUND_MS * 1000 // TICK_PERIOD_US
DT_TOL = 100
DMS_TOL = 30
MIN_A_ROUNDS = 6
MIN_B_WAKES = 5

FAILURES = []


def ok(detail, tag="imx6ul-paging"):
    print("ok   %-18s %s" % (tag, detail))


def bad(detail, tag="imx6ul-paging"):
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


def _header_int(text, name):
    """从板级头里取一个 `#define NAME <算术表达式>` 的值（只允许数字/乘/括号）。"""
    m = re.search(r"#define\s+%s\s+([0-9uU()* \t+]+)" % re.escape(name), text)
    if not m:
        return None
    expr = m.group(1).strip()
    if not re.fullmatch(r"[0-9uU()*+ \t]+", expr):
        return None
    expr = expr.replace("u", "").replace("U", "")
    try:
        return int(eval(expr, {"__builtins__": {}}, {}))
    except Exception:
        return None


def load_geometry():
    """从板级头求期望值；取不到就返回 None（门禁直接判红，不猜）。"""
    path = os.path.join(ROOT, BOARD_HDR)
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            text = fh.read()
    except OSError:
        return None
    spaces = _header_int(text, "ARKRTOS_PAGING_APPS_MAX")
    win_size = _header_int(text, "ARKRTOS_A7_PG_WIN_SIZE")
    pool = _header_int(text, "ARKRTOS_A7_PG_POOL_FRAMES")
    if not spaces or not win_size or not pool:
        return None
    if (win_size % PAIR_BYTES) != 0 or (win_size % PAGE_BYTES) != 0:
        return None
    win_pages = win_size // PAGE_BYTES
    if (2 * win_pages) > pool:
        return None
    return {
        "spaces": spaces,
        "pairs": win_size // PAIR_BYTES,
        "win_pages": win_pages,
        "pool": pool,
        "used0": 0,
        "used1": 2 * win_pages,
        "used2": win_pages,
        "used3": 2 * win_pages,
    }


def _ints(text, pattern):
    return [int(v) for v in re.findall(pattern, text)]


def _probe_problems(text, geo):
    """六行 [PG] 的逐列对账。geo 必非 None（调用方先判）。"""
    problems = []

    head = re.findall(r"\[PG\] spaces=(\d+) pool=(\d+) pairs=(\d+)", text)
    if len(head) != 1:
        problems.append("`[PG] spaces/pool/pairs` 行数 %d != 1（探针没跑或跑了两次）"
                        % len(head))
    else:
        spaces, pool_used, pairs = (int(v) for v in head[0])
        if spaces != geo["spaces"]:
            problems.append("[PG] spaces=%d != %d（地址空间数不对）"
                            % (spaces, geo["spaces"]))
        if pairs != geo["pairs"]:
            problems.append("[PG] pairs=%d != %d（窗口页对账不上：窗口大小或页大小变了）"
                            % (pairs, geo["pairs"]))
        if pool_used != geo["used0"]:
            problems.append("[PG] pool=%d != %d（激活前帧池应为空，说明初始化阶段就漏帧）"
                            % (pool_used, geo["used0"]))

    act0 = re.findall(r"\[PG\] act0=(-?\d+) wr_a=(\d)", text)
    if len(act0) != 1:
        problems.append("`[PG] act0/wr_a` 行数 %d != 1" % len(act0))
    else:
        rc, wr_a = int(act0[0][0]), int(act0[0][1])
        if rc != 0:
            problems.append("[PG] act0 rc=%d != 0（space 0 装不上）" % rc)
        if wr_a != 1:
            problems.append("[PG] wr_a=0（space 0 窗口写进去读不回来）")

    act1 = re.findall(r"\[PG\] act1=(-?\d+) zero=(\d) wr_b=(\d)", text)
    if len(act1) != 1:
        problems.append("`[PG] act1/zero/wr_b` 行数 %d != 1" % len(act1))
    else:
        rc, zero, wr_b = int(act1[0][0]), int(act1[0][1]), int(act1[0][2])
        if rc != 0:
            problems.append("[PG] act1 rc=%d != 0（space 1 装不上）" % rc)
        if zero != 1:
            problems.append("[PG] zero=0（space 1 的窗口不是零：帧池没清零或窗口没换）")
        if wr_b != 1:
            problems.append("[PG] wr_b=0（space 1 窗口写进去读不回来）")

    iso = re.findall(r"\[PG\] iso=(\d) used0=(\d+) used1=(\d+)", text)
    if len(iso) != 1:
        problems.append("`[PG] iso/used0/used1` 行数 %d != 1" % len(iso))
    else:
        iso_v, used0, used1 = (int(v) for v in iso[0])
        if iso_v != 1:
            problems.append("[PG] iso=0（切回 space 0 读到的不是自己写的值："
                            "两个空间共用同一帧）")
        if used0 != geo["used0"]:
            problems.append("[PG] used0=%d != %d（激活前帧池读数不对）"
                            % (used0, geo["used0"]))
        if used1 != geo["used1"]:
            problems.append("[PG] used1=%d != %d（两个空间应各占满整窗）"
                            % (used1, geo["used1"]))

    rel = re.findall(r"\[PG\] rel=(-?\d+) used2=(\d+) re=(-?\d+) used3=(\d+) "
                     r"zero2=(\d) keep=(\d)", text)
    if len(rel) != 1:
        problems.append("`[PG] rel/used2/re/used3/zero2/keep` 行数 %d != 1"
                        % len(rel))
    else:
        rc_rel, used2, rc_re, used3, zero2, keep = (int(v) for v in rel[0])
        if rc_rel != 0:
            problems.append("[PG] rel rc=%d != 0（释放空间失败）" % rc_rel)
        if used2 != geo["used2"]:
            problems.append("[PG] used2=%d != %d（释放一个空间后帧没还回池子）"
                            % (used2, geo["used2"]))
        if rc_re != 0:
            problems.append("[PG] re rc=%d != 0（释放后重新激活失败）" % rc_re)
        if used3 != geo["used3"]:
            problems.append("[PG] used3=%d != %d（重新激活没有拿回整窗）"
                            % (used3, geo["used3"]))
        if zero2 != 1:
            problems.append("[PG] zero2=0（重新拿到的帧带着上一个空间的字节：跨空间泄漏）")
        if keep != 1:
            problems.append("[PG] keep=0（释放/重建 space 1 后 space 0 的内容被动了）")

    return problems


def judge(text, geo):
    """判串口文本。返回问题列表（空 = 全中）。这段被自检复用。"""
    problems = []

    if geo is None:
        problems.append("板级几何取不到（%s 里的 PAGING 宏没解析出来）" % BOARD_HDR)
        return problems

    if "[ark] mcimx6ul-evk cortex-a7 bring-up" not in text:
        problems.append("缺内核 bring-up 横幅（镜像没跑到 main）")

    if "[A7 FATAL]" in text:
        m = re.search(r"\[A7 FATAL\][^\n]*", text)
        problems.append("出现致命异常：%s" % (m.group(0)[:120] if m else "[A7 FATAL]"))

    if "[STK]" in text:
        problems.append("栈守卫报警（[STK]）：上下文栈余量不足")

    problems.extend(_probe_problems(text, geo))

    # 切表之后内核必须还在正常跑：探针全绿但内核停摆 = 页表把内核也换掉了。
    a_rounds = len(re.findall(r"\[A\] round=(\d+)", text))
    if a_rounds < MIN_A_ROUNDS:
        problems.append("[A] 打印只有 %d 轮 < %d（内核没跑够窗口）"
                        % (a_rounds, MIN_A_ROUNDS))

    b_wakes = len(re.findall(r"\[B\] woke, round=(\d+)", text))
    if b_wakes < MIN_B_WAKES:
        problems.append("[B] 唤醒只有 %d 次 < %d（任务切换没跑通）"
                        % (b_wakes, MIN_B_WAKES))

    if re.search(r"SVC_MISMATCH", text):
        problems.append("SVC 通路失配（帧解析歪了）")
    n_ok = len(re.findall(r"svc_ok", text))
    if n_ok < MIN_B_WAKES:
        problems.append("svc_ok 只有 %d 次 < %d（SVC 通路没测到）"
                        % (n_ok, MIN_B_WAKES))

    dticks = [v for v in _ints(text, r"d_tick=(\d+)") if v != 0]
    if len(dticks) < MIN_A_ROUNDS - 1:
        problems.append("d_tick 读数不足（拿到 %d 个非零值）" % len(dticks))
    else:
        lo = EXPECT_D_TICK - DT_TOL
        hi = EXPECT_D_TICK + DT_TOL
        off = [v for v in dticks if v < lo or v > hi]
        if off:
            problems.append("d_tick 越界 %s，应在 [%d, %d]（节拍周期不准）"
                            % (off[:6], lo, hi))

    dms = [v for v in _ints(text, r"d_ms=(\d+)") if v != 0]
    if len(dms) < MIN_A_ROUNDS - 1:
        problems.append("d_ms 读数不足（拿到 %d 个非零值）" % len(dms))
    else:
        off = [v for v in dms if v < ROUND_MS - DMS_TOL or v > ROUND_MS + DMS_TOL]
        if off:
            problems.append("d_ms 越界 %s，应在 [%d, %d]（毫秒换算不准）"
                            % (off[:6], ROUND_MS - DMS_TOL, ROUND_MS + DMS_TOL))

    return problems


def _synthetic(spaces=4, pool=0, pairs=512, act0=0, wr_a=1, act1=0, zero=1,
               wr_b=1, iso=1, used0=0, used1=2048, rc_rel=0, used2=1024,
               rc_re=0, used3=2048, zero2=1, keep=1, drop_probe=False,
               a_rounds=8, b_wakes=7, d_tick=1000, d_ms=500, mismatch=False,
               fatal=False, stk=False):
    lines = [
        "[a7] gic enabled, typer=00000404 timer ppi=29/30 vbar=80000080",
    ]
    if not drop_probe:
        lines += [
            "[PG] spaces=%d pool=%d pairs=%d" % (spaces, pool, pairs),
            "[PG] act0=%d wr_a=%d" % (act0, wr_a),
            "[PG] act1=%d zero=%d wr_b=%d" % (act1, zero, wr_b),
            "[PG] iso=%d used0=%d used1=%d" % (iso, used0, used1),
            "[PG] rel=%d used2=%d re=%d used3=%d zero2=%d keep=%d"
            % (rc_rel, used2, rc_re, used3, zero2, keep),
        ]
    lines += [
        "",
        "[ark] mcimx6ul-evk cortex-a7 bring-up",
        "[ark] task_a=1 task_b=2 sem=19922944 sysclk=62500000 tick_us=500",
    ]
    for r in range(a_rounds):
        dt = 0 if r == 0 else d_tick
        dm = 0 if r == 0 else d_ms
        verdict = "SVC_MISMATCH" if (mismatch and r == 3) else "svc_ok"
        lines.append("[A] round=%d tick=%d d_tick=%d ms=%d d_ms=%d ms_svc=%d %s"
                     % (r, r * dt, dt, r * dm, dm, r * dm, verdict))
        if r < b_wakes:
            lines.append("[B] woke, round=%d tick=%d" % (r + 1, r * dt + 18))
    if fatal:
        lines.append("")
        lines.append("[A7 FATAL] dabt pc=0x8000AD8C psr=0x60000113 "
                     "lr=0x8000AD88 r0=0x00000000 depth=1")
    if stk:
        lines.append("[STK] context stack low margin low=0x80204b18 margin=12B")
    return "\n".join(lines) + "\n"


def self_check():
    """判定函数必须能抓住每一类退化；写松了这里先红。"""
    geo = load_geometry()
    if geo is None:
        bad("self-check: 板级几何取不到（%s）" % BOARD_HDR)
        return False

    good = _synthetic()
    if judge(good, geo):
        bad("self-check: 好日志被判 FAIL，判定写反了（%s）"
            % "; ".join(judge(good, geo)))
        return False

    cases = [
        ("探针没跑（缺 [PG]）", _synthetic(drop_probe=True)),
        ("空间数不对", _synthetic(spaces=2)),
        ("窗口页对数不对", _synthetic(pairs=256)),
        ("激活前帧池不空", _synthetic(pool=1024, used0=1024)),
        ("space 0 装不上", _synthetic(act0=-1)),
        ("space 0 窗口写读不回", _synthetic(wr_a=0)),
        ("space 1 装不上", _synthetic(act1=-1)),
        ("space 1 窗口非零", _synthetic(zero=0)),
        ("space 1 窗口写读不回", _synthetic(wr_b=0)),
        ("两个空间共用同一帧", _synthetic(iso=0, keep=0)),
        ("used1 少一个窗口", _synthetic(used1=1024)),
        ("释放失败", _synthetic(rc_rel=-4)),
        ("释放后帧没还", _synthetic(used2=2048)),
        ("重新激活失败", _synthetic(rc_re=-1)),
        ("重新激活没拿回整窗", _synthetic(used3=1024)),
        ("重新拿到的帧带旧字节", _synthetic(zero2=0)),
        ("space 0 内容被动了", _synthetic(keep=0)),
        ("出现致命异常", _synthetic(fatal=True)),
        ("栈守卫报警", _synthetic(stk=True)),
        ("SVC 失配", _synthetic(mismatch=True)),
        ("节拍周期不准", _synthetic(d_tick=1400)),
        ("毫秒换算不准", _synthetic(d_ms=700)),
        ("A 轮次不够", _synthetic(a_rounds=2, b_wakes=1)),
        ("B 唤醒不够", _synthetic(b_wakes=2)),
    ]
    caught = sum(1 for _, text in cases if judge(text, geo))
    if caught != len(cases):
        missing = [n for n, text in cases if not judge(text, geo)]
        bad("self-check: 只抓住 %d/%d 类退化，漏：%s"
            % (caught, len(cases), ", ".join(missing)))
        return False
    return True


def build(toolchain, outdir):
    env = dict(os.environ)
    env["TOOLCHAIN"] = toolchain
    # make 的命令行参数必须是正斜杠：sh 里反斜杠会被当转义符，
    # `mkdir -p build\qemu_...` 会造出一个叫 buildqemu_... 的目录。
    args = ["make", "-f", MAKEFILE, "PRIV=1", "PAGING=1",
            "BUILD=" + BUILD_REL.replace(os.sep, "/")]
    r = subprocess.run(args, cwd=ROOT, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       timeout=1800)
    if r.returncode != 0:
        bad("build failed: %s" % r.stdout.decode("utf-8", "replace")[-500:])
        return None
    elf = os.path.join(ROOT, ELF_REL)
    if not os.path.isfile(elf):
        bad("build 没产出 %s" % ELF_REL)
        return None
    # -kernel 只吃裸文件名：含中文的绝对路径 QEMU 打不开，所以拷进临时目录跑。
    name = "ark_imx6ull_kernel_pg.elf"
    dst = os.path.join(outdir, name)
    shutil.copyfile(elf, dst)
    return dst


def run_qemu(qemu, outdir, elfname="ark_imx6ull_kernel_pg.elf"):
    try:
        r = subprocess.run([qemu, "-M", MACHINE, "-m", "512M",
                            "-display", "none", "-icount", ICOUNT,
                            "-serial", "stdio", "-kernel", elfname],
                           cwd=outdir, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=RUN_SECONDS)
        return r.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as exc:
        # 内核是无限循环，超时是正常路径；收下它已经吐出来的部分。
        raw = exc.output or b""
        return raw.decode("utf-8", "replace") if isinstance(raw, bytes) else str(raw)


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--toolchain", default=DEFAULT_ARMGCC)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)

    if not self_check():
        print("\nQEMU-A7-PAGING-GATE FAIL (parser self-check)")
        return 1

    geo = load_geometry()
    if geo is None:
        bad("板级几何取不到（%s）" % BOARD_HDR)
        print("\nQEMU-A7-PAGING-GATE FAIL (board geometry)")
        return 1

    qemu = find_qemu(args.qemu)
    toolchain = find_gcc(args.toolchain)
    if not qemu:
        bad("qemu-system-arm not found (tried %s)" % ", ".join(QEMU_CANDIDATES))
    if not toolchain:
        bad("arm-none-eabi-gcc not found (tried %s)" % args.toolchain)
    if FAILURES:
        print("\nQEMU-A7-PAGING-GATE FAIL (toolchain missing)")
        return 1

    outdir = tempfile.mkdtemp(prefix="imx6ul_a7_paging_")
    try:
        elf = build(toolchain, outdir)
        if not elf:
            print("\nQEMU-A7-PAGING-GATE FAIL (build)")
            return 1
        txt = run_qemu(qemu, outdir)
        problems = judge(txt, geo)
        if problems:
            bad("serial reading: %s | got: %r"
                % ("; ".join(problems), txt[-600:]))
            print("\nQEMU-A7-PAGING-GATE FAIL (reading)")
            return 1
        ok("window iso (space0/space1 disjoint), frame pool %d/%d (2 win), "
           "release/re-activate %d/%d (fresh zeroed), %d pairs, S=%d, "
           "tick+switch+SVC alive on %s"
           % (geo["used1"], geo["pool"], geo["used2"], geo["used3"],
              geo["pairs"], geo["spaces"], MACHINE))
    finally:
        if args.keep:
            print("run dir kept: %s" % outdir)
        else:
            shutil.rmtree(outdir, ignore_errors=True)

    print("QEMU-A7-PAGING-GATE OK (per-space page tables + frame pool on %s)"
          % MACHINE)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
