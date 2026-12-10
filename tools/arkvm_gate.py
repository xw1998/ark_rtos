#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ark_vm 解释器在内核里的端到端门禁（SoC 双目标 + MCU 单目标）。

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

MCU 档（qemu_mps2_an386，Cortex-M4）：`vm` 命令、映像与 VFS 在 MCU 级目标
上同样要能跑，而且要跑两套构建：

  * 默认档（ARKVM_NO_LINUX=0）：三份 blob 都落盘，linux 人格也照跑；
  * 裁档（ARKVM_NO_LINUX=1）：lx_demo 不编进镜像，`vm info` 必须打出
    `linux=off (trimmed)`，且 `vm run --linux` 必须在解析路径之前就被明确
    拒绝——「读不到文件」不是可接受的替代答案。

同一个 rv32i 容器在 LA64 / RV32 / Cortex-M4 三处跑出同一条 `abi=linux` 读数，
这是「一次编译、到处运行」跨架构的第三条证据。

跑法（仓库根目录）：

    python tools/arkvm_gate.py                       # 四个目标全跑
    python tools/arkvm_gate.py --target loongarch64  # 只跑一个（可重复）
    python tools/arkvm_gate.py --target mps2_an386 --target mps2_an386_nolinux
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

QEMU_DIR = os.environ.get("QEMU_DIR", r"D:/AItools/msys2/msys64/ucrt64/bin")
# GNU make 在 msys2 的 usr/bin（Git Bash 自带的 PATH 里没有它）。
MSYS2_USR_BIN = os.environ.get("MSYS2_USR_BIN", r"D:/AItools/msys2/msys64/usr/bin")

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
    # MCU 档：同一份 rv32i 容器在 Cortex-M4 上执行，串口是 CMSDK APB UART0
    # （轮询收发）。-serial chardev:c0 与 SoC 档同一套 socket 夹具。
    "mps2_an386": {
        "qemu": os.path.join(QEMU_DIR, "qemu-system-arm.exe"),
        "machine": ["-M", "mps2-an386", "-cpu", "cortex-m4"],
        "makefile": "example/qemu_mps2_an386/Makefile",
        "build": os.path.join(ROOT, "build", "qemu_mps2_an386"),
        "elf": "ark_qemu_m4.elf",
        "make_vars": ["USE_ARKVM=1"],
    },
    "mps2_an386_nolinux": {
        "qemu": os.path.join(QEMU_DIR, "qemu-system-arm.exe"),
        "machine": ["-M", "mps2-an386", "-cpu", "cortex-m4"],
        "makefile": "example/qemu_mps2_an386/Makefile",
        # 独立构建目录：两套开关的 .o 不能混（CFLAGS 指纹会互相顶掉，
        # 后构建的那套会把前一套的镜像覆盖掉，判读就张冠李戴了）。
        "build": os.path.join(ROOT, "build", "qemu_mps2_an386_nolinux"),
        "elf": "ark_qemu_m4.elf",
        "make_vars": ["USE_ARKVM=1", "ARKVM_NO_LINUX=1",
                      "BUILD=build/qemu_mps2_an386_nolinux"],
        "trimmed": True,
    },
}

# 两套判据口径。差别全部写在数据里，判据函数本身只有一条路径。
# SoC 档的开机自检跑两支（lx_demo、svc_demo），linux 那条在看板上是第一条。
PROFILE_SOC = {
    "writes": ("hello", "svc_demo", "lx_demo"),
    "abis": ("linux", "arkvm"),
    "first_stat": (1762, 42, 0, 0, 0),   # lx_demo：无阻塞、无时钟读数
    "linux_index": 0,
    "exits": 2,
    "need": (),
    "info": (),
    "mutate_insns": "insns=1762",
}
# MCU 档多跑一支最小的 hello（先证明「装载→执行→退出」这条路通，再跑重活）：
#   hello(arkvm, 429) -> lx_demo(linux, 1762) -> svc_demo(arkvm, ~36118)
PROFILE_MCU = {
    "writes": ("hello", "svc_demo", "lx_demo"),
    "abis": ("arkvm", "linux", "arkvm"),
    "first_stat": (429, 2, 0, 0, 0),
    "linux_index": 1,
    "exits": 3,
    "need": (),
    "info": (),
    "mutate_insns": "insns=429",
}
# 裁档：没有 lx_demo，只剩 hello 与 svc_demo，且 --linux 必须被明确拒绝。
PROFILE_TRIM = {
    "writes": ("hello", "svc_demo"),
    "abis": ("arkvm", "arkvm"),
    "first_stat": (429, 2, 0, 0, 0),      # hello：一次性小程序，读数确定
    "linux_index": None,
    "exits": 2,
    "need": ("vm run: --linux not available in this build",),
    "info": ("personalities: arkvm=on linux=off (trimmed)",),
    "mutate_insns": "insns=429",
}


def profile_of(target):
    """目标 -> 判据口径。三个数据块，判据函数本身不分档。"""
    t = TARGETS[target]
    if t.get("trimmed"):
        return PROFILE_TRIM
    return PROFILE_MCU if target.startswith("mps2_") else PROFILE_SOC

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
    mk = os.path.join(MSYS2_USR_BIN, "make.exe" if os.name == "nt" else "make")
    if not os.path.isfile(mk):
        mk = "make"
    args = [mk, "-f", cfg["makefile"], "-j8"] + cfg.get("make_vars", ["USE_ARKVM=1"])
    # 交叉 gcc（riscv64-unknown-elf / arm-none-eabi）是 MSYS2 ucrt64 构建，
    # cc1.exe / as.exe 依赖同目录的 DLL；这些工具链的 bin 目录不在 ucrt64/bin
    # 里时必须把 ucrt64/bin 显式前置，否则 gcc 会 rc=1 静默失败——而且错误
    # 信息会错报成「Cannot create temporary file in C:\Windows\: Permission
    # denied」，看起来像临时目录问题，实际是 cc1 起不来。
    env = dict(os.environ)
    path = env.get("PATH", "")
    parts = [p for p in (QEMU_DIR, MSYS2_USR_BIN,
                         os.path.dirname(QEMU_DIR)) if p]
    have = path.split(os.pathsep)
    env["PATH"] = os.pathsep.join([p for p in parts if p not in have] + [path])
    # 临时文件一律落 D:/AItools/tmp（不允许往 C 盘写）。
    tmp = env.get("ARKRTOS_TMP") or r"D:/AItools/tmp"
    for k in ("TMP", "TEMP", "TMPDIR"):
        env[k] = tmp
    rc = subprocess.call(args, cwd=ROOT, env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    if rc != 0:
        raise SystemExit("构建失败（%s）" % " ".join(args))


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
    判据不动，这样"变异被抓到"才说明判据真的在看行为。档位差异（跑不跑
    linux 人格）只体现在 PROFILE_* 的数据里，判据只有一条路径。
    """
    cfg = sync_vals
    prof = profile_of(target)

    # --- 1) blob 落盘 ---
    got = {}
    for m in RE_WRITE.finditer(log):
        got[m.group(1)] = (int(m.group(2)), int(m.group(3)))
    for name in prof["writes"]:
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

    # --- 3) 档位专属的固定文本 ---
    # 裁档必须让「不带的那个能力」在日志里**明确说出来**：既要有
    # personalities 的 off，也要有拒装的原文。少了任何一条，裁剪就成了
    # 静默降级。
    for s in prof["info"] + prof["need"]:
        if s not in log:
            return False, "缺少档位应有的输出：%s" % s

    # --- 4) guest 输出 ---
    for s in SVC_SENTINELS:
        if s not in log:
            return False, "guest 输出缺一行：%s" % s
    if "linux" in prof["abis"]:
        for s in LX_SENTINELS:
            if s not in log:
                return False, "guest 输出缺一行：%s" % s
    else:
        # 反向断言：裁档里 linux 人格的 guest 输出一行都不许出现，
        # 否则说明 --linux 其实跑了（判据就自相矛盾了）。
        for s in LX_SENTINELS:
            if s in log:
                return False, "裁档里出现了 linux guest 输出：%s" % s

    # --- 5) stat 条数与人格顺序 ---
    st = stats(log)
    if len(st) != len(prof["abis"]):
        return False, "期望 %d 条 [VM] stat，实际 %d 条" % (len(prof["abis"]), len(st))
    if tuple(x["abi"] for x in st) != prof["abis"]:
        return False, "stat 人格顺序不是 %s：%s" % (
            "/".join(prof["abis"]), [x["abi"] for x in st])
    ark = st[-1]

    # 第一条 stat：无阻塞的那一支，读数是确定量，必须逐位相同。
    first = st[0]
    if (first["insns"], first["ecalls"], first["traps"], first["blocks"],
            first["wakes"]) != prof["first_stat"]:
        return False, ("第一条 stat 的读数不是确定值：insns=%d ecalls=%d "
                       "traps=%d blocks=%d wakes=%d" % (
                           first["insns"], first["ecalls"], first["traps"],
                           first["blocks"], first["wakes"]))

    # linux 支（lx_demo）：没有阻塞、没有时钟读数 ⇒ 指令数跨架构必须是同一个值。
    if prof["linux_index"] is not None:
        lin = st[prof["linux_index"]]
        if (lin["insns"], lin["ecalls"], lin["traps"], lin["blocks"],
                lin["wakes"]) != (1762, 42, 0, 0, 0):
            return False, ("lx_demo 的读数不是确定值：insns=%d ecalls=%d "
                           "traps=%d blocks=%d wakes=%d" % (
                               lin["insns"], lin["ecalls"], lin["traps"],
                               lin["blocks"], lin["wakes"]))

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
    if exits != [0] * prof["exits"]:
        return False, "每次 [VM] exit 不是 0：%s" % exits

    for bad in ("UNEXPECTED", "FATAL", "PANIC"):
        if bad in log:
            return False, "全程出现 %s" % bad
    if "vm: unknown subcommand" in log or "usage: vm" in log:
        return False, "shell 拒收 vm 子命令（vm info 没注册？）"
    return True, ""


def run_target(target, sync_vals, retries=3):
    """跑一次启动并判读；只对已知的 FS ENOSPC 抖动重试。"""
    for attempt in range(1, retries + 1):
        prof = profile_of(target)
        con = Console(target)
        try:
            # 每次 exit 都在开机自检里，约 3~15 s 出完（MCU 档慢一些）。
            con.pump_until("[VM] exit 0", 40.0, count=prof["exits"])
            ok, why = judge(con.log, target, sync_vals)
            if ok:
                print("  %s: PASS（第 %d 次启动）" % (target, attempt))
                return con.log, None
            if why.startswith("FS-FLAKE") and attempt < retries:
                print("  %s: 已知 FS 抖动，重试（%d/%d）：%s" % (target, attempt, retries, why))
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
    prof = profile_of(target)
    last_write = prof["writes"][-1]
    cases = [
        ("insns 归零",
         lambda s: s.replace(prof["mutate_insns"], "insns=1", 1)),
        ("traps 非零", lambda s: re.sub(
            r"(abi=arkvm insns=\d+ ecalls=\d+) traps=0",
            r"\1 traps=1", s, count=1)),
        ("删 write 行", lambda s: re.sub(
            r"\[ARKVM\] write %s[^\n]*\n" % last_write, "", s, count=1)),
        ("exit 改 1", lambda s: s.replace("[VM] exit 0", "[VM] exit 1", 1)),
        ("版本改掉", lambda s: re.sub(r"ark_vm (\S+) \(",
                                    "ark_vm 9.9.9 (", s, count=1)),
        ("删 mq 读数", lambda s: re.sub(r"\[mq\] recv[^\n]*\n", "", s, count=1)),
    ]
    if "linux" in prof["abis"]:
        cases.append(("删 PASS 行",
                      lambda s: s.replace("PASS uname01", "PASS nope01", 1)))
    else:
        # 裁档的反向断言也要自证：把拒装那一行先拿出来再放回去之前，
        # 让 personalities 变成 on —— 判据必须报红，否则 off 行形同虚设。
        cases.append(("裁档却报 linux=on", lambda s: s.replace(
            "personalities: arkvm=on linux=off (trimmed)",
            "personalities: arkvm=on linux=on", 1)))
    bad = []
    for name, fn in cases:
        ok, _ = judge(fn(log), target, sync_vals)
        if ok:
            bad.append(name)
    return bad, len(cases)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--target", choices=sorted(TARGETS), action="append",
                    help="只跑指定目标（可重复）；缺省全跑")
    ap.add_argument("--no-build", action="store_true")
    args = ap.parse_args()

    targets = args.target or ["loongarch64", "riscv32",
                              "mps2_an386", "mps2_an386_nolinux"]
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
        missed, ncases = mutate_selftest(log, t, sync_vals)
        if missed:
            return fail("%s: 判据没抓到这些变异：%s" % (t, ", ".join(missed)), log)
        print("  日志变异自检 %d/%d 抓到" % (ncases, ncases))
        logs[t] = log

    if "loongarch64" in logs and "riscv32" in logs:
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
