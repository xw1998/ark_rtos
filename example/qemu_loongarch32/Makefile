# Ark RTOS —— LoongArch32 示例构建（MCU 级：PLV0、无分页、无用户态）
#
# **2026-12-02 起 LA32 的支持面是 MCU 级**：市面上只有 MCU 级 LA32 芯片（没有带
# MMU 的 LA32），所以本目标跑 PLV0、不开分页、不做特权分离；执行载体是本机自建的
# `qemu-system-loongarch32`（源自 gitee.com/loongson-edu/la32r-QEMU，机器
# `ls3a5k32`）。构建方法见 `docs/QEMU模拟器移植与验证.md` §6.1。
#
# 用法（在仓库根目录执行）：
#   make -f example/qemu_loongarch32/Makefile        # 构建 build/qemu_loongarch32/ark_qemu_loongarch32.elf
#   make -f example/qemu_loongarch32/Makefile size   # 打印 text/data/bss
#   make -f example/qemu_loongarch32/Makefile run    # 在 ls3a5k32 上真跑（交互式串口）
#
# 功能面：与 la64 的 QEMU 目标对齐 —— Shell（ttyS0）/ 日志环 / 块设备
#   （RAM 模拟 NOR）/ littlefs / VFS / procfs / UTEST 全部编进来，代码路径与
#   la64 是同一套。
#
# `run` 的载体从哪来：上游 QEMU 没有 loongarch32 系统模拟器（9.2.3 只有
# qemu-system-loongarch64），但 gitee 上的 la32r-QEMU 分支提供 `ls3a5k32` 机器。
# 本机用 MSYS2 + mingw64 工具链把它编成 Windows 版，放在
# `D:/AItools/qemu/la32/mingw64/bin/`（二进制不入库）。门禁
# `tools/la32_mcu_gate.py` 用同一份载体跑六组读数，所以「跑得起来」不是靠手工
# 命令维持的。
#
# 约束：
#   1) 工具链（GCC 8.3.0，本机用 D:/AItools 下的 la32r-linux-gnusf v2.0）只认
#      -march=loongarch32，ABI 用 ilp32d；
#      ABI 允许值实测为 ilp32d/ilp32f/ilp32s + lp64*，其中 lp64* 不可用（超集）；
#   2) 全程 -nostdlib，不链 newlib（内核不用 libc，示例用自带的 libc_shim.c）；
#   3) 该工具链在 -march=loongarch32 下**不拒绝** .d 形式的指令（st.d/ld.d/
#      addi.d 都能过汇编），所以「汇编通过」不能证明代码是 32 位合法的——
#      本目录所有汇编一律只用 .w 形式，评审时按这条查。

# 工具链定位（2026-12-10）：优先本机 D:/AItools 下的 la32r-linux-gnusf v2.0
# （GCC 8.3，i686 mingw 版；实测 -march=loongarch32 + -mabi=ilp32d 可编、lp64* 被拒），
# 找不到再退回旧机的 D:/LoongIDE/la32-tool（loongarch32-newlib-elf）。两者的
# 可执行前缀不同，所以 TOOLCHAIN 与 CROSS 必须成对切换；都用环境变量覆盖。
LA32_BIN_AITOOLS := D:/AItools/loongarch/loongson-gnu-toolchain-8.3-i686-mingw-loongarch32r-linux-gnusf-v2.0/bin
LA32_BIN_LONGIDE := D:/LoongIDE/la32-tool/bin
ifneq ($(wildcard $(LA32_BIN_LONGIDE)/loongarch32-newlib-elf-gcc.exe),)
TOOLCHAIN ?= $(LA32_BIN_LONGIDE)
CROSS     ?= loongarch32-newlib-elf-
else
TOOLCHAIN ?= $(LA32_BIN_AITOOLS)
CROSS     ?= loongarch32r-linux-gnusf-
endif
EXT       ?= .exe
CC        := $(TOOLCHAIN)/$(CROSS)gcc$(EXT)
OBJCOPY   := $(TOOLCHAIN)/$(CROSS)objcopy$(EXT)
OBJDUMP   := $(TOOLCHAIN)/$(CROSS)objdump$(EXT)
SIZE      := $(TOOLCHAIN)/$(CROSS)size$(EXT)

ARCH_FLAGS := -march=loongarch32 -mabi=ilp32d

BUILD := build/qemu_loongarch32
ELF   := $(BUILD)/ark_qemu_loongarch32.elf
LDSCR := $(BUILD)/link.ld

INCLUDES := -Ikernelsrc/include \
            -Iconfig \
            -Iboard/qemu_loongarch32 \
            -Ikernelsrc/port/loongarch/la32 \
            -Iexample/qemu_loongarch32 \
            -Ikernelsrc/components/mdk_trace \
            -Ikernelsrc/shell \
            -Ikernelsrc/shell/ark_shell \
            -Ikernelsrc/components/ark_vfs/include \
            -Ikernelsrc/components/ark_vfs/port \
            -Ikernelsrc/components/ark_vfs/src \
            -Ikernelsrc/components/ark_vfs/fsdrv/fat \
            -Ikernelsrc/components/ark_vfs/fsdrv/ext2 \
            -Ikernelsrc/fs \
            -Ikernelsrc/fs/littlefs \
            -Ikernelsrc/components/ark_softbus/include \
            -Ikernelsrc/components/ark_softbus/src \
            -Ikernelsrc/components/ark_softbus/port \
            -I$(BUILD)

# ark_softbus MCU 档位（清单见 kernelsrc/include/arkrtos_softbus.h 顶部注释）。
# 默认值与工程值必须同档，否则 arkrtos_softbus.h 里有 #error 闸门。
# 软总线加密档位（认证 / 加密 / 重放）：唯一取值来源是 Kconfig，本工程用的
# 共享头 kernelsrc/include/arkrtos_autoconf.h 就是它的出口。组件内部只认
# ARK_BUS_*，看不到 Kconfig，所以在这里翻成 -D；两边值不一致时
# arkrtos_softbus.h 有 #error —— 编不过，而不是带着两种 struct ark_bus
# 布局上板踩内存。
BUS_CRYPTO  := $(or $(shell awk '/define ARKRTOS_USE_BUS_CRYPTO /{print $$3}' kernelsrc/include/arkrtos_autoconf.h),0)
BUS_ENCRYPT := $(or $(shell awk '/define ARKRTOS_USE_BUS_ENCRYPT /{print $$3}' kernelsrc/include/arkrtos_autoconf.h),0)
BUS_REPLAY  := $(or $(shell awk '/define ARKRTOS_USE_BUS_REPLAY /{print $$3}' kernelsrc/include/arkrtos_autoconf.h),0)

ARK_BUS_FLAGS := -DARK_BUS_MAX_TOPICS=12 -DARK_BUS_MAX_DEVICES=4 \
                 -DARK_BUS_MSG_MAX_SIZE=128 -DARK_BUS_TOPIC_NAME_MAX=24 \
                 -DARK_BUS_QOS_MAX_SESSIONS=2 -DARK_BUS_RPC_MAX_SLOTS=4 \
                 -DARK_BUS_RPC_MAX_METHODS=4 -DARK_BUS_TASK_ENABLED=0 \
                 -DARK_BUS_COLL_ENABLED=0 -DARK_BUS_INFER_ENABLED=0 \
                 -DARK_BUS_STREAM_TX_SLOTS=1 -DARK_BUS_STREAM_RX_SLOTS=1 \
                 -DARK_BUS_STREAM_RX_MAX=256 -DARK_BUS_STREAM_MAX_BYTES=256 \
                 -DARK_BUS_CRYPTO_ENABLED=$(BUS_CRYPTO) \
                 -DARK_BUS_ENCRYPT_ENABLED=$(BUS_ENCRYPT) \
                 -DARK_BUS_REPLAY_ENABLED=$(BUS_REPLAY)

# 默认目标显式写成 all：下面的密钥生成规则排在 all 之前，
# 不写这句 make 会把第一个出现的规则当成默认目标。
.DEFAULT_GOAL := all

# 镜像签名用的测试密钥（32 字节，值 0x00..0x1F，与 tools/sign_host_gate.py 的 KEY 一致）。
# 生成在构建目录里、不进仓库（.gitignore 忽略 *_sign_key_local.h）。
# 走 ARKRTOS_SIGN_KEY_LOCAL 通道而不是 -D 直接给初值：bash 会对花括号做展开。
SIGNKEY := $(BUILD)/arkrtos_sign_key_local.h

$(SIGNKEY):
	@mkdir -p $(BUILD)
	@printf '#ifndef ARKRTOS_SIGN_KEY_LOCAL_H\n#define ARKRTOS_SIGN_KEY_LOCAL_H\n#define ARKRTOS_IMAGE_SIGN_KEY { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F }\n#endif\n' > $@ ;

# EXTRA_CFLAGS：外部注入的 -D / -O 开关，默认空。压测档（例：把任务 A 的
# 等待周期压到 1 ms 复现调度竞态）必须能**重新推导**，不能只在临时脚本里
# 改源码；同时它必须进下面的参数指纹，否则换开关会复用上一套 .o。
# 与 example/qemu_loongarch64/Makefile 的同名变量同义。
EXTRA_CFLAGS ?=

CFLAGS := $(ARCH_FLAGS) -g -O2 -ffreestanding -fno-common -nostdlib -nostartfiles \
          -fno-builtin -ffunction-sections -fdata-sections -Wall -MMD -MP \
          -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
          -include arkrtos_board_config.h \
          -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR \
          $(ARK_BUS_FLAGS) -DARKRTOS_SIGN_KEY_LOCAL=1 \
          -DMDK_TRACE_ENABLE=1 -DMDK_TRACE_BACKEND_BUFF=1 \
          -DMDK_TRACE_CPU_HZ=100000000u \
          $(EXTRA_CFLAGS)
ASFLAGS := $(ARCH_FLAGS) -g

# 通配全部内核源，再剔除本平台没有对应硬件的模块：flashapp 在文件头无条件
# 包含 drvflash.h（本目标没有 Flash 控制器），只有它被剔除。fs / vfs_lfs 现在
# 是打开的功能（介质由板级 drvblk.c 在 RAM 里模拟 NOR），必须编进来。
KERNEL_SRCS := $(filter-out kernelsrc/src/arkrtos_flashapp.c, \
                          $(wildcard kernelsrc/src/*.c))

# 软总线组件本体（与 STM32F427 工程同一份清单）；transport_sock.c 不编，
# 它需要 POSIX socket。port/ark_bus_hal_arkrtos.c 是三个板级钩子的装配层。
SOFTBUS_SRCS := $(wildcard kernelsrc/components/ark_softbus/src/ark_bus_*.c) \
                kernelsrc/components/ark_softbus/src/transport/transport_loopback.c \
                kernelsrc/components/ark_softbus/src/transport/transport_uart.c \
                kernelsrc/components/ark_softbus/port/ark_bus_hal_arkrtos.c

SRCS_C := $(KERNEL_SRCS) \
	kernelsrc/components/mdk_trace/mdk_trace.c \
	kernelsrc/components/mdk_trace/mdk_trace_buff.c \
	kernelsrc/components/mdk_trace/mdk_trace_arkrtos.c \
	kernelsrc/shell/arkrtos_shell.c \
	kernelsrc/shell/arkrtos_shell_cfg.c \
	kernelsrc/shell/arkrtos_shell_diag.c \
	kernelsrc/shell/arkrtos_shell_fs.c \
	kernelsrc/shell/arkrtos_shell_image.c \
	kernelsrc/shell/arkrtos_shell_misc.c \
	kernelsrc/shell/arkrtos_shell_mod.c \
	kernelsrc/shell/arkrtos_shell_pmap.c \
	kernelsrc/shell/arkrtos_shell_ushell.c \
	kernelsrc/shell/platform_arkrtos.c \
	kernelsrc/shell/ark_shell/ark_shell.c \
	kernelsrc/shell/ark_shell/ark_shell_commands.c \
	kernelsrc/shell/ark_shell/ark_shell_eval.c \
	kernelsrc/shell/ark_shell/ark_shell_history.c \
	kernelsrc/shell/ark_shell/ark_shell_line_editor.c \
	kernelsrc/shell/ark_shell/ark_shell_autocomplete.c \
	kernelsrc/components/ark_vfs/src/ark_vfs_core.c \
	kernelsrc/components/ark_vfs/fsdrv/fat/ark_vfs_fat.c \
	kernelsrc/components/ark_vfs/fsdrv/ext2/ark_vfs_ext2.c \
	kernelsrc/components/ark_vfs/src/ark_vfs_ramfs.c \
	kernelsrc/components/ark_vfs/port/ark_vfs_port_arkrtos.c \
	kernelsrc/components/ark_vfs/port/ark_vfs_devfs.c \
	kernelsrc/components/ark_vfs/port/ark_vfs_procfs.c \
	kernelsrc/components/ark_vfs/port/ark_vfs_ldrvfs.c \
	kernelsrc/fs/littlefs/lfs.c \
	kernelsrc/fs/littlefs/lfs_util.c \
	kernelsrc/sdk/app_sdk/arkrtos_oslib.c \
	kernelsrc/port/loongarch/la32/arkrtos_port.c \
	$(SOFTBUS_SRCS) \
	board/qemu_loongarch32/arkrtos_board.c \
	board/qemu_loongarch32/arkrtos_dt.c \
	board/qemu_loongarch32/drvblk.c \
	board/qemu_loongarch32/drvuart.c \
	board/qemu_loongarch32/arkrtos_bus_port.c \
	example/qemu_loongarch32/main.c \
	example/qemu_loongarch32/libc_shim.c

SRCS_S := \
	kernelsrc/port/loongarch/la32/arkrtos_context.S \
	example/qemu_loongarch32/start.S

OBJS := $(addprefix $(BUILD)/,$(addsuffix .o,$(basename $(SRCS_C) $(SRCS_S))))

# ---- 编译参数指纹：换了开关就必须重编，不准复用上一套开关的 .o ----------
# 依赖图救不了这件事：.d 只记头文件、不记命令行，所以改了 ARCH_FLAGS 或
# EXTRA_CFLAGS 而文件时间戳没变时，旧 .o 会被原样复用（两套开关的目标文件
# 混进同一个镜像，行为没人验证过；链接期还可能报一堆 undefined reference）。
# 这里按 CFLAGS + INCLUDES 的哈希落一个戳，戳一变就按当前时间重写它，
# 让所有 .o 都比它旧 = 全量重编。CFLAGS 里的 `-D...='"x.h"'` 是成对引号，
# 拼进单引号串后仍是合法 shell 词；EXTRA_CFLAGS 里不许出现落单的引号。
#
# 优先 cksum（POSIX），没有就退 md5sum：本机 Git Bash 的 /usr/bin 里只有
# md5sum，MinGW 套件不带 cksum。2026-12-04 实测 `cksum: command not found`
# 会让 $(CFG_SIG) 变成空串，戳永远对不上（每次都全量重编）且同一套开关
# 也重建 —— 不是致命错，但会让「增量构建」这件事悄悄失效。两者都没有时
# 回退成常量，至少不阻断构建（代价是换开关不自动重编，已在注释里说明）。
CFG_STAMP := $(BUILD)/.cflags.stamp
CFG_TXT   := $(CFLAGS)|$(INCLUDES)|$(EXTRA_CFLAGS)
CFG_SIG   := $(shell printf '%s' '$(CFG_TXT)' | cksum 2>/dev/null | cut -d' ' -f1)
ifeq ($(strip $(CFG_SIG)),)
CFG_SIG   := $(shell printf '%s' '$(CFG_TXT)' | md5sum 2>/dev/null | cut -c1-16)
endif
ifeq ($(strip $(CFG_SIG)),)
CFG_SIG   := no-hash-tool
endif
ifeq ($(shell cat $(CFG_STAMP) 2>/dev/null),$(CFG_SIG))
# 同一套参数：不碰戳，增量构建照旧。
else
$(shell mkdir -p $(BUILD) && printf '%s\n' '$(CFG_SIG)' > $(CFG_STAMP))
endif

$(OBJS): $(CFG_STAMP)

# 密钥头变了就重编：它被 arkrtos_features.h 间接包含。
$(OBJS): $(SIGNKEY)

.PHONY: all clean run size disasm

all: $(ELF)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) $(INCLUDES) -c $< -o $@

LDCONST := $(BUILD)/ldconsts.h

$(LDCONST): example/qemu_loongarch32/gen_ldconsts.py config/arkrtos_partition.h board/qemu_loongarch32/arkrtos_board_config.h
	@mkdir -p $(BUILD)
	# 末尾的分号是必需的：MinGW 版 make 3.82 对"没有 shell 元字符"的命令走
	# CreateProcess 快路径，而本机 python 装在含非 ASCII 字符的目录里，快路径
	# 定位不到；交给 sh 才能按 PATH 正常解析。
	python example/qemu_loongarch32/gen_ldconsts.py --output $@ ;

$(LDSCR): example/qemu_loongarch32/link.ld.in $(LDCONST)
	@mkdir -p $(BUILD)
	$(CC) -E -P -x c -I$(BUILD) $< -o $@

$(ELF): $(OBJS) $(LDSCR)
	$(CC) $(ARCH_FLAGS) -T $(LDSCR) -Wl,--gc-sections -nostdlib -nostartfiles -o $@ $(OBJS)

size: $(ELF)
	$(SIZE) $<

disasm: $(ELF)
	$(OBJDUMP) -d $< > $(BUILD)/ark_qemu_loongarch32.dis

# 在自建的 qemu-system-loongarch32 上真跑（机器 ls3a5k32）。
# 找不到载体就明确报错，而不是假装跑起来：没有载体时这份 ELF 只有编译面读数。
# 用 QEMU=<path> 覆盖搜索路径。
#
# 逻辑放在 tools/la32_run.py 里而不是写成 recipe：Windows 版 GNU make（MinGW
# 3.82）把含中文全角括号/§、带 `| && { } >` 的整行 recipe 交给 sh -c 时会截断
# 引号（unexpected EOF while looking for matching '"'），同一段命令用 sh 单独执行
# 却正常。放到 Python 里既绕开这个坑，也让「载体在哪、怎么调」只有一处定义。
QEMU ?=
run: $(ELF)
	@python tools/la32_run.py $(ELF) $(QEMU)

clean:
	rm -rf $(BUILD) 2>/dev/null || true

# 让增量构建跟踪头文件依赖（含 -include 的板级配置头），
# 否则只改板级宏时旧 .o 会带着上一套开关被复用（本文件不在依赖图里）。
-include $(OBJS:.o=.d)
