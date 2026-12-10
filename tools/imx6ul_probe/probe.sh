#!/usr/bin/env bash
# i.MX6ULL / Cortex-A7 载体自检：编一个极简裸机程序，用 QEMU 起 A7，看串口有没有字。
#
# 判据（三条全中才算 PASS）：
#   1) 出现 `hello from mcimx6ul-evk cortex-a7`
#   2) 出现 `probe: uart1=0x02020000 sp=0x9ff00000`
#   3) 出现 `1611469364`（= 0x600D1234 的十进制，证明 putu_ 真在算）
#
# 退出码：0 = PASS；1 = FAIL（逐条打印哪条没中）；2 = 环境缺件（SKIP，打印缺什么）。
#
# 用法: tools/imx6ul_probe/probe.sh [--keep]
#   --keep  保留构建目录（默认构建目录在系统临时目录下，跑完即删）
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
KEEP=0
[ "${1:-}" = "--keep" ] && KEEP=1

GCC=${ARM_GCC:-/d/AItools/msys2/msys64/ucrt64/bin/arm-none-eabi-gcc.exe}
QEMU=${QEMU_ARM:-/d/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe}
[ -x "$QEMU" ] || QEMU=/d/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe
TIMEOUT_SEC=${TIMEOUT_SEC:-8}

missing=0
if [ ! -x "$GCC" ]; then echo "SKIP: arm-none-eabi-gcc 不存在（ARM_GCC=$GCC）"; missing=1; fi
if [ ! -x "$QEMU" ]; then echo "SKIP: qemu-system-arm 不存在（QEMU_ARM=$QEMU）"; missing=1; fi
if [ "$missing" -ne 0 ]; then exit 2; fi

BUILD=$(mktemp -d "${TMPDIR:-/tmp}/imx6ul_probe.XXXXXX") || exit 2
cleanup() { [ "$KEEP" -eq 1 ] && { echo "build dir kept: $BUILD"; } || rm -rf "$BUILD"; }
trap cleanup EXIT

echo "gcc  : $("$GCC" -dumpversion)  ($GCC)"
echo "qemu : $("$QEMU" --version 2>&1 | head -1)"
echo "build: $BUILD"

# 1) 编
"$GCC" -mcpu=cortex-a7 -marm -nostdlib -nostartfiles -ffreestanding -O1 \
       -T "$HERE/link.ld" "$HERE/start.S" "$HERE/probe.c" -o "$BUILD/probe.elf" || {
  echo "FAIL: 编译失败"; exit 1; }

# 2) 跑。-kernel 传相对路径（QEMU 的窄字符 API 吃不下中文绝对路径）。
cd "$BUILD" || exit 2
timeout "$TIMEOUT_SEC" "$QEMU" -M mcimx6ul-evk -m 512M \
        -kernel probe.elf -display none -serial stdio > out.txt 2>&1
# timeout 到点杀 QEMU 是正常路径（探针是死循环），rc=124 可接受。

echo "--- serial output ---"
cat out.txt
echo "--------------------"

rc=0
grep -qF "hello from mcimx6ul-evk cortex-a7" out.txt || { echo "FAIL: 缺第一行 hello"; rc=1; }
grep -qF "probe: uart1=0x02020000 sp=0x9ff00000" out.txt || { echo "FAIL: 缺第二行 probe"; rc=1; }
grep -qF "1611469364" out.txt || { echo "FAIL: 缺 0x600D1234 的十进制"; rc=1; }

if [ "$rc" -eq 0 ]; then echo "IMX6UL-PROBE OK"; else echo "IMX6UL-PROBE FAIL"; fi
exit "$rc"
