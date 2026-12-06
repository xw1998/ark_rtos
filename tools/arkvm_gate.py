#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ark_vm 解释器在内核里的端到端门禁（双目标）。

为什么要有这一层：`kernelsrc/components/arkvm/` 里放的是 vendored 合并产物
（arkvm_amalgam.h/.c），它与 ark_vm 源仓库之间唯一的联系就是
`tools/sync_arkvm.py`。宿主侧的单测跑在 ark_vm 自己的仓库里，证明的是
"解释器本身对不对"；它证明不了三件内核才有的事实：

  1. **适配层还对得上新 API**：arkrtos_arkvm.c 调的是公有 API，版本一换
     （0.1.0 加了 arkvm_run_burst / arkvm_range_ok 等）就必须重编一次，
     否则要么编不过、要么静默走到旧语义；
  2. **镜像真的能跑**：.arkvm 从 ramfs 读出来、装进 arena、独立任务执行，
     guest 的每一行输出都要和 golden 一致；
  3. **一份容器在两个架构上跑出同样的读数**：同一个 rv32i 容器在 LA64 与
     RV32 上由同一个解释器执行——这才是「一次编译、到处运行」的证据。

判据（任一不满足即 FAIL，退出码非 0）：
  * `[ARKVM] write hello|svc_demo|lx_demo rc=0`：三份 blob 都进了 ramfs；
  * `vm info` 打出的版本/commit/ABI 与 `arkrtos_arkvm_sync.h` 一致：
    vendored 副本不能与来源记录脱钩；
  * lx_demo（Linux 人格）的 guest 逐行 PASS，且
    `[VM] stat abi=linux insns=1762 ecalls=42 traps=0 blocks=0 wakes=0`
    **逐字相同**——这一支没有阻塞、没有时钟读数，指令数是确定量；
  * svc_demo（arkvm 人格）的七类系统服务逐行对上（event/sem/mq/timer/
    pool/fs/net/sync 各一行），`traps=0`、`wakes=2`；
  * 两个目标：linux 那一行必须**逐字相同**；arkvm 那一行的 insns/ecalls
    允许小幅差（guest 里含阻塞等待，等待轮数与调度时机有关——实测
    insns 36117~36119、ecalls 67~69、blocks 3~5），但 traps 必须为 0、
    wakes 必须为 2、偏差不超过 4；
  * 两次 `[VM] exit 0`；
  * 全程没有 UNEXPECTED / FATAL。

反假绿：
  * 每次运行都做**日志变异自检**：把 insns 改成 1、traps 改成 1、
    删掉 write 行、删掉 PASS 行、把 exit 0 改成 exit 1、把版本号改掉、
    删掉 mq 行——判据必须各自报红。这证明判据不是"看见关键字就绿"。
  * 跨目标一致性单独一条：把 RV32 的 linux stat 行改成别的数字，必须红。

已知干扰（不是本门禁引入的）：`[FS] format` 偶发 `last_error=-28`（ENOSPC，
约 1/5~1/6 次启动），那一轮 blob 不会落盘，自检自然报 `[VM] read … rc=-1`。
门禁对**这一种**失败最多重试 3 次启动，并在日志里记下重试次数；其它任何
失败一律直接红。根因另案（docs/ark_vm虚拟化应用接入.md「已知限制」）。

跑法（仓库根目录）：

    python tools/arkvm_gate.py            # 双目标各跑一次
    python tools/arkvm_gate.py --target loongarch64
"""

import argparse
import os
import re
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))

QEMU_DIR = os.environ.get("QEMU_DIR", r"D:/env/tools/qemu/qemu9/mingw64/bin")

TARGETS = {
    "loongarch64": {
        "qemu": os.path.join(QEMU_DIR, "qemu-system-loongarch64.exe"),
        "machine": ["-M", "virt", "-cpu", "la464", "-m", "256M"],
        "makefile": "example/qemu_loongarch64/Makefile",
        "build": os.path.join(ROOT, "build", "qemu_loongarch64"),
        "elf": "ark_qemu_la64.elf",
    },
    "riscv32": {
        "qemu": os.path.join(QEMU_DIR, "qemu-system-riscv32.exe"),
        "machine": ["-M", "virt", "-cpu", "rv32", "-m", "256M", "-bios", "none"],
        "makefile": "example/qemu_riscv32/Makefile",
        "build": os.path.join(ROOT, "build", "qemu_riscv32"),
        "elf": "ark_qemu_rv32.elf",
    },
}

SYNC_HEADER = os.path.join(ROOT, "kernelsrc", "include",
                           "arkrtos_arkvm_sync.h")

# 实测区间（09 次启动的读数）：36117~36119 / 67~69 / 3~5。
# 给一格余量，防不同调度序下的正常抖动；traps 与 wakes 必须是钉死的值。
INSNS_MIN, INSNS_MAX = 36113, 36123
ECALLS_MIN, ECALLS_MAX = 65, 73
BLOCKS_MIN, BLOCKS_MAX = 1, 9
INSNS_SPREAD = 4

RE_WRITE = re.compile(r"\[ARKVM\] write (\S+) rc=(\d+) bytes=(\d+)")
RE_INFO = re.compile(r"ark_vm (\S+) \((\w+)(\+dirty)?\) guest-abi=(\d+)")
RE_STAT = re.compile(
    r"\[VM\] stat abi=(\w+) insns=(\d+) ecalls=(\d+) traps=(\d+) "
    r"blocks=(\d+) wakes=(\d+)")
RE_EXIT = re.compile(r"\[VM\] exit (-?\d+)")

# svc_demo 的七类系统服务，各取一行"必须出现且值固定"的读数。
SVC_SENTINELS = [
    "[event] wait=0 bits=1",
    "[sem] timeout=-110",
    "[mq] recv=11223344/55667788",
    "[timer] wait=0",
    "[pool] first=0 free=7 total=8",
    "[fs] open-missing=-2",
    "[net] socket=-38",
    "[sync] relock=-35",
]
LX_SENTINELS = [
    "ok   sysname = Linux",
    "ok   getcwd -> \"/\"",
    "PASS uname01",
]

FS_FLAKE = "last_error=4294967268"   # -28 ENOSPC，见文件头「已知干扰」


def sync_header_values():
    """读生成头里的版本/commit/ABI，用来核对 guest 侧打出来的那行。"""
    vals = {}
    try:
        with open(SYNC_HEADER, encoding="utf-8") as f:
            for ln in f:
                m = re.match(r'^#define\s+ARKRTOS_ARKVM_(\w+)\s+(.+)$', ln)
                if m:
                    vals[m.group(1)] = m.group(2).strip().strip('"')
    except OSError:
        pass
    return vals


def fail(msg, log=""):
    print("FAIL: " + msg)
    if log:
        print("---- 串口原始输出（尾部 120 行） ----")
        print("\n".join(log.splitlines()[-120:]))
    return 1


def _free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def build(target):
    cfg = TARGETS[target]
    rc = subprocess.call(
        ["make", "-f", cfg["makefile"], "-j8", "USE_ARKVM=1"],
        cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    if rc != 0:
        raise SystemExit("构建失败（make -f %s USE_ARKVM=1）" % cfg["makefile"])


class Console(object):
    """QEMU 串口（TCP chardev）：wait=on，开机输出一行不丢。"""

    def __init__(self, target):
        cfg = TARGETS[target]
        self.port = _free_port()
        self.proc = subprocess.Popen(
            [cfg["qemu"]] + cfg["machine"] + [
                "-nographic",
                "-kernel", cfg["elf"],
                "-chardev",
                "socket,id=c0,host=127.0.0.1,port=%d,server=on,wait=on" % self.port,
                "-serial", "chardev:c0",
            ],
            # 相对文件名 + cwd=构建目录：仓库路径含非 ASCII，QEMU 在 Windows
            # 上打不开那种绝对路径且不报错（表现为永远连不上）。
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            cwd=cfg["build"])
        self.log = ""
        self.sock = None
        for _ in range(100):
            try:
                self.sock = socket.create_connection(("127.0.0.1", self.port), 0.2)
                break
            except OSError:
                time.sleep(0.1)
        if self.sock is None:
            raise SystemExit("连不上 QEMU 的 chardev 端口 %d" % self.port)
        self.sock.settimeout(0.2)

    def pump_until(self, marker, timeout, count=1):
        """读到 marker 出现 count 次或超时；返回是否达成。"""
        end = time.time() + timeout
        while time.time() < end:
            try:
                chunk = self.sock.recv(4096)
                if chunk:
                    self.log += chunk.decode("utf-8", "replace").replace("\r", "")
                    if self.log.count(marker) >= count:
                        return True
            except socket.timeout:
                pass
            except OSError:
                break
        return self.log.count(marker) >= count

    def close(self):
        try:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        except Exception:
            try:
                self.proc.kill()
            except Exception:
                pass


def stats(log):
    """把 [VM] stat 行按先后顺序变成 dict 列表（第一条是 lx_demo）。"""
    out = []
    for m in RE_STAT.finditer(log):
        out.append({
            "abi": m.group(1),
            "insns": int(m.group(2)),
            "ecalls": int(m.group(3)),
            "traps": int(m.group(4)),
            "blocks": int(m.group(5)),
            "wakes": int(m.group(6)),
        })
    return out


def judge(log, target, sync_vals):
    """判据全在这里：喂一份串口日志，返回 (ok, reason)。

    抽成纯函数是为了下面那些日志变异能复用同一份判据——变异只改日志，
    判据不动，这样"变异被抓到"才说明判据真的在看行为。
    """
    cfg = sync_vals

    # --- 1) 三份 blob 落盘 ---
    got = {}
    for m in RE_WRITE.finditer(log):
        got[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    for name in ("hello", "svc_demo", "lx_demo"):
        if name not in got:
            if FS_FLAKE in log:
                return False, "FS-FLAKE: %s 没写进去（[FS] format 报 ENOSPC）" % name
            return False, "没有 [ARKVM] write %s 行（blob 没落进 ramfs）" % name
        if got[name][0] != 0:
            return False, "写入 %s 失败 rc=%d" % (name, got[name][0])
        if got[name][1] <= 0:
            return False, "%s 字节数为 0" % name

    # --- 2) 来源版本对账 ---
    m = RE_INFO.search(log)
    if m is None:
        return False, "没有 vm info 行（arkrtos_arkvm_sync.h 没进镜像？）"
    ver, commit, dirty, abi = m.group(1), m.group(2), m.group(3), m.group(4)
    if cfg.get("VERSION") and ver != cfg["VERSION"]:
        return False, "vm info 版本 %s != 生成头 %s" % (ver, cfg["VERSION"])
    if cfg.get("COMMIT") and commit != cfg["COMMIT"]:
        return False, "vm info commit %s != 生成头 %s" % (commit, cfg["COMMIT"])
    if cfg.get("ABI_VERSION") and abi != cfg["ABI_VERSION"]:
        return False, "vm info guest-abi %s != 生成头 %s" % (abi, cfg["ABI_VERSION"])

    # --- 3) guest 输出 ---
    for s in LX_SENTINELS + SVC_SENTINELS:
        if s not in log:
            return False, "guest 输出缺一行：%s" % s

    # --- 4) 两次 stat / 两次 exit ---
    st = stats(log)
    if len(st) != 2:
        return False, "期望 2 条 [VM] stat，实际 %d 条" % len(st)
    lin, ark = st[0], st[1]
    if lin["abi"] != "linux":
        return False, "第一条 stat 的 abi 不是 linux（%s）" % lin["abi"]
    if ark["abi"] != "arkvm":
        return False, "第二条 stat 的 abi 不是 arkvm（%s）" % ark["abi"]

    # lx_demo：无阻塞、无时钟读数 ⇒ 指令数必须是确定量。
    if (lin["insns"], lin["ecalls"], lin["traps"], lin["blocks"], lin["wakes"]) \
            != (1762, 42, 0, 0, 0):
        return False, ("lx_demo 的读数不是确定值：insns=%d ecalls=%d traps=%d "
                       "blocks=%d wakes=%d" % (lin["insns"], lin["ecalls"],
                                               lin["traps"], lin["blocks"],
                                               lin["wakes"]))

    if ark["traps"] != 0:
        return False, "svc_demo traps=%d（guest 触发了未预期陷阱）" % ark["traps"]
    if ark["wakes"] != 2:
        return False, "svc_demo wakes=%d（阻塞唤醒次数不是 2）" % ark["wakes"]
    if not (INSNS_MIN <= ark["insns"] <= INSNS_MAX):
        return False, "svc_demo insns=%d 超出实测区间 [%d,%d]" % (
            ark["insns"], INSNS_MIN, INSNS_MAX)
    if not (ECALLS_MIN <= ark["ecalls"] <= ECALLS_MAX):
        return False, "svc_demo ecalls=%d 超出实测区间 [%d,%d]" % (
            ark["ecalls"], ECALLS_MIN, ECALLS_MAX)
    if not (BLOCKS_MIN <= ark["blocks"] <= BLOCKS_MAX):
        return False, "svc_demo blocks=%d 超出实测区间 [%d,%d]" % (
            ark["blocks"], BLOCKS_MIN, BLOCKS_MAX)

    exits = [int(x) for x in RE_EXIT.findall(log)]
    if exits != [0, 0]:
        return False, "两次 [VM] exit 不是 0/0：%s" % exits

    for bad in ("UNEXPECTED", "FATAL", "PANIC"):
        if bad in log:
            return False, "全程出现 %s" % bad
    if "vm: unknown subcommand" in log or "usage: vm" in log:
        return False, "shell 拒收 vm 子命令（vm info 没注册？）"
    return True, ""


def run_target(target, sync_vals, retries=3):
    """跑一次启动并判读；只对已知的 FS ENOSPC 抖动重试。"""
    for attempt in range(1, retries + 1):
        con = Console(target)
        try:
            # 两次 exit 都在开机自检里，约 3~6 s 出完；给足 40 s。
            con.pump_until("[VM] exit 0", 40.0, count=2)
            ok, why = judge(con.log, target, sync_vals)
            if ok:
                print("  %s: PASS（第 %d 次启动）" % (target, attempt))
                return con.log, None
            if why.startswith("FS-FLAKE") and attempt < retries:
                print("  %s: 已知 FS 抖动，重试（%d/%d）" % (target, attempt, retries))
                continue
            return con.log, why
        finally:
            con.close()
    return "", "重试用尽"


def flake_line(log):
    """取两条 stat 行原样文本，用于跨目标比较。"""
    return [m.group(0) for m in RE_STAT.finditer(log)]


def cross_check(logs):
    """两个目标的 linux 行必须逐字相同；arkvm 行允许小抖动但要同量级。"""
    lines = {t: flake_line(l) for t, l in logs.items()}
    if len(lines.get("loongarch64", [])) != 2 or len(lines.get("riscv32", [])) != 2:
        return False, "至少一个目标没拿到 2 条 stat 行"
    la_lin, rv_lin = lines["loongarch64"][0], lines["riscv32"][0]
    if la_lin != rv_lin:
        return False, "linux 人格读数跨目标不一致：\n  LA64 %s\n  RV32 %s" % (
            la_lin, rv_lin)
    la_ark = stats(logs["loongarch64"])[1]
    rv_ark = stats(logs["riscv32"])[1]
    if abs(la_ark["insns"] - rv_ark["insns"]) > INSNS_SPREAD:
        return False, "arkvm 人格 insns 跨目标差 %d > %d" % (
            abs(la_ark["insns"] - rv_ark["insns"]), INSNS_SPREAD)
    for k in ("traps", "wakes"):
        if la_ark[k] != rv_ark[k]:
            return False, "arkvm 人格 %s 跨目标不一致：%d vs %d" % (
                k, la_ark[k], rv_ark[k])
    return True, ""


def mutate_selftest(log, target, sync_vals):
    """日志变异自检：每条变异都必须被判据抓到。"""
    cases = [
        ("insns 归零", lambda s: re.sub(r"insns=1762", "insns=1", s, count=1)),
        ("traps 非零", lambda s: re.sub(
            r"(abi=arkvm insns=\d+ ecalls=\d+) traps=0",
            r"\1 traps=1", s, count=1)),
        ("删 write 行", lambda s: re.sub(r"\[ARKVM\] write lx_demo[^\n]*\n", "",
                                       s, count=1)),
        ("删 PASS 行", lambda s: s.replace("PASS uname01", "PASS nope01", 1)),
        ("exit 改 1", lambda s: s.replace("[VM] exit 0", "[VM] exit 1", 1)),
        ("版本改掉", lambda s: re.sub(r"ark_vm (\S+) \(",
                                    "ark_vm 9.9.9 (", s, count=1)),
        ("删 mq 读数", lambda s: re.sub(r"\[mq\] recv[^\n]*\n", "", s, count=1)),
    ]
    bad = []
    for name, fn in cases:
        ok, _ = judge(fn(log), target, sync_vals)
        if ok:
            bad.append(name)
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", choices=sorted(TARGETS), action="append",
                    help="只跑指定目标（可重复）；缺省全跑")
    ap.add_argument("--no-build", action="store_true")
    args = ap.parse_args()

    targets = args.target or ["loongarch64", "riscv32"]
    sync_vals = sync_header_values()
    if not sync_vals.get("COMMIT"):
        print("FAIL: 读不到 %s（先跑 tools/sync_arkvm.py --apply）"
              % os.path.relpath(SYNC_HEADER, ROOT))
        return 1

    if not args.no_build:
        for t in targets:
            build(t)

    logs = {}
    for t in targets:
        print("== %s ==" % t)
        log, why = run_target(t, sync_vals)
        if why:
            return fail("%s: %s" % (t, why), log)

        # 反假绿：判据自己先过一遍变异。
        missed = mutate_selftest(log, t, sync_vals)
        if missed:
            return fail("%s: 判据没抓到这些变异：%s" % (t, ", ".join(missed)), log)
        print("  日志变异自检 7/7 抓到")
        logs[t] = log

    if len(logs) == 2:
        ok, why = cross_check(logs)
        print("  跨目标一致性：" + ("PASS" if ok else "FAIL"))
        if not ok:
            return fail(why)
        # 跨目标判据也要自证：把 RV32 的 linux 行改一个数字，必须红。
        broken = dict(logs)
        broken["riscv32"] = re.sub(r"insns=1762", "insns=1763",
                                   logs["riscv32"], count=1)
        ok2, _ = cross_check(broken)
        if ok2:
            return fail("跨目标判据没抓到 insns 差 1")
        print("  跨目标判据变异自检 1/1 抓到")

    print("ARKVM-GATE OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
