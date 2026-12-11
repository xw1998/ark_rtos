#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""程序静态加密（arkrtos_crypto）的四层门禁。

为什么要有这一层：加密信封是**跨语言对拍**的东西——设备上用 C 实现，
烧写产线上用 Python 工具（tools/arkcrypt.py）封壳。任何一边改了字节序、
密钥派生标签、tag 覆盖范围，单侧单测都会各自绿、合起来读不出来。所以
门禁必须把这四件事一起钉住：

  1. **宿主用例**：原语金值（ChaCha20 RFC8439 / HMAC-SHA256）+ 信封
     往返 + 篡改/错钥/明文拒绝，`CRYPTO HOST OK`、0 fails；开
     REQUIRE_ENC=1 再跑一遍，明文必须被明确拒绝。
  2. **Python 工具自检**：arkcrypt.py selftest 12 checks。
  3. **跨语言对拍**：C 封壳 → Python 拆壳，Python 封壳 → C 拆壳，两个
     方向的明文必须逐字节相同，且任一字节被改都必须被 tag 拦住。
  4. **QEMU LA64 端到端**：真内核里把 hello.arkvm 就地封成 hello.arkvm.enc
     写进 ramfs，再由 `vm run` 走「读文件 → 解密 → 验 tag → 装载执行」，
     guest 输出与明文 hello 同一读数；篡改件必须停在 verify，不产生任何
     guest 输出。
  5. **关档自证**：不开 ARKRTOS_USE_CRYPTO 时，arkrtos_crypto.c 编出来的
     目标文件必须**一个符号都没有**——开关是真的可整块裁掉，不是
     "编进来但没人调"。

判据（任一不满足即 FAIL，退出码非 0）：
  * `[CRYPTO] seal hello rc=0 inner=N env=N+48`：信封正好是内层 + 48 字节头；
  * `[CRYPTO] write hello.enc rc=0`；
  * enc 件：`hello, ark_vm` + `[VM] stat abi=arkvm insns=429 ecalls=2
    traps=0 blocks=0 wakes=0` + `[VM] exit 0`（与 arkvm_gate 的
    PROFILE_MCU.first_stat 同一组金值：同一份镜像，加密不该改变读数）；
  * bad 件：`[VM] crypto: verify failed rc=-3` + `[VM] read: … rc=-1`，
    **且显式断言它没进到执行**（没有 `[VM] running …bad`，没有 guest 输出）；
  * 全程无 UNEXPECTED / FATAL / PANIC。

反假绿：日志变异自检——把 seal rc 改 1、把 env 尺寸改错、删 write 行、
把 verify failed 改成 OK、往 bad 段里塞一句 guest 输出，判据必须各自报红。

跑法（仓库根目录）：

    python tools/crypto_gate.py              # 全跑
    python tools/crypto_gate.py --no-qemu    # 只跑宿主三层（改 C/Python 时快）
"""

import argparse
import os
import re
import shutil
import sys
import tempfile

# Windows 控制台/重定向的默认编码是 GBK，日志里的「↔」「—」这类字符会让
# print 直接抛 UnicodeEncodeError —— 门禁明明跑绿了却因为一行日志假红。
# ci_gate 也是按 utf-8 解子进程输出的，这里统一把两边钉成 utf-8。
for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except AttributeError:
        pass

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, HERE)

from coverage_gate import COMMON_INC, find_cc, mingw_prefix, _run  # noqa: E402
import arkvm_gate as av  # noqa: E402


def run_env(cmd, cwd=None, env=None):
    """_run 的可传 env 版本（coverage_gate._run 只用当前环境）。"""
    import subprocess
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, env=env)

    def dec(b):
        for enc in ("utf-8", "gbk"):
            try:
                return b.decode(enc)
            except Exception:
                pass
        return b.decode("latin-1")
    return r.returncode, dec(r.stdout), dec(r.stderr)

HDR_SIZE = 48

# 密钥与 nonce 全部取 host 用例里的同一组金值：C 与 Python 两边的
# "已知答案"必须是同一组，否则对拍等于各测各的。
KEY_HEX = ("00112233445566778899aabbccddeeff"
           "00112233445566778899aabbccddeeff")
NONCE_HEX = "000000000000004a00000000"

HOST_CASE = [
    # (name, defs, must_contain)
    ("crypto", ["-DARKRTOS_USE_CRYPTO=1"], "CRYPTO HOST OK"),
    ("cryptoreq", ["-DARKRTOS_USE_CRYPTO=1", "-DARKRTOS_CRYPTO_REQUIRE_ENC=1"],
     "CRYPTO HOST OK"),
]

HOST_INCS = ["-Ikernelsrc/components/ark_vfs/include"]

# ---- QEMU LA64 加密档 --------------------------------------------------
# 独立构建目录：与 arkvm_gate 的 build/qemu_loongarch64 分开，否则后构建
# 的那套 .o 会把前一套的镜像顶掉，两条门禁互相看不到对方的档位。
QEMU_BUILD = "build/qemu_loongarch64_crypto"
QEMU_CFG = {
    "qemu": os.path.join(av.QEMU_DIR, "qemu-system-loongarch64.exe"),
    "machine": ["-M", "virt", "-cpu", "la464", "-m", "256M"],
    "makefile": "example/qemu_loongarch64/Makefile",
    "build": os.path.join(ROOT, *QEMU_BUILD.split("/")),
    "elf": "ark_qemu_la64.elf",
    "make_vars": ["USE_ARKVM=1", "BUILD=" + QEMU_BUILD,
                  "EXTRA_CFLAGS=-DARKRTOS_USE_CRYPTO=1"],
}

# 注册进 arkvm_gate 的目标表：Console 直接按名字取 cfg（--no-build 也必须
# 先注册，否则 Console 起来就 KeyError）。
av.TARGETS["loongarch64_crypto"] = QEMU_CFG

# hello 的读数与 arkvm_gate PROFILE_MCU.first_stat 同一组金值。
EXPECT_HELLO_STAT = (429, 2, 0, 0, 0)

RE_SEAL = re.compile(r"\[CRYPTO\] seal (\S+) rc=(\d+) inner=(\d+) env=(\d+)")
RE_WRITE = re.compile(r"\[CRYPTO\] write (\S+) rc=(\d+)")
RE_STAT = re.compile(
    r"\[VM\] stat abi=(\w+) insns=(\d+) ecalls=(\d+) traps=(\d+) "
    r"blocks=(\d+) wakes=(\d+)")

ENC_TAG = "[VMDEMO] crypto self-test: vm run /mnt/ram/hello_arkvm.enc"
BAD_TAG = "[VMDEMO] crypto self-test: vm run /mnt/ram/hello_arkvm.bad"
GUEST_LINE = "hello, ark_vm"


# ---------------------------------------------------------------- 宿主三层
def host_exe(cc, name, defs, td):
    """编一个宿主用例（测试 main + arkrtos_crypto.c），返回 exe 路径。"""
    objs = []
    for src in ("kernelsrc/tests/test_crypto_host.c",
                "kernelsrc/src/arkrtos_crypto.c"):
        obj = os.path.join(td, os.path.basename(src)[:-2] + "_" + name + ".o")
        cmd = ([cc] + mingw_prefix(cc)
               + ["-std=gnu11", "-O0", "-c", "-o", obj,
                  os.path.abspath(os.path.join(ROOT, src))]
               + defs + HOST_INCS + COMMON_INC)
        rc, _out, err = _run(cmd, cwd=ROOT)
        if rc != 0:
            raise RuntimeError("编译失败 %s: %s" % (src, err.strip()[-400:]))
        objs.append(obj)
    exe = os.path.join(td, "crypto_" + name + (".exe" if os.name == "nt" else ""))
    rc, _out, err = _run([cc] + mingw_prefix(cc) + ["-o", exe] + objs)
    if rc != 0:
        raise RuntimeError("链接失败 %s: %s" % (name, err.strip()[-400:]))
    return exe


def py(*args, **kw):
    """跑 Python 子进程：清掉宿主注入的 PYTHONHOME/PYTHONPATH。

    本机 PYTHONHOME 指向 C 盘的另一个 3.12，带过来会让子进程在 import 阶段
    直接 SRE module mismatch —— 与加密无关的假失败，必须在这里挡掉。
    """
    env = dict(os.environ)
    for k in ("PYTHONHOME", "PYTHONPATH"):
        env.pop(k, None)
    return run_env([sys.executable] + list(args), cwd=kw.get("cwd", ROOT), env=env)


def check_host(cc):
    with tempfile.TemporaryDirectory(dir=os.environ.get("ARKRTOS_TMP") or None) as td:
        for name, defs, marker in HOST_CASE:
            exe = host_exe(cc, name, defs, td)
            rc, out, err = _run([exe], cwd=td)
            blob = out + err
            if rc != 0 or marker not in blob:
                raise RuntimeError("%s 用例红（rc=%d）：%s"
                                   % (name, rc, blob.strip()[-600:]))
            fails = re.search(r"(\d+) fails", blob)
            if fails and int(fails.group(1)) != 0:
                raise RuntimeError("%s 用例有 %s 条失败" % (name, fails.group(1)))
            print("  host/%s: PASS" % name)


def check_python_selftest():
    rc, out, err = py(os.path.join(HERE, "arkcrypt.py"), "selftest")
    blob = out + err
    if rc != 0 or ", 0 fails" not in blob:
        raise RuntimeError("arkcrypt.py selftest 红（rc=%d）：%s"
                           % (rc, blob.strip()[-600:]))
    print("  python selftest: PASS（%s）" % [ln for ln in blob.splitlines()
                                             if "checks" in ln][-1].strip())


def check_cross_language(cc):
    """C 封壳 → Python 拆壳，Python 封壳 → C 拆壳，两个方向都比明文。"""
    plain = bytes((i * 37 + 11) & 0xFF for i in range(5000))
    with tempfile.TemporaryDirectory(dir=os.environ.get("ARKRTOS_TMP") or None) as td:
        exe = host_exe(cc, "crypto", ["-DARKRTOS_USE_CRYPTO=1"], td)
        pin = os.path.join(td, "plain.bin")
        with open(pin, "wb") as f:
            f.write(plain)

        # 方向 A：C --seal → Python open
        c_env = os.path.join(td, "c.env")
        rc, out, err = _run([exe, "--seal", pin, c_env, KEY_HEX, NONCE_HEX])
        if rc != 0:
            raise RuntimeError("C --seal 失败：%s" % (out + err).strip()[-400:])
        p_out = os.path.join(td, "a.out")
        rc, out, err = py(os.path.join(HERE, "arkcrypt.py"), "open",
                          "-i", c_env, "-o", p_out, "-k", KEY_HEX)
        if rc != 0:
            raise RuntimeError("Python 拆 C 封壳失败：%s"
                               % (out + err).strip()[-400:])
        with open(p_out, "rb") as f:
            if f.read() != plain:
                raise RuntimeError("C→Python 明文不一致")

        # 方向 B：Python seal → C --open
        p_env = os.path.join(td, "p.env")
        rc, out, err = py(os.path.join(HERE, "arkcrypt.py"), "seal",
                          "-i", pin, "-o", p_env, "-k", KEY_HEX,
                          "--nonce", NONCE_HEX)
        if rc != 0:
            raise RuntimeError("Python seal 失败：%s" % (out + err).strip()[-400:])
        c_out = os.path.join(td, "b.out")
        rc, out, err = _run([exe, "--open", p_env, c_out, KEY_HEX])
        if rc != 0:
            raise RuntimeError("C 拆 Python 封壳失败：%s"
                               % (out + err).strip()[-400:])
        with open(c_out, "rb") as f:
            if f.read() != plain:
                raise RuntimeError("Python→C 明文不一致")

        # 同一份明文两次封壳必须逐字节相同（nonce 固定时是确定量）
        if (open(c_env, "rb").read()[:HDR_SIZE]
                != open(p_env, "rb").read()[:HDR_SIZE]):
            raise RuntimeError("两端信封头不一致（格式真的对齐了？）")
        # 篡改一个密文字节：两边都必须拒绝
        blob = bytearray(open(p_env, "rb").read())
        blob[HDR_SIZE + 7] ^= 0x01
        bad = os.path.join(td, "bad.env")
        with open(bad, "wb") as f:
            f.write(blob)
        rc, out, err = _run([exe, "--open", bad, os.path.join(td, "x.out"),
                             KEY_HEX])
        if rc == 0:
            raise RuntimeError("C 没拦住篡改字节")
        rc, out, err = py(os.path.join(HERE, "arkcrypt.py"), "open",
                          "-i", bad, "-o", os.path.join(td, "y.out"),
                          "-k", KEY_HEX)
        if rc == 0:
            raise RuntimeError("Python 没拦住篡改字节")
    print("  cross-language: PASS（C↔Python 双向 + 篡改双向拒绝）")


def check_disabled_build(cc):
    """关档自证：不开开关时目标文件必须没有符号。"""
    obj = os.path.join(os.environ.get("ARKRTOS_TMP") or tempfile.gettempdir(),
                       "crypto_off.o")
    cmd = ([cc] + mingw_prefix(cc)
           + ["-std=gnu11", "-O0", "-c", "-o", obj,
              os.path.abspath(os.path.join(ROOT,
                                           "kernelsrc/src/arkrtos_crypto.c"))]
           + COMMON_INC + ["-Ikernelsrc/components/ark_vfs/include"])
    rc, out, err = _run(cmd, cwd=ROOT)
    if rc != 0:
        raise RuntimeError("关档编译失败：%s" % (out + err).strip()[-400:])
    nm = shutil.which("nm") or os.path.join(os.path.dirname(cc),
                                            "nm.exe" if os.name == "nt" else "nm")
    rc, out, err = _run([nm, obj])
    if rc != 0:
        raise RuntimeError("nm 失败：%s" % (out + err).strip()[-300:])
    # nm 对空目标也会吐 .text/.data/.bss 这类**段符号**（名字以 "." 开头），
    # 那不是代码。只要出现任何实名符号，就说明代码真的被编进来了。
    syms = [ln.strip() for ln in out.splitlines()
            if ln.strip() and not ln.strip().endswith(":")]
    syms = [ln for ln in syms if not ln.split()[-1].startswith(".")]
    if syms:
        raise RuntimeError("关档（USE_CRYPTO=0）仍有符号：%s" % syms[:6])
    try:
        os.remove(obj)
    except OSError:
        pass
    print("  disabled build: PASS（USE_CRYPTO=0 时目标文件零符号）")


# ------------------------------------------------------------------- QEMU
def build_qemu():
    mk = os.path.join(av.MSYS2_USR_BIN,
                      "make.exe" if os.name == "nt" else "make")
    if not os.path.isfile(mk):
        mk = "make"
    env = dict(os.environ)
    path = env.get("PATH", "")
    parts = [p for p in (av.QEMU_DIR, av.MSYS2_USR_BIN,
                         os.path.dirname(av.QEMU_DIR)) if p]
    have = path.split(os.pathsep)
    env["PATH"] = os.pathsep.join([p for p in parts if p not in have] + [path])
    tmp = env.get("ARKRTOS_TMP") or r"D:/AItools/tmp"
    for k in ("TMP", "TEMP", "TMPDIR"):
        env[k] = tmp
    import subprocess
    rc = subprocess.call([mk, "-f", QEMU_CFG["makefile"], "-j8"]
                         + QEMU_CFG["make_vars"],
                         cwd=ROOT, env=env,
                         stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    if rc != 0:
        raise RuntimeError("QEMU 加密档构建失败（make rc=%d）" % rc)


def judge(log):
    """纯函数判据：喂一份串口日志，返回 (ok, reason)。变异自检复用这一条。"""
    # --- 1) 封壳读数 ---
    m = RE_SEAL.search(log)
    if m is None:
        return False, "没有 [CRYPTO] seal 行（演示块没跑？）"
    if m.group(1) != "hello" or int(m.group(2)) != 0:
        return False, "封壳失败：name=%s rc=%s" % (m.group(1), m.group(2))
    inner, env = int(m.group(3)), int(m.group(4))
    if inner <= 0 or env != inner + HDR_SIZE:
        return False, "信封尺寸不对：inner=%d env=%d（应为 inner+%d）" % (
            inner, env, HDR_SIZE)
    # 内层长度必须与落盘的那份 hello 一致，否则封的可能是别的文件
    mw = re.search(r"\[ARKVM\] write hello rc=0 bytes=(\d+)", log)
    if mw is None:
        return False, "没有 [ARKVM] write hello 行（blob 没落盘）"
    if int(mw.group(1)) != inner:
        return False, "封壳内层 %d != hello 落盘 %s 字节" % (inner, mw.group(1))

    writes = {mm.group(1): int(mm.group(2)) for mm in RE_WRITE.finditer(log)}
    for name in ("hello.enc", "hello.bad"):
        if name not in writes:
            return False, "没有 [CRYPTO] write %s 行" % name
        if writes[name] != 0:
            return False, "写 %s 失败 rc=%d" % (name, writes[name])

    # --- 2) 封装件真的跑起来，且读数与明文 hello 一致 ---
    i = log.find(ENC_TAG)
    if i < 0:
        return False, "没有加密件自检行"
    j = log.find(BAD_TAG, i)
    if j < 0:
        return False, "没有篡改件自检行（顺序不对？）"
    enc_seg = log[i:j]
    if GUEST_LINE not in enc_seg:
        return False, "封装件没跑出 guest 输出：%s" % GUEST_LINE
    st = [RE_STAT.search(enc_seg)]
    if st[0] is None:
        return False, "封装件没有 [VM] stat 行"
    got = tuple(int(st[0].group(k)) for k in range(2, 7))
    if st[0].group(1) != "arkvm" or got != EXPECT_HELLO_STAT:
        return False, "封装件读数与明文 hello 不一致：abi=%s %s != %s" % (
            st[0].group(1), got, EXPECT_HELLO_STAT)
    if "[VM] exit 0" not in enc_seg:
        return False, "封装件没有 [VM] exit 0"

    # --- 3) 篡改件必须停在 verify，绝不进执行 ---
    bad_seg = log[j:]
    if "[VM] crypto: verify failed rc=-3" not in bad_seg:
        return False, "篡改件没有 verify failed rc=-3（tag 没拦住）"
    if "read: /mnt/ram/hello_arkvm.bad rc=-1" not in bad_seg:
        return False, "篡改件没有 read rc=-1"
    if "[VM] running /mnt/ram/hello_arkvm.bad" in bad_seg:
        return False, "篡改件进到了执行（verify 之后还在跑）"
    if GUEST_LINE in bad_seg:
        return False, "篡改件产生了 guest 输出（应当一行都没有）"
    if "[VM] exit" in bad_seg:
        return False, "篡改件产生了 [VM] exit"

    for bad in ("UNEXPECTED", "FATAL", "PANIC"):
        if bad in log:
            return False, "全程出现 %s" % bad
    return True, ""


def mutate_selftest(log):
    cases = [
        ("seal rc 改 1", lambda s: s.replace("seal hello rc=0", "seal hello rc=1", 1)),
        ("env 尺寸改错", lambda s: re.sub(r"(seal hello rc=0 inner=(\d+) env=)(\d+)",
                                        lambda m: m.group(1) + str(int(m.group(3)) - 1),
                                        s, count=1)),
        ("删 hello.enc 写入行", lambda s: re.sub(r"\[CRYPTO\] write hello\.enc[^\n]*\n",
                                              "", s, count=1)),
        ("verify failed 改 OK", lambda s: s.replace(
            "[VM] crypto: verify failed rc=-3", "[VM] crypto: verify ok", 1)),
        ("bad 段塞 guest 输出", lambda s: s.replace(
            BAD_TAG, BAD_TAG + "\n" + GUEST_LINE, 1)),
    ]
    missed = []
    for name, fn in cases:
        ok, _ = judge(fn(log))
        if ok:
            missed.append(name)
    return missed, len(cases)


def run_qemu():
    con = av.Console("loongarch64_crypto")
    try:
        con.pump_until(BAD_TAG, 45.0)
        con.pump_until("vm run /mnt/ram/svc_demo.arkvm", 30.0)
    finally:
        log = con.log
        con.close()
    return log


# ------------------------------------------------------------------- main
def prime_host_env(cc):
    """把宿主 gcc 的 bin 目录提到 PATH 最前。

    mingw 的 cc1.exe 依赖同目录 DLL：PATH 里没有它时 gcc 会 **rc=1 且
    一个字都不输出**（2026-12-09 实测），看起来像编译器的语法错误，
    实际是 cc1 起不来。临时文件也一并钉到 D:/AItools/tmp（不写 C 盘）。
    """
    d = os.path.dirname(cc)
    parts = [d, os.path.join(os.path.dirname(d), "usr", "bin")]
    have = os.environ.get("PATH", "").split(os.pathsep)
    os.environ["PATH"] = os.pathsep.join(
        [p for p in parts if p and os.path.isdir(p) and p not in have]
        + [os.environ.get("PATH", "")])
    tmp = os.environ.get("ARKRTOS_TMP") or r"D:/AItools/tmp"
    for k in ("TMP", "TEMP", "TMPDIR"):
        os.environ[k] = tmp


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-qemu", action="store_true",
                    help="跳过 QEMU 端到端（只改 C/Python 时快）")
    ap.add_argument("--no-build", action="store_true")
    args = ap.parse_args()

    cc = find_cc(os.environ.get("ARKRTOS_HOST_CC", ""))
    if not cc:
        print("FAIL: 找不到宿主 gcc（设 ARKRTOS_HOST_CC）")
        return 1
    prime_host_env(cc)

    try:
        print("== 宿主用例 ==")
        check_host(cc)
        print("== Python 工具 ==")
        check_python_selftest()
        print("== 跨语言对拍 ==")
        check_cross_language(cc)
        print("== 关档自证 ==")
        check_disabled_build(cc)
    except RuntimeError as e:
        print("FAIL: %s" % e)
        return 1

    if args.no_qemu:
        print("CRYPTO-GATE OK（跳过 QEMU）")
        return 0

    print("== QEMU LA64 端到端 ==")
    try:
        if not args.no_build:
            build_qemu()
        log = run_qemu()
    except RuntimeError as e:
        print("FAIL: %s" % e)
        return 1
    ok, why = judge(log)
    if not ok:
        print("FAIL: %s" % why)
        print("---- 串口尾部 80 行 ----")
        print("\n".join(log.splitlines()[-80:]))
        return 1
    print("  端到端: PASS（封装件同读数 + 篡改件停在 verify）")
    missed, n = mutate_selftest(log)
    if missed:
        print("FAIL: 判据没抓到这些变异：%s" % ", ".join(missed))
        return 1
    print("  日志变异自检 %d/%d 抓到" % (n, n))
    print("CRYPTO-GATE OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
