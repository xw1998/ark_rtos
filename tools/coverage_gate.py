#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""宿主用例的行覆盖率门禁：把"没测过的行"变成可数的数字。

为什么需要这一项
----------------
ci_gate 里那一排 *-host 检查只回答"用例过了没有"。用例过了但只走到模块的
三成代码，与走了八成代码，在这套门禁里长得一模一样。覆盖率把这件事变成一行
可比的数字，并且可以设一条"不许低于当前值"的下限——回归时掉下去就红。

这台机器上没有 cppcheck / gcov 的板端工具链也没关系：宿主用例本来就是用
MinGW gcc 编的，gcc 自带 --coverage + gcov，不需要额外装东西。

口径（写死，避免误读）
----------------------
* 只量 kernelsrc/src 里**被宿主用例链接的那一个 .c**，不量测试文件本身，也不量
  整仓。所以本门禁的数字**不代表内核整体覆盖率**——内核绝大多数的行（调度、
  SVC、驱动、shell）在宿主上根本没有被链接。
* 行覆盖率 = gcov 报的 Lines executed 那一行，分子分母都由 gcov 给，本文不重算。
* 门槛是"不低于基线"，不是"达到某个行业标准"。基线由 --update 从实测写入
  （见 tools/coverage_baseline.json），加代码导致覆盖率下降时会红，需要人工
  判断是"该补用例"还是"该改基线"，不许默默调低。
* 阻塞 / 上板路径在宿主上走不到，所以覆盖率天然有天花板。这是设计事实，不是
  缺陷——别把它读成"这模块测好了"。

用法
----
    python tools/coverage_gate.py                # 量一遍并和基线比
    python tools/coverage_gate.py --update       # 用实测值重写基线
    python tools/coverage_gate.py --gcc D:/mingw/MinGW/bin/gcc.exe

退出码 0 = 全过；1 = 有用例失败 / 编不出来 / 覆盖率低于基线。
"""

import argparse
import gzip
import json
import os
import shutil
import subprocess
import sys
from tempdir_util import TempDir  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BASELINE = os.path.join(HERE, "coverage_baseline.json")

# 宿主 gcc 的选取顺序：**显式配置的最先**。ARKRTOS_HOST_CC 是「这台机器的
# 宿主编译器」的唯一出处，而 PATH 上的 `gcc` 可能是另一种位宽。内核的宿主档
# 是按 ILP32 建模的：`unsigned long` 就是指针宽度、静态内存要能被断言成用户
# 窗口的一部分。两种位宽混用不会报错，只会静默换语义 —— 64 位宿主上
# arkrtos_exports.c 的 `(unsigned long)(void *)fn` 常量初始化直接变成
# "initializer element is not constant"；2026-12-09 全量档里 export-host /
# paging-host / mini-host / net-host / shelldiag-host / linux-abi-host 六项
# 就是这么红的，换成 32 位宿主后同一份代码全绿。没有设这个变量时仍退回
# PATH 里的 `gcc`，行为与以前一致。
GCC_FALLBACKS = [
    os.environ.get("ARKRTOS_HOST_CC", ""),
    "gcc",
    r"D:\mingw\MinGW\bin\gcc.exe",
    r"C:\mingw64\bin\gcc.exe",
]

COMMON_INC = [
    "-Ikernelsrc/include",
    "-Ikernelsrc/components/mdk_trace",
    "-Iboard/stm32f427",
    "-Iconfig",
]

# F427 工程那一套补充环境（lwIP / 软总线的头与档位宏）。原样借
# tools/arkrtos_f427_env.py，不在这里抄第二份：那份表改了，四道门禁一起跟上。
from arkrtos_f427_env import EXTRA_INCLUDES, SOFTBUS_TIER_DEFS

F427_INCS = [
    "-Ikernelsrc/shell",
    "-Ikernelsrc/shell/ark_shell",
    "-Ikernelsrc/fs",
    "-Ikernelsrc/fs/littlefs",
    "-Ikernelsrc/components/ark_vfs/include",
    "-Ikernelsrc/components/arkc/include",
    "-Ikernelsrc/components/arkmake/include",
    "-Ikernelsrc/sdk",
    "-Iconfig/stm32f427",
    "-Iexample/stm32f427/kernel/ARKRTOS_TEST/Core/Inc",
    "-Iexample/stm32f427/kernel/ARKRTOS_TEST/Drivers/STM32F4xx_HAL_Driver/Inc",
    "-Iexample/stm32f427/kernel/ARKRTOS_TEST/Drivers/CMSIS/Device/ST/STM32F4xx/Include",
    "-Iexample/stm32f427/kernel/ARKRTOS_TEST/Drivers/CMSIS/Core/Include",
] + ["-I" + p for p in EXTRA_INCLUDES]

F427_DEFS = [
    '-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
    "-DSTM32F427xx",
    "-DUSE_HAL_DRIVER",
] + ["-D" + d for d in SOFTBUS_TIER_DEFS]

# 签名链的 32 字节密钥（0x00..0x1F）。与 test_sign_host.c /
# test_payload_sign_host.c 里的 static 表一致，改一处要三处一起改。
SIGN_KEY_DEF = "-DARKRTOS_IMAGE_SIGN_KEY={" + ",".join(
    "0x%02X" % b for b in range(32)) + "}"

# Ed25519 档的公钥：种子 0x00..0x1F 对应的公钥，与
# test_sign_ed25519_host.c / tools/ed25519_image_gate.py 里的 PUBKEY 一致。
# 设备身份（SEC-G13）的内建密钥：32 字节 0x01..0x20。BUILTIN 档用它证明
# "编进固件的密钥必须报 BUILTIN，不能报成 OTP"。
# 72 字节：故意超过 DEVID_SECRET_MAX(64)，让 boot/prove 里"内建密钥比
# 缓冲区长就先夹到 64"那条分支在宿主机上真跑一遍（真实配置错误形态）。
DEVID_SECRET_DEF = "-DARKRTOS_DEVICE_SECRET={" + ",".join(
    "0x%02X" % b for b in range(1, 73)) + "}"

ED25519_PUBKEY_DEF = "-DARKRTOS_IMAGE_SIGN_PUBKEY={" + ",".join(
    "0x%02X" % b for b in bytes.fromhex(
        "03a107bff3ce10be1d70dd18e74bc09967e4d6309ba50d5f1ddc8664125531b8")) + "}"

# 关掉块层时它上层的三个消费者也必须一起关（features.h 有 #error 守着，
# 这不是本门禁的额外要求，而是仓库自己的依赖规则）。
BLK_OFF_DEFS = [
    "-DARKRTOS_USE_BLK=0",
    "-DARKRTOS_USE_FS=0",
    "-DARKRTOS_USE_VFS=0",
    "-DARKRTOS_USE_VFS_LFS=0",
    "-DARKRTOS_USE_MINIAPP=0",
    "-DARKRTOS_USE_PROCFS=0",
]

# (名字, 测试源, 被量的内核源, 额外宏, 成功标记[, 可选 dict])
# 宏与标记逐条对齐 tools/ci_gate.py 里对应的 *-host 检查，改那边要同步这里。
#
# 可选 dict 的两个键：
#   incs —— 这个用例额外要的头文件搜索路径（F427 工程那套）
#   argv —— 传给用例的实参（例如签名用例把镜像写到哪里）
#   markers —— 覆盖掉第 5 项，要求多条输出同时出现才算过
#   ldflags —— 链接期参数（如 -Wl,--wrap=名字），只影响链接
#
# 同一个 .c 出现在多个用例里（blk 的开档 / 关档）时，百分比按**行号并集**算：
# 两档编出来的是不同的代码（#else 那一半只在关档时存在），而覆盖率问的是
# "这行代码有没有被执行过"。所以每档交出自己的"执行行集 / 编入行集"，
# main() 按模块求并集再除。单档百分比会以 case 行打印出来，只作参考不参与判。
#
# 为什么 sign 用的是 test_payload_sign_host.c 而不是 test_sign_host.c：
# 后者把 MAC 打到 stdout 交给 tools/sign_host_gate.py 与打包器比对，自己
# 不做判定；前者自带手算 tag 对拍 + 篡改必拒 + 流式/一次性一致，宿主上
# 失败会自己返回非 0。覆盖面也更宽（多跑了流式入口）。
# 软总线宿主用例要链**真的组件**：被测的是内核接入层（arkrtos_softbus.c），
# 但它一调就是 ark_bus_* 整条链（core / frame / qos / rpc / stream /
# discovery / transport_loopback / port 胶水）。这些源要一起编进来参与链接，
# 但覆盖率只记接入层那一个 .c —— 组件是同步进来的第三方副本，量它的行数
# 说明不了本仓库的测试质量。
SOFTBUS_INCS = ["-I" + p for p in EXTRA_INCLUDES] + [
    "-Ikernelsrc/shell",
    "-Ikernelsrc/shell/ark_shell",
    "-Ikernelsrc/components/ark_softbus/src",
    "-Ikernelsrc/components/ark_softbus/port",
]

SOFTBUS_DEFS = ["-DARKRTOS_USE_SOFTBUS=1"] + ["-D" + x for x in SOFTBUS_TIER_DEFS]

SOFTBUS_LINK = (
    [os.path.join("kernelsrc/components/ark_softbus/src", n)
     for n in sorted(os.listdir(os.path.join(ROOT,
                                             "kernelsrc/components/ark_softbus/src")))
     if n.startswith("ark_bus_") and n.endswith(".c")]
    + ["kernelsrc/components/ark_softbus/src/transport/transport_loopback.c",
       "kernelsrc/components/ark_softbus/port/ark_bus_hal_arkrtos.c"]
)

# 板级配置由 -D + -include 显式带进来：coverage_gate 的 COMMON_INC 里那份
# 是 stm32f427 的搜索路径，而 Linux ABI 依赖 qemu_loongarch64 的开关组合
# （USE_PAGING / USE_LINUX_ABI / USE_ELF 同时打开）。
BOARD_QEMU_LA64_DEFS = [
    '-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
]

CASES = [
    ("utest", "tools/utest_host_selftest.c",
     ["kernelsrc/src/arkrtos_utest.c"], [], "HOST-SELFTEST OK"),
    ("sbuf", "kernelsrc/tests/test_sbuf_host.c",
     ["kernelsrc/src/arkrtos_sbuf.c"], ["-DARKRTOS_USE_SBUF=1"], "SBUF-HOST OK"),
    ("mempool", "kernelsrc/tests/test_mempool_host.c",
     ["kernelsrc/src/arkrtos_mempool.c"], ["-DARKRTOS_USE_MEMPOOL=1"],
     "MEMPOOL-HOST OK"),
    ("mq", "kernelsrc/tests/test_mq_host.c",
     ["kernelsrc/src/arkrtos_mq.c"],
     ["-DARKRTOS_USE_MQ=1", "-DARKRTOS_MQ_HOST_TEST"], "MQ-HOST OK"),
    ("sync", "kernelsrc/tests/test_sync_host.c",
     ["kernelsrc/src/arkrtos_sync.c"],
     ["-DARKRTOS_USE_MTX_RECURSIVE=1", "-DARKRTOS_SYNC_HOST_TEST"], "SYNC-HOST OK"),
    ("loader", "kernelsrc/tests/test_loader_host.c",
     ["kernelsrc/src/arkrtos_loader.c"],
     ["-fno-asynchronous-unwind-tables",
      "-DARKRTOS_USE_IMAGE_CRC_RECHECK=1"], "LOADER-HOST OK"),
    ("fifo", "kernelsrc/tests/test_fifo_host.c",
     ["kernelsrc/src/arkrtos_fifo.c"],
     ["-fno-asynchronous-unwind-tables"], "FIFO-HOST OK"),
    ("fault", "kernelsrc/tests/test_fault_host.c",
     ["kernelsrc/src/arkrtos_fault.c"],
     ["-fno-asynchronous-unwind-tables"], "FAULT-HOST OK"),
    # 2026-11-30：内核中断核心。它刻意只用假控制器测账本语义 —— 真实投递
    # 链路（IAR/EOIR/异常入口）在 qemu_a7_kernel_gate 的 IRQ 档里验，而
    # 屏蔽/嵌套在 GICv2 的 SGI 上根本造不出来（SGI 是 RAO/WI）。
    ("irq", "kernelsrc/tests/test_irq_host.c",
     ["kernelsrc/src/arkrtos_irq.c"], ["-DARKRTOS_USE_IRQ=1"], "IRQ-HOST OK"),
    # 2026-12-05：App 注册中断（SVC 0x24）。同一份 arkrtos_irq.c 再按
    # APP_IRQ=1 + 宿主桩编一次，验「ISR 只置位 / pump 投递 / busy 合并 /
    # 退出摘线」这套账本；真投递链路要真实 GIC + App 镜像，属 QEMU / 真板验证项。
    ("app-irq", "kernelsrc/tests/test_app_irq_host.c",
     ["kernelsrc/src/arkrtos_irq.c"],
     ["-DARKRTOS_USE_IRQ=1", "-DARKRTOS_USE_APP_IRQ=1",
      "-DARKRTOS_APP_IRQ_HOST_TEST"], "APP-IRQ-HOST OK"),
    ("eset", "kernelsrc/tests/test_eset_host.c",
     ["kernelsrc/src/arkrtos_eset.c"],
     ["-DARKRTOS_USE_ESET=1", "-DARKRTOS_ESET_HOST_TEST"], "ESET-HOST OK"),
    ("waitmulti", "kernelsrc/tests/test_waitmulti_host.c",
     ["kernelsrc/src/arkrtos_waitmulti.c"],
     ["-DARKRTOS_USE_WAITMULTI=1"], "WM-HOST OK"),
    # --- 2026-11-21：把已有宿主用例但没进覆盖率账的模块补上 -------------
    ("smp", "kernelsrc/tests/test_smp_host.c",
     ["kernelsrc/src/arkrtos_smp.c"],
     ["-DARKRTOS_USE_SMP=1", "-DARKRTOS_CPU_NUM=4"] + F427_DEFS,
     "SMP-HOST OK", {"incs": F427_INCS}),
    ("sign", "kernelsrc/tests/test_payload_sign_host.c",
     ["kernelsrc/src/arkrtos_sign.c"],
     ["-DARKRTOS_USE_IMAGE_SIGN=1", "-DARKRTOS_USE_EXEC_SIGN=1",
      "-Wno-variably-modified", SIGN_KEY_DEF],
     ["STREAM_MATCH 1", "WRONG_TAG_REFUSED 1"]),
    # 镜像侧入口（sign_image / stream_* / verify）由 test_sign_host.c 走：
    # 它把镜像写到 argv[1]，所以这里给一个相对文件名（工作目录就是临时目录）。
    # 与上面的 sign 用例按行号并集合并到同一个模块（arkrtos_sign）。
    ("sign-image", "kernelsrc/tests/test_sign_host.c",
     ["kernelsrc/src/arkrtos_sign.c"],
     ["-DARKRTOS_USE_IMAGE_SIGN=1", "-Wno-variably-modified", SIGN_KEY_DEF],
     ["MAC ", "IMAGE "], {"argv": ["image.bin"]}),
    # 非对称档（Ed25519）：验签原语与镜像验签两条后端与 HMAC 互斥，
    # 所以单独立两格，不与上面的 sign / sign-image 并成一行。
    ("ed25519", "kernelsrc/tests/test_ed25519_host.c",
     ["kernelsrc/src/arkrtos_ed25519.c"],
     ["-DARKRTOS_USE_ED25519=1"], "ED25519-HOST OK"),
    # 认领时复验（SEC-G09）：安装期验过的签名，在"落盘 + 落点!=标称基址"
    # 的形态上还能验出来。它同时覆盖 loader 的 sink 化反算路径（与
    # loader-crc-recheck 的那条是同一段代码，只是喂给签名而不是 CRC）。
    ("loader-accept-verify", "kernelsrc/tests/test_loader_accept_host.c",
     ["kernelsrc/src/arkrtos_loader.c", "kernelsrc/src/arkrtos_sign.c"],
     ["-fno-asynchronous-unwind-tables",
      "-DARKRTOS_USE_IMAGE_SIGN=1", "-DARKRTOS_USE_IMAGE_ACCEPT_VERIFY=1",
      SIGN_KEY_DEF], "ACCEPT-VERIFY-HOST OK"),
    ("sign-ed25519", "kernelsrc/tests/test_sign_ed25519_host.c",
     ["kernelsrc/src/arkrtos_sign.c", "kernelsrc/src/arkrtos_ed25519.c"],
     ["-DARKRTOS_USE_IMAGE_SIGN=1", "-DARKRTOS_USE_IMAGE_SIGN_ED25519=1",
      "-DARKRTOS_USE_ED25519=1", "-Wno-variably-modified",
      ED25519_PUBKEY_DEF],
     ["DIGEST ", "SIGN-ED25519-HOST OK"], {"argv": ["image.bin"]}),
    ("tickless", "kernelsrc/tests/test_tickless_host.c",
     ["kernelsrc/src/arkrtos_tickless.c"],
     ["-DARKRTOS_USE_TICKLESS=1", "-DARKRTOS_USE_TIMER=1"],
     "TICKLESS-HOST OK", {"incs": F427_INCS}),
    # --- 2026-11-21 新增：块设备注册表（此前没有任何宿主用例）---------
    ("blk", "kernelsrc/tests/test_blk_host.c",
     ["kernelsrc/src/arkrtos_blk.c"],
     ["-DARKRTOS_USE_BLK=1"], "BLK-HOST OK"),
    ("blk-off", "kernelsrc/tests/test_blk_host.c",
     ["kernelsrc/src/arkrtos_blk.c"],
     BLK_OFF_DEFS, "BLK-HOST OFF OK"),
    # --- 2026-11-21 新增：设备框架（此前没有任何宿主用例）---------------
    # HW_SAFE 开/关是两段代码（所有权台账 claim/release），按行号并集合并。
    ("dev", "kernelsrc/tests/test_dev_host.c",
     ["kernelsrc/src/arkrtos_dev.c"],
     ["-DARKRTOS_HW_SAFE=1"], "DEV-HOST OK"),
    ("dev-nosafe", "kernelsrc/tests/test_dev_host.c",
     ["kernelsrc/src/arkrtos_dev.c"],
     ["-DARKRTOS_HW_SAFE=0"], "DEV-HOST NOSAFE OK"),
    # --- 2026-11-21 新增：事件对象（WAITMULTI 开/关是两段代码）-------
    ("event", "kernelsrc/tests/test_event_host.c",
     ["kernelsrc/src/arkrtos_event.c"],
     ["-DARKRTOS_USE_WAITMULTI=0"], "EVENT-HOST OK"),
    ("event-multi", "kernelsrc/tests/test_event_host.c",
     ["kernelsrc/src/arkrtos_event.c"],
     ["-DARKRTOS_USE_WAITMULTI=1"], "EVENT-HOST MULTI OK"),
    # --- 2026-11-21 新增：软定时器（USE_TIMER 开/关 + TICKLESS 是第三段代码）--
    ("timer", "kernelsrc/tests/test_timer_host.c",
     ["kernelsrc/src/arkrtos_timer.c"],
     ["-DARKRTOS_USE_TIMER=1", "-DARKRTOS_TIMER_HOST_TEST"], "TIMER-HOST OK"),
    ("timer-tickless", "kernelsrc/tests/test_timer_host.c",
     ["kernelsrc/src/arkrtos_timer.c"],
     ["-DARKRTOS_USE_TIMER=1", "-DARKRTOS_USE_TICKLESS=1",
      "-DARKRTOS_TIMER_HOST_TEST"], "TIMER-HOST TL OK"),
    ("timer-off", "kernelsrc/tests/test_timer_host.c",
     ["kernelsrc/src/arkrtos_timer.c"],
     ["-DARKRTOS_USE_TIMER=0"], "TIMER-HOST OFF OK"),
    # --- 2026-11-21 新增：任务配置与任务表（STACK_USAGE 开/关 +
    # STACK_GUARD 是第二段代码，按行号并集合并）-----------------------
    # 槽位复用 / recover_pending 跳过 / 表满 / 三道参数闸门是同一个函数里的
    # 不同分支，成功路径必须走一遍才看得见 TCB 填得对不对。
    ("cfg", "kernelsrc/tests/test_cfg_host.c",
     ["kernelsrc/src/arkrtos_cfg.c"], [], "CFG-HOST OK"),
    ("cfg-guard", "kernelsrc/tests/test_cfg_host.c",
     ["kernelsrc/src/arkrtos_cfg.c"], ["-DARKRTOS_USE_STACK_GUARD=1"],
     "CFG-HOST GUARD OK"),
    ("cfg-nousage", "kernelsrc/tests/test_cfg_host.c",
     ["kernelsrc/src/arkrtos_cfg.c"], ["-DARKRTOS_USE_STACK_USAGE=0"],
     "CFG-HOST NOUSAGE OK"),
    # --- 2026-11-21 新增：内核符号导出表（MODLOAD 开/关是两段代码）-------
    # 关档时 exports.c 是空目标（零体积零符号），只有开档能走打印与查表。
    ("export", "kernelsrc/tests/test_export_host.c",
     ["kernelsrc/src/arkrtos_exports.c"],
     ["-DARKRTOS_USE_MODLOAD=1"], "EXPORT-HOST OK"),
    ("export-off", "kernelsrc/tests/test_export_host.c",
     ["kernelsrc/src/arkrtos_exports.c"],
     ["-DARKRTOS_USE_MODLOAD=0"], "EXPORT-HOST OFF OK"),
    ("init", "kernelsrc/tests/test_init_host.c",
     ["kernelsrc/src/arkrtos_init.c"], [], "INIT-HOST OK"),
    ("init-on", "kernelsrc/tests/test_init_host.c",
     ["kernelsrc/src/arkrtos_init.c"],
     ["-DARKRTOS_USE_SBUF=1", "-DARKRTOS_USE_ESET=1",
      "-DARKRTOS_USE_SMP=1"], "INIT-HOST ON OK"),
    # --- 2026-11-21 新增：分级日志 / 控制台锁 / dmesg 环 ----------------
    # USE_LOG 与 USE_LOG_RING 是两层 #if：#else 是「恒拒绝」桩、环的 #else 是
    # 四个答 0 的函数，所以三档缺一档就有代码进不了行号并集。
    # 默认档把环压到 64 字节，否则回卷要写满 4096 字节日志才看得见。
    ("log", "kernelsrc/tests/test_log_host.c",
     ["kernelsrc/src/arkrtos_log.c"],
     ["-DARKRTOS_LOG_RING_SIZE=64"], "LOG-HOST OK"),
    ("log-noring", "kernelsrc/tests/test_log_host.c",
     ["kernelsrc/src/arkrtos_log.c"],
     ["-DARKRTOS_USE_LOG_RING=0"], "LOG-HOST NORING OK"),
    ("log-off", "kernelsrc/tests/test_log_host.c",
     ["kernelsrc/src/arkrtos_log.c"],
     ["-DARKRTOS_USE_LOG=0"], "LOG-HOST OFF OK"),
    ("ptable", "kernelsrc/tests/test_ptable_host.c",
     ["kernelsrc/src/arkrtos_ptable.c"], [], "PTABLE-HOST OK"),
    # --- 2026-11-22 新增：设备端布局解析（配置区记录 + 固定槽表 + 发布）---
    ("layout", "kernelsrc/tests/test_layout_host.c",
     ["kernelsrc/src/arkrtos_layout.c"], [], "LAYOUT-HOST OK"),
    # --- 2026-11-22 新增：跨复位崩溃日志（USE_CRASH_LOG 开/关是两段代码，
    # 关档连 journal 全局量都不存在）。宿主编译时把日志宏编掉
    # （-DARKRTOS_LOG_LEVEL=0），该模块只依赖 ptable / tick / 临界区三个符号。
    ("crash", "kernelsrc/tests/test_crash_host.c",
     ["kernelsrc/src/arkrtos_crash.c"],
     ["-DARKRTOS_LOG_LEVEL=0"], "CRASH-HOST OK  "),
    ("crash-off", "kernelsrc/tests/test_crash_host.c",
     ["kernelsrc/src/arkrtos_crash.c"],
     ["-DARKRTOS_LOG_LEVEL=0", "-DARKRTOS_USE_CRASH_LOG=0"],
     "CRASH-HOST OFF OK"),
    # --- 2026-11-22 新增：硬件安全态 / 遗言（HW_SAFE 开/关是两段代码）---
    ("hwsafe", "kernelsrc/tests/test_hwsafe_host.c",
     ["kernelsrc/src/arkrtos_hwsafe.c"],
     ["-DARKRTOS_HW_SAFE=1"], "HWSAFE-HOST OK"),
    ("hwsafe-off", "kernelsrc/tests/test_hwsafe_host.c",
     ["kernelsrc/src/arkrtos_hwsafe.c"],
     ["-DARKRTOS_HW_SAFE=0"], "HWSAFE-HOST OFF OK"),
    # --- 2026-11-22 新增：内核自检（USE_AUDIT 开/关是两段代码）---
    # ON 档链接真实的 ptable.c：audit 读的就是那张表，不替它做桩。
    # ptable 的分母在这一档只走到一个入口，
    # 但并集只加不减，ptable 自己那条 case 的覆盖不会被拉低。
    ("audit", "kernelsrc/tests/test_audit_host.c",
     ["kernelsrc/src/arkrtos_audit.c", "kernelsrc/src/arkrtos_ptable.c"],
     ["-DARKRTOS_USE_AUDIT=1"], "AUDIT-HOST OK"),
    ("audit-off", "kernelsrc/tests/test_audit_host.c",
     ["kernelsrc/src/arkrtos_audit.c"],
     ["-DARKRTOS_USE_AUDIT=0"], "AUDIT-HOST OFF OK"),
    # --- 2026-11-22 新增：MPU 窗口构建（USE_MPU 开/关是两段代码）---
    # 关档是空目标，覆盖率只由开档供给。
    ("mpu", "kernelsrc/tests/test_mpu_host.c",
     ["kernelsrc/src/arkrtos_mpu.c"],
     ["-DARKRTOS_USE_MPU=1"], "MPU-HOST OK"),
    ("mpu-off", "kernelsrc/tests/test_mpu_host.c",
     ["kernelsrc/src/arkrtos_mpu.c"],
     ["-DARKRTOS_USE_MPU=0"], "MPU-HOST OFF OK"),
    # --- 2026-11-22 新增：看门狗门控与心跳契约 ---
    # 装狗/不装狗是同一个宏的两个取值（同一份源码编出两段决策），关档又是另一段
    # #else；三条并集才把两个分支都盖住。
    ("guard", "kernelsrc/tests/test_guard_host.c",
     ["kernelsrc/src/arkrtos_guard.c"],
     ["-DARKRTOS_WDG_ENABLE=1"], "GUARD-HOST OK"),
    ("guard-nowdg", "kernelsrc/tests/test_guard_host.c",
     ["kernelsrc/src/arkrtos_guard.c"],
     ["-DARKRTOS_WDG_ENABLE=0"], "GUARD-HOST NOWDG OK"),
    ("guard-off", "kernelsrc/tests/test_guard_host.c",
     ["kernelsrc/src/arkrtos_guard.c"],
     ["-DARKRTOS_USE_KERNEL_GUARD=0"], "GUARD-HOST OFF OK"),
    # --- 2026-11-28 新增：热切换失败自动回滚（开档一段、关档空目标）---
    # 开档依赖 TASK_SWAP（旧槽留作回滚原材料）；关档整模块编掉、零符号，
    # 只证明关档能编过且不留接口。
    ("swaprb", "kernelsrc/tests/test_swap_rollback_host.c",
     ["kernelsrc/src/arkrtos_swap_rollback.c"],
     ["-DARKRTOS_USE_TASK_SWAP=1", "-DARKRTOS_USE_SWAP_ROLLBACK=1"],
     "SWAPRB-HOST OK"),
    ("swaprb-off", "kernelsrc/tests/test_swap_rollback_host.c",
     ["kernelsrc/src/arkrtos_swap_rollback.c"],
     ["-DARKRTOS_USE_SWAP_ROLLBACK=0"], "SWAPRB-HOST OFF OK"),
    # 下限兜底（T_TPM 归零时窗口夹到 2 拍）需要一份极慢节拍的编译档。
    ("swaprb-clamp", "kernelsrc/tests/test_swap_rollback_host.c",
     ["kernelsrc/src/arkrtos_swap_rollback.c"],
     ["-DARKRTOS_USE_TASK_SWAP=1", "-DARKRTOS_USE_SWAP_ROLLBACK=1",
      "-DARKRTOS_TICK_PERIOD_US=2000"], "SWAPRB-CLAMP OK"),
    # --- 2026-11-28 新增：Cortex-M 热切换帧形状判据 ---
    # 被测物是 port/arm/arkrtos_arm_swap_frame.h 里的静态纯函数：它没有对应的
    # .c，所以本档只跑用例（mods 为空），不按模块比覆盖率；头文件自身的行
    # 覆盖率由 gcov 单独量（21/21），读数登记在 docs/单元测试框架.md。
    # FPCA 说扩展帧但放不下 / [7] 与 [25] 都像 xPSR 这两种危险形态必须由
    # FPCA 定形状，用例里逐条钉住。
    ("armframe", "kernelsrc/tests/test_arm_swap_frame_host.c",
     [], [], "ARMFRAME-HOST OK"),
    # --- 2026-11-22 新增：实时性度量（RTSTAT 开/关是两段代码）---
    # 关档是空目标（零符号），覆盖率只由开档供给；开档带着宿主预算钩子
    # ARKRTOS_RT_HOST_TEST，没有它辅助任务体那个 for(;;) 会把门禁挂死。
    ("rt", "kernelsrc/tests/test_rt_host.c",
     ["kernelsrc/src/arkrtos_rt.c"],
     ["-DARKRTOS_USE_RTSTAT=1", "-DARKRTOS_RT_HOST_TEST=1"], "RT-HOST OK"),
    ("rt-off", "kernelsrc/tests/test_rt_host.c",
     ["kernelsrc/src/arkrtos_rt.c"],
     ["-DARKRTOS_USE_RTSTAT=0"], "RT-HOST OFF OK"),
    # --- 2026-11-22 新增：安全基线自检（12 项判据）。四档并集才够：
    # sec.c 每一项几乎都有 #if/#else 两种写法（开关在/不在），单档最多 99%。
    # -ffunction-sections 是宿主的必需项：MinGW 在 -O0 下会把带（弱）符号的
    # 函数放进调用者的 COMDAT 组，模块自带的 weak arkrtos_port_flash_protection
    # 会被捆进 main 的组里，调用点解析到错误的入口（实测直接段错误）。
    ("sec", "kernelsrc/tests/test_sec_host.c",
     ["kernelsrc/src/arkrtos_sec.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_SECCHECK=1",
      "-DARKRTOS_USE_IMAGE_CRC_RECHECK=1", "-DARKRTOS_USE_IMAGE_SIGN=1",
      "-DARKRTOS_HW_SAFE=1", "-DARKRTOS_WDG_ENABLE=1",
      "-DARKRTOS_USE_RTSTAT=1", SIGN_KEY_DEF], "SEC-HOST OK  "),
    # 全关档：也把弱端口让出来（SEC_HOST_NO_PORT），由模块自带的弱符号兜底，
    # 走的是 rc != 0 的那条 SKIP。
    ("sec-min", "kernelsrc/tests/test_sec_host.c",
     ["kernelsrc/src/arkrtos_sec.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_SECCHECK=1",
      "-DARKRTOS_USE_MPU=0", "-DARKRTOS_USE_PRIV=0",
      "-DARKRTOS_USE_STACK_CHECK=0", "-DARKRTOS_USE_FAULT_RECOVER=0",
      "-DARKRTOS_USE_CRASH_LOG=0", "-DARKRTOS_USE_AUDIT=0",
      "-DARKRTOS_USE_IMAGE_SIGN=0", "-DARKRTOS_USE_IMAGE_CRC_RECHECK=0",
      "-DARKRTOS_HW_SAFE=0", "-DARKRTOS_USE_KERNEL_GUARD=0",
      "-DARKRTOS_WDG_ENABLE=0", "-DARKRTOS_USE_RTSTAT=0",
      "-DSEC_HOST_NO_PORT", "-DSEC_HOST_EXPECT_MIN"],
     "SEC-HOST MIN OK  "),
    # 页表后端：LA64 没有 ARM MPU，隔离由分页 + PLV 提供（iso=2）。
    # 看门狗这一档不咬（WDG_ENABLE=0），所以 guard.watchdog 报 FINDING。
    ("sec-page", "kernelsrc/tests/test_sec_host.c",
     ["kernelsrc/src/arkrtos_sec.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_SECCHECK=1",
      "-DARKRTOS_ARCH_CORE=0x0302", "-DARKRTOS_USE_MPU=0",
      "-DARKRTOS_USE_PRIV=1", "-DARKRTOS_USE_PAGING=1",
      "-DARKRTOS_USE_KERNEL_GUARD=1", "-DARKRTOS_WDG_ENABLE=0",
      "-DSEC_HOST_EXPECT_PAGE"], "SEC-HOST PAGE OK  "),
    # 开关关档：空目标（零体积零符号），覆盖率只由开档供给。
    ("sec-disabled", "kernelsrc/tests/test_sec_host.c",
     ["kernelsrc/src/arkrtos_sec.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_SECCHECK=0"],
     "SEC-HOST DISABLED OK"),
    # --- 2026-11-25 新增：信任根（SEC-G12）---
    # 公钥来自板级 OTP、摘要钉在一次性槽里：模块只有"钉/比对/锁存"三段判定，
    # 板级钩子在用例里是内存数组。
    ("trust", "kernelsrc/tests/test_trust_host.c",
     ["kernelsrc/src/arkrtos_trust.c"],
     ["-DARKRTOS_USE_TRUST_ROOT=1", "-DARKRTOS_USE_IMAGE_SIGN=1",
      "-DARKRTOS_USE_IMAGE_SIGN_ED25519=1", "-DARKRTOS_USE_ED25519=1",
      ED25519_PUBKEY_DEF], "TRUST-HOST OK"),
    # 关档是空目标（零符号）：默认镜像里不该出现这个模块的任何字节。
    ("trust-off", "kernelsrc/tests/test_trust_host.c",
     ["kernelsrc/src/arkrtos_trust.c"],
     ["-DARKRTOS_USE_TRUST_ROOT=0"], "TRUST-HOST OFF OK"),
    # 与 sec 同源再编一档：sec_check_trust 的每一档（PASS/FINDING/FAIL/SKIP）
    # 都要有配置去走它，否则覆盖率只到 sec 的 #else。
    ("sec-trust", "kernelsrc/tests/test_sec_host.c",
     ["kernelsrc/src/arkrtos_sec.c", "kernelsrc/src/arkrtos_trust.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_SECCHECK=1",
      "-DARKRTOS_USE_IMAGE_CRC_RECHECK=1", "-DARKRTOS_USE_IMAGE_SIGN=1",
      "-DARKRTOS_HW_SAFE=1", "-DARKRTOS_WDG_ENABLE=1",
      "-DARKRTOS_USE_RTSTAT=1", "-DARKRTOS_USE_TRUST_ROOT=1",
      "-DARKRTOS_USE_IMAGE_SIGN_ED25519=1", "-DARKRTOS_USE_ED25519=1",
      SIGN_KEY_DEF, ED25519_PUBKEY_DEF], "SEC-HOST OK  "),
    # --- 2026-11-27 新增：设备身份（SEC-G13）---
    # 公开 ID 只命名不证明；证明是挑战-应答 HMAC。四件事要钉住：无密钥时失败
    # 关闭（ERR_NOKEY，绝不吐全 0 MAC）、ID 就是 SHA256(tag||uid) 的前缀、
    # 同一挑战确定性 / 不同挑战不重放、编进固件的密钥只能报 BUILTIN。
    ("devid", "kernelsrc/tests/test_devid_host.c",
     ["kernelsrc/src/arkrtos_devid.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_DEVICE_ID=1"], "DEVID-HOST OK"),
    # 关档是空目标（零符号，零字节）：默认镜像里不该有这个模块的任何痕迹。
    ("devid-off", "kernelsrc/tests/test_devid_host.c",
     ["kernelsrc/src/arkrtos_devid.c"],
     ["-DARKRTOS_USE_DEVICE_ID=0"], "DEVID-HOST OFF OK"),
    # --- 2026-11-28 新增：GDB 远程串行协议代理（只读勘验型，默认关）---
    # 会话状态机是逐字节的，帧校验错回 '-'、不支持回空包（绝不编 OK）。
    # 两条边界要钉住：编码走独立 s_enc（源可能正是 s_out）、QStartNoAckMode
    # 先回 OK 再关 ack。
    ("gdbstub", "kernelsrc/tests/test_gdbstub_host.c",
     ["kernelsrc/src/arkrtos_gdbstub.c"],
     ["-DARKRTOS_USE_GDBSTUB=1"], "GDBSTUB-HOST OK"),
    # 关档是空目标（零符号）：默认镜像里不该有这个模块的任何字节。
    ("gdbstub-off", "kernelsrc/tests/test_gdbstub_host.c",
     ["kernelsrc/src/arkrtos_gdbstub.c"],
     ["-DARKRTOS_USE_GDBSTUB=0"], "GDBSTUB-HOST OFF OK"),
    # 内建密钥档：板级没有槽，密钥来自编译期 ARKRTOS_DEVICE_SECRET。
    # 这一档证明来源被判成 BUILTIN 而不是 OTP，并且板级密钥一出现就盖过它。
    ("devid-builtin", "kernelsrc/tests/test_devid_host.c",
     ["kernelsrc/src/arkrtos_devid.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_DEVICE_ID=1", DEVID_SECRET_DEF],
     "DEVID-HOST BUILTIN OK"),

    # 板级钩子缺失的两档：只补一只钩子，另一只走模块自己的 weak 兜底。
    # 没有 UID -> boot ERR_STATE；有 UID 没密钥 -> ready=0、prove NOKEY。
    ("devid-nouid", "kernelsrc/tests/test_devid_weak_host.c",
     ["kernelsrc/src/arkrtos_devid.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_DEVICE_ID=1"], "DEVID-WEAK OK"),
    ("devid-nosecret", "kernelsrc/tests/test_devid_weak_host.c",
     ["kernelsrc/src/arkrtos_devid.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_DEVICE_ID=1",
      "-DDEVID_TEST_HAVE_UID=1"], "DEVID-WEAK OK"),
    # 与 sec 同源再编两档：sec_check_devid 的四档（PASS/FINDING/SKIP x2）
    # 都要有配置去走它，否则覆盖率只到 sec 的 #else。
    ("sec-devid", "kernelsrc/tests/test_sec_host.c",
     ["kernelsrc/src/arkrtos_sec.c", "kernelsrc/src/arkrtos_devid.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_SECCHECK=1",
      "-DARKRTOS_USE_IMAGE_CRC_RECHECK=1", "-DARKRTOS_USE_IMAGE_SIGN=1",
      "-DARKRTOS_HW_SAFE=1", "-DARKRTOS_WDG_ENABLE=1",
      "-DARKRTOS_USE_RTSTAT=1", "-DARKRTOS_USE_DEVICE_ID=1",
      SIGN_KEY_DEF], "SEC-HOST OK  "),
    ("sec-devid-builtin", "kernelsrc/tests/test_sec_host.c",
     ["kernelsrc/src/arkrtos_sec.c", "kernelsrc/src/arkrtos_devid.c"],
     ["-ffunction-sections", "-DARKRTOS_USE_SECCHECK=1",
      "-DARKRTOS_USE_IMAGE_CRC_RECHECK=1", "-DARKRTOS_USE_IMAGE_SIGN=1",
      "-DARKRTOS_HW_SAFE=1", "-DARKRTOS_WDG_ENABLE=1",
      "-DARKRTOS_USE_RTSTAT=1", "-DARKRTOS_USE_DEVICE_ID=1",
      SIGN_KEY_DEF, DEVID_SECRET_DEF], "SEC-HOST OK  "),
    # --- 2026-11-22 新增：板上直跑（裸文件直接进固定窗口）---
    # 窗口地址来自板级分区头，只有 h743 有；宿主按 h743 的数值从命令行
    # 注入，用例自己再核一遍「注入的形状与 SLOT_RAM 映射区间一致」。
    # 关档是空目标（零符号），覆盖率只由开档供给。
    # 自旋锁走 fallback 档（SPINLOCK=0）只需临界区 + 屏障 + 核号三个桩。
    ("apprun", "kernelsrc/tests/test_apprun_host.c",
     ["kernelsrc/src/arkrtos_apprun.c"],
     ["-DARKRTOS_USE_APPRUN=1", "-DARKRTOS_USE_VFS=1",
      "-DARKRTOS_USE_SPINLOCK=0", "-DARKRTOS_LOG_LEVEL=0",
      "-DARKRTOS_APPRUN_BASE=0x20010000", "-DARKRTOS_APPRUN_CODE_SIZE=8192",
      "-DARKRTOS_APPRUN_RAM_BASE=0x20012000", "-DARKRTOS_APPRUN_RAM_SIZE=8192",
      "-DARKRTOS_APPRUN_STACK_SIZE=4096", "-DARKRTOS_APPRUN_PRIORITY=11",
      "-DARKRTOS_APPRUN_PERIOD_MS=0", "-DARKRTOS_APPRUN_MAX_IMAGE=8192",
      "-DARKRTOS_APPRUN_PROLOGUE=0xB5E0"], "APPRUN-HOST OK"),
    # --- 2026-11-22 新增：产物落 Flash 并引导执行 ---
    # 区基址/元数据/上限全部来自 h743 的分区头，宿主按同一组数值注入；
    # 用例自己核一遍「区顶 = Flash 末尾、元数据占最后一个 flash word」。
    # 关档是空目标（零符号），覆盖率只由开档供给。日志不编译掉（改成把
    # 级别压到最低），否则 ARKRTOS_LOGI 的三个参数会在 -Wextra 下报未使用。
    ("flashapp", "kernelsrc/tests/test_flashapp_host.c",
     ["kernelsrc/src/arkrtos_flashapp.c"],
     ["-DARKRTOS_USE_FLASHAPP=1", "-DARKRTOS_USE_APPRUN=1",
      "-DARKRTOS_USE_VFS=1", "-DARKRTOS_USE_SPINLOCK=0",
      "-DARKRTOS_APPRUN_BASE=0x20010000", "-DARKRTOS_APPRUN_CODE_SIZE=8192",
      "-DARKRTOS_APPRUN_RAM_BASE=0x20012000", "-DARKRTOS_APPRUN_RAM_SIZE=8192",
      "-DARKRTOS_APPRUN_STACK_SIZE=4096", "-DARKRTOS_APPRUN_PRIORITY=11",
      "-DARKRTOS_APPRUN_PERIOD_MS=0", "-DARKRTOS_APPRUN_MAX_IMAGE=8192",
      "-DARKRTOS_APPRUN_PROLOGUE=0xB5E0",
      "-DARKRTOS_FLASHAPP_BASE=0x081E0000", "-DARKRTOS_FLASHAPP_SIZE=131072",
      "-DARKRTOS_FLASHAPP_END=0x08200000", "-DARKRTOS_FLASHAPP_META_SIZE=32",
      "-DARKRTOS_FLASHAPP_META_BASE=0x081FFFE0",
      "-DARKRTOS_FLASHAPP_MAX_IMAGE=131008",
      "-DARKRTOS_FLASHAPP_MAGIC=0x50414C46", "-DARKRTOS_FLASHAPP_VERSION=1",
      "-DARKRTOS_FLASHAPP_RAM_BASE=0x20012000", "-DARKRTOS_FLASHAPP_RAM_SIZE=8192",
      "-DARKRTOS_FLASHAPP_STACK_SIZE=4096", "-DARKRTOS_FLASHAPP_PROLOGUE=0xB5E0",
      "-DARKRTOS_FLASHAPP_PRIORITY=11"], "FLASHAPP-HOST OK"),
    # --- 2026-11-22 新增：内核事件追踪门面（SWD/BUFF/无后端/关档四档）---
    # 三个后端分支与关档空实现各占一段 #if，单档最多 100% 覆盖其中一支；
    # ark_shell.h 在 kernelsrc/shell 下，只有这个 TU 需要那条 include。
    ("trace-swd", "kernelsrc/tests/test_trace_host.c",
     ["kernelsrc/src/arkrtos_trace.c"],
     ["-DTRACE_HOST_SWD=1", "-DMDK_TRACE_BACKEND_SWD=1"], "TRACE-HOST OK  ",
     {"incs": ["-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell"]}),
    ("trace-buff", "kernelsrc/tests/test_trace_host.c",
     ["kernelsrc/src/arkrtos_trace.c"],
     ["-DTRACE_HOST_BUFF=1", "-DMDK_TRACE_BACKEND_BUFF=1"], "TRACE-HOST OK  ",
     {"incs": ["-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell"]}),
    ("trace-none", "kernelsrc/tests/test_trace_host.c",
     ["kernelsrc/src/arkrtos_trace.c"],
     ["-DMDK_TRACE_BACKEND_NONE=1"], "TRACE-HOST OK  ",
     {"incs": ["-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell"]}),
    ("trace-off", "kernelsrc/tests/test_trace_host.c",
     ["kernelsrc/src/arkrtos_trace.c"],
     ["-DTRACE_HOST_OFF=1", "-DARKRTOS_USE_MDK_TRACE=0"], "TRACE-HOST OFF OK",
     {"incs": ["-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell"]}),
    # apppack 用例必须真的链接 loader.c（产出的镜像要过装载器的 check_header），
    # 但 loader 有自己的 case，所以这里用 link 只链接、不重复统计它的覆盖率。
    ("apppack", "kernelsrc/tests/test_apppack_host.c",
     ["kernelsrc/src/arkrtos_apppack.c"],
     ["-DARKRTOS_USE_APPPACK=1", "-fno-asynchronous-unwind-tables"],
     "APPPACK-HOST OK",
     {"link": ["kernelsrc/src/arkrtos_loader.c"]}),
    # 安装器的常驻任务循环体是 while(1)，门禁把它的一轮暴露出来才能有界地驱动。
    ("insthost", "kernelsrc/tests/test_installer_host.c",
     ["kernelsrc/src/arkrtos_installer.c"],
     ["-DARKRTOS_INSTALLER_HOST_TEST=1", "-fno-asynchronous-unwind-tables"],
     "INSTALLER-HOST OK"),
    # --- 2026-11-22 新增：页表隔离后端（USE_PAGING 开/关是两段代码）---
    # 只有开档有代码，关档是空目标。板级配置取 qemu_loongarch64 那份：
    # 页表后端在 ARMv7-M 上被 arkrtos_config.h 直接 #error 拦掉，而这一层
    # 的语义（审计面 / 空间切换 / 动态映射 / 受控拷贝）与具体 port 无关，
    # 20 个 port 函数在用例里全部是桩。签名档位要一把 32 字节密钥才能过
    # features.h 的 #error，这里按值注入，不依赖宿主机上任何临时头文件。
    ("paging", "kernelsrc/tests/test_paging_host.c",
     ["kernelsrc/src/arkrtos_paging.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      "-include", "arkrtos_board_config.h", SIGN_KEY_DEF,
      "-fno-asynchronous-unwind-tables"], "PAGING-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/port/loongarch/la64"]}),
    # --- 2026-11-23 新增：同一份 paging 后端的 SMP 档（R3）---
    # 绑定新空间时多一道「请 port 在新窗口下重造初始帧」。单核档这段整段
    # 编掉（见 paging.c 的守卫），所以必须单独起一档，否则 -2 那条失败语义
    # 与绑定表回滚一行都进不了行号并集。
    ("pagingsmp", "kernelsrc/tests/test_paging_host.c",
     ["kernelsrc/src/arkrtos_paging.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      "-include", "arkrtos_board_config.h", SIGN_KEY_DEF,
      "-DARKRTOS_USE_SMP=1", "-DARKRTOS_CPU_NUM=2",
      "-fno-asynchronous-unwind-tables"], "PAGING-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/port/loongarch/la64"]}),
    # --- 2026-11-22 新增：控制台登录（密码闸门）---
    # 盐与摘要是夹具，不来自任何构建生成物：盐 0x00..0x0F，口令 "s3cret!"，
    # 摘要是 sha256(salt || "s3cret!") 离线算出来的。这样用例断言的是
    # "输入正确口令真的解锁"，而不是把被测代码自己算出的值再比一遍。
    ("shellauth", "kernelsrc/tests/test_shell_auth_host.c",
     ["kernelsrc/src/arkrtos_shell_auth.c"],
     ["-DARKRTOS_USE_SHELL_AUTH=1", "-DSHELL_ENABLE=1",
      "-DARKRTOS_SHELL_AUTH_SALT={0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F}",
      "-DARKRTOS_SHELL_AUTH_DIGEST={0xBD,0xCD,0xB6,0x66,0x5B,0xC6,0x92,0xE8,0xEB,0xCC,0x98,0x4E,0xAF,0xDA,0xFE,0xD0,0xE7,0x81,0x34,0xB8,0x28,0x58,0x6F,0xC7,0x3B,0xA0,0x46,0x52,0x34,0xF2,0xF5,0xF1}",
      "-fno-asynchronous-unwind-tables"], "SHELL-AUTH-HOST OK",
     {"incs": ["-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell"]}),
    # --- 2026-11-22 新增：/chosen/stdout-path 的消费（判断与拒绝原因）---
    # 依赖面只有 5 个 FDT 查询，全部在用例里打桩；不引入真实 DTB。
    # 关档（默认 0）本文件不产生符号，这里固定开档测。
    ("fdtconsole", "kernelsrc/tests/test_fdt_console_host.c",
     ["kernelsrc/src/arkrtos_fdt_console.c"],
     ["-DARKRTOS_USE_FDT_CONSOLE=1", "-DARKRTOS_USE_FDT=1",
      "-fno-asynchronous-unwind-tables"], "FDT-CONSOLE-HOST OK"),
    # --- 2026-11-22 新增：定时器 / 时基的设备树核对（驱动配置源）---
    # 七个 FDT 查询全部打桩，节点表由用例按需搭；不引入真实 DTB。
    ("fdtres", "kernelsrc/tests/test_fdt_res_host.c",
     ["kernelsrc/src/arkrtos_fdt_res.c"],
     ["-DARKRTOS_USE_FDT_RES=1", "-DARKRTOS_USE_FDT=1",
      "-fno-asynchronous-unwind-tables"], "FDT-RES-HOST OK"),
    # --- 2026-11-22 新增：扁平设备树解析器本体（1477 行，用例在宿主侧手工
    # 拼出整块 DTB：头 + 结构块 + 字符串块，再逐字段改坏） ---
    ("fdt", "kernelsrc/tests/test_fdt_host.c",
     ["kernelsrc/src/arkrtos_fdt.c"],
     ["-DARKRTOS_USE_FDT=1", "-fno-asynchronous-unwind-tables"],
     "FDT-HOST OK"),
    # --- 2026-11-22 新增：dtb overlay 重拼（2495 行，两遍扫描 + 六个拒绝码） ---
    ("fdtovl", "kernelsrc/tests/test_fdt_overlay_host.c",
     ["kernelsrc/src/arkrtos_fdt_overlay.c", "kernelsrc/src/arkrtos_fdt.c"],
     ["-DARKRTOS_USE_FDT=1", "-DARKRTOS_USE_FDT_OVERLAY=1",
      "-fno-asynchronous-unwind-tables"], "FDT-OVERLAY-HOST OK"),
    # --- 2026-11-22 新增：littlefs -> ark_vfs 桥（516 行，15 个门面桩，
    # 单写流 / BUSY / NOSYS 三条承诺） ---
    ("vfslfs", "kernelsrc/tests/test_vfs_lfs_host.c",
     ["kernelsrc/src/arkrtos_vfs_lfs.c"],
     ["-DARKRTOS_USE_VFS=1", "-DARKRTOS_USE_VFS_LFS=1",
      "-DARKRTOS_USE_FS=1", "-fno-asynchronous-unwind-tables"],
     "VFS-LFS-HOST OK",
     {"incs": ["-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_vfs/src"]}),
    # arkrtos_vfs 门面：链真 ark_vfs core + 真 ramfs，只桩板级端口层
    # （块设备窗口 / arkrtos_fs / littlefs 桥 / 日志 / 任务状态）。两档：
    # 默认档跑完整的持久卷路径，vfsnolfs 档（LFS=0）走 mount_volume 的
    # NOSYS 分支——同一个 .c 两档按行号并集计覆盖率。
    # DARK_VFS_MAX_FDS=12：ark_vfs 的 fd 表要比 App 句柄表（8）宽，才走得到
    # 「句柄槽用满、把刚开的 fd 还回去」那两条；8/8 它们是结构性不可达。
    ("vfs", "kernelsrc/tests/test_vfs_host.c",
     ["kernelsrc/src/arkrtos_vfs.c"],
     ["-DARKRTOS_MINI_READ_VFS=1", "-DARK_VFS_MAX_FDS=12",
      "-fno-asynchronous-unwind-tables"],
     "VFS-HOST OK",
     {"incs": ["-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_vfs/src",
               "-Ikernelsrc/components/ark_vfs/port"],
      "link": ["kernelsrc/components/ark_vfs/src/ark_vfs_core.c",
               "kernelsrc/components/ark_vfs/src/ark_vfs_ramfs.c"]}),
    ("vfsnolfs", "kernelsrc/tests/test_vfs_host.c",
     ["kernelsrc/src/arkrtos_vfs.c"],
     ["-DARKRTOS_MINI_READ_VFS=1", "-DARKRTOS_USE_VFS_LFS=0",
      "-DARK_VFS_MAX_FDS=12", "-fno-asynchronous-unwind-tables"],
     "VFS-HOST OK",
     {"incs": ["-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_vfs/src",
               "-Ikernelsrc/components/ark_vfs/port"],
      "link": ["kernelsrc/components/ark_vfs/src/ark_vfs_core.c",
               "kernelsrc/components/ark_vfs/src/ark_vfs_ramfs.c"]}),
    # --- 2026-11-22 新增：littlefs 门面（真 littlefs + RAM NOR） ---
    # 两档：开档跑整条持久化路径，关档（USE_FS=0）走空实现分支。
    # link 里是链库里那份 littlefs 本体：真源码、同一组 LFS_NO_* 开关，不计入覆盖率。
    ("fs", "kernelsrc/tests/test_fs_host.c",
     ["kernelsrc/src/arkrtos_fs.c"],
     ["-DARKRTOS_USE_FS=1", "-DLFS_NO_MALLOC", "-DLFS_NO_ASSERT",
      "-DLFS_NO_DEBUG", "-DLFS_NO_WARN", "-DLFS_NO_ERROR",
      "-DARKRTOS_FS_NO_LOCK=1",
      "-fno-asynchronous-unwind-tables"],
     "FS-HOST OK",
     {"incs": ["-Ikernelsrc/fs",
               "-isystem", "kernelsrc/fs/littlefs"],
      "link": ["kernelsrc/fs/littlefs/lfs.c",
               "kernelsrc/fs/littlefs/lfs_util.c"]}),
    ("fsnofs", "kernelsrc/tests/test_fs_host.c",
     ["kernelsrc/src/arkrtos_fs.c"],
     ["-DARKRTOS_USE_FS=0", "-DARKRTOS_USE_MINIAPP=0",
      "-DARKRTOS_USE_VFS_LFS=0", "-DLFS_NO_MALLOC", "-DLFS_NO_ASSERT",
      "-DLFS_NO_DEBUG", "-DLFS_NO_WARN", "-DLFS_NO_ERROR",
      "-DARKRTOS_FS_NO_LOCK=1",
      "-fno-asynchronous-unwind-tables"],
     "FS-HOST OK",
     {"incs": ["-Ikernelsrc/fs",
               "-isystem", "kernelsrc/fs/littlefs"]}),
    # --- 2026-11-25 新增：持久审计日志环（SEC-G05，默认关） ---
    # 开档跑整条环形写入 / 扫描 / 重建路径；crc32 用真实现，卷是内存数组。
    ("auditlog", "kernelsrc/tests/test_audit_log_host.c",
     ["kernelsrc/src/arkrtos_audit_log.c"],
     ["-DARKRTOS_USE_AUDIT_LOG=1", "-fno-asynchronous-unwind-tables"],
     "AUDIT-LOG HOST OK"),
    # --- 2026-11-25 新增：回滚白名单（SEC-G11，默认关） ---
    # 开档跑武装 / 内容绑定 / 预算 / 清空 / 审计五组路径。
    # --- 2026-11-25 新增：元件自检（SEC-G14，默认关） ---
    # 开档跑 RAM / CPU / FLASH / CLOCK 四类与开机、巡检、清基线路径。
    # -DARKRTOS_SELFTEST_HOST_TEST=1：模块的注入缝（写完图案、还没校验之间），
    # 让用例能证明 RAM 失败路径报出「第几条图案」。生产构建没有这条。
    ("selftest", "kernelsrc/tests/test_selftest_host.c",
     ["kernelsrc/src/arkrtos_selftest.c"],
     ["-DARKRTOS_USE_SELFTEST=1", "-DARKRTOS_SELFTEST_HOST_TEST=1",
      "-fno-asynchronous-unwind-tables"],
     "SELFTEST HOST OK"),
    # 一个板级钩子都不给（SELFTEST_NO_HOOK）：模块自己的弱兜底被真的链接
    # 进来，FLASH / CLOCK 两项必须报 SKIP。这一档补上的就是那四条
    # `return -1`——它们每块没实现钩子的板子都会走到。
    ("selftestnohook", "kernelsrc/tests/test_selftest_host.c",
     ["kernelsrc/src/arkrtos_selftest.c"],
     ["-DARKRTOS_USE_SELFTEST=1", "-DARKRTOS_SELFTEST_HOST_TEST=1",
      "-DSELFTEST_NO_HOOK=1", "-fno-asynchronous-unwind-tables"],
     "SELFTEST-NOHOOK HOST OK"),
    # --- 2026-11-28 新增：C++ 运行期（arkrtos_cpp.c，默认关） ---
    # 开档跑堆（分配/合并/耗尽/不切尾）、delete 的魔数校验、operator new 的
    # 停机语义、析构登记与 __cxa_* 符号、纯虚与 guard 的每条分支。
    # -DARKRTOS_CPP_HOST_TEST=1：模块的停机钩子（用例用 longjmp 接出来），
    # 生产构建没有这个指针也没有这条用例。
    ("cpp", "kernelsrc/tests/test_cpp_host.c",
     ["kernelsrc/src/arkrtos_cpp.c"],
     ["-DARKRTOS_USE_CPP=1", "-DARKRTOS_CPP_HEAP_BYTES=512",
      "-DARKRTOS_CPP_ATEXIT_MAX=4", "-DARKRTOS_CPP_HOST_TEST=1",
      "-fno-asynchronous-unwind-tables"],
     "CPP HOST OK"),
    # 堆 0 / 表 0 那一档：三个堆入口必须报 OFF，__cxa_atexit 必须报 OFF 而不是
    # 「登记成功但永远不跑」。这一档补的是 #else 里的桩。
    ("cppoff", "kernelsrc/tests/test_cpp_host.c",
     ["kernelsrc/src/arkrtos_cpp.c"],
     ["-DARKRTOS_USE_CPP=1", "-DARKRTOS_CPP_HEAP_BYTES=0",
      "-DARKRTOS_CPP_ATEXIT_MAX=0", "-DARKRTOS_CPP_HOST_TEST=1",
      "-fno-asynchronous-unwind-tables"],
     "CPP HOST OK"),
    ("rollback", "kernelsrc/tests/test_rollback_host.c",
     ["kernelsrc/src/arkrtos_rollback.c"],
     ["-DARKRTOS_USE_ROLLBACK=1", "-fno-asynchronous-unwind-tables"],
     "ROLLBACK HOST OK"),
    # --- 2026-11-25 新增：故障注入与篡改监视（SEC-G16 软件半边，默认关） ---
    # 开档跑预算/隔离/参数/监视/自检/篡改留痕六组路径。
    ("fi", "kernelsrc/tests/test_fi_host.c",
     ["kernelsrc/src/arkrtos_fi.c"],
     ["-DARKRTOS_USE_FAULT_INJECT=1", "-fno-asynchronous-unwind-tables"],
     "FI HOST OK"),
    ("smpsched", "kernelsrc/tests/test_smp_sched_host.c",
     ["kernelsrc/src/arkrtos_smp_sched.c"],
     ["-DARKRTOS_USE_SMP_SCHED=1", "-DARKRTOS_USE_SMP=1",
      "-DARKRTOS_CPU_NUM=3", "-DARKRTOS_TIME_SLICE_TICKS=1",
      "-fno-asynchronous-unwind-tables"],
     "SMP-SCHED-HOST OK"),
    ("smpschedbal", "kernelsrc/tests/test_smp_sched_balance_host.c",
     ["kernelsrc/src/arkrtos_smp_sched.c"],
     ["-DARKRTOS_USE_SMP_SCHED=1", "-DARKRTOS_USE_SMP=1",
      "-DARKRTOS_CPU_NUM=3", "-DARKRTOS_TIME_SLICE_TICKS=1",
      "-DARKRTOS_USE_SMP_BALANCE=1",
      "-fno-asynchronous-unwind-tables"],
     "SMP-BALANCE-HOST OK"),
    ("smpschedoff", "kernelsrc/tests/test_smp_sched_host.c",
     ["kernelsrc/src/arkrtos_smp_sched.c"],
     ["-DARKRTOS_USE_SMP_SCHED=0",
      "-fno-asynchronous-unwind-tables"],
     "SMP-SCHED-HOST OK"),
    # --- 2026-11-23 新增：次核装窗口 + 补特权级（R3）---
    # 这一段只在 PAGING 与 PRIV 同时开时编（ARK_SMP_WIN），默认档一个符号
    # 都不多。port 侧五个入口全是桩，验的是什么时候装、失败怎么记账、
    # 请求有没有被一次性消费，不是 TLB 真的换了。
    ("smpschedwin", "kernelsrc/tests/test_smp_sched_win_host.c",
     ["kernelsrc/src/arkrtos_smp_sched.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      "-include", "arkrtos_board_config.h", SIGN_KEY_DEF,
      "-DARKRTOS_USE_SMP_SCHED=1", "-DARKRTOS_USE_SMP=1",
      "-DARKRTOS_CPU_NUM=3", "-DARKRTOS_TIME_SLICE_TICKS=1",
      "-DARKRTOS_USE_PAGING=1", "-DARKRTOS_USE_PRIV=1",
      "-fno-asynchronous-unwind-tables"],
     "SMP-SCHED-WIN-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/port/loongarch/la64"]}),
    # --- 2026-12-07 新增：对称调度的全局内核锁（BKL，默认关）---
    # 验的是锁语义本身：重入只加深嵌套、非持有核的 leave 不能替别人放锁、
    # release_all/restore 对称。真并发自旋只能靠 QEMU `-smp 2`。
    ("smpsym", "kernelsrc/tests/test_smp_symmetric_host.c",
     ["kernelsrc/src/arkrtos_smp_symmetric.c"],
     ["-DARKRTOS_USE_SMP_SYMMETRIC=1", "-DARKRTOS_USE_SMP=1",
      "-DARKRTOS_CPU_NUM=2", "-DARKRTOS_USE_SMP_SCHED=1",
      "-DARKRTOS_USE_SPINLOCK=1",
      "-fno-asynchronous-unwind-tables"],
     "SMP-SYMMETRIC-HOST OK"),
    ("smpsymoff", "kernelsrc/tests/test_smp_symmetric_host.c",
     ["kernelsrc/src/arkrtos_smp_symmetric.c"],
     ["-fno-asynchronous-unwind-tables"],
     "SMP-SYMMETRIC-HOST OK"),
    ("softbus", "kernelsrc/tests/test_softbus_host.c",
     ["kernelsrc/src/arkrtos_softbus.c"],
     SOFTBUS_DEFS + ["-fno-asynchronous-unwind-tables"],
     "SOFTBUS-HOST OK",
     {"incs": SOFTBUS_INCS, "link": SOFTBUS_LINK}),
    ("softbusoff", "kernelsrc/tests/test_softbus_host.c",
     ["kernelsrc/src/arkrtos_softbus.c"],
     ["-DARKRTOS_USE_SOFTBUS=0", "-fno-asynchronous-unwind-tables"],
     "SOFTBUS-HOST OK",
     {"incs": SOFTBUS_INCS}),
    # 加密档：同一份接入层在 CRYPTO/ENCRYPT/REPLAY 全开时再编一遍。执行行集
    # 与默认档按模块求并集（main() 的口径），所以这一档真正补上的是 #if 里面
    # 那一半——默认档永远走不到的 set_key / `bus key` / selftest 的 crypto 段。
    # 这一档开着加密开关，把 `#if ARK_BUS_CRYPTO_ENABLED` 里的那一半
    # （set_key / `bus key` / crypto 自检段）拉进执行行并集。代价是模块在这一档
    # 下多出约 180 行可执行行，其中 26 行是 `sb_ck(0, ...); return;`
    # 这类「只在检查失败时才执行」的失败护栏，正常跑永远覆盖不到。
    # 所以 `arkrtos_softbus` 的基线从 94.90% 重锚到 92.23%（理由写在
    # docs/软总线接入.md §10.4）——是「补了新代码」，不是「漏了测试」。
    ("softbuscrypto", "kernelsrc/tests/test_softbus_host.c",
     ["kernelsrc/src/arkrtos_softbus.c"],
     # 三个 ARK_BUS_*_ENABLED 已在 SOFTBUS_TIER_DEFS 里给了 =0，这里必须先
     # 抽掉再给 =1：直接追加会被编译器当成重复定义（redefined），
     # 而 warn_gate 会把命令行重复定义判成告警。
     [d for d in SOFTBUS_DEFS
      if not d.startswith("-DARK_BUS_CRYPTO_ENABLED=")
      and not d.startswith("-DARK_BUS_ENCRYPT_ENABLED=")
      and not d.startswith("-DARK_BUS_REPLAY_ENABLED=")]
     + ["-DARKRTOS_USE_BUS_CRYPTO=1",
        "-DARKRTOS_USE_BUS_ENCRYPT=1",
        "-DARKRTOS_USE_BUS_REPLAY=1",
        "-DARK_BUS_CRYPTO_ENABLED=1",
        "-DARK_BUS_ENCRYPT_ENABLED=1",
        "-DARK_BUS_REPLAY_ENABLED=1",
        "-fno-asynchronous-unwind-tables"],
     "SOFTBUS-HOST OK",
     {"incs": SOFTBUS_INCS, "link": SOFTBUS_LINK}),
    # 物理线接入层：默认关（ARKRTOS_USE_BUS_UART=0），所以这一档必须显式
    # 打开，否则 arkrtos_softbus_line.c 是空翻译单元、一行都不会被量到。
    # 链接在 SOFTBUS_LINK 之上再加 transport_uart.c（组件的那份传输层）。
    ("softbusline", "kernelsrc/tests/test_softbus_line_host.c",
     ["kernelsrc/src/arkrtos_softbus_line.c"],
     ["-DARKRTOS_USE_SOFTBUS=1", "-DARKRTOS_USE_BUS_UART=1"]
     + SOFTBUS_DEFS + ["-fno-asynchronous-unwind-tables"],
     "SOFTBUS-LINE-HOST OK",
     {"incs": SOFTBUS_INCS,
      "link": SOFTBUS_LINK
      + ["kernelsrc/components/ark_softbus/src/transport/transport_uart.c"]}),
    ("net", "kernelsrc/tests/test_net_host.c",
     ["kernelsrc/src/arkrtos_net.c"],
     ["-DARKRTOS_USE_LWIP=1", "-DARKRTOS_USE_MQ=1",
      "-DARKRTOS_NET_HOST_TEST=1", "-DARKRTOS_LOG_LEVEL=0",
      "-fno-asynchronous-unwind-tables"],
     "NET-HOST OK",
     {"incs": ["-Ikernelsrc/tests/net_stub"]}),
    ("netoff", "kernelsrc/tests/test_net_host.c",
     ["kernelsrc/src/arkrtos_net.c"],
     ["-DARKRTOS_USE_LWIP=0", "-DARKRTOS_LOG_LEVEL=0",
      "-fno-asynchronous-unwind-tables"],
     "NET-HOST OFF OK"),
    # --- 2026-11-22：ELF 装载器（静态档）。窗口是真的映射出来的：装载是
    # 直接 memcpy 到 VA，宿主上不映射就是往随机地址写，所以用例自己
    # VirtualAlloc / mmap(MAP_FIXED) 占住这块窗口。
    ("elf", "kernelsrc/tests/test_elf_host.c",
     ["kernelsrc/src/arkrtos_elf.c"],
     ["-DARKRTOS_USE_ELF=1",
      "-DARKRTOS_ELF_WINDOW_BASE=0x60000000u",
      "-DARKRTOS_ELF_WINDOW_SIZE=0x200000u",
      "-DARKRTOS_ELF_ARGV_SIZE=16384u",
      "-DARKRTOS_ELF_STACK_SIZE=32768u",
      "-DARKRTOS_ELF_UPCALL_SIZE=8192u",
      "-DARKRTOS_ELF_UPCALL_STACK=4096u",
      "-DARKRTOS_LOG_LEVEL=0",
      "-fno-asynchronous-unwind-tables"],
     "ELF-HOST OK"),
    # upcall 区置 0 = 回退档：可执行区重新直接顶到用户栈底，info 里三个
    # upcall 读数全 0，段落进 upcall 区的用例在这一档整体编掉。这一档不是
    # 「顺便多测一遍」——它是隔离执行那条路的上线开关，必须有独立读数。
    ("elfup0", "kernelsrc/tests/test_elf_host.c",
     ["kernelsrc/src/arkrtos_elf.c"],
     ["-DARKRTOS_USE_ELF=1",
      "-DARKRTOS_ELF_WINDOW_BASE=0x60000000u",
      "-DARKRTOS_ELF_WINDOW_SIZE=0x200000u",
      "-DARKRTOS_ELF_ARGV_SIZE=16384u",
      "-DARKRTOS_ELF_STACK_SIZE=32768u",
      "-DARKRTOS_ELF_UPCALL_SIZE=0u",
      "-DARKRTOS_ELF_UPCALL_STACK=4096u",
      "-DARKRTOS_LOG_LEVEL=0",
      "-fno-asynchronous-unwind-tables"],
     "ELF-HOST OK"),
    ("elfoff", "kernelsrc/tests/test_elf_host.c",
     ["kernelsrc/src/arkrtos_elf.c"],
     ["-DARKRTOS_USE_ELF=0", "-DARKRTOS_LOG_LEVEL=0",
      "-fno-asynchronous-unwind-tables"],
     "ELF-HOST OFF OK"),
    # --- 2026-11-22：Linux 系统调用 ABI（开档 / 关档）---
    # 这一档必须用 qemu_loongarch64 的板级配置：只有它把 USE_PAGING /
    # USE_LINUX_ABI / USE_ELF 一起打开，copy_from_user 才是真的分页实现
    # 而不是空壳。incs 排在 COMMON_INC 之前，因此不会选中 stm32f427 的
    # 板级头（那一份会把 stm32f4xx.h 拖进来，宿主上编不过）。
    #
    # -Wl,--wrap 不是可选项：错误路径的端口能力探测靠一条 __attribute__
    # ((weak)) 的默认实现回答"不支持"，而 MinGW 在 -O0 下会把同链接里的
    # 弱定义解析到本地入口（-ffunction-sections 也救不回来，实测 call 到
    # 段外地址直接崩），所以用链接期 wrap 把引用改指到用例的强定义。
    ("linuxabi", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # 关档：头文件把入口折成常量宏，被测模块编成空目标（nm 自证），
    # 用例只证明"每个读数都回答没有这件事"。板级仍要一份不带
    # USE_LINUX_ABI 的配置，这里用 qemu_riscv32 那份。
    # 64 位布局档：宿主是 32 位 MinGW，默认只能跑 ILP32 形状；这一档强行
    # 按 LP64 铺（-DARKRTOS_LX_ABI_FORCE64=1），让 432 字节 ucontext /
    # 168 处的 mcontext.pc / 176 起的 regs[] 这些偏移在宿主上也被断言一次。
    # 写 8 字节字段时高 32 位恒 0（宿主 unsigned long 只有 4 字节），断言
    # 只看低 32 位；LA64 的真实寄存器值由 QEMU 那档保证。带 SIGIO 是为了让
    # LP64 下 si_band 的 8 字节写（wr64）也在宿主流过一次——ILP32 那条 4 字节
    # 写由 linuxabisigio 档覆盖。
    # fork 档（T12）：clone3(435) 与 clone/fork 记账只在 ARKRTOS_USE_LINUX_FORK=1
    # 时编译，其它档看不到那一段。任务表与装载器由用例打桩（只验参数摆放与
    # 错误面）。覆盖率与其它 Linux ABI 档按行号求并集。
    ("linuxabifork", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_FORK=1",
      "-DARKRTOS_USE_PAGING_DEMAND=1",
      "-DARKRTOS_HOST_PORT_RESTART_VAR=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    ("linuxabi64", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_SIGIO=1",
      "-DARKRTOS_LX_ABI_FORCE64=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    ("linuxabioff", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OFF OK",
     {"incs": ["-Iboard/qemu_riscv32"]}),
    # futex 档：与 linuxabi 共用同一个 .c，多定义 ARKRTOS_USE_LINUX_FUTEX=1
    # 并多 wrap 一个 arkrtos_port_svc_restart（WAIT 要问端口能不能重放）。
    # 覆盖率只量 arkrtos_linux_abi.c，按行号与另外两档求并集。
    ("linuxabifutex", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_FUTEX=1",
      "-DARKRTOS_HOST_NO_PORT_RESTART=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # 文件映射档（U-21）：与 linuxabi 共用同一个 .c，多定义
    # ARKRTOS_USE_PAGING_FILEMAP=1 与 ARKRTOS_USE_PAGING_DEMAND=1（板级头把
    # DEMAND 写成 #ifndef，所以命令行 -D 有效；PAGES/PAGING 由板级头写死）。
    # 覆盖率与前三档按行号求并集。
    ("linuxabifilemap", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_PAGING_DEMAND=1",
      "-DARKRTOS_USE_PAGING_FILEMAP=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # pselect6 档（U-22）：与 linuxabi 共用同一个 .c，多定义
    # ARKRTOS_USE_LINUX_SELECT=1 并多 wrap arkrtos_port_svc_restart（阻塞路径
    # 要问端口能不能重放）。覆盖率与其它档按行号求并集。
    ("linuxabiselect", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_SELECT=1",
      "-DARKRTOS_HOST_NO_PORT_RESTART=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # socket 档（U-23）：与 linuxabi 共用同一个 .c，多定义
    # ARKRTOS_USE_LINUX_SOCKET=1 / ARKRTOS_USE_LWIP=1 / SELECT=1。
    # 这一档**不链接 net.c**：用例自带一份 arkrtos_net_call 假实现
    # （只记参数、按脚本回状态码），被量的只有 ABI 翻译层。
    # 覆盖率与其它 Linux ABI 档按行号求并集。
    ("linuxabisocket", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_SOCKET=1",
      "-DARKRTOS_USE_LINUX_SELECT=1", "-DARKRTOS_USE_LWIP=1",
      "-DARKRTOS_HOST_NO_PORT_RESTART=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # sched 档（U-28）：与 linuxabi 共用同一个 .c，多定义
    # ARKRTOS_USE_LINUX_SCHED=1 / ARKRTOS_USE_SCHED_DEADLINE=1。任务表、
    # 就绪队列与内核 deadline 类都由用例打桩，被量的只有翻译层。
    # 覆盖率与其它 Linux ABI 档按行号求并集。
    # T32：FORCE64 + SELECT + SOCKET 同档，覆盖 LP64 分支（argpack 8+8 与
    # 高字折叠、msghdr 52B 头/stride 64、recvmmsg_time64 16B 写回）。
    ("linuxabi64sock", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_SOCKET=1",
      "-DARKRTOS_USE_LINUX_SELECT=1", "-DARKRTOS_USE_LWIP=1",
      "-DARKRTOS_HOST_NO_PORT_RESTART=1",
      "-DARKRTOS_LX_ABI_FORCE64=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    ("linuxabisched", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_SCHED=1",
      "-DARKRTOS_USE_SCHED_DEADLINE=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # ARM 32 位 EABI 号表档：同一份用例在 ARM 号段下只跑自己的那一组
    # （t_arm_nr），marker 也不同（"ARM-HOST"）。号表翻译层
    # （lx_nr_arm_to_canon / lx_arm_set_tls / lx_arm_cacheflush / 私有号段）
    # 只在 ARM 档编进来，不加这一档那些行就是「写了没人跑」。
    ("linuxabiarm", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_ARM_EABI=1",
      "-DARKRTOS_LINUX_ABI_SYSSTAT=1", "-DARKRTOS_HOST_WEAK_PORT=0",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI ARM-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # ARM + 文件映射：mmap2 的「页号 → 字节」换算只在文件映射那条路上执行，
    # 与 ARM 档按行号求并集才能把那一行跑到。这一档同时验证「非匿名 mmap2
    # 在开了文件映射之后是 -EBADF 而不是 -ENOSYS」。
    ("linuxabiarmfilemap", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_ARM_EABI=1",
      "-DARKRTOS_LINUX_ABI_SYSSTAT=1", "-DARKRTOS_HOST_WEAK_PORT=0",
      "-DARKRTOS_USE_PAGING_FILEMAP=1", "-DARKRTOS_USE_PAGING_DEMAND=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI ARM-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # 异步 I/O 档（U-29）：与 linuxabi 共用同一个 .c，多定义
    # ARKRTOS_USE_LINUX_SIGIO=1。任务表与信号投递全在同一个翻译层里，不需要
    # 额外桩；被量的仍是 arkrtos_linux_abi.c，与其它 Linux ABI 档求行并集。
    ("linuxabisigio", "kernelsrc/tests/test_linux_abi_host.c",
     ["kernelsrc/src/arkrtos_linux_abi.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_LINUX_ABI_SYSSTAT=1",
      "-DARKRTOS_HOST_WEAK_PORT=0", "-DARKRTOS_USE_LINUX_SIGIO=1",
      "-DARKRTOS_HOST_RTC_VAR=1",
      "-fno-asynchronous-unwind-tables", "-ffunction-sections"],
     "LINUX-ABI HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64",
               "-Ikernelsrc/port/loongarch/la64"],
      "ldflags": ["-Wl,--wrap=arkrtos_port_svc_exec_frame"]}),
    # --- 2026-11-22：迷你应用装载器（arkrtos_mini）-------------------------
    # 开关走「包装板级头」而不是 -D：板级头每项都是 #undef + #define 写死，
    # 命令行 -D 会被覆盖。包装头在包含板级头之后再改那四项（见文件头注释）。
    # incs 必须排在 COMMON_INC 之前，否则同名 arkrtos_board_config.h 会选中
    # stm32f427 那一份（宿主上编不过）。
    ("mini", "kernelsrc/tests/test_mini_host.c",
     ["kernelsrc/src/arkrtos_mini.c"],
     ['-DARKRTOS_BOARD_CONFIG="mini_test_board.h"',
      "-fno-asynchronous-unwind-tables"],
     "MINI HOST OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64"]}),
    # 关档：模块编成空目标（nm 自证），用例只证明「每个读数都回答没有」。
    ("minioff", "kernelsrc/tests/test_mini_host.c",
     ["kernelsrc/src/arkrtos_mini.c"],
     ['-DARKRTOS_BOARD_CONFIG="mini_test_board_off.h"',
      "-fno-asynchronous-unwind-tables"],
     "MINI HOST OFF OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64"]}),
    # --- 2026-11-22：任务/调度核心（arkrtos_task）------------------------
    # 板级头只留 task 相关开关：USE_TASK_SWAP 打开（端口层四步全部由用例
    # 打桩量指针），MINI/ELF/VFS 等全部关掉，保证只编这一个模块的路径。
    ("task", "kernelsrc/tests/test_task_host.c",
     ["kernelsrc/src/arkrtos_task.c"],
     ['-DARKRTOS_BOARD_CONFIG="task_test_board.h"',
      # 宿主档：kill 的「切换没发生 -> WFE 重试环」在桩上永远等不到，必须
      # 退化成返回，否则这个用例把整条门禁挂死（见 arkrtos_task.c 该处说明）。
      "-DARKRTOS_TASK_HOST_TEST",
      "-fno-asynchronous-unwind-tables"],
     "TASK HOST OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64"]}),
    # U-28：同一个用例再跑一档，把 ARCHRTOS_USE_SCHED_DEADLINE=1 的 EDF
    # 选择/节流/补回/过载对齐路径编进来。覆盖率按模块取并集，所以这一档只
    # 抬不降；单独成档是因为默认档必须仍然证明「类关掉时一行都不多」。
    ("taskdeadline", "kernelsrc/tests/test_task_host.c",
     ["kernelsrc/src/arkrtos_task.c"],
     ['-DARKRTOS_BOARD_CONFIG="task_test_board.h"',
      "-DARKRTOS_USE_SCHED_DEADLINE=1",
      # 同上：宿主档。EDF 这一档会走同一段 kill 重试环，没有这个宏同样挂死
      # （2026-12-09 实测 cov_taskdeadline 空转 660 CPU 秒，整条门禁不出账）。
      "-DARKRTOS_TASK_HOST_TEST",
      "-fno-asynchronous-unwind-tables"],
     "TASK HOST OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64"]}),
    # --- 2026-11-22：Shell 杂项命令族（arkrtos_shell_misc）----------------
    # 这一族是「只读、输出直接来自别的模块」的命令，所以被测的是它自己的
    # 格式化与退出码；每个被调到的内核读数都在用例里打桩。板级口径取
    # qemu_loongarch64 那份（SHELL 开、HW_SAFE 开），再显式打开两档可选
    # 代码：LINUX_ABI_SYSSTAT 的 lxstat 与 TASK_SWAP 的 swap。
    # swap 的成功路径在宿主上走不到（要真调度器让计数上涨），只覆盖两条
    # 拒绝路径与 stat 行；这 28 行是已知且写死的地板，不是漏测。
    ("shellmisc", "kernelsrc/tests/test_shell_misc_host.c",
     ["kernelsrc/shell/arkrtos_shell_misc.c", "kernelsrc/src/arkrtos_devid.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      "-DARKRTOS_LINUX_ABI_SYSSTAT=1", "-DARKRTOS_USE_TASK_SWAP=1",
      "-DARKRTOS_USE_DEVICE_ID=1",
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "SHELL-MISC-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/shell",
               "-Ikernelsrc/shell/ark_shell", "-Ikernelsrc/fs",
               "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    # --- 2026-11-22：用户命令注册表（arkrtos_shell_ushell）----------------
    # SVC 0x1A 的内核侧：注册表 + 跳板。板级口径与 shellmisc 同一份；不需要
    # 额外开关。用例自己提供控制台命令表与分区表（跳板靠指针反查、靠分区
    # 表判断处理器是否还在已装载镜像内）。
    # --- 2026-11-22：可执行文件与可下载模块（arkrtos_shell_mod）-----------
    # exec / wait 走 ELF64 装载器，ld / lkup / modules / unld 走 ET_REL 模块
    # 装载器与导出表；板级口径与 ushell 同一份（qemu_loongarch64 已开
    # USE_ELF / USE_EXIT_CODE / USE_MODLOAD）。用例自己提供装载器、任务表
    # 与导出表，所以这里不需要真实的 VFS 或调度器。
    ("shellmod", "kernelsrc/tests/test_shell_mod_host.c",
     ["kernelsrc/shell/arkrtos_shell_mod.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "SHELL-MOD-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/shell",
               "-Ikernelsrc/shell/ark_shell", "-Ikernelsrc/fs",
               "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    # --- 2026-11-22：内存池读数与 CONFIG 区（arkrtos_shell_cfg）------------
    # mpool list/test 与 cfg show/load/clear。板级口径与 shellmod 同一份；
    # 用例自己提供池对象表、layout 模块与串口，所以不需要真实 Flash 或 UART。
    ("shellcfg", "kernelsrc/tests/test_shell_cfg_host.c",
     ["kernelsrc/shell/arkrtos_shell_cfg.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "SHELL-CFG-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/shell",
               "-Ikernelsrc/shell/ark_shell", "-Ikernelsrc/fs",
               "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    ("shellimage", "kernelsrc/tests/test_shell_image_host.c",
     ["kernelsrc/shell/arkrtos_shell_image.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables",
      "-DARKRTOS_USE_TASK_SWAP=1"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "SHELL-IMAGE-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/shell",
               "-Ikernelsrc/shell/ark_shell", "-Ikernelsrc/fs",
               "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    # --- 2026-11-22：控制台核心（arkrtos_shell）------------------------------
    # 命令注册表（57 条内核命令逐个核对 name/handler/help/max_args）、控制台
    # 任务的收字节预算与超长行丢弃、任务注册参数、用户命令卸载。外部符号
    # （ark_shell_* / arkrtos_task_* / 57 个 cmd_*）全部由用例桩住。
    ("shellcore", "kernelsrc/tests/test_shell_core_host.c",
     ["kernelsrc/shell/arkrtos_shell.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables",
      "-DARKRTOS_USE_TASK_SWAP=1"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "SHELL-CORE-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/shell",
               "-Ikernelsrc/shell/ark_shell", "-Ikernelsrc/fs",
               "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    # --- 2026-11-23：分页命令族（arkrtos_shell_pmap）----------------------
    # map / check / rd / rb / wrb / unmap / dyn / frame / ftest / test / rel /
    # space / pairs / look / u1 / elf / u2 / cu 十八个子命令，逐条走拒绝路径
    # 与打印分支。板级口径与 shellcore 同一份，但板级头换成本目录里的
    # host_board_la64.h：pmap test 会直接解引用 ARKRTOS_MPU_KERNEL_ROM_BASE，
    # 而真板级值 0x00200000 在 Windows 进程里被主线程栈保留区占着（实测
    # VirtualAlloc 拿不到），这个包装头只把 CHIP_FLASH_BASE 挪到 0x02000000，
    # 其余板级开关原样沿用。所以 -Ikernelsrc/tests 必须排在 include 最前。
    # 覆盖率地板 99.4%：ftest 的"图案读回不符"分支在普通宿主内存上不可达
    # （写什么读什么），用例里如实登记为故意不覆盖，不用故障注入伪造。
    ("shellpmap", "kernelsrc/tests/test_shell_pmap_host.c",
     ["kernelsrc/shell/arkrtos_shell_pmap.c"],
     ['-DARKRTOS_BOARD_CONFIG="host_board_la64.h"',
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables",
      "-DARKRTOS_USE_TASK_SWAP=1"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "SHELL-PMAP-HOST OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64",
               "-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell",
               "-Ikernelsrc/fs", "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    ("shelldiag", "kernelsrc/tests/test_shell_diag_host.c",
     ["kernelsrc/shell/arkrtos_shell_diag.c"],
     ['-DARKRTOS_BOARD_CONFIG="diag_test_board.h"',
      "-DARKRTOS_USE_RTSTAT=1", "-DARKRTOS_USE_TICKLESS=1",
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "SHELL-DIAG-HOST OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64",
               "-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell",
               "-Ikernelsrc/fs", "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    ("shellplat", "kernelsrc/tests/test_platform_shell_host.c",
     ["kernelsrc/shell/platform_arkrtos.c"],
     ['-DARKRTOS_BOARD_CONFIG="host_board_la64.h"', SIGN_KEY_DEF,
      "-fno-asynchronous-unwind-tables"],
     "PLATFORM-SHELL-HOST OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64",
               "-Ikernelsrc/shell", "-Ikernelsrc/shell/ark_shell"]}),
    # --- 2026-11-23：块设备 / littlefs 门面 / VFS 命令 / mini / pwd-cd-df ---
    # 用例自己提供两块内存 blk、littlefs 卷桩、VFS 命名空间与可编程的
    # mini/crash，所以不需要真 Flash 或真实文件系统。板级口径用 F427 而不是
    # qemu_loongarch64：后者把 MINIAPP 关掉会让 cmd_mini 不参与编译，链接
    # 报 bad reloc。覆盖率地板 99.4%：剩下 7 行是防御分支，用例里写明不可达。
    ("shellfs", "kernelsrc/tests/test_shell_fs_host.c",
     ["kernelsrc/shell/arkrtos_shell_fs.c"],
     F427_DEFS + [SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables",
                  "-DARKRTOS_USE_TASK_SWAP=1"],
     "SHELL-FS-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    ("drvblk", "kernelsrc/tests/test_drvblk_host.c",
     ["board/stm32f427/drvblk.c"],
     F427_DEFS + [SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables",
                  "-DARKRTOS_USE_TASK_SWAP=1"],
     "DRVBLK-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    # --- 2026-11-28：板级 GPIO 驱动的第一份宿主用例 + 第一份 STM32 HAL 宿主桩 ---
    # `-Ikernelsrc/tests/host_stm32` 必须排在 F427_INCS 之前：它用
    # `#ifndef GPIOA` 判断真 CMSIS 在不在，在就只补 HAL 函数式接口，不在就
    # 自己给寄存器块。两个档分别量 led_drv_safe() 开/关的两段代码。
    ("drvled", "kernelsrc/tests/test_drvled_host.c",
     ["board/stm32f427/drvled.c"],
     F427_DEFS + ["-DARKRTOS_HW_SAFE=1", "-fno-asynchronous-unwind-tables"],
     "DRVLED-HOST OK",
     {"incs": ["-Ikernelsrc/tests/host_stm32", "-Ikernelsrc/tests"] + F427_INCS}),
    ("drvled-off", "kernelsrc/tests/test_drvled_host.c",
     ["board/stm32f427/drvled.c"],
     F427_DEFS + ["-DARKRTOS_HW_SAFE=0", "-fno-asynchronous-unwind-tables"],
     "DRVLED-HOST OFF OK",
     {"incs": ["-Ikernelsrc/tests/host_stm32", "-Ikernelsrc/tests"] + F427_INCS}),
    # --- 2026-11-28：看门狗（IWDG）驱动。不经过 HAL，直接读写三组寄存器，
    # 所以用例在 main() 里真映射 IWDG 与 RCC 两段；DBGMCU 的 0xE0042008 在
    # Windows 进程里拿不到（0xE0000000 起一整段私有保留），用 -D 把那个地址
    # 指到已映射的 RAM 上——只改地址，读改写语义不变。
    ("drvwdg", "kernelsrc/tests/test_drvwdg_host.c",
     ["board/stm32f427/drvwdg.c"],
     F427_DEFS + ["-DWDG_DBGMCU_APB1_FZ_ADDR=0x40004000u",
                  "-fno-asynchronous-unwind-tables"],
     "DRVWDG-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    # --- 2026-11-28：SPI NOR（W25Q128）。HAL 的 SPI 接口做记录式桩，桩背后挂
    # 一颗字节级从机模型（认命令、页内回绕、只清位、擦除写 0xFF），所以
    # "驱动到底把什么发上总线"与"芯片会怎么回应"两端都能精确摆布。事务边界
    # 按调用形状划分（每条命令一次 Transmit，页编程数据是紧接着的另一次），
    # 不猜 BSRR——那是只写寄存器，宿主上看不到释放那一次。
    #
    # 另两档各自独立进程：静态的 nor_ready 无法在同一进程里复位，容量封顶
    # （0x1F -> 2^31 字节）与"比一个扇区还小"的部件（0x08 -> 256 字节）只能
    # 各跑一次。
    ("drvnor", "kernelsrc/tests/test_drvnor_host.c",
     ["board/stm32f427/drvnor.c"],
     F427_DEFS + ["-fno-asynchronous-unwind-tables"],
     "DRVNOR-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    ("drvnor-clamp", "kernelsrc/tests/test_drvnor_host.c",
     ["board/stm32f427/drvnor.c"],
     F427_DEFS + ["-DNOR_TEST_CLAMP", "-fno-asynchronous-unwind-tables"],
     "DRVNOR-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    ("drvnor-tiny", "kernelsrc/tests/test_drvnor_host.c",
     ["board/stm32f427/drvnor.c"],
     F427_DEFS + ["-DNOR_TEST_TINY", "-fno-asynchronous-unwind-tables"],
     "DRVNOR-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    # drvflash 走 HAL 的 Flash 接口，另外直接读 FLASH->OPTCR / OPTCR1；
    # 用例给四个 HAL 入口装记录式桩并真映射 FLASH 寄存器页。整片容量是
    # 编译期常量（分区头的 #ifndef），所以 1 MB 与 2 MB 两种扇区划分只能
    # 各开一个进程。
    ("drvflash", "kernelsrc/tests/test_drvflash_host.c",
     ["board/stm32f427/drvflash.c"],
     F427_DEFS + ["-fno-asynchronous-unwind-tables"],
     "DRVFLASH-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    ("drvflash-2m", "kernelsrc/tests/test_drvflash_host.c",
     ["board/stm32f427/drvflash.c"],
     F427_DEFS + ["-DCHIP_FLASH_SIZE=(2*1024*1024)",
                  "-fno-asynchronous-unwind-tables"],
     "DRVFLASH-HOST OK",
     {"incs": ["-Ikernelsrc/tests"] + F427_INCS}),
    # drvuart 用 HAL 初始化 UART，中断收发直接读写 USART1 的 SR/DR/CR1，
    # 另用 CMSIS 的 PRIMASK 内建函数做临界区。真 CMSIS 的 PRIMASK 内建在 x86
    # 上是 ARM 汇编，编不过，所以用例改用 host_stm32/min_cmsis 那份最小设备头
    # （真 F4 布局）+ 影子 PRIMASK + 钩子，并在 0x40010000 真映射一页，让
    # SR/DR/CR1 是可写内存。FIFO 链真实现，只编不统计。
    ("drvuart", "kernelsrc/tests/test_drvuart_host.c",
     ["board/stm32f427/drvuart.c"],
     F427_DEFS + ["-fno-asynchronous-unwind-tables"],
     "DRVUART-HOST OK",
     {"incs": ["-Ikernelsrc/tests/host_stm32/min_cmsis",
               "-Ikernelsrc/tests/host_stm32", "-Ikernelsrc/tests"] + F427_INCS,
      "link": ["kernelsrc/src/arkrtos_fifo.c"]}),
    ("ushell", "kernelsrc/tests/test_shell_ushell_host.c",
     ["kernelsrc/shell/arkrtos_shell_ushell.c"],
     ['-DARKRTOS_BOARD_CONFIG="arkrtos_board_config.h"',
      # 这份用例测的是注册表本体 + upcall 隔离执行路径（278 条），用的是
      # 开分页 + 特权级分离的板级头，所以必须显式恢复「App 可注册」的旧语义；
      # 否则 fail-closed
      # 会把注册全拒掉。拒绝语义由 ci_gate 的 ushell-host 项另编一份不带
      # 本宏的镜像来测（见 check_shell_ushell_host）。
      "-DARKRTOS_USE_USHELL_APP_CB=1",
      SIGN_KEY_DEF, "-fno-asynchronous-unwind-tables"]
     + ["-D" + x for x in SOFTBUS_TIER_DEFS],
     "USHELL-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/shell",
               "-Ikernelsrc/shell/ark_shell", "-Ikernelsrc/fs",
               "-Ikernelsrc/fs/littlefs",
               "-Ikernelsrc/components/ark_vfs/include",
               "-Ikernelsrc/components/ark_softbus/include"]}),
    # --- 2026-11-23：跨核 TLB 失效 + 回执（R4）---
    # 协议本体是纯软件状态机（请求槽 / 发布点 / 目标核写 ack / drop 负控制），
    # 宿主上可以用同步投递的 IPI 桩逐条摆出来：正常回执、空间不符跳过、
    # 装窗口失败、不看回执的负控制、IPI 发不出去、同一请求不重复处理。
    # 不在本档：真实 IPI 投递延迟、真实 TLB 条目是否消失（只有多核板能证）。
    ("smpshootdown", "kernelsrc/tests/test_smp_shootdown_host.c",
     ["kernelsrc/src/arkrtos_smp_shootdown.c"],
     [BOARD_QEMU_LA64_DEFS[0], "-include", "arkrtos_board_config.h",
      SIGN_KEY_DEF, "-DARKRTOS_USE_SMP=1", "-DARKRTOS_CPU_NUM=2",
      "-DARKRTOS_USE_SMP_SCHED=1", "-DARKRTOS_USE_SMP_TLB_SD=1",
      "-fno-asynchronous-unwind-tables"],
     "SMP-SD-HOST OK",
     {"incs": ["-Iboard/qemu_loongarch64", "-Ikernelsrc/port/loongarch/la64"]}),
    # --- 2026-12-05 新增：Linux 驱动源码级移植层（LDRV，默认关）---
    # 这一档的 1620 条宿主断言一直只在 tools/ldrv_gate.py 里跑，没进行覆盖
    # 口径：它是「QEMU/板端档的 shim」，宿主上只量内核那一半（arkrtos_ldrv.c）。
    # 板级驱动（board/*/drvgpio_*.c）、真 MMIO、真中断仍不在口径内，理由见
    # docs/欠账盘点.md §二 覆盖率行。
    # request_irq 挂在内核中断账本上，所以 irq.c 必须链进来；它自己有 case，
    # 这里用 link 只链接、不重复统计。
    ("ldrv", "kernelsrc/tests/test_ldrv_host.c",
     ["kernelsrc/src/arkrtos_ldrv.c"],
     ["-D__USE_MINGW_ANSI_STDIO=1", "-DARKRTOS_USE_LINUX_DRV=1",
      "-DARKRTOS_USE_IRQ=1"],
     "LDRV-HOST OK",
     {"incs": ["-Ikernelsrc/linuxshim/include"],
      "link": ["kernelsrc/src/arkrtos_irq.c"],
      # warn_gate 按十二条选项编每个 case 的所有 TU；这一档是 Linux 源码级
      # 移植层，linuxshim 的宏（IS_ERR 直接强转函数返回值）与 void* 算术是
      # 「Linux 驱动原样编进来」的既定写法，-Wbad-function-cast /
      # -Wcast-qual / -Wpointer-arith 对它们是结构性误报。只关这三条，
      # 其余九条仍然零告警（warn_gate 会把这条豁免打进输出）。
      "warn_off": ["-Wno-bad-function-cast", "-Wno-cast-qual",
                   "-Wno-pointer-arith"]}),

    # --- 2026-12-11：程序静态加密（arkrtos_crypto）----------------------
    # 宿主用例自带 VFS/console 桩，链接它自己的 main，被量的只有
    # arkrtos_crypto.c。原语金值 + 信封往返 + 篡改/错钥拒绝全在这一条里。
    ("crypto", "kernelsrc/tests/test_crypto_host.c",
     ["kernelsrc/src/arkrtos_crypto.c"],
     ["-DARKRTOS_USE_CRYPTO=1"],
     "CRYPTO HOST OK",
     {"incs": ["-Ikernelsrc/components/ark_vfs/include"]}),
    # 第 2 档：REQUIRE_ENC=1，用例走"明文被拒"分支，仍须全绿。
    ("cryptoreq", "kernelsrc/tests/test_crypto_host.c",
     ["kernelsrc/src/arkrtos_crypto.c"],
     ["-DARKRTOS_USE_CRYPTO=1", "-DARKRTOS_CRYPTO_REQUIRE_ENC=1"],
     "CRYPTO HOST OK",
     {"incs": ["-Ikernelsrc/components/ark_vfs/include"]}),
    # 加密开启后 mini 装载路径要带加密分支一起编、一起跑（测试镜像是明文，
    # 这一步顺带证明文直通没坏）。板级开关走包装头，-D 只补加密那几项。
    ("minicrypto", "kernelsrc/tests/test_mini_host.c",
     ["kernelsrc/src/arkrtos_mini.c"],
     ['-DARKRTOS_BOARD_CONFIG="mini_test_board.h"',
      "-DARKRTOS_USE_CRYPTO=1",
      "-DARKRTOS_CRYPTO_SHELL=0",
      "-fno-asynchronous-unwind-tables"],
     "MINI HOST OK",
     {"incs": ["-Ikernelsrc/tests", "-Iboard/qemu_loongarch64",
               "-Ikernelsrc/components/ark_vfs/include"],
      "link": ["kernelsrc/src/arkrtos_crypto.c"]}),
]


def find_cc(explicit):
    for cand in ([explicit] if explicit else []) + GCC_FALLBACKS:
        if not cand:
            continue
        if os.path.sep in cand or "/" in cand:
            if os.path.isfile(cand):
                return cand
        else:
            hit = shutil.which(cand)
            if hit:
                return hit
    return None


def mingw_prefix(cc):
    """MinGW 的 gcc/gcov 要 -B<dir> 才找得到自己的 cc1 / 运行库。"""
    norm = cc.replace("\\", "/").lower()
    if "mingw" in norm:
        return ["-B" + os.path.dirname(cc)]
    return []


def _run(cmd, cwd=None):
    """跑一条命令并把输出解出来。MinGW 的 gcc/gcov 用本地代码页（GBK）输出，
    直接按 UTF-8 解码会在中文诊断上抛异常，所以这里按顺序试。"""
    r = subprocess.run(cmd, cwd=cwd, capture_output=True)

    def dec(b):
        for enc in ("utf-8", "gbk"):
            try:
                return b.decode(enc)
            except Exception:
                pass
        return b.decode("latin-1")

    return r.returncode, dec(r.stdout), dec(r.stderr)


def _read_gcov_json(path, src_base):
    """从 gcov -j 的 .gcov.json.gz 里取出某个源文件的那一条。

    为什么不用文本档：文本档要 gcov 自己去读源文件来对齐行，而它打开源文件
    走本地代码页——仓库放在中文路径下时打不开，.gcov 里只剩表头（2026-12-09
    实测，所有模块都读成 0.00%）。JSON 档只读 .gcno/.gcda，不碰源文件。

    解压后的 JSON 是本地代码页写的（中文路径在里面是 GBK 字节），按
    utf-8 → gbk → latin-1 的顺序试，与 _run 解命令输出的口径一致。
    """
    with gzip.open(path, "rb") as f:
        raw = f.read()
    data = None
    for enc in ("utf-8", "gbk", "latin-1"):
        try:
            data = json.loads(raw.decode(enc))
            break
        except (UnicodeDecodeError, ValueError):
            continue
    if not isinstance(data, dict):
        return None
    for entry in data.get("files", []):
        name = str(entry.get("file", "")).replace("\\", "/").rsplit("/", 1)[-1]
        if name == src_base:
            return entry
    # 只测一个源文件时，有些版本不写 files 里的相对名，退化成唯一一条
    files = data.get("files") or []
    return files[0] if len(files) == 1 else None

def _object_is_empty(cc, obj):
    """目标里除了 .text/.data/.bss 这类段标记之外还有没有符号。

    nm 对空目标输出形如 "00000000 t .text" 的几行段标记（符号名以点开头）。
    只要出现任何一条真符号——已定义或未定义都算——就不是"空编译"，那时
    gcov 的 "no functions found" 属于测量故障，必须抛出去而不是记成 0 行。
    """
    nm = os.path.join(os.path.dirname(cc), "nm.exe" if os.name == "nt" else "nm")
    if not os.path.isfile(nm):
        hit = shutil.which("nm")
        if not hit:
            raise RuntimeError("找不到 nm（应与 gcc 同目录）")
        nm = hit
    rc, out, err = _run([nm, obj])
    if rc != 0:
        raise RuntimeError("nm 读不了 %s: %s" % (obj, (err or out).strip()[-200:]))
    for line in (out or "").splitlines():
        parts = line.split()
        if len(parts) < 2:
            continue
        if not parts[-1].startswith("."):
            return False
    return True

def pct_of(ex, inst):
    """行覆盖率 = 跑过的行 / 编进去的行。分母为 0 时返回 0（不造假）。"""
    return (100.0 * len(ex) / len(inst)) if inst else 0.0

def _case(case):
    """把 CASES 里的一行摊平成 (name, test, mods, defs, markers, incs, argv)。"""
    name, test, mods, defs, marker = case[:5]
    extra = case[5] if len(case) > 5 else {}
    markers = [marker] if isinstance(marker, str) else list(marker)
    return (name, test, mods, defs, markers,
            list(extra.get("incs", [])), list(extra.get("argv", [])))

def measure(cc, name, test, mods, defs, markers, incs=(), argv=(), link=(),
            ldflags=()):
    """编 + 跑 + gcov，返回 {模块基名: 行覆盖率}；失败抛 RuntimeError。

    link 里的源文件会被编进来参与链接，但不做 gcov 统计——用于"必须真的链接
    生产实现、而覆盖率只记被测模块"的场景（如 apppack 用例链真 loader）。
    """
    base_cmd = ([cc] + mingw_prefix(cc) + ["-std=gnu11", "-O0", "--coverage"]
                + defs + incs + COMMON_INC)
    with TempDir() as td:
        objs = []
        objmap = {}
        for src in [test] + list(mods) + list(link):
            obj = os.path.join(td, os.path.basename(src)[:-2] + ".o")
            cmd = base_cmd + ["-c", "-o", obj, os.path.abspath(src)]
            rc, _out, err = _run(cmd, cwd=ROOT)
            if rc != 0:
                raise RuntimeError("编译失败 %s: %s" % (src, err.strip()[-300:]))
            objs.append(obj)
            objmap[os.path.basename(src)[:-2]] = obj
        exe = os.path.join(td, "cov_" + name + (".exe" if os.name == "nt" else ""))
        cmd = ([cc] + mingw_prefix(cc) + ["--coverage", "-o", exe] + objs
               + list(ldflags))
        rc, _out, err = _run(cmd, cwd=ROOT)
        if rc != 0:
            raise RuntimeError("链接失败 %s: %s" % (name, err.strip()[-300:]))
        # 在临时目录里跑，.gcda 才会落在能读到的地方
        rc, out, err = _run([exe] + [str(a) for a in argv], cwd=td)
        out = out + err
        missing = [m for m in markers if m not in out]
        if rc != 0 or missing:
            raise RuntimeError("用例没通过 %s（缺 %s）: %s"
                               % (name, ",".join(missing), out.strip()[-300:]))

        gcov = os.path.join(os.path.dirname(cc),
                            "gcov.exe" if os.name == "nt" else "gcov")
        if not os.path.isfile(gcov):
            hit = shutil.which("gcov")
            if not hit:
                raise RuntimeError("找不到 gcov（应与 gcc 同目录）")
            gcov = hit
        res = {}
        for m in mods:
            base = os.path.basename(m)[:-2]
            # 取数走 gcov 的 JSON 档（-j），不走那份要读源文件文本格式：
            # gcov 打开源文件走的是本地代码页，仓库放在中文路径下时它打不开
            # （"Cannot open source file D:/工作/..."），于是 .gcov 里只剩表头、
            # 一行行号都没有，并集永远是空的、所有模块都读成 0.00%（2026-12-09
            # 实测）。JSON 档只读 .gcno/.gcda 里的计数，不碰源文件，与路径是否
            # 含非 ASCII 无关；它还在同一个压缩包里给出每行的 count，正好是
            # 本门禁要的"哪几行跑过"，不用再解析文本。
            # 注意：gcov 不认 gcc 的 -B，传了会 "invalid option -- B"
            rc, out, err = _run([gcov, "-j", "-o", td, os.path.abspath(m)], cwd=td)
            txt = out + err
            jpath = os.path.join(td, os.path.basename(m)[:-2] + ".gcov.json.gz")
            entry = None
            if rc == 0 and os.path.isfile(jpath):
                entry = _read_gcov_json(jpath, os.path.basename(m))
            pct = None
            if entry is not None and entry.get("lines"):
                ex = set()
                inst = set()
                for ln in entry["lines"]:
                    n = ln.get("line_number")
                    if not isinstance(n, int):
                        continue
                    inst.add(n)
                    if ln.get("count", 0) > 0:
                        ex.add(n)
                if inst:
                    pct = 100.0 * len(ex) / len(inst)
            if pct is None:
                # 有两种完全不同的原因会让 gcov 说 "no functions found"：
                # 一是这一档真的把模块编成了空目标（特性关掉、文件里一个函数
                # 都不剩，export-off 就是这种），那不是"没跑到"，是"0 行编入"；
                # 二是测量本身出了问题（目标里有符号但 gcov 读不出来），那种
                # 必须报错。所以先用 nm 自己核一遍目标是不是真的空的，核过才
                # 记 0 行；核不过照旧抛。空档不会假装 100%，模块的覆盖率由
                # 开档那份供，main() 里的行号并集照算。
                if not _object_is_empty(cc, objmap[base]):
                    raise RuntimeError("gcov 没给出覆盖率 %s（目标非空，属测量故障）: %s"
                                       % (base, txt.strip()[-300:]))
                res[base] = (None, set(), set())
                continue
            res[base] = (pct, ex, inst)
        return res


def load_baseline():
    if not os.path.isfile(BASELINE):
        return {}
    with open(BASELINE, "r", encoding="utf-8") as f:
        return json.load(f)


def save_baseline(data):
    # 钉两位小数：门禁判据带 0.005 的容差，多留的全精度会让"基线文件里的值"
    # 看起来比之前低一点点（例如 92.02 -> 92.01680），读起来像偷偷降了门槛。
    pinned = {k: round(v + 1e-9, 2) for k, v in data.items()}
    with open(BASELINE, "w", encoding="utf-8", newline="\n") as f:
        json.dump(pinned, f, ensure_ascii=False, indent=2, sort_keys=True)
        f.write("\n")


def _worker(conn, args):
    """子进程入口：跑一个用例并把结果（或错误文本）回给父进程。

    用 spawn 而不是 fork：Windows 没有 fork，而且每个用例本来就要自己开
    TempDir 编链接跑，父子之间不共享任何状态才是对的。
    """
    try:
        conn.send(("ok", measure(*args)))
    except Exception as exc:      # noqa: BLE001 - 错误文本原样回传，父进程照旧打印
        conn.send(("err", str(exc)))
    finally:
        conn.close()

def run_parallel(tasks, jobs, timeout=0):
    """tasks = [(index, measure 参数元组)]，返回 {index: ("ok", res) / ("err", msg)}。

    为什么不用 ProcessPoolExecutor：本文件的用例里出现过「用例自己空转不出
    读数」（2026-12-09 cov_taskdeadline 660 CPU 秒），而 Executor 杀不掉单个
    worker。这里自己管 Process，超时就 terminate 并把这一项记失败，其余用例
    照跑——一条挂死的用例不该把整条覆盖率门禁拖成没有结论。
    """
    import multiprocessing
    import time as _time
    ctx = multiprocessing.get_context("spawn")
    results = {}
    running = {}          # pid -> (proc, conn, index, started, buf)
    pending = list(tasks)
    try:
        while pending or running:
            while pending and len(running) < jobs:
                idx, args = pending.pop(0)
                parent_conn, child_conn = ctx.Pipe(False)
                proc = ctx.Process(target=_worker, args=(child_conn, args),
                                   daemon=True)
                proc.start()
                child_conn.close()
                running[proc.pid] = [proc, parent_conn, idx, _time.time()]
            for pid in list(running):
                proc, conn, idx, started = running[pid]
                if conn.poll(0):
                    try:
                        results[idx] = conn.recv()
                    except EOFError:
                        results[idx] = ("err", "worker 没有留下读数就退出了")
                    conn.close()
                    proc.join(5)
                    del running[pid]
                elif timeout and _time.time() - started > timeout:
                    proc.terminate()
                    proc.join(10)
                    conn.close()
                    results[idx] = ("err", "timeout after %d s (killed；"
                                    "这条用例既没绿也没红)" % timeout)
                    del running[pid]
                elif not proc.is_alive():
                    conn.close()
                    results[idx] = ("err", "worker 异常退出（exitcode %s）"
                                    % proc.exitcode)
                    del running[pid]
            if running:
                _time.sleep(0.05)
    finally:
        for proc, conn, _idx, _t in running.values():
            try:
                proc.terminate()
            except Exception:
                pass
            conn.close()
    return results

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--gcc", default=None)
    ap.add_argument("--update", action="store_true",
                    help="用实测值重写基线（只在明确理由下用）")
    ap.add_argument("--jobs", default=None,
                    help="并行跑几个用例（默认取 ARKRTOS_GATE_JOBS，再缺省 1）；"
                         "auto/0 = 核数。输出顺序与串行完全一致，结论也一致。")
    ap.add_argument("--timeout", type=int, default=1800,
                    help="单个用例的看门狗秒数（0 = 关）。到点杀掉记失败。")
    args = ap.parse_args()

    cc = find_cc(args.gcc)
    if not cc:
        print("COVERAGE-GATE FAIL: 没有宿主 C 编译器（设置 ARKRTOS_HOST_CC）")
        return 1

    raw_jobs = args.jobs if args.jobs is not None else os.environ.get("ARKRTOS_GATE_JOBS", "1")
    if str(raw_jobs).strip().lower() in ("auto", "0"):
        jobs = os.cpu_count() or 1
    else:
        try:
            jobs = max(1, int(raw_jobs))
        except ValueError:
            jobs = 1

    baseline = load_baseline()
    merged = {}         # 模块基名 -> [被执行行集, 编进去的行集]
    bad = 0

    # 先把每个用例的参数摊平，再决定串行还是并行：两条路径给 main 的输入一
    # 模一样，输出也按 CASES 的表序打印，所以日志与串行逐行可比。
    tasks = []
    for idx, case in enumerate(CASES):
        name, test, mods, defs, markers, incs, argv = _case(case)
        extra = case[5] if len(case) > 5 else {}
        tasks.append((idx, (cc, name, test, mods, defs, markers, incs, argv,
                            list(extra.get("link", [])),
                            list(extra.get("ldflags", [])))))

    if jobs > 1 and len(tasks) > 1:
        print("并行：%d 个用例 / %d 个子进程（单项看门狗 %d s）"
              % (len(tasks), min(jobs, len(tasks)), args.timeout))
        results = run_parallel(tasks, min(jobs, len(tasks)), args.timeout)
    else:
        results = {}
        for idx, a in tasks:
            try:
                results[idx] = ("ok", measure(*a))
            except RuntimeError as exc:
                results[idx] = ("err", str(exc))

    for idx, case in enumerate(CASES):
        name = case[0]
        status, payload = results.get(idx, ("err", "没有结果"))
        if status == "err":
            print("FAIL %-10s %s" % (name, payload))
            bad += 1
            continue
        res = payload
        for base, (pct, ex, inst) in sorted(res.items()):
            slot = merged.setdefault(base, [set(), set()])
            slot[0] |= ex
            slot[1] |= inst
            # 单档读数只作参考行，不参与判（判的是下面的并集）
            if pct is None:
                print("case %-24s  空目标（特性关掉，0 行编入）  [%s]" % (base, name))
            else:
                print("case %-24s %6.2f%%  [%s]" % (base, pct, name))

    measured = {}
    for base, (ex, inst) in sorted(merged.items()):
        pct = pct_of(ex, inst)
        measured[base] = pct
        floor = baseline.get(base)
        if args.update or floor is None:
            print("new  %-24s %6.2f%%  (无基线，本次记下)" % (base, pct))
        elif pct + 0.005 < floor:
            print("FAIL %-24s %6.2f%%  < 基线 %.2f%%" % (base, pct, floor))
            bad += 1
        else:
            print("ok   %-24s %6.2f%%  (基线 %.2f%%)" % (base, pct, floor))

    if args.update:
        save_baseline(measured)
        print("基线已写入 %s（%d 个模块）" % (os.path.relpath(BASELINE, ROOT), len(measured)))

    if bad:
        print("COVERAGE-GATE FAIL: %d 处不达标" % bad)
        return 1
    print("COVERAGE-GATE OK  (%d 个模块，行覆盖率均不低于基线)" % len(measured))
    return 0


if __name__ == "__main__":
    sys.exit(main())
