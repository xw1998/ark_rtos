#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把真实发行版（龙芯 glibc sysroot）的 ELF 送进 QEMU 里的 Ark RTOS 跑一遍。

为什么需要它
------------
`fs put` 是设备侧的命令，宿主侧的 `tools/fs_put.py` 只会走串口（pyserial）。
而 QEMU 的串口在本仓的验证手法里是 **TCP chardev**（`shell_check.py`、
`qemu_shell_drive.py` 都是这条），所以「把 150 KiB 的 ld.so.1、1.5 MiB 的
libc.so.6 送进镜像」需要一份走 socket 的驱动。这份脚本就是那一层：它不说
任何「支持/不支持」的判断，只负责把字节送进去、把串口原样打出来，判据交给
调用者（门禁）或人。

协议（与 `kernelsrc/shell/arkrtos_shell_fs.c` 的 `fs put` 一一对应）
--------------------------------------------------------------------
  1. 宿主发 `fs put <path> <len>` + CRLF；
  2. 设备清掉输入里残留的字节，然后打印
     `fs put: one flow byte per chunk (0x06 = next, 0x15 = stop)`；
     这一行出现之后，串口上到达的字节**全部**是文件内容，不再是命令行；
  3. 每个分块：宿主发 <=256 字节 → 设备写进 littlefs → 回一个 0x06；
  4. 全部分块 ACK 完之后设备打印 `fs put: ok, <len> bytes in <path>`。

用法
----
    # 上一轮留下的镜像要重编时先 make（见 docs/真实Linux动态链接-范围与分期.md）
    python tools/realbin_run.py \
        --put D:/tmp/realbin/hello_dyn.elf:/mnt/ram/hello_dyn.elf \
        --put <sysroot>/usr/lib64/ld-2.28.so:/mnt/ram/lib64/ld.so.1 \
        --cmd "mkdir /mnt/ram/lib64" \
        --cmd "exec /mnt/ram/hello_dyn.elf" \
        --cmd "lxstat"

三条纪律
--------
  * `--cmd` 按顺序发，发出去之后固定等 `--wait` 秒再发下一条（设备侧的命令
    没有「结束标记」，只有提示符；靠固定等待比靠正则匹配提示符更稳，因为
    提示符会和正在跑的程序输出交错）。
  * `--pre` 先于任何 `--put` 发（建目录），`--put` 又在 `--cmd` 之前执行：`fs put` 会占住输入通路，混在命令中间会
    和行编辑器抢字节。
  * 全程原样打印串口输出（`--quiet` 只省略逐块进度），不做过滤——P1 的判据
    就是「ld.so 自己发出了第一个 syscall」，那一条只能用 `lxstat` 读数看。
"""

import argparse
import os
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, ".."))
BUILD = os.path.join(ROOT, "build", "qemu_loongarch64")
DEFAULT_ELF = "ark_qemu_la64.elf"

QEMU_FALLBACKS = [
    "D:/env/tools/qemu/qemu9/mingw64/bin/qemu-system-loongarch64.exe",
    r"D:\env\tools\qemu\qemu9\mingw64\bin\qemu-system-loongarch64.exe",
]

ACK = 0x06
NAK = 0x15
CHUNK = 256


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def find_qemu(explicit):
    for c in ([explicit] if explicit else []) + QEMU_FALLBACKS:
        if c and os.path.isfile(c):
            return c
    return None


class Dev(object):
    def __init__(self, sock, quiet=False):
        self.sock = sock
        self.quiet = quiet
        self.log = bytearray()

    def _recv(self, tmo):
        self.sock.settimeout(tmo)
        try:
            b = self.sock.recv(65536)
        except socket.timeout:
            return b""
        except OSError:
            return b""
        if b:
            self.log += b
        return b

    def pump(self, secs):
        end = time.time() + secs
        while time.time() < end:
            self._recv(max(0.0, min(0.05, end - time.time())))

    def wait_for(self, needle, timeout):
        """等 needle 出现；返回 True/False。已经出现过也立刻返回 True。"""
        end = time.time() + timeout
        pat = needle.encode("utf-8") if isinstance(needle, str) else needle
        while pat not in self.log:
            if time.time() >= end:
                return False
            self._recv(0.05)
        return True

    def text(self):
        return bytes(self.log).decode("utf-8", "replace")

    def send(self, line):
        self.sock.sendall(line.encode("ascii") + b"\r")
        self.pump(0.15)

    def send_raw(self, data):
        self.sock.sendall(data)

    def take_ack(self, timeout):
        """从缓冲里找流控字节；它之前的内容都是设备日志，留在 log 里。"""
        end = time.time() + timeout
        while True:
            i = self.log.find(ACK)
            j = self.log.find(NAK)
            if (i >= 0) and ((j < 0) or (i < j)):
                del self.log[:i + 1]
                return "ack"
            if (j >= 0) and ((i < 0) or (j < i)):
                del self.log[:j + 1]
                return "nak"
            if time.time() >= end:
                return "timeout"
            self._recv(0.05)


def put(dev, host, guest, quiet):
    data = open(host, "rb").read()
    if not data:
        print("refuse: %s is empty" % host)
        return False
    dev.log = bytearray()
    dev.send_raw(("fs put %s %d\r\n" % (guest, len(data))).encode("ascii"))
    if not dev.wait_for("one flow byte per chunk", 15.0):
        print("no fs put window for %s -- is the volume mounted?\n%s"
              % (guest, dev.text()))
        return False
    # 窗口打开之后到达的字节全是数据：把缓冲区清掉，避免把公告行当内容。
    dev.log = bytearray()
    sent = 0
    while sent < len(data):
        piece = data[sent:sent + CHUNK]
        dev.send_raw(piece)
        verdict = dev.take_ack(10.0)
        if verdict == "nak":
            print("device refused at offset %d\n%s" % (sent, dev.text()))
            return False
        if verdict == "timeout":
            print("no flow byte after offset %d\n%s" % (sent, dev.text()))
            return False
        sent += len(piece)
        if (not quiet) and (sent % 8192 == 0):
            print("  %d/%d bytes -> %s" % (sent, len(data), guest))
    if not dev.wait_for("fs put: ok", 15.0):
        print("bytes accepted but no confirmation for %s\n%s"
              % (guest, dev.text()))
        return False
    if not quiet:
        print("put ok: %s (%d bytes)" % (guest, len(data)))
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default=os.environ.get("QEMU_LA64"))
    ap.add_argument("--elf", default=os.path.join(BUILD, DEFAULT_ELF))
    ap.add_argument("--put", action="append", default=[],
                    metavar="HOST:GUEST",
                    help="upload HOST to the device path GUEST before running commands")
    ap.add_argument("--pre", action="append", default=[],
                    help="command to run before any --put (e.g. mkdir)")
    ap.add_argument("--cmd", action="append", default=[],
                    help="shell command to send, in order")
    ap.add_argument("--wait", type=float, default=2.0,
                    help="seconds to let each command run (default 2.0)")
    ap.add_argument("--boot", type=float, default=10.0,
                    help="seconds to wait for the shell banner/prompt")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    qemu = find_qemu(args.qemu)
    if not qemu:
        print("no qemu-system-loongarch64 found (use --qemu)")
        return 2
    if not os.path.isfile(args.elf):
        print("no kernel image: %s" % args.elf)
        return 2

    port = free_port()
    cmd = [
        qemu,
        "-kernel", os.path.basename(args.elf),
        "-display", "none",
        "-chardev", "socket,id=c0,host=127.0.0.1,port=%d,server=on,wait=on" % port,
        "-serial", "chardev:c0",
    ]
    proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL,
                            cwd=os.path.dirname(args.elf) or ".")
    sock = None
    try:
        for _ in range(100):
            try:
                sock = socket.create_connection(("127.0.0.1", port), 0.2)
                break
            except OSError:
                time.sleep(0.1)
        if sock is None:
            print("cannot connect to QEMU chardev on port %d" % port)
            return 1
        dev = Dev(sock, args.quiet)

        dev.pump(args.boot)
        if "ark@arkrtos:" not in dev.text():
            print("no shell prompt within %.1fs\n%s" % (args.boot, dev.text()))
            return 1

        for c in args.pre:
            dev.send(c)
            dev.pump(args.wait)

        for spec in args.put:
            host, _, guest = spec.rpartition(":")
            if not host or not guest:
                print("--put wants HOST:GUEST, got %r" % spec)
                return 2
            if not os.path.isfile(host):
                print("missing host file: %s" % host)
                return 2
            if not put(dev, host, guest, args.quiet):
                return 1

        for c in args.cmd:
            dev.send(c)
            dev.pump(args.wait)

        dev.pump(0.5)
        print("==== serial ====")
        print(dev.text())
        return 0
    finally:
        try:
            if sock is not None:
                sock.close()
        except OSError:
            pass
        proc.terminate()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    sys.exit(main())
