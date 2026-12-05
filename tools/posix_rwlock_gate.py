#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""R-20：POSIX 读写锁并发语义的 QEMU 端到端门禁。

为什么要有这一层：`pthread_rwlock_*` 在内核侧的实现（
kernelsrc/sdk/posix/arkrtos_posix.c）已经被单任务状态机用例覆盖过——trylock
叠加、放掉、写者被拒、destroy——但那套用例对两条真实语义是哑的：

  1. **多读者共存**：单任务里永远只有一个读者在锁里，「读锁可重入式共享」
     这条语义根本没有被走到；
  2. **写者优先**：没有持续到达的读者，`wait_writers` 那道门槛删掉也看不
     出来；而删掉之后，读者会在写者的间隙里插队，写者的等待随轮数线性抬
     升，最终饿死。

所以夹具是一份 **App（PLV3）ELF**（example/qemu_loongarch64/elf/posix_rw.c）：
两个读者线程、一个写者线程、主线程当检查者。它走和 hello.elf 完全相同的
装载路径（写进 ramfs -> exec -> 降权任务），不是内核任务。原因见该文件
头注释：POSIX 层每条同步原语都是一次 SVC，SVC 的参数块/名字/线程窗口必须
落在调用者自己的用户窗口里，内核任务没有这个窗口。

判据（任一不满足即 FAIL，退出码非 0）：
  * `[posixrw] write ... rc=0` 与 `[posixrw] exec rc=0`：夹具真的被装载了；
  * `init rc=0 ok` / `done destroy_rc=0`：init 与 destroy 都干净；
  * `overlap_hits >= 1`：两个读者真的同时在读锁里（共享语义成立）；
  * `rounds == 20`：写者每一轮都拿到了写锁（没被饿死）；
  * `violations == 0`：写者持锁期间读者数必须为 0（互斥语义成立）；
  * `lock_rc == 0`：没有任何一次加/解锁返回错误；
  * `max_wait_ms <= 50`：读者持续到达时写者等待有界（写者优先成立）；
  * `joined` 在 10 s 内出现：整套并发没有卡死；
  * 全程没有 UNEXPECTED / FATAL。

反假绿：
  * 默认（每次运行）拿真实串口日志做**日志变异自检**：把 overlap_hits 改成
    0、violations 改成 3、rounds 改成 19、删掉 done 行——判据必须各自报红。
    这证明「判据不是看见几个关键字就绿」，成本几乎为零。
  * `--mutate`（可选，跑一次约 3 分钟）：两处**真实源码变异**，改的是
    kernelsrc/sdk/posix/arkrtos_posix.c 里读写锁本身，重编重跑，必须报红：
      - `reader-no-pref`：rdlock 不再看 `wait_writers` ⇒ 写者饿死，
        `max_wait_ms > 50` 必须红；
      - `writer-skips-readers`：wrlock 不再看 `readers` ⇒ 写者与读者重叠，
        `violations > 0` 必须红。
    跑完自动还原源码并重编一次。

跑法（仓库根目录）：

    python tools/posix_rwlock_gate.py             # 默认：重编 + 跑一次
    python tools/posix_rwlock_gate.py --mutate    # 连两条真实变异一起验
"""

import os
import re
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
BUILD = os.path.join(ROOT, "build", "qemu_loongarch64")
ELF = os.path.join(BUILD, "ark_qemu_la64.elf")
MAKEFILE = os.path.join("example", "qemu_loongarch64", "Makefile")
POSIX_IMPL = os.path.join("kernelsrc", "sdk", "posix", "arkrtos_posix.c")

QEMU = os.environ.get(
    "QEMU_LA64",
    r"D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-loongarch64.exe",
)

# 与夹具里的 RWDEMO_* 同一个口径；改夹具要同步改这里（反之亦然）。
WRITER_ROUNDS = 20
WAIT_LIMIT_MS = 50
JOIN_LIMIT_MS = 10000

# --mutate 用的两处源码变异：(文件, 原串, 变异串)
MUTATIONS = {
    "reader-no-pref": (
        POSIX_IMPL,
        "        if((rw->writer == 0) && (rw->wait_writers == 0))\n",
        "        if(rw->writer == 0)   /* MUTANT: readers ignore queued writers */\n",
    ),
    "writer-skips-readers": (
        POSIX_IMPL,
        "        if((rw->writer == 0) && (rw->readers == 0))\n",
        "        if(rw->writer == 0)   /* MUTANT: writer ignores active readers */\n",
    ),
}

RE_INIT = re.compile(r"\[posixrw\] init rc=(-?\d+) ok")
RE_WRITE = re.compile(r"\[posixrw\] write (\S+) rc=(-?\d+)")
RE_EXEC = re.compile(r"\[posixrw\] exec rc=(-?\d+)")
RE_READERS = re.compile(r"\[posixrw\] readers read_rounds=(\d+) overlap_hits=(\d+)")
RE_WRITER = re.compile(
    r"\[posixrw\] writer rounds=(\d+) max_wait_ms=(\d+) "
    r"violations=(\d+) lock_rc=(\d+)")
RE_DONE = re.compile(r"\[posixrw\] done destroy_rc=(-?\d+)")
RE_JOINED = re.compile(r"\[posixrw\] joined after (\d+) ms")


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


def build():
    """USE_POSIX=1 构建：内核镜像 + 夹具 ELF + 签名 + blob + elf_demo 重编。"""
    rc = subprocess.call(
        ["make", "-f", MAKEFILE, "-j8", "USE_POSIX=1"],
        cwd=ROOT,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
    )
    if rc != 0:
        raise SystemExit("构建失败（make -f %s USE_POSIX=1）" % MAKEFILE)


class Console(object):
    """QEMU 串口（TCP chardev）：双向，可分段 pump。"""

    def __init__(self):
        self.port = _free_port()
        self.proc = subprocess.Popen(
            [
                QEMU,
                # 相对文件名 + cwd=BUILD：仓库路径含非 ASCII，QEMU 在
                # Windows 上打不开那种绝对路径且不报错（表现为永远连不上）。
                "-kernel", os.path.basename(ELF),
                "-display", "none",
                "-chardev",
                "socket,id=c0,host=127.0.0.1,port=%d,server=on,wait=on" % self.port,
                "-serial", "chardev:c0",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            cwd=BUILD,
        )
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

    def pump_until(self, marker, timeout):
        """一直读到 marker 出现或超时；返回是否命中。"""
        end = time.time() + timeout
        while time.time() < end:
            try:
                chunk = self.sock.recv(4096)
                if chunk:
                    self.log += chunk.decode("utf-8", "replace").replace("\r", "")
                    if marker in self.log:
                        return True
            except socket.timeout:
                pass
            except OSError:
                break
        return marker in self.log

    def close(self):
        try:
            self.proc.terminate()
            self.proc.wait(timeout=5)
        except Exception:
            try:
                self.proc.kill()
            except Exception:
                pass


def judge(log):
    """判据全在这里：喂一份串口日志，返回 (ok, reason)。

    抽成纯函数是为了下面那些日志变异能复用同一份判据——变异只改日志，判据
    不动，这样「变异被抓到」才说明判据真的在看行为。
    """
    if RE_WRITE.search(log) is None:
        return False, "夹具没被写进 ramfs（没有 [posixrw] write 行）"
    m = RE_WRITE.search(log)
    if m.group(1) != "/mnt/ram/posix_rw":
        return False, "写入路径不是 /mnt/ram/posix_rw：%s" % m.group(1)
    if m.group(2) != "0":
        return False, "写入 ramfs 失败 rc=%s" % m.group(2)
    m = RE_EXEC.search(log)
    if m is None:
        return False, "夹具没有被 exec（没有 [posixrw] exec 行）"
    if m.group(1) != "0":
        return False, "exec 失败 rc=%s" % m.group(1)
    m = RE_INIT.search(log)
    if m is None or m.group(1) != "0":
        return False, "rwlock init 不是 rc=0（%s）" % (m.group(0) if m else "缺行")

    m = RE_READERS.search(log)
    if m is None:
        return False, "缺少读者读数行（App 可能在读写锁里卡死）"
    read_rounds, overlap = int(m.group(1)), int(m.group(2))
    if read_rounds < WRITER_ROUNDS:
        return False, "读者只完成 %d 轮（< %d），并发负载不足" % (
            read_rounds, WRITER_ROUNDS)
    if overlap < 1:
        return False, "overlap_hits=0：从来没有两个读者同时在锁里（共享语义没被走到）"

    m = RE_WRITER.search(log)
    if m is None:
        return False, "缺少写者读数行"
    rounds, wait_ms, viol, lock_rc = (int(x) for x in m.groups())
    if rounds != WRITER_ROUNDS:
        return False, "写者只完成 %d/%d 轮（被饿死或加锁失败）" % (rounds, WRITER_ROUNDS)
    if viol != 0:
        return False, "violations=%d：写者持锁期间仍有读者在锁里（互斥被破坏）" % viol
    if lock_rc != 0:
        return False, "lock_rc=%d：有加/解锁返回错误" % lock_rc
    if wait_ms > WAIT_LIMIT_MS:
        return False, ("max_wait_ms=%d > %d：读者持续到达时写者等待无界"
                       "（写者优先失效）" % (wait_ms, WAIT_LIMIT_MS))

    m = RE_DONE.search(log)
    if m is None or m.group(1) != "0":
        return False, "destroy 不是 rc=0（%s）" % (m.group(0) if m else "缺行")

    m = RE_JOINED.search(log)
    if m is None:
        return False, "演示任务没等到 App 退出（缺 [posixrw] joined 行）"
    if int(m.group(1)) > JOIN_LIMIT_MS:
        return False, "App 跑了 %s ms > %d ms（卡死或超时）" % (
            m.group(1), JOIN_LIMIT_MS)

    for bad in ("UNEXPECTED", "FATAL"):
        if bad in log:
            return False, "全程出现 %s" % bad
    return True, ""


def run_once(verbose=True):
    con = Console()
    try:
        if not con.pump_until("[posixrw] joined", 75.0):
            if verbose:
                return fail("75 秒内没等到 [posixrw] joined（App 卡死？）", con.log)
            return 1
        # joined 之后把尾巴收干净，避免漏掉检查者之后的输出
        con.pump_until("\x00never", 0.5)
        ok, why = judge(con.log)
        if not ok:
            if verbose:
                return fail(why, con.log)
            print("FAIL: " + why)
            return 1
        if verbose:
            print("PASS: R-20 读写锁并发语义成立"
                  "（多读者重叠 / 写者有界等待 / 零违例 / init&destroy 干净）")
        return 0
    finally:
        con.close()


def corrupt(log, kind):
    """日志变异：把真实日志改成「应该判红」的样子。"""
    if kind == "overlap0":
        return RE_READERS.sub(
            lambda m: "[posixrw] readers read_rounds=%s overlap_hits=0"
                      % m.group(1), log)
    if kind == "violations":
        return RE_WRITER.sub(
            lambda m: "[posixrw] writer rounds=%s max_wait_ms=%s "
                      "violations=3 lock_rc=%s" % (
                          m.group(1), m.group(2), m.group(4)), log)
    if kind == "rounds":
        return RE_WRITER.sub(
            lambda m: "[posixrw] writer rounds=19 max_wait_ms=%s "
                      "violations=%s lock_rc=%s" % (
                          m.group(2), m.group(3), m.group(4)), log)
    if kind == "slow-writer":
        return RE_WRITER.sub(
            lambda m: "[posixrw] writer rounds=%s max_wait_ms=51 "
                      "violations=%s lock_rc=%s" % (
                          m.group(1), m.group(3), m.group(4)), log)
    if kind == "no-done":
        return RE_DONE.sub("[posixrw] done", log)
    raise SystemExit("unknown corruption " + kind)


def self_check(log):
    """日志变异自检：每一种都必须判红，否则说明判据是瞎的。"""
    ok, why = judge(log)
    if not ok:
        return fail("真实日志判红，无法做自检：" + why, log)
    bad = 0
    for kind in ("overlap0", "violations", "rounds", "slow-writer", "no-done"):
        ok2, why2 = judge(corrupt(log, kind))
        if ok2:
            print("FAIL: 日志变异 %s 没被抓到（判据是瞎的）" % kind)
            bad += 1
        else:
            print("  [log-mutation caught] %-12s -> %s" % (kind, why2))
    return bad


def patch_source(path, old, new):
    with open(path, "r", newline="", encoding="utf-8") as f:
        s = f.read()
    if s.count(old) != 1:
        raise SystemExit("变异点不唯一（%d 处）：%s" % (s.count(old), old[:60]))
    with open(path, "w", newline="", encoding="utf-8") as f:
        f.write(s.replace(old, new, 1))


def mutate():
    """两条真实源码变异：每条都必须让判据报红，然后还原。"""
    bad = 0
    for name, (rel, old, new) in MUTATIONS.items():
        path = os.path.join(ROOT, rel)
        with open(path, "r", newline="", encoding="utf-8") as f:
            original = f.read()
        try:
            patch_source(path, old, new)
            build()
            rc = run_once(verbose=False)
            if rc == 0:
                print("FAIL: 变异 %s 没被抓到（判据是瞎的）" % name)
                bad += 1
            else:
                print("  [mutation caught] %s" % name)
        finally:
            with open(path, "w", newline="", encoding="utf-8") as f:
                f.write(original)
    build()   # 别把变异后的镜像留给后面的人
    if bad:
        print("FAIL: %d/%d 条变异没被抓到" % (bad, len(MUTATIONS)))
        return 1
    print("PASS: %d/%d 条真实变异都被抓到" % (len(MUTATIONS), len(MUTATIONS)))
    return 0


def main():
    if not os.path.isfile(QEMU):
        # QEMU 是这一档的唯一证据来源，没有它就不是「通过」而是「没验」。
        return fail("找不到 QEMU（%s），出口 FAIL 而不是 SKIP" % QEMU)
    build()
    if not os.path.isfile(ELF):
        return fail("找不到 " + ELF + "，构建后仍缺内核镜像")
    if "--mutate" in sys.argv[1:]:
        return mutate()

    # 先跑一次拿到真实日志，再拿它做日志变异自检
    con = Console()
    try:
        if not con.pump_until("[posixrw] joined", 75.0):
            return fail("75 秒内没等到 [posixrw] joined（App 卡死？）", con.log)
        con.pump_until("\x00never", 0.5)
        log = con.log
    finally:
        con.close()

    ok, why = judge(log)
    if not ok:
        return fail(why, log)
    bad = self_check(log)
    if bad:
        return 1
    print("POSIX-RW-GATE OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
