# Ark RTOS —— QEMU i.MX6ULL（Cortex-A7）平台层自检构建
#
# 用法（仓库根目录执行）：
#   make -f example/qemu_imx6ull/Makefile         # 出 build/qemu_imx6ull/ark_imx6ull.elf
#   make -f example/qemu_imx6ull/Makefile run     # 构建并在 QEMU 上跑（串口落 build/.../out.txt）
#
# 范围：这一档只有平台层（控制台 / 向量 / MMU / GIC / GPT），不含 Ark 内核。
# 它存在的意义是「把平台 bug 和调度 bug 分开」，读数见
# docs/QEMU模拟器移植与验证.md §15。

TOOLCHAIN ?= D:/AItools/msys2/msys64/ucrt64/bin
CROSS     ?= arm-none-eabi-
EXT       ?= .exe
CC        := $(TOOLCHAIN)/$(CROSS)gcc$(EXT)
OBJDUMP   := $(TOOLCHAIN)/$(CROSS)objdump$(EXT)
SIZE      := $(TOOLCHAIN)/$(CROSS)size$(EXT)

QEMU      ?= D:/AItools/msys2/msys64/ucrt64/bin/qemu-system-arm.exe

# cortex-a7 + ARM 状态（A-profile；不是 thumb 不是 mthumb）
ARCH_FLAGS := -mcpu=cortex-a7 -marm -mfloat-abi=soft

BUILD := build/qemu_imx6ull
ELF   := $(BUILD)/ark_imx6ull.elf

INCLUDES := -Ikernelsrc/port/arm/cortex-a7 -Ikernelsrc/include \
            -Iboard/imx6ull_100ask -Iconfig -Iexample/qemu_imx6ull

CFLAGS := $(ARCH_FLAGS) -g -O1 -ffreestanding -fno-common -nostdlib -nostartfiles \
          -fno-builtin -ffunction-sections -fdata-sections -Wall -Wextra -MMD -MP

ASFLAGS := $(ARCH_FLAGS) -g -x assembler-with-cpp

SRCS_C := kernelsrc/port/arm/cortex-a7/arkrtos_a7_platform.c \
	kernelsrc/port/arm/cortex-a7/arkrtos_a7_paging.c \
          example/qemu_imx6ull/main.c
SRCS_S := example/qemu_imx6ull/start.S

OBJS := $(addprefix $(BUILD)/,$(addsuffix .o,$(basename $(SRCS_C) $(SRCS_S))))

# 编译参数指纹：换了开关必须全量重编（.d 只记头文件，不记命令行）
CFG_STAMP := $(BUILD)/.cflags.stamp
CFG_SIG   := $(shell printf '%s' '$(CFLAGS)|$(ASFLAGS)|$(INCLUDES)' | cksum 2>/dev/null | cut -d' ' -f1)
ifeq ($(strip $(CFG_SIG)),)
# 本机 Git Bash 没有 cksum（MinGW 套件不带），退 md5sum；都没有用常量。
# 必须非空：空串时「cat 不存在的戳」也是空串，ifeq 会误判成「同一套参数」
# 而永不创建 $(CFG_STAMP)，于是所有 .o 报 No rule to make target。
CFG_SIG   := $(shell printf '%s' '$(CFLAGS)|$(ASFLAGS)|$(INCLUDES)' | md5sum 2>/dev/null | cut -c1-16)
endif
ifeq ($(strip $(CFG_SIG)),)
CFG_SIG   := no-hash-tool
endif
ifeq ($(shell cat $(CFG_STAMP) 2>/dev/null),$(CFG_SIG))
else
$(shell mkdir -p $(BUILD) && printf '%s\n' '$(CFG_SIG)' > $(CFG_STAMP))
endif
$(OBJS): $(CFG_STAMP)

.DEFAULT_GOAL := all

.PHONY: all clean run size disasm

all: $(ELF)

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) $(INCLUDES) -c $< -o $@

$(ELF): $(OBJS) example/qemu_imx6ull/link.ld
	$(CC) $(ARCH_FLAGS) -T example/qemu_imx6ull/link.ld -Wl,--gc-sections \
	      -nostdlib -nostartfiles -o $@ $(OBJS) -lgcc

size: $(ELF)
	$(SIZE) $<

disasm: $(ELF)
	$(OBJDUMP) -d $< > $(BUILD)/ark_imx6ull.dis

# -kernel 只吃文件名：含中文的绝对路径 QEMU 打不开，所以先 cd 进构建目录
# -icount shift=auto：把虚拟时间钉在指令数上。不带它时 QEMU 的虚拟时钟按宿主
# 机墙钟推进，定时器到期检查落在 TB 边界，实测相邻 tick 间隔会在 1–5 个周期
# 之间漂——读数就不再是「内核周期准不准」，而是「宿主调度抖不抖」。
run: $(ELF)
	cd $(BUILD) && "$(QEMU)" -M mcimx6ul-evk -m 512M -display none \
		-icount shift=auto -serial file:out.txt -kernel $(notdir $(ELF))

clean:
	rm -rf $(BUILD) 2>/dev/null || true

-include $(OBJS:.o=.d)