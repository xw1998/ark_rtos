#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ark_tcp 协议栈接入（ARKRTOS_USE_ARK_TCP）的宿主门禁。

为什么需要这一道
----------------
`kernelsrc/components/ark_tcp/` 是 vendored 进来的整个 TCP/IP 栈（148 个
文件），而开关默认 0 —— 默认镜像一行都不经过它，于是"改了但没验"可以和全绿
长期共存。真板、QEMU virtio 抓包都还没有，所以这里退到宿主：用一张假网卡
把**真实的协议栈**接上真实的内核泵浦层 `arkrtcp_glue.c`，把帧注进去看回帧。

这道门禁钉住四件事：

  1. 帧能从网卡契约进到协议栈、回帧能从协议栈出到网卡契约（rx/tx 整帧、
     不做变换）——这是 glue 层唯一干的事，错了整条链就是死的。
  2. ARP / ICMP / UDP / TCP 四条基础路径各自回对：ARP reply 的 op 与
     sender/target；ICMP echo 的 type/id/seq/payload、IP 头与 ICMP 校验和
     都必须对（校验和不是"填个数"就算，TCP 输入侧真的会校验并丢包）；
  3. 不属于我们的帧不回：非 IP 以太类型、发给别人的 ICMP echo。注意
     `ARKTCP_CFG_IP_FORWARD` 默认是 1，协议栈会按路由器处理转发包（可能
     先发一帧 ARP 解析下一跳），所以判据钉在"没有 ICMP echo reply"上，
     而不是"一帧都没有"。
  4. `OFF IS OFF`：`-DARKRTOS_USE_ARK_TCP=0` 时 glue 与内核胶水两个 TU
     编出来必须是空对象（nm 里不能有 arktcp_* / arkrtos_arktcp_* 定义），
     否则默认镜像就在悄悄带代码。

这里**不**证明的事（写进已知限制）：真网卡、真时序、板级 Makefile 是否把
这两个 TU 编进了镜像、以及两个协议栈同板共存。那些是板级/抓包档的事。

用法
----
    python tools/arktcp_gate.py
    python tools/arktcp_gate.py --cc D:/AItools/msys2/msys64/mingw32/bin/gcc.exe

退出码 0 = 全过；1 = 有断言失败（缺宿主编译器是 FAIL，不是跳过）。
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

COMP = os.path.join(ROOT, "kernelsrc", "components", "ark_tcp")

CC_FALLBACKS = (
    r"D:/AItools/msys2/msys64/mingw32/bin/gcc.exe",
    r"D:/mingw/MinGW/bin/gcc.exe",
    r"C:/mingw/MinGW/bin/gcc.exe",
)

INCLUDES = [
    "-I" + os.path.join(ROOT, "kernelsrc", "include"),
    "-I" + COMP,
    "-I" + os.path.join(COMP, "include"),
    "-I" + os.path.join(COMP, "include", "arktcp"),
    "-I" + os.path.join(COMP, "src"),
]

COMMON_DEFS = ["-DARKRTOS_USE_ARK_TCP=1", "-DARKTCP_HOST_TEST=1"]


def find_cc(explicit):
    for cand in ([explicit] if explicit else []) + list(CC_FALLBACKS):
        if not cand:
            continue
        if "/" in cand or "\\" in cand:
            if os.path.isfile(cand):
                return cand
        else:
            hit = shutil.which(cand)
            if hit:
                return hit
    return shutil.which("gcc")


def run(cmd):
    """跑一条命令。MinGW 的 gcc 走本地代码页输出，按 utf-8 → gbk 退。"""
    env = dict(os.environ)
    env.pop("PYTHONHOME", None)
    env.pop("PYTHONPATH", None)
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, env=env)
    out = []
    for b in (r.stdout, r.stderr):
        try:
            out.append(b.decode("utf-8"))
        except Exception:
            out.append(b.decode("gbk", "replace"))
    return r.returncode, out[0], out[1]


def cc_argv(cc):
    """MinGW 的 cc1 既找不到 DLL 也不想认 -B，路径要在 PATH 最前面。"""
    argv = [cc]
    d = os.path.dirname(cc.replace("\\", "/"))
    if "mingw" in cc.replace("\\", "/").lower():
        argv.append("-B" + d + "/")
        env = os.environ
        cur = env.get("PATH", "")
        if d:
            env["PATH"] = d + os.pathsep + cur
    return argv


def src_files():
    out = []
    base = os.path.join(COMP, "src")
    for d in sorted(os.listdir(base)):
        p = os.path.join(base, d)
        if not os.path.isdir(p):
            continue
        for f in sorted(os.listdir(p)):
            if f.endswith(".c"):
                out.append(os.path.join(p, f))
    return out


def nm_for(cc):
    d = os.path.dirname(cc.replace("\\", "/"))
    for name in ("nm.exe", "nm"):
        p = os.path.join(d, name)
        if os.path.isfile(p):
            return p
    return shutil.which("nm")


def check_off_tier(cc, td):
    """开关关掉时，两个胶水 TU 必须是空对象。"""
    nm = nm_for(cc)
    if not nm:
        return "no nm next to the compiler; OFF tier unverified"
    obj_g = os.path.join(td, "glue_off.o")
    obj_k = os.path.join(td, "kern_off.o")
    base = cc_argv(cc) + ["-std=gnu11", "-O0", "-DARKRTOS_USE_ARK_TCP=0"]
    for obj, src in ((obj_g, "arkrtcp_glue.c"), (obj_k, "arkrtos_arktcp.c")):
        rc, o, e = run(base + INCLUDES + ["-c", os.path.join(COMP, src),
                                          "-o", obj])
        if rc != 0:
            return "OFF-tier object %s did not build: %s" % (
                src, (e or o).strip()[-200:])
        rc, o, e = run([nm, obj])
        if rc != 0:
            return "nm failed on %s" % src
        defined = []
        for ln in o.splitlines():
            parts = ln.split()
            if len(parts) >= 3 and parts[-2].isupper():
                defined.append(parts[-1])
        bad = [s for s in defined
               if s.startswith("arktcp") or s.startswith("arkrtos_arktcp")]
        if bad:
            return "OFF tier of %s still defines: %s" % (src, ", ".join(bad[:6]))
    return ""


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", default=os.environ.get("ARKRTOS_HOST_CC"))
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args(argv)

    cc = find_cc(a.cc)
    if not cc:
        print("ARKTCP-GATE FAIL: no host C compiler (set ARKRTOS_HOST_CC)")
        return 1

    td = tempfile.mkdtemp(prefix="arktcp_gate_")
    try:
        exe = os.path.join(td, "arktcp_host.exe" if os.name == "nt"
                           else "arktcp_host")
        cmd = (cc_argv(cc) + ["-std=gnu11", "-O0"] + COMMON_DEFS + INCLUDES
               + ["-o", exe,
                  os.path.join(ROOT, "kernelsrc", "tests",
                               "test_arktcp_host.c"),
                  os.path.join(COMP, "arkrtcp_glue.c")]
               + src_files())
        rc, o, e = run(cmd)
        if rc != 0:
            tail = [ln for ln in (e or o).splitlines() if ln.strip()]
            print("ARKTCP-GATE FAIL: build failed\n  "
                  + ("\n  ".join(tail[-8:]) if tail else "(no diagnostics)"))
            return 1

        rc, o, e = run([exe])
        txt = (o or "") + (e or "")
        last = (txt.strip().splitlines() or [""])[-1]
        if rc != 0 or "arktcp-host: OK" not in txt or "FAIL" in txt:
            print("ARKTCP-GATE FAIL: self-test\n" + txt.strip()[-1200:])
            return 1

        why = check_off_tier(cc, td)
        if why:
            print("ARKTCP-GATE FAIL: " + why)
            return 1

        print("ARKTCP-GATE OK: %s | OFF tier: empty objects" % last)
        return 0
    finally:
        if a.keep:
            print("kept: " + td)
        else:
            shutil.rmtree(td, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
