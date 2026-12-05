#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""宿主可编 TU 的编译器告警门禁：-Wall -Wextra 必须零告警。

为什么需要这一项
----------------
这台机器上没有 cppcheck / MISRA / clang-tidy，宿主那份 GCC 4.8 也没有 -fanalyzer
（GCC 10 才有）。真正能跑路径敏感分析的是本机交叉工具链自带的
riscv64-unknown-elf-gcc-10.2.0，那条线是独立的 tools/analyzer_gate.py（ci_gate 的
analyzer 项，2026-11-18 接）。本脚本只做更小的那一半：把编译器自己的语义分析开到满，
-Wall -Wextra -Wshadow 覆盖未初始化、隐式声明、有符号/无符号混用、返回值未用、
数组越界初判、内外层变量同名遮蔽等。它**不等于静态分析**，只是比默认告警多看一眼。

2026-11-18 起把「接口暴露」这一类也收进来了（-Wmissing-prototypes
-Wstrict-prototypes -Wold-style-definition）。此前 21 个 TU 上这三条共 25 条，
全部是 -Wmissing-prototypes，分两族：
  * 内核 5 条 —— arkrtos_mq_send_from_isr / arkrtos_mq_recv_from_isr 与
    arkrtos_sem_post_from_isr 在 arkrtos.h 里有声明，但定义它们的 TU 只
    include 模块头，模块头里没有原型 ⇒ 定义点看不见原型；外加宿主档
    （ARKRTOS_SYNC_HOST_TEST）里不是 static 的 arkrtos_mtx_propagate /
    arkrtos_mtx_recalc_priority。修法是把原型补进各自的模块头（mq.h / sync.h）
    与宿主档分支，不制造新的公共 API。
  * 测试桩 20 条 —— 测试文件就地替掉内核函数（trace 钩子 12、端口开关 2、
    四个 ready 查询 4、arkrtos_fault_record 与 arkrtos_shell_print 各 1），
    桩定义前没有原型。修法是「先声明后定义」。
-Wstrict-prototypes / -Wold-style-definition 这次一条都没报（全仓签名都带原型），
一并钉住是为防止以后退化成 K&R 风格。
-Wconversion（含它隐含的 -Wsign-conversion）2026-11-19 起打开。此前 21 个 TU 上共
33 条（6 条窄化 + 27 条符号），当时的判断是"逐条改等于改数据通路，风险大于收益，
要动必须先定口径"。这次定的口径只有两条：

  1. 只加**显式转换**，不改变量类型、不改比较语义、不改算法。窄化处写 (uint8) /
     (uint16)，把原来隐式发生的截断写明；句柄掩码比较写成 ((uint32)handle & MASK)，
     位模式与原来逐位相同（int32 -> uint32 是保值转换）。
  2. 判据不是"编译过了"，而是**默认档 LA64 镜像逐字节不变**：转换只该改变编译器
     看到的意图，不该改变生成的指令与数据。

-Wcast-qual 2026-11-19 也一并打开。2026-11-17 记的是 14 条、全在
test_eset_host.c；2026-11-19 在同一批 21 个 TU 上复核为 0 条 —— 那 14 条已经被中间
几笔改掉了（丢 const 都在测试桩里，随桩声明一起整理），哈希与行为都没变。开档时
特意先数一遍而不是照旧数字写口径：**照旧数字开档会让门禁先红一次，而"14 条"其实
早就不成立了**。

-Wwrite-strings 同日也开了，代价是把 create/open 的 name 入参改成 const char*：
共 57 处 —— 53 处 name 形参（公开头 23 = arkrtos.h 11 + 七个模块头 12；内核定义 16；
SDK 14 = app_sdk 11 + driver_sdk 2 + driver_sdk.h 1），加 4 处 copy_name helper 的
src 参数，外加 test_eset_host.c 里 14 处已经多余的 (char *)"..." 转型。这条改动是
纯签名放宽：内核侧每一处都把 name 拷进定长数组，没有任何地方保存指针（写之前 grep
过 name = name 一类的赋值，只有 rt/sec 两处链式只读，而它们本来就是 const 入参），
所以调用方传 char* 照样编过，ABI 与指令都不变；先例是 arkrtos_mempool_create_internal
本来就收 const char*。

为什么先开 -Wcast-qual 再看 -Wwrite-strings：单独开 -Wcast-qual 时这 14 条一条都不报，
因为 (char *)"literal" 里的字面量此时还是 char[N]；一旦 -Wwrite-strings 把字面量变成
const char[]，同一批转型立刻变成"丢弃限定符"。两个选项是耦合的，只开一个会得到
"0 条"的假安全读数 —— 这一条本身就是开档顺序的教训。

-Wpointer-arith / -Wundef / -Wbad-function-cast 同日也一并打开（2026-11-19 复核各 0 条，
源码零改动）。它们不是"抓到过东西"的选项，开着只为钉住防退化：一旦有人往
指针算术里塞不该有的假设、写 #if 时不带 defined、或把函数返回值强转成另一种类型，
门禁立刻红。数字登记在 docs/欠账盘点.md。

至此这批 TU 上的选项集是十二条，全部零告警 —— 但**零告警不等于零缺陷**：它只说明
这批 TU 在这十二条规则下没露破口，逻辑问题要靠 analyzer 那一档与用例。

它抓到过真东西：2026-11-17 它在 arkrtos_sync.c 上翻出 arkrtos_sync_release_task()
里的 p_tsk 声明了却从未赋值 —— 死任务的锁永远不会移交、等待队列永远摘不干净。
那种缺陷编译通过、上板也不报错，只有读代码或看告警能发现。

这条路为什么只覆盖这 82 个 TU
-----------------------------
内核绝大多数文件依赖架构头（`__svc`、CMSIS、LA64 的 CSR 宏、RISC-V 的 PMP 常量），
宿主的 x86 gcc 编不了，硬编也只会得到一堆"这个架构没有"的噪声。所以本门禁只跑
**宿主用例已经链接到的那批 TU**：40 条用例配置（每条 = 测试文件 + 被测模块）+ SDK stdio
（2026-11-22 由 73 增至 78；`sign` / `blk` / `dev` / `event` / `export` / `init` / `hwsafe` / `audit` / `mpu` 各按两档编两次，
`log` / `timer` 与 `cfg` 各按三档编三次(log / log-noring / log-off、
timer / timer-tickless / timer-off、cfg / cfg-guard / cfg-nousage)，
模块跟着编同样多次）。
剩下的文件要用各自工具链（armcc/armclang、loongarch64-newlib-elf-gcc、
riscv64 工具链）编，那是另一件事，本门禁不声称覆盖它们。

判据与边界
----------
* 判据 = 每一条 TU 编译成功且输出里没有 "warning:"。有任何一条告警就红。
* 选项集固定为 WARN_FLAGS（-Wall -Wextra -Wshadow + 三条接口暴露告警
  + -Wconversion + -Wcast-qual + -Wwrite-strings + -Wpointer-arith
  + -Wundef + -Wbad-function-cast，共十二条）；
  加选项要先在宿主 82 个 TU 上跑成零告警，并在 docstring 里写清口径。
* 这里只证明"编译器在这个配置下没话说"，不证明没有逻辑缺陷；也不是 MISRA /
  认证意义上的静态分析。别拿它当"静态分析已完成"。
* 按档豁免（2026-12-05 起）：CASES 的 dict 可以给 `warn_off`，列出该档在这十二
  条下**结构性误报**的选项。当前只有 ldrv 档：linuxshim 的 `IS_ERR()` 宏直接
  强转函数返回值、驱动侧的 `void *` 算术，都是「Linux 源码原样编进来」的既定
  写法，`-Wbad-function-cast` / `-Wcast-qual` / `-Wpointer-arith` 对它们是误报。
  豁免会逐档打进汇总行（`另 N 档按口径关掉指定选项…`），不静默；新增豁免必须
  在 case 里写清是哪几条、为什么，不许整档跳过。
* 宏组合与 tools/ci_gate.py 里对应的 *-host 检查逐条一致；改那边要同步这里。

用法
----
    python tools/warn_gate.py
    python tools/warn_gate.py --gcc D:/mingw/MinGW/bin/gcc.exe

退出码 0 = 零告警；1 = 有告警或编不过。
"""

import argparse
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from coverage_gate import CASES, COMMON_INC, _case, find_cc, mingw_prefix  # noqa: E402
from tempdir_util import TempDir  # noqa: E402

# 固定选项集，共十二条：前三条问「编译器能确定是错的吗」，接下来三条问「接口有没有
# 露在暗处」，conversion / cast-qual / write-strings 问「类型意图有没有被隐式丢掉」，
# 最后三条（pointer-arith / undef / bad-function-cast）零告警、纯钉住防退化。
# 加选项必须先跑成零告警再改这里，否则门禁会先红一次。
WARN_FLAGS = ["-Wall", "-Wextra", "-Wshadow",
              "-Wmissing-prototypes", "-Wstrict-prototypes", "-Wold-style-definition",
              "-Wconversion", "-Wcast-qual", "-Wwrite-strings",
              "-Wpointer-arith", "-Wundef", "-Wbad-function-cast"]

# 与 CASES 同源的补一条：SDK stdio 的宿主用例（对应 ci_gate 的 sdk-stdio-host）。
EXTRA = [("sdk-stdio", "kernelsrc/sdk/app_sdk/tests/test_stdio_host.c", [], [])]


def _dec(b):
    for enc in ("utf-8", "gbk"):
        try:
            return b.decode(enc)
        except Exception:
            pass
    return b.decode("latin-1")


def compile_one(cc, src, defs, incs=(), extra_flags=()):
    cmd = ([cc] + mingw_prefix(cc) +
           ["-std=gnu11", "-O0"] + WARN_FLAGS + list(extra_flags)
           + ["-c", "-o", os.devnull,
              src] + list(defs) + list(incs) + COMMON_INC)
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True)
    out = _dec(r.stdout) + _dec(r.stderr)
    warn = [l for l in out.splitlines() if "warning:" in l]
    err = [l for l in out.splitlines() if "error:" in l]
    return r.returncode, warn, err


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gcc", default=None)
    ap.add_argument("--selfcheck", action="store_true",
                    help="先证明这条门禁真能看见告警（防假绿）")
    args = ap.parse_args()

    cc = find_cc(args.gcc)
    if not cc:
        print("WARN-GATE FAIL: 没有宿主 C 编译器（设置 ARKRTOS_HOST_CC）")
        return 1

    if args.selfcheck:
        # 一条必然告警的 TU（未用参数 + 未初始化读）：如果连它都报 0 条，
        # 说明是门禁瞎了而不是代码干净。
        with TempDir() as td:
            bad_c = os.path.join(td, "deliberate_warning.c")
            with open(bad_c, "w", encoding="utf-8") as f:
                f.write("int probe(int unused_arg)\n{\n    int x;\n    return x;\n}\n")
            _rc, warn, _err = compile_one(cc, bad_c, [])
            if not warn:
                print("WARN-GATE selfcheck FAIL: 故意写坏的 TU 一条告警都没报")
                return 1
            print("selfcheck ok: 故意写坏的 TU 被报出 %d 条告警" % len(warn))

            # 第二条探针专测接口暴露那三条：没有原型的非 static 函数必须被报出
            # -Wmissing-prototypes。-Wall/-Wextra 对它是沉默的，所以这一条同时
            # 证明「新加的三个选项真的在命令行上」。
            miss_c = os.path.join(td, "deliberate_missing_proto.c")
            with open(miss_c, "w", encoding="utf-8") as f:
                f.write("int probe_no_proto(int v)\n{\n    return v;\n}\n")
            _rc2, warn2, _err2 = compile_one(cc, miss_c, [])
            hit = [l for l in warn2 if "missing-prototypes" in l]
            if not hit:
                print("WARN-GATE selfcheck FAIL: 没有原型的函数没被 -Wmissing-prototypes 报出")
                return 1
            print("selfcheck ok: 无原型探针被报出 %d 条" % len(hit))
        return 0

    tus = []
    waived = []
    for case in CASES:
        name, test, mods, defs, _marker, incs, _argv = _case(case)
        extra = case[5] if len(case) > 5 else {}
        off = list(extra.get("warn_off", []))
        if off:
            waived.append((name, off))
        tus.append((name, test, defs, incs, off))
        for m in mods:
            tus.append((name, m, defs, incs, off))
    for name, test, mods, defs in EXTRA:
        tus.append((name, test, defs, [], ()))
        for m in mods:
            tus.append((name, m, defs, [], ()))

    bad = 0
    total = 0
    for name, src, defs, incs, off in tus:
        rc, warn, err = compile_one(cc, src, defs, incs, off)
        total += len(warn)
        if rc != 0 or err:
            bad += 1
            print("FAIL %-10s %-46s 编不过" % (name, src))
            for l in err[:3]:
                print("       " + l[:150])
        elif warn:
            bad += 1
            print("FAIL %-10s %-46s %d 条告警" % (name, src, len(warn)))
            for l in warn[:5]:
                print("       " + l.replace(ROOT + os.sep, "")[:150])
        else:
            print("ok   %-10s %-46s 0 告警%s"
                  % (name, src, ("（按口径关掉 %d 条选项）" % len(off)) if off else ""))

    if bad:
        print("WARN-GATE FAIL: %d 个 TU 有问题（共 %d 条告警）" % (bad, total))
        return 1
    waive_txt = ""
    if waived:
        waive_txt = "（另 %d 档按口径关掉指定选项：%s）" % (
            len(waived),
            "；".join("%s: %s" % (n, " ".join(o)) for n, o in waived))
    print("WARN-GATE OK  (%d 个宿主可编 TU%s，%s 零告警；"
          "这不是静态分析，内核其余文件由各自工具链编)"
          % (len(tus), waive_txt, " ".join(WARN_FLAGS)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
