# Ark RTOS —— QEMU mps2-an386（Cortex-M4）示例构建
#
# 用法（在仓库根目录执行）：
#   make -f example/qemu_mps2_an386/Makefile          # 构建 build/qemu_mps2_an386/ark_qemu_m4.elf
#   make -f example/qemu_mps2_an386/Makefile run      # 构建并在 QEMU 上跑（串口落 build/qemu_mps2_an386/out.txt）
#
# 约束：工具链没有 libc，全程 -nostdlib；只链接 -lgcc（整数除法等助手）。
# 浮点：-mfloat-abi=soft，与板级 ARKRTOS_USE_FPU = 0 一致。

TOOLCHAIN ?= D:/AItools/msys2/msys64/ucrt64/bin
CROSS     ?= arm-none-eabi-
EXT       ?= .exe
CC        := $(TOOLCHAIN)/$(CROSS)gcc$(EXT)
OBJCOPY   := $(TOOLCHAIN)/$(CROSS)objcopy$(EXT)
OBJDUMP   := $(TOOLCHAIN)/$(CROSS)objdump$(EXT)
SIZE      := $(TOOLCHAIN)/$(CROSS)size$(EXT)

QEMU      ?= D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe

# CMSIS 核心头（core_cm4.h / cmsis_gcc.h）。取仓库里已有的 STM32F427 工程
# 那份，避免再复制一份进仓库。
CMSIS_INC := example/stm32f427/kernel/ARKRTOS_TEST/Drivers/CMSIS/Core/Include

ARCH_FLAGS := -mthumb -mcpu=cortex-m4 -mfloat-abi=soft

# ?= 而不是 :=：门禁要在同一个源上跑两套开关（默认档 / ARKVM_NO_LINUX=1），
# 两套的目标文件不能混在同一个目录里（CFLAGS 不同，靠戳会互相顶掉）。
BUILD ?= build/qemu_mps2_an386
ELF   := $(BUILD)/ark_qemu_m4.elf
LDSCR := $(BUILD)/link.ld

INCLUDES := -Ikernelsrc/include \
            -Iconfig \
            -Iboard/qemu_mps2_an386 \
            -Ikernelsrc/port/arm/cortex-m4 \
            -Iexample/qemu_mps2_an386 \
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
            -I$(CMSIS_INC) \
            -I$(BUILD)

.DEFAULT_GOAL := all

CFLAGS := $(ARCH_FLAGS) -g -O2 -ffreestanding -fno-common -nostdlib -nostartfiles \
          -fno-builtin -ffunction-sections -fdata-sections -Wall -MMD -MP \
          -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
          -include arkrtos_board_config.h \
          -DLFS_NO_MALLOC -DLFS_NO_ASSERT -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR \
          -DMDK_TRACE_ENABLE=1 -DMDK_TRACE_BACKEND_BUFF=1 \
          -DMDK_TRACE_USE_RDTIME=1 -DMDK_TRACE_CPU_HZ=25000000u

# .s 小写扩展名默认不走预处理器，而 port 的 GNU 版上下文切换用 #if 分档，
# 因此显式 -x assembler-with-cpp。不复制/改名仓库里的文件。
ASFLAGS := $(ARCH_FLAGS) -g -x assembler-with-cpp \
           -DARKRTOS_BOARD_CONFIG='"arkrtos_board_config.h"' \
           -include arkrtos_board_config.h \
          -DMDK_TRACE_ENABLE=1 -DMDK_TRACE_BACKEND_BUFF=1 \
          -DMDK_TRACE_USE_RDTIME=1 -DMDK_TRACE_CPU_HZ=25000000u

# ---------------------------------------------------------------- ark_vm 档
# USE_ARKVM=1：把解释器 + 适配层 + `vm` 命令 + 示例映像编进镜像。
# 默认 0 —— 不传这个开关时 CFLAGS / SRCS / 板级开关与改动前逐位相同。
#
# 容量旋钮（MCU 档按 RAM 预算调小；下面的默认值就是「STM32F401 96 KB
# 放得下」的口径，推导见 docs/ark_vm虚拟化应用接入.md §13）：
#   ARKVM_ARENA_BYTES   每实例 arena（guest 可触达的全部内存）
#   ARKVM_IMAGE_MAX     .arkvm 装载缓冲上限（最大一份示例 12 192 B）
#   ARKVM_STACK_BYTES   VM 宿主任务栈（实测 2 KB 不够，3 KB 是下限）
#   ARK_RAMFS_FILE_CAP  ramfs 单文件上限（默认 512 B，装不下 .arkvm）
#   ARK_RAMFS_MAX_FILES ramfs 文件数（一份 .arkvm 占一个节点；三份示例
#                       同时在场要给 3，只跑 hello+svc 时给 2 可省 16 KB）
USE_ARKVM           ?= 0
# flash 紧张时裁掉 Linux 号表（0.2.2 的 ARKVM_NO_LINUX）：Cortex-M3 -Os 省
# 2 964 B。裁掉后 `vm run --linux` 会被拒装，`vm info` 打出 linux=off。
ARKVM_NO_LINUX      ?= 0
ARKVM_ARENA_BYTES   ?= 16384
ARKVM_IMAGE_MAX     ?= 16384
ARKVM_STACK_BYTES   ?= 3072
ARK_RAMFS_FILE_CAP  ?= 16384
ARK_RAMFS_MAX_FILES ?= 3

ARKVM_FLAGS :=
ARKVM_SRCS  :=

ifeq ($(USE_ARKVM),1)
INCLUDES += -Ikernelsrc/components/arkvm

ARKVM_FLAGS := -DARKRTOS_BOARD_WITH_ARKVM=1 \
               -DARKRTOS_USE_ARKVM=1 -DARKRTOS_ARKVM_SHELL=1 \
               -DARKVM_LIBC_SKIP_MEM=1 \
               -DARKRTOS_ARKVM_ARENA_BYTES=$(ARKVM_ARENA_BYTES) \
               -DARKRTOS_ARKVM_IMAGE_MAX=$(ARKVM_IMAGE_MAX) \
               -DARKRTOS_ARKVM_STACK_BYTES=$(ARKVM_STACK_BYTES) \
               -DARK_RAMFS_FILE_CAP=$(ARK_RAMFS_FILE_CAP) \
               -DARK_RAMFS_MAX_FILES=$(ARK_RAMFS_MAX_FILES)
ifeq ($(ARKVM_NO_LINUX),1)
ARKVM_FLAGS += -DARKVM_NO_LINUX=1
endif

# 内核 Shell（`vm` 是 shell 命令）+ VFS（镜像从命名空间读）。
# 这两组在默认档里根本不参与编译，是本开关新增的唯一编译单位。
ARKVM_SRCS := \
	kernelsrc/components/arkvm/arkrtos_arkvm.c \
	kernelsrc/components/arkvm/arkvm_amalgam.c \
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
	kernelsrc/components/ark_vfs/port/ark_vfs_ldrvfs.c
endif

# CFLAGS / ASFLAGS 是上面用 := 定义的（当时 ARKVM_FLAGS 还没有值），所以在这里追加。
# 用 += 而不是把它们改回递归展开：CFG_SIG 立刻要算，递归展开会在每次引用时重算。
CFLAGS  += $(ARKVM_FLAGS)
ASFLAGS += $(ARKVM_FLAGS)

# 内核源：通配全部，再剔除本档没有介质/驱动依赖的模块
# （它们即使功能开关为 0 也在文件头无条件包含 Flash / littlefs 头）。
KERNEL_SRCS := $(filter-out kernelsrc/src/arkrtos_flashapp.c \
                            kernelsrc/src/arkrtos_fs.c \
                            kernelsrc/src/arkrtos_vfs_lfs.c, \
                          $(wildcard kernelsrc/src/*.c)) \
	kernelsrc/src/arkrtos_fs.c

SRCS_C := $(KERNEL_SRCS) \
	kernelsrc/components/mdk_trace/mdk_trace.c \
	kernelsrc/components/mdk_trace/mdk_trace_buff.c \
	kernelsrc/components/mdk_trace/mdk_trace_arkrtos.c \
	kernelsrc/sdk/app_sdk/arkrtos_oslib.c \
	kernelsrc/port/arm/cortex-m4/arkrtos_port.c \
	board/qemu_mps2_an386/arkrtos_board.c \
	board/qemu_mps2_an386/arkrtos_dt.c \
	example/qemu_mps2_an386/main.c \
	example/qemu_mps2_an386/libc_shim.c \
	board/qemu_mps2_an386/drvuart.c \
	example/qemu_mps2_an386/kernel_stubs.c \
	$(ARKVM_SRCS)

SRCS_S := \
	kernelsrc/port/arm/cortex-m4/arkrtos_context_gcc.s \
	example/qemu_mps2_an386/start.S

OBJS := $(addprefix $(BUILD)/,$(addsuffix .o,$(basename $(SRCS_C) $(SRCS_S))))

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

.PHONY: all clean run size disasm

all: $(ELF)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

$(BUILD)/%.o: %.s
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) $(INCLUDES) -c $< -o $@

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) $(INCLUDES) -c $< -o $@

# 链接脚本常量：数值由分区头 + 板级配置头求出来（与内核同源）
LDCONST := $(BUILD)/ldconsts.h

$(LDCONST): example/qemu_riscv32/gen_ldconsts.py config/arkrtos_partition.h board/qemu_mps2_an386/arkrtos_board_config.h
	@mkdir -p $(BUILD)
	# 末尾的分号是必需的：MinGW 版 make 3.82 对"没有 shell 元字符"的命令走
	# CreateProcess 快路径，而本机 python 装在含非 ASCII 字符的目录里，快路径
	# 定位不到；交给 sh 才能按 PATH 正常解析。
	python example/qemu_riscv32/gen_ldconsts.py --output $@ --board board/qemu_mps2_an386/arkrtos_board_config.h ;

$(LDSCR): example/qemu_mps2_an386/link.ld.in $(LDCONST)
	@mkdir -p $(BUILD)
	$(CC) -E -P -x c -I$(BUILD) $< -o $@

$(ELF): $(OBJS) $(LDSCR)
	$(CC) $(ARCH_FLAGS) -T $(LDSCR) -Wl,--gc-sections -nostdlib -nostartfiles -o $@ $(OBJS) -lgcc

size: $(ELF)
	$(SIZE) $<

disasm: $(ELF)
	$(OBJDUMP) -d $< > $(BUILD)/ark_qemu_m4.dis

# -kernel 只吃文件名：含中文的绝对路径 QEMU 打不开，所以先 cd 进构建目录。
run: $(ELF)
	cd $(BUILD) && "$(QEMU)" -M mps2-an386 -cpu cortex-m4 -nographic \
		-kernel $(notdir $(ELF)) -serial file:out.txt

clean:
	rm -rf $(BUILD) 2>/dev/null || true

# ---- ark_vm 示例映像（.arkvm -> 只读数组）--------------------------------
# 与 SoC 档同一套做法：QEMU 没有宿主文件注入通道，数组只是把文件送到板子里
# 的手段，`vm run /tmp/svc_demo.arkvm` 读的还是 VFS 里的这个文件。
# 映像源是已经入库的同一份 blob（example/qemu_riscv32/arkvm/*.arkvm），
# rv32i 容器在 Cortex-M4 上由同一个解释器执行 —— 这正是「一份容器到处跑」。
ifeq ($(USE_ARKVM),1)

ARKVM_HELLO     := example/qemu_riscv32/arkvm/hello.arkvm
ARKVM_SVC       := example/qemu_riscv32/arkvm/svc_demo.arkvm
ARKVM_LX        := example/qemu_riscv32/arkvm/lx_demo.arkvm

ARKVM_HELLO_BLOB := $(BUILD)/hello_arkvm_blob.h
ARKVM_SVC_BLOB   := $(BUILD)/svc_demo_arkvm_blob.h
ARKVM_LX_BLOB    := $(BUILD)/lx_demo_arkvm_blob.h

$(ARKVM_HELLO_BLOB): $(ARKVM_HELLO) example/qemu_loongarch64/elf_blob.py
	@mkdir -p $(BUILD)
	python example/qemu_loongarch64/elf_blob.py --input $(ARKVM_HELLO) \
	       --output $@ --name ark_example_hello_arkvm ;

$(ARKVM_SVC_BLOB): $(ARKVM_SVC) example/qemu_loongarch64/elf_blob.py
	@mkdir -p $(BUILD)
	python example/qemu_loongarch64/elf_blob.py --input $(ARKVM_SVC) \
	       --output $@ --name ark_example_svc_demo_arkvm ;

$(ARKVM_LX_BLOB): $(ARKVM_LX) example/qemu_loongarch64/elf_blob.py
	@mkdir -p $(BUILD)
	python example/qemu_loongarch64/elf_blob.py --input $(ARKVM_LX) \
	       --output $@ --name ark_example_lx_demo_arkvm ;

$(BUILD)/example/qemu_mps2_an386/main.o: $(ARKVM_HELLO_BLOB) $(ARKVM_SVC_BLOB)
ifeq ($(ARKVM_NO_LINUX),1)
# NO_LINUX 档不编 lx_demo：留声不留人，镜像里连 blob 都没有。
else
$(BUILD)/example/qemu_mps2_an386/main.o: $(ARKVM_LX_BLOB)
endif

endif

# 让增量构建跟踪头文件依赖（含 -include 的板级配置头），
# 否则只改板级宏时旧 .o 会带着上一套开关被复用（本文件不在依赖图里）。
-include $(OBJS:.o=.d)
