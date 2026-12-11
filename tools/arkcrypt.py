#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""arkcrypt.py -- 把程序镜像封成 Ark RTOS 的信封（或解回来 / 看清信封头）。

信封格式与内核 kernelsrc/include/arkrtos_crypto.h 完全一致；两份实现互相
对拍（tools/crypto_gate.py 的跨语言一条）：Python 封的，内核解得开；内核
封的，Python 解得开。算法只用标准原语：

    k_enc = SHA-256("arkrtos-env-enc" || key)
    k_mac = SHA-256("arkrtos-env-mac" || key)
    ciphertext = ChaCha20(k_enc, nonce, counter 从 0 起) XOR 明文
    tag = HMAC-SHA256(k_mac, hdr[0:32] || ciphertext)[:16]

为什么不引 cryptography/pyca：这台机器上装没装不确定，而这个工具要在
CI 的裸环境里跑。ChaCha20 一百来行，SHA-256/HMAC 用标准库，够用。

用法：
    python tools/arkcrypt.py genkey
    python tools/arkcrypt.py seal  -i hello.arkvm -o hello.arkvm.enc -k <64hex> [--key-id 0] [--nonce <24hex>]
    python tools/arkcrypt.py open  -i hello.arkvm.enc -o hello.arkvm -k <64hex>
    python tools/arkcrypt.py info  hello.arkvm.enc
    python tools/arkcrypt.py selftest

退出码：0 成功；1 失败（selftest 失败也在这里报，门禁直接看退出码）。
"""

import argparse
import hashlib
import hmac
import os
import struct
import sys

MAGIC = 0x584B5241          # "ARKX" little endian
VERSION = 1
CIPHER_CHACHA20_HMAC = 1
HDR_SIZE = 48
AAD_SIZE = 32
TAG_SIZE = 16
KEY_SIZE = 32
NONCE_SIZE = 12

K_ENC_LABEL = b"arkrtos-env-enc"
K_MAC_LABEL = b"arkrtos-env-mac"


# --------------------------------------------------------------------------
# ChaCha20（RFC 8439 §2.3/§2.4），96 位 nonce + 32 位块计数器
# --------------------------------------------------------------------------
def _rotl32(x, n):
    return ((x << n) | (x >> (32 - n))) & 0xFFFFFFFF


def _quarter(s, a, b, c, d):
    s[a] = (s[a] + s[b]) & 0xFFFFFFFF
    s[d] ^= s[a]
    s[d] = _rotl32(s[d], 16)
    s[c] = (s[c] + s[d]) & 0xFFFFFFFF
    s[b] ^= s[c]
    s[b] = _rotl32(s[b], 12)
    s[a] = (s[a] + s[b]) & 0xFFFFFFFF
    s[d] ^= s[a]
    s[d] = _rotl32(s[d], 8)
    s[c] = (s[c] + s[d]) & 0xFFFFFFFF
    s[b] ^= s[c]
    s[b] = _rotl32(s[b], 7)


def chacha20_block(key, nonce, counter):
    state = list(struct.unpack("<4I", b"expand 32-byte k"))
    state += list(struct.unpack("<8I", key))
    state += [counter & 0xFFFFFFFF]
    state += list(struct.unpack("<3I", nonce))
    x = state[:]
    for _ in range(10):
        _quarter(x, 0, 4, 8, 12)
        _quarter(x, 1, 5, 9, 13)
        _quarter(x, 2, 6, 10, 14)
        _quarter(x, 3, 7, 11, 15)
        _quarter(x, 0, 5, 10, 15)
        _quarter(x, 1, 6, 11, 12)
        _quarter(x, 2, 7, 8, 13)
        _quarter(x, 3, 4, 9, 14)
    return struct.pack("<16I", *[(x[i] + state[i]) & 0xFFFFFFFF for i in range(16)])


def chacha20_xor(data, key, nonce, stream_off=0):
    """与内核的 arkrtos_crypto_chacha20_xor 同语义：可按字节偏移取流。"""
    if len(key) != KEY_SIZE or len(nonce) != NONCE_SIZE:
        raise ValueError("key must be 32 bytes, nonce 12 bytes")
    out = bytearray(data)
    counter = stream_off // 64
    skip = stream_off % 64
    pos = 0
    while pos < len(out):
        ks = chacha20_block(key, nonce, counter)
        n = min(64 - skip, len(out) - pos)
        for i in range(n):
            out[pos + i] ^= ks[skip + i]
        pos += n
        skip = 0
        counter = (counter + 1) & 0xFFFFFFFF
    return bytes(out)


# --------------------------------------------------------------------------
# 信封
# --------------------------------------------------------------------------
def derive_keys(key):
    if len(key) != KEY_SIZE:
        raise ValueError("key must be 32 bytes")
    return (hashlib.sha256(K_ENC_LABEL + key).digest(),
            hashlib.sha256(K_MAC_LABEL + key).digest())


def seal(key, plain, key_id=0, nonce=None):
    if nonce is None:
        nonce = os.urandom(NONCE_SIZE)
    if len(nonce) != NONCE_SIZE:
        raise ValueError("nonce must be 12 bytes")
    k_enc, k_mac = derive_keys(key)
    hdr = bytearray(HDR_SIZE)
    struct.pack_into("<I", hdr, 0, MAGIC)
    hdr[4] = VERSION
    hdr[5] = CIPHER_CHACHA20_HMAC
    hdr[6] = key_id & 0xFF
    hdr[7] = 0
    struct.pack_into("<I", hdr, 8, len(plain))
    hdr[12:24] = nonce
    # hdr[24:32] 保持 0
    ct = chacha20_xor(plain, k_enc, nonce, 0)
    tag = hmac.new(k_mac, bytes(hdr[:AAD_SIZE]) + ct, hashlib.sha256).digest()[:TAG_SIZE]
    hdr[AAD_SIZE:AAD_SIZE + TAG_SIZE] = tag
    return bytes(hdr) + ct


def open_envelope(blob, key):
    if len(blob) < HDR_SIZE:
        raise ValueError("shorter than envelope header")
    if struct.unpack_from("<I", blob, 0)[0] != MAGIC:
        raise ValueError("no ARKX magic")
    if blob[4] != VERSION or blob[5] != CIPHER_CHACHA20_HMAC or blob[7] != 0:
        raise ValueError("unsupported envelope version/cipher")
    if any(b != 0 for b in blob[24:32]):
        raise ValueError("reserved bytes not zero")
    inner_len = struct.unpack_from("<I", blob, 8)[0]
    nonce = blob[12:24]
    tag = blob[AAD_SIZE:AAD_SIZE + TAG_SIZE]
    ct = blob[HDR_SIZE:]
    if len(ct) != inner_len:
        raise ValueError("ciphertext length %d != inner_len %d" % (len(ct), inner_len))
    k_enc, k_mac = derive_keys(key)
    want = hmac.new(k_mac, blob[:AAD_SIZE] + ct, hashlib.sha256).digest()[:TAG_SIZE]
    if not hmac.compare_digest(want, tag):
        raise ValueError("tag mismatch")
    return chacha20_xor(ct, k_enc, nonce, 0), blob[6]


def info(path):
    with open(path, "rb") as f:
        head = f.read(HDR_SIZE)
    if len(head) < HDR_SIZE or struct.unpack_from("<I", head, 0)[0] != MAGIC:
        return "plaintext (no envelope): %s" % path
    inner_len = struct.unpack_from("<I", head, 8)[0]
    return ("envelope v%d cipher=%d key_id=%d inner_len=%d nonce=%s tag=%s (%s)"
            % (head[4], head[5], head[6], inner_len,
               head[12:24].hex(), head[AAD_SIZE:AAD_SIZE + TAG_SIZE].hex(), path))


# --------------------------------------------------------------------------
# selftest：RFC 8439 向量 + 往返 + 篡改
# --------------------------------------------------------------------------
def selftest():
    checks = 0
    fails = 0

    def ck(cond, what):
        nonlocal checks, fails
        checks += 1
        if not cond:
            fails += 1
            print("FAIL %s" % what)

    key = bytes(range(32))
    nonce = bytes.fromhex("000000000000004a00000000")
    block1 = chacha20_block(key, nonce, 1).hex()
    ck(block1 ==
       "224f51f3401bd9e12fde276fb8631ded8c131f823d2c06e27e4fcaec9ef3cf78"
       "8a3b0aa372600a92b57974cded2b9334794cba40c63e34cdea212c4cf07d41b7",
       "RFC 8439 block vector")

    # 可寻址：偏移 37 起的流 == 整段流的同一段
    data = bytes((i * 7 + 1) & 0xFF for i in range(200))
    whole = chacha20_xor(data, key, bytes(12), 0)
    part = chacha20_xor(data[37:137], key, bytes(12), 37)
    ck(part == whole[37:137], "stream seek")

    k = bytes.fromhex("00112233445566778899aabbccddeeff"
                      "00112233445566778899aabbccddeeff")
    plain = bytes((i * 31 + 17) & 0xFF for i in range(500))
    blob = seal(k, plain, 0, nonce)
    ck(blob[HDR_SIZE:HDR_SIZE + 500] != plain, "ciphertext hides plaintext")
    back, key_id = open_envelope(blob, k)
    ck(back == plain and key_id == 0, "roundtrip")

    # 逐字节篡改：密文 / tag / 头字段，必须都被拒
    for off in (HDR_SIZE, HDR_SIZE + 250, AAD_SIZE, 6, 8, 12):
        bad = bytearray(blob)
        bad[off] ^= 0x01
        try:
            open_envelope(bytes(bad), k)
            ck(False, "tamper at %d accepted" % off)
        except ValueError:
            ck(True, "tamper at %d rejected" % off)

    # 错密钥
    try:
        open_envelope(blob, bytes(32))
        ck(False, "wrong key accepted")
    except ValueError:
        ck(True, "wrong key rejected")

    # 截断
    try:
        open_envelope(blob[:-1], k)
        ck(False, "truncated accepted")
    except ValueError:
        ck(True, "truncated rejected")

    print("arkcrypt selftest: %d checks, %d fails" % (checks, fails))
    return 0 if fails == 0 else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description="Ark RTOS envelope tool (ChaCha20 + HMAC-SHA256)")
    sub = ap.add_subparsers(dest="cmd")

    p = sub.add_parser("genkey", help="32-byte key as 64 hex chars")
    p = sub.add_parser("seal", help="wrap an image into an envelope")
    p.add_argument("-i", "--input", required=True)
    p.add_argument("-o", "--output", required=True)
    p.add_argument("-k", "--key", required=True, help="64 hex chars")
    p.add_argument("--key-id", type=int, default=0)
    p.add_argument("--nonce", default=None, help="24 hex chars (default: random)")
    p = sub.add_parser("open", help="unwrap an envelope back to the image")
    p.add_argument("-i", "--input", required=True)
    p.add_argument("-o", "--output", required=True)
    p.add_argument("-k", "--key", required=True, help="64 hex chars")
    p = sub.add_parser("info", help="print the envelope header")
    p.add_argument("path")
    sub.add_parser("selftest", help="run the built-in vectors")

    args = ap.parse_args(argv)

    if args.cmd == "genkey":
        print(os.urandom(KEY_SIZE).hex())
        return 0
    if args.cmd == "selftest":
        return selftest()
    if args.cmd == "info":
        print(info(args.path))
        return 0

    if args.cmd in ("seal", "open"):
        try:
            key = bytes.fromhex(args.key)
        except ValueError:
            print("arkcrypt: key is not hex", file=sys.stderr)
            return 1
        if len(key) != KEY_SIZE:
            print("arkcrypt: key must be 64 hex chars", file=sys.stderr)
            return 1
        with open(args.input, "rb") as f:
            blob = f.read()
        try:
            if args.cmd == "seal":
                nonce = bytes.fromhex(args.nonce) if args.nonce else None
                out = seal(key, blob, args.key_id, nonce)
            else:
                out, _key_id = open_envelope(blob, key)
        except ValueError as exc:
            print("arkcrypt: %s" % exc, file=sys.stderr)
            return 1
        tmp = args.output + ".tmp"
        with open(tmp, "wb") as f:
            f.write(out)
        os.replace(tmp, args.output)
        print("arkcrypt: %s %s -> %s (%d B)" % (args.cmd, args.input, args.output, len(out)))
        return 0

    ap.print_help()
    return 1


if __name__ == "__main__":
    sys.exit(main())
