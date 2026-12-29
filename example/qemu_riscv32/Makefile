# Ark RTOS —— QEMU RISC-V RV32 (virt) 示例构建
#
# 用法（在仓库根目录执行）：
#   make -f example/qemu_riscv32/Makefile            # 构建 build/qemu_riscv32/ark_qemu_rv32.elf
#   make -f example/qemu_riscv32/Makefile run        # 构建并在 QEMU 上跑（串口落 build/qemu_riscv32/out.txt）
#   make -f example/qemu_riscv32/Makefile USE_CPP=1  # 追加编译 C++ 运行期演示（U-52）
#
# 约束：工具链没有 rv32imac/ilp32 的 libgcc 多库，因此全程 -nostdlib，且禁止 64 位乘除。

TOOLCHAIN ?= D:/Artchip/luban-lite-master/toolchain/bin
CROSS     ?= riscv64-unknown-elf-
EXT       ?= .exe
CC        := $(TOOLCHAIN)/$(CROSS)gcc$(EXT)
CXX       := $(TOOLCHAIN)/$(CROSS)g++$(EXT)
OBJCOPY   := $(TOOLCHAIN)/$(CROSS)objcopy$(EXT)
OBJDUMP   := $(TOOLCHAIN)/$(CROSS)objdump$(EXT)
SIZE      := $(TOOLCHAIN)/$(CROSS)size$(EXT)

QEMU      ?= D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-riscv32.exe

# Zicsr / Zifencei 必须显式声明：mdk_trace 的 rdtime（csrr time）与 port 里的 CSR 访问都
# 属于 Zicsr 扩展、port 的 fence.i 属于 Zifencei，规范里它们都不属于基础 I。
# 老 binutils（2.3x）对这两类指令放行，2.4x 起严格校验，只写 rv32imac 会报
# unrecognized opcode。
ARCH_FLAGS := -march=rv32imac_zicsr_zifencei -mabi=ilp32 -mcmodel=medany -mno-relax

BUILD := build/qemu_riscv32
ELF   := $(BUILD)/ark_qemu_rv32.elf
LDSCR := $(BUILD)/link.ld

INCLUDES := -Ikernelsrc/include \
            -Iconfig \
            -Iboard/qemu_riscv32 \
            -Ikernelsrc/port/riscv/rv32imac \
            -Iexample/qemu_riscv32 \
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

# ark_vm 虚拟化应用档（M2）。默认 0 = 不编 arkvm，产物与改动前逐字节相同。
# 打开后：内核侧实例管理 + 端口 + `vm` 命令编进镜像，并把一份 hello.arkvm
# 写进 /mnt/ram，启动后在 shell 里 `vm run /mnt/ram/hello`。
USE_ARKVM ?= 0
ifeq ($(USE_ARKVM),1)
INCLUDES += -Ikernelsrc/components/arkvm
# 合并产物 0.2.1 起自带 mem* 兜底；本示例的 libc_shim.c 已有一份，
# 不关掉会重复定义（--allow-multiple-definition 是掩盖，不是修法）。
ARKVM_FLAGS := -DARKRTOS_USE_ARKVM=1 -DARKRTOS_ARKVM_SHELL=1 \
               -DARKVM_LIBC_SKIP_MEM=1
else
ARKVM_FLAGS :=
endif

# 额外编译选项（缺省为空，基线不变）。与 LA64 那套 Makefile 同名同义：
# 只在出「功能档」镜像时用，例如
#   make -f example/qemu_riscv32/Makefile BUILD=build/rv32_elf \
#        EXTRA_CFLAGS=-DARKRTOS_USE_ELF=1 -j8
EXTRA_CFLAGS ?=

# C++ 运行期档（U-52）。默认 0 = 不编 C++，产物与改动前逐字节相同。
# 与 example/qemu_loongarch64/Makefile 的 USE_CPP 同名同义，默认值也相同，
# 目的就是让同一份 example/cpp_demo/cpp_demo.cpp 在两个架构上印出同一串读数。
USE_CPP       ?= 0
CPP_HEAP      ?= 4096
CPP_ATEXITMAX ?= 8

# 必须放在 CFLAGS 之前只是为了读得顺；make 的递归展开不在乎先后。
# 空值时是空串，CFLAGS 那一行只是少了一个词，不引入多余空格。
CPP_FLAGS :=
ifeq ($(USE_CPP),1)
CPP_FLAGS := -DARKRTOS_USE_CPP=1 \
             -DARKRTOS_CPP_HEAP_BYTES=$(CPP_HEAP) \
             -DARKRTOS_CPP_ATEXIT_MAX=$(CPP_ATEXITMAX)
endif

CFLAGS := $(ARCH_FLAGS) -g -O2 -ffreestanding -fno-common -nostdlib -nostartfiles \
          -fno-builtin -ffunction-sections -fdata-sections -Wall -MMD -MP \
          -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
          -include arkrtos_board_config.h \
          -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR \
          $(ARK_BUS_FLAGS) -DARKRTOS_SIGN_KEY_LOCAL=1 \
          -DMDK_TRACE_ENABLE=1 -DMDK_TRACE_BACKEND_BUFF=1 \
          -DMDK_TRACE_USE_RDTIME=1 -DMDK_TRACE_CPU_HZ=10000000u \
          $(EXTRA_CFLAGS)$(CPP_FLAGS) $(ARKVM_FLAGS)
# 汇编侧同样收 EXTRA_CFLAGS：.S 里也有按开关分叉的段（SMP 档的次核停靠），
# 只给 CFLAGS 会让"镜像编出来了但 .S 那一半没变"。
# .S 也要吃板级配置头：SMP 档的次核停靠段用 #if (ARKRTOS_USE_SMP == 1)
# 分叉，而 ARKRTOS_SMP_SEC_STACK_SIZE 只在板级头里定义一处（见 LA64 那份
# Makefile 的同名字段）。与 CFLAGS 一样用 -include，不用 -D 逐个复制。
ASFLAGS := $(ARCH_FLAGS) -g -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
           -include arkrtos_board_config.h $(EXTRA_CFLAGS) $(ARKVM_FLAGS)

# 内核源：显式清单（不用通配，避免默认编入本平台用不到的功能模块）
# 通配全部内核源，再剔除本平台没有任何介质/驱动依赖的模块：
# 它们即使功能开关为 0 也在文件头无条件包含硬件头（drvflash.h / lfs.h），
# 而这套 QEMU 目标没有 Flash 控制器、也没有 littlefs 组件。
KERNEL_SRCS := $(filter-out kernelsrc/src/arkrtos_flashapp.c \
                            kernelsrc/src/arkrtos_fs.c \
                            kernelsrc/src/arkrtos_vfs_lfs.c, \
                          $(wildcard kernelsrc/src/*.c))

# 软总线组件本体（与 STM32F427 工程同一份清单）；transport_sock.c 不编，
# 它需要 POSIX socket。port/ark_bus_hal_arkrtos.c 是三个板级钩子的装配层。
SOFTBUS_SRCS := $(wildcard kernelsrc/components/ark_softbus/src/ark_bus_*.c) \
                kernelsrc/components/ark_softbus/src/transport/transport_loopback.c \
                kernelsrc/components/ark_softbus/src/transport/transport_uart.c \
                kernelsrc/components/ark_softbus/port/ark_bus_hal_arkrtos.c

ARKVM_SRCS :=
ifeq ($(USE_ARKVM),1)
ARKVM_SRCS := kernelsrc/components/arkvm/arkrtos_arkvm.c \
              kernelsrc/components/arkvm/arkvm_amalgam.c
endif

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
	kernelsrc/src/arkrtos_fs.c \
	kernelsrc/src/arkrtos_vfs_lfs.c \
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
	kernelsrc/port/riscv/rv32imac/arkrtos_port.c \
	$(SOFTBUS_SRCS) \
	board/qemu_riscv32/arkrtos_board.c \
	board/qemu_riscv32/arkrtos_dt.c \
	board/qemu_riscv32/drvblk.c \
	board/qemu_riscv32/drvuart.c \
	board/qemu_riscv32/arkrtos_bus_port.c \
	example/qemu_riscv32/main.c \
	example/qemu_riscv32/libc_shim.c \
	$(ARKVM_SRCS)

SRCS_S := \
	kernelsrc/port/riscv/rv32imac/arkrtos_context.S \
	example/qemu_riscv32/start.S

# C++ 演示与 LA64 用的是同一份源码（example/cpp_demo/cpp_demo.cpp）。
SRCS_CXX :=
ifeq ($(USE_CPP),1)
SRCS_CXX := example/cpp_demo/cpp_demo.cpp
endif

# ELF32 示例程序（hello32.elf）：按可执行窗口基址链接的静态 ELF32。
# ELF_WIN 必须与 board/qemu_riscv32/arkrtos_board_config.h 里的
# ARKRTOS_ELF_WINDOW_BASE 一致；tools/elf_gate.py 会把这两处对账 ——
# 两边不一致时装载器报的是"段在窗口外"，看起来像镜像坏了，实际是链接基址
# 挪了，最容易查错方向。
ELF_WIN     := 0x80A00000
HELLO32_SRC := example/qemu_riscv32/elf/hello32.c
HELLO32_ELF := $(BUILD)/hello32.elf
HELLO32_H   := $(BUILD)/hello32_blob.h

# 用 -Ttext-segment 而不是 -Ttext：实测 RV32 的 ld 在处理 -Ttext 时会把
# 第一个 LOAD 段**回退一页**（.text 在 0x80a00000，LOAD 却是 0x809ff000），
# 装载器的窗口判据随即报 "segment outside exec window"——看起来像装载器
# 的 bug，实际是链接基址少了一个页。
$(HELLO32_ELF): $(HELLO32_SRC)
	@mkdir -p $(BUILD)
	$(CC) $(ARCH_FLAGS) -O2 -ffreestanding -nostdlib -nostartfiles -fno-builtin \
	      -ffunction-sections -fdata-sections -Wl,--gc-sections \
	      -Wl,-Ttext-segment=$(ELF_WIN) -Wl,-e,_start -Wl,--strip-all -o $@ $< ;

$(HELLO32_H): $(HELLO32_ELF) example/qemu_loongarch64/elf_blob.py
	python example/qemu_loongarch64/elf_blob.py --input $(HELLO32_ELF) \
	       --output $@ --name ark_example_hello32 ;

# 只有在开 ELF 的功能档里才需要这个 blob：默认档 main.c 里那段被
# ARKRTOS_USE_ELF 包着，不引用它。写成条件依赖，默认档的构建步骤与产物
# 与改动前完全一致（零变化）。
$(BUILD)/example/qemu_riscv32/main.o: $(if $(findstring ARKRTOS_USE_ELF=1,$(EXTRA_CFLAGS)),$(HELLO32_H),)
ifeq ($(USE_ARKVM),1)
# hello.arkvm 是 ark_vm 仓库 apps/hello 的产物：sdk 编出 ELF，tools/arkv_pack.py
# 打成容器。这里只负责把它变成内核里的一段只读数组，再由演示任务写进 ramfs
# （QEMU 没有宿主文件注入通道）。文件已入库，构建不依赖 ark_vm 仓库在场。
ARKVM_IMG      := example/qemu_riscv32/arkvm/hello.arkvm
ARKVM_BLOB     := $(BUILD)/hello_arkvm_blob.h
$(ARKVM_BLOB): $(ARKVM_IMG) example/qemu_loongarch64/elf_blob.py
	@mkdir -p $(BUILD)
	# 末尾分号与 LDCONST 规则同理：MinGW make 3.82 对无 shell 元字符的命令走
	# CreateProcess 快路径，而本机 python 装在含非 ASCII 字符的目录里，快路径
	# 定位不到；交给 sh 才能按 PATH 正常解析。
	python example/qemu_loongarch64/elf_blob.py --input $(ARKVM_IMG) \
	       --output $@ --name ark_example_hello_arkvm ;
$(BUILD)/example/qemu_riscv32/main.o: $(ARKVM_BLOB)

# svc_demo.arkvm 是 ark_vm 仓库 apps/svc_demo 的产物（M3 系统服务示例：
# event/sem/mq/timer/mempool/fs/net 七类服务端到端）。同上，编成只读数组，
# 由演示任务写进 ramfs 后 `vm run /mnt/ram/svc_demo.arkvm` 起。
ARKVM_SVC_IMG  := example/qemu_riscv32/arkvm/svc_demo.arkvm
ARKVM_SVC_BLOB := $(BUILD)/svc_demo_arkvm_blob.h
$(ARKVM_SVC_BLOB): $(ARKVM_SVC_IMG) example/qemu_loongarch64/elf_blob.py
	@mkdir -p $(BUILD)
	python example/qemu_loongarch64/elf_blob.py --input $(ARKVM_SVC_IMG) \
	       --output $@ --name ark_example_svc_demo_arkvm ;
$(BUILD)/example/qemu_riscv32/main.o: $(ARKVM_SVC_BLOB)

# lx_demo.arkvm 是 ark_vm 仓库 tests/linux/uname01 的产物（M4 Linux 人格用例）：
# rv32i guest 走 Linux 号表（uname/getpid/getcwd/sched_yield…），2 368 B 容器。
# 编成只读数组送进 ramfs，自检调 `vm run --linux /mnt/ram/lx_demo.arkvm` 起它。
ARKVM_LX_IMG   := example/qemu_riscv32/arkvm/lx_demo.arkvm
ARKVM_LX_BLOB  := $(BUILD)/lx_demo_arkvm_blob.h
$(ARKVM_LX_BLOB): $(ARKVM_LX_IMG) example/qemu_loongarch64/elf_blob.py
	@mkdir -p $(BUILD)
	python example/qemu_loongarch64/elf_blob.py --input $(ARKVM_LX_IMG) \
	       --output $@ --name ark_example_lx_demo_arkvm ;
$(BUILD)/example/qemu_riscv32/main.o: $(ARKVM_LX_BLOB)
endif

OBJS := $(addprefix $(BUILD)/,$(addsuffix .o,$(basename $(SRCS_C) $(SRCS_S) $(SRCS_CXX))))

# ---- 编译参数指纹：换了开关就必须重编，不准复用上一套开关的 .o ----------
# 依赖图救不了这件事：.d 只记头文件、不记命令行，所以改了 ARCH_FLAGS 或
# EXTRA_CFLAGS 而文件时间戳没变时，旧 .o 会被原样复用（两套开关的目标文件
# 混进同一个镜像，行为没人验证过；链接期还可能报一堆 undefined reference）。
# 这里按 CFLAGS + INCLUDES 的 cksum 落一个戳，戳一变就按当前时间重写它，
# 让所有 .o 都比它旧 = 全量重编。用 cksum 不用 sha1sum：POSIX 标准工具，
# Linux 上一定有，但本机 Git Bash 的 MinGW 套件不带，见下面的 md5sum 回退。CFLAGS 里的 `-D...='"x.h"'` 是成对引号，拼进
# 单引号串后仍是合法 shell 词；EXTRA_CFLAGS 里不许出现落单的引号。
CFG_STAMP := $(BUILD)/.cflags.stamp
CFG_SIG   := $(shell printf '%s' '$(CFLAGS)|$(INCLUDES)' | cksum 2>/dev/null | cut -d' ' -f1)
ifeq ($(strip $(CFG_SIG)),)
# 本机 Git Bash 没有 cksum（MinGW 套件不带），退 md5sum；都没有用常量。
# 必须非空：空串时「cat 不存在的戳」也是空串，ifeq 会误判成「同一套参数」
# 而永不创建 $(CFG_STAMP)，于是所有 .o 报 No rule to make target。
CFG_SIG   := $(shell printf '%s' '$(CFLAGS)|$(INCLUDES)' | md5sum 2>/dev/null | cut -c1-16)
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

# C++ 档单独一条规则：只要 USE_CPP=0，这条规则不会被任何目标命中（OBJS 里
# 没有 .cpp），g++ 也就不会被调用 —— 工具链里没有 g++ 的场合照样能构建。
# 选项与 example/qemu_loongarch64/Makefile 完全一致，理由见那边的注释；
# **不**加 -fno-threadsafe-statics，故意让函数内静态对象走 __cxa_guard_*。
CXXFLAGS := $(CFLAGS) -fno-exceptions -fno-rtti \
            -fno-asynchronous-unwind-tables -fno-unwind-tables

$(BUILD)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c $< -o $@

LDCONST := $(BUILD)/ldconsts.h

$(LDCONST): example/qemu_riscv32/gen_ldconsts.py config/arkrtos_partition.h board/qemu_riscv32/arkrtos_board_config.h
	@mkdir -p $(BUILD)
	# 末尾的分号是必需的：MinGW 版 make 3.82 对"没有 shell 元字符"的命令走
	# CreateProcess 快路径，而本机 python 装在含非 ASCII 字符的目录里，快路径
	# 定位不到；交给 sh 才能按 PATH 正常解析。
	python example/qemu_riscv32/gen_ldconsts.py --output $@ ;

$(LDSCR): example/qemu_riscv32/link.ld.in $(LDCONST)
	@mkdir -p $(BUILD)
	$(CC) -E -P -x c -I$(BUILD) $< -o $@

$(ELF): $(OBJS) $(LDSCR)
	$(CC) $(ARCH_FLAGS) -T $(LDSCR) -Wl,--gc-sections -nostdlib -nostartfiles -o $@ $(OBJS)

size: $(ELF)
	$(SIZE) $<

disasm: $(ELF)
	$(OBJDUMP) -d $< > $(BUILD)/ark_qemu_rv32.dis

run: $(ELF)
	cd $(BUILD) && "$(QEMU)" -machine virt -cpu rv32 -bios none \
		-kernel $(notdir $(ELF)) -nographic -serial file:out.txt

clean:
	rm -rf $(BUILD) 2>/dev/null || true

# 让增量构建跟踪头文件依赖（含 -include 的板级配置头），
# 否则只改板级宏时旧 .o 会带着上一套开关被复用（本文件不在依赖图里）。
-include $(OBJS:.o=.d)
