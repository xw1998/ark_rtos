# Ark RTOS —— LoongArch32 示例构建（参考目标，只验证编译/链接）
#
# **2026-12-02 起 LoongArch32 已整体剔除支持**（代码保留、不再演进，不计入支持面），
# 本文件只为留存历史构建读数与负对照，不再随支持面演进。
#
# 用法（在仓库根目录执行）：
#   make -f example/qemu_loongarch32/Makefile        # 构建 build/qemu_loongarch32/ark_qemu_loongarch32.elf
#   make -f example/qemu_loongarch32/Makefile size   # 打印 text/data/bss
#   make -f example/qemu_loongarch32/Makefile run    # **只会报错**，见下
#
# 功能面：与 la64 的 QEMU 目标对齐 —— Shell（ttyS0）/ 日志环 / 块设备
#   （RAM 模拟 NOR）/ littlefs / VFS / procfs / UTEST 全部编进来，代码路径与
#   la64 是同一套。**但只有编译 + 链接这一档**，没有任何运行期读数。
#
# 为什么没有真正的 run：
#   QEMU 9.2.3 只提供 qemu-system-loongarch64，上游没有 loongarch32 系统模拟器；
#   环境里也没有 LA32 板子。因此本目标只到「链接产出 ELF」这一步。run 目标
#   故意写成一条明确的错误，而不是假装跑起来或静默成功。
#
# 约束：
#   1) 工具链 la32-tool（GCC 8.3.0）只认 -march=loongarch32，ABI 用 ilp32d；
#      ABI 允许值实测为 ilp32d/ilp32f/ilp32s + lp64*，其中 lp64* 不可用（超集）；
#   2) 全程 -nostdlib，不链 newlib（内核不用 libc，示例用自带的 libc_shim.c）；
#   3) 该工具链在 -march=loongarch32 下**不拒绝** .d 形式的指令（st.d/ld.d/
#      addi.d 都能过汇编），所以「汇编通过」不能证明代码是 32 位合法的——
#      本目录所有汇编一律只用 .w 形式，评审时按这条查。

TOOLCHAIN ?= D:/LoongIDE/la32-tool/bin
CROSS     ?= loongarch32-newlib-elf-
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

CFLAGS := $(ARCH_FLAGS) -g -O2 -ffreestanding -fno-common -nostdlib -nostartfiles \
          -fno-builtin -ffunction-sections -fdata-sections -Wall -MMD -MP \
          -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
          -include arkrtos_board_config.h \
          -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR \
          $(ARK_BUS_FLAGS) -DARKRTOS_SIGN_KEY_LOCAL=1 \
          -DMDK_TRACE_ENABLE=1 -DMDK_TRACE_BACKEND_BUFF=1 \
          -DMDK_TRACE_CPU_HZ=100000000u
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
# 这里按 CFLAGS + INCLUDES 的 cksum 落一个戳，戳一变就按当前时间重写它，
# 让所有 .o 都比它旧 = 全量重编。用 cksum 不用 sha1sum：POSIX 标准工具，
# Git Bash 与 Linux 都有。CFLAGS 里的 `-D...='"x.h"'` 是成对引号，拼进
# 单引号串后仍是合法 shell 词；EXTRA_CFLAGS 里不许出现落单的引号。
CFG_STAMP := $(BUILD)/.cflags.stamp
CFG_SIG   := $(shell printf '%s' '$(CFLAGS)|$(INCLUDES)' | cksum | cut -d' ' -f1)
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

# 明确报错，而不是假装运行：没有 LA32 执行载体（见文件头）。
run: $(ELF)
	@echo "ERROR: no runnable LoongArch32 execution target on this host."
	@echo "  - QEMU 9.2.3 ships only qemu-system-loongarch64; upstream QEMU has no"
	@echo "    loongarch32 system emulator either."
	@echo "  - A LoongArch32 QEMU fork does exist (gitee.com/loongson-edu/la32r-QEMU,"
	@echo "    machine ls3a5k32), but its release binaries are Linux-only and this"
	@echo "    host has neither a WSL distro nor MSYS2 -- see docs section 6.1."
	@echo "  - There is no LA32 board on this machine either."
	@echo "  This target only verifies build + link: $(ELF)"
	@exit 1

clean:
	rm -rf $(BUILD) 2>/dev/null || true

# 让增量构建跟踪头文件依赖（含 -include 的板级配置头），
# 否则只改板级宏时旧 .o 会带着上一套开关被复用（本文件不在依赖图里）。
-include $(OBJS:.o=.d)
