#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ark_tcp 协议栈上真网卡（QEMU LA64 virtio-net）的板级门禁。

为什么需要这一道
----------------
ark_tcp 有一套自己的宿主门禁（tools/arktcp_gate.py），它只证明「协议栈能编、
单元检查能过」。从那儿到「真帧进了网卡又回来」还有一段路，而这段路上的假绿
形态在别的门禁里都踩过：

  1. 回环冒充真实链路：ark_tcp 自带 loopif，包被喂回自己也能让回显回调跑；
  2. 帧没出去但日志写了 reply：回调打印的是我们想看到的话；
  3. 开关没接线：Makefile 没把 ark_tcp 源编进去、或者网卡档只做了链接（上一
     档的 .o 还在），镜像里根本没有协议栈；
  4. 两栈同板：lwIP 与 ark_tcp 同时打开时，两条网络任务抢同一个 rx ring，
     表面上是「跑几百毫秒就停」，不是网卡坏。

所以判据落在**外部可核对**的读数上：QEMU filter-dump 抓到的 pcap（帧真的出
了芯片又回来，MAC/IP/id/seq/负载全是我们写死的），加上串口上逐条出现的那些
行；再加一档「把网卡拿掉必须失败」的反假绿，以及一份解析器变异自检。

判据（全过才 0）
----------------
  A. 默认关：arkrtos_autoconf.h 里 ARKRTOS_USE_ARK_TCP 必须是 0；
     Kconfig.features 有 config ARKRTOS_USE_ARK_TCP；features.h 两条
     #error 在（网卡必须要一套协议栈、两栈不许同板）；Kconfig.net 的
     ARKRTOS_USE_NET_VIRTIO 依赖是 `LWIP || ARK_TCP`；Makefile 里 ark_tcp
     源、drvnet.c、arktcp_demo.c 都在开关块里（默认档不编）。
  B. 开档编得过：LA64 真板级 + `-DARKRTOS_USE_ARK_TCP=1
     -DARKRTOS_USE_NET_VIRTIO=1 -DARKRTOS_ARKTCP_DEMO=1` 全量构建出 elf。
  C. QEMU 真读数（`-netdev user` + virtio-net-pci + filter-dump）：
     串口上逐条出现 netif up / mac / seq=1..3 的 `ping seq=N` 与
     `reply from 10.0.2.2 seq=N id=16722 len=32 data="@ABC..."` /
     `ping: 3/3 ok` / `stats tx=4 txdrop=0 rx=4 rxdrop=0 last_len=32` /
     `frames tx=4 rx=4 poll=N` / `demo: done`；并且 pcap 里 ARP request、
     ARP reply、三条 echo request（type 8）与三条 echo reply（type 0）齐全，
     id 都是 16722，seq 各是 1/2/3，源/目的 MAC 与固件里那份一致。
     **只看串口不算数**：没有 pcap 这一条，回环也能让日志一模一样。
  D. 无网卡必须失败（反假绿）：`-net none` 时串口必须是
     `[net] arktcp: no net device (init rc=1)`，且不许出现 netif up / reply /
     `ping:` 汇总行。
  E. 解析器变异自检：把合成的坏日志 / 坏 pcap 喂给同一组判据（去掉一条
     reply、把 3/3 改成 2/3、改负载字节、去掉 netif up 行、把 stats 的 tx 改掉、
     拿掉 ARP reply、把一条 echo reply 的 seq 改掉、换掉源 MAC、清空帧表、
     无网卡档里插一条 netif up），十种坏法都必须判红。

覆盖：ark_tcp 在真网卡上的 init（arkrtos_arktcp_init）→ ARP 解析 → 三条
ICMP echo request/reply 往返（单上下文模型：演示自己 init、自己 poll）。
不覆盖：真实 PHY、TCP 连接级流量、DHCP、多播；两栈互斥只验证「默认档与
本档都不触发 #error」，运行时争抢不在本门禁里制造。

用法
----
    py -3 tools/arktcp_qemu_gate.py
    py -3 tools/arktcp_qemu_gate.py --keep
    py -3 tools/arktcp_qemu_gate.py --qemu <path> --la64-gcc <path>

退出码 0 = 全过；1 = 任一判据不成立 / 缺工具链与 QEMU（缺工具是 FAIL，不是跳过）。
"""

import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

MAKEFILE = "example/qemu_loongarch64/Makefile"
BUILD_DIR = os.path.join(ROOT, "build", "qemu_loongarch64")
ELF_NAME = "ark_qemu_la64.elf"

ARKTCP_FLAGS = ["-DARKRTOS_USE_ARK_TCP=1",
                "-DARKRTOS_USE_NET_VIRTIO=1",
                "-DARKRTOS_ARKTCP_DEMO=1"]

LA64_FALLBACKS = [
    "D:/LoongIDE/la64-tool/bin/loongarch64-newlib-elf-gcc.exe",
]
QEMU_CANDIDATES = (
    "D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-loongarch64.exe",
)

OUR_MAC = "52:54:00:12:34:56"
ICMP_ID = 16722                       # 固件里写死的 id（"AR"）
ECHO_DATA = "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_"
ECHO_LEN = 32                         # 负载 32 字节（不含 ICMP 头）

FAILS = []
PASSES = []


def ok(name, detail):
    PASSES.append(name)
    print("PASS  %-20s %s" % (name, detail))


def bad(name, detail):
    FAILS.append(name)
    print("FAIL  %-20s %s" % (name, detail))


def read_text(path):
    with open(path, "rb") as f:
        raw = f.read()
    return read_text_bytes(raw)


def read_text_bytes(raw):
    for enc in ("utf-8", "gbk"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return raw.decode("utf-8", "replace")


def _pick(cands, given, what):
    if given:
        if os.path.isfile(given):
            return given
        bad("toolchain", "%s 不存在：%s" % (what, given))
        return None
    for c in cands:
        if os.path.isfile(c):
            return c
    bad("toolchain", "找不到 %s（缺工具是 FAIL，不是跳过）" % what)
    return None


# ---------------------------------------------------------------- A 默认关

def check_default_off():
    ac = read_text(os.path.join(ROOT, "kernelsrc/include/arkrtos_autoconf.h"))
    m = re.search(r"^#define\s+ARKRTOS_USE_ARK_TCP\s+(\d+)\s*$", ac, re.M)
    if not m:
        bad("default-off", "autoconf.h 里没有 ARKRTOS_USE_ARK_TCP（开关没进 Kconfig 生成物）")
    elif m.group(1) != "0":
        bad("default-off", "默认档 ARKRTOS_USE_ARK_TCP=%s（必须是 0）" % m.group(1))
    else:
        ok("default-off", "arkrtos_autoconf.h: ARKRTOS_USE_ARK_TCP 0")

    kf = read_text(os.path.join(ROOT, "config/kconfig/Kconfig.features"))
    if "config ARKRTOS_USE_ARK_TCP" not in kf:
        bad("kconfig-wired", "Kconfig.features 里没有 config ARKRTOS_USE_ARK_TCP")
        return

    kn = read_text(os.path.join(ROOT, "config/kconfig/Kconfig.net"))
    net_seg = kn.split("config ARKRTOS_USE_NET_VIRTIO", 1)
    if len(net_seg) < 2:
        bad("kconfig-wired", "Kconfig.net 里没有 config ARKRTOS_USE_NET_VIRTIO")
        return
    if not re.search(r"\bdepends on ARKRTOS_USE_LWIP \|\| ARKRTOS_USE_ARK_TCP\b",
                     net_seg[1]):
        bad("kconfig-wired",
            "Kconfig.net 的 ARKRTOS_USE_NET_VIRTIO 依赖不是 `LWIP || ARK_TCP`（换栈就选不到网卡）")
        return
    ok("kconfig-wired", "Kconfig 有 ark_tcp 开关；网卡依赖 `LWIP || ARK_TCP`")

    fh = read_text(os.path.join(ROOT, "kernelsrc/include/arkrtos_features.h"))
    miss = []
    if "requires a stack: ARKRTOS_USE_LWIP=1 or ARKRTOS_USE_ARK_TCP=1" not in fh:
        miss.append("网卡缺协议栈的 #error")
    if "must not share one NIC" not in fh:
        miss.append("两栈同板的 #error")
    if miss:
        bad("features-guard", "features.h 里缺 %s" % "、".join(miss))
    else:
        ok("features-guard", "features.h 两条 #error 都在（组合错了编不过）")

    mk = read_text(os.path.join(ROOT, MAKEFILE))
    need = ["kernelsrc/components/ark_tcp", "drvnet.c", "arktcp_demo.c",
            "ARKRTOS_USE_ARK_TCP=1"]
    miss = [n for n in need if n not in mk]
    if miss:
        bad("makefile-wired", "Makefile 里缺 %s" % "、".join(miss))
    else:
        # drvnet.c 与 arktcp_demo.c 必须出现在 ark_tcp 开关块内部（而不是外面
        # 无条件编）—— 取 ARK_TCP_ON 分支那一段做文本边界。
        seg = mk.split("ARK_TCP_ON", 1)
        if len(seg) < 2:
            bad("makefile-wired", "Makefile 里没有 ARK_TCP_ON 条件")
        else:
            body = seg[1].split("else ifneq", 1)[0]
            miss = [n for n in ("drvnet.c", "arktcp_demo.c") if n not in body]
            if miss:
                bad("makefile-wired",
                    "%s 不在 ark_tcp 开关块里（会被无条件编进默认档）" % "、".join(miss))
            else:
                ok("makefile-wired", "ark_tcp 源 + drvnet + arktcp_demo 都在开关块里（默认档不编）")


# ---------------------------------------------------------------- B 开档构建

def build_image():
    log = os.path.join(tempfile.gettempdir(), "ark_arktcp_build.log")
    env = dict(os.environ)
    env["EXTRA_CFLAGS"] = " ".join(ARKTCP_FLAGS)
    with open(log, "wb") as f:
        # 先 clean：make 不跟踪 EXTRA_CFLAGS，上一档留下的 .o 会让这一次只做
        # 链接 —— 镜像里根本没有 ark_tcp，日志却照样有，这是最像真的假绿。
        r = subprocess.run(["make", "-f", MAKEFILE, "clean"], cwd=ROOT, env=env,
                           stdout=f, stderr=subprocess.STDOUT)
        if r.returncode != 0:
            return False, read_text(log)[-1200:]
        r = subprocess.run(["make", "-f", MAKEFILE, "-j8"], cwd=ROOT, env=env,
                           stdout=f, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        return False, read_text(log)[-1500:]
    elf = os.path.join(BUILD_DIR, ELF_NAME)
    if not os.path.isfile(elf):
        return False, "构建成功但没有 %s" % ELF_NAME
    return True, ""


def restore_default_build():
    """把构建目录恢复成默认档（理由同 net_virtio_gate）。"""
    log = os.path.join(tempfile.gettempdir(), "ark_arktcp_restore.log")
    with open(log, "wb") as f:
        r = subprocess.run(["make", "-f", MAKEFILE, "clean"], cwd=ROOT,
                           stdout=f, stderr=subprocess.STDOUT)
        if r.returncode != 0:
            return False, read_text(log)[-600:]
        r = subprocess.run(["make", "-f", MAKEFILE, "-j8"], cwd=ROOT,
                           stdout=f, stderr=subprocess.STDOUT)
    if r.returncode != 0:
        return False, read_text(log)[-1200:]
    return True, ""


# ---------------------------------------------------------------- C/D QEMU

def run_qemu(qemu, with_nic, pcap_path, seconds, workdir, marker):
    """跑一次 QEMU，串口走管道（file 后端在 kill 时会丢最后一个不满 4 KB 的块）。"""
    cmd = [qemu, "-machine", "virt", "-kernel", ELF_NAME,
           "-nographic", "-monitor", "none"]
    if with_nic:
        cmd += ["-netdev", "user,id=n0",
                "-device", "virtio-net-pci-non-transitional,netdev=n0"]
        if pcap_path:
            cmd += ["-object", "filter-dump,id=f0,netdev=n0,file=" + pcap_path]
    else:
        # 不给 -device 是不够的 —— virt 机器有默认 NIC，假对照里驱动照样认到。
        cmd += ["-net", "none"]

    p = subprocess.Popen(cmd, cwd=workdir, stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    chunks = []

    def drain():
        while True:
            b = p.stdout.read(1024)
            if not b:
                break
            chunks.append(b)

    th = threading.Thread(target=drain)
    th.daemon = True
    th.start()

    deadline = time.time() + seconds
    while time.time() < deadline:
        if marker in b"".join(chunks):
            break
        time.sleep(0.05)

    time.sleep(0.4)                     # 让最后几行落进管道
    p.kill()
    p.wait()
    th.join(timeout=5)
    data = b"".join(chunks)
    if not data:
        return None
    return read_text_bytes(data)


# ---------------------------------------------------------------- pcap 解析

def read_pcap(path):
    """返回 [frame_bytes]；坏文件抛 ValueError（变异自检用它）。"""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 24:
        raise ValueError("pcap 头不足 24 字节")
    magic = struct.unpack("<I", data[:4])[0]
    if magic == 0xA1B2C3D4:
        endian = "<"
    elif magic == 0xD4C3B2A1:
        endian = ">"
    else:
        raise ValueError("pcap magic 0x%08x 不认识" % magic)
    off = 24
    frames = []
    while off + 16 <= len(data):
        _ts, _tu, incl, _orig = struct.unpack(endian + "IIII", data[off:off + 16])
        off += 16
        if incl > 262144 or off + incl > len(data):
            raise ValueError("pcap 记录长度越界")
        frames.append(data[off:off + incl])
        off += incl
    return frames


def _mac_str(b):
    return ":".join("%02x" % x for x in b)


def classify(frame):
    """把一帧拆成判据需要的字段；认不出就返回 None。"""
    if len(frame) < 14:
        return None
    dst = _mac_str(frame[0:6])
    src = _mac_str(frame[6:12])
    etype = struct.unpack(">H", frame[12:14])[0]
    if etype == 0x0806 and len(frame) >= 42:
        op = struct.unpack(">H", frame[20:22])[0]
        return {"kind": "arp", "op": op, "src": src, "dst": dst}
    if etype == 0x0800 and len(frame) >= 34:
        ip = frame[14:]
        ihl = (ip[0] & 0x0F) * 4
        if ihl < 20 or len(ip) < ihl + 8:
            return None
        proto = ip[9]
        if proto != 1:
            return {"kind": "ip", "proto": proto, "src": src, "dst": dst}
        ic = ip[ihl:]
        return {"kind": "icmp", "type": ic[0], "code": ic[1],
                "id": struct.unpack(">H", ic[4:6])[0],
                "seq": struct.unpack(">H", ic[6:8])[0],
                "len": len(ic),
                "data": bytes(ic[8:8 + ECHO_LEN]).decode("latin-1"),
                "src": src, "dst": dst}
    return {"kind": "other", "etype": etype, "src": src, "dst": dst}


def judge_pcap(frames):
    """返回问题列表；空列表 = 通过。"""
    problems = []
    if not frames:
        return ["pcap 里一帧都没有（网卡没发出任何东西）"]
    items = []
    for f in frames:
        c = classify(f)
        if c is None:
            problems.append("有认不出的帧（长度不足）")
            continue
        items.append(c)

    reqs = [c for c in items if c["kind"] == "arp" and c["op"] == 1]
    reps = [c for c in items if c["kind"] == "arp" and c["op"] == 2]
    if not reqs:
        problems.append("pcap 里没有 ARP request（对端 MAC 没解析过）")
    elif not any(c["src"] == OUR_MAC and c["dst"] == "ff:ff:ff:ff:ff:ff" for c in reqs):
        problems.append("ARP request 的源不是 %s 或目的不是广播" % OUR_MAC)
    if not reps:
        problems.append("pcap 里没有 ARP reply（没人回答我们，链路没通）")
    elif not any(c["dst"] == OUR_MAC and c["src"] != OUR_MAC for c in reps):
        problems.append("ARP reply 的目的 MAC 不是 %s" % OUR_MAC)

    for seq in (1, 2, 3):
        e8 = [c for c in items if c["kind"] == "icmp" and c["type"] == 8
              and c["id"] == ICMP_ID and c["seq"] == seq]
        e0 = [c for c in items if c["kind"] == "icmp" and c["type"] == 0
              and c["id"] == ICMP_ID and c["seq"] == seq]
        if not e8:
            problems.append("pcap 里没有 seq=%d 的 echo request（type 8）" % seq)
        elif not any(c["src"] == OUR_MAC and c["data"] == ECHO_DATA for c in e8):
            problems.append("seq=%d 的 echo request 源 MAC 不对或负载不是回显串" % seq)
        if not e0:
            problems.append("pcap 里没有 seq=%d 的 echo reply（type 0）" % seq)
        elif not any(c["dst"] == OUR_MAC and c["src"] != OUR_MAC for c in e0):
            problems.append("seq=%d 的 echo reply 目的 MAC 不是 %s（回环冒充？）"
                            % (seq, OUR_MAC))
        elif not any(c["len"] == 8 + ECHO_LEN for c in e0):
            problems.append("seq=%d 的 echo reply 长度不是 %d（负载被改过）"
                            % (seq, 8 + ECHO_LEN))
    return problems


# ---------------------------------------------------------------- 串口判据

# 串口行不是一帧一行就有边界 —— 内核日志会与 FS/驱动输出叠在同一行，netif up
# 前面还带 ANSI 颜色与 "NET:276 " 前缀。所以一律 re.search，不写 ^...$。
RE_UP = re.compile(r"\[net\] arktcp: netif up: virtio-net ip 10\.0\.2\.15/24 gw 10\.0\.2\.2")
RE_MAC = re.compile(r"\[net\] arktcp: mac 52:54:00:12:34:56")
RE_PING_OK = re.compile(r"\[net\] arktcp: ping: 3/3 ok")
RE_STATS = re.compile(r"\[net\] arktcp: stats tx=4 txdrop=0 rx=4 rxdrop=0 last_len=32\b")
RE_FRAMES = re.compile(r"\[net\] arktcp: frames tx=4 rx=4 poll=\d+")
RE_DONE = re.compile(r"\[net\] arktcp: demo: done")
RE_NONIC = re.compile(r"\[net\] arktcp: no net device \(init rc=1\)")
RE_ANY_PING_SUM = re.compile(r"\[net\] arktcp: ping:")
RE_REPLY = re.compile(r"\[net\] arktcp: reply from")


def _send_line(seq):
    return "[net] arktcp: ping seq=%d -> 10.0.2.2" % seq


def _reply_line(seq):
    return '[net] arktcp: reply from 10.0.2.2 seq=%d id=%d len=%d data="%s"' % (
        seq, ICMP_ID, ECHO_LEN, ECHO_DATA)


def judge_log(text):
    problems = []
    lines = [ln.rstrip() for ln in text.replace("\r\n", "\n").split("\n")]
    joined = "\n".join(lines)

    if not any(RE_UP.search(ln) for ln in lines):
        problems.append("缺 `[net] arktcp: netif up: virtio-net ...`（ark_tcp 没挂上网卡）")
    if not any(RE_MAC.search(ln) for ln in lines):
        problems.append("缺 `[net] arktcp: mac 52:54:00:12:34:56`")
    for seq in (1, 2, 3):
        if _send_line(seq) not in joined:
            problems.append("缺 seq=%d 的 `arktcp: ping seq=%d` 行" % (seq, seq))
        if _reply_line(seq) not in joined:
            problems.append("缺 seq=%d 的 reply from 行" % seq)
    if not any(RE_PING_OK.search(ln) for ln in lines):
        problems.append("缺 `[net] arktcp: ping: 3/3 ok`")
    if not any(RE_STATS.search(ln) for ln in lines):
        problems.append("缺 `[net] arktcp: stats tx=4 ... rx=4 ... last_len=32`（读数与帧数对不上）")
    if not any(RE_FRAMES.search(ln) for ln in lines):
        problems.append("缺 `[net] arktcp: frames tx=4 rx=4 poll=N`")
    if not any(RE_DONE.search(ln) for ln in lines):
        problems.append("缺 `[net] arktcp: demo: done`")
    return problems


def judge_nonic_log(text):
    problems = []
    lines = [ln.rstrip() for ln in text.replace("\r\n", "\n").split("\n")]

    if not any(RE_NONIC.search(ln) for ln in lines):
        problems.append("无网卡档没有报 `no net device (init rc=1)`")
    if any(RE_UP.search(ln) for ln in lines):
        problems.append("无网卡档居然建起了 netif（QEMU 默认 NIC 没被去掉？）")
    if any(RE_REPLY.search(ln) for ln in lines):
        problems.append("无网卡档居然有 reply from 行")
    if any(RE_ANY_PING_SUM.search(ln) for ln in lines):
        problems.append("无网卡档居然打出了 ping 汇总行")
    if any(RE_DONE.search(ln) for ln in lines):
        problems.append("无网卡档居然走到了 demo: done")
    return problems


# ---------------------------------------------------------------- E 变异自检

def mutation_self_check(good_log, good_frames, nonic_log):
    cases = []

    def expect_red(name, problems):
        cases.append((name, problems))

    lines = good_log.replace("\r\n", "\n").split("\n")
    # 1) 去掉 seq=2 的 reply
    m = [ln for ln in lines if _reply_line(2) not in ln]
    expect_red("日志少一条 reply", judge_log("\n".join(m)))
    # 2) 3/3 改成 2/3
    m = [ln.replace("ping: 3/3 ok", "ping: 2/3 ok") for ln in lines]
    expect_red("ping 计数被改", judge_log("\n".join(m)))
    # 3) 改负载第一个字节
    m = [ln.replace('data="@ABC', 'data="#ABC') for ln in lines]
    expect_red("回显负载被改", judge_log("\n".join(m)))
    # 4) 去掉 netif up 行
    m = [ln for ln in lines if not RE_UP.search(ln)]
    expect_red("日志少 netif up 行", judge_log("\n".join(m)))
    # 5) stats 的 tx 改成 5
    m = [ln.replace("stats tx=4", "stats tx=5") for ln in lines]
    expect_red("stats 读数被改", judge_log("\n".join(m)))

    # 6) 拿掉 ARP reply
    m = [f for f in good_frames if (classify(f) or {}).get("op") != 2]
    expect_red("pcap 少 ARP reply", judge_pcap(m))
    # 7) 把 seq=3 的 echo reply 改成 seq=4
    m = []
    for f in good_frames:
        c = classify(f)
        if c and c["kind"] == "icmp" and c["type"] == 0 and c["seq"] == 3:
            b = bytearray(f)
            ihl = (b[14] & 0x0F) * 4
            base = 14 + ihl
            b[base + 6:base + 8] = struct.pack(">H", 4)
            f = bytes(b)
        m.append(f)
    expect_red("pcap 里 reply 的 seq 被改", judge_pcap(m))
    # 8) 换掉 echo request 的源 MAC
    m = []
    for f in good_frames:
        c = classify(f)
        if c and c["kind"] == "icmp" and c["type"] == 8:
            b = bytearray(f)
            b[6:12] = bytes([0x02, 0x00, 0x00, 0x00, 0x00, 0x01])
            f = bytes(b)
        m.append(f)
    expect_red("pcap 里源 MAC 被换", judge_pcap(m))
    # 9) 空帧表
    expect_red("pcap 一帧都没有", judge_pcap([]))

    # 10) 无网卡档里插一条 netif up（模拟默认 NIC 又回来了）
    m = nonic_log.replace("\r\n", "\n").replace(
        "[net] arktcp: no net device (init rc=1)",
        "[net] arktcp: no net device (init rc=1)\n"
        "[net] arktcp: netif up: virtio-net ip 10.0.2.15/24 gw 10.0.2.2")
    expect_red("无网卡档冒出 netif up", judge_nonic_log(m))

    green = [name for name, probs in cases if not probs]
    if green:
        bad("self-check", "%d 种坏输入被判绿：%s" % (len(green), "、".join(green)))
    else:
        ok("self-check", "%d 种坏日志/坏 pcap 全部判红" % len(cases))


# ---------------------------------------------------------------- main

def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--la64-gcc", default=None)
    ap.add_argument("--keep", action="store_true",
                    help="保留本次的串口日志与 pcap（排查用）")
    ap.add_argument("--seconds", type=float, default=60.0)
    args = ap.parse_args(argv)

    qemu = _pick(QEMU_CANDIDATES, args.qemu, "qemu-system-loongarch64")
    gcc = _pick(LA64_FALLBACKS, args.la64_gcc, "loongarch64-newlib-elf-gcc")
    if qemu is None or gcc is None:
        print("\nARKTCP-QEMU-GATE FAIL (missing toolchain)")
        return 1

    work = os.path.join(tempfile.gettempdir(), "ark_arktcp_gate")
    if not os.path.isdir(work):
        os.makedirs(work)
    log1 = os.path.join(work, "arktcp_run.log")
    log2 = os.path.join(work, "arktcp_nonic.log")
    pcap = os.path.join(work, "arktcp_run.pcap")

    check_default_off()

    built, why = build_image()
    if not built:
        bad("build-on", "LA64 ark_tcp 档构建失败：%s" % why)
    else:
        ok("build-on",
           "LA64 + -DARKRTOS_USE_ARK_TCP=1 -DARKRTOS_USE_NET_VIRTIO=1 -DARKRTOS_ARKTCP_DEMO=1 全量构建通过")

    if built:
        if os.path.isfile(pcap):
            os.remove(pcap)
        text1 = run_qemu(qemu, True, pcap, args.seconds, BUILD_DIR,
                         b"[net] arktcp: demo: done")
        with open(log1, "wb") as f:
            f.write((text1 or "").encode("utf-8"))
        if text1 is None:
            bad("qemu-run", "QEMU 没有产出任何串口输出")
        else:
            probs = judge_log(text1)
            if probs:
                bad("qemu-run", "; ".join(probs))
            else:
                ok("qemu-run",
                   "串口读数齐全（netif up / mac / 三条 ping / 三条 reply / 3-3 ok / stats / frames / done）")

            frames = None
            if not os.path.isfile(pcap):
                bad("pcap", "filter-dump 没产出 pcap")
            else:
                try:
                    frames = read_pcap(pcap)
                except ValueError as e:
                    bad("pcap", "读 pcap 失败：%s" % e)
                else:
                    probs = judge_pcap(frames)
                    if probs:
                        bad("pcap", "; ".join(probs))
                    else:
                        ok("pcap", "%d 帧：ARP req/reply + 三条 echo 往返，MAC/%s id=%d 全对"
                           % (len(frames), OUR_MAC, ICMP_ID))

            nonic_text = run_qemu(qemu, False, None, args.seconds, BUILD_DIR,
                                  b"[net] arktcp: no net device")
            with open(log2, "wb") as f:
                f.write((nonic_text or "").encode("utf-8"))
            if nonic_text is None:
                bad("no-nic", "无网卡档没有串口输出")
            else:
                probs = judge_nonic_log(nonic_text)
                if probs:
                    bad("no-nic", "; ".join(probs))
                else:
                    ok("no-nic", "-net none 时 no net device / 无 netif up / 无 reply 全对")

            if frames is not None:
                mutation_self_check(text1, frames, nonic_text or "")

    if not args.keep:
        for p in (log1, log2, pcap):
            if os.path.isfile(p):
                os.remove(p)

    restored, why = restore_default_build()
    if not restored:
        bad("restore", "收尾没能把构建目录恢复成默认档：%s" % why)
    else:
        ok("restore", "构建目录已恢复默认档（不留 ark_tcp 档 .o）")

    print("")
    if FAILS:
        print("ARKTCP-QEMU-GATE FAIL: %d 项不成立" % len(FAILS))
        return 1
    print("ARKTCP-QEMU-GATE OK: %d 项全过" % len(PASSES))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
